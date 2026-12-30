#ifndef RPS_WORLD_DECOR_RENDER_H
#define RPS_WORLD_DECOR_RENDER_H

#include "ObjectGuid.h"
#include "RoleplayLayer.h"
#include <vector>

class MeshObject;
class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RpsWorldDecor::Render
{
    TC_GAME_API ObjectGuid DecorGuid(uint64 id, uint32 entry);
    TC_GAME_API ObjectGuid HouseGuid(uint64 owner);
    TC_GAME_API ObjectGuid RoomGuid(uint64 owner);
    TC_GAME_API uint64 Id(ObjectGuid guid);
    TC_GAME_API bool Supports(uint32 entry);

    // WORLD only. Check the current form (mesh or GO) at its committed revision.
    // Seeing a support does not grant permission to edit it.
    TC_GAME_API bool VisibleTo(Player const& player, Store::Record const& row);
    // WORLD only. Only decor has an editor mesh and a private preview.
    MeshObject* EditorModel(Player const& player, Store::Record const& row);
    bool BeginPreview(Player& player, uint64 root);
    void EndPreview(Player& player, uint64 root = 0);
    bool HasPreview(uint64 owner);
    void RefreshPreview(uint64 owner);
    void UpdatePreviews();

    // WORLD only, after the entire change is published in the store.
    TC_GAME_API void Refresh(uint64 id);
    TC_GAME_API void RefreshBatch(std::vector<uint64> const& ids);
    // Called after MOVE acknowledgement and ordinary grid refresh. Root first.
    void ConfirmMove(uint64 editorEpoch, std::vector<uint64> const& ids);
    // WORLD only, after the rejection reply. True if the owner's root pose was sent.
    bool ResyncRejected(Player& player, uint64 id);
    void ResumeAfterMove(uint64 owner, uint64 editorEpoch);
    void RefreshOwner(uint64 owner);
    TC_GAME_API void Update(uint32 diff);

    // Reads only the context published with a live mesh, not the WORLD storage.
    RoleplayLayer::Context ContextFor(uint64 id);
    // An editor-only mesh uses a reserved decor ID outside the persistent scene.
    bool RegisterGoView(uint64 id, RoleplayLayer::Context context);
    void UnregisterGoView(uint64 id);
}

#endif
