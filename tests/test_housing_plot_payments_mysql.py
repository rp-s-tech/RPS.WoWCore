"""Verify native plot SQL and the lost-COMMIT fence on private shared-memory MySQL."""

import re
import subprocess
import unittest
import uuid

if __package__:
    from . import test_collection_write_mysql as fixtures
else:
    import test_collection_write_mysql as fixtures


ROOT = fixtures.ROOT
GAME = ROOT / "src/server/game"
HOUSING = (GAME / "Housing/Housing.cpp").read_text(encoding="utf-8")
PLAYER = (GAME / "Entities/Player/Player.cpp").read_text(encoding="utf-8")
DB = (ROOT / "src/server/database/Database/Implementation/CharacterDatabase.cpp").read_text(encoding="utf-8")
SCHEMA = (ROOT / "sql/custom/characters/Housing/2026_09_27_01_characters_housing.sql").read_text(encoding="utf-8")


def statement(name, *numbers):
    template = re.search(r'PrepareStatement\(' + name + r', "([^"]+)"', DB)[1]
    return template.replace("?", "{}").format(*numbers) + ";\n"


def sql_literal(body, prefix, *numbers):
    literal = re.search(r'"' + re.escape(prefix) + r'[^"]*"(?:\s*"[^"]*")*', body)[0]
    return "".join(re.findall(r'"([^"]*)"', literal)).format(*numbers) + ";\n"


