"""Opt-in World spawn CAS tests. Use the x64 VS shell and RPS_TEST_MYSQL_BIN
as in test_collection_write_mysql.py. No existing server or schema is used.
"""

import struct
import subprocess
import tempfile
import unittest
import uuid
from pathlib import Path

if __package__:
    from . import test_collection_write_mysql as mysql
else:
    import test_collection_write_mysql as mysql


SPAWN = 2**33 + 55
NONCE = 2**63 + 91


def spawn_schema():
    # Extract the real table, excluding the dump's DROP and session settings.
    with (mysql.ROOT / "sql/base/dev/world_database.sql").open(encoding="utf-8") as source:
        for line in source:
            if line.startswith("CREATE TABLE `gameobject` ("):
                ddl = [line]
                for line in source:
                    ddl.append(line)
                    if line.startswith(") ENGINE=") and line.rstrip().endswith(";"):
                        return "".join(ddl)
    raise ValueError("Missing gameobject definition in the World base schema")


def compile_probe(directory):
    # Keep the actual writer, its verification query and Trinity's formatter.
    # The recorder captures the statements in order without opening a DB pool.
    unit = (mysql.ROLEPLAY / "RoleplayCollectionGoWrite.cpp").read_text(encoding="utf-8")
    _, start, block = unit.partition("// BEGIN GO WRITE SQL")
    block, end, _ = block.partition("// END GO WRITE SQL")
    if not start or not end:
        raise ValueError("Missing GO writer SQL block")
    (directory / "DatabaseEnvFwd.h").write_text("""
        #pragma once
        struct Recorder;
        using WorldDatabaseTransaction = Recorder*;
        using CharacterDatabaseTransaction = Recorder*;
    """, encoding="utf-8")
    source = r"""
        #include "RoleplayWorldDecorStore.h"
        #include "StringFormat.h"
        #include "StringFormat.cpp"
        #include <iostream>
        #include <string>
        #include <string_view>
        struct Recorder {
            void Append(char const* sql) { std::cout << sql << ";\n"; }
            template<typename... Args>
            void PAppend(Trinity::FormatString<Args...> sql, Args&&... args) {
                Append(Trinity::StringFormat(sql, std::forward<Args>(args)...).c_str());
            }
        };
        namespace {
    """ + block + r"""
        }
        int main(int, char** argv) {
            std::string op = argv[1];
            if (op == "schema") {
                std::cout << Schema << ";\n";
                return 0;
            }
            Record from;
            from.Id = std::stoull(argv[2]);
            from.Entry = 40;
            from.Owner = 202;
            from.Map = 0;
            from.Phase = 42;
            from.Layers = 3;
            from.X = -1.23456789f;
            from.Y = 11.5f;
            from.Z = 12.25f;
            float oldSize = std::stof(argv[4]);
            from.Scale = oldSize < 0 ? 1.25f : oldSize;
            Record to = from;
            float orientation = 0;
            if (op != "resize") {
                to.X = 9.87654321f;
                to.Y = -25.5f;
                to.Z = 2.75f;
                to.RotZ = 0.6f;
                to.RotW = 0.8f;
                orientation = 1.28700222f;
            }
            if (op != "move")
                to.Scale = 2.5f;
            Edit edit{from.Id, from.Entry, std::stoull(argv[3]), from, to, 0, orientation, oldSize};
            Recorder tx;
            Append(&tx, edit);
            std::cout << "-- VERIFY\n" << Verification(edit) << ";\n";
        }
    """
    (directory / "probe.cpp").write_text(source, encoding="utf-8")
    includes = (directory, mysql.ROLEPLAY, mysql.ROOT / "src/common", mysql.ROOT / "src/common/Utilities",
                mysql.ROOT / "dep/fmt/include")
    subprocess.run(["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                    *(f"/I{path}" for path in includes), "probe.cpp"], cwd=directory, check=True)
    return directory / "probe.exe"


def as_float(value):
    return struct.unpack("f", struct.pack("f", value))[0]


class GoWrite(mysql.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name))
        super().setUpClass()

    def setUp(self):
        # A separate World schema ensures the writer cannot accidentally rely
        # on the Characters guard, receipt or collection inventory.
        database = "world_" + uuid.uuid4().hex
        self.use = ""
        self.sql(f"CREATE DATABASE {database};")
        self.use = f"USE {database};\n"
        self.sql(spawn_schema())
        # The base dump lacks this custom table. Mirror the fields read by
        # ObjectMgr::LoadGameObjects and written by WORLD_REP_GAMEOBJECT_EXTRA_DATA.
        self.sql("""
            CREATE TABLE gameobject_extra_data (
                guid BIGINT UNSIGNED NOT NULL PRIMARY KEY,
                size FLOAT NOT NULL DEFAULT -1,
                visibility FLOAT NOT NULL DEFAULT 150
            ) ENGINE=InnoDB;
        """)
        self.sql(mysql.housing_sql.read("world", "collection_go_write"))
        self.sql(f"""
            INSERT INTO gameobject (guid,id,map,position_x,position_y,position_z,rotation3,
                                    phaseUseFlags,PhaseId,spawntimesecs,animprogress,state,StringId)
            VALUES ({SPAWN},40,0,-1.23456789,11.5,12.25,1,1,42,90,17,1,'original'),
                   (55,40,0,-1.23456789,11.5,12.25,1,1,42,90,17,1,'other');
        """)

    def edit(self, op="both", old_size=-1, nonce=NONCE):
        output = subprocess.check_output([self.probe, op, str(SPAWN), str(nonce), str(old_size)], text=True)
        statements, marker, verify = output.partition("-- VERIFY\n")
        self.assertTrue(marker and statements and verify)
        return statements, verify

    def commit(self, statements, conflict=None):
        snapshot = """
            SELECT * FROM gameobject ORDER BY guid;
            SELECT * FROM gameobject_extra_data ORDER BY guid;
            SELECT * FROM rps_collection_go_guard;
            SELECT nonce,spawnId,goEntry,mapId,actorGuid,HEX(payload),createdAt
              FROM rps_collection_go_receipt ORDER BY nonce;
        """
        if conflict:
            before = self.sql(snapshot)
        self.sql("START TRANSACTION;\n" + statements + "\nCOMMIT;", conflict)
        if conflict:
            self.assertEqual(self.sql(snapshot), before)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_go_guard"), "0")

    def test_schema_requires_guard_primary_key_and_verification_has_distinct_columns(self):
        schema = subprocess.check_output([self.probe, "schema"], text=True)
        self.assertEqual(self.sql(schema), "22")
        # QueryResult indexes the aliases and asserts on a duplicate. With
        # resize only, the two pose expressions differ at their very end.
        _, verify = self.edit("resize")
        result = subprocess.run([*self.client, "--column-names"], input=self.use + verify,
                                check=True, **self.options)
        self.assertEqual(result.stdout.splitlines()[0], "seen\treceiptMatch\tnewPose\toldPose")
        self.sql("ALTER TABLE rps_collection_go_guard DROP PRIMARY KEY")
        self.assertEqual(self.sql(schema), "0")

    def test_move_and_resize_keep_identity_metadata_and_visibility(self):
        self.sql(f"INSERT INTO gameobject_extra_data VALUES ({SPAWN},1.75,321)")
        statements, verify = self.edit(old_size=1.75)
        self.assertEqual(self.sql(verify), "0\t0\t0\t1")
        self.commit(statements)
        self.assertEqual(self.sql(verify), "1\t1\t1\t0")
        self.assertEqual(self.sql("SELECT id,map,phaseUseFlags,PhaseId,spawntimesecs,animprogress,state,StringId "
                                  f"FROM gameobject WHERE guid={SPAWN}"), "40\t0\t1\t42\t90\t17\t1\toriginal")
        pose = self.sql(f"""
            SELECT CAST(position_x AS DOUBLE),position_y,position_z,CAST(orientation AS DOUBLE),
                   rotation0,rotation1,CAST(rotation2 AS DOUBLE),CAST(rotation3 AS DOUBLE)
              FROM gameobject WHERE guid={SPAWN}
        """)
        expected = (9.87654321, -25.5, 2.75, 1.28700222, 0, 0, 0.6, 0.8)
        self.assertEqual(list(map(float, pose.split())), list(map(as_float, expected)))
        self.assertEqual(self.sql("SELECT * FROM gameobject_extra_data"), f"{SPAWN}\t2.5\t321")
        self.assertEqual(self.sql("SELECT position_y,StringId FROM gameobject WHERE guid=55"), "11.5\tother")
        self.assertEqual(self.sql("SELECT nonce,spawnId,goEntry,mapId,actorGuid FROM rps_collection_go_receipt"),
                         f"{NONCE}\t{SPAWN}\t40\t0\t202")
        # An unrelated edit after commit is not evidence that the first write failed.
        self.sql(f"UPDATE gameobject SET position_y=99 WHERE guid={SPAWN}")
        self.assertEqual(self.sql(verify), "1\t1\t0\t0")

    def test_scale_only_creates_missing_extra_and_keeps_pose(self):
        statements, verify = self.edit("resize")
        self.assertEqual(self.sql(verify), "0\t0\t0\t1")
        self.commit(statements)
        self.assertEqual(self.sql(verify), "1\t1\t1\t0")
        self.assertEqual(self.sql("SELECT * FROM gameobject_extra_data"), f"{SPAWN}\t2.5\t150")

    def test_move_does_not_materialize_default_size(self):
        statements, verify = self.edit("move")
        self.commit(statements)
        self.assertEqual(self.sql(verify), "1\t1\t1\t0")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM gameobject_extra_data"), "0")

    def test_default_size_with_existing_visibility_is_not_replaced(self):
        self.sql(f"INSERT INTO gameobject_extra_data VALUES ({SPAWN},-1,321)")
        statements, verify = self.edit("resize")
        self.commit(statements)
        self.assertEqual(self.sql(verify), "1\t1\t1\t0")
        self.assertEqual(self.sql("SELECT * FROM gameobject_extra_data"), f"{SPAWN}\t2.5\t321")

    def test_stale_spawn_identity_or_pose_aborts_every_write(self):
        statements, verify = self.edit()
        for column, changed, original in (
            ("id", 41, 40), ("map", 1, 0), ("position_x", -1.23456, -1.23456789),
            ("orientation", 1, 0), ("rotation0", 0.5, 0), ("rotation3", 0.75, 1),
        ):
            with self.subTest(column=column):
                self.sql(f"UPDATE gameobject SET {column}={changed} WHERE guid={SPAWN}")
                self.assertEqual(self.sql(verify), "0\t0\t0\t0")
                self.commit(statements, "rps_collection_go_guard")
                self.sql(f"UPDATE gameobject SET {column}={original} WHERE guid={SPAWN}")
        self.sql(f"DELETE FROM gameobject WHERE guid={SPAWN}")
        self.assertEqual(self.sql(verify), "0\t0\t0\t0")
        self.commit(statements, "rps_collection_go_guard")

    def test_stale_size_blocks_movement_and_scaling(self):
        self.sql(f"INSERT INTO gameobject_extra_data VALUES ({SPAWN},1.75,321)")
        for op in ("move", "resize", "both"):
            with self.subTest(op=op):
                statements, verify = self.edit(op)
                self.assertEqual(self.sql(verify), "0\t0\t0\t0")
                self.commit(statements, "rps_collection_go_guard")

    def test_failed_size_update_rolls_back_receipt_pose_and_inserted_extra(self):
        # Simulate the last UPDATE changing no rows, after the receipt, world
        # pose and default override have all been written in this transaction.
        self.sql("CREATE TRIGGER keep_size BEFORE UPDATE ON gameobject_extra_data "
                 "FOR EACH ROW SET NEW.size=OLD.size;")
        statements, verify = self.edit()
        self.commit(statements, "rps_collection_go_guard")
        self.assertEqual(self.sql(verify), "0\t0\t0\t1")

    def test_receipt_collision_cannot_acknowledge_different_payload(self):
        move, verify_move = self.edit("move")
        self.commit(move)
        self.assertEqual(self.sql(verify_move), "1\t1\t1\t0")
        self.sql("UPDATE gameobject SET position_x=-1.23456789,position_y=11.5,position_z=12.25,"
                 f"orientation=0,rotation2=0,rotation3=1 WHERE guid={SPAWN}")
        other, verify_other = self.edit("both")
        self.assertEqual(self.sql(verify_other), "1\t0\t0\t1")
        self.commit(other, "rps_collection_go_receipt")
        self.assertEqual(self.sql(verify_move), "1\t1\t0\t1")


if __name__ == "__main__":
    unittest.main()
