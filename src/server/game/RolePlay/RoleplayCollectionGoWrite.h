#ifndef RPS_ROLEPLAY_COLLECTION_GO_WRITE_H
#define RPS_ROLEPLAY_COLLECTION_GO_WRITE_H

#include "Define.h"
#include <functional>

namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::GoWrite
{
    // Schema probe at startup. All edits and completions run on WORLD only.
    bool Initialize();
    void Update();

    // Both records use effective scale. A refused write has no callback.
    // A queued spawn stays reserved until the primary confirms its outcome.
    bool Start(uint64 spawn, uint32 goEntry, RpsWorldDecor::Store::Record const& from,
        RpsWorldDecor::Store::Record const& to, std::function<void(bool)> done);
}

#endif
