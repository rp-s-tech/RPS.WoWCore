#pragma once

#include "Define.h"
#include <string>

class Player;

namespace RoleplayCore::NobleNext::DecorGroup
{
    bool Enabled();
    bool Export(Player& player, uint64 id, uint64 revision, std::string& error);
    bool Import(Player& player, uint64 guid, std::string& error, uint64 expectedId = 0, uint64 expectedRevision = 0);
}
