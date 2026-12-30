#include "RoleplayCollectionTradeStore.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecorLinks.h"
#include "StringFormat.h"
#include <chrono>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>

namespace RpsCollection::Trade::Store
{
    namespace
    {
        using RpsWorldDecor::Links::Guard;
        using Clock = std::chrono::steady_clock;
        constexpr uint64 MaxBalance = 1'000'000'000'000; // Shared with property trade and grants.
        constexpr uint32 MaxProducts = 5000;
        QueryCallbackProcessor Reads;
        AsyncCallbackProcessor<TransactionCallback> Writes;
        Clock::time_point NextProbe;
        bool Ready = false;
        // An ACK or a matching receipt is durable evidence of payment even if
        // a later read fails. Retain only unresolved requests, on WORLD.
        std::unordered_set<uint64> Confirmed;

        // The collection loader already verifies the item, placement, grant and
        // guard tables. A direct query against a missing column can be fatal.
        constexpr char Schema[] =
            "SELECT COUNT(*),"
            "(SELECT COUNT(*) FROM (SELECT table_name,index_name,"
                "GROUP_CONCAT(column_name ORDER BY seq_in_index) AS namesList "
                "FROM information_schema.statistics WHERE table_schema=DATABASE() AND non_unique=0 "
                "AND table_name IN ('rps_collection_vendor','rps_collection_trade','rps_property_trade_wallet') "
                "GROUP BY table_name,index_name HAVING COUNT(sub_part)=0) k WHERE "
                "(k.table_name='rps_collection_vendor' AND k.namesList='vendorEntry,decorEntry' AND k.index_name='PRIMARY') OR "
                "(k.table_name='rps_collection_trade' AND ((k.namesList='token' AND k.index_name='PRIMARY') OR "
                    "k.namesList='itemId,revision')) OR "
                "(k.table_name='rps_property_trade_wallet' AND k.namesList='ownerGuid' AND k.index_name='PRIMARY')) "
            "FROM information_schema.columns c JOIN information_schema.tables t "
            "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND ("
                "(c.table_name='characters' AND c.column_name IN ('guid','account','deleteDate')) OR "
                "(c.is_nullable='NO' AND c.extra NOT LIKE '%GENERATED%' "
                "AND (c.column_type LIKE '%unsigned' OR c.column_type='varbinary(512)') AND ("
                    "(c.table_name='rps_property_trade_wallet' AND c.data_type='bigint' "
                        "AND c.column_name IN ('ownerGuid','balance','revision')) OR "
                    "(c.table_name='rps_collection_vendor' AND t.table_comment='rps_collection_vendor/v1' AND ("
                        "(c.data_type='int' AND c.column_name IN ('vendorEntry','decorEntry','stock','version')) OR "
                        "(c.data_type='bigint' AND c.column_name IN ('price','buyback')))) OR "
                    "(c.table_name='rps_collection_trade' AND t.table_comment='rps_collection_trade/v1' AND ("
                        "(c.data_type='bigint' AND c.column_name IN ('token','itemId','revision','sellerGuid','buyerGuid',"
                            "'price','fee','createdAt')) OR "
                        "(c.data_type='int' AND c.column_name IN ('sellerAccount','buyerAccount','vendorEntry','version',"
                            "'decorEntry','dye0','dye1','dye2')) OR "
                        "(c.data_type='tinyint' AND c.column_name='kind') OR "
                        "(c.column_type='varbinary(512)' AND c.column_name='payload'))))))";

