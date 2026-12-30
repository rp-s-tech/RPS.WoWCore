#ifndef RPS_ROLEPLAY_COLLECTION_GUEST_MIRROR_H
#define RPS_ROLEPLAY_COLLECTION_GUEST_MIRROR_H

#include "ObjectGuid.h"
#include <string>

class Housing;
class Player;

namespace RpsCollection::GuestMirror
{
    // Client editor visibility only. The server checks every move separately.
    uint8 Flags(bool allowed);
    void Permissions(Player& player, ObjectGuid house, bool allowed);
    void Send(Player& player, std::string const& body);
    void Reply(Player& player, uint32 requestId, Housing const* house, bool selectionList = false);
}

#endif
