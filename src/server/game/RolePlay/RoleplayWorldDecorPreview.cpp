#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorGraph.h"
#include "RoleplayWorldDecorStore.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "MeshObject.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "SmoothPhasing.h"
#include "UpdateData.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include <memory>
#include <set>
#include <unordered_map>

namespace RpsWorldDecor::Render
{
    namespace
    {
        // Only the owner sees this projection. No new placements, storage
        // entries or map objects. The owner's actual root stays selectable.
        struct Part
        {
            uint64 Id;
            uint64 Parent;
            ObjectGuid Original;
            ObjectGuid Display;
        };

        struct Selection
        {
            uint64 Serial;
            uint32 MapId;
            std::vector<Part> Parts; // parent first, including the unchanged root
        };

        // WORLD only. Never retain Player or MeshObject pointers across updates.
        std::unordered_map<ObjectGuid, Selection> Selections;

        void Send(Player& player, UpdateData& updates)
        {
            WorldPacket packet;
            if (updates.HasData() && updates.BuildPacket(&packet))
                player.SendDirectMessage(&packet);
        }

        // Clear suppression even when the owner has left. Never recreate an
        // old mesh on another map or in a replacement session.
        void Restore(ObjectGuid owner, Selection const& selection, Player* player)
        {
            Map* map = sMapMgr->FindMap(selection.MapId, 0);
            bool const publish = player && map && player->IsInWorld() && player->FindMap() == map
                && player->GetSession() && !player->GetSession()->PlayerLogout() && !player->IsBeingTeleportedFar()
                && SessionId(*player) == selection.Serial;
            UpdateData updates(selection.MapId);
            std::set<WorldObject*> visible;
            for (Part const& part : selection.Parts)
            {
                if (part.Original == part.Display)
                    continue;
                if (publish)
                    updates.AddDestroyObject(part.Display);
                MeshObject* mesh = map ? map->GetMeshObject(part.Original) : nullptr;
                if (!mesh || mesh->GetPrivateObjectOwner() != owner || !mesh->GetSmoothPhasing())
                    continue;
                mesh->GetSmoothPhasing()->ClearViewerDependentInfo(owner);
                if (publish && mesh->IsInWorld())
                    player->UpdateVisibilityOf(mesh, updates, visible);
            }
            if (publish)
                Send(*player, updates);
            TC_LOG_DEBUG("housing", "RPS world decor: restore support={} session={} followers={} publish={}",
                selection.Parts.front().Id, selection.Serial, selection.Parts.size() - 1, publish);
        }

        bool Current(Player const& player, Selection const& selection, bool checkComposition = false)
        {
            if (SessionId(player) != selection.Serial || !GestureActive(player, selection.Parts.front().Id) || player.GetMapId() != selection.MapId)
                return false;
            auto const* root = Store::Lookup(selection.Parts.front().Id);
            if (!root || !VisibleTo(player, *root))
                return false;
            size_t members = 1;
            for (Part const& part : selection.Parts)
            {
                auto const* row = Store::Lookup(part.Id);
                if (!row || !Graph::SameScope(*root, *row) || (part.Parent && row->ParentId != part.Parent)
                    || !CanEdit(player, Position(row->X, row->Y, row->Z)))
                    return false;
                MeshObject* mesh = EditorModel(player, *row);
                if (!mesh || mesh->GetGUID() != part.Original)
                    return false;
                if (checkComposition)
                    members += Store::Children(part.Id).size();
            }
            return !checkComposition || members == selection.Parts.size();
        }
    }

