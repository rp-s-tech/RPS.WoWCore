#ifndef RPS_ROLEPLAY_COLLECTION_WRITE_H
#define RPS_ROLEPLAY_COLLECTION_WRITE_H

#include "DatabaseEnvFwd.h"
#include "Define.h"

namespace RpsWorldDecor::Store { struct Record; }
namespace RpsCollection { struct Item; }

namespace RpsCollection::World
{
    // Append after the guarded world write, in the same session-bound transaction.
    // record carries the old world revision (zero for a new object). Only the
    // root of a branch records a receipt for the shared nonce. GO edits require
    // the previous copy. Form changes (including a GO return) also pin its model.
    void AppendCollectionWrite(CharacterDatabaseTransaction const& tx, RpsWorldDecor::Store::Record const& record,
        Item const& next, uint64 expectedRevision, uint64 nonce, bool root, Item const* previous = nullptr, uint32 pairFile = 0,
        bool spawnGroup = false);
}

#endif
