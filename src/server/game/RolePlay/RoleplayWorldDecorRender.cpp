#include "RoleplayWorldDecorRender.h"
#include "RoleplayCollectionGoView.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionProjection.h"
#include "RoleplayWorldDecorGraph.h"
#include "RoleplayWorldDecorMoveUpdate.h"
#include "RoleplayWorldDecorStore.h"

#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "GridDefines.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "MeshObject.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RealmList.h"
#include "RoleplayVisibilityContext.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlot.h"
#include "RoleplayWorldPlotMap.h"
#include "SmoothPhasing.h"
#include "UpdateData.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <array>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace RpsWorldDecor::Render
{
    namespace
    {
        constexpr uint64 DecorPrefix = 0x6FFF000000000000ULL;
        constexpr uint64 IdMask = (uint64(1) << 47) - 1;
        constexpr uint64 HousePrefix = uint64(1) << 48;

        struct Live
        {
            ObjectGuid Mesh;
            uint32 MapId;
            uint64 Owner;
            uint64 Revision;
            ObjectGuid EditorMesh;
            uint64 Serial;
            bool Reparented = false;
            bool Resized = false;

            // Projection owns the GO's runtime GUID. Both forms share the
            // placement index and are swept together when the last viewer leaves.
            bool IsGameObject() const { return Mesh.IsEmpty(); }
        };

        // Grid unload can destroy a mesh at any time between WORLD updates.
        // Retain only its identity. The visibility path also runs on MAP threads.
        std::unordered_map<uint64, Live> Visible;
        std::shared_mutex ContextLock;
        std::unordered_map<uint64, RoleplayLayer::Context> Contexts;
        // A WMO pick GUID is stable across viewers. Share only the immutable
        // source context, never the private mesh or a real edit reservation.
        std::unordered_map<uint64, std::size_t> PickViewers;

        int32 Model(HouseDecorData const* data)
        {
            if (!data)
                return 0;
            if (data->ModelFileDataID > 0)
                return data->ModelFileDataID;
            if (data->GameObjectID > 0)
                if (auto const* go = sObjectMgr->GetGameObjectTemplate(data->GameObjectID))
                    if (auto const* display = sGameObjectDisplayInfoStore.LookupEntry(go->displayId))
                        return display->FileDataID;
            return 0;
        }

        MeshObject* Resolve(Map* map, ObjectGuid guid, uint64 id)
        {
            if (map && !guid.IsEmpty())
                if (MeshObject* mesh = map->GetMeshObject(guid); mesh && mesh->HasHousingDecorData()
                    && Id(mesh->m_housingDecorData->DecorGUID) == id)
                    return mesh;
            return nullptr;
        }

        void Discard(uint64 id, Live const& live)
        {
            if (live.IsGameObject())
                return RpsCollection::Projection::Hide(id);
            Map* map = sMapMgr->FindMap(live.MapId, 0);
            for (ObjectGuid guid : { live.EditorMesh, live.Mesh })
                if (MeshObject* mesh = Resolve(map, guid, id))
                    map->RemoveFromMap(mesh, true);
            std::unique_lock lock(ContextLock);
            Contexts.erase(id);
        }

        void Hide(uint64 id)
        {
            if (auto itr = Visible.find(id); itr != Visible.end())
            {
                Discard(id, itr->second);
                Visible.erase(itr);
            }
        }

        ObjectGuid PublicHouse(uint64 owner)
        {
            // Never match a character's editable BNet house, even on the same account.
            return ObjectGuid::Create<HighGuid::Housing>(3, 63, 7, HousePrefix | owner);
        }

        void SyncDyes(MeshObject& mesh, Store::Record const& row)
        {
            // InitHousingDecorData creates PersistedData. An absent DyeSlots
            // represents the default palette, including after a reset.
            std::array<uint32, 3> current{};
            if (auto const& slots = mesh.m_housingDecorData->PersistedData->DyeSlots; slots.has_value())
                for (std::size_t i = 0; i < current.size(); ++i)
                    current[i] = uint32(slots->DyeColorID[i]);
            if (current != row.Dyes)
                mesh.SetHousingDecorDyeSlots(row.Dyes);
        }

        void MoveMesh(MeshObject& mesh, Position const& world, Position const& local, QuaternionData const& rot, float scale)
        {
            // A dye-only revision needs neither a pose delta nor a visibility pass.
            if (mesh.GetExactDistSq(&world) == 0.f && mesh.GetLocalPosition().GetExactDistSq(&local) == 0.f
                && mesh.GetLocalRotation() == rot && mesh.GetLocalScale() == scale)
                return;
            mesh.Relocate(world);
            mesh.UpdatePositionData();
            mesh.UpdateLocalTransform(local, rot, scale);
            mesh.UpdateObjectVisibility();
        }

        struct EditorFrame
        {
            ObjectGuid Anchor;
            Position Local;
            QuaternionData Rotation;
        };

        // FHousingDecor_C still belongs to the plot room. Only the mirrored
        // transform attaches to the support's private MeshObject, so the client
        // can preview the whole stack before sending a single MOVE for its root.
        EditorFrame FrameFor(Map& map, Store::Record const& row, PlacementView const& view, QuaternionData const& worldRot)
        {
            EditorFrame room{ RoomGuid(row.Owner), view.Local, worldRot };
            if (!view.Serial || !row.ParentId)
                return room;

            auto const* link = Store::Attachment(row.Id);
            auto const* parent = Store::Lookup(row.ParentId);
            auto it = Visible.find(row.ParentId);
            if (!link || link->ParentId != row.ParentId || !parent || !Graph::SameScope(*parent, row) || it == Visible.end())
                return room;

            // A support leaving the grid can still be in the client's GUID set
            // until the end of this batch. Check the owner's current range too.
            Live const& live = it->second;
            Player* owner = map.GetPlayer(ObjectGuid::Create<HighGuid::Player>(row.Owner));
            if (live.Serial != view.Serial || !owner || !EditorModel(*owner, *parent))
                return room;

            // The store measures offsets in yards. The client transforms XYZ
            // through the scaled support, but each mesh has its own size.
            double const scale = parent->Scale;
            return { live.EditorMesh, Position(float(link->X / scale), float(link->Y / scale), float(link->Z / scale)),
                QuaternionData(float(link->RotX), float(link->RotY), float(link->RotZ), float(link->RotW)) };
        }

        void MoveEditor(Live& live, MeshObject& editor, Store::Record const& row, Position const& world, EditorFrame const& frame)
        {
            // A cell crossing can replace the support before another MOVE
            // arrives. Preserve unsent changes until the mesh delta is cleared.
            if (!editor.m_mirroredPositionData->GetChangesMask().IsAnySet())
                live.Reparented = live.Resized = false;
            if (editor.GetLocalScale() != row.Scale)
                live.Resized = true;
            if (editor.GetAttachParentGUID() != frame.Anchor)
            {
                live.Reparented = true;
                editor.SetAttachParentGUID(frame.Anchor);
                TC_LOG_DEBUG("housing", "RPS world decor: rebind object {} parent={} anchor={} local {} world {}",
                    row.Id, row.ParentId, frame.Anchor.ToString(), frame.Local.ToString(), world.ToString());
            }
            MoveMesh(editor, world, frame.Local, frame.Rotation, row.Scale);
        }

        // The room exists only on the owner's client. Other players can
        // have the same room GUID at a different origin, or no room at all.
        // Keep their public mesh stable when the owner opens or closes a plot.
        void SyncEditor(Map& map, Live& live, MeshObject& mesh, Store::Record const& row, PlacementView const& view,
            EditorFrame const& frame)
        {
            if (MeshObject* old = Resolve(&map, live.EditorMesh, row.Id))
                map.RemoveFromMap(old, true);
            live.EditorMesh = ObjectGuid::Empty;
            live.Serial = 0;
            live.Reparented = live.Resized = false;
            ObjectGuid const owner = ObjectGuid::Create<HighGuid::Player>(row.Owner);
            SmoothPhasing* visibility = mesh.GetOrCreateSmoothPhasing();
            if (view.Serial)
            {
                ObjectGuid const room = RoomGuid(row.Owner);
                Position const world(row.X, row.Y, row.Z);
                std::unique_ptr<MeshObject> editor(MeshObject::CreateMeshObject(&map, frame.Local, frame.Rotation,
                    row.Scale, mesh.GetFileDataID(), mesh.m_meshObjectData->IsWMO, frame.Anchor, 3, &world));
                if (editor)
                {
                    editor->SetPrivateObjectOwner(owner);
                    editor->InitHousingDecorData(DecorGuid(row.Id, row.Entry), view.House, 0, room, DECOR_SOURCE_DEFERRED);
                    SyncDyes(*editor, row);
                    if (!visibility->IsBeingReplacedForSeer(owner))
                    {
                        visibility->SetViewerDependentInfo(owner, {});
                        mesh.UpdateObjectVisibility();
                    }
                    if (map.AddToMap(editor.get()))
                    {
                        live.EditorMesh = editor->GetGUID();
                        live.Serial = view.Serial;
                        TC_LOG_DEBUG("housing", "RPS world decor: object {} editor {} room {} local {} world {} session {} parent={} anchor={} mesh={}",
                            row.Id, owner.ToString(), room.ToString(), frame.Local.ToString(), world.ToString(), view.Serial,
                            row.ParentId, frame.Anchor.ToString(), live.EditorMesh.ToString());
                        editor.release();
                        return;
                    }
                }
                TC_LOG_ERROR("housing", "RPS world decor {} could not attach to editor {}", row.Id, row.Owner);
            }
            // Also restore the public object if private creation failed.
            visibility->ClearViewerDependentInfo(owner);
            mesh.UpdateObjectVisibility();
        }

        void Show(Map& map, Store::Record const& row)
        {
            if (row.SpawnGuid)
            {
                Hide(row.Id);
                return;
            }
            auto itr = Visible.find(row.Id);
            if (itr != Visible.end() && itr->second.IsGameObject() != (row.GameObjectEntry != 0))
            {
                Discard(row.Id, itr->second);
                Visible.erase(itr);
                itr = Visible.end();
            }
            if (row.GameObjectEntry)
            {
                // A grid unload can invalidate a GO without changing the store revision.
                if (RpsCollection::Projection::Show(map, row))
                    Visible.insert_or_assign(row.Id, Live{ {}, row.Map, row.Owner, row.Revision, {}, 0 });
                else
                    Hide(row.Id);
                return;
            }

            // Spectators and the server grid always use committed world poses.
            Position const pos(row.X, row.Y, row.Z);
            QuaternionData const rot(row.RotX, row.RotY, row.RotZ, row.RotW);
            PlacementView view = ViewForPlacement(row.Owner, row.Map, row.Phase, row.Layers, pos);
            if (view.Serial)
            {
                Player* owner = map.GetPlayer(ObjectGuid::Create<HighGuid::Player>(row.Owner));
                // Keep filtered supports in the scene. Children that remain
                // selectable bind to the room until the support is editable again.
                if (!owner || !GameObjectSettingsAdapter::AcceptDecor(*owner, row.Entry)
                    || ((RpsCollection::Enabled() || Models::IsReserved(row.Entry)) && !Store::CanUsePlacement(*owner, row)))
                    view = {};
            }
            EditorFrame const frame = FrameFor(map, row, view, rot);
            if (itr != Visible.end())
            {
                Live& live = itr->second;
                if (live.MapId == row.Map && live.Owner == row.Owner)
                {
                    MeshObject* mesh = Resolve(&map, live.Mesh, row.Id);
                    MeshObject* editor = Resolve(&map, live.EditorMesh, row.Id);
                    if (mesh && live.Revision == row.Revision)
                    {
                        if (live.Serial != view.Serial || (view.Serial && !editor))
                            SyncEditor(map, live, *mesh, row, view, frame);
                        // Grid reload or entering/leaving visibility can replace the
                        // support mesh without changing this child's revision.
                        else if (editor && editor->GetAttachParentGUID() != frame.Anchor)
                            MoveEditor(live, *editor, row, pos, frame);
                        return;
                    }
                    if (mesh && live.Serial == view.Serial && (!view.Serial || editor))
                    {
                        // Preserve the selection on a drag. A cell crossing
                        // requires a new grid registration for both views.
                        if (Trinity::ComputeCellCoord(row.X, row.Y) == Trinity::ComputeCellCoord(mesh->GetPositionX(), mesh->GetPositionY()))
                        {
                            SyncDyes(*mesh, row);
                            MoveMesh(*mesh, pos, pos, rot, row.Scale);
                            if (editor)
                            {
                                SyncDyes(*editor, row);
                                MoveEditor(live, *editor, row, pos, frame);
                            }
                            live.Revision = row.Revision;
                            return;
                        }
                    }
                }
                Discard(row.Id, live);
                Visible.erase(itr);
            }

            auto const* data = Models::Lookup(row.Entry);
            int32 file = Model(data);
            if (file <= 0)
                return;
            bool const wmo = data->ModelType == HOUSE_DECOR_MODEL_TYPE_WMO;
            ObjectGuid const decor = DecorGuid(row.Id, row.Entry);
            if (decor.IsEmpty())
                return;
            ObjectGuid const owner = ObjectGuid::Create<HighGuid::Player>(row.Owner);
            std::unique_ptr<MeshObject> mesh(MeshObject::CreateMeshObject(&map, pos, rot, row.Scale, file, wmo));
            if (!mesh)
                return;
            mesh->InitHousingDecorData(decor, PublicHouse(row.Owner), 0, ObjectGuid::Empty, DECOR_SOURCE_DEFERRED);
            SyncDyes(*mesh, row);

            // Suppress public CREATE for the owner before the grid sees it.
            if (view.Serial)
                mesh->GetOrCreateSmoothPhasing()->SetViewerDependentInfo(owner, {});

            {
                std::unique_lock lock(ContextLock);
                Contexts[row.Id] = { row.Phase, row.Layers };
            }
            if (!map.AddToMap(mesh.get()))
            {
                std::unique_lock lock(ContextLock);
                Contexts.erase(row.Id);
                TC_LOG_ERROR("housing", "RPS world decor {} failed to enter map {}", row.Id, row.Map);
                return;
            }
            Live live{ mesh->GetGUID(), row.Map, row.Owner, row.Revision, {}, 0 };
            if (view.Serial)
                SyncEditor(map, live, *mesh, row, view, frame);
            Visible.emplace(row.Id, live);
            mesh.release();
        }

        // Unlinked placements are ready immediately. Only defer attached
        // items, including nested supports, until all roots have been shown.
        struct ShowBatch
        {
            std::unordered_map<Map*, std::unordered_map<uint64, Store::Record const*>> Attached;

            void Add(Map& map, Store::Record const& row)
            {
                if (row.ParentId && Store::GroupingEnabled())
                    Attached[&map].emplace(row.Id, &row);
                else
                    Show(map, row);
            }

            void Finish()
            {
                for (auto const& [map, rows] : Attached)
                    Graph::VisitParentFirst(rows, [map](Store::Record const& row) { Show(*map, row); });
            }
        };

        // Never create a map or load a terrain grid solely for furniture.
        Map* ViewerMap(Player const& player)
        {
            Map* map = player.FindMap();
            return map && player.IsInWorld() && !player.IsBeingTeleported()
                && !map->GetInstanceId() && map->IsWorldMap() ? map : nullptr;
        }

        template<typename F>
        void VisitViewersUntil(F&& done)
        {
            for (auto const& [account, session] : sWorld->GetAllSessions())
                if (Player* player = session->GetPlayer())
                    if (Map* map = ViewerMap(*player); map && done(*player, *map, RoleplayVisibilityContext::ResolveContext(*player)))
                        break;
        }

        bool InRange(Player const& player, Map const& map, RoleplayLayer::Context ctx, Store::Record const& row)
        {
            return row.Map == map.GetId() && ctx.Shares({ row.Phase, row.Layers })
                && player.GetExactDist(row.X, row.Y, row.Z) <= map.GetVisibilityRange()
                && map.IsGridLoaded(row.X, row.Y);
        }
    }

    ObjectGuid DecorGuid(uint64 id, uint32 entry)
    {
        if (!id || id > IdMask || !entry)
            return ObjectGuid::Empty;
        uint32 const clientEntry = Plot::ClientDecor(entry);
        if (!clientEntry || Models::IsReserved(clientEntry))
            return ObjectGuid::Empty;
        return ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, clientEntry, DecorPrefix | id);
    }

    uint64 Id(ObjectGuid guid)
    {
        // Housing GUIDs carry a full 64-bit low word. GetCounter truncates to 40 bits.
        uint64 low = guid.GetRawValue(0);
        if ((low & ~IdMask) != DecorPrefix || !(low & IdMask))
            return 0;
        uint64 id = low & IdMask;
        // Housing subtype 1 stores the full client record ID in the low 32
        // bits of the high word. Round-trip aliases before accepting the GUID.
        uint32 const entry = Plot::OriginalDecor(uint32(guid.GetRawValue(1)));
        return DecorGuid(id, entry) == guid ? id : 0;
    }

    ObjectGuid HouseGuid(uint64 owner)
    {
        if (ObjectGuid current = CurrentHouse(owner); !current.IsEmpty())
            return current;
        return PublicHouse(owner);
    }

    ObjectGuid RoomGuid(uint64 /*owner*/)
    {
        // Client-private identity, same plotIndex + 1 convention as HousingMap.
        return ObjectGuid::Create<HighGuid::Housing>(2, 0, Plot::RoomId, Plot::MovingIndex + 1);
    }

    bool Supports(uint32 entry)
    {
        return Model(Models::Lookup(entry)) > 0;
    }

    RoleplayLayer::Context ContextFor(uint64 id)
    {
        std::shared_lock lock(ContextLock);
        auto it = Contexts.find(id);
        return it == Contexts.end() ? RoleplayLayer::Context{ 0, 0 } : it->second;
    }

    bool RegisterGoView(uint64 id, RoleplayLayer::Context context)
    {
        if (!id || !context.LayerMask || Store::Lookup(id) || Visible.contains(id))
            return false;
        std::unique_lock lock(ContextLock);
        auto const [it, inserted] = Contexts.emplace(id, context);
        if (id <= IdMask)
            return inserted;
        if (!inserted && (it->second.PhaseId != context.PhaseId || it->second.LayerMask != context.LayerMask))
            return false;
        ++PickViewers[id];
        return true;
    }

    void UnregisterGoView(uint64 id)
    {
        std::unique_lock lock(ContextLock);
        if (auto it = PickViewers.find(id); it != PickViewers.end())
        {
            if (--it->second)
                return;
            PickViewers.erase(it);
        }
        Contexts.erase(id);
    }

    bool VisibleTo(Player const& player, Store::Record const& row)
    {
        Map* map = ViewerMap(player);
        auto itr = Visible.find(row.Id);
        if (!map || itr == Visible.end() || !InRange(player, *map, RoleplayVisibilityContext::ResolveContext(player), row))
            return false;
        Live const& live = itr->second;
        if (live.MapId != row.Map || live.Owner != row.Owner || live.Revision != row.Revision
            || live.IsGameObject() != (row.GameObjectEntry != 0))
            return false;
        if (live.IsGameObject())
            return RpsCollection::Projection::VisibleTo(player, row);

        bool const editor = live.Serial && player.GetGUID().GetCounter() == row.Owner;
        if (editor && live.Serial != SessionId(player))
            return false;
        MeshObject* mesh = Resolve(map, editor ? live.EditorMesh : live.Mesh, row.Id);
        return mesh && mesh->IsInWorld() && DecorGuid(row.Id, row.Entry) == mesh->m_housingDecorData->DecorGUID
            && player.HaveAtClient(mesh) && player.CanSeeOrDetect(mesh, { .DistanceCheck = true });
    }

    MeshObject* EditorModel(Player const& player, Store::Record const& row)
    {
        Map* map = ViewerMap(player);
        auto it = Visible.find(row.Id);
        if (!map || it == Visible.end() || row.GameObjectEntry || player.GetGUID().GetCounter() != row.Owner)
            return nullptr;
        Live const& live = it->second;
        if (!live.Serial || live.Serial != SessionId(player) || live.MapId != row.Map
            || live.Owner != row.Owner || live.Revision != row.Revision
            || !InRange(player, *map, RoleplayVisibilityContext::ResolveContext(player), row))
            return nullptr;
        MeshObject* mesh = Resolve(map, live.EditorMesh, row.Id);
        if (!mesh || !mesh->IsInWorld() || mesh->GetPrivateObjectOwner() != player.GetGUID()
            || mesh->GetDecorRoomEntityGUID() != RoomGuid(row.Owner)
            || mesh->m_housingDecorData->DecorGUID != DecorGuid(row.Id, row.Entry))
            return nullptr;
        // While previewing, the normal editor meshes stay in the grid, hidden
        // for their owner. Keep their *real* anchor for the next normal CREATE.
        if (auto* phase = mesh->GetSmoothPhasing(); phase && phase->IsBeingReplacedForSeer(player.GetGUID()))
            return mesh;
        return player.HaveAtClient(mesh) && player.CanSeeOrDetect(mesh, { .DistanceCheck = true }) ? mesh : nullptr;
    }

    void Refresh(uint64 id)
    {
        Map* target = nullptr;
        auto const* row = Store::Lookup(id);
        if (row)
            VisitViewersUntil([&](Player const& player, Map& map, RoleplayLayer::Context ctx)
            {
                if (!InRange(player, map, ctx, *row))
                    return false;
                target = &map;
                return true;
            });
        if (target)
            Show(*target, *row);
        else
            Hide(id);
    }

    void RefreshBatch(std::vector<uint64> const& ids)
    {
        if (ids.size() == 1)
            return Refresh(ids.front());

        // Use the store's updated spatial index. Walk sessions once and show
        // each placement only for the first viewer who needs it on the map.
        std::unordered_map<uint64, Store::Record const*> pending;
        pending.reserve(ids.size());
        std::unordered_set<uint32> maps;
        std::vector<uint64> removed;
        for (uint64 id : ids)
        {
            if (auto const* row = Store::Lookup(id))
            {
                pending.emplace(id, row);
                maps.insert(row->Map);
            }
            else
                removed.push_back(id);
        }

        ShowBatch batch;
        if (!pending.empty())
            VisitViewersUntil([&](Player const& player, Map& map, RoleplayLayer::Context ctx)
            {
                if (!maps.contains(map.GetId()))
                    return false;
                for (uint64 id : Store::Nearby(map.GetId(), player.GetPositionX(), player.GetPositionY(), map.GetVisibilityRange()))
                {
                    auto it = pending.find(id);
                    if (it == pending.end() || !InRange(player, map, ctx, *it->second))
                        continue;
                    batch.Add(map, *it->second);
                    pending.erase(it);
                    if (pending.empty())
                        return true;
                }
                return false;
            });

        batch.Finish();
        // Finish updating or hiding detached children before removing their support.
        for (auto const& [id, row] : pending)
            Hide(id);
        for (uint64 id : removed)
            Hide(id);
    }

    void ConfirmMove(uint64 editorEpoch, std::vector<uint64> const& ids)
    {
        auto const* root = ids.empty() ? nullptr : Store::Lookup(ids.front());
        if (!root || root->GameObjectEntry || !editorEpoch || !Store::GroupingEnabled())
            return;
        Map* map = sMapMgr->FindMap(root->Map, 0);
        ObjectGuid const guid = ObjectGuid::Create<HighGuid::Player>(root->Owner);
        Player* owner = map ? map->GetPlayer(guid) : nullptr;
        if (!owner || EditorEpoch(*owner) != editorEpoch || !VisibleTo(*owner, *root))
            return;
        uint64 const editorSession = SessionId(*owner);

        // The store supplies the branch parent-first. A follower attached to
        // the room instead of an unavailable support needs an explicit pose.
        UpdateData updates(root->Map);
        std::vector<MeshObject*> editors;
        editors.reserve(ids.size());
        std::size_t transforms = 0;
        for (uint64 id : ids)
        {
            auto const* row = Store::Lookup(id);
            auto it = Visible.find(id);
            if (!row || !Graph::SameScope(*root, *row) || it == Visible.end() || it->second.Serial != editorSession
                || !VisibleTo(*owner, *row))
                continue;
            MeshObject* mesh = Resolve(map, it->second.EditorMesh, id);
            if (!mesh || mesh->GetPrivateObjectOwner() != guid || mesh->GetDecorRoomEntityGUID() != RoomGuid(row->Owner))
                continue;
            Live const& live = it->second;
            bool const transform = id == root->Id || live.Reparented || live.Resized
                || mesh->GetAttachParentGUID() == mesh->GetDecorRoomEntityGUID();
            MoveUpdate(*mesh, transform, live.Reparented, live.Resized).BuildValuesUpdateBlockForPlayer(&updates, owner);
            transforms += transform;
            editors.push_back(mesh);
        }
        if (editors.empty())
            return;
        WorldPacket packet;
        if (!updates.BuildPacket(&packet))
            return;
        owner->SendDirectMessage(&packet);
        // MoveUpdate includes any pending private decor delta (including
        // dye resets). Public meshes stay queued for the normal map pass.
        for (MeshObject* mesh : editors)
            mesh->ClearUpdateMask(true);
        TC_LOG_DEBUG("housing", "RPS world decor: synced move {} revision={} session={} meshes={}/{} scale={} poses={} followers={}",
            root->Id, root->Revision, editorSession, editors.size(), ids.size(), root->Scale, transforms, editors.size() - transforms);
    }

    bool ResyncRejected(Player& player, uint64 id)
    {
        auto const* root = Store::Lookup(id);
        if (!root || root->Owner != player.GetGUID().GetCounter() || !Editing(player) || !EditorEpoch(player)
            || !CanEdit(player, Position(root->X, root->Y, root->Z)))
            return false;

        auto visibleEditor = [&](Store::Record const& row) -> MeshObject*
        {
            if (row.GameObjectEntry || row.SpawnGuid || !Store::CanUsePlacement(player, row))
                return nullptr;
            MeshObject* mesh = EditorModel(player, row);
            // EditorModel can also return an original hidden by a private preview.
            return mesh && player.HaveAtClient(mesh) ? mesh : nullptr;
        };

        // A rejected MOVE leaves both the revision and the change masks untouched.
        // Send the private meshes' full local transforms, including unchanged defaults.
        UpdateData updates(root->Map);
        std::vector<Store::Record const*> branch{ root };
        std::unordered_set<uint64> seen{ id };
        std::size_t sent = 0;
        for (std::size_t i = 0; i < branch.size(); ++i)
        {
            auto const& row = *branch[i];
            MeshObject* mesh = visibleEditor(row);
            if (mesh && mesh->GetAttachParentGUID() != mesh->GetDecorRoomEntityGUID())
            {
                // A grid reload can replace a support without changing the child's revision.
                auto const* parent = Store::Lookup(row.ParentId);
                MeshObject* anchor = parent && Graph::SameScope(*root, *parent) ? visibleEditor(*parent) : nullptr;
                if (!anchor || anchor->GetGUID() != mesh->GetAttachParentGUID())
                    mesh = nullptr;
            }
            if (mesh && !GestureActive(player, row.Id))
            {
                MoveUpdate(*mesh, true, true, true).BuildValuesUpdateBlockForPlayer(&updates, &player);
                ++sent;
            }
            else if (i == 0)
                return false;

            // A visible descendant can be attached directly to the room while
            // its immediate support is outside the grid. Walk past hidden rows.
            for (uint64 child : Store::Children(row.Id))
                if (auto const* next = Store::Lookup(child); next && next->ParentId == row.Id
                    && Graph::SameScope(*root, *next) && seen.insert(child).second)
                    branch.push_back(next);
        }

        WorldPacket packet;
        if (!updates.BuildPacket(&packet))
            return false;
        player.SendDirectMessage(&packet);
        // Leave queued grid updates (including dyes) to their normal map pass.
        TC_LOG_DEBUG("housing", "RPS world decor: corrected rejected move {} revision={} session={} meshes={}/{}",
            id, root->Revision, SessionId(player), sent, branch.size());
        return true;
    }

    void RefreshOwner(uint64 owner)
    {
        // A fast off/on can change the origin within one render tick, while
        // keeping the exact same HouseGUID and room GUID. RefreshBatch mutates Visible.
        std::vector<uint64> ids;
        for (auto const& [id, live] : Visible)
            if (live.Owner == owner)
                ids.push_back(id);
        RefreshBatch(ids);
    }

    void Update(uint32 diff)
    {
        static uint32 remaining = 0;
        if (remaining > diff)
        {
            remaining -= diff;
            return;
        }
        remaining = 500;
        auto goPicks = RpsCollection::GoView::Sweep();
        std::unordered_set<uint64> wanted;
        ShowBatch batch;
        if (Store::Ready())
            VisitViewersUntil([&](Player& player, Map& map, RoleplayLayer::Context ctx)
            {
                bool const selecting = Active(player);
                std::unordered_set<uint64> pickable;
                if (selecting)
                {
                    if (auto it = goPicks.find(player.GetGUID().GetCounter()); it != goPicks.end())
                        pickable.swap(it->second);
                    RpsCollection::GoView::ShowPicks(player, pickable);
                }
                for (uint64 id : Store::Nearby(map.GetId(), player.GetPositionX(), player.GetPositionY(), map.GetVisibilityRange()))
                {
                    if (!selecting && wanted.contains(id))
                        continue;
                    if (auto const* row = Store::Lookup(id); row && InRange(player, map, ctx, *row))
                    {
                        if (selecting && !row->SpawnGuid && !row->GameObjectEntry && Selectable(player, *row)
                            && player.GetExactDist(row->X, row->Y, row->Z) <= GameObjectSettingsAdapter::MenuRange
                            && VisibleTo(player, *row))
                            pickable.insert(id);
                        if (wanted.insert(id).second)
                            batch.Add(map, *row);
                    }
                }
                if (selecting)
                    PublishPickList(player, std::move(pickable));
                return false;
            });
        batch.Finish();
        std::erase_if(Visible, [&](auto const& item)
        {
            if (wanted.contains(item.first))
                return false;
            Discard(item.first, item.second);
            return true;
        });
        UpdatePreviews();
    }
}
