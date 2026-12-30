#ifndef RPS_ROLEPLAY_COLLECTION_GO_SOURCE_H
#define RPS_ROLEPLAY_COLLECTION_GO_SOURCE_H

#include "Define.h"
#include <string>

class GameObject;
class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::GoSource
{
    // WORLD only. The pointer is borrowed for this call site. The caller owns
    // the preview ID and revision. During editing GoView checks the visible
    // replacement while the original is hidden from the author.
    GameObject* Resolve(Player& player, uint64 spawn, RpsWorldDecor::Store::Record& row,
        std::string& error, bool editing = false);

    // Caller holds GoLock through commit. Bound spawns retain their exact
    // decor identity, even when several catalog entries share the same file.
    TC_GAME_API GameObject* ResolveImport(Player& player, uint64 spawn, RpsWorldDecor::Store::Record& row,
        std::string& error, uint32 pinnedDecor, bool groupReserved = false);

    // After commit, with the preview removed and the spawn still reserved.
    // Publish even if the player has disconnected. Do not retry the SQL here.
    bool ApplyCommitted(uint64 spawn, uint32 goEntry, RpsWorldDecor::Store::Record const& from,
        RpsWorldDecor::Store::Record const& to);
}

#endif
