/*
 * Pure rules of the gameobject collection: which templates an account may keep, where a
 * gameobject may be placed and which values an edit accepts. Facts in, decision out:
 * no Player, no GameObject, no database.
 */

#pragma once

#include "Define.h"
#include "Duration.h"
#include "GameObjectSettingsPolicy.h"
#include "Optional.h"

#include <string_view>
#include <utility>
#include <vector>

namespace GameObjectCollection
{
    // A gameobject template as the collection sees it.
    struct ItemFacts
    {
        uint32 Entry = 0;
        // False when the world database has no such template.
        bool Exists = false;
        // GameobjectTypes value.
        uint32 Type = 0;
        // The display of the template has a GameObjectDisplayInfo row: clients can draw it.
        bool HasModel = false;
    };

    // Where the actor stands, so where the gameobject is placed or moved.
    struct PlaceFacts
    {
        uint32 MapId = 0;
        // A dungeon, a raid, a scenario, a battleground, an arena or any other instanced copy of a map.
        bool Instanced = false;
        // A neighborhood or a house interior: those belong to the Housing system.
        bool Housing = false;
        // RP phase of the actor on that map, 0 in the common world.
        uint64 RpPhaseId = 0;
        // The actor may edit that RP phase; not looked at in the common world.
        bool CanEditRpPhase = false;
        uint32 LayerMask = 1;
    };

    struct Point
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
    };
}

namespace GameObjectCollectionPolicy
{
    // Outcome of a collection action.
    enum class Result : uint8
    {
        Ok,
        NoMode,         // the world settings mode is off
        NoTarget,       // no spawn is selected, or the selected spawn is gone
        NotAuthor,
        TypeNotAllowed, // the gameobject type is not in the collection list
        NotOwned,       // none of that template is stored in the collection
        BadPlace,       // an instance, a Housing map or an RP phase the actor may not edit
        TooFar,         // the point is farther from the actor than MaxPlaceDistance
        Limit,          // the account already has the allowed number of placed gameobjects
        TooFast,        // more than MaxActions actions within ActionWindow
        BadValue,       // not a number, or outside the allowed range
        NoModel,        // clients have no model for the template
        DbError,        // the database did not confirm the write
        Disabled        // the server collection owns the stock
    };

    enum class Direction : uint8
    {
        Forward,
        Back,
        Left,
        Right,
        Up,
        Down
    };

    using TypeSet = GameObjectSettingsPolicy::TypeSet;

    // The reticle spell has the same range; the tolerance covers the actor moving while the request is queued.
    constexpr float MaxPlaceDistance = 40.0f;
    constexpr float PlaceDistanceTolerance = 3.0f;
    constexpr float MinScale = 0.1f;
    constexpr float MaxScale = 3.0f;
    constexpr float MinStep = 0.01f;
    constexpr float MaxStep = 5.0f;
    // Degrees, for each of the three angles of one rotation request.
    constexpr float MaxRotationDelta = 180.0f;
    // Units of one template an account may keep stored.
    constexpr uint32 MaxQuantity = 1000000;
    // A choice made in the collection window waits this long for the click on the ground.
    constexpr Seconds IntentLifetime = 60s;
    constexpr std::size_t MaxActions = 20;
    constexpr Seconds ActionWindow = 10s;

    // May the template be kept in a collection and placed from it: TypeNotAllowed, NoModel, or BadValue
    // for a template that does not exist.
    TC_GAME_API Result CheckItem(GameObjectCollection::ItemFacts const& item, TypeSet const& allowedTypes);

    // The common world is open to everyone, an RP phase to those who may edit it.
    TC_GAME_API bool IsPlaceAllowed(GameObjectCollection::PlaceFacts const& place);

    TC_GAME_API bool IsFinite(GameObjectCollection::Point const& point);

    // Both points are numbers and not farther apart than MaxPlaceDistance plus the tolerance.
    TC_GAME_API bool IsWithinPlaceDistance(GameObjectCollection::Point const& actor, GameObjectCollection::Point const& point);

    TC_GAME_API bool IsValidScale(float scale);
    TC_GAME_API bool IsValidStep(float step);
    TC_GAME_API bool IsValidRotationDelta(float degrees);

    // "F", "B", "L", "R", "UP", "DOWN"; empty for anything else.
    TC_GAME_API Optional<Direction> ParseDirection(std::string_view text);

    // The point one step away from `from`; forward is where `facing` (radians) looks.
    TC_GAME_API GameObjectCollection::Point Nudge(GameObjectCollection::Point const& from, float facing, Direction direction, float step);

    // Parses "entry:count;entry:count". Garbage, zero counts and counts above MaxQuantity are skipped,
    // a repeated entry keeps its first count.
    TC_GAME_API std::vector<std::pair<uint32 /*entry*/, uint32 /*count*/>> ParseStarterSet(std::string_view list);

    // What a failed check of the selected spawn (GameObjectSettingsPolicy::CheckMenuAction) means here.
    TC_GAME_API Result FromMenuAction(GameObjectSettingsPolicy::ActionResult result);

    // Error code as Lua scripts know it, e.g. "NOT_OWNED"; nullptr for Ok.
    TC_GAME_API char const* GetErrorCode(Result result);
}
