#ifndef RPS_COLLECTION_SPAWN_H
#define RPS_COLLECTION_SPAWN_H

#include "Define.h"
#include <string>

class Player;

namespace RpsCollection::Spawn
{
    // WORLD only. A successful return means queued, not committed. Bindings
    // are published only by the verified scene transaction callback.
    TC_GAME_API bool Export(Player& player, uint64 id, uint64 revision, std::string& error);
    TC_GAME_API bool Import(Player& player, uint64 guid, std::string& error,
        uint64 expectedId = 0, uint64 expectedRevision = 0);
}

#endif
