"""Exercise the actual trade writer with a recording transaction and optional isolated InnoDB."""

from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest

if __package__:
    from . import test_collection_write_mysql as fixtures
else:
    import test_collection_write_mysql as fixtures


ROOT = Path(__file__).resolve().parents[1]
RP = ROOT / "src/server/game/RolePlay"
COMPILER = "cl.exe" if os.name == "nt" else "g++"


def build(directory):
    # Keep the production writer, format checks, callback processor and row-count guard.
    (directory / "DatabaseEnvFwd.h").write_text(
        "#pragma once\nstruct Recorder;\nusing CharacterDatabaseTransaction = Recorder*;\n")
    (directory / "Log.h").write_text("#define TC_LOG_ERROR(...) ((void)0)\n#define TC_LOG_WARN(...) ((void)0)\n")
    (directory / "DatabaseEnv.h").write_text(r"""
        #pragma once
        #include "AsyncCallbackProcessor.h"
        #include "DatabaseEnvFwd.h"
        #include "StringFormat.h"
        #include <cassert>
        #include <iostream>
        struct Field {
            uint64 value;
            uint64 GetUInt64() const { return value; }
            uint32 GetUInt32() const { return uint32(value); }
        };
        struct Rows {
            Field fields[5]{};
            unsigned remaining = 1;
            Field* Fetch() { return fields; }
            uint64 GetRowCount() const { return remaining; }
            bool NextRow() { return --remaining > 0; }
        };
        using QueryResult = Rows*;
        QueryResult reply = nullptr;
        struct QueryCallback {
            std::function<void(QueryResult)> done;
            QueryCallback&& WithCallback(std::function<void(QueryResult)> f) { done = f; return std::move(*this); }
        };
        bool InvokeAsyncCallbackIfReady(QueryCallback& c) { c.done(reply); return true; }
        using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;
        struct TransactionCallback {
            bool acknowledged;
            std::function<void(bool)> done;
            void AfterComplete(std::function<void(bool)> f) { done = f; }
        };
        // Simulate a lost commit response. The receipt alone must settle the request.
        bool InvokeAsyncCallbackIfReady(TransactionCallback& c) { c.done(c.acknowledged); return true; }
        struct Recorder {
            bool strict = false;
            std::string sql;
            void RequireSession() { strict = true; }
            void Append(char const* statement) { sql += std::string(statement) + ";\n"; }
            template<class... Args> void PAppend(Trinity::FormatString<Args...> sql, Args&&... args) {
                Append(Trinity::StringFormat(sql, std::forward<Args>(args)...).c_str());
            }
        };
        struct Database {
            Recorder tx;
            std::string read, write, fence;
            bool confirmFence = true, confirmWrite = false;
            unsigned reads = 0;
            Recorder* BeginTransaction() { tx = {}; return &tx; }
            TransactionCallback AsyncCommitTransaction(Recorder* r) {
                assert(r == &tx && r->strict && !r->sql.empty());
                if (r->sql.starts_with("DO ")) {
                    fence = r->sql;
                    return {confirmFence, {}};
                }
                assert(write.empty()); // reconciliation cannot repeat the payment
                write = r->sql;
                return {confirmWrite, {}};
            }
            QueryCallback AsyncQuery(char const* sql) { ++reads; read = sql; return {}; }
        } CharacterDatabase;
    """)
    links = (RP / "RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
    start = links.index("    void Guard(")
    guard = links[start:links.index("\n    }", start) + 6]
    source = r"""
        #include "RoleplayCollectionTradeStore.cpp"
        #include "RoleplayServerCollection.cpp"
        #include "StringFormat.cpp"
        namespace RpsWorldDecor::Links {
    """ + guard + r"""
        }
        namespace RpsCollection {
            bool IsWorldThread() { return true; }
            bool Enabled() { return true; }
        }
        int main(int, char** argv) {
            using namespace RpsCollection;
            using namespace RpsCollection::Trade;
            std::string op = argv[1];
            Rows schema{{{30},{4}}};
            if (op == "incomplete") schema.fields[1].value = 3;
            if (op == "retry") {
                assert(!Store::Update());
                reply = &schema;
                assert(!Store::Update() && CharacterDatabase.reads == 1);
                assert(Store::NextProbe > Store::Clock::now());
                Store::NextProbe = {};
                assert(Store::Update() && CharacterDatabase.reads == 2);
                return 0;
            }
            reply = &schema;
            Store::Update();
            if (op == "schema") { std::cout << CharacterDatabase.read << ";\n"; return 0; }
            if (op == "incomplete") {
                assert(!Store::Update() && CharacterDatabase.reads == 1);
                assert(Store::NextProbe == Store::Clock::time_point::max());
                return 0;
            }
            assert(Store::Update());
            if (op == "limit") {
                for (unsigned count : {5000, 5001}) {
                    Rows product{{{37},{9},{100},{30},{0}}, count}; reply = &product;
                    bool loaded = false;
                    Store::Products(99, nullptr, [&](std::vector<Product> result) {
                        assert(result.size() == (count == 5000 ? 5000 : 0));
                        loaded = true;
                    });
                    Store::Update(); assert(loaded);
                }
                return 0;
            }
            if (op == "catalog" || op == "quote" || op == "quote-resold") {
                Rows product{{{37},{9},{100},{30},{0}}}; reply = &product;
                bool loaded = false;
                Item selling;
                selling.Key = 900; selling.Author = 102; selling.Decor = 37;
                selling.Account = op == "quote-resold" ? 11 : 12;
                selling.Revision = op == "quote-resold" ? 2 : 1;
                Store::Products(99, op == "catalog" ? nullptr : &selling, [&](std::vector<Product> result) {
                    assert(result.size() == 1 && result.front().Decor == 37 && result.front().Version == 9);
                    assert(result.front().Price == 100 && result.front().Buyback == 30 && !result.front().Stock);
                    loaded = true;
                });
                assert(!loaded); Store::Update(); assert(loaded);
                std::cout << CharacterDatabase.read << ";\n";
                return 0;
            }
            Deal d;
            d.Token = 455;
            d.Type = Kind::Sale;
            d.Seller = 101; d.SellerAccount = 11; d.SellerGameAccount = 51;
            d.Buyer = 102; d.BuyerAccount = 12; d.BuyerGameAccount = 52;
            d.Price = 101; d.Fee = 6;
            auto& i = d.Next;
            i.Key = 900; i.Revision = 2; i.Account = 12; i.Author = 101;
            i.Decor = 37; i.Colors[1] = 18;
            if (op == "other") {
                ++d.Token; i.Account = d.BuyerAccount = 13;
                d.Buyer = 103; d.BuyerGameAccount = 53;
            }
            if (op == "gift") { d.Type = Kind::Gift; d.Price = d.Fee = 0; }
            if (op == "buy" || op == "sell") {
                d.Vendor = 99; d.Fee = 0; i.Colors = {}; i.Author = 102;
                d.Seller = d.SellerAccount = d.SellerGameAccount = 0;
                if (op == "buy") {
                    d.Type = Kind::BuyNpc; d.Version = 1; d.Price = 100; i.Revision = 1;
                } else {
                    d.Type = Kind::SellNpc; d.Version = 2; d.Price = 30; ++d.Token;
                    d.Seller = 102; d.SellerAccount = 12; d.SellerGameAccount = 52;
                    d.Buyer = d.BuyerAccount = d.BuyerGameAccount = 0;
                    i.Status = State::Retired;
                }
            }
            auto invalid = [](Deal bad) {
                bool refused = false;
                Store::Commit(bad, [&](Outcome o){ refused = o == Outcome::Rejected; });
                assert(refused && CharacterDatabase.tx.sql.empty());
            };
            if (op == "bad") {
                Deal bad = d; bad.Next.Source = Origin::Staff; invalid(bad);
                bad = d; bad.Next.Source = Origin::Legacy; invalid(bad);
                bad = d; bad.Next.Status = State::Placed; invalid(bad);
                bad = d; bad.Next.Kind = Form::GameObject; invalid(bad);
                bad = d; bad.SellerAccount = d.BuyerAccount; invalid(bad);
                bad = d; bad.Next.Revision = 1; invalid(bad);
                bad = d; bad.Next.Key = uint64(1) << 63; invalid(bad);
                bad = d; bad.Next.Account = d.SellerAccount; invalid(bad);
                bad = d; bad.Fee = 5; invalid(bad);
                bad = d; bad.Price = ~uint64(0); invalid(bad);
                bad = d; bad.Type = Kind::Gift; invalid(bad);
                bad = d; bad.SellerGameAccount = 0; invalid(bad);
                return 0;
            }
            int calls = 0;
            auto expect = [&](Outcome want) {
                return [&, want](Outcome got) { assert(want == got); ++calls; };
            };
            Rows shortfall{{{0},{0},{0},{1}}};
            if (op == "acked") {
                CharacterDatabase.confirmWrite = true;
                reply = nullptr;
                Store::Commit(d, expect(Outcome::Unknown)); Store::Update();
                reply = &shortfall;
                Store::Resolve(d, expect(Outcome::Unknown)); Store::Update();
                Rows mismatch{{{1},{0},{1}}}; reply = &mismatch;
                Store::Resolve(d, expect(Outcome::Unknown)); Store::Update();
                Rows matched{{{1},{1},{1}}}; reply = &matched;
                Store::Resolve(d, expect(Outcome::Committed)); Store::Update();
                // A fresh resolution of the same key cannot inherit a completed ACK.
                Rows absent{}; reply = &absent;
                Store::Resolve(d, expect(Outcome::Rejected)); Store::Update();
                assert(calls == 5);
                return 0;
            }
            reply = nullptr;
            Store::Commit(d, expect(Outcome::Unknown));
            assert(calls == 0);
            Store::Update(); Store::Update();
            assert(calls == 1);
            assert(CharacterDatabase.fence.starts_with("DO (SELECT token FROM rps_collection_trade"));
            if (op == "fence") { std::cout << CharacterDatabase.fence; return 0; }
            reply = &shortfall;
            CharacterDatabase.confirmFence = false;
            Store::Resolve(d, expect(Outcome::Unknown)); Store::Update();
            CharacterDatabase.confirmFence = true;
            bool debit = d.Type == Kind::Sale || d.Type == Kind::BuyNpc;
            Store::Resolve(d, expect(debit ? Outcome::InsufficientFunds : Outcome::Rejected)); Store::Update();
            Rows matched{{{1},{1},{1}}}; reply = &matched;
            Store::Resolve(d, expect(Outcome::Committed)); Store::Update();
            Rows absent{}; reply = &absent;
            Store::Resolve(d, expect(Outcome::Rejected)); Store::Update();
            Rows collision{{{1},{0},{0},{1}}}; reply = &collision;
            Store::Resolve(d, expect(Outcome::Rejected)); Store::Update();
            Rows conflict{{{1},{1},{0},{1}}}; reply = &conflict;
            Store::Resolve(d, expect(Outcome::Unknown)); Store::Update();
            reply = &shortfall;
            Store::Resolve(d, expect(Outcome::Unknown)); Store::Update();
            assert(calls == 8);
            std::cout << CharacterDatabase.write << CharacterDatabase.read << ";\n";
        }
    """
    (directory / "probe.cpp").write_text(source, encoding="utf-8")
    includes = [directory, RP, ROOT / "src/common", ROOT / "src/common/Utilities", ROOT / "dep/fmt/include"]
    if os.name == "nt":
        args = [COMPILER, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                *(f"/I{p}" for p in includes), "probe.cpp"]
    else:
        args = [COMPILER, "-std=c++20", "-DFMT_HEADER_ONLY", *(f"-I{p}" for p in includes),
                "probe.cpp", "-o", "probe.exe"]
    subprocess.run(args, cwd=directory, check=True)
    return directory / "probe.exe"


class Writer:
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = build(Path(temp.name))

    def statements(self, op):
        return subprocess.check_output([self.probe, op], text=True)


@unittest.skipUnless(shutil.which(COMPILER), "C++20 compiler required")
class TradeStore(Writer, unittest.TestCase):
    def test_versioned_schema_and_vendor_catalog(self):
        self.assertEqual(self.statements("retry"), "")
        self.assertEqual(self.statements("incomplete"), "")
        self.assertEqual(self.statements("limit"), "")
        self.assertIn("vendorEntry=99", self.statements("catalog"))
        self.assertIn("LIMIT 5001", self.statements("catalog"))
        schema = self.statements("schema")
        self.assertEqual(schema.count("("), schema.count(")"))
        ddl = fixtures.housing_sql.read("characters", "collection_trade")
        for table in ("rps_collection_vendor", "rps_collection_trade"):
            self.assertIn(f"COMMENT='{table}/v1'", ddl)
            self.assertIn(f"table_comment='{table}/v1'", schema)

    def test_denials_before_queue(self):
        self.assertEqual(self.statements("bad"), "")

    def test_ack_survives_failed_and_empty_reads_until_receipt_matches(self):
        self.assertEqual(self.statements("acked"), "")

    def test_receipt_reports_only_the_current_buyers_shortfall(self):
        checks = {op: self.statements(op).strip().rsplit("\n", 1)[1] for op in ("sale", "buy", "gift", "sell")}
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.executescript("""
            CREATE TABLE characters(guid PRIMARY KEY,account,deleteDate);
            CREATE TABLE rps_property_trade_wallet(ownerGuid PRIMARY KEY,balance);
            CREATE TABLE rps_collection_trade(token PRIMARY KEY,itemId,payload);
            CREATE TABLE rps_collection_item(itemId PRIMARY KEY,bnetAccountId,revision,state,authorGuid,
                origin,form,decorEntry,goEntry,pairVersion,dye0,dye1,dye2);
            INSERT INTO characters VALUES(101,51,NULL),(102,52,NULL);
            INSERT INTO rps_property_trade_wallet VALUES(101,999);
        """)

        def result(op):
            return db.execute(checks[op]).fetchone()

        # A missing wallet is zero. A gift and a vendor buyback never debit this player.
        for op in ("sale", "buy"):
            self.assertEqual(result(op), (0, 0, 0, 1))
        for op in ("gift", "sell"):
            self.assertEqual(result(op), (0, 0, 0, 0))
        db.execute("INSERT INTO rps_property_trade_wallet VALUES(102,100)")
        self.assertEqual(result("sale"), (0, 0, 0, 1))
        self.assertEqual(result("buy"), (0, 0, 0, 0))
        db.execute("UPDATE rps_property_trade_wallet SET balance=101 WHERE ownerGuid=102")
        self.assertEqual(result("sale"), (0, 0, 0, 0))
        db.execute("UPDATE rps_property_trade_wallet SET balance=0 WHERE ownerGuid=102")
        db.execute("UPDATE characters SET account=53 WHERE guid=102")
        self.assertEqual(result("sale"), (0, 0, 0, 0))
        db.execute("UPDATE characters SET account=52,deleteDate=1 WHERE guid=102")
        self.assertEqual(result("sale"), (0, 0, 0, 0))
        db.execute("UPDATE characters SET deleteDate=NULL WHERE guid=102")
        db.execute("INSERT INTO rps_collection_trade VALUES(455,900,'different deal')")
        self.assertEqual(result("sale"), (1, 0, 0, 0))

    def test_buyback_uses_exact_copy_and_purchase_before_offering(self):
        query = self.statements("quote")
        for condition in ("i.itemId=900", "i.bnetAccountId=12", "i.revision=1", "i.authorGuid=102",
                          "i.origin=0", "i.form=1", "i.state=0", "i.sourceKey=CONCAT('vendor:',a.token)",
                          "a.itemId=i.itemId", "a.buyerGuid=i.authorGuid", "a.price>v.buyback"):
            self.assertIn(condition, query)
        self.assertNotIn("FOR UPDATE", query)
        self.assertIn("a.price>30 FOR UPDATE", self.statements("sell"))

    def test_receipt_recovery_and_payment(self):
        for op in ("gift", "sale", "buy", "sell"):
            with self.subTest(op=op):
                sql = self.statements(op)
                self.assertEqual(sql.count("INSERT INTO rps_collection_trade("), 1)
                self.assertEqual("rps_property_trade_wallet" in sql, op != "gift")
                self.assertEqual("UPDATE rps_collection_vendor" in sql, op in ("buy", "sell"))
                self.assertEqual("origin IN (0,2) AND state<>3 FOR UPDATE)>=5000" in sql, op != "sell")
                if op == "sale":
                    self.assertIn("balance=balance-101", sql)
                    self.assertIn("balance=balance+95", sql)
                    self.assertIn("bnetAccountId=11", sql)
                    self.assertIn("revision=1", sql)
                    self.assertIn("dye1=18", sql)
                if op == "sell":
                    self.assertIn("sourceKey", sql)
                    self.assertIn("price>30", sql)


class TradeInnoDB(Writer, fixtures.IsolatedMySQL):
    """Uses the existing opt-in, private MySQL fixture. No external connection."""

    def setUp(self):
        super().setUp()
        self.sql("""
            CREATE TABLE characters(guid BIGINT UNSIGNED PRIMARY KEY,account INT UNSIGNED NOT NULL,
                deleteDate BIGINT UNSIGNED NULL) ENGINE=InnoDB;
            INSERT INTO characters VALUES (101,51,NULL),(102,52,NULL);
            INSERT INTO rps_property_trade_wallet(ownerGuid,balance) VALUES (102,200);
        """)
        self.sql(fixtures.housing_sql.read("characters", "collection_trade"))
        self.sql("INSERT INTO rps_collection_vendor VALUES (99,37,100,30,1,1);")
        self.sql(fixtures.housing_sql.read("characters", "collection_trade"))
        self.assertEqual(self.sql(self.statements("schema")), "30\t4")
        self.assertEqual(self.sql(self.statements("catalog")), "37\t1\t100\t30\t1")

    def stock(self):
        self.sql("""
            INSERT INTO rps_collection_item (itemId,bnetAccountId,authorGuid,origin,form,decorEntry,
                dye1,state,revision,sourceKey) VALUES (900,11,101,0,1,37,18,0,1,'seed:900');
        """)

    def commit(self, op, conflict=None):
        sql, check = self.statements(op).strip().rsplit("\n", 1)
        self.sql(f"START TRANSACTION;\n{sql}\nCOMMIT;", conflict)
        if not conflict:
            self.assertEqual(self.sql(check), "1\t1\t1\t0")
        return check

    def test_player_sale_and_duplicate_token(self):
        self.stock()
        check = self.commit("sale")
        self.commit("sale", "PRIMARY")
        self.assertEqual(self.sql(check), "1\t1\t1\t0")
        other = self.commit("gift", "PRIMARY")
        self.assertEqual(self.sql(other), "1\t0\t1\t0")
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet ORDER BY ownerGuid"), "95\n99")
        self.assertEqual(self.sql("SELECT price,fee FROM rps_collection_trade"), "101\t6")
        self.assertEqual(self.sql("SELECT bnetAccountId,authorGuid,dye1,revision FROM rps_collection_item"),
                         "12\t101\t18\t2")

    def test_rollback_after_credit_and_gift_without_payment(self):
        self.stock()
        self.sql("UPDATE rps_property_trade_wallet SET balance=100")
        check = self.commit("sale", "rps_world_decor_guard")
        self.assertEqual(self.sql(check), "0\t0\t0\t1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_trade"), "0")
        self.assertEqual(self.sql("SELECT bnetAccountId,revision FROM rps_collection_item"), "11\t1")
        self.commit("gift")
        self.assertEqual(self.sql("SELECT ownerGuid,balance,revision FROM rps_property_trade_wallet"), "102\t100\t0")

    def test_reject_stale_and_non_personal_copies(self):
        self.stock()
        for condition, restore in (("revision=2", "revision=1"), ("origin=2", "origin=0"),
                                   ("dye1=19", "dye1=18"), ("state=2", "state=0")):
            self.sql("UPDATE rps_collection_item SET " + condition)
            self.commit("sale", "rps_world_decor_guard")
            self.sql("UPDATE rps_collection_item SET " + restore)
        self.sql("UPDATE characters SET account=53 WHERE guid=102")
        self.commit("gift", "rps_world_decor_guard")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_trade"), "0")
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet"), "200")

    def test_vendor_round_trip(self):
        for condition in ("stock=0", "version=2", "price=101"):
            self.sql("UPDATE rps_collection_vendor SET " + condition)
            self.commit("buy", "rps_world_decor_guard")
            self.sql("UPDATE rps_collection_vendor SET stock=1,version=1,price=100")
        self.commit("buy")
        self.assertEqual(self.sql("SELECT stock,version FROM rps_collection_vendor"), "0\t2")
        preview = self.statements("quote")
        self.assertEqual(self.sql(preview), "37\t2\t100\t30\t0")
        self.sql("UPDATE rps_collection_item SET sourceKey='fake'")
        self.assertEqual(self.sql(preview), "")
        self.commit("sell", "rps_world_decor_guard")
        self.sql("UPDATE rps_collection_item SET sourceKey='vendor:455'")
        for cost in (29, 30):
            self.sql(f"UPDATE rps_collection_trade SET price={cost} WHERE token=455")
            self.assertEqual(self.sql(preview), "")
            self.commit("sell", "rps_world_decor_guard")
        self.sql("UPDATE rps_collection_trade SET price=100 WHERE token=455")
        self.commit("sell")
        self.assertEqual(self.sql(preview), "")
        self.assertEqual(self.sql("SELECT stock,version FROM rps_collection_vendor"), "1\t3")
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet"), "130")
        self.assertEqual(self.sql("SELECT bnetAccountId,state,revision FROM rps_collection_item"), "12\t3\t2")

    def test_quote_checks_provenance_after_transfer_and_rejects_missing_receipt(self):
        self.commit("buy")
        old, new = self.statements("quote"), self.statements("quote-resold")
        self.assertEqual(self.sql(new), "")
        self.sql("UPDATE rps_collection_item SET bnetAccountId=11,revision=2")
        self.assertEqual(self.sql(old), "")
        self.assertEqual(self.sql(new), "37\t2\t100\t30\t0")
        self.sql("DELETE FROM rps_collection_trade WHERE token=455")
        self.assertEqual(self.sql(new), "")

    def test_vendor_query_bounds_result_and_detects_schema_drift(self):
        self.commit("buy")
        quote = self.statements("quote")
        self.assertTrue(self.sql(quote))
        self.sql("""
            SET SESSION cte_max_recursion_depth=5002;
            INSERT INTO rps_collection_vendor(vendorEntry,decorEntry,price)
            WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<5002)
            SELECT 99,100+n,100 FROM seq;
        """)
        lines = self.sql(self.statements("catalog")).splitlines()
        self.assertEqual(len(lines), 5001)
        self.assertEqual(lines[-1], "5100\t1\t100\t0\t0")
        self.assertEqual(self.sql(quote), "")
        self.sql("ALTER TABLE rps_collection_vendor COMMENT='unknown'")
        self.assertEqual(self.sql(self.statements("schema")), "24\t4")

    def test_limit_counts_reserved_legacy_and_personal_but_not_retired(self):
        self.stock()
        self.sql("""
            SET SESSION cte_max_recursion_depth=5001;
            INSERT INTO rps_collection_item(itemId,bnetAccountId,authorGuid,origin,form,decorEntry,state,revision,sourceKey)
            WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<5000)
            SELECT 900+n,12,102,IF(n=1,2,0),1,37,IF(n=2,2,0),1,CONCAT('limit:',n) FROM seq;
        """)
        for op in ("gift", "sale", "buy"):
            self.commit(op, "rps_world_decor_guard")
        self.sql("UPDATE rps_collection_item SET state=3 WHERE itemId=903")
        self.commit("gift")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item WHERE bnetAccountId=12 AND state<>3"), "5000")

    def test_two_buyers_for_one_copy(self):
        self.stock()
        self.sql("""
            INSERT INTO characters VALUES (103,53,NULL);
            INSERT INTO rps_property_trade_wallet(ownerGuid,balance) VALUES (103,200);
        """)
        def purchase(op):
            sql = self.statements(op).strip().rsplit("\n", 1)[0]
            return subprocess.run(self.client, input=self.use + "START TRANSACTION;\n" + sql + "\nCOMMIT;\n", **self.options)

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(purchase, ("sale", "other")))
        self.assertEqual(sorted(r.returncode for r in results), [0, 1])
        self.assertIn("uq_collection_trade_revision", next(r.stderr for r in results if r.returncode))
        self.assertEqual(self.sql("SELECT COUNT(*),SUM(fee) FROM rps_collection_trade"), "1\t6")
        self.assertEqual(self.sql("SELECT SUM(balance) FROM rps_property_trade_wallet"), "394")
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet w JOIN rps_collection_trade t "
                                  "ON t.buyerGuid=w.ownerGuid JOIN rps_collection_item i "
                                  "ON i.itemId=t.itemId AND i.bnetAccountId=t.buyerAccount"), "99")

    def test_overflow_cannot_pay_or_transfer(self):
        self.stock()
        self.sql("INSERT INTO rps_property_trade_wallet(ownerGuid,balance) VALUES (101,999999999906)")
        self.commit("sale", "rps_world_decor_guard")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_trade"), "0")
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet ORDER BY ownerGuid"), "999999999906\n200")

    def test_reconciliation_waits_for_an_unsettled_receipt(self):
        self.stock()
        sql, check = self.statements("sale").strip().rsplit("\n", 1)
        fence = self.statements("fence")
        options = {k: v for k, v in self.options.items() if k not in ("capture_output", "timeout")}
        with subprocess.Popen([*self.client, "--unbuffered"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, **options) as writer:
            writer.stdin.write(self.use + "START TRANSACTION;\n" + sql + "\nSELECT 1;\n")
            writer.stdin.flush()
            self.assertEqual(writer.stdout.readline().strip(), "1")
            self.assertEqual(self.sql(check), "0\t0\t0\t0")
            wait = subprocess.run(self.client, input=self.use + "SET SESSION innodb_lock_wait_timeout=1;\n"
                                  + "START TRANSACTION;\n" + fence + "COMMIT;\n", **self.options)
            self.assertIn("ERROR 1205", wait.stderr)
            _, errors = writer.communicate("COMMIT;\n", timeout=10)
            self.assertEqual(writer.returncode, 0, errors)
        self.sql("START TRANSACTION;\n" + fence + "COMMIT;")
        self.assertEqual(self.sql(check), "1\t1\t1\t0")


if __name__ == "__main__":
    unittest.main()
