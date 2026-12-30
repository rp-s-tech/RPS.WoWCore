#include "RoleplayCollectionGoView.h"
#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionModelPolicy.h"
#include "RoleplayWorldPlotMap.h"
#include "RealmList.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Map.h"
#include "MapManager.h"
#include "MeshObject.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayVisibilityContext.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include "SmoothPhasing.h"
#include "WorldSession.h"
#include <map>
#include <memory>

namespace RpsCollection::GoView
{
    namespace
    {
        namespace Render = RpsWorldDecor::Render;
        constexpr uint64 PickBit = uint64(1) << 47;
        bool Eligible(Player const& player, GameObject const& go)
        {
            return PermanentGoEnabled() && go.GetGOInfo()->IsWorldSettingsWmo && go.GetSpawnId() && go.GetSpawnId() < PickBit
                && go.GetWorldSettingsClickFacts() && !go.GetScriptId() && go.isSpawned() && IsPassiveWmo(*go.GetGOInfo())
                && GameObjectSettingsAdapter::CanSelectGo(player, go)
                && !GoLock::Busy(go.GetSpawnId()) && !RpsWorldDecor::Editing(player)
                && go.IsAtInteractDistance(player, float(GameObjectSettingsAdapter::MenuRange))
                && RpsWorldDecor::CanEdit(player, go.GetPosition());
        }

        struct View
        {
            ObjectGuid Owner;
            ObjectGuid Source;
            ObjectGuid Mesh;
            ObjectGuid Decor;
            uint64 Spawn;
            uint64 Serial;
            uint32 MapId;
            Position Origin;
            int64 Rotation;
            float Scale;
        };

        // The wire GUID identifies the spawn. Its private replacement and smooth
        // phasing are per viewer, including two GMs looking at the same wall.
        using ViewKey = std::pair<uint64, uint64>; // placement / pick ID, player counter
        std::map<ViewKey, View> Views;

        MeshObject* ResolveMesh(Map& map, View const& view)
        {
            MeshObject* mesh = map.GetMeshObject(view.Mesh);
            return mesh && mesh->IsInWorld() && mesh->GetPrivateObjectOwner() == view.Owner
                && mesh->HasHousingDecorData() && mesh->m_housingDecorData->DecorGUID == view.Decor ? mesh : nullptr;
        }

        GameObject* ResolveSource(Map& map, View const& view)
        {
            GameObject* source = map.GetGameObject(view.Source);
            if (!source || !source->IsInWorld() || source->GetSpawnId() != view.Spawn)
                return nullptr;
            auto const* phase = source->GetSmoothPhasing();
            auto const* info = phase ? phase->GetInfoForSeer(view.Owner) : nullptr;
            // Never undo a subsequent replacement installed by another system.
            return info && info->ReplaceObject == view.Mesh ? source : nullptr;
        }

        void Restore(uint64 id, View const& view, Player* player)
        {
            if (Map* map = sMapMgr->FindMap(view.MapId, 0))
            {
                if (MeshObject* mesh = ResolveMesh(*map, view))
                    map->RemoveFromMap(mesh, true);
                if (GameObject* source = ResolveSource(*map, view))
                {
                    source->GetSmoothPhasing()->ClearViewerDependentInfo(view.Owner);
                    if (player && player->GetGUID() == view.Owner && player->IsInWorld() && player->FindMap() == map
                        && !player->IsBeingTeleportedFar() && player->GetSession() && !player->GetSession()->PlayerLogout())
                        player->UpdateVisibilityOf(source);
                }
            }
            Render::UnregisterGoView(id);
        }

        void Close(uint64 owner, uint64 id, Player* player)
        {
            if (!IsWorldThread())
                return;
            auto it = Views.find({ id, owner });
            if (it == Views.end())
                return;
            auto node = Views.extract(it);
            Restore(id, node.mapped(), player);
        }
    }

