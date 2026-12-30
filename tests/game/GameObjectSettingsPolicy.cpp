/*
 * Pure click rules of the world settings mode and the parser of the configurable type list.
 */

#include "GameObjectSettingsPolicy.h"
#include "GameObjectData.h"

#include "catch2/catch_test_macros.hpp"

#include <array>

using GameObjectSettings::Behavior;
using GameObjectSettingsPolicy::ClickState;
using GameObjectSettingsPolicy::UseDecision;

namespace
{
constexpr uint32 Goober = GAMEOBJECT_TYPE_GOOBER;
constexpr uint32 Door = GAMEOBJECT_TYPE_DOOR;
constexpr uint32 Generic = GAMEOBJECT_TYPE_GENERIC;

using TemplateData = std::array<uint32, MAX_GAMEOBJECT_DATA>;

// Template data with one field set.
TemplateData DataWith(std::size_t index, uint32 value)
{
    TemplateData data{};
    data[index] = value;
    return data;
}

GameObjectSettings::SpawnClickFacts ClickFacts(uint32 authorBnetAccountId, bool hasBehavior, bool configurable = true)
{
    return { authorBnetAccountId, hasBehavior, configurable };
}

GameObjectSettingsPolicy::TypeSet const GooberOnly = GameObjectSettingsPolicy::ParseAllowedTypes("10");

GameObjectSettings::ActorFacts Actor(uint32 bnetAccountId, bool modeActive)
{
    GameObjectSettings::ActorFacts actor;
    actor.PlayerGuid = 42;
    actor.BnetAccountId = bnetAccountId;
    actor.ModeActive = modeActive;
    return actor;
}

GameObjectSettings::SpawnFacts Spawn(ObjectGuid::LowType spawnId, uint32 type)
{
    GameObjectSettings::SpawnFacts spawn;
    spawn.SpawnId = spawnId;
    spawn.Type = type;
    return spawn;
}
}

TEST_CASE("Settings mode click on own gameobject of an allowed type opens the menu", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 7, Behavior::None) == UseDecision::OpenMenu);
    // A behaviour never runs in the mode: the author gets the menu instead.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 7, Behavior::Teleport) == UseDecision::OpenMenu);
}

TEST_CASE("Settings mode click on someone else's gameobject is denied", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 8, Behavior::None) == UseDecision::DenyNotAuthor);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 8, Behavior::Teleport) == UseDecision::DenyNotAuthor);
}

TEST_CASE("Unknown author 0 matches nobody, not even account 0", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(0, true), Spawn(100, Goober), GooberOnly, 0, Behavior::None) == UseDecision::DenyNotAuthor);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 0, Behavior::None) == UseDecision::DenyNotAuthor);
}

TEST_CASE("Settings mode click on a temporary gameobject is denied", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(0, Goober), GooberOnly, 0, Behavior::None) == UseDecision::DenyTemporary);
}

TEST_CASE("Settings mode ignores gameobject types outside the configured list", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Door), GooberOnly, 7, Behavior::None) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Door), GooberOnly, 7, Behavior::Teleport) == UseDecision::Teleport);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(0, Door), GooberOnly, 0, Behavior::None) == UseDecision::DefaultAction);
    // A type id the core does not know cannot be configured either.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, MAX_GAMEOBJECT_TYPE), GooberOnly, 7, Behavior::None) == UseDecision::DefaultAction);
}

TEST_CASE("Click outside the settings mode runs the behaviour or the default action", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, false), Spawn(100, Goober), GooberOnly, 7, Behavior::Teleport) == UseDecision::Teleport);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, false), Spawn(100, Goober), GooberOnly, 7, Behavior::Teleport) == UseDecision::Teleport);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, false), Spawn(100, Goober), GooberOnly, 7, Behavior::None) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, false), Spawn(0, Goober), GooberOnly, 0, Behavior::None) == UseDecision::DefaultAction);
}

