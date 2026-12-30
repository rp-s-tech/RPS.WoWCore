#include "RoleplayWorldView.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldPlotMap.h"
#include "WorldSession.h"

namespace RpsWorldDecor::View
{
    bool Eligible(Player const& p)
    {
        WorldSession* session = p.GetSession();
        return EnabledForWorld() && session && session->GetBattlenetAccountId()
            && session->HasHousingPlayerHouseEntity() && p.m_playerHouseInfoComponentData.has_value()
            && session->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS);
    }

    uint32 WireMap(WorldSession const& session, uint32 real)
    {
        // The normal login/transfer selects the client map for the entire visit.
        // Toggling world settings only creates/removes the local plot.
        if (session.UsesRpsWorldDistricts())
            if (uint32 alias = Plot::ClientMap(real))
                return alias;
        return real;
    }

    bool Ready(Player const& p)
    {
        return p.GetSession() && WireMap(*p.GetSession(), p.GetMapId()) != p.GetMapId();
    }
}
