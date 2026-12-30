#include "RoleplayCollectionGrantWrite.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "Random.h"
#include "RoleplayCollectionHomeWrite.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecorLinks.h"
#include "StringFormat.h"
#include <chrono>
#include <string>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GrantWrite
{
    namespace
    {
        // BEGIN GRANT SQL
        struct RequestData
        {
            Item const& Placed;
            uint64 Actor;
            uint64 Recipient;
            uint64 ExpiresAt;
            bool Revoke;
            uint64 Nonce;
        };

        bool Valid(RequestData const& r)
        {
            Item const& item = r.Placed;
            return r.Actor && r.Recipient && r.Actor != r.Recipient && r.Nonce && IsValidItem(item)
                && item.Placed && item.Placed->Placer == r.Actor && item.Placed->Location.Type == Area::House
                && item.Kind == Form::Decor && (item.Source == Origin::Personal || item.Source == Origin::Legacy);
        }

        std::string Payload(RequestData const& r)
        {
            Placement const& p = *r.Placed.Placed;
            Scope const& home = p.Location;
            return Trinity::StringFormat("grant:1:item={}:rev={}:object={}:scope={},{},{},{}:recipient={}:revoke={}:until={}",
                r.Placed.Key, r.Placed.Revision, p.Object, home.Scene, home.UnitId, home.Generation, home.Map,
                r.Recipient, uint32(r.Revoke), r.Revoke ? 1 : r.ExpiresAt);
        }

        std::string GrantWhere(RequestData const& r)
        {
            Scope const& home = r.Placed.Placed->Location;
            return Trinity::StringFormat("g.itemId={} AND g.characterGuid={} AND g.scopeType=1 AND g.scopeId={} "
                "AND g.unitId={} AND g.generation={} AND g.actions=1",
                r.Placed.Key, r.Recipient, home.Scene, home.UnitId, home.Generation);
        }

        void Append(CharacterDatabaseTransaction const& tx, RequestData const& r)
        {
            using RpsWorldDecor::Links::Guard;
            if (!Valid(r))
            {
                tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
                return;
            }

            Item const& item = r.Placed;
            Scope const& home = item.Placed->Location;
            HomeWrite::LockHome(tx, home, r.Actor, item.Account);
            // Use the same lock order as a home edit. The copy has its own
            // revision and must not change when only a permission is updated.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) v "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_item WHERE itemId={} AND revision={} AND state=1 "
                "AND bnetAccountId={} AND authorGuid={} AND origin={} AND form=1 AND decorEntry={} AND goEntry={} "
                "AND pairVersion={} AND dye0={} AND dye1={} AND dye2={} FOR UPDATE)",
                item.Key, item.Revision, item.Account, item.Author, uint32(item.Source), item.Decor, item.Go,
                item.PairVersion, item.Colors[0], item.Colors[1], item.Colors[2]);
            HomeWrite::LockPlacement(tx, item);

            // Deleting a guest must not prevent the owner from revoking a previous grant.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) v "
                "WHERE NOT EXISTS (SELECT 1 FROM characters WHERE guid={} AND deleteDate IS NULL FOR UPDATE) "
                "OR ({}=0 AND NOT EXISTS (SELECT 1 FROM characters WHERE guid={} AND deleteDate IS NULL FOR UPDATE)) "
                "OR EXISTS (SELECT 1 FROM rps_collection_grant WHERE itemId={} AND characterGuid={} "
                "AND revision=18446744073709551615 FOR UPDATE)",
                r.Actor, uint32(r.Revoke), r.Recipient, item.Key, r.Recipient);

            if (r.Revoke)
            {
                // Keep the tombstone so a later regrant cannot reuse a stale revision.
                tx->PAppend("UPDATE rps_collection_grant g SET expiresAt=1,revision=revision+1 WHERE {}", GrantWhere(r));
                Guard(tx);
            }
            else
            {
                // An upsert reports one affected row on insert and two on update.
                // The guarded receipt below checks the single resulting grant.
                tx->PAppend("INSERT INTO rps_collection_grant(itemId,characterGuid,scopeType,scopeId,unitId,generation,"
                    "actions,expiresAt,revision) VALUES ({},{},1,{},{},{},1,{},1) "
                    "ON DUPLICATE KEY UPDATE expiresAt={},revision=revision+1",
                    item.Key, r.Recipient, home.Scene, home.UnitId, home.Generation, r.ExpiresAt, r.ExpiresAt);
            }

            tx->PAppend("INSERT INTO rps_collection_receipt(actorGuid,requestId,payload,result,createdAt) "
                "SELECT {},{},'{}',CONCAT('ok:grant:',g.revision),UNIX_TIMESTAMP() FROM rps_collection_grant g "
                "WHERE {} AND g.expiresAt={} FOR UPDATE", r.Actor, r.Nonce, Payload(r), GrantWhere(r), r.Revoke ? 1 : r.ExpiresAt);
            Guard(tx);

            // UNIX_TIMESTAMP() is fixed at statement start. Check deadlines again
            // after any wait on the unit, characters, grant or receipt.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) v "
                "WHERE ({}<>0 AND {}<=UNIX_TIMESTAMP()) OR EXISTS (SELECT 1 FROM rps_property_unit "
                "WHERE unitId={} AND contract=0 AND paidUntil<=UNIX_TIMESTAMP() FOR UPDATE)",
                r.Revoke ? 0 : r.ExpiresAt, r.ExpiresAt, home.UnitId);
        }

        std::string Verification(RequestData const& r)
        {
            // A locking read on the primary waits out an in-flight COMMIT even
            // when the transaction connection lost its acknowledgement.
            return Trinity::StringFormat("SELECT "
                "(SELECT COUNT(*) FROM rps_collection_receipt WHERE actorGuid={} AND requestId={} FOR UPDATE) AS seen,"
                "(SELECT COUNT(*) FROM rps_collection_receipt x JOIN rps_collection_grant g ON {} "
                "WHERE x.actorGuid={} AND x.requestId={} AND x.payload='{}' AND g.expiresAt={} "
                "AND x.result=CONCAT('ok:grant:',g.revision) FOR UPDATE) AS matched",
                r.Actor, r.Nonce, GrantWhere(r), r.Actor, r.Nonce, Payload(r), r.Revoke ? 1 : r.ExpiresAt);
        }
        // END GRANT SQL

        using Clock = std::chrono::steady_clock;
        struct Write
        {
            std::string Check;
            std::function<void(bool)> Done;
            Clock::time_point RetryAt = Clock::time_point::max();
            bool Acknowledged = false;
            bool Warned = false;
        };

        std::unordered_map<uint64, Write> Writes;
        AsyncCallbackProcessor<TransactionCallback> Commits;
        QueryCallbackProcessor Checks;

        void Verify(uint64 nonce)
        {
            Write& write = Writes.at(nonce);
            write.RetryAt = Clock::time_point::max();
            Checks.AddCallback(CharacterDatabase.AsyncQuery(write.Check.c_str()).WithCallback([nonce](QueryResult result)
            {
                Write& pending = Writes.at(nonce);
                Field const* row = result ? result->Fetch() : nullptr;
                bool const applied = row && row[1].GetUInt64() == 1;
                bool const rolledBack = row && !pending.Acknowledged && !row[0].GetUInt64();
                // A receipt can outlive the permission it created (another
                // writer revoked it, or the item left the house). There is no
                // in-memory grant to publish. Do not retry a stale result or
                // hold the whole property indefinitely.
                bool const superseded = row && row[0].GetUInt64() && !applied;
                if (superseded)
                    TC_LOG_WARN("housing", "Collection grant {} no longer matches the current permission", nonce);
                if (!applied && !rolledBack && !superseded)
                {
                    if (!pending.Warned)
                        TC_LOG_ERROR("housing", "Unconfirmed collection grant {}, keeping house reserved", nonce);
                    pending.Warned = true;
                    pending.RetryAt = Clock::now() + std::chrono::seconds(5);
                    return;
                }
                auto done = std::move(pending.Done);
                Writes.erase(nonce);
                done(applied);
            }));
        }
    }

    bool Start(Item const& placed, uint64 actor, uint64 recipient, uint64 expiresAt, bool revoke,
        std::function<void(bool)> done)
    {
        if (!IsWorldThread() || !GuestMoveEnabled() || !done)
            return false;
        uint64 const nonce = (uint64(rand32()) << 32) | rand32();
        RequestData const request{ placed, actor, recipient, expiresAt, revoke, nonce };
        if (!Valid(request) || Writes.contains(nonce))
            return false;

        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        Append(tx, request);
        Writes.emplace(nonce, Write{ Verification(request), std::move(done) });
        Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([nonce](bool acknowledged)
        {
            Writes.at(nonce).Acknowledged = acknowledged;
            Verify(nonce);
        });
        return true;
    }

    void Update()
    {
        if (!IsWorldThread() || !GuestMoveEnabled())
            return;
        Commits.ProcessReadyCallbacks();
        Checks.ProcessReadyCallbacks();
        auto const now = Clock::now();
        for (auto const& [nonce, pending] : Writes)
            if (now >= pending.RetryAt)
                Verify(nonce);
    }
}
