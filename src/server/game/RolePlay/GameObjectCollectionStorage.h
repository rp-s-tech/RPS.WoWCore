/*
 * Persistence boundary of GameObjectCollectionMgr. The manager talks only to this
 * interface, so unit tests can replace the database with an in-memory fake.
 */

#pragma once

#include "Define.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <vector>

class TC_GAME_API IGameObjectCollectionStorage
{
public:
    // How many gameobjects of one template an account keeps stored, and whether the template is
    // starred in the collection window.
    struct StockRow
    {
        uint32 BnetAccountId = 0;
        uint32 Entry = 0;
        uint32 Quantity = 0;
        bool Favorite = false;
    };

    // A spawn placed from a collection: when it is deleted, one `Entry` returns to the account.
    struct SpawnRow
    {
        ObjectGuid::LowType SpawnId = 0;
        uint32 BnetAccountId = 0;
        uint32 Entry = 0;
    };

    // One row of an account as it is written: every write carries the whole row.
    struct Stock
    {
        uint32 Entry = 0;
        uint32 Quantity = 0;
        bool Favorite = false;
    };

    virtual ~IGameObjectCollectionStorage() = default;

    virtual std::vector<StockRow> LoadStocks() = 0;
    virtual std::vector<SpawnRow> LoadSpawns() = 0;
    // At startup a failed SELECT and a genuinely empty result can look the same.
    virtual bool VerifySpawnCount(std::size_t loaded) = 0;

    // Every write waits for the database and is all or nothing. True only when the database is known
    // to hold the requested state.

    // Sets rows of an account; a quantity of 0 keeps the row.
    virtual bool SaveStocks(uint32 bnetAccountId, std::vector<Stock> const& stocks) = 0;

    // A gameobject left the collection for the world: the row is written as `stock`, the spawn gets its mark.
    virtual bool SavePlacement(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) = 0;

    // A gameobject came back: the mark of the spawn, if it had one, is deleted and the row is written as `stock`.
    virtual bool SaveReturn(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) = 0;

    // Startup only: the world database still has the row of the spawn. A check that failed answers
    // true, so nothing is returned on a doubt.
    virtual bool SpawnRowExists(ObjectGuid::LowType spawnId) = 0;
};

// Roleplay database, tables gameobject_collection and gameobject_collection_spawn.
class TC_GAME_API GameObjectCollectionDatabaseStorage final : public IGameObjectCollectionStorage
{
public:
    // Startup precedes the collection cache. Zero means no marks, an absent result means read failure.
    static Optional<ObjectGuid::LowType> HighestMarkedSpawnId();

    std::vector<StockRow> LoadStocks() override;
    std::vector<SpawnRow> LoadSpawns() override;
    bool VerifySpawnCount(std::size_t loaded) override;
    bool SaveStocks(uint32 bnetAccountId, std::vector<Stock> const& stocks) override;
    bool SavePlacement(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) override;
    bool SaveReturn(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) override;
    bool SpawnRowExists(ObjectGuid::LowType spawnId) override;
};
