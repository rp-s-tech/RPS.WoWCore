#ifndef RPS_COLLECTION_GUEST_LOCKS_H
#define RPS_COLLECTION_GUEST_LOCKS_H

#include "ObjectGuid.h"
#include <chrono>

class Player;

namespace RpsCollection::GuestLocks
{
    // One WORLD visit. RequestId belongs to the guest's addon handshake.
    struct View
    {
        uint32 RequestId = 0;
        bool Sent = false;
        GuidUnorderedSet Allowed;
        std::chrono::steady_clock::time_point NextCheck{};
    };

    void Refresh(View& view, Player& guest, ObjectGuid house, bool revoke = false);
}

#endif
