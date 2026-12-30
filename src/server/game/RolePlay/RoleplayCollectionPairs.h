#ifndef RPS_ROLEPLAY_COLLECTION_PAIRS_H
#define RPS_ROLEPLAY_COLLECTION_PAIRS_H

#include "Define.h"
#include "RoleplayServerCollection.h"

struct GameObjectTemplate;

namespace RpsCollection::World
{
    // Startup only. An empty table is valid. Failure leaves conversion unavailable.
    bool LoadPairs();

    // WORLD only. A plain visual is not an approved pair or permission to
    // convert an item. Callers must also check the actual spawn and map hooks.
    TC_GAME_API uint32 InertModelFile(GameObjectTemplate const& object);

    // WORLD only. A pinned version requires both entries. With version zero
    // either entry suffices, but both directions must have a single active match.
    // Recheck before projecting a GO. Spawn-specific behavior is the caller's concern.
    TC_GAME_API Pair FindPair(uint32 decor, uint32 go, uint32 version);

    // Display an existing, pinned GO only. Disabling conversion does not
    // invalidate its model. Never use this verdict to authorize a mutation.
    bool CanProject(uint32 decor, uint32 go, uint32 version);
}

#endif
