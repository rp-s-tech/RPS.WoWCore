"""Exercise the real group writer on SQLite, plus opt-in isolated InnoDB as in test_collection_write_mysql."""

import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest

if __package__:
    from . import test_collection_write_mysql as mysql
else:
    import test_collection_write_mysql as mysql


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game"
SETTINGS = ROOT / "src/server/scripts/Custom/NobleNext/WorldSettings"
COMMON = ROOT / "src/common/Utilities"


def function(path, signature):
    source = path.read_text(encoding="utf-8")
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def compile_probe(directory):
    for header, body in {
        "GridDefines.h": "struct CellCoord { int x,y; };",
        "ObjectGuid.h": "struct ObjectGuid { using LowType = uint64; };",
        "Position.h": "struct Position {};",
        "DatabaseEnvFwd.h": ("struct Recorder; using CharacterDatabaseTransaction = Recorder*;"
                             " using WorldDatabaseTransaction = Recorder*;"),
        "DatabaseEnv.h": r"""
            #include "DatabaseEnvFwd.h"
            #include "StringFormat.h"
            #include <iostream>
            struct Recorder {
                void Append(char const* sql) { std::cout << sql << ";\n"; }
                template<typename... Args>
                void PAppend(Trinity::FormatString<Args...> sql, Args&&... args) {
                    Append(Trinity::StringFormat(sql, std::forward<Args>(args)...).c_str());
                }
            };"""
    }.items():
        (directory / header).write_text("#pragma once\n" + body + "\n", encoding="utf-8")

    links = (GAME / "RolePlay/RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
    start = links.index("    void Guard(")
    code = [
        '#include "noble_next_gdecor_group_write.cpp"',
        '#include "StringFormat.cpp"',
        '#include <utf8.h>',
        function(COMMON / "Util.cpp", "size_t utf8length("),
        function(COMMON / "Util.cpp", "std::string Trinity::Impl::ByteArrayToHexStr("),
        function(GAME / "Entities/GameObject/GameObject.cpp", "bool QuaternionData::isUnit()"),
        'namespace RpsWorldDecor::Links {', links[start:links.index("\n    }", start)+6], '}',
        r"""
        int main(int argc, char** argv) {
            using namespace RoleplayCore::NobleNext;
            if (argc != 3) return 2;
            std::string op = argv[1];
            uint32 count = std::stoul(argv[2]);
            std::vector<uint64> ids;
            std::unordered_map<uint64, MemberRelativeTransform> relatives;
            for (uint32 i = 0; i < count; ++i) {
                ids.push_back(9000000000ULL+i);
                if (i) relatives[ids.back()] = { i * 0.125f, -0.003125f, 0.03125f, -0.75f, {0.5f,-0.5f,0.5f,0.5f} };
            }
            std::string world = op == "badworld" ? "world" + std::string(1, char(96)) : "world";
            std::string name = "O'Brien\\'; DROP TABLE scene; -- ";
            name.append("\xD0\x94\xD0\xBE\xD0\xBC");
            if (op == "longname") name.assign(101,'x');
            if (op == "badutf") name.push_back(char(0xff));
            if (op == "duplicate") ids.back() = ids.front();
            if (op == "zero") ids.front() = 0;
            if (op == "missing") relatives.erase(ids.back());
            if (op == "extra") relatives[ids.front()] = {};
            if (op == "badrot") relatives[ids.back()].RelativeRotation.w = 0;
            if (op == "badpos") relatives[ids.back()].OffsetX = NAN;
            if (op == "permute") std::reverse(ids.begin()+1,ids.end());
            Recorder tx;
            bool ok = op == "remove" || op == "permute" ?
                DecorGroup::AppendGroupRemove(&tx,world,ids) :
                DecorGroup::AppendGroupCreate(&tx,world,op=="noaccount" ? 0 : 5,name,ids,relatives);
            return ok ? 0 : 1;
        }"""
    ]
    (directory / "probe.cpp").write_text("\n".join(code), encoding="utf-8")
    includes = (directory, SETTINGS, GAME / "RolePlay", GAME / "Entities/GameObject",
                ROOT / "src/common", COMMON, ROOT / "src/common/Debugging", ROOT / "dep/fmt/include", ROOT / "dep/utf8cpp")
    if os.name == "nt":
        command = ["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                   *(f"/I{p}" for p in includes), "probe.cpp", "/Fe:probe.exe"]
    else:
        command = ["g++", "-std=c++20", "-DFMT_HEADER_ONLY", *(f"-I{p}" for p in includes),
                   "probe.cpp", "-o", "probe.exe"]
    subprocess.run(command, cwd=directory, check=True)
    return directory / "probe.exe"


@unittest.skipUnless(shutil.which("cl.exe" if os.name == "nt" else "g++"), "C++20 compiler required")
class GroupWriter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name))

    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.executescript("""
            ATTACH DATABASE ':memory:' AS world;
            CREATE TABLE rps_world_decor_guard(id PRIMARY KEY);
            CREATE TABLE rps_collection_spawn(decorId PRIMARY KEY, spawnId UNIQUE, goEntry);
            CREATE TABLE world.gameobject(guid PRIMARY KEY, id);
            CREATE TABLE world.gameobject_group_root(root_guid PRIMARY KEY, name, created_by);
            CREATE TABLE world.gameobject_group(member_guid PRIMARY KEY,root_guid,offset_x,offset_y,offset_z,
                offset_o,rotation0,rotation1,rotation2,rotation3);
            CREATE TABLE scene(revision);
            INSERT INTO scene VALUES(1);
        """)

    def perform(self, op, count=3, invalid=False, skip=None, fail_after=False):
        result = subprocess.run([self.probe, op, str(count)], text=True, stdout=subprocess.PIPE)
        self.assertEqual(result.returncode, int(invalid))
        with self.db:
            self.db.execute("UPDATE scene SET revision=revision+1")
            if op not in ("remove", "permute"):
                for i in range(count):
                    guid = 9000000000 + i
                    self.db.execute("INSERT INTO world.gameobject VALUES (?,?)", (guid, 500+i))
                    if i != skip:
                        self.db.execute("INSERT INTO rps_collection_spawn VALUES (?,?,?)", (i+1, guid, 500+i))
            for statement in result.stdout.splitlines():
                self.db.execute(statement.replace(" FOR UPDATE", "").replace("ROW_COUNT()", "changes()"))
            if fail_after:
                self.db.execute("INSERT INTO rps_world_decor_guard VALUES (1),(1)")
        return result.stdout

    def snapshot(self):
        return {name: list(self.db.execute("SELECT * FROM " + name))
                for name in ("scene", "world.gameobject", "rps_collection_spawn", "world.gameobject_group_root",
                             "world.gameobject_group", "rps_world_decor_guard")}

    def reject(self, *args, **kwargs):
        before = self.snapshot()
        with self.assertRaises(sqlite3.IntegrityError):
            self.perform(*args, **kwargs)
        self.assertEqual(before, self.snapshot())

    def test_roundtrip(self):
        sql = self.perform("create")
        self.assertNotIn("DROP TABLE", sql)
        root = self.db.execute("SELECT root_guid,CAST(name AS TEXT),created_by FROM world.gameobject_group_root").fetchone()
        self.assertEqual(root, (9000000000, "O'Brien\\'; DROP TABLE scene; -- Дом", 5))
        rows = self.snapshot()["world.gameobject_group"]
        self.assertEqual(len(rows), 2)
        for i, row in enumerate(rows, 1):
            self.assertEqual(row[:3], (9000000000 + i, 9000000000, 0.125*i))
            self.assertAlmostEqual(row[3], -0.003125)
            self.assertEqual(row[4:], (0.03125, -0.75, 0.5, -0.5, 0.5, 0.5))
        self.reject("remove", fail_after=True)
        self.assertIn("FOR UPDATE", self.perform("permute"))
        self.assertEqual(self.snapshot()["world.gameobject_group"], [])
        self.assertEqual(self.snapshot()["world.gameobject_group_root"], [])
        self.reject("remove")

    def test_chunk_boundary(self):
        sql = self.perform("create", 129)
        self.assertEqual(sql.count("gameobject_group ("), 4)
        self.assertEqual(len(self.snapshot()["world.gameobject_group"]), 128)
        self.perform("remove", 129)

    def test_invalid_input_poison_and_incomplete_spawn_set(self):
        for op in ("noaccount", "badworld", "duplicate", "zero", "missing", "extra", "badrot", "badpos",
                   "longname", "badutf"):
            with self.subTest(op=op):
                self.reject(op, invalid=True)
        for size in (0, 1, 130):
            self.reject("create", size, invalid=True)
            self.reject("remove", size, invalid=True)
        self.reject("create", skip=1)

    def test_membership_changed(self):
        self.perform("create")
        for mutation in (
                "DELETE FROM world.gameobject_group_root",
                "DELETE FROM world.gameobject_group WHERE member_guid=9000000001",
                "UPDATE world.gameobject_group SET member_guid=42 WHERE member_guid=9000000001",
                "UPDATE world.gameobject_group SET root_guid=42 WHERE member_guid=9000000002",
                "INSERT INTO world.gameobject_group(member_guid,root_guid) VALUES(42,9000000000)",
                "INSERT INTO world.gameobject_group(member_guid,root_guid) VALUES(9000000000,42)",
                "INSERT INTO world.gameobject_group(member_guid,root_guid) VALUES(42,9000000002)",
                "INSERT INTO world.gameobject_group_root(root_guid) VALUES(9000000001)"):
            with self.subTest(mutation=mutation):
                self.db.execute(mutation)
                self.db.commit()
                self.reject("remove")
                self.db.close()
                self.setUp()
                self.perform("create")


