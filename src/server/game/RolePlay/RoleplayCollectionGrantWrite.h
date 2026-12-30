#ifndef RPS_ROLEPLAY_COLLECTION_GRANT_WRITE_H
#define RPS_ROLEPLAY_COLLECTION_GRANT_WRITE_H

#include "Define.h"
#include <functional>

namespace RpsCollection { struct Item; }

namespace RpsCollection::GrantWrite
{
    // WORLD only. The caller reserves the house until done. A refusal before
    // enqueue returns false without invoking done. Revocation ignores expiresAt.
    bool Start(Item const& placed, uint64 actor, uint64 recipient, uint64 expiresAt, bool revoke,
        std::function<void(bool)> done);
    void Update();
}

#endif
