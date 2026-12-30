"""Exercise the offline import CLI and, with RPS_TEST_MYSQL_BIN, its full MySQL output."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import uuid

if __package__:
    from . import test_collection_write_mysql as mysql
    from .test_server_collection_import import planner, snapshot
else:
    import test_collection_write_mysql as mysql
    from test_server_collection_import import planner, snapshot


SCRIPT = mysql.ROOT / "contrib/server_collection/prepare_import.py"


def example():
    data = snapshot()
    data["go_stock"][0]["quantity"] = 2
    data["go_stock"].append(dict(bnet=42, entry=402, quantity=0, favorite=True))
    data["accounts"].append(43)
    data["characters"].append(dict(guid=99, bnet=43))
    data["decor"][0].update(owner_guid=99, dyes=[11, 0, 9])
    approvals = {
        "manifest_sha256": planner.plan_import(data)["manifest"]["sha256"],
        "positions": [
            dict(source_key="1:go_stock:42:400", author_guid=97, first_item_id=123, confirmed=True),
            dict(source_key="1:decor:21", author_guid=98, first_item_id=125, confirmed=True),
            dict(source_key="1:decor:22", author_guid=97, first_item_id=126, confirmed=True),
        ],
    }
    return data, approvals


def generate(data, approvals, auth="auth_test", roleplay="roleplay_test"):
    with tempfile.TemporaryDirectory() as work:
        source, position = Path(work) / "snapshot.json", Path(work) / "approvals.json"
        source.write_text(json.dumps(data), encoding="utf-8-sig")
        position.write_text(approvals if isinstance(approvals, str) else json.dumps(approvals), encoding="utf-8")
        return subprocess.run([sys.executable, "-B", SCRIPT, source, position, "--auth-schema", auth,
                               "--roleplay-schema", roleplay], capture_output=True, text=True, timeout=30)


def generate_pairs(pairs, confirmed=True):
    with tempfile.TemporaryDirectory() as work:
        review = Path(work) / "review.json"
        review.write_text(json.dumps(dict(confirmed=confirmed, pairs=pairs)), encoding="utf-8")
        return subprocess.run([sys.executable, "-B", SCRIPT.with_name("prepare_pairs.py"), review],
                              capture_output=True, text=True, timeout=30)


class PrepareImport(unittest.TestCase):
    def test_initial_pairs_need_one_reviewed_mapping_per_endpoint(self):
        pair = snapshot()["pairs"][0]
        for rows, confirmed in (([pair], False), ([], True), ([dict(pair, enabled=False)], True),
                                ([dict(pair, go_file=1)], True), ([dict(pair, inert=False)], True),
                                ([pair, dict(pair, version=4, go_entry=900)], True)):
            result = generate_pairs(rows, confirmed)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
        result = generate_pairs([pair, dict(pair, go_entry=900, decor_entry=800)])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotRegex(result.stdout, r"(?i)\bCOMMIT\b")

    def rejected(self, *args, **kwargs):
        run = generate(*args, **kwargs)
        self.assertEqual(run.returncode, 2, run.stderr)
        self.assertEqual(run.stdout, "")

    def test_prepare_offline_leaves_commit_to_reviewer(self):
        data, approvals = example()
        run = generate(data, approvals)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("START TRANSACTION", run.stdout)
        self.assertIn("ready_to_commit", run.stdout)
        self.assertNotRegex(run.stdout, r"(?im)^\s*(COMMIT|ROLLBACK)\s*;")
        self.assertIn("auth_test", run.stdout)
        self.assertIn("roleplay_test", run.stdout)

    def test_snapshot_and_full_manifest_must_still_match(self):
        data, approvals = example()
        self.rejected(data, dict(approvals, manifest_sha256="0" * 64))
        data["decor"][0]["revision"] += 1
        self.rejected(data, approvals)
        data, approvals = example()
        data["pairs"][0]["enabled"] = False
        self.rejected(data, approvals)
        self.rejected(*example(), auth="invalid.auth")
        self.rejected(*example(), roleplay="bad schema")

    def test_large_stack_stays_compact_and_cannot_reach_staff_ids(self):
        data, approvals = example()
        data["go_stock"][0]["quantity"] = 1_000_000
        approvals["manifest_sha256"] = planner.plan_import(data)["manifest"]["sha256"]
        row = approvals["positions"][0]
        row["first_item_id"] = (1 << 63) - 1_000_000
        run = generate(data, approvals)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertLess(len(run.stdout), 100_000)
        row["first_item_id"] += 1
        self.rejected(data, approvals)

    def test_approval_is_required_once_per_eligible_source(self):
        data, approvals = example()
        rows = approvals["positions"]
        invalid = [rows[:-1], rows + rows[:1]]
        for key in ("1:go_placed:21", "1:go_stock:42:402", "1:decor:23"):
            invalid.append(rows + [dict(rows[0], source_key=key, first_item_id=200)])
        for positions in invalid:
            with self.subTest(rows=positions):
                self.rejected(data, dict(approvals, positions=positions))
        self.rejected(data, json.dumps(approvals).replace("{", '{"positions":[],', 1))

    def test_strict_ids_ranges_author_and_confirmation(self):
        for change in (dict(confirmed=1), dict(confirmed=False), dict(first_item_id=0), dict(first_item_id=True),
                       dict(first_item_id=(1 << 63) - 1), dict(first_item_id=124), dict(author_guid=99),
                       dict(author_guid=0), dict(quantity=5)):
            with self.subTest(change=change):
                data, approvals = example()
                approvals["positions"][0].update(change)
                self.rejected(data, approvals)
        data, approvals = example()
        approvals["positions"][1]["author_guid"] = 99
        self.rejected(data, approvals)


class ImportMySQL(mysql.IsolatedMySQL):
    def setUp(self):
        super().setUp()
        auth = "auth_" + uuid.uuid4().hex
        self.rp = "rp_" + uuid.uuid4().hex
        self.auth = auth
        legacy = mysql.DDL.parent / "roleplay/2026_12_04_00_gameobject_collection.sql"
        self.sql(f"""
            CREATE DATABASE {auth};
            CREATE DATABASE {self.rp};
            CREATE TABLE characters(guid BIGINT PRIMARY KEY, account INT, deleteDate INT);
            CREATE TABLE {auth}.account(id INT PRIMARY KEY, battlenet_account INT);
            CREATE TABLE {auth}.battlenet_accounts(id INT PRIMARY KEY);
            INSERT INTO characters VALUES(97,7,NULL),(98,7,NULL),(99,8,NULL);
            INSERT INTO {auth}.account VALUES(7,42),(8,43);
            INSERT INTO {auth}.battlenet_accounts VALUES(42),(43);
            INSERT INTO rps_world_decor VALUES
                (21,98,99,0,42,3,401,-1.25,11.5,12,0,0,1,0,1.5,8,1,0),
                (22,97,97,0,42,3,401,0,0,0,0,0,0,1,1,9,2,1),
                (23,97,97,0,42,3,401,0,0,0,0,0,0,1,1,4,3,1);
            INSERT INTO rps_world_decor_dye VALUES(21,11,0,9),(22,0,91,23);
            USE {self.rp};
            {legacy.read_text(encoding="utf-8")}
            INSERT INTO gameobject_collection (bnet_account_id,entry,quantity,favorite) VALUES
                (42,400,2,1),(42,402,0,1);
            INSERT INTO gameobject_collection_spawn (guid,bnet_account_id,entry) VALUES(21,42,400);
        """)
        registry = generate_pairs(snapshot()["pairs"])
        self.assertEqual(registry.returncode, 0, registry.stderr)
        self.assertEqual(self.sql(registry.stdout + "COMMIT;"), "1")
        run = generate(*example(), auth=auth, roleplay=self.rp)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.script = run.stdout

    def apply(self, decision, expected):
        output = self.sql(self.script + """
            SELECT @rps_import_ok,(SELECT COUNT(*) FROM rps_collection_item),
                (SELECT COUNT(*) FROM rps_collection_placement);
        """ + decision + ";")
        self.assertEqual(output.splitlines()[-1], expected)

    def test_occupied_registry_rejects_even_a_disjoint_seed(self):
        pair = snapshot()["pairs"][0]
        registry = generate_pairs([dict(pair, go_entry=901, decor_entry=801),
                                   dict(pair, go_entry=902, decor_entry=802)])
        self.assertEqual(registry.returncode, 0, registry.stderr)
        self.assertEqual(self.sql(registry.stdout + "COMMIT;"), "0")
        self.assertEqual(self.sql("SELECT * FROM rps_collection_pair"), "3\t400\t401\t802\t1")

    def test_rollback_commit_and_replay_preserve_sources(self):
        originals = f"""
            SELECT * FROM {self.rp}.gameobject_collection ORDER BY entry;
            SELECT * FROM {self.rp}.gameobject_collection_spawn;
            SELECT * FROM rps_collection_pair;
            SELECT * FROM rps_world_decor ORDER BY id;
            SELECT * FROM rps_world_decor_dye ORDER BY id;
        """
        before = self.sql(originals)
        self.apply("ROLLBACK", "1\t4\t1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item"), "0")
        self.apply("COMMIT", "1\t4\t1")
        copies = """SELECT itemId,bnetAccountId,authorGuid,origin,form,goEntry,decorEntry,pairVersion,
                    dye0,dye1,dye2,state,sourceKey FROM rps_collection_item ORDER BY itemId"""
        self.assertEqual(self.sql(copies).splitlines(), [
            "123\t42\t97\t2\t1\t400\t401\t3\t0\t0\t0\t0\t1:go_stock:42:400:1",
            "124\t42\t97\t2\t1\t400\t401\t3\t0\t0\t0\t0\t1:go_stock:42:400:2",
            "125\t43\t98\t2\t1\t0\t401\t0\t11\t0\t9\t1\t1:decor:21:1",
            "126\t42\t97\t2\t1\t0\t401\t0\t0\t91\t23\t0\t1:decor:22:1",
        ])
        self.assertEqual(self.sql("SELECT itemId,placerGuid,scopeType,scopeId,unitId,generation,phaseId,layerMask,"
                                  "objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale "
                                  "FROM rps_collection_placement"),
                         "125\t99\t0\t0\t0\t0\t42\t3\t1\t21\t0\t-1.25\t11.5\t12\t0\t0\t1\t0\t1.5")
        self.sql("UPDATE rps_collection_item SET revision=2,dye1=88 WHERE itemId=126")
        changed = self.sql(copies)
        self.apply("ROLLBACK", "0\t4\t1")
        self.assertEqual(self.sql(copies), changed)
        self.assertEqual(self.sql(originals), before)

    def test_changed_sources_block_the_whole_batch(self):
        for change, restore in (
            ("INSERT INTO rps_collection_receipt (actorGuid,requestId,payload,result) VALUES(97,1,'p','ok')",
             "DELETE FROM rps_collection_receipt WHERE actorGuid=97 AND requestId=1"),
            ("UPDATE characters SET deleteDate=1 WHERE guid=97", "UPDATE characters SET deleteDate=NULL"),
            (f"UPDATE {self.auth}.account SET battlenet_account=42 WHERE id=8",
             f"UPDATE {self.auth}.account SET battlenet_account=43 WHERE id=8"),
            (f"UPDATE {self.rp}.gameobject_collection SET quantity=3 WHERE entry=400",
             f"UPDATE {self.rp}.gameobject_collection SET quantity=2 WHERE entry=400"),
            ("UPDATE rps_collection_pair SET enabled=0", "UPDATE rps_collection_pair SET enabled=1"),
            ("INSERT INTO rps_collection_pair VALUES(4,403,401,802,1)", "DELETE FROM rps_collection_pair WHERE version=4"),
            ("UPDATE rps_world_decor SET revision=10 WHERE id=21", "UPDATE rps_world_decor SET revision=8 WHERE id=21"),
            ("UPDATE rps_world_decor_dye SET dye1=5 WHERE id=22", "UPDATE rps_world_decor_dye SET dye1=91 WHERE id=22"),
            ("UPDATE rps_world_decor SET removed=0 WHERE id=23", "UPDATE rps_world_decor SET removed=1 WHERE id=23"),
        ):
            with self.subTest(change=change):
                self.sql(change)
                try:
                    self.apply("ROLLBACK", "0\t0\t0")
                finally:
                    self.sql(restore)
        self.apply("ROLLBACK", "1\t4\t1")

    def test_two_go_importers_serialize_before_their_first_snapshot(self):
        # No shared item IDs, source keys or placements can force a duplicate.
        # Hold the winner's transaction until InnoDB reports its waiting peer.
        self.sql(f"""
            DELETE FROM rps_world_decor_dye;
            DELETE FROM rps_world_decor;
            DELETE FROM {self.rp}.gameobject_collection_spawn;
            UPDATE {self.rp}.gameobject_collection SET quantity=12 WHERE entry=400;
            DELIMITER //
            CREATE PROCEDURE finish_import()
            BEGIN
                DECLARE polls INT DEFAULT 0;
                DECLARE peer_waiting BOOL DEFAULT FALSE;
                WHILE @rps_import_ok=1 AND NOT peer_waiting AND polls<250 DO
                    SELECT EXISTS (
                        SELECT 1 FROM performance_schema.data_lock_waits w
                        JOIN performance_schema.data_locks l ON l.ENGINE_LOCK_ID=w.BLOCKING_ENGINE_LOCK_ID
                        WHERE l.OBJECT_SCHEMA=DATABASE() AND l.OBJECT_NAME='characters'
                    ) INTO peer_waiting;
                    SET polls=polls+1;
                    IF NOT peer_waiting THEN DO SLEEP(0.02); END IF;
                END WHILE;
                SELECT @rps_import_ok,peer_waiting;
                IF @rps_import_ok=1 THEN COMMIT; ELSE ROLLBACK; END IF;
            END//
            DELIMITER ;
        """)
        scripts = []
        for server in (1, 2):
            data, approvals = example()
            data.update(server_id=server, decor=[], go_spawns=[], go_placed=[])
            data["go_stock"][0]["quantity"] = 12
            approvals["manifest_sha256"] = planner.plan_import(data)["manifest"]["sha256"]
            approvals["positions"] = [dict(approvals["positions"][0], first_item_id=server * 1000,
                                          source_key=f"{server}:go_stock:42:400")]
            run = generate(data, approvals, self.auth, self.rp)
            self.assertEqual(run.returncode, 0, run.stderr)
            scripts.append("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ;\n" +
                           run.stdout + "\nCALL finish_import();")
        with ThreadPoolExecutor(max_workers=2) as pool:
            results = [output.splitlines()[-1] for output in pool.map(self.sql, scripts)]
        self.assertCountEqual(results, ["1\t1", "0\t0"])
        winner = results.index("1\t1") + 1
        self.assertEqual(self.sql("SELECT itemId,sourceKey FROM rps_collection_item ORDER BY itemId").splitlines(),
                         [f"{winner * 1000 + n}\t{winner}:go_stock:42:400:{n + 1}" for n in range(12)])


if __name__ == "__main__":
    unittest.main()
