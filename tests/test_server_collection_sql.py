"""Exercise the collection DDL and world writer offline, without a database server."""

import os
import re
import shutil
import sqlite3
import tempfile
import unittest
from contextlib import closing
from pathlib import Path

if __package__:
    from . import test_collection_write_mysql as world
else:
    import test_collection_write_mysql as world


def sqlite_ddl(*sections):
    # Preserve all keys that enforce uniqueness, CHECKs, defaults and foreign keys.
    # SQLite accepts the unsigned type names but does not enforce their ranges.
    ddl = world.housing_sql.read("characters", *(sections or ("server_collection",)))
    ddl = re.sub(r" COMMENT '[^']*'", "", ddl)
    ddl = re.sub(r"^  KEY `\w+` \([^)]+\),\n", "", ddl, flags=re.MULTILINE)
    ddl = re.sub(r"UNIQUE KEY (`\w+`)", r"CONSTRAINT \1 UNIQUE", ddl)
    return ddl.replace(" ENGINE=InnoDB;", ";").replace("OCTET_LENGTH(", "length(")


@unittest.skipUnless(shutil.which("cl.exe" if os.name == "nt" else "g++"), "C++20 compiler required")
class StaffProjectionSql(world.StaffProjectionCases, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = world.compile_probe(Path(temp.name))

    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.execute("PRAGMA foreign_keys=ON")
        # Keep unsigned staff keys as exact decimal strings instead of doubles.
        ddl = sqlite_ddl("world_decor", "world_decor_grouping", "world_decor_dyes", "server_collection")
        self.db.executescript(ddl.replace("`itemId` BIGINT UNSIGNED", "`itemId` TEXT"))

    def sql(self, command):
        with self.db:
            rows = self.db.execute(command).fetchall()
        return "\n".join("\t".join(str(v).removesuffix(".0") if isinstance(v, float) else str(v) for v in row)
                         for row in rows)

    def commit(self, commands, conflict=None):
        # Keep the actual SQL and statement order. Only InnoDB tests lock rows.
        commands = commands.replace(" FOR UPDATE", "").replace("ROW_COUNT()", "changes()")
        commands = commands.replace("UNIX_TIMESTAMP()", "123")
        commands = re.sub(r"'[^']*'|\b[0-9]{19,}\b", lambda m: m[0] if m[0][0] == "'" else f"'{m[0]}'", commands)

        def execute():
            with self.db:
                for command in commands.splitlines():
                    self.db.execute(command)

        if conflict:
            before = list(self.db.iterdump())
            with self.assertRaisesRegex(sqlite3.IntegrityError, conflict):
                execute()
            self.assertEqual(list(self.db.iterdump()), before)
        else:
            execute()
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_guard"), "0")

    def test_staff_tag_does_not_authorize_a_personal_conversion(self):
        def personal(**options):
            return world.write("convert", 12, 1, 91, version=0x80000064, probe=self.probe, **options)

        self.sql("INSERT INTO rps_collection_item VALUES (7,10,101,0,1,40,70,2147483748,13,0,29,0,11,'seed:7')")
        self.commit(world.write("place", 11, 0, 90, version=0x80000064, probe=self.probe))
        self.commit(personal(), "rps_world_decor_guard")
        self.sql("INSERT INTO rps_collection_pair VALUES (2147483748,40,70,100,1)")
        self.commit(personal(pair_file=101), "rps_world_decor_guard")
        self.commit(personal())
        self.sql("UPDATE rps_collection_pair SET enabled=0")
        self.commit(world.write("convert", 13, 2, 92, from_go=True, version=0x80000064, probe=self.probe),
                    "rps_world_decor_guard")

    def test_world_preflight_distinguishes_staff_version_from_database_pin(self):
        checks = (world.ROOT / "contrib/server_collection/check_world_pilot.sql").read_text(encoding="utf-8")
        checks = re.sub(r"^--.*", "", checks, flags=re.MULTILINE).replace("OCTET_LENGTH(", "length(")
        # Inline the read-only prepared query for this pre-bridge SQLite snapshot.
        bindings = re.search(r"'(SELECT 0 AS decorId,[^']+)'", checks)[1]
        body = re.search(r"SET @rps_pilot_edges = CONCAT\('WITH bindings AS \(', @rps_pilot_bindings, '(.*?)'\);",
                         checks, re.S)[1].replace("''", "'")
        checks = re.sub(r"SET @rps_pilot_bindings = IF.*?@rps_pilot_bindings = NULL;",
                        f"WITH bindings AS ({bindings}{body};", checks, flags=re.S)
        # SQLite bitwise operators use signed 64-bit operands.
        self.db.create_function("staff_key", 1, lambda obj: str(2**63 | obj))
        checks = checks.replace("(9223372036854775808 | p.objectId)", "staff_key(p.objectId)")

        def issues():
            return [row[0] for query in checks.split(";")[2:] for row in self.db.execute(query)]

        self.commit(self.staff("place", 0, 90))
        self.commit(self.staff("convert", 1, 91))
        self.assertEqual(issues(), [])
        self.sql("INSERT INTO rps_collection_pair VALUES (2147483748,9000040,1073741924,100,0)")
        self.assertEqual(issues(), [])
        self.sql("UPDATE rps_collection_item SET authorGuid=303")
        self.assertEqual(issues(), ["invalid_go_projection"])
        self.sql("UPDATE rps_collection_item SET authorGuid=202")
        for version in (1, 0x80000000, 0x80000065, 0xC0000000):
            self.sql(f"UPDATE rps_collection_item SET pairVersion={version}")
            self.assertEqual(issues(), ["invalid_go_projection"])
        self.sql("UPDATE rps_collection_item SET pairVersion=2147483748,dye1=77")
        self.assertCountEqual(issues(), ["invalid_go_projection", "world_record_mismatch"])
        self.sql("UPDATE rps_collection_item SET decorEntry=70")
        self.sql("UPDATE rps_world_decor SET decorEntry=70")
        self.assertEqual(issues(), ["world_record_mismatch"])
        self.sql("INSERT INTO rps_world_decor_dye VALUES (55,0,77,0)")
        self.assertEqual(issues(), [])
        self.sql("DELETE FROM rps_world_decor_dye WHERE id=55")
        self.sql("UPDATE rps_world_decor SET decorEntry=1073741924")
        self.sql("UPDATE rps_collection_item SET decorEntry=1073741924,dye1=0")
        self.commit(self.staff("convert", 2, 92, from_go=True))
        self.assertEqual(issues(), [])
        self.sql("UPDATE rps_collection_item SET goEntry=9000040,pairVersion=2147483748")
        self.assertIn("invalid_pilot_item", issues())


class ServerCollectionSql(unittest.TestCase):
    def connect(self):
        db = sqlite3.connect(f"file:collection-{id(self)}?mode=memory&cache=shared", uri=True)
        self.addCleanup(db.close)
        db.execute("PRAGMA foreign_keys=ON")
        return db

    def setUp(self):
        self.db = self.connect()
        self.db.executescript(sqlite_ddl())

    def item(self, item=1, *, account=10, author=101, origin=0, state=1, source=None, form=1):
        self.db.execute(
            "INSERT INTO rps_collection_item "
            "(itemId,bnetAccountId,authorGuid,origin,form,goEntry,decorEntry,pairVersion,dye0,dye1,state,sourceKey) "
            "VALUES (?,?,?,?,?,40,70,1,13,29,?,?)",
            (item, account, author, origin, form, state, f'import:{item}'.encode() if source is None else source))

    def place(self, item=1, *, owner=202, scope=0, scene=0, unit=None, generation=1, kind=1, obj=55,
              map_id=None, phase=0, layers=1):
        if unit is None:
            unit = 11 if scope else 0
        if map_id is None:
            map_id = 5001 if scope else scene
        self.db.execute(
            "INSERT INTO rps_collection_placement "
            "(itemId,placerGuid,scopeType,scopeId,unitId,generation,phaseId,layerMask,objectType,objectId,"
            "mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale) VALUES (?,?,?,?,?,?,?,?,?,?,?,10,11,12,0,0,0,1,1.5)",
            (item, owner, scope, scene, unit, generation, phase, layers, kind, obj, map_id))

    def grant(self, item=1, *, scope=1, scene=81, unit=11, generation=2, actions=1):
        self.db.execute(
            "INSERT INTO rps_collection_grant "
            "(itemId,characterGuid,scopeType,scopeId,unitId,generation,actions,expiresAt) VALUES (?,303,?,?,?,?,?,0)",
            (item, scope, scene, unit, generation, actions))

    def test_empty_install_and_repeat_preserve_source_identity(self):
        tables = self.db.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()
        self.assertEqual({name for name, in tables}, {"rps_collection_" + name for name in
                                                      ("item", "placement", "grant", "pair", "receipt")})
        for name, in tables:
            self.assertEqual(self.db.execute(f"SELECT COUNT(*) FROM {name}").fetchone(), (0,))
        self.item(state=3, source=b"GO\x001")
        self.db.executescript(sqlite_ddl())
        with self.assertRaises(sqlite3.IntegrityError):
            self.item(2, source=b"GO\x001")
        self.item(2, source=b"GO\x002")
        with self.assertRaises(sqlite3.IntegrityError):
            self.item(3, source=b"")
        with self.assertRaises(sqlite3.IntegrityError):
            self.item(3, author=0)

    def test_only_personal_stock_can_be_offered(self):
        # Exercise every origin and state with and without a Battle.net owner.
        allowed = {(0, 10): {0, 1, 2, 3, 4}, (1, 0): {1, 3, 4},
                   (2, 10): {0, 1, 3, 4}, (3, 0): {1, 3, 4}}
        for origin in range(5):
            for account in (0, 10):
                for state in range(6):
                    with self.subTest(origin=origin, account=account, state=state):
                        item = 1 + origin * 100 + account + state
                        if state in allowed.get((origin, account), set()):
                            self.item(item, origin=origin, account=account, state=state)
                        else:
                            with self.assertRaises(sqlite3.IntegrityError):
                                self.item(item, origin=origin, account=account, state=state)

    def test_pairs_are_one_to_one_within_version_even_when_disabled(self):
        insert = "INSERT INTO rps_collection_pair (version,goEntry,decorEntry,fileDataId) VALUES (?,?,?,800)"
        self.db.execute(insert, (1, 40, 70))
        for pair in ((1, 40, 71), (1, 41, 70)):
            with self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(insert, pair)
        self.db.execute(insert, (2, 40, 71))
        self.db.execute(insert, (2, 41, 70))

    def test_object_identity_excludes_generation_and_includes_scene_and_kind(self):
        for item in (1, 2, 3):
            self.item(item, form=0 if item == 2 else 1)
        with self.assertRaises(sqlite3.IntegrityError):
            self.place(owner=0)
        self.place()
        with self.assertRaises(sqlite3.IntegrityError):
            self.place(obj=56)
        with self.assertRaises(sqlite3.IntegrityError):
            self.place(2, generation=2)
        self.place(2, kind=0)
        self.place(3, scope=1, scene=81)
        self.db.execute("UPDATE rps_collection_placement SET placerGuid=404 WHERE itemId=1")
        self.assertEqual(self.db.execute(
            "SELECT authorGuid,placerGuid FROM rps_collection_item JOIN rps_collection_placement USING(itemId) "
            "WHERE itemId=1").fetchone(), (101, 404))
        for change in ("scale=0", "rotW=0", "rotX=1"):
            with self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(f"UPDATE rps_collection_placement SET {change} WHERE itemId=1")

    def test_grant_requires_live_matching_placement_and_cascades_on_removal(self):
        with self.assertRaises(sqlite3.IntegrityError):
            self.place()
        self.item()
        with self.assertRaises(sqlite3.IntegrityError):
            self.grant()
        self.place(scope=1, scene=81, generation=2)
        for mismatch in ({"scope": 0}, {"scene": 82}, {"generation": 1}):
            with self.assertRaises(sqlite3.IntegrityError):
                self.grant(**mismatch)
        self.grant()
        with self.assertRaises(sqlite3.IntegrityError):
            self.grant()
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute("UPDATE rps_collection_placement SET generation=3")
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute("DELETE FROM rps_collection_item")
        self.db.execute("DELETE FROM rps_collection_placement")
        self.assertEqual(self.db.execute("SELECT * FROM rps_collection_grant").fetchall(), [])
        self.assertEqual(self.db.execute("SELECT itemId FROM rps_collection_item").fetchall(), [(1,)])

    def test_world_and_property_map_phase_and_layer_rules(self):
        self.item()
        for invalid in ({"scene": 2783}, {"scene": 5001}, {"map_id": 1}, {"unit": 12}, {"layers": 0}):
            with self.subTest(world=invalid), self.assertRaises(sqlite3.IntegrityError):
                self.place(**invalid)
        for invalid in ({"map_id": 0}, {"phase": 12}, {"layers": 0}, {"layers": 2}):
            with self.subTest(house=invalid), self.assertRaises(sqlite3.IntegrityError):
                self.place(scope=1, scene=81, **invalid)
        with self.assertRaises(sqlite3.IntegrityError):
            self.place(scope=1, scene=0)
        self.place(scene=0, phase=42, layers=3)
        for item, map_id in ((2, 2783), (3, 5001)):
            self.item(item)
            self.place(item, scope=1, scene=80 + item, map_id=map_id)

    def test_only_test_homes_lack_both_address_and_generation(self):
        self.item()
        for unit, generation in ((0, 1), (11, 0)):
            with self.assertRaises(sqlite3.IntegrityError):
                self.place(scope=1, scene=81, unit=unit, generation=generation)
        self.place(scope=1, scene=81, unit=0, generation=0)

    def test_world_ids_are_unique_across_maps_per_object_type(self):
        for kind in (0, 1):
            first = kind * 2 + 1
            self.item(first, form=kind)
            self.item(first + 1, form=kind)
            self.place(first, kind=kind, scene=0, obj=55)
            with self.assertRaises(sqlite3.IntegrityError):
                self.place(first + 1, kind=kind, scene=1, obj=55)
            self.place(first + 1, kind=kind, scene=1, obj=56)

    def test_only_house_move_grants_are_allowed(self):
        self.item()
        self.place(scene=81, generation=2)
        with self.assertRaises(sqlite3.IntegrityError):
            self.grant(scope=0, unit=0)
        self.db.execute("DELETE FROM rps_collection_placement")
        self.place(scope=1, scene=81, generation=2)
        for actions in (0, 2, 3, 255):
            with self.subTest(actions=actions), self.assertRaises(sqlite3.IntegrityError):
                self.grant(actions=actions)
        self.grant(actions=1)

    def test_units_sharing_property_and_generation_isolate_objects_and_grants(self):
        for item, unit in ((1, 11), (2, 12)):
            self.item(item)
            self.place(item, scope=1, scene=81, unit=unit, generation=2, obj=55)
        with self.assertRaises(sqlite3.IntegrityError):
            self.grant(1, unit=12)
        self.grant(1, unit=11)
        self.grant(2, unit=12)
        self.db.execute("DELETE FROM rps_collection_placement WHERE unitId=11")
        self.assertEqual(self.db.execute("SELECT itemId,unitId FROM rps_collection_grant").fetchall(), [(2, 12)])

    def test_stock_and_offers_reject_go_even_with_a_cached_decor_id(self):
        for state in (0, 2):
            with self.assertRaises(sqlite3.IntegrityError):
                self.item(form=0, state=state)
            self.item(state + 10, state=state)
            with self.assertRaises(sqlite3.IntegrityError):
                self.db.execute("UPDATE rps_collection_item SET form=0 WHERE itemId=?", (state + 10,))
        with self.assertRaises(sqlite3.IntegrityError):
            self.item(form=0, state=0, origin=2)

    def test_failed_go_return_rolls_back_removal_and_grant_then_decor_return_runs_once(self):
        with self.db:
            self.item(form=0)
            self.place(scope=1, scene=81, generation=2, kind=0)
            self.grant()
        with self.assertRaises(sqlite3.IntegrityError):
            with self.db:
                self.db.execute("DELETE FROM rps_collection_placement WHERE itemId=1")
                self.db.execute("UPDATE rps_collection_item SET state=0 WHERE itemId=1")
        self.assertEqual(self.db.execute(
            "SELECT objectType,objectId,characterGuid FROM rps_collection_placement "
            "JOIN rps_collection_grant USING(itemId)").fetchall(), [(0, 55, 303)])
        # A validated pair is rechecked at commit. A retired pair leaves both
        # placement and grants intact. The approved transition changes form once.
        save = ("UPDATE rps_collection_item SET state=0,form=1,revision=revision+1 "
                "WHERE itemId=1 AND revision=1 AND state=1 AND form=0 AND EXISTS "
                "(SELECT 1 FROM rps_collection_pair p WHERE p.version=rps_collection_item.pairVersion "
                "AND p.goEntry=rps_collection_item.goEntry AND p.decorEntry=rps_collection_item.decorEntry "
                "AND p.enabled=1)")
        with self.db:
            self.db.execute("INSERT INTO rps_collection_pair VALUES(1,40,70,800,0)")
            self.assertEqual(self.db.execute(save).rowcount, 0)
            self.assertEqual(self.db.execute("SELECT COUNT(*) FROM rps_collection_grant").fetchone(), (1,))
            self.db.execute("UPDATE rps_collection_pair SET enabled=1")
            self.assertEqual(self.db.execute(save).rowcount, 1)
            self.assertEqual(self.db.execute("DELETE FROM rps_collection_placement WHERE itemId=1").rowcount, 1)
        self.assertEqual(self.db.execute(save).rowcount, 0)
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM rps_collection_grant").fetchone(), (0,))
        self.assertEqual(self.db.execute(
            "SELECT itemId,form,state,decorEntry,bnetAccountId,dye0,dye1,revision FROM rps_collection_item"
        ).fetchall(), [(1, 1, 0, 70, 10, 13, 29, 2)])

    def test_replacing_a_returned_go_uses_decor_even_if_pair_is_active(self):
        place = ("UPDATE rps_collection_item SET state=1,revision=revision+1 "
                 "WHERE itemId=? AND bnetAccountId=10 AND state=0 AND form=1 AND revision=1")
        for enabled in (0, 1):
            item = enabled + 1
            with self.db:
                self.db.execute("INSERT OR REPLACE INTO rps_collection_pair VALUES(1,40,70,800,?)", (enabled,))
                self.item(item, state=0)
                self.assertEqual(self.db.execute(place, (item,)).rowcount, 1)
                self.place(item, kind=1, obj=55 + item)
            self.assertEqual(self.db.execute(place, (item,)).rowcount, 0)
            self.assertEqual(self.db.execute(
                "SELECT form,objectType,decorEntry,dye0,dye1 FROM rps_collection_item "
                "JOIN rps_collection_placement USING(itemId) WHERE itemId=?", (item,)
            ).fetchall(), [(1, 1, 70, 13, 29)])

    def test_competing_conversions_preserve_two_dyes_and_reject_stale_revision(self):
        with self.db:
            self.item(state=1)
            self.place()
        peer = self.connect()
        read = "SELECT revision,form FROM rps_collection_item WHERE itemId=1"
        convert = ("UPDATE rps_collection_item SET form=1-form, revision=revision+1 "
                   "WHERE itemId=1 AND revision=? AND form=? AND state=1")
        seen = peer.execute(read).fetchone()
        with self.db:
            self.assertEqual(self.db.execute(convert, self.db.execute(read).fetchone()).rowcount, 1)
            self.db.execute("UPDATE rps_collection_placement SET objectType=0 WHERE itemId=1")
            # Interleave two writers deterministically, then retry after the lock clears.
            with self.assertRaisesRegex(sqlite3.OperationalError, "locked"):
                with peer:
                    peer.execute(convert, seen)
        with peer:
            self.assertEqual(peer.execute(convert, seen).rowcount, 0)
            self.assertEqual(peer.execute(
                "SELECT revision,form,dye0,dye1,dye2 FROM rps_collection_item WHERE itemId=1"
            ).fetchone(), (2, 0, 13, 29, 0))
            self.assertEqual(peer.execute(convert, (2, 0)).rowcount, 1)
            peer.execute("UPDATE rps_collection_placement SET objectType=1 WHERE itemId=1")
            # A late request still fails after the item is back in its original form.
            self.assertEqual(peer.execute(convert, seen).rowcount, 0)
        self.assertEqual(self.db.execute("SELECT itemId,revision,form,dye0,dye1,dye2 FROM rps_collection_item")
                         .fetchall(), [(1, 3, 1, 13, 29, 0)])

    def test_two_placements_of_one_model_return_in_reverse_order_and_reopen(self):
        # Two sibling characters use the same shelf. Remove in reverse order
        # and re-open a file so the check cannot use an in-memory object cache.
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "shelf.db"
            for key, owner in ((1, 202), (2, 203)):
                self.item(key)
                self.place(key, owner=owner, obj=50 + key)
            self.db.execute("UPDATE rps_collection_item SET dye0=1,dye1=0,dye2=9 WHERE itemId=2")
            self.db.commit()
            with closing(sqlite3.connect(path)) as writer:
                self.db.backup(writer)
                writer.execute("PRAGMA foreign_keys=ON")
                for key in (2, 1):
                    with writer:
                        self.assertEqual(writer.execute(
                            "DELETE FROM rps_collection_placement WHERE itemId=?", (key,)).rowcount, 1)
                        self.assertEqual(writer.execute(
                            "UPDATE rps_collection_item SET state=0,revision=revision+1 "
                            "WHERE itemId=? AND state=1 AND revision=1", (key,)).rowcount, 1)
            with closing(sqlite3.connect(path)) as reader:
                self.assertEqual(reader.execute(
                    "SELECT itemId,revision,dye0,dye1,dye2 FROM rps_collection_item "
                    "WHERE bnetAccountId=10 AND state=0 AND form=1 AND decorEntry=70 ORDER BY itemId"
                ).fetchall(), [(1, 2, 13, 29, 0), (2, 2, 1, 0, 9)])
                self.assertEqual(reader.execute("SELECT COUNT(*) FROM rps_collection_placement").fetchone(), (0,))

    def test_receipt_collision_rolls_back_removal_and_grant_revocation(self):
        insert = "INSERT INTO rps_collection_receipt (actorGuid,requestId,payload,result) VALUES (?,90,?,?)"
        with self.db:
            self.item()
            self.place(scope=1, scene=81, generation=2)
            self.grant()
            self.db.execute(insert, (202, b"place\x001", b"ok\x0055"))
        for payload in (b"place\x001", b"remove\x001"):
            with self.assertRaises(sqlite3.IntegrityError):
                with self.db:
                    self.db.execute("DELETE FROM rps_collection_placement")
                    self.db.execute("UPDATE rps_collection_item SET state=0,revision=2")
                    self.db.execute(insert, (202, payload, b"changed"))
        self.assertEqual(self.db.execute(
            "SELECT i.state,i.revision,p.objectId,g.characterGuid FROM rps_collection_item i "
            "JOIN rps_collection_placement p USING(itemId) JOIN rps_collection_grant g USING(itemId)"
        ).fetchall(), [(1, 1, 55, 303)])
        self.assertEqual(self.db.execute("SELECT payload,result FROM rps_collection_receipt").fetchall(),
                         [(b"place\x001", b"ok\x0055")])
        self.db.execute(insert, (303, b"remove", b"denied"))
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute(insert.replace("?,90,", "?,0,"), (404, b"place", b"ok"))
        for invalid in ((0, b"place", b"ok"), (404, b"", b"ok"), (404, b"place", b"")):
            with self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(insert, invalid)


if __name__ == "__main__":
    unittest.main()
