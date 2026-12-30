#pragma once

#include "RoleplayWorldDecorStore.h"
#include <functional>
#include <string>

class Player;
class ObjectGuid;

namespace RpsCollection::GoEdit
{
    using Row = RpsWorldDecor::Store::Record;
    // Startup only. A disabled or unavailable writer must not create previews.
    bool Initialize();
    TC_GAME_API bool Open(Player& player, uint64 spawn, std::string& error);
    TC_GAME_API bool Close(Player& player);
    void Update();
    Row const* View(Player const& player);
    bool Select(Player const& player, uint64 id, ObjectGuid const& guid);
    bool Move(Player& player, Row const& target, std::function<void(Player&, bool)> done);
    bool WaitForMove(Player const& player, uint64 id, bool bit);
}