TEST_CASE("Click on a gameobject with a note shows the note outside the settings mode", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, false), Spawn(100, Goober), GooberOnly, 7, Behavior::Note) == UseDecision::ShowNote);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, false), Spawn(100, Goober), GooberOnly, 7, Behavior::Note) == UseDecision::ShowNote);
    // A type the mode does not cover: the mode changes nothing.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Door), GooberOnly, 7, Behavior::Note) == UseDecision::ShowNote);

    // In the mode the author edits the note and nobody else reads it.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Goober), GooberOnly, 7, Behavior::Note) == UseDecision::OpenMenu);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, true), Spawn(100, Goober), GooberOnly, 7, Behavior::Note) == UseDecision::DenyNotAuthor);
}

TEST_CASE("Settings mode opens the menu for the author of a gameobject of a collection type", "[GameObjectSettings][policy]")
{
    constexpr uint32 Chair = GAMEOBJECT_TYPE_CHAIR;
    GameObjectSettingsPolicy::TypeSet const chairs = GameObjectSettingsPolicy::ParseAllowedTypes("7");

    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Chair), GooberOnly, 7, Behavior::None, chairs) == UseDecision::OpenMenu);
    // Without the collection list a chair is none of the mode's business.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Chair), GooberOnly, 7, Behavior::None) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, false), Spawn(100, Chair), GooberOnly, 7, Behavior::None, chairs) == UseDecision::DefaultAction);

    // A staff teleport on the chair does not run for its author in the mode, like on decor.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Chair), GooberOnly, 7, Behavior::Teleport, chairs) == UseDecision::OpenMenu);
}

TEST_CASE("Gameobject of a collection type works as usual for everyone but its author", "[GameObjectSettings][policy]")
{
    // A chair has an action of its own: the mode must not take the chairs of the world away.
    constexpr uint32 Chair = GAMEOBJECT_TYPE_CHAIR;
    GameObjectSettingsPolicy::TypeSet const chairs = GameObjectSettingsPolicy::ParseAllowedTypes("7");

    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, true), Spawn(100, Chair), GooberOnly, 7, Behavior::None, chairs) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, true), Spawn(100, Chair), GooberOnly, 7, Behavior::Teleport, chairs) == UseDecision::Teleport);
    // Placed by the game data, and a temporary one.
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(100, Chair), GooberOnly, 0, Behavior::None, chairs) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(0, true), Spawn(100, Chair), GooberOnly, 0, Behavior::None, chairs) == UseDecision::DefaultAction);
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(7, true), Spawn(0, Chair), GooberOnly, 7, Behavior::None, chairs) == UseDecision::DefaultAction);

    // A type in both lists follows the rules of the settings mode: someone else is told off.
    GameObjectSettingsPolicy::TypeSet const goobers = GameObjectSettingsPolicy::ParseAllowedTypes("10");
    REQUIRE(GameObjectSettingsPolicy::DecideUse(Actor(8, true), Spawn(100, Goober), GooberOnly, 7, Behavior::None, goobers) == UseDecision::DenyNotAuthor);
}

TEST_CASE("Menu action is checked against the type list of the action", "[GameObjectSettings][policy]")
{
    using GameObjectSettingsPolicy::ActionResult;

    constexpr uint32 Chair = GAMEOBJECT_TYPE_CHAIR;
    GameObjectSettingsPolicy::TypeSet const chairs = GameObjectSettingsPolicy::ParseAllowedTypes("7");

    // The menu is open on the chair, yet a teleport or a note asks for the types of the settings mode.
    REQUIRE(GameObjectSettingsPolicy::CheckMenuAction(Actor(7, true), Spawn(100, Chair), GooberOnly, 7, 100) == ActionResult::TypeNotAllowed);
    // Moving it or taking it back asks for the types of the collection.
    REQUIRE(GameObjectSettingsPolicy::CheckMenuAction(Actor(7, true), Spawn(100, Chair), chairs, 7, 100) == ActionResult::Ok);
    REQUIRE(GameObjectSettingsPolicy::CheckMenuAction(Actor(8, true), Spawn(100, Chair), chairs, 7, 100) == ActionResult::NotAuthor);
}

