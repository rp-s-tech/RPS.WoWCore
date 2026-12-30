#ifndef RPS_ROLEPLAY_PROPERTY_ACCESS_POLICY_H
#define RPS_ROLEPLAY_PROPERTY_ACCESS_POLICY_H

#include "RoleplayPropertyMarket.h"
#include <string_view>

namespace RpsProperty::Market::AccessPolicy
{
    constexpr uint32 Everyone = 1, GroupOrRaid = 2, GuildMembers = 4, ServerKeysOnly = 8;
    constexpr uint32 MaxKeys = 64;

    struct Viewer
    {
        uint64 Character;
        bool SameGroup = false;
        bool SameGuild = false;
        bool StaffVisit = false;
    };

    inline bool ValidMask(uint8 status, uint32 mask)
    {
        if (status == Public)
            return mask == 0 || mask == Everyone || mask == ServerKeysOnly;
        return status == Owned && !(mask & ~(Everyone | GroupOrRaid | GuildMembers));
    }

    inline bool CanManage(Unit const& unit, uint64 actor, bool manageRoutes)
    {
        return actor && ((unit.Status == Owned && actor == unit.Owner) || (unit.Status == Public && manageRoutes));
    }

    inline bool ValidContract(Unit const& unit)
    {
        if (unit.Contract > 2 || unit.Status > Parked)
            return false;
        // A parked contract still belongs to the character, but its scene
        // and all previous grants have been released.
        if (unit.Status == Parked)
            return unit.Contract && unit.Owner && !unit.PropertyId && !unit.PaidUntil && !unit.Access && unit.Keys.empty();
        if (unit.Status != Owned)
            return unit.PaidUntil == 0;
        return unit.Contract == 0 ? unit.PaidUntil != 0 : unit.PaidUntil == 0;
    }

    // The starter grant flag controls new purchases only. An existing grant
    // remains a perpetual home when further grants are disabled.
    inline bool Available(Unit const& unit, bool interiorsEnabled, bool closing)
    {
        return !closing && ValidContract(unit) && (interiorsEnabled || (!unit.Contract && unit.Id == unit.TemplateId));
    }

    inline bool Expired(Unit const& unit, uint64 now)
    {
        return unit.Status == Owned && unit.Contract == 0 && unit.PaidUntil <= now;
    }

    inline bool ActiveKey(Unit const& unit, uint64 character, uint64 now)
    {
        auto it = unit.Keys.find(character);
        return it != unit.Keys.end() && (!it->second || it->second > now);
    }

    // Keys in a Unit snapshot belong to its current ownership generation only.
    // Re-evaluate the independent permissions on each admission and while the visitor is inside.
    inline std::string_view Reason(Unit const& unit, Viewer const& viewer, uint64 now)
    {
        if (!viewer.Character || !ValidContract(unit) || !ValidMask(unit.Status, unit.Access) || Expired(unit, now))
            return {};
        if (unit.Status == Owned)
        {
            if (!unit.Owner)
                return {};
            if (viewer.Character == unit.Owner)
                return "owner";
        }
        if (ActiveKey(unit, viewer.Character, now))
            return "key";
        if ((unit.Status == Public && unit.Access == 0) || (unit.Access & Everyone))
            return "public";
        if ((unit.Access & GroupOrRaid) && viewer.SameGroup)
            return "party";
        if ((unit.Access & GuildMembers) && viewer.SameGuild)
            return "guild";
        if (viewer.StaffVisit)
            return "staff";
        return {};
    }
}

#endif
