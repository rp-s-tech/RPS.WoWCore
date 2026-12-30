#include "RoleplayPropertyRecoveryRefund.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyMarket.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "StringFormat.h"
#include <algorithm>
#include <chrono>
#include <set>

namespace RpsProperty::Market::Refund
{
namespace
{
    constexpr uint64 Limit = 1'000'000'000'000;
    using Clock = std::chrono::steady_clock;
    bool Ready = false;
    bool Reading = false;
    uint32 InFlight = 0;
    uint64 Cursor = 0;
    QueryCallbackProcessor Reads;
    AsyncCallbackProcessor<TransactionCallback> Commits;

    void RequireOne(CharacterDatabaseTransaction const& tx)
    {
        tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE ROW_COUNT()<>1");
    }

    void Pay(Field const* row)
    {
        uint64 const property = row[0].GetUInt64(), quote = row[1].GetUInt64(), owner = row[2].GetUInt64();
        uint32 const account = row[3].GetUInt32(), revision = row[4].GetUInt32(), remaining = row[5].GetUInt32();
        bool const missing = row[6].IsNull();
        uint64 const balance = missing ? 0 : row[6].GetUInt64();
        uint64 const walletRevision = missing ? 0 : row[7].GetUInt64();
        uint64 const amount = std::min<uint64>(remaining, Limit - balance);

        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        // Every payment is independent of the operation which freed capacity.
        // Lock wallet first, then the original refund. Replays cannot reuse an
        // installment even if COMMIT succeeded but its acknowledgement was lost.
        if (missing)
            LockWallet(tx, owner);
        tx->PAppend("UPDATE rps_property_trade_wallet SET balance=balance+{},revision=revision+1 "
            "WHERE ownerGuid={} AND balance={} AND revision={} AND revision<18446744073709551615",
            amount, owner, balance, walletRevision);
        RequireOne(tx);
        tx->PAppend("UPDATE rps_property_refund SET remaining={},revision=revision+1,settledAt={} "
            "WHERE propertyId={} AND quoteId={} AND ownerGuid={} AND bnetAccountId={} "
            "AND revision={} AND remaining={} AND settledAt IS NULL "
            "AND totalAmount=(SELECT amount FROM rps_property_trade_receipt WHERE quoteId={} AND propertyId={} "
            "AND operation='expired' AND ownerGuid={} AND bnetAccountId={})+{}+"
            "(SELECT COALESCE(SUM(amount),0) FROM rps_property_refund_payment WHERE propertyId={})",
            remaining - amount, amount == remaining ? "UNIX_TIMESTAMP()" : "NULL",
            property, quote, owner, account, revision, remaining, quote, property, owner, account, remaining, property);
        RequireOne(tx);
        tx->PAppend("INSERT INTO rps_property_refund_payment(propertyId,revision,amount,balanceBefore,balanceAfter,createdAt) "
            "VALUES ({},{},{},{},{},UNIX_TIMESTAMP())", property, revision + 1, amount, balance, balance + amount);
        RequireOne(tx);
        ++InFlight;
        Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([property](bool ok)
        {
            --InFlight;
            if (!ok)
                TC_LOG_WARN("housing", "RPS refund for property {} awaiting reconciliation", property);
        });
    }
}

void Initialize()
{
    QueryResult tables = CharacterDatabase.Query(
        "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
        "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND "
        "((c.table_name='rps_property_refund' AND ((c.column_name='propertyId' AND c.column_key='PRI') "
        "OR c.column_name IN ('quoteId','ownerGuid','bnetAccountId','totalAmount','remaining','revision','settledAt'))) "
        "OR (c.table_name='rps_property_refund_payment' AND ((c.column_name IN ('propertyId','revision') AND c.column_key='PRI') "
        "OR c.column_name IN ('amount','balanceBefore','balanceAfter','createdAt'))))");
    Ready = tables && tables->Fetch()[0].GetUInt64() == 14;
    if (!Ready)
        TC_LOG_WARN("housing", "RPS deferred refunds unavailable. Apply the property refund migration before enabling capped refunds.");
}

bool Available() { return Ready; }

void LockWallet(CharacterDatabaseTransaction const& tx, uint64 owner)
{
    // The trade schema defines a missing wallet as zero. Never overwrite a
    // concurrent grant, deposit or purchase. The next statement reads the lock.
    tx->PAppend("INSERT INTO rps_property_trade_wallet(ownerGuid,balance,revision) VALUES ({},0,0) "
        "ON DUPLICATE KEY UPDATE ownerGuid=ownerGuid", owner);
}

void Append(CharacterDatabaseTransaction const& tx, Unit const& lease, Record const& scene, uint64 quote)
{
    // Keep the original receipt truthful. It records only the amount credited
    // now. The remaining obligation survives removal of the scene and any
    // subsequent reuse of the address by another character.
    tx->PAppend("INSERT INTO rps_property_trade_receipt "
        "(quoteId,ownerGuid,bnetAccountId,unitId,revision,generation,propertyId,profileId,kind,spawnId,entry,mapId,"
        "operation,amount,balanceBefore,balanceAfter,paidUntil,createdAt) "
        "SELECT {},ownerGuid,{},{},{},{},{},{},0,0,0,0,'expired',LEAST({},{}-balance),balance,"
        "LEAST({},balance+{}),0,UNIX_TIMESTAMP() FROM rps_property_trade_wallet "
        "WHERE ownerGuid={} AND balance<={} FOR UPDATE",
        quote, scene.Account, lease.Id, lease.Revision + 1, lease.Generation, scene.Id, scene.Profile,
        lease.Refund, Limit, Limit, lease.Refund, scene.Owner, Limit);
    RequireOne(tx);
    tx->PAppend("UPDATE rps_property_trade_wallet SET balance=LEAST({},balance+{}),revision=revision+1 "
        "WHERE ownerGuid={} AND revision<18446744073709551615", Limit, lease.Refund, scene.Owner);
    RequireOne(tx);
    tx->PAppend("INSERT INTO rps_property_refund(propertyId,quoteId,ownerGuid,bnetAccountId,totalAmount,remaining) "
        "SELECT propertyId,quoteId,ownerGuid,bnetAccountId,{},{}-amount FROM rps_property_trade_receipt "
        "WHERE quoteId={} AND amount<{}", lease.Refund, lease.Refund, quote, lease.Refund);
}

void Update()
{
    if (!Ready)
        return;
    Reads.ProcessReadyCallbacks();
    Commits.ProcessReadyCallbacks();
    static Clock::time_point next;
    auto const now = Clock::now();
    if (Reading || InFlight || now < next)
        return;
    next = now + std::chrono::seconds(10);
    Reading = true;
    // A circular cursor avoids starvation on a busy account or a stale row.
    std::string sql = Trinity::StringFormat(
        "SELECT d.propertyId,d.quoteId,d.ownerGuid,d.bnetAccountId,d.revision,d.remaining,w.balance,w.revision "
        "FROM rps_property_refund d LEFT JOIN rps_property_trade_wallet w ON w.ownerGuid=d.ownerGuid "
        "WHERE d.settledAt IS NULL AND d.remaining>0 AND d.propertyId>{} AND (w.ownerGuid IS NULL OR w.balance<{}) "
        "ORDER BY d.propertyId LIMIT 16", Cursor, Limit);
    Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([](QueryResult result)
    {
        Reading = false;
        if (!result)
        {
            Cursor = 0;
            return;
        }
        std::set<uint64> owners;
        do
        {
            Field const* row = result->Fetch();
            Cursor = row[0].GetUInt64();
            if (owners.insert(row[2].GetUInt64()).second)
                Pay(row);
        } while (result->NextRow());
    }));
}
}
