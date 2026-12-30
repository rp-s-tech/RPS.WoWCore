#pragma once

#include "DatabaseEnvFwd.h"
#include "RoleplayDecorDyeJournal.h"
#include <functional>

class Player;

namespace RpsWorldDecor::Dyes::Recovery
{
    void Initialize();
    bool Ready();
    void Flush(Player& player, std::function<void(bool)> done);
    void Watch(Player const& player, Cost const& cost, uint64 nonce, CharacterDatabaseTransaction const& tx,
        std::vector<Journal::Stack> stacks);
    // Only the inventory hook also runs on MAP.
    void RecordSave(Player const& player, CharacterDatabaseTransaction const& tx);
    bool Saving(uint64 owner);
    bool Pending(uint64 owner);
    bool RestoreInBags(uint64 owner, std::function<bool()> restore);
    void Release(uint64 owner, bool applied, bool reconcile = false);
    void Update();
}
