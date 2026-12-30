#pragma once

#include "Define.h"
#include <string>
#include <vector>

class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    // WORLD only. The caller authorizes the command. A snapshot describes a
    // template, not an offer: IDs are placement IDs for linked groups and
    // spawn GUIDs for ordinary groups. Never use them as inventory keys.
    bool SnapshotGo(Player& player, uint64 guid, std::vector<RpsWorldDecor::Store::Record>& rows, std::string& error);
}
