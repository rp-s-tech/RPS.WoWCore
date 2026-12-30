"""Use the isolated Windows MySQL fixture. RPS_TEST_RECOVERY_WSL selects the optional C++ probe."""

import os
import subprocess
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if __package__:
    from . import test_collection_write_mysql as mysql, test_property_market as market
else:
    import test_collection_write_mysql as mysql
    import test_property_market as market


LIMIT = 10**12


def statement(module, marker, *args):
    return market.statement(module, marker, *args).replace("changes()", "ROW_COUNT()") + ";\n"


def refund(marker, *args):
    return statement("RecoveryRefund", marker, *args)


def read_receipt(available, account=10):
    fields = ("NULL", "NULL")
    if available:
        fields = (market.statement("Trade", "(SELECT d.totalAmount-d.remaining"),
                  market.statement("Trade", "(SELECT d.remaining"))
    sql = market.statement("Trade", "SELECT r.quoteId", *fields, 202, account)
    return sql + " AND r.quoteId=152;"


def expire(scene=81, quote=152, unit=11, amount=4):
    guard = refund("WHERE ROW_COUNT()<>1")
    return (
        statement("Trade", market.GUARD + "NOT EXISTS", scene, unit, 202, 10, 2, amount)
        + refund("INSERT INTO rps_property_trade_wallet", 202)
        + refund("INSERT INTO rps_property_trade_receipt", quote, 10, unit, 4, 2, scene, 1,
                 amount, LIMIT, LIMIT, amount, 202, LIMIT)
        + guard
        + refund("SET balance=LEAST", LIMIT, amount, 202)
        + guard
        + refund("INSERT INTO rps_property_refund(", amount, amount, quote, amount)
    )


def installment(balance, wallet_revision, remaining, revision, scene=81, quote=152, missing=False):
    amount = min(remaining, LIMIT - balance)
    timestamp = "UNIX_TIMESTAMP()" if amount == remaining else "NULL"
    guard = refund("WHERE ROW_COUNT()<>1")
    return (
        "START TRANSACTION;\n"
        + (refund("INSERT INTO rps_property_trade_wallet", 202) if missing else "")
        + refund("SET balance=balance+", amount, 202, balance, wallet_revision)
        + guard
        + refund("UPDATE rps_property_refund SET", remaining - amount, timestamp, scene, quote, 202, 10, revision,
                 remaining, quote, scene, 202, 10, remaining, scene)
        + guard
        + refund("INSERT INTO rps_property_refund_payment", scene, revision + 1, amount, balance, balance + amount)
        + guard
        + "COMMIT;"
    )


