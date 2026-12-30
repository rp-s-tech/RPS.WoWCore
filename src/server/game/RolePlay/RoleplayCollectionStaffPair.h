#ifndef RPS_ROLEPLAY_COLLECTION_STAFF_PAIR_H
#define RPS_ROLEPLAY_COLLECTION_STAFF_PAIR_H

#include "Define.h"
#include "RoleplayServerCollection.h"

namespace RpsCollection::World
{
    // WORLD only. A static projection of a Staff decor, never a personal pair
    // or permission to spawn a GO. Each nonzero pin must match the current model.
    TC_GAME_API Pair FindStaffPair(uint32 decor, uint32 go, uint32 version);
}

#endif