        bool Valid(Deal const& d)
        {
            Item copy = d.Next;
            if (!d.Token || d.Price > MaxBalance || copy.Key >= (Id(1) << 63)
                || copy.Source != Origin::Personal || copy.Kind != Form::Decor
                || copy.Status != (d.Type == Kind::SellNpc ? State::Retired : State::Stored))
                return false;
            // Retiring a copy requires a valid stored copy as its input.
            copy.Status = State::Stored;
            if (!IsValidItem(copy) || (d.Type != Kind::BuyNpc && copy.Revision < 2)
                || copy.Account != (d.Type == Kind::SellNpc ? d.SellerAccount : d.BuyerAccount))
                return false;
            bool const seller = d.Seller && d.SellerAccount && d.SellerGameAccount;
            bool const buyer = d.Buyer && d.BuyerAccount && d.BuyerGameAccount;
            bool const npc = d.Vendor && d.Version && d.Version < std::numeric_limits<uint32>::max() && d.Price && !d.Fee;
            switch (d.Type)
            {
                case Kind::Gift:
                case Kind::Sale:
                    return seller && buyer && d.Seller != d.Buyer && d.SellerAccount != d.BuyerAccount
                        && d.SellerGameAccount != d.BuyerGameAccount && !d.Vendor && !d.Version
                        && (d.Type == Kind::Gift ? !d.Price && !d.Fee : d.Price && d.Fee == (d.Price + 19) / 20);
                case Kind::BuyNpc:
                    return npc && buyer && !d.Seller && !d.SellerAccount && !d.SellerGameAccount
                        && copy.Revision == 1 && copy.Author == d.Buyer && !copy.Go && !copy.PairVersion
                        && !copy.Colors[0] && !copy.Colors[1] && !copy.Colors[2];
                case Kind::SellNpc:
                    return npc && seller && !d.Buyer && !d.BuyerAccount && !d.BuyerGameAccount;
            }
            return false;
        }

        std::string Payload(Deal const& d)
        {
            Item const& i = d.Next;
            return Trinity::StringFormat("trade:1:{}:seller={},{},{}:buyer={},{},{}:vendor={},{}:payment={},{}:"
                "item={},{},{},{},{},{},{},{},{},{},{}", uint32(d.Type),
                d.Seller, d.SellerAccount, d.SellerGameAccount, d.Buyer, d.BuyerAccount, d.BuyerGameAccount,
                d.Vendor, d.Version, d.Price, d.Fee, i.Key, i.Revision, i.Author, i.Account, uint32(i.Status),
                i.Decor, i.Go, i.PairVersion, i.Colors[0], i.Colors[1], i.Colors[2]);
        }

        // Reuse the purchase rule for the live quote and the locked write.
        // A player trade preserves the original purchaser as author.
        std::string PurchaseProof(Deal const* committing)
        {
            return Trinity::StringFormat(" AND EXISTS (SELECT 1 FROM rps_collection_trade a "
                "WHERE a.itemId=i.itemId AND a.revision=1 AND a.kind=2 AND a.decorEntry=i.decorEntry "
                "AND a.buyerGuid=i.authorGuid AND i.sourceKey=CONCAT('vendor:',a.token) AND a.price>{}{})",
                committing ? std::to_string(committing->Price) : "v.buyback", committing ? " FOR UPDATE" : "");
        }

        void WriteItem(CharacterDatabaseTransaction const& tx, Deal const& d)
        {
            Item const& i = d.Next;
            // Count even offers and pending copies omitted from the live shelf.
            // A vendor buyback can free a slot on an already full account.
            if (d.BuyerAccount)
                tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) v "
                    "WHERE (SELECT COUNT(*) FROM rps_collection_item WHERE bnetAccountId={} "
                    "AND origin IN (0,2) AND state<>3 FOR UPDATE)>={}", d.BuyerAccount, TradeOwnershipLimit);
            if (d.Vendor)
            {
                bool const buy = d.Type == Kind::BuyNpc;
                tx->PAppend("UPDATE rps_collection_vendor SET stock=stock{},version=version+1 "
                    "WHERE vendorEntry={} AND decorEntry={} AND version={} AND {}={} AND {} "
                    "AND price<={} AND buyback<price",
                    buy ? "-1" : "+1", d.Vendor, i.Decor, d.Version, buy ? "price" : "buyback", d.Price,
                    buy ? "stock>0" : "stock<4294967295", MaxBalance);
                Guard(tx);
            }
            if (d.Type == Kind::BuyNpc)
            {
                tx->PAppend("INSERT INTO rps_collection_item(itemId,bnetAccountId,authorGuid,origin,form,decorEntry,state,revision,sourceKey) "
                    "VALUES ({},{},{},0,1,{},0,1,'vendor:{}')", i.Key, i.Account, i.Author, i.Decor, d.Token);
                Guard(tx);
                return;
            }

