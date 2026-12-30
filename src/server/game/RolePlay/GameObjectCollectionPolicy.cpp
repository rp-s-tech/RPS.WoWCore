#include "GameObjectCollectionPolicy.h"
#include "StringConvert.h"
#include "Util.h"

#include <algorithm>
#include <cmath>

namespace
{
    std::string_view Trim(std::string_view text)
    {
        std::size_t const first = text.find_first_not_of(' ');
        if (first == std::string_view::npos)
            return {};

        return text.substr(first, text.find_last_not_of(' ') - first + 1);
    }

    // False for NaN and infinity too.
    bool IsWithin(float value, float min, float max)
    {
        return std::isfinite(value) && value >= min && value <= max;
    }
}

namespace GameObjectCollectionPolicy
{
    Result CheckItem(GameObjectCollection::ItemFacts const& item, TypeSet const& allowedTypes)
    {
        if (!item.Exists)
            return Result::BadValue;

        if (!GameObjectSettingsPolicy::IsTypeAllowed(allowedTypes, item.Type))
            return Result::TypeNotAllowed;

        if (!item.HasModel)
            return Result::NoModel;

        return Result::Ok;
    }

    bool IsPlaceAllowed(GameObjectCollection::PlaceFacts const& place)
    {
        if (place.Instanced || place.Housing || place.MapId == GameObjectSettingsPolicy::HousingMapId)
            return false;

        return !place.RpPhaseId || place.CanEditRpPhase;
    }

    bool IsFinite(GameObjectCollection::Point const& point)
    {
        return std::isfinite(point.X) && std::isfinite(point.Y) && std::isfinite(point.Z);
    }

    bool IsWithinPlaceDistance(GameObjectCollection::Point const& actor, GameObjectCollection::Point const& point)
    {
        if (!IsFinite(actor) || !IsFinite(point))
            return false;

        // In double: the squares of far apart coordinates do not fit a float.
        double const dx = double(point.X) - actor.X;
        double const dy = double(point.Y) - actor.Y;
        double const dz = double(point.Z) - actor.Z;
        double const limit = double(MaxPlaceDistance) + PlaceDistanceTolerance;
        return dx * dx + dy * dy + dz * dz <= limit * limit;
    }

    bool IsValidScale(float scale)
    {
        return IsWithin(scale, MinScale, MaxScale);
    }

    bool IsValidStep(float step)
    {
        return IsWithin(step, MinStep, MaxStep);
    }

    bool IsValidRotationDelta(float degrees)
    {
        return IsWithin(degrees, -MaxRotationDelta, MaxRotationDelta);
    }

    Optional<Direction> ParseDirection(std::string_view text)
    {
        if (text == "F")
            return Direction::Forward;
        if (text == "B")
            return Direction::Back;
        if (text == "L")
            return Direction::Left;
        if (text == "R")
            return Direction::Right;
        if (text == "UP")
            return Direction::Up;
        if (text == "DOWN")
            return Direction::Down;

        return {};
    }

    GameObjectCollection::Point Nudge(GameObjectCollection::Point const& from, float facing, Direction direction, float step)
    {
        GameObjectCollection::Point to = from;
        switch (direction)
        {
            case Direction::Forward:
                to.X += step * std::cos(facing);
                to.Y += step * std::sin(facing);
                break;
            case Direction::Back:
                to.X -= step * std::cos(facing);
                to.Y -= step * std::sin(facing);
                break;
            // Orientation grows counterclockwise, so left of the facing is +90 degrees.
            case Direction::Left:
                to.X -= step * std::sin(facing);
                to.Y += step * std::cos(facing);
                break;
            case Direction::Right:
                to.X += step * std::sin(facing);
                to.Y -= step * std::cos(facing);
                break;
            case Direction::Up:
                to.Z += step;
                break;
            case Direction::Down:
                to.Z -= step;
                break;
        }
        return to;
    }

    std::vector<std::pair<uint32, uint32>> ParseStarterSet(std::string_view list)
    {
        std::vector<std::pair<uint32, uint32>> items;
        for (std::string_view token : Trinity::Tokenize(list, ';', false))
        {
            std::size_t const colon = token.find(':');
            if (colon == std::string_view::npos)
                continue;

            Optional<uint32> const entry = Trinity::StringTo<uint32>(Trim(token.substr(0, colon)));
            Optional<uint32> const count = Trinity::StringTo<uint32>(Trim(token.substr(colon + 1)));
            if (!entry || !*entry || !count || !*count || *count > MaxQuantity)
                continue;

            if (std::ranges::none_of(items, [&](auto const& item) { return item.first == *entry; }))
                items.emplace_back(*entry, *count);
        }
        return items;
    }

    Result FromMenuAction(GameObjectSettingsPolicy::ActionResult result)
    {
        switch (result)
        {
            case GameObjectSettingsPolicy::ActionResult::Ok:
                return Result::Ok;
            case GameObjectSettingsPolicy::ActionResult::NoMode:
                return Result::NoMode;
            case GameObjectSettingsPolicy::ActionResult::NotAuthor:
                return Result::NotAuthor;
            case GameObjectSettingsPolicy::ActionResult::TypeNotAllowed:
                return Result::TypeNotAllowed;
            default:
                break;
        }

        return Result::NoTarget;
    }

    char const* GetErrorCode(Result result)
    {
        switch (result)
        {
            case Result::Ok:
                break;
            case Result::NoMode:
                return "NO_MODE";
            case Result::NoTarget:
                return "NO_TARGET";
            case Result::NotAuthor:
                return "NOT_AUTHOR";
            case Result::TypeNotAllowed:
                return "TYPE_NOT_ALLOWED";
            case Result::NotOwned:
                return "NOT_OWNED";
            case Result::BadPlace:
                return "BAD_PLACE";
            case Result::TooFar:
                return "TOO_FAR";
            case Result::Limit:
                return "LIMIT";
            case Result::TooFast:
                return "TOO_FAST";
            case Result::BadValue:
                return "BAD_VALUE";
            case Result::NoModel:
                return "NO_MODEL";
            case Result::DbError:
                return "DB_ERROR";
            case Result::Disabled:
                return "COLLECTION_DISABLED";
        }

        return nullptr;
    }
}
