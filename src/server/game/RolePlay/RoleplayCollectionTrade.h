#ifndef RPS_ROLEPLAY_COLLECTION_TRADE_H
#define RPS_ROLEPLAY_COLLECTION_TRADE_H

#include "Define.h"
#include <string_view>

class Player;

namespace RpsCollection::Trade
{
    // Commands, reservations and storage completions are serialized by WORLD.
    TC_GAME_API void Execute(Player& player, std::string_view args);
    bool Available();
    bool CanStart(Player const& player);
    void Update();
    void Logout(Player const& player);
}

#endif
