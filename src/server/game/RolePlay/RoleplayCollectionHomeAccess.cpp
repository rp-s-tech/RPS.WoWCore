#include "RoleplayCollectionHomeAccess.h"
#include "MapManager.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyWmo.h"
#include "RoleplayServerCollection.h"
#include "WorldSession.h"

namespace RpsCollection::HomeAccess
{
    namespace Market = RpsProperty::Market;

    bool Resolve(Player& player, Scope& location, std::string& error)
    {
        location = {};
        error.clear();
        if (!IsWorldThread() || !HomesEnabled() || ResolveWorldMode(player) != WorldMode::Personal)
        {
            error = "Для работы с личной коллекцией в доме нужен личный режим.";
            return false;
        }

        auto const* visit = player.GetPropertyVisit();
        if (!player.IsInWorld() || player.IsBeingTeleported() || player.IsInCombat()
            || !visit || visit->Guest || visit->Preview || !visit->PropertyId
            || MapManager::GetMapPropertyId(player.FindMap()) != visit->PropertyId
            || !MapManager::CanEnterPropertyMap(player.FindMap(), &player))
        {
            error = "Коллекция доступна в своём доме после завершения перехода и вне боя.";
            return false;
        }

        uint64 const property = visit->PropertyId;
        auto const* record = RpsProperty::Lookup(property);
        if (!record || record->Owner != player.GetGUID().GetCounter()
            || record->Account != player.GetSession()->GetBattlenetAccountId() || record->MapId != player.GetMapId()
            || RpsProperty::IsClosing(property) || RpsProperty::Wmo::IsPending(property)
            || !Market::CanEdit(player, property) || !RpsProperty::CanVisit(player, *visit, false))
        {
            error = "Проверьте право владения домом и срок договора.";
            return false;
        }

        if (visit->UnitId)
        {
            auto const* unit = Market::Store::Get(visit->UnitId);
            if (!unit || Market::Store::Busy(visit->UnitId) || unit->Status != Market::Owned
                || unit->Owner != record->Owner || unit->PropertyId != property || unit->MapId != record->MapId
                || !unit->Generation || unit->Generation != visit->Generation)
            {
                error = "Договор изменился или ещё сохраняется. Повторите действие после проверки.";
                return false;
            }
        }
        // A standalone test property has no address or contract generation.
        else if (visit->Generation || visit->Source
            || !player.GetSession()->GetRBACData()->HasPermission(rbac::RBAC_PERM_COMMAND_RPS_HOME))
        {
            error = "Управление тестовым домом недоступно.";
            return false;
        }

        // Property instances have no persistent world phase or layers.
        location = { Area::House, property, record->MapId, visit->Generation, 0, 1, visit->UnitId };
        return true;
    }
}
