/*
 * Pure rules of the gameobject collection: templates, places, distances and edit values.
 */

#include "GameObjectCollectionPolicy.h"
#include "SharedDefines.h"

#include "catch2/catch_approx.hpp"
#include "catch2/catch_test_macros.hpp"

#include <limits>
#include <string_view>

using GameObjectCollection::ItemFacts;
using GameObjectCollection::PlaceFacts;
using GameObjectCollection::Point;
using GameObjectCollectionPolicy::Direction;
using GameObjectCollectionPolicy::Result;

namespace
{
GameObjectCollectionPolicy::TypeSet const CollectionTypes = GameObjectSettingsPolicy::ParseAllowedTypes("5,7,10,19");

constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
constexpr float Infinity = std::numeric_limits<float>::infinity();

ItemFacts Item(uint32 type, bool hasModel = true)
{
    ItemFacts item;
    item.Entry = 1000;
    item.Exists = true;
    item.Type = type;
    item.HasModel = hasModel;
    return item;
}

PlaceFacts OpenWorld()
{
    PlaceFacts place;
    place.MapId = 0;
    return place;
}
}

TEST_CASE("Collection takes templates of the configured types that clients can draw", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_GENERIC), CollectionTypes) == Result::Ok);
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_CHAIR), CollectionTypes) == Result::Ok);
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_GOOBER), CollectionTypes) == Result::Ok);
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_MAILBOX), CollectionTypes) == Result::Ok);

    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_DOOR), CollectionTypes) == Result::TypeNotAllowed);
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_CHEST), CollectionTypes) == Result::TypeNotAllowed);
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(MAX_GAMEOBJECT_TYPE), CollectionTypes) == Result::TypeNotAllowed);
    // Nothing is allowed until the type list is set.
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_CHAIR), {}) == Result::TypeNotAllowed);
}

TEST_CASE("Template without a model or without a row is refused", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_CHAIR, false), CollectionTypes) == Result::NoModel);
    // The type is told first: a door without a model is still just a door.
    REQUIRE(GameObjectCollectionPolicy::CheckItem(Item(GAMEOBJECT_TYPE_DOOR, false), CollectionTypes) == Result::TypeNotAllowed);

    ItemFacts missing;
    missing.Entry = 1000;
    REQUIRE(GameObjectCollectionPolicy::CheckItem(missing, CollectionTypes) == Result::BadValue);
}

TEST_CASE("Gameobjects are placed in the common world and in RP phases the actor may edit", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::IsPlaceAllowed(OpenWorld()));

    PlaceFacts ownPhase = OpenWorld();
    ownPhase.RpPhaseId = 55;
    ownPhase.CanEditRpPhase = true;
    REQUIRE(GameObjectCollectionPolicy::IsPlaceAllowed(ownPhase));

    PlaceFacts foreignPhase = OpenWorld();
    foreignPhase.RpPhaseId = 55;
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsPlaceAllowed(foreignPhase));

    // The right to edit phases means nothing in the common world: it is open anyway.
    PlaceFacts commonWorld = OpenWorld();
    commonWorld.CanEditRpPhase = false;
    REQUIRE(GameObjectCollectionPolicy::IsPlaceAllowed(commonWorld));
}

TEST_CASE("Gameobjects are not placed in instances and on Housing maps", "[GameObjectCollection][policy]")
{
    // A dungeon, a battleground and an arena are all instanced copies of a map.
    PlaceFacts dungeon = OpenWorld();
    dungeon.MapId = 36;
    dungeon.Instanced = true;
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsPlaceAllowed(dungeon));

    PlaceFacts housing = OpenWorld();
    housing.Housing = true;
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsPlaceAllowed(housing));

    PlaceFacts housingMap = OpenWorld();
    housingMap.MapId = GameObjectSettingsPolicy::HousingMapId;
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsPlaceAllowed(housingMap));

    // Being an editor of an RP phase does not open an instance.
    dungeon.RpPhaseId = 55;
    dungeon.CanEditRpPhase = true;
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsPlaceAllowed(dungeon));
}