class PlotInnoDB(fixtures.IsolatedMySQL):
    def setUp(self):
        database = "test_" + uuid.uuid4().hex
        self.use = ""
        self.sql(f"CREATE DATABASE {database};")
        self.use = f"USE {database};\n"
        for table in ("character_housing", "character_housing_decor", "neighborhood_members"):
            self.sql(re.search(r"CREATE TABLE (?:IF NOT EXISTS )?" + chr(96) + table + chr(96) + r"[^;]*;", SCHEMA)[0])
        self.sql("""
            CREATE TABLE characters(guid BIGINT UNSIGNED PRIMARY KEY, money BIGINT UNSIGNED NOT NULL) ENGINE=InnoDB;
            INSERT INTO characters VALUES(3,5000000);
            INSERT INTO character_housing(guid,neighborhoodGuid,plotIndex,posX) VALUES(3,12,1,71);
            INSERT INTO neighborhood_members(neighborhoodGuid,playerGuid,plotIndex) VALUES(12,3,1);
            INSERT INTO character_housing_decor(ownerGuid,id,houseDecorId,posX,dyeSlot1) VALUES(3,17,7,72,81);
        """)
        self.fence = sql_literal(HOUSING, "DO (SELECT guid FROM characters WHERE guid=", 3)
        self.check = sql_literal(HOUSING, "SELECT COALESCE((SELECT IF(neighborhoodGuid=", 12, 3, 12, 3)
        self.guard = sql_literal(PLAYER, "DO (SELECT guard.n", 3, 5000000, 5000000)
        self.move = (
            statement("CHAR_UPD_NEIGHBORHOOD_MEMBER_PLOT", 2, 12, 3)
            + self.guard + statement("CHAR_UPD_CHAR_MONEY", 0, 3)
            + sql_literal(HOUSING, "UPDATE character_housing SET plotIndex=", 2, 3)
            + statement("CHAR_UPD_CHARACTER_HOUSING_POSITION", 101, 2, 3, 1, 3)
            + statement("CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION", 102, 2, 3, 0, 0, 0, 1, 1, 3, 17)
        )

    def verify(self, committed):
        self.assertEqual(self.sql(self.check), "2\t2" if committed else "1\t1")
        values = self.sql("SELECT c.money,h.posX,d.posX,d.id,d.dyeSlot1 FROM characters c "
                          "JOIN character_housing h ON h.guid=c.guid JOIN character_housing_decor d ON d.ownerGuid=h.guid;")
        self.assertEqual(values.split(), ("0 101 102 17 81" if committed else "5000000 71 72 17 81").split())

    def hold_move(self, finish):
        options = dict(self.options)
        options.pop("capture_output")
        options.pop("timeout")
        with subprocess.Popen([*self.client, "--unbuffered"], **options, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as writer:
            try:
                writer.stdin.write(self.use + "START TRANSACTION;\n" + self.move + "SELECT 'held';\n")
                writer.stdin.flush()
                self.assertEqual(writer.stdout.readline().strip(), "held")
                self.verify(False)
                blocked = subprocess.run(self.client, **self.options, input=self.use +
                    "SET SESSION innodb_lock_wait_timeout=1;\nSTART TRANSACTION;\n" + self.fence + "COMMIT;\n")
                self.assertIn("ERROR 1205", blocked.stderr)
                writer.stdin.write(finish + ";\n")
                writer.stdin.close()
                self.assertEqual(writer.wait(timeout=10), 0)
            finally:
                if writer.poll() is None:
                    writer.kill()
                    writer.wait(timeout=10)
        self.sql("START TRANSACTION;\n" + self.fence + "COMMIT;")
        self.verify(finish == "COMMIT")

    def test_move_fence_waits_for_commit(self):
        self.hold_move("COMMIT")

    def test_move_fence_waits_for_rollback(self):
        self.hold_move("ROLLBACK")

    def test_failed_movement_preserves_old_wallet_and_decor(self):
        self.sql("START TRANSACTION;\n" + self.move + "INSERT INTO characters VALUES (3,1);\nCOMMIT;", "PRIMARY")
        self.verify(False)

    def test_saves_while_a_move_is_pending(self):
        correction = sql_literal(PLAYER, "UPDATE characters SET money=money+", 5000000, 3, 3, 2)
        # A concurrent save starts from the current wallet with the charge held.
        save = "START TRANSACTION;\n" + statement("CHAR_UPD_CHAR_MONEY", 7, 3) + correction + "COMMIT;"
        self.sql(save)
        self.assertEqual(self.sql("SELECT money FROM characters"), "5000007")
        stale = subprocess.run(self.client, **self.options, input=self.use + "START TRANSACTION;\n" + self.move + "COMMIT;")
        self.assertIn("ERROR 1242", stale.stderr)
        self.assertEqual(self.sql("SELECT money FROM characters"), "5000007")
        self.assertEqual(self.sql(self.check), "1\t1")
        self.sql("UPDATE characters SET money=5000000;")
        self.sql("START TRANSACTION;\n" + self.move + "COMMIT;")
        self.sql(save)
        self.assertEqual(self.sql("SELECT money FROM characters"), "7")

    def test_known_prior_wallet_allows_unsaved_gold_but_stale_retry_cannot_charge_twice(self):
        self.sql("UPDATE characters SET money=4100000;")
        old_balance = sql_literal(PLAYER, "DO (SELECT guard.n", 3, 4100000, 5000000)
        move = self.move.replace(self.guard, old_balance)
        self.sql("START TRANSACTION;\n" + move + "COMMIT;")
        self.verify(True)
        stale = subprocess.run(self.client, **self.options, input=self.use + "START TRANSACTION;\n" + move + "COMMIT;")
        self.assertIn("ERROR 1242", stale.stderr)
        self.verify(True)

    def test_refund_rollback_and_commit(self):
        refund = (self.guard + statement("CHAR_UPD_CHAR_MONEY", 15000000, 3)
                  + statement("CHAR_DEL_CHARACTER_HOUSING_DECOR", 3)
                  + statement("CHAR_DEL_CHARACTER_HOUSING", 3)
                  + statement("CHAR_DEL_NEIGHBORHOOD_MEMBER", 12, 3))
        self.sql("START TRANSACTION;\n" + refund + "INSERT INTO characters VALUES (3,1);\nCOMMIT;", "PRIMARY")
        self.verify(False)
        self.sql("START TRANSACTION;\n" + refund + "COMMIT;")
        self.assertEqual(self.sql(self.check), "255\t255")
        self.assertEqual(self.sql("SELECT money FROM characters"), "15000000")


if __name__ == "__main__":
    unittest.main()
