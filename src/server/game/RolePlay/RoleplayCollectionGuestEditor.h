#pragma once

#include "Define.h"

class Player;
class ObjectGuid;

namespace RpsCollection::GuestEditor
{
    // WORLD only. A visit grants no editor permissions on its own.
    TC_GAME_API bool Allowed(Player& player);
    TC_GAME_API void Request(Player& player, uint32 requestId);
    bool Active(Player& player);
    bool Handle(Player& player, bool enter);
    void Arrived(Player& player);
    void Changed(ObjectGuid guest, uint64 property);
    void Leave(Player& player);
    void Update();
}
