#ifndef RPS_COLLECTION_GUEST_MODE_H
#define RPS_COLLECTION_GUEST_MODE_H

#include "Define.h"

class Housing;
class ObjectGuid;
class Player;

namespace RpsCollection::GuestMode
{
    // WORLD only. GuestEditor validates the visit and the grant. A false result
    // leaves the error response to the caller.
    bool Set(Player& player, Housing const& scene, bool active);
    void Stop(Player& player, ObjectGuid house);
    void Forget(ObjectGuid guest);
}

#endif
