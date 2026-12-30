#include "noble_next_gobblueprint_go_snapshot.h"
#include "../GobGroup/noble_next_gobgroup_mgr.h"
#include "Player.h"
#include "RoleplayCollectionBlueprintSnapshot.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGoSource.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include <algorithm>
#include <unordered_set>

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    namespace
    {
        namespace Spawn = RpsCollection::Spawn;
        namespace GoLock = RpsCollection::GoLock;
        namespace Collection = RpsCollection::World;
        using Row = RpsWorldDecor::Store::Record;

        bool Reject(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        // Same lock order as a group import. Read and copy on WORLD, then
        // release before the caller queues any asynchronous template write.
        class GroupRead
        {
        public:
            explicit GroupRead(std::vector<uint64> const& ids) : _ids(ids) { }
            GroupRead(GroupRead const&) = delete;
            GroupRead& operator=(GroupRead const&) = delete;

            bool Acquire(std::string& error)
            {
                for (uint64 id : _ids)
                {
                    if (!GoLock::Acquire(id))
                        return Reject(error, "Участник группы занят. Дождитесь сохранения правок.");
                    ++_locked;
                }
                _reserved = GobGroupMgr::Instance().ReserveCollectionGroup(_ids, false, error);
                return _reserved;
            }

            ~GroupRead()
            {
                if (_reserved)
                    GobGroupMgr::Instance().ReleaseCollectionGroup(_ids);
                for (size_t i = 0; i < _locked; ++i)
                    GoLock::Release(_ids[i]);
            }

        private:
            std::vector<uint64> const& _ids;
            size_t _locked = 0;
            bool _reserved = false;
        };

        bool SameMembers(std::vector<uint64> const& ids, std::vector<Row> const& rows)
        {
            if (rows.size() != ids.size() || rows.front().SpawnGuid != ids.front())
                return false;
            std::unordered_set<uint64> remaining(ids.begin(), ids.end());
            for (Row const& row : rows)
                if (!remaining.erase(row.SpawnGuid) || Spawn::PlacementId(row.SpawnGuid) != row.Id)
                    return false;
            return remaining.empty();
        }
    }

    bool SnapshotGo(Player& player, uint64 guid, std::vector<Row>& rows, std::string& error)
    {
        rows.clear();
        error.clear();
        if (!RpsCollection::IsWorldThread() || !Spawn::GroupsEnabled() || !RpsCollection::CanConvert(player))
            return Reject(error, "Проверьте доступ к конвертации GO и настройку SpawnGroups.");

        std::vector<uint64> ids;
        if (!guid || !GobGroupMgr::Instance().TryGetGroupSpawnIds(guid, ids)
            || ids.size() < 2 || ids.size() > GOBGROUP_MAX_MEMBERS || std::ranges::find(ids, guid) == ids.end())
            return Reject(error, "Укажите GUID спавна из группы от 2 до 128 объектов вместе с корнем.");

        std::vector<Row> snapshot;
        uint64 const selected = Spawn::PlacementId(guid);
        if (selected)
        {
            if (!RpsCollection::Blueprint::Snapshot(player, selected, true, snapshot, error))
                return false;
            if (!SameMembers(ids, snapshot))
                return Reject(error, "Группа GO и исходное дерево декора различаются. Проверьте состав группы.");
        }
        else
        {
            if (!RpsCollection::CanEditPermanentGo(player) || std::ranges::any_of(ids, Spawn::Bound))
                return Reject(error, "Для обычной группы GO включите .gm on. Смешанные группы недоступны.");
            // GobGroup itself is flat. Give an ordinary group a stable order
            // independent of hash iteration and attach each child to the root.
            std::sort(ids.begin() + 1, ids.end());
            snapshot.reserve(ids.size());
            for (uint64 id : ids)
            {
                Row& row = snapshot.emplace_back();
                row.SpawnGuid = row.Id = id;
                row.ParentId = id == ids.front() ? 0 : ids.front();
            }
        }

        GroupRead guard(ids);
        if (!guard.Acquire(error))
            return false;
        auto const scope = sRoleplayPhaseMgr.GetPlayerContext(player.GetGUID().GetCounter(), player.GetMapId());
        for (Row& row : snapshot)
        {
            uint64 const id = row.SpawnGuid;
            if (sRoleplayPhaseMgr.HasPendingGameObjectLayer(id))
                return Reject(error, "Дождитесь сохранения слоёв объекта.");
            Row live;
            if (!RpsCollection::GoSource::ResolveImport(player, id, live, error, selected ? row.Entry : 0, true))
            {
                error = "GO " + std::to_string(id) + ". " + error;
                return false;
            }
            if (live.Phase != scope.PhaseId || live.Layers != scope.LayerMask
                || player.GetExactDist(live.X, live.Y, live.Z) > 100.f || !RpsWorldDecor::Render::Supports(live.Entry))
                return Reject(error, "Проверьте доступность моделей, фазу и слои всех объектов в пределах 100 м.");
            if (selected)
            {
                auto const pair = Collection::InspectPair(row);
                if (pair.Status != Collection::PairStatus::Ready || pair.Go != live.GameObjectEntry
                    || pair.Version != row.GameObjectPairVersion || row.GameObjectEntry != live.GameObjectEntry
                    || row.Entry != live.Entry || row.Owner != live.Owner || row.BnetAccountId != live.BnetAccountId
                    || row.Map != live.Map || row.Phase != live.Phase || row.Layers != live.Layers || row.Service != live.Service)
                    return Reject(error, "Изменилась привязка GO к декору. Проверьте модель, владельца и режим.");
                // The linked placement stores the pre-export pose. ResolveImport
                // supplied the current pose, including any GobGroup transforms.
                live.Dyes = row.Dyes;
                live.Revision = row.Revision;
                live.GameObjectPairVersion = row.GameObjectPairVersion;
            }
            else
            {
                auto const pair = Collection::FindStaffPair(live.Entry, live.GameObjectEntry, 0);
                if (!pair.Enabled)
                    return Reject(error, "Нет однозначной служебной пары GO и декора для этой модели.");
                live.GameObjectPairVersion = pair.Version;
            }
            live.Id = row.Id;
            live.ParentId = row.ParentId;
            live.SpawnGuid = id;
            row = live;
        }
        rows.swap(snapshot);
        return true;
    }
}
