#pragma once

#include "DatabaseEnv.h"
#include <functional>
#include <string>

namespace RoleplayCore::NobleNext::GobBlueprintLedger
{
    // Called on WORLD. Recovery is observational and never replays a spawn.
    void Poll();
    std::string Blocked(uint32 accountId);
    std::string StaffStatus();
    uint64 NewTicket();
    void Close(uint64 ticket, uint64 root, uint32 account, bool compensated, std::function<void(bool)> done);
}
