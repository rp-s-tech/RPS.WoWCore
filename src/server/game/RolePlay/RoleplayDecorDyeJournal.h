#pragma once

#include "DatabaseEnvFwd.h"
#include "RoleplayWorldDecorDyes.h"
#include <functional>
#include <utility>
#include <vector>

namespace RpsWorldDecor::Dyes::Journal
{
    using Key = std::pair<uint64, uint64>; // character, scene write nonce
    struct Entry
    {
        Key Id;
        Slots Items{}; // ordered unit prices, duplicates represent distinct charges
    };
    struct Stack
    {
        uint64 Guid;
        uint32 ItemId;
        uint32 Before;
        uint32 Amount;
    };
    constexpr uint32 BatchSize = 32;

    bool Installed(); // Startup only
    void Applied(CharacterDatabaseTransaction const& tx, Entry const& entry);
    void Saved(CharacterDatabaseTransaction const& tx, Entry const& entry);
    void Debit(CharacterDatabaseTransaction const& tx, uint64 owner, Stack const& stack);
    void Check(Key key, std::function<void(bool, bool)> done);
    void Repair(Entry const& entry, std::vector<Stack> const& stacks, std::function<void(bool)> done);

    // Ordered scan of durable unfulfilled payments. Delivery consumes one
    // pending row and creates the entire letter in the same transaction.
    void Scan(Key after, std::function<void(std::vector<Entry>)> receive);
    void Deliver(Entry const& entry, Cost const& cost, std::function<void()> delivered);
    bool Busy();
    void Update();
}
