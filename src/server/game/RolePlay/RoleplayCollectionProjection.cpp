#include "RoleplayCollectionProjection.h"
#include "GameObject.h"
#include "GameObjectModel.h"
#include "GridDefines.h"
#include "Map.h"
#include "MapManager.h"
#include "PhasingHandler.h"
#include "Player.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayVisibilityContext.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>

namespace RpsCollection::Projection
{
    namespace
    {
        using RpsWorldDecor::Store::Record;

        struct Identity
        {
            uint64 Placement = 0;
            RoleplayLayer::Context Context;
        };

        // Published once, before Create can run any hooks. A grid unload destroys
        // the mark with its GO. MAP never reads the WORLD index below.
        std::string const IdentityKey = "RpsGoProjection";

        struct Live
        {
            ObjectGuid Guid;
            uint32 MapId;
            uint64 Revision;
        };

        std::unordered_map<uint64, Live> Shown;

        GameObject* Resolve(Map& map, Live const& live, uint64 id)
        {
            if (map.GetId() != live.MapId || map.GetInstanceId())
                return nullptr;
            GameObject* object = map.GetGameObject(live.Guid);
            return object && object->IsInWorld() && !object->GetSpawnId() && Id(*object) == id ? object : nullptr;
        }

        bool Valid(Map const& map, Record const& row)
        {
            if (!row.Id || !row.Owner || !row.Revision || !row.Entry || !row.GameObjectEntry || !row.GameObjectPairVersion
                || !row.Layers || row.ParentId || row.Unmanaged || map.GetId() != row.Map
                || !map.IsWorldMap() || map.GetInstanceId() || !Trinity::IsValidMapCoord(row.X, row.Y, row.Z)
                || !map.IsGridLoaded(row.X, row.Y) || !(row.Scale >= 0.1f && row.Scale <= 3.f))
                return false;
            if (!row.Service)
                return World::CanProject(row.Entry, row.GameObjectEntry, row.GameObjectPairVersion);
            if (RpsWorldDecor::Models::IsReserved(row.Entry) && row.Dyes != RpsWorldDecor::Dyes::Slots{})
                return false;

            // Revalidate the exact staff pin on every show, including grid
            // reloads. This projection never owns a persistent spawn.
            Pair const pair = World::FindStaffPair(row.Entry, row.GameObjectEntry, row.GameObjectPairVersion);
            return pair.Enabled && pair.Decor == row.Entry && pair.Go == row.GameObjectEntry
                && pair.Version == row.GameObjectPairVersion && pair.Version == StaffPairVersion(pair.File);
        }
    }

    uint64 Id(GameObject const& object)
    {
        return object.Variables.GetValue<Identity>(IdentityKey).Placement;
    }

    bool IsManaged(GameObject const& object)
    {
        return !object.GetSpawnId() && object.Variables.Exist(IdentityKey);
    }

    Optional<RoleplayLayer::Context> ContextFor(GameObject const& object)
    {
        Identity const identity = object.Variables.GetValue<Identity>(IdentityKey);
        if (!identity.Placement)
            return {};
        return identity.Context;
    }

    struct Factory
    {
        static bool Create(GameObject& object, Map& map, Record const& row)
        {
            float const norm = row.RotX * row.RotX + row.RotY * row.RotY + row.RotZ * row.RotZ + row.RotW * row.RotW;
            if (!std::isfinite(norm) || std::abs(norm - 1.f) >= 0.001f)
                return false;
            float const length = std::sqrt(norm);
            QuaternionData const rotation(row.RotX / length, row.RotY / length, row.RotZ / length, row.RotW / length);
            float yaw, pitch, roll;
            rotation.toEulerAnglesZYX(yaw, pitch, roll);
            Position const position(row.X, row.Y, row.Z, yaw);

            object.Variables.Set(IdentityKey, Identity{ row.Id, { row.Phase, row.Layers } });
            if (!object.Create(row.GameObjectEntry, &map, InitialPhaseShift(), position, rotation, 255, GO_STATE_READY,
                0, false, 0, row.Scale, map.GetVisibilityRange()))
                return false;

            // Create can register a GUID before AddToMap. Projection lifetime is local to the grid.
            map.RemoveInfiniteGameObject(object.GetGUID());
            if (object.GetEntry() != row.GameObjectEntry || object.GetSpawnId())
                return false;

            // The collision tree checks native phases only. A model registered there
            // could block line of sight or movement for players in other RP layers.
            object.m_model.reset();
            object.SetFlag(GO_FLAG_NOT_SELECTABLE);
            return true;
        }
    };

    void Hide(uint64 id)
    {
        if (!IsWorldThread())
            return;

        auto node = Shown.extract(id);
        if (!node)
            return;
        Live const& live = node.mapped();
        if (Map* map = sMapMgr->FindMap(live.MapId, 0))
            if (GameObject* object = Resolve(*map, live, id))
                map->RemoveFromMap(object, true);
    }

    bool Show(Map& map, Record const& row)
    {
        if (!IsWorldThread())
            return false;
        if (!Enabled() || !Valid(map, row))
        {
            Hide(row.Id);
            return false;
        }

        if (auto it = Shown.find(row.Id); it != Shown.end())
        {
            if (it->second.Revision == row.Revision)
                if (GameObject* object = Resolve(map, it->second, row.Id); object && object->GetEntry() == row.GameObjectEntry)
                    return true;

            // Replace the stationary GO on pose revisions, even within the same cell.
            // A grid reload can also require a replacement with an unchanged revision.
            Hide(row.Id);
        }

        auto object = std::make_unique<GameObject>();
        if (!Factory::Create(*object, map, row) || !map.AddToMap(object.get()))
            return false;

        Shown.emplace(row.Id, Live{ object->GetGUID(), row.Map, row.Revision });
        object.release();
        return true;
    }

    bool VisibleTo(Player const& player, Record const& row)
    {
        if (!IsWorldThread() || !player.IsInWorld() || player.IsBeingTeleported())
            return false;
        Map* map = player.FindMap();
        auto it = Shown.find(row.Id);
        if (!map || it == Shown.end() || it->second.Revision != row.Revision || map->GetId() != row.Map
            || (row.Service && !Valid(*map, row))
            || !RoleplayVisibilityContext::ResolveContext(player).Shares({ row.Phase, row.Layers }))
            return false;

        GameObject* object = Resolve(*map, it->second, row.Id);
        return object && object->GetEntry() == row.GameObjectEntry && player.HaveAtClient(object)
            && player.CanSeeOrDetect(object, { .DistanceCheck = true });
    }
}
