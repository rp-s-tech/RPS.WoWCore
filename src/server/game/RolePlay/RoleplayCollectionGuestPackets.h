#ifndef RPS_COLLECTION_GUEST_PACKETS_H
#define RPS_COLLECTION_GUEST_PACKETS_H

#include "ObjectGuid.h"

class Player;
namespace WorldPackets::Housing
{
    class HousingDecorMove;
    class HousingDecorLock;
}

namespace RpsCollection::GuestPackets
{
    // WORLD only. A guest request cannot fall through to the owner's handler.
    bool Handle(Player& player, WorldPackets::Housing::HousingDecorMove const& packet);
    bool Handle(Player& player, WorldPackets::Housing::HousingDecorLock const& packet);

    // Invalidate outstanding replies on exit, revoke or editor replacement.
    // The coordinator finishes the transaction independently.
    void Clear(ObjectGuid player);
}

#endif