TEST_CASE("Configurable gameobject type list is parsed from a comma separated string", "[GameObjectSettings][policy]")
{
    GameObjectSettingsPolicy::TypeSet const types = GameObjectSettingsPolicy::ParseAllowedTypes("10, 0,1");

    REQUIRE(types.count() == 3);
    REQUIRE(types.test(GAMEOBJECT_TYPE_GOOBER));
    REQUIRE(types.test(GAMEOBJECT_TYPE_DOOR));
    REQUIRE(types.test(GAMEOBJECT_TYPE_BUTTON));
}

TEST_CASE("Garbage and out of range numbers in the type list are skipped", "[GameObjectSettings][policy]")
{
    GameObjectSettingsPolicy::TypeSet const types = GameObjectSettingsPolicy::ParseAllowedTypes("door, 10, 67, -1, 4294967296, 1x, ,3");

    REQUIRE(types.count() == 2);
    REQUIRE(types.test(GAMEOBJECT_TYPE_GOOBER));
    REQUIRE(types.test(GAMEOBJECT_TYPE_CHEST));
}

TEST_CASE("Empty type list makes no gameobject type configurable", "[GameObjectSettings][policy]")
{
    REQUIRE(GameObjectSettingsPolicy::ParseAllowedTypes("").none());
    REQUIRE(GameObjectSettingsPolicy::ParseAllowedTypes("  ").none());
}

TEST_CASE("Generic template is empty only when it has no data at all", "[GameObjectSettings][policy][click]")
{
    REQUIRE(GameObjectSettingsPolicy::IsEmptyTemplate(Generic, TemplateData{}, false));

    // Clients read the data of an empty Generic as Goober fields, so any value would change its meaning.
    for (std::size_t index = 0; index < MAX_GAMEOBJECT_DATA; ++index)
    {
        CAPTURE(index);
        REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(Generic, DataWith(index, 1), false));
    }
}

TEST_CASE("Goober template is empty when it has no action of its own", "[GameObjectSettings][policy][click]")
{
    REQUIRE(GameObjectSettingsPolicy::IsEmptyTemplate(Goober, TemplateData{}, false));

    // open, questID, eventID, customAnim, consumable, pageID, spell, linkedTrap, openTextID, closeTextID,
    // gossipID, conditionID1, playerCast, SpawnVignette
    for (std::size_t index : { 0, 1, 2, 4, 5, 7, 10, 12, 14, 15, 19, 22, 23, 24 })
    {
        CAPTURE(index);
        REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(Goober, DataWith(index, 1), false));
    }

    // autoClose, cooldown, allowMounted, floatOnWater, Large AOI, Interact Radius Override: how it looks or
    // from where it is used, not what a click does.
    for (std::size_t index : { 3, 6, 17, 21, 32, 33 })
    {
        CAPTURE(index);
        REQUIRE(GameObjectSettingsPolicy::IsEmptyTemplate(Goober, DataWith(index, 3000), false));
    }
}

TEST_CASE("Scripted templates and other gameobject types are never empty", "[GameObjectSettings][policy][click]")
{
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(Generic, TemplateData{}, true));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(Goober, TemplateData{}, true));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(Door, TemplateData{}, false));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(GAMEOBJECT_TYPE_CHEST, TemplateData{}, false));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsEmptyTemplate(MAX_GAMEOBJECT_TYPE, TemplateData{}, false));
}

TEST_CASE("Click facts of a spawn survive packing into one word", "[GameObjectSettings][policy][click]")
{
    for (GameObjectSettings::SpawnClickFacts const facts : { ClickFacts(0, false, false), ClickFacts(7, true, false),
        ClickFacts(0xFFFFFFFF, false, true), ClickFacts(0xFFFFFFFF, true, true) })
        REQUIRE(GameObjectSettings::SpawnClickFacts::Unpack(facts.Pack()) == facts);

    // A gameobject nobody told anything about starts at 0: no author, no behaviour.
    REQUIRE(GameObjectSettings::SpawnClickFacts::Unpack(0) == GameObjectSettings::SpawnClickFacts());
}

