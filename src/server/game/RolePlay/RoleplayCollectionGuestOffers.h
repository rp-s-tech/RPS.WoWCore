#ifndef RPS_COLLECTION_GUEST_OFFERS_H
#define RPS_COLLECTION_GUEST_OFFERS_H

#include "Define.h"
#include "RoleplayServerCollection.h"
#include <functional>
#include <optional>
#include <unordered_set>

class ObjectGuid;
class Player;

namespace RpsCollection::GuestOffers
{
    struct Offer
    {
        Grant Permission;
        uint64 Revision; // Grant revision. Moving an item preserves its grant.
        uint64 ItemRevision = 0; // Resolved from the live ledger on each LOCK and MOVE.
    };

    // WORLD only. A replacement request or Drop cancels the previous callback.
    // An immediate refusal does not enqueue a read or invoke done.
    bool Request(Player& guest, std::function<void(bool)> done);
    bool Ready(Player& guest);
    // One access check for a visual refresh. Never authorizes LOCK or MOVE.
    std::unordered_set<ObjectGuid> Movable(Player& guest);
    std::optional<Offer> Resolve(Player& guest, ObjectGuid guid);
    void Drop(ObjectGuid player);
    void Update();
}

#endif
