#include "GameObjectSettingsPolicy.h"
#include "Optional.h"
#include "StringConvert.h"
#include "Util.h"

#include <algorithm>
#include <array>

namespace
{
    // Author 0 is "unknown": it matches nobody, not even an actor whose account id is 0.
    bool IsAuthor(GameObjectSettings::ActorFacts const& actor, uint32 authorBnetAccountId)
    {
        return authorBnetAccountId && authorBnetAccountId == actor.BnetAccountId;
    }

    // Goober data fields that make a click do something (GameObjectTemplate::goober): open, questID, eventID,
    // customAnim, consumable, pageID, spell, linkedTrap, openTextID, closeTextID, gossipID, conditionID1,
    // playerCast, SpawnVignette.
    constexpr std::array<std::size_t, 14> GooberActionFields = { 0, 1, 2, 4, 5, 7, 10, 12, 14, 15, 19, 22, 23, 24 };
}

namespace GameObjectSettingsPolicy
{
    TypeSet ParseAllowedTypes(std::string_view list)
    {
        TypeSet types;
        for (std::string_view token : Trinity::Tokenize(list, ',', false))
        {
            std::size_t const first = token.find_first_not_of(' ');
            if (first == std::string_view::npos)
                continue;

            token = token.substr(first, token.find_last_not_of(' ') - first + 1);

            Optional<uint32> const type = Trinity::StringTo<uint32>(token);
            if (type && *type < types.size())
                types.set(*type);
        }
        return types;
    }

    UseDecision DecideUse(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn,
        TypeSet const& allowedTypes, uint32 authorBnetAccountId, GameObjectSettings::Behavior behavior,
        TypeSet const& collectionTypes /*= TypeSet()*/)
    {
        // A type only the collection covers has an action of its own (a chair, a mailbox): the mode
        // takes the click from its author alone.
        bool const configurable = IsTypeAllowed(allowedTypes, spawn.Type)
            || (IsTypeAllowed(collectionTypes, spawn.Type) && spawn.SpawnId && IsAuthor(actor, authorBnetAccountId));

        // Outside the mode, and on types the mode does not cover, the click works as if the mode did not exist.
        if (!actor.ModeActive || !configurable)
        {
            switch (behavior)
            {
                case GameObjectSettings::Behavior::Teleport:
                    return UseDecision::Teleport;
                case GameObjectSettings::Behavior::Note:
                    return UseDecision::ShowNote;
                case GameObjectSettings::Behavior::None:
                    break;
            }

            return UseDecision::DefaultAction;
        }

        if (!spawn.SpawnId)
            return UseDecision::DenyTemporary;

        if (!IsAuthor(actor, authorBnetAccountId))
            return UseDecision::DenyNotAuthor;

        return UseDecision::OpenMenu;
    }

    ActionResult CheckMenuAction(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn,
        TypeSet const& allowedTypes, uint32 authorBnetAccountId, ObjectGuid::LowType selectedSpawnId)
    {
        if (!actor.ModeActive)
            return ActionResult::NoMode;

        if (!selectedSpawnId || selectedSpawnId != spawn.SpawnId || !spawn.Exists)
            return ActionResult::NoTarget;

        if (!IsAuthor(actor, authorBnetAccountId))
            return ActionResult::NotAuthor;

        // The list may have been reloaded after the menu was opened.
        if (!IsTypeAllowed(allowedTypes, spawn.Type))
            return ActionResult::TypeNotAllowed;

        return ActionResult::Ok;
    }

    bool IsTeleportDestinationAllowed(GameObjectSettings::PlaceFacts const& destination)
    {
        return destination.MapId != HousingMapId && !destination.Instanced;
    }

    bool IsTypeAllowed(TypeSet const& allowedTypes, uint32 type)
    {
        return type < allowedTypes.size() && allowedTypes.test(type);
    }

    bool IsEmptyTemplate(uint32 type, std::span<uint32 const, MAX_GAMEOBJECT_DATA> data, bool hasScript)
    {
        if (hasScript)
            return false;

        switch (type)
        {
            case GAMEOBJECT_TYPE_GENERIC:
                return std::ranges::all_of(data, [](uint32 value) { return value == 0; });
            case GAMEOBJECT_TYPE_GOOBER:
                return std::ranges::all_of(GooberActionFields, [&](std::size_t field) { return data[field] == 0; });
            default:
                return false;
        }
    }

    bool IsConfigurableBy(GameObjectSettings::SpawnClickFacts const& spawn, uint32 viewerBnetAccountId)
    {
        return spawn.Configurable && spawn.AuthorBnetAccountId && spawn.AuthorBnetAccountId == viewerBnetAccountId;
    }

    ClickState DecideClickState(uint32 type, GameObjectSettings::SpawnClickFacts const& spawn,
        uint32 viewerBnetAccountId, bool viewerModeActive)
    {
        // The client offers a click on an empty Goober as it is. Only the ones somebody placed
        // through the server turn into decor; the Goobers of the game world stay as they were.
        if (type == GAMEOBJECT_TYPE_GOOBER && !spawn.AuthorBnetAccountId)
            return ClickState::Core;

        if (viewerModeActive && IsConfigurableBy(spawn, viewerBnetAccountId))
            return ClickState::Highlighted;

        return spawn.HasBehavior ? ClickState::Usable : ClickState::Inert;
    }

    uint32 ApplyClickState(uint32 dynamicFlags, ClickState state)
    {
        switch (state)
        {
            case ClickState::Filtered:
                return (dynamicFlags | GO_DYNFLAG_LO_INTERACT_COND | GO_DYNFLAG_LO_NO_INTERACT)
                    & ~uint32(GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT | GO_DYNFLAG_LO_SPARKLE);
            case ClickState::Inert:
                // The client takes the gameobject for one whose interact condition is not met.
                return (dynamicFlags | GO_DYNFLAG_LO_INTERACT_COND) & ~uint32(GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT);
            case ClickState::Highlighted:
                return (dynamicFlags | GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT) & ~uint32(GO_DYNFLAG_LO_INTERACT_COND | GO_DYNFLAG_LO_NO_INTERACT);
            case ClickState::Core:
            case ClickState::Usable:
                break;
        }

        return dynamicFlags;
    }
}