            std::string const proof = d.Type == Kind::SellNpc ? PurchaseProof(&d) : "";
            tx->PAppend("UPDATE rps_collection_item i SET bnetAccountId={},state={},revision=revision+1 "
                "WHERE i.itemId={} AND i.bnetAccountId={} AND i.authorGuid={} AND i.revision={} "
                "AND i.origin=0 AND i.form=1 AND i.state=0 AND i.decorEntry={} AND i.goEntry={} AND i.pairVersion={} "
                "AND i.dye0={} AND i.dye1={} AND i.dye2={} "
                "AND NOT EXISTS (SELECT 1 FROM rps_collection_placement WHERE itemId=i.itemId FOR UPDATE) "
                "AND NOT EXISTS (SELECT 1 FROM rps_collection_grant WHERE itemId=i.itemId FOR UPDATE){}",
                i.Account, uint32(i.Status), i.Key, d.SellerAccount, i.Author, i.Revision - 1, i.Decor,
                i.Go, i.PairVersion, i.Colors[0], i.Colors[1], i.Colors[2], proof);
            Guard(tx);
        }

        void Participant(CharacterDatabaseTransaction const& tx, uint64 guid, uint32 gameAccount, uint64 amount, bool debit)
        {
            if (!guid)
                return;
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) v "
                "WHERE NOT EXISTS (SELECT 1 FROM characters WHERE guid={} AND account={} AND deleteDate IS NULL FOR UPDATE)",
                guid, gameAccount);
            if (!amount)
                return;
            if (debit)
                tx->PAppend("UPDATE rps_property_trade_wallet SET balance=balance-{},revision=revision+1 "
                    "WHERE ownerGuid={} AND balance BETWEEN {} AND {} AND revision<18446744073709551615",
                    amount, guid, amount, MaxBalance);
            else
            {
                tx->PAppend("INSERT INTO rps_property_trade_wallet(ownerGuid) VALUES ({}) ON DUPLICATE KEY UPDATE ownerGuid=ownerGuid", guid);
                tx->PAppend("UPDATE rps_property_trade_wallet SET balance=balance+{},revision=revision+1 "
                    "WHERE ownerGuid={} AND balance<={} AND revision<18446744073709551615", amount, guid, MaxBalance - amount);
            }
            Guard(tx);
        }

        void Append(CharacterDatabaseTransaction const& tx, Deal const& d)
        {
            Item const& i = d.Next;
            tx->PAppend("INSERT INTO rps_collection_trade(token,kind,itemId,revision,sellerGuid,buyerGuid,sellerAccount,buyerAccount,"
                "vendorEntry,version,decorEntry,dye0,dye1,dye2,price,fee,createdAt,payload) "
                "VALUES ({},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},UNIX_TIMESTAMP(),'{}')",
                d.Token, uint32(d.Type), i.Key, i.Revision, d.Seller, d.Buyer, d.SellerAccount, d.BuyerAccount,
                d.Vendor, d.Version, i.Decor, i.Colors[0], i.Colors[1], i.Colors[2], d.Price, d.Fee, Payload(d));
            Guard(tx);
            WriteItem(tx, d);
            // Opposite-direction deals lock characters and wallets in GUID order.
            if (d.Seller < d.Buyer)
                Participant(tx, d.Seller, d.SellerGameAccount, d.Price - d.Fee, false);
            Participant(tx, d.Buyer, d.BuyerGameAccount, d.Price, true);
            if (d.Seller >= d.Buyer)
                Participant(tx, d.Seller, d.SellerGameAccount, d.Price - d.Fee, false);
        }

        void ReadReceipt(Deal const& d, std::function<void(Outcome)> done)
        {
            Item const& i = d.Next;
            // Read only a yes/no answer in the same snapshot as the receipt.
            // Missing wallets start at zero. Never inspect a reassigned character.
            bool const debit = d.Type == Kind::Sale || d.Type == Kind::BuyNpc;
            std::string const shortfall = debit ? Trinity::StringFormat(
                "COUNT(*)=0 AND EXISTS (SELECT 1 FROM characters c LEFT JOIN rps_property_trade_wallet w "
                "ON w.ownerGuid=c.guid WHERE c.guid={} AND c.account={} AND c.deleteDate IS NULL "
                "AND COALESCE(w.balance,0)<{})", d.Buyer, d.BuyerGameAccount, d.Price) : "0";
            std::string sql = Trinity::StringFormat(
                "SELECT COUNT(*),COUNT(CASE WHEN t.payload='{}' THEN 1 END),"
                "COUNT(CASE WHEN i.bnetAccountId={} AND i.revision={} AND i.state={} AND i.authorGuid={} "
                "AND i.origin=0 AND i.form=1 AND i.decorEntry={} AND i.goEntry={} AND i.pairVersion={} "
                "AND i.dye0={} AND i.dye1={} AND i.dye2={} THEN 1 END),CAST({} AS UNSIGNED) "
                "FROM rps_collection_trade t LEFT JOIN rps_collection_item i ON i.itemId=t.itemId "
                "WHERE t.token={}", Payload(d), i.Account, i.Revision, uint32(i.Status), i.Author,
                i.Decor, i.Go, i.PairVersion, i.Colors[0], i.Colors[1], i.Colors[2], shortfall, d.Token);
            Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
                [token = d.Token, debit, done = std::move(done)](QueryResult result)
            {
                Field const* row = result ? result->Fetch() : nullptr;
                if (!row)
                    return done(Outcome::Unknown);
                if (row[0].GetUInt64() != 1 || row[1].GetUInt64() != 1)
                {
                    if (Confirmed.contains(token))
                        return done(Outcome::Unknown);
                    if (debit && !row[0].GetUInt64() && row[3].GetUInt64() == 1)
                        return done(Outcome::InsufficientFunds);
                    return done(Outcome::Rejected);
                }
                // A receipt with a conflicting current item cannot be published
                // into the ledger or safely treated as a rollback.
                if (row[2].GetUInt64() != 1)
                {
                    Confirmed.insert(token);
                    return done(Outcome::Unknown);
                }
                Confirmed.erase(token);
                done(Outcome::Committed);
            }));
        }

        void Reconcile(Deal const& d, std::function<void(Outcome)> done)
        {
            // The very first statement inserts the receipt. An in-flight COMMIT
            // owns that key until it commits or rolls back. MariaDB ignores a
            // locking read in autocommit, so wait in a separate worker transaction
            // before interpreting an absent receipt as rejection. DO returns no
            // result set to the transaction executor.
            auto tx = CharacterDatabase.BeginTransaction();
            tx->RequireSession();
            tx->PAppend("DO (SELECT token FROM rps_collection_trade WHERE token={} FOR UPDATE)", d.Token);
            Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
                [d, done = std::move(done)](bool settled) mutable
            {
                if (!settled)
                    return done(Outcome::Unknown);
                ReadReceipt(d, std::move(done));
            });
        }
    }

    bool Update()
    {
        if (!IsWorldThread() || !Enabled())
            return false;
        if (Clock::now() >= NextProbe)
        {
            NextProbe = Clock::time_point::max();
            Reads.AddCallback(CharacterDatabase.AsyncQuery(Schema).WithCallback([](QueryResult result)
            {
                Field const* row = result ? result->Fetch() : nullptr;
                if (!row)
                {
                    NextProbe = Clock::now() + std::chrono::seconds(5);
                    TC_LOG_WARN("housing", "Collection trade schema query failed, retrying in 5 seconds");
                    return;
                }
                Ready = row[0].GetUInt64() == 30 && row[1].GetUInt64() == 4;
                if (!Ready)
                    TC_LOG_ERROR("housing", "Collection trade disabled: missing or incompatible Characters trade schema");
            }));
        }
        Writes.ProcessReadyCallbacks();
        Reads.ProcessReadyCallbacks();
        return Ready;
    }

    void Commit(Deal const& d, std::function<void(Outcome)> done)
    {
        if (!done)
            return;
        if (!IsWorldThread() || !Ready || !Valid(d))
            return done(Outcome::Rejected);
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        Append(tx, d);
        Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [d, done = std::move(done)](bool acknowledged) mutable
        {
            if (!acknowledged)
                return Reconcile(d, std::move(done));
            Confirmed.insert(d.Token);
            ReadReceipt(d, std::move(done));
        });
    }

    void Resolve(Deal const& d, std::function<void(Outcome)> done)
    {
        if (!done)
            return;
        if (!IsWorldThread() || !Ready || !Valid(d))
            return done(Outcome::Unknown);
        if (Confirmed.contains(d.Token))
            return ReadReceipt(d, std::move(done));
        Reconcile(d, std::move(done));
    }

    void Products(uint32 vendor, Item const* selling, std::function<void(std::vector<Product>)> done)
    {
        if (!done)
            return;
        if (!IsWorldThread() || !Ready || !vendor)
            return done({});
        std::string sql = Trinity::StringFormat("SELECT decorEntry,version,price,buyback,stock FROM rps_collection_vendor "
            "WHERE vendorEntry={} AND decorEntry>0 AND version BETWEEN 1 AND 4294967294 "
            "AND price BETWEEN 1 AND {} AND buyback<price ORDER BY decorEntry LIMIT {}", vendor, MaxBalance, MaxProducts + 1);
        if (selling)
        {
            Item const& i = *selling;
            if (!IsValidItem(i) || i.Source != Origin::Personal || i.Status != State::Stored)
                return done({});
            // Count the bounded catalog before filtering it to a single model,
            // otherwise selling could bypass the limit on an oversized vendor.
            sql = Trinity::StringFormat("WITH products AS ({}) "
                "SELECT v.decorEntry,v.version,v.price,v.buyback,v.stock FROM products v "
                "JOIN rps_collection_item i ON i.decorEntry=v.decorEntry "
                "WHERE (SELECT COUNT(*) FROM products)<={} AND v.buyback>0 AND v.stock<4294967295 "
                "AND i.itemId={} AND i.bnetAccountId={} AND i.revision={} AND i.authorGuid={} "
                "AND i.origin=0 AND i.form=1 AND i.state=0 AND i.decorEntry={} AND i.goEntry={} AND i.pairVersion={} "
                "AND i.dye0={} AND i.dye1={} AND i.dye2={}{}",
                sql, MaxProducts, i.Key, i.Account, i.Revision, i.Author, i.Decor, i.Go, i.PairVersion,
                i.Colors[0], i.Colors[1], i.Colors[2], PurchaseProof(nullptr));
        }
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([vendor, done = std::move(done)](QueryResult result)
        {
            std::vector<Product> products;
            if (result)
            {
                if (result->GetRowCount() > MaxProducts)
                {
                    TC_LOG_ERROR("housing", "Collection vendor {} exceeds {} products, refusing partial catalog", vendor, MaxProducts);
                    return done({});
                }
                products.reserve(size_t(result->GetRowCount()));
                do
                {
                    Field const* row = result->Fetch();
                    products.push_back({ row[0].GetUInt32(), row[1].GetUInt32(), row[2].GetUInt64(),
                        row[3].GetUInt64(), row[4].GetUInt32() });
                } while (result->NextRow());
            }
            done(std::move(products));
        }));
    }
}
