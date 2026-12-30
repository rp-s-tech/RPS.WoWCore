#include "RoleplayCollectionSpawnRuntime.h"
#include "DBCEnums.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecorStore.h"
#include <vector>

namespace RpsCollection::Spawn
{
    void ShowWmoMenu(Player& player, uint64 guid, RpsWorldDecor::Store::Record const& row)
    {
        // Type 43 does not reliably emit USE. Open the committed spawn's
        // normal settings menu, never search by model or nearest position.
        if (player.GetMapId() != row.Map || player.GetInstanceId() || !RpsWorldDecor::Active(player)
            || RpsWorldDecor::Editing(player) || !RpsWorldDecor::Store::CanUsePlacement(player, row))
            return;
        if (GameObject* go = player.GetMap()->GetGameObjectBySpawnId(guid))
            if (go->IsInWorld() && player.CanSeeOrDetect(go) && player.IsWithinDistInMap(go, 100.f))
                GameObjectSettingsAdapter::HandlePassiveWmoUse(&player, go);
    }

    static void RegisterSpawn(uint64 guid, uint32 goEntry, RpsWorldDecor::Store::Record const& row, float yaw)
    {
        GameObjectAuthor const author{ row.BnetAccountId, row.Owner };
        sGameObjectSettingsMgr.ApplyCommittedSpawn(guid, &author);
        GameObjectData& data = sObjectMgr->NewOrExistGameObjectData(guid);
        data.spawnId = guid;
        data.id = goEntry;
        data.mapId = row.Map;
        data.spawnPoint.Relocate(row.X, row.Y, row.Z, yaw);
        data.rotation = QuaternionData(row.RotX, row.RotY, row.RotZ, row.RotW);
        data.spawntimesecs = 300;
        data.spawnDifficulties = { DIFFICULTY_NONE };
        data.spawnGroupData = sObjectMgr->GetDefaultSpawnGroup();
        data.goState = GO_STATE_READY;
        data.animprogress = 255;
        data.size = row.Scale;
        data.visibility = 150.f;
        sObjectMgr->AddGameobjectToGrid(&data);
    }

    static bool RevealSpawn(Map* map, uint64 guid)
    {
        // The owner may have logged out or travelled away during the commit.
        // Unloaded grids will instantiate the normal spawn on their next load.
        auto const* data = sObjectMgr->GetGameObjectData(guid);
        if (!data)
            return false;
        if (!map || !map->IsGridLoaded(data->spawnPoint) || map->GetGameObjectBySpawnId(guid)
            || GameObject::CreateGameObjectFromDB(guid, map))
            return true;
        TC_LOG_ERROR("housing", "RPS collection: committed GO {} entry {} awaits grid reload on map {}", guid, data->id, data->mapId);
        return false;
    }

    void PublishSpawn(uint64 guid, uint32 goEntry, RpsWorldDecor::Store::Record const& row, float yaw)
    {
        // The spawn, author and layer rows have already committed in one
        // transaction. Never allocate another GUID or issue a second save.
        if (!IsWorldThread() || !GoLock::Busy(guid) || sObjectMgr->GetGameObjectData(guid))
        {
            TC_LOG_ERROR("housing", "RPS collection: cannot publish committed GO {} for decor {}", guid, row.Id);
            return;
        }

        RoleplayLayer::Context const context{ row.Phase, row.Layers };
        if (!sRoleplayPhaseMgr.ApplyCommittedGameObject(guid, row.Map, &context))
        {
            // Never expose a private spawn to the common world.
            TC_LOG_ERROR("housing", "RPS collection: committed GO {} has unavailable RP phase {} or layers {}, reload required",
                guid, row.Phase, row.Layers);
            return;
        }
        RegisterSpawn(guid, goEntry, row, yaw);
        RevealSpawn(sMapMgr->FindMap(row.Map, 0), guid);
    }

    static void RetireSpawn(Map* map, uint64 guid)
    {
        if (map)
        {
            // RemoveFromMap erases the spawn multimap entry and may release an
            // active object's grid lock via its GameObjectData. Keep data alive
            // until every instance has left the map.
            std::vector<GameObject*> instances;
            auto [first, end] = map->GetGameObjectBySpawnIdStore().equal_range(guid);
            for (; first != end; ++first)
                instances.push_back(first->second);
            for (GameObject* object : instances)
                if (!object->IsDestroyedObject())
                    map->RemoveFromMap(object, true);
        }
        sObjectMgr->DeleteGameObjectData(guid);
        sGameObjectSettingsMgr.ApplyCommittedSpawn(guid, nullptr);
    }

    void WithdrawSpawn(uint64 guid, uint32 mapId)
    {
        if (!IsWorldThread() || !GoLock::Busy(guid))
        {
            TC_LOG_ERROR("housing", "RPS collection: cannot withdraw committed GO {} without WORLD reservation", guid);
            return;
        }
        RetireSpawn(sMapMgr->FindMap(mapId, 0), guid);
        if (!sRoleplayPhaseMgr.ApplyCommittedGameObject(guid, mapId, nullptr))
            TC_LOG_ERROR("housing", "RPS collection: failed to unbind retired GO {} from RP phase cache", guid);
    }

    bool PublishGroup(std::vector<GroupMember> const& members)
    {
        if (!IsWorldThread() || members.empty())
            return false;
        auto const& root = members.front().Row;
        std::vector<uint64> ids;
        ids.reserve(members.size());
        for (auto const& part : members)
        {
            if (part.Row.Map != root.Map || part.Row.Phase != root.Phase || part.Row.Layers != root.Layers
                || sObjectMgr->GetGameObjectData(part.Guid))
                return false;
            ids.push_back(part.Guid);
        }

        RoleplayLayer::Context const context{ root.Phase, root.Layers };
        if (!sRoleplayPhaseMgr.ApplyCommittedGameObjects(ids, root.Map, &context))
            return false;

        // Register every spawn before any grid can request its neighbours.
        for (auto const& part : members)
            RegisterSpawn(part.Guid, part.Entry, part.Row, part.Yaw);
        Map* map = sMapMgr->FindMap(root.Map, 0);
        bool complete = true;
        for (uint64 guid : ids)
            if (!RevealSpawn(map, guid))
                complete = false;
        return complete;
    }

    bool WithdrawGroup(std::vector<GroupMember> const& members)
    {
        if (!IsWorldThread() || members.empty())
            return false;
        uint32 const mapId = members.front().Row.Map;
        std::vector<uint64> ids;
        ids.reserve(members.size());
        for (auto const& part : members)
        {
            if (part.Row.Map != mapId || !GoLock::Busy(part.Guid))
                return false;
            ids.push_back(part.Guid);
        }

        // Keep private contexts until the last object has left the map.
        Map* map = sMapMgr->FindMap(mapId, 0);
        for (uint64 guid : ids)
            RetireSpawn(map, guid);
        return sRoleplayPhaseMgr.ApplyCommittedGameObjects(ids, mapId, nullptr);
    }
}
