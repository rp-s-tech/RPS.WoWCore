"""Opt-in InnoDB contention tests. Use the same VS shell and RPS_TEST_MYSQL_BIN
as test_collection_write_mysql. No server address, TCP or existing data.
"""

from concurrent.futures import ThreadPoolExecutor
import re
import subprocess
import time
import unittest
import uuid

if __package__:
    from . import test_collection_trade_store as trade
    from . import test_prepare_collection_import as migration
else:
    import test_collection_trade_store as trade
    import test_prepare_collection_import as migration


WORKERS = 8
FIRST_TOKEN = (1 << 64) - 1

# Reuse the recorder from the single-deal tests. Only the input varies: the real
# writer generates every statement, including the payload, fence and receipt.
DRIVER = r"""
int main() {
    using namespace RpsCollection::Trade;
    Rows schema{{{30},{4}}};
    reply = &schema;
    assert(Store::Update());
    reply = nullptr;
    uint64 token, key;
    uint32 seller, buyer, account;
    while (std::cin >> token >> key >> seller >> buyer >> account) {
        Deal d;
        d.Token = token;
        d.Buyer = buyer;
        d.BuyerAccount = d.Next.Account = account;
        d.BuyerGameAccount = buyer - 50;
        d.Next.Key = key;
        d.Next.Decor = 37;
        if (seller) {
            d.Type = Kind::Sale;
            d.Seller = seller;
            d.SellerGameAccount = seller - 50;
            d.SellerAccount = 11;
            d.Price = 101;
            d.Fee = 6;
            d.Next.Author = 101;
            d.Next.Revision = 2;
            d.Next.Colors = {5, 6, 9};
        } else {
            d.Type = Kind::BuyNpc;
            d.Vendor = 99;
            d.Version = 1;
            d.Price = 100;
            d.Next.Author = buyer;
            d.Next.Revision = 1;
        }
        CharacterDatabase.write.clear();
        CharacterDatabase.fence.clear();
        CharacterDatabase.read.clear();
        unsigned replies = 0;
        Store::Commit(d, [&](Outcome o) { ++replies; assert(o == Outcome::Unknown); });
        Store::Update();
        Store::Update();
        assert(replies == 1 && !CharacterDatabase.write.empty() && !CharacterDatabase.fence.empty());
        std::cout << CharacterDatabase.write << "--fence\n" << CharacterDatabase.fence
                  << "--receipt\n" << CharacterDatabase.read << ";\n--next\n";
    }
}
"""