class GroupMigrations(mysql.IsolatedMySQL):
    def test_repeat_migrations_and_load_live_metadata_only(self):
        import re
        self.sql(mysql.housing_sql.read("characters"))
        source = (GAME / "RolePlay/RoleplayCollectionGroupMeta.cpp").read_text(encoding="utf-8")
        queries = ["".join(re.findall(r'"([^"]*)"', group)) + ";" for group in
                   re.findall(r'CharacterDatabase\.Query\(\s*((?:"[^"]*"\s*)+)', source)]
        self.assertEqual(len(queries), 2)
        self.assertEqual(self.sql(queries[0]), "6\t1")
        self.assertEqual(self.sql(queries[1]), "\t".join(["NULL"] * 6))
        self.sql("""
            INSERT INTO rps_world_decor VALUES
              (1,81,81,0,0,3,200,-10,5,7,0,0,0,1,1,1,1,0),
              (2,81,81,0,0,3,200,-11,6,8,0,0,0,1,1,1,1,1);
            INSERT INTO rps_collection_group_meta VALUES
              (1,81,200,2.5,1.25,'Маяк'),(2,81,200,3,1,''),(3,81,200,3,1,'');
        """)
        self.assertEqual(self.sql(queries[1]), "1\t81\t200\t2.5\t1.25\tМаяк")
        self.sql("CREATE TABLE command(name VARCHAR(100) PRIMARY KEY,help TEXT NOT NULL) ENGINE=InnoDB;")
        for _ in range(2):
            self.sql(mysql.housing_sql.read("world"))
        self.assertEqual(self.sql("""
            SELECT COUNT(*),SUM(BINARY a.help=BINARY b.help),
                SUM(a.name='gdecor bp' AND a.help LIKE '%.gdecor bp confirm %') FROM command a JOIN command b
            ON b.name=CONCAT('worlddecor',SUBSTRING(a.name,7)) WHERE a.name LIKE 'gdecor%';
        """), "25\t25\t1")