class RecoveryTransactions(mysql.IsolatedMySQL):
    def setUp(self):
        super().setUp()
        self.sql(mysql.housing_sql.read("characters", "property_refund") * 2)
        self.sql(f"INSERT INTO rps_property_trade_wallet VALUES (202,{LIMIT},5);"
                 + statement("Trade", "INSERT INTO rps_property_trade_receipt", 151, 202, 10,
                             11, 3, 2, 81, 1, 2, 41, 123, 0, "buy", 5, 16, 11, 100))

    def test_partial_refund_and_racing_installments(self):
        self.assertEqual(self.sql(refund("FROM information_schema.columns")), "14")
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-1; START TRANSACTION;\n"
                 + expire() + "COMMIT;")
        self.assertEqual(self.sql("SELECT amount,balanceAfter FROM rps_property_trade_receipt WHERE quoteId=152;"),
                         f"1\t{LIMIT}")
        self.assertTrue(self.sql(read_receipt(True)).endswith("\t1\t3"))
        self.assertTrue(self.sql(read_receipt(True, account=11)).endswith("\tNULL\tNULL"))
        self.assertTrue(self.sql(read_receipt(False)).endswith("\tNULL\tNULL"))
        select = refund("FROM rps_property_refund d LEFT JOIN", 0, LIMIT)
        self.assertEqual(self.sql(select), "")
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-2,revision=revision+1;")
        self.assertEqual(self.sql(select), f"81\t152\t202\t10\t0\t3\t{LIMIT-2}\t7")
        first = installment(LIMIT - 2, 7, 3, 0)
        # Two independent InnoDB sessions try the same observed wallet revision.
        with ThreadPoolExecutor(2) as pool:
            results = list(pool.map(lambda _: subprocess.run(self.client, input=self.use + first, **self.options),
                                    range(2)))
        self.assertEqual(sorted(r.returncode for r in results), [0, 1], [r.stderr for r in results])
        self.assertIn("rps_property_guard", next(r.stderr for r in results if r.returncode))
        self.assertEqual(self.sql("SELECT remaining,revision FROM rps_property_refund;"), "1\t1")
        self.assertTrue(self.sql(read_receipt(True)).endswith("\t3\t1"))
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-7,revision=revision+1;")
        last = installment(LIMIT - 7, 9, 1, 1)
        self.sql(last)
        self.sql(last, conflict="rps_property_guard")
        self.assertEqual(self.sql("SELECT remaining,revision,settledAt IS NOT NULL FROM rps_property_refund;"), "0\t2\t1")
        self.assertEqual(self.sql("SELECT SUM(amount),COUNT(*) FROM rps_property_refund_payment;"), "3\t2")
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), f"{LIMIT-6}\t10")
        self.assertTrue(self.sql(read_receipt(True)).endswith("\t4\t0"))

    def test_receipt_history_and_legacy_refund_without_optional_migration(self):
        self.sql("DROP TABLE rps_property_refund_payment;")
        self.assertNotEqual(self.sql(refund("FROM information_schema.columns")), "14")
        self.sql("DROP TABLE rps_property_refund;")
        self.assertEqual(self.sql(refund("FROM information_schema.columns")), "0")
        guard = statement("Trade", market.GUARD + "ROW_COUNT")
        original = ("START TRANSACTION;\n"
                    + statement("Trade", market.GUARD + "NOT EXISTS", 81, 11, 202, 10, 2, 4)
                    + refund("INSERT INTO rps_property_trade_wallet", 202)
                    + statement("Trade", "UPDATE `rps_property_trade_wallet`", 4, 202, LIMIT - 4)
                    + guard
                    + statement("Trade", "INSERT INTO `rps_property_trade_receipt`", 152, 10, 11, 4, 2, 81, 1, 4, 4, 202)
                    + guard + "COMMIT;")
        self.sql(original, conflict="rps_property_guard")
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-4;" + original)
        row = self.sql(read_receipt(False)).split("\t")
        self.assertEqual(row[:4], ["152", "expired", "4", str(LIMIT)])
        self.assertEqual(row[-2:], ["NULL", "NULL"])

    def test_wrong_payee_rolls_back_credit(self):
        self.sql("START TRANSACTION;\n" + expire() + "COMMIT;")
        self.sql("UPDATE rps_property_refund SET ownerGuid=303;"
                 "UPDATE rps_property_trade_wallet SET balance=balance-4,revision=revision+1;")
        self.sql(installment(LIMIT - 4, 7, 4, 0), conflict="rps_property_guard")
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), f"{LIMIT-4}\t7")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_refund_payment;"), "0")

    def test_room_for_entire_refund_creates_no_debt(self):
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-4; START TRANSACTION;\n"
                 + expire() + "COMMIT;")
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), f"{LIMIT}\t6")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_refund;"), "0")
        self.assertTrue(self.sql(read_receipt(True)).endswith("\tNULL\tNULL"))

    def test_two_debts_cannot_spend_the_same_free_capacity(self):
        self.sql(statement("Trade", "INSERT INTO rps_property_trade_receipt", 153, 202, 10,
                           12, 3, 2, 82, 1, 2, 41, 123, 0, "buy", 5, 16, 11, 100)
                 + "START TRANSACTION;\n" + expire() + expire(scene=82, quote=154, unit=12) + "COMMIT;"
                 + "UPDATE rps_property_trade_wallet SET balance=balance-6, revision=revision+1;")
        self.assertEqual(self.sql(refund("FROM rps_property_refund d LEFT JOIN", 81, LIMIT)),
                         f"82\t154\t202\t10\t0\t4\t{LIMIT-6}\t8")
        self.sql(installment(LIMIT - 6, 8, 4, 0))
        self.sql(installment(LIMIT - 6, 8, 4, 0, 82, 154), conflict="rps_property_guard")
        self.sql(installment(LIMIT - 2, 9, 4, 0, 82, 154))
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), f"{LIMIT}\t10")
        self.assertEqual(self.sql("SELECT SUM(remaining) FROM rps_property_refund;"), "2")
        self.assertEqual(self.sql("SELECT SUM(amount) FROM rps_property_refund_payment;"), "6")

    def test_missing_wallet_on_expiry_and_concurrent_deposit(self):
        self.sql("DELETE FROM rps_property_trade_wallet;")
        # A concurrent credit can create the same wallet without resetting
        # either balance. Both orders result in 13 + 4 tokens.
        credit = ("START TRANSACTION;\n" + refund("INSERT INTO rps_property_trade_wallet", 202)
                  + "UPDATE rps_property_trade_wallet SET balance=balance+13, revision=revision+1; COMMIT;")
        expiry = "START TRANSACTION;\n" + expire() + "COMMIT;"
        with ThreadPoolExecutor(2) as pool:
            list(pool.map(self.sql, (credit, expiry)))
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), "17\t2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_refund;"), "0")
        self.assertEqual(self.sql("SELECT amount FROM rps_property_trade_receipt WHERE quoteId=152;"), "4")

    def test_missing_wallet_on_installment_does_not_replace_a_concurrent_credit(self):
        self.sql("START TRANSACTION;\n" + expire() + "COMMIT; DELETE FROM rps_property_trade_wallet;")
        self.assertEqual(self.sql(refund("FROM rps_property_refund d LEFT JOIN", 0, LIMIT)),
                         "81\t152\t202\t10\t0\t4\tNULL\tNULL")
        pay = installment(0, 0, 4, 0, missing=True)
        self.sql("INSERT INTO rps_property_trade_wallet VALUES (202,13,1);")
        self.sql(pay, conflict="rps_property_guard")
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), "13\t1")
        self.assertEqual(self.sql("SELECT remaining,revision FROM rps_property_refund;"), "4\t0")
        self.sql("DELETE FROM rps_property_trade_wallet;" + pay)
        self.assertEqual(self.sql("SELECT balance,revision FROM rps_property_trade_wallet;"), "4\t1")
        self.sql(pay, conflict="rps_property_guard")

    def seed_home(self):
        self.sql("""
            INSERT INTO rps_property VALUES (11,101,20,1,5001,1),(81,202,10,1,5001,2);
            INSERT INTO rps_property_unit(unitId,templateId,propertyId,ownerGuid,mapId,generation,revision,status,
                name,price,rent,refund,paidUntil,graceDays) VALUES (11,11,81,202,5001,2,3,3,'home',5,1,4,100,1);
            INSERT INTO rps_property_rooms(propertyId,id,houseRoomId) VALUES (81,900,20);
            INSERT INTO rps_property_scene(propertyId) VALUES (81);
            INSERT INTO rps_property_transfer VALUES (81,11,11,2,202,10,1,5001,88,NULL);
            INSERT INTO rps_property_decor(propertyId,id,houseDecorId,roomGuid,dyeSlot0,dyeSlot2,sourceValue)
                VALUES (81,55,70,900,13,29,'RPS_COLLECTION'),(81,56,70,900,77,29,'RPS_COLLECTION'),(81,77,70,900,0,0,'');
            INSERT INTO rps_collection_item VALUES
                (7,10,123,0,1,40,70,2,13,0,29,1,11,'a'),(8,10,123,2,1,40,70,2,77,0,29,1,11,'b');
            INSERT INTO rps_collection_placement VALUES
                (7,202,1,81,11,2,0,1,1,55,5001,0,0,0,0,0,0,1,1,DEFAULT),
                (8,202,1,81,11,2,0,1,1,56,5001,0,0,0,0,0,0,1,1,DEFAULT);
            INSERT INTO rps_collection_grant VALUES (7,303,1,81,11,2,1,0,1);
        """)

    def stage(self):
        if not os.environ.get("RPS_TEST_RECOVERY_WSL"):
            self.skipTest("Set RPS_TEST_RECOVERY_WSL for the C++20 probe")
        if not hasattr(type(self), "commands"):
            code = ("import tempfile,pathlib,test_property_recovery as p\n"
                    "with tempfile.TemporaryDirectory() as work:\n"
                    " print(';\\n'.join(p.compile_probe(pathlib.Path(work)))+';')")
            type(self).commands = subprocess.check_output(
                ["wsl.exe", "--distribution", os.environ["RPS_TEST_RECOVERY_WSL"], "--exec", "python3", "-B", "-c", code],
                cwd=Path(__file__).parent, text=True, timeout=90)
        return "START TRANSACTION;\n" + self.commands

    def test_readback_barrier_waits_for_the_original_writer(self):
        self.seed_home()
        barrier = ("SET innodb_lock_wait_timeout=1; START TRANSACTION;\n"
                   + statement("Store", "DO (SELECT revision", 11) + "COMMIT;\n")
        with subprocess.Popen([*self.client, "--unbuffered"], cwd=self.options["cwd"], env=self.options["env"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as writer:
            writer.stdin.write(self.use + "START TRANSACTION; UPDATE rps_property_unit SET revision=4;"
                               "SELECT 'locked';\n")
            writer.stdin.flush()
            self.assertEqual(writer.stdout.readline().strip(), "locked")
            attempt = subprocess.run(self.client, input=self.use + barrier, **self.options)
            self.assertIn("ERROR 1205", attempt.stderr)
            writer.communicate("COMMIT;\n", timeout=10)
        self.assertEqual(self.sql(barrier + statement("Store", "SELECT c.nonce", 11, 4, 11)), "NULL\t4\t2")

    def test_missing_entrance_returns_items_but_retains_address_and_refund(self):
        self.seed_home()
        sql = self.stage() + statement("Store", "UPDATE rps_property_unit SET {}", "revision=4", 11, 3, 2)
        sql += statement("Store", "WHERE ROW_COUNT()<>1")
        sql += statement("Store", "CAST(sourceValue AS BINARY)", 11, 81, 81)
        self.sql(sql + "COMMIT;")
        self.assertEqual(self.sql("SELECT status,ownerGuid,propertyId,generation,paidUntil FROM rps_property_unit;"),
                         "3\t202\t81\t2\t100")
        self.assertEqual(self.sql("SELECT id FROM rps_property_decor;"), "77")
        self.assertEqual(self.sql("SELECT SUM(state),SUM(revision) FROM rps_collection_item;"), "0\t24")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_trade_receipt WHERE operation='expired';"), "0")
        self.assertEqual(self.sql("SELECT revision FROM rps_property_trade_wallet;"), "5")

    def test_expiry_transaction_returns_both_copies_and_records_full_wallet_debt(self):
        self.seed_home()
        sql = self.stage()
        sql += statement("Store", "UPDATE rps_property_unit SET {}",
                         "generation=3,revision=4,status=0,propertyId=NULL,ownerGuid=0,paidUntil=0", 11, 3, 2)
        sql += statement("Store", "WHERE ROW_COUNT()<>1")
        sql += statement("Store", "CAST(sourceValue AS BINARY)", 11, 81, 0)
        sql += expire()
        sql += statement("Transfer", "UPDATE rps_property_transfer t", 11, 81, 11, 202, 10, 1, 5001, 0, 0)
        for table in ("scene", "rooms", "decor", "catalog", "fixtures", "wmo"):
            sql += statement("Transfer", "INSERT INTO rps_property_archive_", table, table, 81)
        sql += statement("Transfer", "DELETE FROM rps_property WHERE", 81, 202, 10, 1)
        self.sql(sql + "INSERT INTO rps_property_guard(id) VALUES(1),(1); COMMIT;", conflict="rps_property_guard")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement;"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_refund;"), "0")
        self.sql(sql + "COMMIT;")
        self.sql(sql + "COMMIT;", conflict="rps_property_guard")
        self.assertEqual(self.sql("SELECT itemId,state,revision,dye0,dye2 FROM rps_collection_item ORDER BY itemId;"),
                         "7\t0\t12\t13\t29\n8\t0\t12\t77\t29")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_grant;"), "0")
        self.assertEqual(self.sql("SELECT id FROM rps_property_archive_decor;"), "77")
        self.assertEqual(self.sql("SELECT remaining FROM rps_property_refund;"), "4")
        self.sql("UPDATE rps_property_trade_wallet SET balance=balance-4,revision=revision+1;")
        self.sql(installment(LIMIT - 4, 7, 4, 0))
        self.assertEqual(self.sql("SELECT balance FROM rps_property_trade_wallet;"), str(LIMIT))


if __name__ == "__main__":
    unittest.main()