    bool BeginPreview(Player& player, uint64 id)
    {
        ObjectGuid const owner = player.GetGUID();
        auto const* root = Store::Lookup(id);
        if (!root || !GestureActive(player, id) || root->Owner != owner.GetCounter() || Store::Pending(id)
            || !CanEdit(player, Position(root->X, root->Y, root->Z)) || !VisibleTo(player, *root))
            return false;
        if (auto active = Selections.find(owner); active != Selections.end())
        {
            if (active->second.Parts.front().Id == id && Current(player, active->second, true))
                return true;
            EndPreview(player);
        }

        MeshObject* anchor = EditorModel(player, *root);
        if (!anchor)
            return false;
        Selection selection{ SessionId(player), root->Map, { { id, 0, anchor->GetGUID(), anchor->GetGUID() } } };
        std::vector<MeshObject*> originals;
        UpdateData updates(root->Map);
        // Keep the entire tree. Flattening it onto the root scales a grandchild's
        // offset twice when its direct support has an independent size.
        for (size_t i = 0; i < selection.Parts.size(); ++i)
        {
            Part const parent = selection.Parts[i];
            for (uint64 child : Store::Children(parent.Id))
            {
                auto const* row = Store::Lookup(child);
                if (!row || row->ParentId != parent.Id || !Graph::SameScope(*root, *row) || Store::Pending(child)
                    || !CanEdit(player, Position(row->X, row->Y, row->Z)) || !VisibleTo(player, *row))
                    return false;
                MeshObject* mesh = EditorModel(player, *row);
                if (!mesh || mesh->GetAttachParentGUID() != parent.Original)
                    return false;
                Position world(row->X, row->Y, row->Z);
                // No FHousingDecor_C: the Expert manipulator shouldn't hold these
                // children at their old world positions while moving the support.
                std::unique_ptr<MeshObject> display(MeshObject::CreateMeshObject(player.GetMap(),
                    mesh->GetLocalPosition(), mesh->GetLocalRotation(), mesh->GetLocalScale(),
                    mesh->GetFileDataID(), mesh->m_meshObjectData->IsWMO, parent.Display, 3, &world));
                if (!display)
                    return false;
                display->SetPrivateObjectOwner(owner);
                display->BuildCreateUpdateBlockForPlayer(&updates, &player);
                selection.Parts.push_back({ child, parent.Id, mesh->GetGUID(), display->GetGUID() });
                originals.push_back(mesh);
            }
        }
        if (originals.empty())
            return false;

        // Only suppress the originals after every follower has been prepared.
        // UpdateData writes removals before CREATEs in this same packet.
        std::set<WorldObject*> visible;
        for (MeshObject* mesh : originals)
        {
            mesh->GetOrCreateSmoothPhasing()->SetViewerDependentInfo(owner, {});
            player.UpdateVisibilityOf(mesh, updates, visible);
        }
        TC_LOG_DEBUG("housing", "RPS world decor: preview support={} session={} followers={} anchor={}",
            id, selection.Serial, originals.size(), anchor->GetGUID().ToString());
        Selections.emplace(owner, std::move(selection));
        Send(player, updates);
        return true;
    }

    void EndPreview(Player& player, uint64 root)
    {
        auto it = Selections.find(player.GetGUID());
        if (it == Selections.end() || (root && it->second.Parts.front().Id != root))
            return;
        Restore(it->first, it->second, &player);
        Selections.erase(it);
    }

    bool HasPreview(uint64 owner)
    {
        return Selections.contains(ObjectGuid::Create<HighGuid::Player>(owner));
    }

    void RefreshPreview(uint64 owner)
    {
        auto it = Selections.find(ObjectGuid::Create<HighGuid::Player>(owner));
        if (it == Selections.end())
            return;
        Player* player = ObjectAccessor::FindConnectedPlayer(it->first);
        if (player && Current(*player, it->second, true))
            return;
        // A cell crossing may have replaced the root mesh. Do not leave an
        // orphaned branch until the next visibility sweep or another LOCK.
        uint64 const root = it->second.Parts.front().Id;
        bool const resume = player && SessionId(*player) == it->second.Serial && GestureActive(*player, root);
        Restore(it->first, it->second, player);
        Selections.erase(it);
        if (resume)
            BeginPreview(*player, root);
    }

    void ResumeAfterMove(uint64 owner, uint64 editorEpoch)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(owner));
        if (player && EditorEpoch(*player) == editorEpoch && !HasPreview(owner))
            ResumeGesture(*player);
    }

    void UpdatePreviews()
    {
        std::erase_if(Selections, [](auto const& entry)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(entry.first);
            if (player && Current(*player, entry.second))
                return false;
            Restore(entry.first, entry.second, player);
            return true;
        });
    }
}
