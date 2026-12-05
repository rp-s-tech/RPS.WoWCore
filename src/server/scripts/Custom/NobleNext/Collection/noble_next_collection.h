/*
 * NobleNext — gameobject collection: what the command and the scripts share.
 */

#pragma once

#include "Define.h"

class Player;

namespace RoleplayCore::NobleNext
{
    // Calls NobleNext.Collection.OnCoreEvent(player, kind, ok, errorCode) in the world Lua state; errorCode
    // is nil when it is nullptr. Kinds: "open" (the .collection command), "placed" and "moved" (a reticle
    // click). World thread only. False when the event was dropped: Eluna is off, is reloading its scripts
    // or has no such function.
    bool NotifyCollectionLua(Player* player, char const* kind, bool ok, char const* errorCode);

    // Staff probe (.collection meshprobe): a MeshObject of the model at the player's position, gone after
    // five minutes or when the player asks for another one. The previous probe of the player is removed
    // first. False when the new one could not be created.
    bool SpawnCollectionMeshProbe(Player* player, int32 fileDataId);

    // Removes the probe of the player; false when there was none.
    bool RemoveCollectionMeshProbe(Player const* player);
}
