/*
 * Pure rules of the world settings mode: what a click on a gameobject does and who may
 * change its settings. Facts in, decision out: no Player, no GameObject, no database.
 */

#pragma once

#include "Define.h"
#include "GameObjectSettingsFacts.h"
#include "SharedDefines.h"

#include <bitset>
#include <span>
#include <string_view>

namespace GameObjectSettingsPolicy
{
    enum class UseDecision : uint8
    {
        DefaultAction,  // not ours: the core handles the click as usual
        Teleport,       // the teleport of the spawn replaces the default action
        ShowNote,       // the note of the spawn replaces the default action
        OpenMenu,       // settings mode, the actor's own spawn
        DenyNotAuthor,  // settings mode, someone else's spawn or a spawn without an author
        DenyTemporary   // settings mode, the gameobject is not saved in the database
    };

    // Outcome of an action that changes the settings of a spawn.
    enum class ActionResult : uint8
    {
        Ok,
        NoMode,         // the settings mode is off
        NoTarget,       // no spawn is selected, or the selected spawn is gone
        NotAuthor,
        TypeNotAllowed,
        BadPlace,       // a teleport cannot lead to where the actor stands
        TextEmpty,      // nothing is left of the note text after cleaning
        TextTooLong,
        TextInvalid,    // the note text is not UTF-8
        TitleTooLong,
        TitleInvalid,   // the note title is not UTF-8
        HasNote,        // staff teleport: the spawn carries a note of its author
        PropertyEntrance, // remove the binding before assigning another behaviour
        DbError,        // the database did not confirm the write
        Busy            // a plot editor owns the spawn
    };

    // How a gameobject answers the mouse of one viewer.
    enum class ClickState : uint8
    {
        Core,       // not ours: the flags the core computed stay as they are
        Inert,      // decor: no cursor, the client sends no click
        Filtered,   // authored spawn excluded by this viewer's settings or permissions
        Usable,     // gear cursor: a click runs the behaviour of the spawn
        Highlighted // gear cursor and highlight: the viewer can configure the spawn right now
    };

    // Shared teleports never lead to the Housing map: houses are entered through the Housing system.
    constexpr uint32 HousingMapId = 2783;

    // Gameobject types that can be configured in the settings mode, indexed by GameobjectTypes.
    using TypeSet = std::bitset<MAX_GAMEOBJECT_TYPE>;

    // Parses a list like "10, 0,1". Garbage and numbers that are not a gameobject type are skipped.
    TC_GAME_API TypeSet ParseAllowedTypes(std::string_view list);

    // authorBnetAccountId 0 means the author is unknown.
    // `collectionTypes` are the types a gameobject collection may hold (chairs, mailboxes): in the mode their
    // author gets the menu too, to move the spawn or take it back, while for everyone else, and for
    // spawns nobody authored, such a gameobject works as usual.
    TC_GAME_API UseDecision DecideUse(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn,
        TypeSet const& allowedTypes, uint32 authorBnetAccountId, GameObjectSettings::Behavior behavior,
        TypeSet const& collectionTypes = TypeSet());

    // An action from the settings menu on the spawn the actor selected (selectedSpawnId, 0 for none).
    // Being the author is enough: neither a GM level nor a role in an RP phase is asked for.
    // `allowedTypes` is the list of the action: a teleport or a note asks for the types of the settings
    // mode, an action of the gameobject collection for the types of the collection.
    TC_GAME_API ActionResult CheckMenuAction(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn,
        TypeSet const& allowedTypes, uint32 authorBnetAccountId, ObjectGuid::LowType selectedSpawnId);

    TC_GAME_API bool IsTeleportDestinationAllowed(GameObjectSettings::PlaceFacts const& destination);

    TC_GAME_API bool IsTypeAllowed(TypeSet const& allowedTypes, uint32 type);

    // A template that does nothing on a click, so world settings own its click:
    // - a Generic with every data field 0 (clients are told it is a Goober, the only way to make it clickable);
    // - a Goober without lock, quest, event, animation, page, spell, trap, text, gossip, condition or vignette.
    // A template with a script or an AI name is never empty. `data` is GameObjectTemplate::raw.
    TC_GAME_API bool IsEmptyTemplate(uint32 type, std::span<uint32 const, MAX_GAMEOBJECT_DATA> data, bool hasScript);

    // The viewer is the author of a spawn the settings mode works on.
    TC_GAME_API bool IsConfigurableBy(GameObjectSettings::SpawnClickFacts const& spawn, uint32 viewerBnetAccountId);

    // For a gameobject of an empty template: decor is inert, a spawn with a behaviour is usable by everyone, the author
    // sees their own spawns highlighted while in the settings mode. A Goober nobody authored (placed by
    // the game data) keeps the flags of the core.
    TC_GAME_API ClickState DecideClickState(uint32 type, GameObjectSettings::SpawnClickFacts const& spawn,
        uint32 viewerBnetAccountId, bool viewerModeActive);

    // DynamicFlags (GameObjectDynamicLowFlags) for the viewer, from the flags the core computed.
    TC_GAME_API uint32 ApplyClickState(uint32 dynamicFlags, ClickState state);
}