class InnoDBGroupWriter(mysql.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name))

    def test_group_lock_conflicts_and_full_size_roundtrip(self):
        world = ROOT / "sql/custom/world/2026_08_08_00_noblenext.sql"
        groups = world.read_text(encoding="utf-8").split("SET @rps_add_server_phase_id", 1)[0]
        self.sql("CREATE DATABASE world; USE world;\n" + groups)
        self.sql("CREATE TABLE world.gameobject(guid BIGINT UNSIGNED PRIMARY KEY,id INT UNSIGNED) ENGINE=InnoDB;")
        objects = ",".join(f"({9000000000+i},{500+i})" for i in range(129))
        spawn = (f"INSERT INTO world.gameobject VALUES {objects};"
                 "INSERT INTO rps_collection_spawn SELECT guid-8999999999,guid,id FROM world.gameobject;")
        create = subprocess.check_output([self.probe, "create", "129"], text=True)
        remove = subprocess.check_output([self.probe, "remove", "129"], text=True)
        self.sql("START TRANSACTION;" + spawn + create + "COMMIT;")
        self.assertEqual(self.sql("SELECT name FROM world.gameobject_group_root;"),
                         "O'Brien\\'; DROP TABLE scene; -- Дом")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM world.gameobject_group;"), "128")
        for mutation in ("DELETE FROM world.gameobject_group WHERE member_guid=9000000001;",
                         "INSERT INTO world.gameobject_group(member_guid,root_guid) VALUES (42,9000000000);",
                         "UPDATE world.gameobject_group SET member_guid=42 WHERE member_guid=9000000001;"):
            self.sql("START TRANSACTION;" + mutation + remove + "COMMIT;", conflict="PRIMARY")
            self.assertEqual(self.sql("SELECT COUNT(*) FROM world.gameobject_group;"), "128")
        self.sql("START TRANSACTION;" + remove + "COMMIT;")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM world.gameobject_group;"), "0")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM world.gameobject_group_root;"), "0")


if __name__ == "__main__":
    unittest.main()