TEST_CASE("Point is accepted up to 40 yards from the actor, with a small tolerance", "[GameObjectCollection][policy]")
{
    Point const actor{ 100.0f, 200.0f, 30.0f };

    REQUIRE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, actor));
    REQUIRE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 140.0f, 200.0f, 30.0f }));
    // The actor moved a little while the request waited for the world thread.
    REQUIRE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 142.5f, 200.0f, 30.0f }));

    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 144.0f, 200.0f, 30.0f }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 100.0f, 200.0f, 80.0f }));
    // Height counts: 30 yards away and 30 yards up is too far.
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 130.0f, 200.0f, 61.0f }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 1.0e30f, -1.0e30f, 30.0f }));
}

TEST_CASE("Point that is not a number is never within the distance", "[GameObjectCollection][policy]")
{
    Point const actor{ 100.0f, 200.0f, 30.0f };

    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { NaN, 200.0f, 30.0f }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 100.0f, Infinity, 30.0f }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance(actor, { 100.0f, 200.0f, -Infinity }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsWithinPlaceDistance({ NaN, 200.0f, 30.0f }, actor));

    REQUIRE(GameObjectCollectionPolicy::IsFinite(actor));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsFinite({ 100.0f, NaN, 30.0f }));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsFinite({ 100.0f, 200.0f, Infinity }));
}

TEST_CASE("Scale is accepted from 0.1 to 3", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::IsValidScale(0.1f));
    REQUIRE(GameObjectCollectionPolicy::IsValidScale(1.0f));
    REQUIRE(GameObjectCollectionPolicy::IsValidScale(3.0f));

    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(0.0f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(0.09f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(3.01f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(-1.0f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(NaN));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidScale(Infinity));
}

TEST_CASE("Step is accepted from 0.01 to 5", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::IsValidStep(0.01f));
    REQUIRE(GameObjectCollectionPolicy::IsValidStep(5.0f));

    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(0.0f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(0.009f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(5.01f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(-1.0f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(1.0e9f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(NaN));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidStep(Infinity));
}

TEST_CASE("Rotation delta is accepted up to 180 degrees either way", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::IsValidRotationDelta(0.0f));
    REQUIRE(GameObjectCollectionPolicy::IsValidRotationDelta(180.0f));
    REQUIRE(GameObjectCollectionPolicy::IsValidRotationDelta(-180.0f));

    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidRotationDelta(180.5f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidRotationDelta(-181.0f));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidRotationDelta(NaN));
    REQUIRE_FALSE(GameObjectCollectionPolicy::IsValidRotationDelta(-Infinity));
}

TEST_CASE("Nudge direction is parsed from its code", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("F") == Direction::Forward);
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("B") == Direction::Back);
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("L") == Direction::Left);
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("R") == Direction::Right);
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("UP") == Direction::Up);
    REQUIRE(GameObjectCollectionPolicy::ParseDirection("DOWN") == Direction::Down);

    REQUIRE_FALSE(GameObjectCollectionPolicy::ParseDirection(""));
    REQUIRE_FALSE(GameObjectCollectionPolicy::ParseDirection("f"));
    REQUIRE_FALSE(GameObjectCollectionPolicy::ParseDirection("FORWARD"));
}