    bool Visible(Player const& player, uint64 id)
    {
        if (!IsWorldThread() || !player.IsInWorld() || player.IsBeingTeleported()
            || (!(id & PickBit) && !CanEditPermanentGo(player)))
            return false;
        auto it = Views.find({ id, player.GetGUID().GetCounter() });
        if (it == Views.end())
            return false;
        View const& view = it->second;
        Map* map = player.FindMap();
        if (!map || map->GetId() != view.MapId || map->GetInstanceId() || player.GetGUID() != view.Owner
            || RpsWorldDecor::SessionId(player) != view.Serial)
            return false;

        GameObject* source = ResolveSource(*map, view);
        if ((id & PickBit) && (!source || !Eligible(player, *source) || source->GetExactDist(view.Origin) > .001f
            || source->GetPackedLocalRotation() != view.Rotation || source->GetObjectScale() != view.Scale))
            return false;
        if (id & PickBit)
        {
            auto const current = RoleplayVisibilityContext::ResolveContext(*source);
            auto const registered = Render::ContextFor(id);
            if (registered.PhaseId != current.PhaseId || registered.LayerMask != current.LayerMask
                || !current.Shares(RoleplayVisibilityContext::ResolveContext(player)))
                return false;
        }
        MeshObject* mesh = ResolveMesh(*map, view);
        return source && source->GetSmoothPhasing()->IsBeingReplacedForSeer(view.Owner) && !player.HaveAtClient(source)
            && mesh && mesh->GetAttachParentGUID() == Render::RoomGuid(view.Owner.GetCounter())
            && player.HaveAtClient(mesh) && player.CanSeeOrDetect(mesh, { .DistanceCheck = true });
    }

    bool Show(Player& player, GameObject& source, RpsWorldDecor::Store::Record const& row)
    {
        bool const pick = (row.Id & PickBit) != 0;
        if (!IsWorldThread() || !player.IsInWorld() || player.IsBeingTeleported()
            || !source.IsInWorld() || !source.GetSpawnId() || row.Owner != player.GetGUID().GetCounter()
            || !row.Id || !row.Entry || row.ParentId || Views.contains({ row.Id, row.Owner })
            || (pick ? row.Id != (PickBit | source.GetSpawnId()) || !Eligible(player, source) : !CanEditPermanentGo(player)))
            return false;

        Map* map = player.FindMap();
        ObjectGuid const owner = player.GetGUID();
        if (!map || map != source.FindMap() || map->GetInstanceId() || !map->IsWorldMap() || map->GetId() != row.Map
            || !map->IsGridLoaded(source.GetPosition()) || !player.HaveAtClient(&source)
            || !player.CanSeeOrDetect(&source, { .DistanceCheck = true }))
            return false;
        if (auto* phase = source.GetSmoothPhasing(); phase && phase->GetInfoForSeer(owner))
            return false;

        auto const context = RoleplayVisibilityContext::ResolveContext(source);
        Position const world = source.GetPosition();
        // A pick lives in the viewer's room while visibility stays tied to
        // the source's layers. Real edits still require an exact match.
        auto const roomContext = pick ? RoleplayVisibilityContext::ResolveContext(player) : context;
        if (pick && !roomContext.Shares(context))
            return false;
        auto const plot = RpsWorldDecor::ViewForPlacement(row.Owner, row.Map, roomContext.PhaseId, roomContext.LayerMask, world);
        ObjectGuid decor = Render::DecorGuid(row.Id, row.Entry);
        if (pick)
        {
            uint32 const client = RpsWorldDecor::Plot::ClientDecor(row.Entry);
            if (!client || RpsWorldDecor::Models::IsReserved(client))
                return false;
            decor = ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, client,
                0x6FFF000000000000ULL | row.Id);
        }
        if (!plot.Serial || plot.House.IsEmpty() || decor.IsEmpty() || !RpsWorldDecor::CanEdit(player, world)
            || context.PhaseId != row.Phase || context.LayerMask != row.Layers)
            return false;

        auto const* model = RpsWorldDecor::Models::Lookup(row.Entry);
        auto const* display = sGameObjectDisplayInfoStore.LookupEntry(source.GetDisplayId());
        auto const* info = source.GetGOInfo();
        if (row.GameObjectEntry != source.GetEntry() || !row.Service
            || !info || !model || model->ModelFileDataID <= 0
            || !display || display->FileDataID != model->ModelFileDataID)
            return false;
        bool const wmo = info->type == GAMEOBJECT_TYPE_PHASEABLE_MO;
        if ((!wmo && info->type != GAMEOBJECT_TYPE_GENERIC)
            || model->ModelType != (wmo ? HOUSING_DECOR_MODEL_TYPE_WMO : HOUSING_DECOR_MODEL_TYPE_M2))
            return false;

