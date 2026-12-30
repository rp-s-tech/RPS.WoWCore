#pragma once

#include "Define.h"
#include <unordered_map>
#include <unordered_set>

class GameObject;
class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::GoView
{
    // WORLD only. The caller owns the temporary decor ID, spawn lock and authorization.
    // Hide the view before releasing either ID or replacing the permanent spawn.
    bool Show(Player& player, GameObject& source, RpsWorldDecor::Store::Record const& row);
    bool Visible(Player const& player, uint64 id);
    void Hide(Player& player, uint64 id);
    void Drop(uint64 owner, uint64 id);

    // The grid may destroy either object independently of the editor session.
    using PicksByViewer = std::unordered_map<uint64, std::unordered_set<uint64>>;
    PicksByViewer Sweep();
    void ShowPicks(Player& player, std::unordered_set<uint64>& picks);
    void Reveal(Player& player, uint64 spawn);
    TC_GAME_API bool Pick(Player& player, uint64 spawn);
}