TEST_CASE("Empty decor without a behaviour is inert for everyone outside the mode", "[GameObjectSettings][policy][click]")
{
    // Placed by the game data, by another player, by the viewer.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(0, false), 7, false) == ClickState::Inert);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(8, false), 7, false) == ClickState::Inert);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, false), 7, false) == ClickState::Inert);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(7, false), 7, false) == ClickState::Inert);
}

TEST_CASE("Empty decor with a behaviour is usable by everyone", "[GameObjectSettings][policy][click]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, true), 8, false) == ClickState::Usable);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, true), 7, false) == ClickState::Usable);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(7, true), 8, false) == ClickState::Usable);
    // A staff teleport on decor nobody authored.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(0, true), 8, false) == ClickState::Usable);
    // Someone else in the settings mode still sees an ordinary usable gameobject.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, true), 8, true) == ClickState::Usable);
}

TEST_CASE("Author in the settings mode sees their own decor highlighted", "[GameObjectSettings][policy][click]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, false), 7, true) == ClickState::Highlighted);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, true), 7, true) == ClickState::Highlighted);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(7, false), 7, true) == ClickState::Highlighted);

    // Someone else's decor and decor without an author stay inert in the mode.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(8, false), 7, true) == ClickState::Inert);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(0, false), 7, true) == ClickState::Inert);
    // Unknown author 0 matches nobody, not even account 0.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(0, false), 0, true) == ClickState::Inert);
}

TEST_CASE("Decor of a type outside the configured list is never highlighted", "[GameObjectSettings][policy][click]")
{
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, false, false), 7, true) == ClickState::Inert);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Generic, ClickFacts(7, true, false), 7, true) == ClickState::Usable);
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsConfigurableBy(ClickFacts(7, false, false), 7));
    REQUIRE(GameObjectSettingsPolicy::IsConfigurableBy(ClickFacts(7, false), 7));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsConfigurableBy(ClickFacts(7, false), 8));
    REQUIRE_FALSE(GameObjectSettingsPolicy::IsConfigurableBy(ClickFacts(0, false), 0));
}

TEST_CASE("Empty Goober nobody authored keeps the flags of the core", "[GameObjectSettings][policy][click]")
{
    // Goobers of the game world were clickable before world settings existed and stay so.
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(0, false), 7, false) == ClickState::Core);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(0, false), 7, true) == ClickState::Core);
    REQUIRE(GameObjectSettingsPolicy::DecideClickState(Goober, ClickFacts(0, true), 7, false) == ClickState::Core);
}

TEST_CASE("Click state turns into gameobject dynamic flags", "[GameObjectSettings][policy][click]")
{
    constexpr uint32 Base = GO_DYNFLAG_LO_STATE_TRANSITION_ANIM_DONE;

    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base, ClickState::Core) == Base);
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base | GO_DYNFLAG_LO_INTERACT_COND, ClickState::Core) == (Base | GO_DYNFLAG_LO_INTERACT_COND));
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base, ClickState::Usable) == Base);

    // Inert: the client offers no click. Flags that are not about clicking stay.
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base, ClickState::Inert) == (Base | GO_DYNFLAG_LO_INTERACT_COND));
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base | GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT | GO_DYNFLAG_LO_SPARKLE, ClickState::Inert)
        == (Base | GO_DYNFLAG_LO_INTERACT_COND | GO_DYNFLAG_LO_SPARKLE));

    // A denied world-settings target must not retain any of the core's click hints.
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base | GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT | GO_DYNFLAG_LO_SPARKLE, ClickState::Filtered)
        == (Base | GO_DYNFLAG_LO_INTERACT_COND | GO_DYNFLAG_LO_NO_INTERACT));

    // Highlighted: the click is offered whatever the core thought.
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base, ClickState::Highlighted) == (Base | GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT));
    REQUIRE(GameObjectSettingsPolicy::ApplyClickState(Base | GO_DYNFLAG_LO_INTERACT_COND | GO_DYNFLAG_LO_NO_INTERACT, ClickState::Highlighted)
        == (Base | GO_DYNFLAG_LO_ACTIVATE | GO_DYNFLAG_LO_HIGHLIGHT));
}