        ObjectGuid const room = Render::RoomGuid(row.Owner);
        std::unique_ptr<MeshObject> mesh(MeshObject::CreateMeshObject(map, plot.Local, source.GetLocalRotation(),
            source.GetObjectScale(), model->ModelFileDataID, wmo, room, 3, &world));
        if (!mesh || !Render::RegisterGoView(row.Id, context))
            return false;
        mesh->SetPrivateObjectOwner(owner);
        mesh->InitHousingDecorData(decor, plot.House, 0, room, DECOR_SOURCE_DEFERRED);
        Views.emplace(ViewKey{ row.Id, row.Owner }, View{ owner, source.GetGUID(), mesh->GetGUID(), decor, source.GetSpawnId(), plot.Serial, row.Map,
            world, source.GetPackedLocalRotation(), source.GetObjectScale() });

        SmoothPhasingInfo hidden;
        hidden.ReplaceObject = mesh->GetGUID();
        source.GetOrCreateSmoothPhasing()->SetViewerDependentInfo(owner, hidden);
        player.UpdateVisibilityOf(&source);
        if (!player.HaveAtClient(&source) && map->AddToMap(mesh.get()))
        {
            mesh.release();
            if (Visible(player, row.Id))
                return true;
        }
        Hide(player, row.Id);
        return false;
    }

    void Hide(Player& player, uint64 id)
    {
        Close(player.GetGUID().GetCounter(), id, &player);
    }

    void Drop(uint64 owner, uint64 id)
    {
        Close(owner, id, nullptr);
    }

    // Native phaseable WMOs do not reliably emit USE. Authorized viewers see
    // the same model as a private inspectable mesh, outside placement mode.
    void ShowPicks(Player& player, std::unordered_set<uint64>& picks)
    {
        namespace D = RpsWorldDecor;
        if (!IsWorldThread() || !PermanentGoEnabled() || !D::Models::Enabled() || D::Editing(player))
            return;
        Map& map = *player.GetMap();
        std::vector<ObjectGuid> candidates;
        for (ObjectGuid guid : player.m_clientGUIDs)
            if (guid.IsGameObject())
                if (auto* go = map.GetGameObject(guid); go && Eligible(player, *go))
                {
                    candidates.push_back(guid);
                    if (candidates.size() == 16)
                        break;
                }
        for (ObjectGuid guid : candidates)
        {
            auto* go = map.GetGameObject(guid);
            auto const* display = go ? sGameObjectDisplayInfoStore.LookupEntry(go->GetDisplayId()) : nullptr;
            if (!display || !display->FileDataID || display->FileDataID >= D::Models::FileBase)
                continue;
            D::Store::Record row;
            row.Entry = D::Models::FileBase + display->FileDataID;
            if (!D::Models::IsModel(row.Entry))
                continue;
            auto const ctx = RoleplayVisibilityContext::ResolveContext(*go);
            row.Id = PickBit | go->GetSpawnId();
            row.Owner = player.GetGUID().GetCounter();
            row.GameObjectEntry = go->GetEntry();
            row.Map = map.GetId();
            row.Phase = ctx.PhaseId;
            row.Layers = ctx.LayerMask;
            row.Service = true;
            D::Models::Send(*player.GetSession(), std::span<uint32 const>(&row.Entry, 1));
            if (Show(player, *go, row) && Visible(player, row.Id))
                picks.insert(row.Id);
        }
    }

    void Reveal(Player& player, uint64 spawn)
    {
        if (spawn && spawn < PickBit)
            Hide(player, PickBit | spawn);
    }

    bool Pick(Player& player, uint64 spawn)
    {
        if (!spawn || spawn >= PickBit || !Visible(player, PickBit | spawn))
            return false;
        auto* go = ResolveSource(*player.GetMap(), Views.at({ PickBit | spawn, player.GetGUID().GetCounter() }));
        return go && GameObjectSettingsAdapter::HandlePassiveWmoUse(&player, go);
    }

    PicksByViewer Sweep()
    {
        PicksByViewer picks;
        std::erase_if(Views, [&picks](auto const& entry)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(entry.second.Owner);
            if (player && Visible(*player, entry.first.first))
            {
                // Only real, currently visible WMO proxies. Edit previews use the lower ID range.
                if (entry.first.first & PickBit)
                    picks[entry.first.second].insert(entry.first.first);
                return false;
            }
            Restore(entry.first.first, entry.second, player);
            return true;
        });
        return picks;
    }
}