class TradeStress(trade.Writer, trade.fixtures.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        folder = cls.probe.parent
        harness, main, _ = (folder / "probe.cpp").read_text(encoding="utf-8").partition("int main(")
        if not main:
            raise RuntimeError("The recorder fixture changed")
        (folder / "stress.cpp").write_text(harness + DRIVER, encoding="utf-8")
        includes = (folder, trade.RP, trade.ROOT / "src/common", trade.ROOT / "src/common/Utilities",
                    trade.ROOT / "dep/fmt/include")
        subprocess.run([trade.COMPILER, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                        *(f"/I{p}" for p in includes), "stress.cpp"], cwd=folder, check=True, timeout=90)
        cls.driver = folder / "stress.exe"

    def setUp(self):
        super().setUp()
        people = ",".join(f"({guid},{guid-50},NULL)" for guid in range(101, 129))
        self.sql(f"""
            CREATE TABLE characters(guid BIGINT UNSIGNED PRIMARY KEY,account INT UNSIGNED NOT NULL,
                deleteDate BIGINT UNSIGNED NULL) ENGINE=InnoDB;
            INSERT INTO characters VALUES (97,7,NULL),{people};
            INSERT INTO rps_property_trade_wallet(ownerGuid,balance) SELECT guid,2000 FROM characters;
        """)
        self.ddl = trade.DDL.read_text(encoding="utf-8")
        self.sql(self.ddl)
        self.sql("INSERT INTO rps_collection_vendor VALUES (99,37,100,30,1,1)")
        self.assertEqual(self.sql(self.statements("schema")), "30\t4")

    def deals(self, count=WORKERS, *, same_copy=False, last_slot=False, npc=False):
        rows = []
        for i in range(count):
            slot = i % WORKERS
            rows.append(f"{FIRST_TOKEN-i} {900 if same_copy else 900+i} {0 if npc else 101+slot} "
                        f"{120+slot} {42 if last_slot else 42+slot}\n")
        out = subprocess.check_output([self.driver], input="".join(rows), text=True, timeout=30)
        deals = [re.split(r"--(?:fence|receipt)\n", part) for part in out.split("--next\n") if part]
        self.assertEqual(len(deals), count)
        return deals

    def seed(self, count):
        values = ",".join(f"({900+i},11,101,0,1,37,5,6,9,0,1,'seed:{900+i}')" for i in range(count))
        self.sql("INSERT INTO rps_collection_item(itemId,bnetAccountId,authorGuid,origin,form,decorEntry,"
                 "dye0,dye1,dye2,state,revision,sourceKey) VALUES " + values)

    def blocked(self, hold, clients, release="ROLLBACK;"):
        """Do not release the blocker until InnoDB has observed every waiting connection."""
        ready = "ready_" + uuid.uuid4().hex
        options = {k: v for k, v in self.options.items() if k not in ("capture_output", "timeout")}
        started = time.monotonic()

        def wait_until(query, expected):
            value = 0
            while time.monotonic() - started < 15:
                value = int(self.sql(query))
                if value == expected:
                    return
                time.sleep(.025)
            self.fail(f"Observed {value} of {expected} blocked clients for {query}")

        def execute(commands):
            return subprocess.run(self.client, input=self.use + commands + "\n", **self.options)

        with ThreadPoolExecutor(max_workers=len(clients)) as pool, subprocess.Popen(
            [*self.client, "--unbuffered"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, **options
        ) as holder:
            try:
                holder.stdin.write(self.use + "START TRANSACTION;\n" + hold + f"\nDO GET_LOCK('{ready}',0);\n")
                holder.stdin.flush()
                wait_until(f"SELECT IS_USED_LOCK('{ready}') IS NOT NULL", 1)
                pending = [pool.submit(execute, command) for command in clients]
                wait_until("""
                    SELECT COUNT(DISTINCT w.REQUESTING_THREAD_ID) FROM performance_schema.data_lock_waits w
                    JOIN performance_schema.data_locks l ON l.ENGINE_LOCK_ID=w.BLOCKING_ENGINE_LOCK_ID
                    WHERE l.OBJECT_SCHEMA=DATABASE()
                """, len(clients))
                self.assertFalse(any(f.done() for f in pending))
                # Empty input closes the client with an uncommitted transaction.
                _, errors = holder.communicate(release + "\n", timeout=10)
                self.assertEqual(holder.returncode, 0, errors)
                results = [f.result(timeout=30) for f in pending]
            finally:
                if holder.poll() is None:
                    holder.kill()
                    holder.wait(timeout=10)
        elapsed = time.monotonic() - started
        print(f"{self._testMethodName}: waits={len(clients)} elapsed={elapsed:.3f}s "
              f"ok={sum(r.returncode == 0 for r in results)} deadlocks={sum('ERROR 1213' in r.stderr for r in results)}",
              flush=True)
        return results

    @staticmethod
    def tx(write):
        return "START TRANSACTION;\n" + write + "\nCOMMIT;\n"

    def one_winner(self, hold, deals):
        results = self.blocked(hold, [self.tx(d[0]) for d in deals])
        winners = [i for i, result in enumerate(results) if not result.returncode]
        self.assertEqual(len(winners), 1, [r.stderr for r in results])
        deadlocks = 0
        for i, result in enumerate(results):
            if result.returncode:
                self.assertRegex(result.stderr, r"ERROR (1062|1213) ")
                if "ERROR 1213 " in result.stderr:
                    # InnoDB rolled this transaction back. A retry now has a
                    # terminal conflict. Retrying that 1062 would never settle it.
                    self.sql(self.tx(deals[i][0]), "(PRIMARY|uq_collection_trade_revision|rps_world_decor_guard)")
                    deadlocks += 1
        print(f"{self._testMethodName}: 1213 followed by 1062={deadlocks}", flush=True)
        winner = winners[0]
        receipts = self.sql("\n".join(d[2] for d in deals)).splitlines()
        self.assertEqual(receipts, ["1\t1\t1\t0" if i == winner else "0\t0\t0\t0" for i in range(len(deals))])
        return winner

    def verify_sales(self, count):
        self.assertEqual(self.sql("""
            SELECT COUNT(*),COUNT(DISTINCT t.itemId),COALESCE(SUM(t.fee),0),COALESCE(SUM(t.price),0)
            FROM rps_collection_trade t JOIN rps_collection_item i ON i.itemId=t.itemId
            WHERE t.kind=1 AND t.buyerAccount=i.bnetAccountId AND i.revision=2 AND i.authorGuid=101
              AND i.dye0=5 AND i.dye1=6 AND i.dye2=9 AND i.state=0
        """), f"{count}\t{count}\t{6*count}\t{101*count}")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_trade"), str(count))
        self.assertEqual(self.sql("SELECT SUM(balance),SUM(revision) FROM rps_property_trade_wallet"),
                         f"{29*2000-6*count}\t{2*count}")
        self.assertEqual(self.sql("""
            SELECT COUNT(*) FROM rps_property_trade_wallet w WHERE w.balance <>
                2000 + (SELECT COUNT(*)*95 FROM rps_collection_trade WHERE sellerGuid=w.ownerGuid)
                     - (SELECT COUNT(*)*101 FROM rps_collection_trade WHERE buyerGuid=w.ownerGuid)
                OR w.revision <> (SELECT COUNT(*) FROM rps_collection_trade
                                  WHERE sellerGuid=w.ownerGuid OR buyerGuid=w.ownerGuid)
        """), "0")

    def test_eight_buyers_one_copy(self):
        self.seed(1)
        self.one_winner("SELECT itemId FROM rps_collection_item WHERE itemId=900 FOR UPDATE;",
                        self.deals(same_copy=True))
        self.verify_sales(1)

    def test_last_vendor_unit(self):
        deals = self.deals(npc=True)
        winner = self.one_winner("SELECT stock FROM rps_collection_vendor WHERE vendorEntry=99 FOR UPDATE;", deals)
        self.assertEqual(self.sql("SELECT stock,version FROM rps_collection_vendor"), "0\t2")
        self.assertEqual(self.sql("SELECT ownerGuid,balance,revision FROM rps_property_trade_wallet WHERE revision<>0"),
                         f"{120+winner}\t1900\t1")
        self.assertEqual(self.sql("SELECT itemId,bnetAccountId,sourceKey FROM rps_collection_item"),
                         f"{900+winner}\t{42+winner}\tvendor:{FIRST_TOKEN-winner}")

    def test_lost_commit_ack_and_uncommitted_disconnect(self):
        self.seed(2)
        for index, (write, fence, receipt) in enumerate(self.deals(2)):
            expected = "1\t1\t1\t0" if index else "0\t0\t0\t0"
            readers = self.blocked(write, [self.tx(fence) + receipt] * WORKERS, "COMMIT;" if index else "")
            for result in readers:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.strip(), expected)
            self.verify_sales(index)
        self.assertEqual(self.sql("SELECT itemId,bnetAccountId,revision FROM rps_collection_item ORDER BY itemId"),
                         "900\t11\t1\n901\t43\t2")

    def test_parallel_sales_migration_replay_and_duplicate_receipts(self):
        count = WORKERS * 10
        self.seed(count)
        deals = self.deals(count)
        # Give each lane an existing account index range. Unrelated recipients
        # should progress concurrently even on the first write of a busy burst.
        self.sql("INSERT INTO rps_collection_item(itemId,bnetAccountId,authorGuid,origin,form,decorEntry,"
                 "state,revision,sourceKey) VALUES " +
                 ",".join(f"({500+i},{42+i},{120+i},0,1,37,0,1,'anchor:{i}')" for i in range(WORKERS)))
        lanes = ["".join(self.tx(d[0]) for d in deals[i::WORKERS]) for i in range(WORKERS)]
        results = self.blocked("SELECT itemId FROM rps_collection_item WHERE itemId>=900 FOR UPDATE;", lanes)
        # A batch client stops at its first error. Recover only the rolled-back
        # transaction and unattempted suffix, never a successful prefix.
        completed = self.sql("\n".join(d[2] for d in deals)).splitlines()
        self.assertEqual(len(completed), count)
        pending = []
        for lane, result in enumerate(results):
            statuses = completed[lane::WORKERS]
            committed = statuses.count("1\t1\t1\t0")
            missing = len(statuses) - committed
            self.assertEqual(statuses, ["1\t1\t1\t0"] * committed + ["0\t0\t0\t0"] * missing)
            if missing:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("ERROR 1213 ", result.stderr)
                pending.extend(deals[lane::WORKERS][committed:])
            else:
                self.assertEqual(result.returncode, 0, result.stderr)
        recovered = time.monotonic()
        if pending:
            self.sql("".join(self.tx(d[0]) for d in pending))
        print(f"sales={count} first_pass={count-len(pending)} remaining={len(pending)} "
              f"recovery={time.monotonic()-recovered:.3f}s", flush=True)
        self.verify_sales(count)
        self.sql(self.ddl)
        self.assertEqual(self.sql(self.statements("schema")), "30\t4")
        self.assertEqual(self.sql("\n".join(d[2] for d in deals)).splitlines(), ["1\t1\t1\t0"] * count)
        retries = self.blocked("SELECT token FROM rps_collection_trade FOR UPDATE;",
                               [self.tx(d[0]) for d in deals[:WORKERS]])
        for result in retries:
            self.assertRegex(result.stderr, "ERROR 1062 .*PRIMARY")
        self.verify_sales(count)

    def test_bulk_cutover_then_last_shared_account_slot(self):
        auth, rp = "auth_" + uuid.uuid4().hex, "rp_" + uuid.uuid4().hex
        legacy = trade.DDL.parents[1] / "roleplay/2026_12_04_00_gameobject_collection.sql"
        self.sql(f"""
            CREATE DATABASE {auth};
            CREATE DATABASE {rp};
            CREATE TABLE {auth}.account(id INT PRIMARY KEY, battlenet_account INT);
            CREATE TABLE {auth}.battlenet_accounts(id INT PRIMARY KEY);
            INSERT INTO {auth}.battlenet_accounts VALUES (42),(11);
            INSERT INTO {auth}.account SELECT account, IF(guid=97 OR guid>=120,42,11) FROM characters;
            DELIMITER //
            CREATE PROCEDURE finish_import()
            BEGIN
                IF @rps_import_ok=1 THEN COMMIT; ELSE ROLLBACK; END IF;
            END//
            DELIMITER ;
            USE {rp};
            {legacy.read_text(encoding="utf-8")}
            INSERT INTO gameobject_collection (bnet_account_id,entry,quantity,favorite) VALUES(42,400,4999,1);
        """)
        registry = migration.generate_pairs(migration.snapshot()["pairs"])
        self.assertEqual(registry.returncode, 0, registry.stderr)
        self.assertEqual(self.sql(registry.stdout + "COMMIT;"), "1")
        sql = []
        for lane in range(WORKERS):
            data, approvals = migration.example()
            data.update(server_id=lane+1, decor=[], go_spawns=[], go_placed=[])
            data["go_stock"] = [dict(data["go_stock"][0], quantity=4999)]
            approvals["manifest_sha256"] = migration.planner.plan_import(data)["manifest"]["sha256"]
            approvals["positions"] = [dict(approvals["positions"][0], first_item_id=10000*(lane+1),
                                           source_key=f"{lane+1}:go_stock:42:400")]
            generated = migration.generate(data, approvals, auth, rp)
            self.assertEqual(generated.returncode, 0, generated.stderr)
            sql.append(generated.stdout + "\nCALL finish_import();")

        # Closing the first writer before COMMIT must expose no partial batch.
        initial = sql[0].removesuffix("CALL finish_import();")
        self.assertEqual(self.sql(initial), "1\t1\n1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item"), "0")
        results = self.blocked("SELECT guid FROM characters WHERE guid=97 FOR UPDATE;", sql)
        for result in results:
            self.assertEqual(result.returncode, 0, result.stderr)
        outcomes = [r.stdout.strip() for r in results]
        self.assertCountEqual(outcomes, ["1\t1\n1"] + ["1\t0\n0"] * (WORKERS-1))
        server = outcomes.index("1\t1\n1") + 1
        low = server * 10000
        self.assertEqual(self.sql(f"""
            SELECT COUNT(*),COUNT(DISTINCT sourceKey),MIN(itemId),MAX(itemId)
            FROM rps_collection_item WHERE origin=2 AND state=0 AND bnetAccountId=42 AND authorGuid=97
            AND sourceKey=CONCAT('{server}:go_stock:42:400:',itemId-{low}+1)
        """), f"4999\t4999\t{low}\t{low+4998}")
        self.seed(WORKERS)
        self.one_winner(f"SELECT itemId FROM rps_collection_item WHERE itemId={low} FOR UPDATE;",
                        self.deals(last_slot=True))
        self.verify_sales(1)
        self.assertEqual(self.sql(sql[server-1]), "1\t0\n0")
        self.assertEqual(self.sql("SELECT COUNT(*),SUM(origin=2) FROM rps_collection_item WHERE bnetAccountId=42"),
                         "5000\t4999")
        self.assertEqual(self.sql(f"SELECT quantity,favorite FROM {rp}.gameobject_collection"), "4999\t1")


if __name__ == "__main__":
    unittest.main()
