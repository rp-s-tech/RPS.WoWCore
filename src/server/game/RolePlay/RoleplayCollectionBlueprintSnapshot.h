#ifndef RPS_COLLECTION_BLUEPRINT_SNAPSHOT_H
#define RPS_COLLECTION_BLUEPRINT_SNAPSHOT_H

#include "RoleplayWorldDecorStore.h"
#include <string>

namespace RpsCollection::Blueprint
{
    // WORLD only. The caller checks command permissions and the requested
    // revision. Selection always uses a placement ID, even for a linked GO.
    // Linked rows carry their frozen decor pose. Resolve live GO poses and
    // verify the complete GobGroup membership before saving that template.
    TC_GAME_API bool Snapshot(Player& player, uint64 selected, bool linkedGo,
        std::vector<RpsWorldDecor::Store::Record>& rows, std::string& error);
}

#endif
