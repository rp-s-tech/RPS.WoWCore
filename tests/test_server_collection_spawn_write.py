"""Run the actual bridge writer offline. Only the transaction sink is mocked."""

import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
ROLEPLAY = ROOT / "src/server/game/RolePlay"


def compile_probe(directory):
    (directory / "DatabaseEnvFwd.h").write_text(
        "#pragma once\nstruct Recorder;\nusing CharacterDatabaseTransaction = Recorder*;\n")
    (directory / "DatabaseEnv.h").write_text(r"""
        #pragma once
        #include "DatabaseEnvFwd.h"
        #include "StringFormat.h"
        #include <iostream>
        struct Recorder {
            void Append(char const* sql) { std::cout << sql << ";\n"; }
            template<typename... Args>
            void PAppend(Trinity::FormatString<Args...> sql, Args&&... args) {
                Append(Trinity::StringFormat(sql, std::forward<Args>(args)...).c_str());
            }
        };
    """)
    links = (ROLEPLAY / "RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
    start = links.index("    void Guard(")
    (directory / "probe.cpp").write_text(r"""
        #include "RoleplayCollectionSpawnWrite.cpp"
        #include "StringFormat.cpp"
        namespace RpsWorldDecor::Links {
    """ + links[start:links.index("\n    }", start)+6] + r"""
        }
        int main(int argc, char** argv) {
            if (argc != 9) return 1;
            std::string op = argv[1];
            auto guid = std::stoull(argv[4]);
            auto entry = std::stoul(argv[6]);
            RpsWorldDecor::Store::Record row;
            row.Id = std::stoull(argv[5]); row.Owner = 81; row.BnetAccountId = 1;
            row.Map = 0; row.Phase = std::stoull(argv[7]); row.Layers = std::stoul(argv[8]);
            row.Entry = 28579; row.X = -8429.125f; row.Y = 387.25f; row.Z = 135.5f;
            row.Scale = op == "default" ? 1.f : 1.25f;
            Recorder tx;
            if (op == "export")
                RpsCollection::Spawn::AppendExport(&tx, argv[2], argv[3], guid, entry, row, 0);
            else if (op == "import" || op == "take" || op == "default")
                RpsCollection::Spawn::AppendImport(&tx, argv[2], argv[3], guid, entry, row, 0,
                    op == "default" ? -1.f : row.Scale, op == "import");
            else return 1;
        }
    """, encoding="utf-8")
    includes = (directory, ROLEPLAY, ROOT / "src/common", ROOT / "src/common/Utilities", ROOT / "dep/fmt/include")
    if os.name == "nt":
        command = ["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                   *(f"/I{p}" for p in includes), "probe.cpp", "/Fe:probe.exe"]
    else:
        command = ["g++", "-std=c++20", "-DFMT_HEADER_ONLY", *(f"-I{p}" for p in includes),
                   "probe.cpp", "-o", "probe.exe"]
    subprocess.run(command, cwd=directory, check=True)
    return directory / "probe.exe"


@unittest.skipUnless(shutil.which("cl.exe" if os.name == "nt" else "g++"), "C++20 compiler required")
class SpawnWriter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name))

    def setUp(self):
        self.open_fixture()

    def open_fixture(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.create_function("FIND_IN_SET", 2, lambda x, y: int(str(x) in y.split(",")))
        self.db.executescript("""
            ATTACH DATABASE ':memory:' AS world;
            ATTACH DATABASE ':memory:' AS rp;
            CREATE TABLE rps_world_decor_guard(id PRIMARY KEY);
            CREATE TABLE rps_collection_spawn(decorId PRIMARY KEY, spawnId UNIQUE, goEntry);
            CREATE TABLE respawn(type,spawnId,mapId,instanceId);
            CREATE TABLE world.gameobject(guid PRIMARY KEY,id,map,spawnDifficulties,phaseUseFlags,PhaseId,PhaseGroup,
                terrainSwapMap,position_x,position_y,position_z,orientation,rotation0,rotation1,rotation2,rotation3,
                spawntimesecs,animprogress,state,ScriptName,StringId);
            CREATE TABLE world.gameobject_extra_data(guid PRIMARY KEY,size,visibility);
            CREATE TABLE world.gameobject_addon(guid);
            CREATE TABLE world.gameobject_overrides(spawnId);
            CREATE TABLE world.game_event_gameobject(guid);
            CREATE TABLE world.linked_respawn(guid,linkedGuid,linkType);
            CREATE TABLE world.spawn_group(spawnId,spawnType);
            CREATE TABLE world.pool_members(spawnId,type);
            CREATE TABLE world.gameobject_teleport(guid);
            CREATE TABLE world.gameobject_group(root_guid,member_guid);
            CREATE TABLE world.gameobject_group_root(root_guid);
            CREATE TABLE world.gameobject_blueprint_spawn(root_guid,spawn_ids,state);
            CREATE TABLE rp.gameobject_extra(guid PRIMARY KEY,id_creator_player,id_creator_bnet);
            CREATE TABLE rp.rp_phase_spawn(phase_id,spawn_type,spawn_id,map_id);
            CREATE TABLE rp.rp_phase_layer(phase_id,subject_type,subject_id,layer_mask);
            CREATE TABLE rp.gameobject_collection_spawn(guid);
            CREATE TABLE rp.gameobject_note(guid);
            CREATE TABLE scene(revision);
            INSERT INTO scene VALUES(1);
        """)

    def perform(self, op, phase=0, layers=3, obj=18938, world="world"):
        sql = subprocess.check_output(
            [self.probe, op, world, "rp", "50004903", str(obj), "9062234", str(phase), str(layers)], text=True)
        with self.db:
            self.db.execute("UPDATE scene SET revision=revision+1")
            for cmd in sql.splitlines():
                self.db.execute(cmd.replace(" FOR UPDATE", "").replace("ROW_COUNT()", "changes()"))

    def snapshot(self):
        return {name: list(self.db.execute("SELECT * FROM " + name))
                for name in ("scene", "world.gameobject", "world.gameobject_extra_data", "rp.gameobject_extra",
                             "rp.rp_phase_spawn", "rp.rp_phase_layer", "rps_collection_spawn")}

    def reject(self, *args, **kw):
        before = self.snapshot()
        with self.assertRaises(sqlite3.IntegrityError):
            self.perform(*args, **kw)
        self.assertEqual(self.snapshot(), before)

    def test_round_trip(self):
        for phase, mask in [(0, 1), (0, 3), (77, 1), (77, 2**31 | 1)]:
            self.perform("export", phase, mask)
            rows = self.snapshot()
            self.assertEqual(rows["rps_collection_spawn"], [(18938, 50004903, 9062234)])
            self.assertEqual(rows["world.gameobject_extra_data"], [(50004903, 1.25, 150)])
            self.assertEqual(rows["rp.gameobject_extra"], [(50004903, 81, 1)])
            self.assertEqual(rows["rp.rp_phase_spawn"], [(phase, "gameobject", 50004903, 0)] if phase else [])
            self.assertEqual(rows["rp.rp_phase_layer"], [(phase, 2, 50004903, mask)] if mask != 1 else [])
            self.reject("export", phase, mask)
            self.reject("take", phase, mask)
            self.reject("import", phase, mask, obj=18939)
            self.perform("import", phase, mask)
            self.assertFalse(any(rows for name, rows in self.snapshot().items() if name != "scene"))
            self.reject("import", phase, mask)

    def test_plain_spawn(self):
        self.perform("export")
        with self.db:
            self.db.execute("DELETE FROM rps_collection_spawn")
            self.db.execute("UPDATE world.gameobject_extra_data SET size=-1,visibility=533.333")
        self.reject("import")
        self.perform("default")
        self.assertFalse(self.snapshot()["world.gameobject"])
        self.reject("default")

    def test_older_spawn_without_size_override(self):
        self.perform("export")
        with self.db:
            self.db.execute("DELETE FROM rps_collection_spawn")
            self.db.execute("DELETE FROM world.gameobject_extra_data")
        self.reject("take")
        self.perform("default")
        self.assertFalse(self.snapshot()["world.gameobject"])

    def test_ownership_pose_links_and_phase_are_guarded(self):
        for update in ("UPDATE rp.gameobject_extra SET id_creator_player=4",
                       "UPDATE rp.gameobject_extra SET id_creator_bnet=5",
                       "UPDATE world.gameobject SET orientation=0.1",
                       "UPDATE world.gameobject SET position_y=0",
                       "UPDATE world.gameobject_extra_data SET size=1.5",
                       "UPDATE world.gameobject SET ScriptName='portal'",
                       "INSERT INTO rp.gameobject_note VALUES(50004903)",
                       "INSERT INTO rp.gameobject_collection_spawn VALUES(50004903)",
                       "INSERT INTO world.gameobject_teleport VALUES(50004903)",
                       "INSERT INTO world.gameobject_group VALUES(50004903,123)",
                       "INSERT INTO world.gameobject_blueprint_spawn VALUES(12,'12,50004903','pending')",
                       "INSERT INTO world.linked_respawn VALUES(77,50004903,1)",
                       "INSERT INTO respawn VALUES(1,50004903,0,0)",
                       "UPDATE rp.rp_phase_layer SET layer_mask=1",
                       "INSERT INTO rp.rp_phase_layer VALUES(99,2,50004903,3)"):
            with self.subTest(update=update):
                self.perform("export")
                self.db.execute(update)
                self.db.commit()
                self.reject("import")
                self.db.close()
                self.open_fixture()

    def test_no_partial_insert_on_orphaned_dependency(self):
        with self.db:
            self.db.execute("INSERT INTO rp.gameobject_note VALUES(50004903)")
        self.reject("export")
        self.reject("export", world="world@bad")


if __name__ == "__main__":
    unittest.main()
