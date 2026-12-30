"""Opt-in temporary InnoDB. Same local-only fixture as test_collection_write_mysql.

Run from a VS x64 developer prompt with RPS_TEST_MYSQL_BIN set to the bin folder.
Use the C++ writers for stack debit, journal, scan and CAS. Only the inventory,
scene and mail sinks are fixtures. A fresh client after EOF models a lost reply.
"""

import subprocess
import unittest

if __package__:
    from . import test_collection_dye_payment as dyes
    from . import test_collection_trade_stress as stress
    from . import test_collection_write_mysql as fixtures
else:
    import test_collection_dye_payment as dyes
    import test_collection_trade_stress as stress
    import test_collection_write_mysql as fixtures


class DyeRecovery(fixtures.IsolatedMySQL):
    blocked = stress.TradeStress.blocked

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        dyes.DyePayment.setUpClass.__func__(cls)
        output = subprocess.check_output([cls.tmp / "probe.exe", "emit"], cwd=cls.tmp, text=True)
        cls.schema, cls.debit, cls.saved, cls.pending, mail, cls.repair, tail = output.split("--next\n")
        if tail or not mail.endswith("attach 274473 2;\nsend;\n"):
            raise AssertionError(output)
        cls.mail = mail.replace("attach 274473 2;", "INSERT INTO mail_items(amount) VALUES(2);").replace(
            "send;", "INSERT INTO mail(recipient) VALUES(101);")
        cls.save = cls.saved + "UPDATE item_instance SET count=1 WHERE guid=1;\n"
        cls.scene = "UPDATE scene SET revision=revision+1 WHERE id=55;\n" + cls.debit

    def setUp(self):
        super().setUp()
        self.sql(fixtures.housing_sql.read("characters", "decor_dye_payment"))
        self.assertEqual(self.sql(self.schema), "0")
        self.sql("""
            CREATE TABLE item_instance(guid BIGINT PRIMARY KEY,owner_guid BIGINT,itemEntry INT,count INT) ENGINE=InnoDB;
            CREATE TABLE character_inventory(item BIGINT PRIMARY KEY,guid BIGINT) ENGINE=InnoDB;
            CREATE TABLE scene(id BIGINT PRIMARY KEY,revision INT) ENGINE=InnoDB;
            CREATE TABLE mail_items(amount INT) ENGINE=InnoDB;
            CREATE TABLE mail(recipient BIGINT) ENGINE=InnoDB;
            INSERT INTO item_instance VALUES(1,101,274473,3);
            INSERT INTO character_inventory VALUES(1,101);
            INSERT INTO scene VALUES(55,1);
        """)
        self.assertEqual(self.sql(self.schema), "7")

    def verify(self, state, revision, count, letters):
        actual = self.sql("""
            SELECT (SELECT COALESCE(MAX(state),-1) FROM rps_decor_dye_payment),
                (SELECT revision FROM scene), (SELECT count FROM item_instance),
                (SELECT COUNT(*) FROM mail), (SELECT COALESCE(SUM(amount),0) FROM mail_items);
        """)
        self.assertEqual(actual, f"{state}\t{revision}\t{count}\t{letters}\t{2*letters}")

    def test_abort_before_save_and_mail_requires_persisted_debit(self):
        self.sql("START TRANSACTION;\n" + self.scene)
        self.sql("START TRANSACTION;\n" + self.save)
        self.assertEqual(self.sql(self.pending), "")
        self.sql("START TRANSACTION;\n" + self.mail + "COMMIT;", conflict="PRIMARY")
        self.verify(-1, 1, 3, 0)

    def test_commit_reply_lost_while_logout_waits(self):
        results = self.blocked(self.scene, ["START TRANSACTION;\n" + self.save + "COMMIT;"], "COMMIT;")
        self.assertEqual(results[0].returncode, 0, results[0].stderr)
        self.assertEqual(self.sql(self.pending), "")
        self.sql("START TRANSACTION;\n" + self.mail + "COMMIT;", conflict="PRIMARY")
        self.verify(1, 2, 1, 0)

    def test_writer_crash_and_eight_recovery_attempts(self):
        results = self.blocked(self.scene, ["START TRANSACTION;\n" + self.save + "COMMIT;"], "")
        self.assertEqual(results[0].returncode, 0, results[0].stderr)
        self.verify(0, 1, 1, 0)
        self.assertEqual(self.sql(self.pending), "101\t99\t274473\t274473\t0")
        # A partial mail transaction must not consume the journal entry.
        self.sql("START TRANSACTION;\n" + self.mail.split("INSERT INTO mail(")[0])
        self.verify(0, 1, 1, 0)
        claim = "START TRANSACTION;\n" + self.mail + "COMMIT;"
        results = self.blocked("SELECT * FROM rps_decor_dye_payment FOR UPDATE;", [claim] * 8)
        self.assertEqual(sum(r.returncode == 0 for r in results), 1)
        for result in results:
            if result.returncode:
                self.assertIn("ERROR 1062", result.stderr)
        self.sql(claim, conflict="PRIMARY")
        self.assertEqual(self.sql(self.pending), "")
        self.verify(2, 1, 1, 1)

    def test_save_wins_and_late_paint_cannot_overwrite(self):
        results = self.blocked(self.save, ["START TRANSACTION;\n" + self.scene + "COMMIT;"], "COMMIT;")
        self.assertIn("ERROR 1062", results[0].stderr)
        self.verify(0, 1, 1, 0)
        self.sql("START TRANSACTION;\n" + self.mail + "COMMIT;")
        self.sql("START TRANSACTION;\n" + self.saved + "COMMIT;")
        self.sql("START TRANSACTION;\n" + self.scene + "COMMIT;", conflict="PRIMARY")
        self.verify(2, 1, 1, 1)

    def test_failed_native_save_and_guarded_repair(self):
        self.sql("START TRANSACTION;\n" + self.scene)
        self.sql("START TRANSACTION;\n" + self.save)
        repair = "START TRANSACTION;\n" + self.repair + "COMMIT;"
        self.sql("UPDATE item_instance SET count=4;")
        self.sql(repair, conflict="PRIMARY")
        self.verify(-1, 1, 4, 0)
        self.sql("UPDATE item_instance SET count=3;")
        self.sql(repair)
        self.sql(repair, conflict="PRIMARY")
        self.verify(0, 1, 1, 0)
        self.sql("START TRANSACTION;\n" + self.mail + "COMMIT;")
        self.sql(repair, conflict="PRIMARY")
        self.verify(2, 1, 1, 1)


if __name__ == "__main__":
    unittest.main()
