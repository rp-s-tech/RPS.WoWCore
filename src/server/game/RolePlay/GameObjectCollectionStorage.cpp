#include "GameObjectCollectionStorage.h"
#include "DatabaseEnv.h"

namespace
{
    void AppendStock(RoleplayDatabaseTransaction& trans, uint32 bnetAccountId, IGameObjectCollectionStorage::Stock const& stock)
    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_GAMEOBJECT_COLLECTION);
        stmt->setUInt32(0, bnetAccountId);
        stmt->setUInt32(1, stock.Entry);
        stmt->setUInt32(2, stock.Quantity);
        stmt->setUInt8(3, stock.Favorite ? 1 : 0);
        trans->Append(stmt);
    }

    // A direct commit does not report failures, so the rows are read back.
    bool StockIs(uint32 bnetAccountId, IGameObjectCollectionStorage::Stock const& stock)
    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECT_COLLECTION);
        stmt->setUInt32(0, bnetAccountId);
        stmt->setUInt32(1, stock.Entry);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
            return false;

        Field const* fields = result->Fetch();
        return fields[0].GetUInt32() == stock.Quantity && (fields[1].GetUInt8() != 0) == stock.Favorite;
    }
}

Optional<ObjectGuid::LowType> GameObjectCollectionDatabaseStorage::HighestMarkedSpawnId()
{
    QueryResult result = RoleplayDatabase.Query("SELECT MAX(guid) FROM gameobject_collection_spawn");
    if (!result)
        return {};

    return result->Fetch()[0].GetUInt64();
}

std::vector<IGameObjectCollectionStorage::StockRow> GameObjectCollectionDatabaseStorage::LoadStocks()
{
    std::vector<StockRow> stocks;

    PreparedQueryResult result = RoleplayDatabase.Query(RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECT_COLLECTIONS));
    if (!result)
        return stocks;

    stocks.reserve(result->GetRowCount());
    do
    {
        Field* fields = result->Fetch();
        stocks.push_back({ fields[0].GetUInt32(), fields[1].GetUInt32(), fields[2].GetUInt32(), fields[3].GetUInt8() != 0 });
    } while (result->NextRow());

    return stocks;
}

std::vector<IGameObjectCollectionStorage::SpawnRow> GameObjectCollectionDatabaseStorage::LoadSpawns()
{
    std::vector<SpawnRow> spawns;

    PreparedQueryResult result = RoleplayDatabase.Query(RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECT_COLLECTION_SPAWNS));
    if (!result)
        return spawns;

    spawns.reserve(result->GetRowCount());
    do
    {
        Field* fields = result->Fetch();
        spawns.push_back({ fields[0].GetUInt64(), fields[1].GetUInt32(), fields[2].GetUInt32() });
    } while (result->NextRow());

    return spawns;
}

bool GameObjectCollectionDatabaseStorage::VerifySpawnCount(std::size_t loaded)
{
    QueryResult result = RoleplayDatabase.Query("SELECT COUNT(*) FROM gameobject_collection_spawn");
    return result && result->Fetch()[0].GetUInt64() == loaded;
}

bool GameObjectCollectionDatabaseStorage::SaveStocks(uint32 bnetAccountId, std::vector<Stock> const& stocks)
{
    RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
    for (Stock const& stock : stocks)
        AppendStock(trans, bnetAccountId, stock);
    RoleplayDatabase.DirectCommitTransaction(trans);

    for (Stock const& stock : stocks)
        if (!StockIs(bnetAccountId, stock))
            return false;

    return true;
}

bool GameObjectCollectionDatabaseStorage::SavePlacement(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock)
{
    RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
    AppendStock(trans, bnetAccountId, stock);

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_GAMEOBJECT_COLLECTION_SPAWN);
    stmt->setUInt64(0, spawnId);
    stmt->setUInt32(1, bnetAccountId);
    stmt->setUInt32(2, stock.Entry);
    trans->Append(stmt);
    RoleplayDatabase.DirectCommitTransaction(trans);

    // The transaction is all or nothing, so the mark of the spawn tells whether it went through:
    // a mark left by an earlier gameobject with this spawn id would name another account or entry,
    // and the stock is checked as well.
    stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECT_COLLECTION_SPAWN);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
        return false;

    Field const* fields = result->Fetch();
    return fields[0].GetUInt32() == bnetAccountId && fields[1].GetUInt32() == stock.Entry && StockIs(bnetAccountId, stock);
}

bool GameObjectCollectionDatabaseStorage::SaveReturn(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock)
{
    RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_GAMEOBJECT_COLLECTION_SPAWN);
    stmt->setUInt64(0, spawnId);
    trans->Append(stmt);

    AppendStock(trans, bnetAccountId, stock);
    RoleplayDatabase.DirectCommitTransaction(trans);

    // COUNT always returns a row, so an empty result means the check itself failed.
    stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECT_COLLECTION_SPAWN_COUNT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    return result && result->Fetch()[0].GetUInt64() == 0 && StockIs(bnetAccountId, stock);
}

bool GameObjectCollectionDatabaseStorage::SpawnRowExists(ObjectGuid::LowType spawnId)
{
    WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_SEL_GAMEOBJECT_SPAWN_COUNT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = WorldDatabase.Query(stmt);
    return !result || result->Fetch()[0].GetUInt64() != 0;
}
