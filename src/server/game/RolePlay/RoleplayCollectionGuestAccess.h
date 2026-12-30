#ifndef RPS_COLLECTION_GUEST_ACCESS_H
#define RPS_COLLECTION_GUEST_ACCESS_H

#include "Define.h"
#include <string>

class Housing;
class Player;

namespace RpsCollection
{
    struct Scope;

    namespace GuestAccess
    {
        // WORLD only, before reserving the write. Never retain the guest's
        // read-only snapshot across callbacks or use it as an item grant.
        TC_GAME_API Housing const* Resolve(Player& guest, Scope& location, std::string& error);
        TC_GAME_API bool Recipient(Player& owner, uint64 guid, Scope const& location, std::string& error);
    }
}

#endif
