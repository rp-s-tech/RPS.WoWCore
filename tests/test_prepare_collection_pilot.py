"""Run the CLI and exercise its statements on the in-memory collection schema."""

import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest

if __package__:
    from .test_server_collection_sql import sqlite_ddl
else:
    from test_server_collection_sql import sqlite_ddl


SCRIPT = Path(__file__).resolve().parents[1] / "contrib/server_collection/prepare_pilot.py"
EVENT = dict(eventId="qa-42-1", confirmed=True, bnetAccountId=42, authorGuid=97,
             itemId=17001, decorEntry=401, dyes=[0, 91, 23])


class PreparePilot(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "pilot.json"
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.executescript(sqlite_ddl() + """
            ATTACH DATABASE ':memory:' AS wow_auth;
            CREATE TABLE characters(guid INTEGER PRIMARY KEY, account INTEGER, deleteDate INTEGER);
            CREATE TABLE wow_auth.account(id INTEGER PRIMARY KEY, battlenet_account INTEGER);
            CREATE TABLE wow_auth.battlenet_accounts(id INTEGER PRIMARY KEY);
            INSERT INTO characters VALUES(97, 7, NULL);
            INSERT INTO wow_auth.account VALUES(7, 42);
            INSERT INTO wow_auth.battlenet_accounts VALUES(42), (43);
        """)

    def generate(self, event=EVENT, schema="wow_auth", valid=True, verify_stored=False):
        data = event if isinstance(event, str) else json.dumps(event)
        self.path.write_text(data, encoding="utf-8-sig")
        args = [sys.executable, "-B", SCRIPT, self.path]
        if verify_stored:
            args.append("--verify-stored")
        if schema is not None:
            args.extend(["--auth-schema", schema])
        result = subprocess.run(args, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0 if valid else 2, result.stderr)
        if not valid:
            self.assertEqual(result.stdout, "")
            return
        if verify_stored:
            self.assertTrue(result.stdout.startswith("SELECT "))
            self.assertEqual(result.stdout.count(";"), 1)
            return result.stdout
        preflight, insert, verify, tail = result.stdout.split(";")
        self.assertFalse(tail.strip())
        return preflight, insert, verify

    def check(self, statements, expected, writes=0):
        preflight, insert, verify = statements
        before = self.db.total_changes
        self.assertEqual(self.db.execute(preflight).fetchone(), (expected,))
        self.db.execute(insert)
        rows = self.db.execute(verify).fetchall()
        self.assertEqual(self.db.total_changes - before, writes)
        return rows

    def test_read_only_return_audit_detects_lost_color_without_placement(self):
        query = self.generate(verify_stored=True)
        self.assertEqual(self.db.execute(query).fetchone()[1], "missing")
        self.check(self.generate(), "ready", 1)
        other = dict(EVENT, eventId="qa-42-2", itemId=17002, dyes=[0, 91, 0])
        self.check(self.generate(other), "ready", 1)
        self.db.execute("UPDATE rps_collection_item SET revision=5 WHERE itemId=17001")
        self.assertEqual(self.db.execute(query).fetchall(), [(17001, "stored", 5, 0, 91, 23)])
        self.db.execute("UPDATE rps_collection_item SET dye2=0 WHERE itemId=17001")
        before = self.db.total_changes
        self.assertEqual(self.db.execute(query).fetchone()[1], "dye_mismatch")
        self.assertEqual(self.db.execute(self.generate(other, verify_stored=True)).fetchone()[1], "stored")
        self.assertEqual(self.db.total_changes, before)
        self.db.execute("UPDATE rps_collection_item SET bnetAccountId=43 WHERE itemId=17001")
        self.assertEqual(self.db.execute(query).fetchone()[1], "identity_mismatch")
        self.db.execute("UPDATE characters SET deleteDate=1")
        self.assertEqual(self.db.execute(query).fetchone()[1], "owner_mismatch")

    def test_one_personal_copy_and_replay_through_retirement(self):
        statements = self.generate()
        rows = self.check(statements, "ready", 1)
        self.assertEqual(rows, [(17001, 42, 97, 0, 1, 0, 401, 0, 0, 91, 23, 0, 1, b"pilot:qa-42-1")])
        self.assertEqual(self.check(statements, "already_present"), rows)
        for state in (1, 2, 4, 3):
            self.db.execute("UPDATE rps_collection_item SET state=?,revision=revision+1", (state,))
            expected = self.db.execute("SELECT * FROM rps_collection_item").fetchall()
            self.assertEqual(self.check(statements, "conflict_or_changed"), expected)
        self.db.execute("UPDATE rps_collection_item SET bnetAccountId=43, state=0, dye1=5")
        self.check(statements, "conflict_or_changed")

    def test_conflicting_event_id_item_id_and_contents_are_never_replaced(self):
        rows = self.check(self.generate(), "ready", 1)
        for change in (dict(itemId=17002), dict(eventId="qa-42-2"), dict(decorEntry=402), dict(dyes=[1, 2, 3])):
            with self.subTest(change=change):
                self.assertEqual(self.check(self.generate(dict(EVENT, **change)), "conflict_or_changed"), rows)

    def test_event_cannot_be_reused_for_another_account_after_placement(self):
        self.check(self.generate(), "ready", 1)
        self.db.executescript("""
            UPDATE rps_collection_item SET state=1, revision=2;
            INSERT INTO rps_collection_placement
              (itemId, placerGuid, scopeType, scopeId, generation, phaseId, layerMask, objectType,
               objectId, mapId, posX, posY, posZ, rotX, rotY, rotZ, rotW, scale)
            VALUES (17001, 97, 0, 0, 1, 0, 1, 1, 70, 0, 1, 2, 3, 0, 0, 0, 1, 1);
            INSERT INTO characters VALUES(98, 8, NULL);
            INSERT INTO wow_auth.account VALUES(8, 43);
        """)
        other = dict(EVENT, itemId=17002, authorGuid=98, bnetAccountId=43)
        self.assertEqual(self.db.execute(self.generate(verify_stored=True)).fetchone()[1], "not_stored")
        self.db.execute("UPDATE rps_collection_item SET state=0")
        self.assertEqual(self.db.execute(self.generate(verify_stored=True)).fetchone()[1], "not_stored")
        self.db.execute("UPDATE rps_collection_item SET state=1")
        self.check(self.generate(other), "conflict_or_changed")
        self.assertEqual(self.db.execute(
            "SELECT itemId, state, revision, objectId FROM rps_collection_item "
            "JOIN rps_collection_placement USING(itemId)").fetchall(), [(17001, 1, 2, 70)])
        self.check(self.generate(dict(other, eventId="qa-43-1")), "ready", 1)

    def test_insert_rechecks_live_identity_after_preflight(self):
        statements = self.generate()
        for change in ("UPDATE characters SET deleteDate=1", "UPDATE characters SET account=8",
                       "UPDATE wow_auth.account SET battlenet_account=43",
                       "DELETE FROM wow_auth.battlenet_accounts WHERE id=42"):
            with self.subTest(change=change):
                self.assertEqual(self.db.execute(statements[0]).fetchone(), ("ready",))
                self.db.execute(change)
                self.assertEqual(self.check(statements, "owner_mismatch"), [])
                self.db.rollback()

    def test_explicit_approval_strict_numbers_and_no_go_or_bulk_grant(self):
        self.check(self.generate(dict(EVENT, itemId=(1 << 63) - 1, dyes=[0, 0, (1 << 32) - 1])), "ready", 1)
        for change in (dict(confirmed=False), dict(confirmed=1), dict(eventId="x';--"), dict(eventId=""),
                       dict(bnetAccountId=True), dict(authorGuid=0), dict(authorGuid=1 << 64),
                       dict(itemId=0), dict(itemId=1 << 63), dict(decorEntry=1 << 32),
                       dict(dyes=[0, 0]), dict(dyes=[0, -1, 1]), dict(dyes=[0, 0, 1.0]),
                       dict(goEntry=401), dict(quantity=5)):
            with self.subTest(change=change):
                self.generate(dict(EVENT, **change), valid=False)
        self.generate(json.dumps(EVENT).replace("{", '{"confirmed":false,'), valid=False)
        for schema in (None, "wow_auth`.account --", "a" * 65):
            self.generate(schema=schema, valid=False)


if __name__ == "__main__":
    unittest.main()
