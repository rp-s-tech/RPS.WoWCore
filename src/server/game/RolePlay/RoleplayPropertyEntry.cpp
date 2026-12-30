#include "RoleplayPropertyEntry.h"

#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Housing.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayPropertyStore.h"
#include "WorldSession.h"
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace RpsProperty::Arrival
{
    namespace
    {
        std::mutex PointsLock;
        std::unordered_map<uint64, Position> Points;
        std::unordered_set<uint64> Pending;
        AsyncCallbackProcessor<TransactionCallback> Writes;
        bool Ready = false;
    }

    void Initialize()
    {
        if (!CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema=DATABASE() AND table_name='rps_property_entry'"))
        {
            TC_LOG_ERROR("housing", "RPS entry overrides disabled: missing rps_property_entry");
            return;
        }
        QueryResult rows = CharacterDatabase.Query("SELECT e.propertyId,e.posX,e.posY,e.posZ,e.orientation "
            "FROM (SELECT 1) marker LEFT JOIN rps_property_entry e ON TRUE");
        if (!rows)
        {
            TC_LOG_ERROR("housing", "RPS entry overrides disabled: apply characters/2026_12_27_00_rps_housing.sql");
            return;
        }
        do
        {
            Field* row = rows->Fetch();
            if (!row[0].IsNull())
                Points.emplace(row[0].GetUInt64(), Position(row[1].GetFloat(), row[2].GetFloat(), row[3].GetFloat(), row[4].GetFloat()));
        } while (rows->NextRow());
        Ready = true;
    }

    void Update()
    {
        Writes.ProcessReadyCallbacks();
    }

    void Forget(uint64 propertyId)
    {
        std::lock_guard lock(PointsLock);
        Points.erase(propertyId);
    }

    std::optional<Position> Get(uint64 propertyId)
    {
        std::lock_guard lock(PointsLock);
        if (auto it = Points.find(propertyId); it != Points.end())
            return it->second;
        return std::nullopt;
    }

    Position Destination(Housing const& house, uint64 unitId)
    {
        if (house.IsCustomPropertyInterior())
        {
            uint64 const id = house.GetPropertyId();
            if (auto point = Get(id); point && house.IsInsidePropertyInterior(*point))
                return *point;

            // A purchased copy inherits the builder's entrance until the new
            // owner sets a personal override. No inheritance from the seller.
            if (Market::Unit const* unit = unitId ? Market::Store::Get(unitId) : nullptr;
                unit && unit->PropertyId == id && unit->TemplateId != id)
                if (auto point = Get(unit->TemplateId); point && house.IsInsidePropertyInterior(*point))
                    return *point;
        }
        return house.GetInteriorEntryPosition();
    }

    void Set(Player& player, bool reset)
    {
        ChatHandler chat(player.GetSession());
        if (!Ready || !WmoEnabled())
            return chat.SendSysMessage("Изменение места входа на 5001 отключено.");

        uint64 const id = player.GetActivePropertyId();
        Visit const* visit = player.GetPropertyVisit();
        Housing const* house = id ? player.GetHousingByPropertyId(id) : nullptr;
        if (!visit || visit->Guest || visit->Preview || !house || !house->IsCustomPropertyInterior()
            || house->GetOwnerGuid() != player.GetGUID() || !player.IsInWorld() || player.IsBeingTeleported()
            || player.GetMapId() != MapManager::PropertyWmoMapId || !MapManager::CanEnterPropertyMap(player.FindMap(), &player)
            || !player.GetSession()->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_SET_ENTRY)
            || (!visit->UnitId && !player.GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RPS_HOME))
            || IsClosing(id) || !Market::CanEdit(player, id) || !CanVisit(player, *visit, false))
            return chat.SendSysMessage("Место входа может менять только владелец, находясь в своём доме на 5001.");

        Position const point = player.GetPosition();
        if (!reset && (!player.IsAlive() || player.GetTransport() || !house->IsInsidePropertyInterior(point)))
            return chat.SendSysMessage("Выберите место внутри комнаты, вне транспорта.");
        if (!Pending.insert(id).second)
            return chat.SendSysMessage("Дождитесь сохранения места входа.");

        auto tx = CharacterDatabase.BeginTransaction();
        if (reset)
            tx->PAppend("DELETE FROM rps_property_entry WHERE propertyId={}", id);
        else
            tx->PAppend("INSERT INTO rps_property_entry (propertyId,posX,posY,posZ,orientation) VALUES ({},{},{},{},{}) "
                "ON DUPLICATE KEY UPDATE posX=VALUES(posX),posY=VALUES(posY),posZ=VALUES(posZ),orientation=VALUES(orientation)",
                id, point.GetPositionX(), point.GetPositionY(), point.GetPositionZ(), point.GetOrientation());

        // A sale cannot retire the scene until the callback publishes the result.
        auto write = TrackWrite(id);
        Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [id, point, reset, owner = player.GetGUID(), write](bool success)
        {
            Pending.erase(id);
            if (success)
            {
                if (reset)
                    Forget(id);
                else
                {
                    std::lock_guard lock(PointsLock);
                    Points.insert_or_assign(id, point);
                }
            }
            if (Player* actor = ObjectAccessor::FindConnectedPlayer(owner); actor && actor->GetSession())
            {
                ChatHandler reply(actor->GetSession());
                if (!success)
                    return reply.SendSysMessage("Ошибка сохранения. Место входа не изменилось.");
                if (reset)
                    return reply.PSendSysMessage("Дом %llu. Восстановлен исходный вход.", id);
                reply.PSendSysMessage("Дом %llu. Место входа сохранено. X %.2f, Y %.2f, Z %.2f, направление %.3f.",
                    id, point.GetPositionX(), point.GetPositionY(), point.GetPositionZ(), point.GetOrientation());
            }
        });
    }
}
