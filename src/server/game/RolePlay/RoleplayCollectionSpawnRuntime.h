#pragma once

#include "Define.h"
#include <vector>

class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::Spawn
{
    struct GroupMember;
    // WORLD only, after the transaction was verified and before releasing GoLock.
    // The caller owns persistence. These functions only publish the committed state.
    void PublishSpawn(uint64 guid, uint32 goEntry, RpsWorldDecor::Store::Record const& row, float yaw);
    void WithdrawSpawn(uint64 guid, uint32 mapId);
    bool PublishGroup(std::vector<GroupMember> const& members);
    bool WithdrawGroup(std::vector<GroupMember> const& members);

    // After publication and lock release, for the author on the same plot.
    void ShowWmoMenu(Player& player, uint64 guid, RpsWorldDecor::Store::Record const& row);
}