TEST_CASE("Nudge moves the point relative to where the actor looks", "[GameObjectCollection][policy]")
{
    using Catch::Approx;

    Point const from{ 10.0f, 20.0f, 30.0f };
    // Orientation 0 looks along +X, and +Y is to the left of it.
    float const east = 0.0f;

    Point const forward = GameObjectCollectionPolicy::Nudge(from, east, Direction::Forward, 2.0f);
    REQUIRE(forward.X == Approx(12.0f));
    REQUIRE(forward.Y == Approx(20.0f));
    REQUIRE(forward.Z == Approx(30.0f));

    Point const back = GameObjectCollectionPolicy::Nudge(from, east, Direction::Back, 2.0f);
    REQUIRE(back.X == Approx(8.0f));
    REQUIRE(back.Y == Approx(20.0f));

    Point const left = GameObjectCollectionPolicy::Nudge(from, east, Direction::Left, 2.0f);
    REQUIRE(left.X == Approx(10.0f));
    REQUIRE(left.Y == Approx(22.0f));

    Point const right = GameObjectCollectionPolicy::Nudge(from, east, Direction::Right, 2.0f);
    REQUIRE(right.X == Approx(10.0f));
    REQUIRE(right.Y == Approx(18.0f));

    Point const up = GameObjectCollectionPolicy::Nudge(from, east, Direction::Up, 0.5f);
    REQUIRE(up.X == Approx(10.0f));
    REQUIRE(up.Z == Approx(30.5f));

    Point const down = GameObjectCollectionPolicy::Nudge(from, east, Direction::Down, 0.5f);
    REQUIRE(down.Z == Approx(29.5f));

    // Looking along +Y: forward is +Y, left is -X.
    float const north = 1.5707963f;
    Point const northForward = GameObjectCollectionPolicy::Nudge(from, north, Direction::Forward, 2.0f);
    REQUIRE(northForward.X == Approx(10.0f).margin(1e-4));
    REQUIRE(northForward.Y == Approx(22.0f));
    Point const northLeft = GameObjectCollectionPolicy::Nudge(from, north, Direction::Left, 2.0f);
    REQUIRE(northLeft.X == Approx(8.0f));
    REQUIRE(northLeft.Y == Approx(20.0f).margin(1e-4));
}

TEST_CASE("Starter set is parsed from entry:count pairs", "[GameObjectCollection][policy]")
{
    using Items = std::vector<std::pair<uint32, uint32>>;

    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet("1000:3;2000:1") == Items{ { 1000, 3 }, { 2000, 1 } });
    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet(" 1000 : 3 ; 2000:1 ;") == Items{ { 1000, 3 }, { 2000, 1 } });

    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet("").empty());
    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet("  ").empty());
}

TEST_CASE("Garbage in the starter set is skipped", "[GameObjectCollection][policy]")
{
    using Items = std::vector<std::pair<uint32, uint32>>;

    // No count, zero count, zero entry, words, a negative count, a count above the limit.
    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet("1000;2000:0;0:5;chair:2;3000:-1;4000:1000001;5000:2") == Items{ { 5000, 2 } });
    // A repeated entry keeps its first count.
    REQUIRE(GameObjectCollectionPolicy::ParseStarterSet("1000:3;1000:7") == Items{ { 1000, 3 } });
}

TEST_CASE("Failed check of the selected spawn keeps its meaning for the collection", "[GameObjectCollection][policy]")
{
    using GameObjectSettingsPolicy::ActionResult;

    REQUIRE(GameObjectCollectionPolicy::FromMenuAction(ActionResult::Ok) == Result::Ok);
    REQUIRE(GameObjectCollectionPolicy::FromMenuAction(ActionResult::NoMode) == Result::NoMode);
    REQUIRE(GameObjectCollectionPolicy::FromMenuAction(ActionResult::NoTarget) == Result::NoTarget);
    REQUIRE(GameObjectCollectionPolicy::FromMenuAction(ActionResult::NotAuthor) == Result::NotAuthor);
    REQUIRE(GameObjectCollectionPolicy::FromMenuAction(ActionResult::TypeNotAllowed) == Result::TypeNotAllowed);
}

TEST_CASE("Collection results turn into the error codes Lua knows", "[GameObjectCollection][policy]")
{
    REQUIRE(GameObjectCollectionPolicy::GetErrorCode(Result::Ok) == nullptr);

    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::NoMode)) == "NO_MODE");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::NoTarget)) == "NO_TARGET");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::NotAuthor)) == "NOT_AUTHOR");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::TypeNotAllowed)) == "TYPE_NOT_ALLOWED");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::NotOwned)) == "NOT_OWNED");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::BadPlace)) == "BAD_PLACE");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::TooFar)) == "TOO_FAR");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::Limit)) == "LIMIT");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::TooFast)) == "TOO_FAST");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::BadValue)) == "BAD_VALUE");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::NoModel)) == "NO_MODEL");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::DbError)) == "DB_ERROR");
    REQUIRE(std::string_view(GameObjectCollectionPolicy::GetErrorCode(Result::Disabled)) == "COLLECTION_DISABLED");
}
