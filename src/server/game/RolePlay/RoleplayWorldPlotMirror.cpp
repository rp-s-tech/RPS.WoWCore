#include "RoleplayWorldPlotMirror.h"
#include "GameTime.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "HousingNeighborhoodMirrorEntity.h"
#include "HousingPackets.h"
#include "Map.h"
#include "NeighborhoodMgr.h"
#include "Player.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldPlot.h"
#include "RoleplayWorldPlotMap.h"
#include "RoleplayWorldView.h"
#include "WorldSession.h"

namespace RpsWorldDecor::Plot
{
    namespace
    {
        // Reserve a distinct district for each world map. Its identity is
        // independent of the current visitor, plot center and Battle.net ID.
        constexpr uint64 WorldNeighborhoodBase = 0x52505300;

        ObjectGuid WorldNeighborhoodGuid(uint32 profile)
        {
            return NeighborhoodMgr::MakeNeighborhoodGuid(profile, true, WorldNeighborhoodBase + profile);
        }

        std::string NeighborhoodName(Player const& player)
        {
            if (char const* name = player.GetMap()->GetMapName(); name && *name)
                return name;
            return "Мир " + std::to_string(player.GetMapId());
        }

        ObjectGuid OwnerHouse(Player const& player)
        {
            return Housing::MakeHouseGuid(Profile(player.GetMapId()), player.GetSession()->GetBattlenetAccountId());
        }

        bool IsCurrent(Player const& player, ObjectGuid requested)
        {
            return !requested.IsEmpty() && player.GetSession() && player.IsInWorld()
                && !player.IsBeingTeleported() && View::Ready(player)
                && requested == NeighborhoodGuid(player);
        }
    }

    ObjectGuid NeighborhoodGuid(Player const& player)
    {
        uint32 const profile = Profile(player.GetMapId());
        return profile ? WorldNeighborhoodGuid(profile) : ObjectGuid::Empty;
    }

    bool IsSynthetic(ObjectGuid guid)
    {
        if (!EnabledForWorld() || guid.GetHigh() != HighGuid::Housing)
            return false;

        // Housing/4 (district) and Housing/3 (account house) encode the profile
        // differently. Compare the entire GUID, including the reserved counter.
        uint64 const high = guid.GetRawValue(1);
        uint32 const district = uint32((high >> 32) & 0xFFFF);
        if (district && IsWorldProfile(district) && guid == WorldNeighborhoodGuid(district))
            return true;

        uint32 const profile = uint32((high >> 15) & 0x3F);
        uint32 const account = uint32(guid.GetRawValue(0));
        return account && profile && IsWorldProfile(profile) && guid == Housing::MakeHouseGuid(profile, account);
    }

    bool SendName(Player& player, ObjectGuid requested)
    {
        if (!IsCurrent(player, requested))
            return false;

        WorldPackets::Housing::QueryNeighborhoodNameResponse name;
        name.NeighborhoodGuid = requested;
        name.NeighborhoodName = NeighborhoodName(player);
        name.Result = true;
        player.SendDirectMessage(name.Write());
        return true;
    }

    bool SendRoster(Player& player, ObjectGuid requested)
    {
        if (!SendName(player, requested))
            return false;

        // The neighborhood state uses the roster, independently of the mirror.
        // Only the house belongs to this resident. No charter or manager rights.
        WorldPackets::Neighborhood::NeighborhoodGetRosterResponse roster;
        roster.Result = static_cast<uint8>(HOUSING_RESULT_SUCCESS);
        roster.GroupNeighborhoodGuid = requested;
        roster.GroupOwnerGuid = ObjectGuid::Empty;
        roster.NeighborhoodName = NeighborhoodName(player);
        auto& member = roster.Members.emplace_back();
        member.PlayerGuid = player.GetGUID();
        member.BnetAccountGuid = player.GetSession()->GetBattlenetAccountGUID();
        if (Active(player))
        {
            member.HouseGuid = OwnerHouse(player);
            member.PlotIndex = MovingIndex;
            member.HouseLevel = 1;
        }
        else
            member.PlotIndex = INVALID_PLOT_INDEX;
        member.ResidentType = NEIGHBORHOOD_ROLE_RESIDENT;
        member.JoinTime = static_cast<uint32>(GameTime::GetGameTime());
        member.IsOnline = true;
        player.SendDirectMessage(roster.Write());
        return true;
    }

    void SendMirror(Player& player)
    {
        ObjectGuid const guid = NeighborhoodGuid(player);
        if (!SendRoster(player, guid))
            return;

        // Houses is indexed by plot number. Keep the unused prefix empty.
        HousingNeighborhoodMirrorEntity mirror(player.GetSession(), guid);
        mirror.SetName(NeighborhoodName(player));
        mirror.SetOwnerGUID(ObjectGuid::Empty);
        for (uint8 i = 0; i < MovingIndex; ++i)
            mirror.AddHouse(ObjectGuid::Empty, ObjectGuid::Empty);
        if (Active(player))
            mirror.AddHouse(OwnerHouse(player), player.GetGUID());
        else
            mirror.AddHouse(ObjectGuid::Empty, ObjectGuid::Empty);
        mirror.SendCreateToPlayer(&player);
    }
}
