#pragma once

#include "Define.h"
#include <string>

class Player;

namespace RpsCollection::Guest
{
    // Character GUIDs, never account IDs. Authorization is separate from door access.
    TC_GAME_API bool Allow(Player& owner, uint64 item, uint64 recipient, uint32 minutes, std::string& error);
    TC_GAME_API bool Deny(Player& owner, uint64 item, uint64 recipient, std::string& error);
    TC_GAME_API bool Move(Player& guest, uint64 item, std::string& error);
    TC_GAME_API bool List(Player& player, uint32 page, std::string& error);
    void Update();
}
