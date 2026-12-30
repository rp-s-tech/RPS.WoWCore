#ifndef RPS_COLLECTION_GUEST_STORAGE_H
#define RPS_COLLECTION_GUEST_STORAGE_H

class ObjectGuid;
class Player;

namespace RpsCollection::GuestStorage
{
    // A guest request is consumed even when the visit or grant has expired.
    bool Handle(Player& player, ObjectGuid requested);
}

#endif
