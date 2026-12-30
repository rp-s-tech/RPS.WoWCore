"""Verify the world-side spawn journal and recovery queries in isolation."""

import re
import sqlite3
import unittest
from pathlib import Path

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "src/server/scripts/Custom/NobleNext/GobBlueprint"
LEDGER = (SCRIPTS / "noble_next_gobblueprint_ledger.cpp").read_text(encoding="utf-8")
MANAGER = (SCRIPTS / "noble_next_gobblueprint_mgr.cpp").read_text(encoding="utf-8")
DDL = housing_sql.read("world", "gobblueprint_spawn")


def query(prefix, source=LEDGER):
    start = source.index('"' + prefix)
    literals = re.match(r'(?:"[^"\n]*"\s*)+', source[start:])[0]
    return "".join(re.findall(r'"([^"]*)"', literals))


class SpawnLedger(unittest.TestCase):
    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        # Retain the actual constraints. Translate MySQL type/index syntax.
        ddl = DDL.split(") ENGINE=")[0] + ");"
        ddl = re.sub(r"^ +KEY [^\n]*\n", "", ddl, flags=re.MULTILINE)
        ddl = ddl.replace("UNIQUE KEY `one_open_spawn`", "UNIQUE")
        ddl = re.sub(r" ENUM\([^)]*\)", " TEXT", ddl)
        ddl = re.sub(r" CHARACTER SET ascii| COMMENT '[^']+'", "", ddl)
        self.db.executescript(ddl)
        self.db.execute("CREATE TABLE gameobject(guid INTEGER PRIMARY KEY,map INTEGER)")
        self.db.execute("CREATE TABLE gameobject_extra_data(guid INTEGER PRIMARY KEY)")
        self.db.execute("CREATE TABLE gameobject_group_root(root_guid INTEGER PRIMARY KEY, created_by INTEGER)")
        self.db.execute("CREATE TABLE gameobject_group(root_guid INTEGER, member_guid INTEGER PRIMARY KEY)")

    def stage(self, ticket=101, account=20, root=123):
        self.db.execute(query("INSERT INTO gameobject_blueprint_spawn", MANAGER).format(
            ticket, root, account, account, 2001, 200, 0, 6, 3, "20-40", 7, f"{root},{root+1}"))
        self.db.execute("INSERT INTO gameobject_group_root VALUES (?,?)", (root, account))
        for spawn in (root, root+1):
            self.db.execute("INSERT INTO gameobject VALUES (?,0)", (spawn,))
            self.db.execute("INSERT INTO gameobject_extra_data VALUES (?)", (spawn,))
        self.db.execute("INSERT INTO gameobject_group VALUES (?,?)", (root, root+1))

    def finish(self, state, ticket=101, root=123, account=20):
        condition = query("ticket={} AND root_guid=").format(ticket, root, account)
        self.db.execute(query("UPDATE gameobject_blueprint_spawn").format(state, condition, account))
        return self.db.execute(query("SELECT COUNT(*) FROM gameobject_blueprint_spawn").format(
            condition, state)).fetchone()[0]

    def pending(self):
        return [r[:3] for r in self.db.execute(query("SELECT l.account_id,l.root_guid")) if r[0] is not None]

    def test_group_reload_preserves_unique_result_aliases_and_missing_spawns(self):
        # ResultSet indexes by alias and asserts on duplicate names, even on an empty realm.
        source = (SCRIPTS.parent / "GobGroup/noble_next_gobgroup_mgr.cpp").read_text(encoding="utf-8")
        snapshot = query("SELECT r.root_guid,r.name", source)
        self.db.execute("ALTER TABLE gameobject_group_root ADD COLUMN name TEXT")
        for field in ("offset_x", "offset_y", "offset_z", "offset_o", "rotation0", "rotation1", "rotation2", "rotation3"):
            self.db.execute(f"ALTER TABLE gameobject_group ADD COLUMN {field} REAL")
        cursor = self.db.execute(snapshot)
        self.assertEqual(len({col[0].lower() for col in cursor.description}), 14)
        self.assertEqual(cursor.fetchall(), [(None,) * 14])
        self.db.execute("INSERT INTO gameobject_group_root VALUES (123,20,'scene')")
        self.db.execute("INSERT INTO gameobject_group(root_guid,member_guid) VALUES (123,124)")
        self.db.execute("INSERT INTO gameobject VALUES (123,0)")
        self.assertEqual(self.db.execute(snapshot).fetchone()[:6], (123, "scene", 20, 123, 124, None))
        self.db.execute("INSERT INTO gameobject VALUES (124,0)")
        self.assertEqual(self.db.execute(snapshot).fetchone()[5], 124)

    def test_interrupted_world_write_leaves_no_ticket_or_partial_group(self):
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.stage()
            self.db.execute("INSERT INTO gameobject VALUES (123,0)")
        self.assertEqual(self.pending(), [])
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM gameobject").fetchone(), (0,))

    def test_pending_blocks_only_its_account_and_close_is_idempotent(self):
        with self.db:
            self.stage()
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.stage(102, 20, 125)
        self.stage(103, 21, 127)
        self.assertCountEqual(self.pending(), [(20, 123, 101), (21, 127, 103)])
        for wrong in (dict(ticket=102), dict(account=21), dict(root=125)):
            self.assertEqual(self.finish("completed", **wrong), 0)
        self.assertEqual(self.finish("completed"), 1)
        self.assertEqual(self.finish("completed"), 1)
        self.assertEqual(self.finish("compensated"), 0)
        self.assertEqual(self.pending(), [(21, 127, 103)])
        self.stage(104, 20, 125)
        self.assertEqual(self.finish("compensated", ticket=104, root=125), 1)
        self.assertEqual(self.pending(), [(21, 127, 103)])

    def test_recovery_requires_all_spawn_ids_and_the_correct_group(self):
        self.stage()
        world = query("SELECT COUNT(DISTINCT g.guid)").format(123, 123, 20, "123,124", 0)
        self.assertEqual(self.db.execute(world).fetchone(), (2, 1))
        self.db.execute("UPDATE gameobject_group SET member_guid=125")
        self.assertEqual(self.db.execute(world).fetchone(), (1, 1))
        self.assertEqual(self.pending(), [(20, 123, 101)])

    def test_roleplay_verification_checks_author_map_phase_and_layers(self):
        self.db.executescript("""
            CREATE TABLE gameobject_extra(guid INTEGER PRIMARY KEY, id_creator_player INTEGER, id_creator_bnet INTEGER);
            CREATE TABLE rp_phase_spawn(spawn_type TEXT, spawn_id INTEGER, phase_id INTEGER, map_id INTEGER);
            CREATE TABLE rp_phase_layer(subject_type INTEGER, subject_id INTEGER, phase_id INTEGER, layer_mask INTEGER);
            INSERT INTO gameobject_extra VALUES (123,2001,200), (124,2001,200);
            INSERT INTO rp_phase_spawn VALUES ('gameobject',123,6,0), ('gameobject',124,6,0);
            INSERT INTO rp_phase_layer VALUES (2,123,6,3), (2,124,6,3);
        """)
        verify = query("SELECT COUNT(DISTINCT e.guid)").format(2, 6, "123,124", 2001, 200, 6, 0, 0, 3)
        self.assertEqual(self.db.execute(verify).fetchone(), (2,))
        for mutation in (
            "UPDATE gameobject_extra SET id_creator_player=2002 WHERE guid=124",
            "UPDATE gameobject_extra SET id_creator_bnet=201 WHERE guid=124",
            "UPDATE rp_phase_spawn SET phase_id=5 WHERE spawn_id=124",
            "UPDATE rp_phase_spawn SET map_id=1 WHERE spawn_id=124",
            "UPDATE rp_phase_layer SET layer_mask=1 WHERE subject_id=124",
        ):
            with self.subTest(mutation=mutation):
                self.db.execute(mutation)
                self.assertEqual(self.db.execute(verify).fetchone(), (1,))
                self.db.rollback()


if __name__ == "__main__":
    unittest.main()
