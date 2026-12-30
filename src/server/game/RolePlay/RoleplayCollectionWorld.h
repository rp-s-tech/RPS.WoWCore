#ifndef RPS_COLLECTION_WORLD_H
#define RPS_COLLECTION_WORLD_H

#include "RoleplayWorldDecorStore.h"
#include <string>
#include <unordered_map>

namespace RpsCollection { class Ledger; struct Item; }

namespace RpsCollection::World
{
    // All operations and commit callbacks are serialized by WORLD.
    using Row = RpsWorldDecor::Store::Record;
    using Batch = std::vector<uint64>;
    bool Load(std::vector<Row>& rows);
    // House and world transactions share the same per-copy reservations.
    Ledger const& Inventory();
    bool ReserveHome(Item const& next, uint64 revision);
    // The highest persisted key includes retired items. Unloaded live copies
    // still count against ownership but cannot enter the editor's inventory.
    void InitializeTradeStock(uint64 maximum, std::unordered_map<uint32, uint64> unloaded = {});
    bool HasTradeCapacity(uint32 account);
    // Allocate immediately before reserving a merchant purchase on WORLD.
    // Zero means unavailable. Each retry must request a fresh key.
    uint64 AllocateTradeItemId();
    // For a purchase both prior values are zero. A sale keeps the seller's
    // account on the retired row. Finish each accepted reservation exactly once.
    bool ReserveTrade(Item const& next, uint64 revision, uint32 priorAccount);
    uint64 Version(uint32 account);
    bool Busy(uint32 account);
    void Forget(uint64 owner, uint64 id);
    bool ResolveOffer(Row& data);
    enum class PairStatus { Unavailable, Legacy, Scale, NoPair, Ready };
    struct FormOption
    {
        PairStatus Status;
        uint32 Go = 0;
        uint32 Version = 0;
    };
    // Informational only. Stage rechecks rights, revision, model and links.
    TC_GAME_API FormOption InspectPair(Row const& row);
    bool PrepareConversion(Row& data, bool toGo);
    // Detach removes one linked decor and unlinks its surviving followers
    // parent first. Only the Store's checked plan may select this batch kind.
    enum class BatchKind { Branch, SpawnGroup, DecorGroup, Detach, Dye };
    bool Stage(CharacterDatabaseTransaction const& tx, Row const& row, bool removing, uint64 nonce, Batch& batch,
        BatchKind kind = BatchKind::Branch);
    std::string CheckPreviousCopies(Batch const& batch, std::string const& query);
    void Finish(Batch const& batch, bool applied);
}

#endif
