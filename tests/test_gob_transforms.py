"""Offline GobGroup/GobBlueprint tests. Linux/WSL, Python 3, GCC 13+ and zlib.

    python3 -B tests/test_gob_transforms.py -v

Compile the workspace's actual pose code and bundled G3D, without a worldserver
or map data. Only the database writer, config and grid services are stand-ins.
"""

import os
import re
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game"
CUSTOM = ROOT / "src/server/scripts/Custom/NobleNext"
GROUP = CUSTOM / "GobGroup/noble_next_gobgroup"
BLUEPRINT = CUSTOM / "GobBlueprint/noble_next_gobblueprint_mgr"
G3D = ROOT / "dep/g3dlite"
SQL = ROOT / "sql/custom/roleplay"


def section(path, start, end):
    source = Path(path).read_text(encoding="utf-8")
    offset = source.index(start)
    return source[offset:source.index(end, offset)]


def compile_probe(directory, checks="gob_transform_checks.inc"):
    # Keep production implementations, including G3D composition order. The
    # script library isn't linked into the normal game-only Catch2 target.
    code = [
        '#include "Position.h"\n#include "QuaternionData.h"',
        '#include <G3D/Matrix3.h>\n#include <G3D/Quat.h>\n#include <G3D/Vector3.h>',
        '#include <cassert>\n#include <format>\n#include <iostream>\n#include <sstream>',
        '#include <unordered_map>\n#include <vector>',
        section(GAME / "Entities/Object/Position.cpp", "float Position::NormalizeOrientation(", "\n}") + "\n}",
        section(GAME / "Entities/GameObject/GameObject.cpp", "bool QuaternionData::isUnit()", "\n}") + "\n}",
        """
        struct ObjectGuid { using LowType = uint64; };
        struct CellCoord { int x,y; };
        namespace Trinity {
            CellCoord ComputeCellCoord(float,float) { return {}; }
            template<typename... Args>
            std::string StringFormat(std::format_string<Args...> fmt, Args&&... args) {
                return std::format(fmt, std::forward<Args>(args)...);
            }
        }
        struct MapManager { static bool IsValidMapCoord(uint32, Position const&) { return true; } };
        namespace RoleplayCore::NobleNext {
        """,
        section(f"{GROUP}_transform.h", "static constexpr uint32 GOBGROUP_MAX_MEMBERS", "void AppendTransformUpdateChunks"),
        "} }",
        section(f"{GROUP}_transform.cpp", "namespace RoleplayCore::NobleNext", "    Version CurrentVersion()"),
        section(f"{GROUP}_transform.cpp", "    QuaternionData Unitize(", "    void AppendTransformUpdateChunks"),
        "}",
        section(BLUEPRINT.with_suffix(".h"), "    enum class GobBlueprintPartType", "    struct GobBlueprintListItem"),
        section(BLUEPRINT.with_suffix(".cpp"), "    Position MemberWorldPos(", "    struct SynthPose"),
        "bool spawnCountAllowed(GobBlueprintRecord const& bp) { std::string error;",
        section(BLUEPRINT.with_suffix(".cpp"), "if (bp.PhysicalMemberCount() < 1)", "if (player->GetActivePropertyId())"),
        "return true; }",
        "void scale(MemberRelativeTransform& scaled, float factor) {",
        section(f"{GROUP}_mgr.cpp", "scaled.OffsetX *= factor;", "if (!GobGroupTransform::IsFinite(Position(scaled."),
        "}",
        """
        struct GobBlueprintMgr { static bool HierarchyEnabled() { return true; } };
        struct Recorder {
            Recorder* BeginTransaction() { return this; }
            void RequireSession() {}
            void Append(char const* sql) { std::cout << sql << '\\n'; }
            template<typename... Args>
            void PAppend(std::format_string<Args...> fmt, Args&&... args) {
                Append(std::format(fmt, std::forward<Args>(args)...).c_str());
            }
        } RoleplayDatabase;
        using RoleplayDatabaseTransaction = Recorder*;
        """,
        "namespace GobGroupTransform { using WorldDatabaseTransaction = Recorder*;",
        section(f"{GROUP}_transform.cpp", "    void AppendRelativeUpsertChunks(", "\n    }\n}") + "} }",
        section(BLUEPRINT.with_suffix(".cpp"), "    char const* PartTypeToSql(", "    GobBlueprintPartType PartTypeFromSql("),
        section(BLUEPRINT.with_suffix(".cpp"), "    bool ValidSize(", "\n    }") + "}",
        section(f"{GROUP}_mgr.h", "    struct GobGroupRelativeMember", "    class GobGroupMgr"),
        """
        struct GameObjectData { float size; };
        struct ObjectStore {
            std::unordered_map<uint64, GameObjectData> rows;
            GameObjectData const* GetGameObjectData(uint64 id) const { return &rows.at(id); }
        } objects;
        auto* sObjectMgr = &objects;
        """,
        section(BLUEPRINT.with_suffix(".cpp"), "    RoleplayDatabaseTransaction BeginEdit(",
                "    GobBlueprintMember ReadMember("),
        """void replace(GobBlueprintRecord const& existing, std::vector<GobBlueprintMember> const& members) {
            struct { uint64 RootGuid = 10000000001; } snap;
            auto HierarchyEnabled = GobBlueprintMgr::HierarchyEnabled;
        """,
        section(BLUEPRINT.with_suffix(".cpp"), "RoleplayDatabaseTransaction trans = BeginEdit(existing);",
                "return SubmitTemplateWrite(player, existing, trans, \"update\""),
        "} }",
        f'#include "{checks}"',
    ]
    source = directory / "probe.cpp"
    source.write_text("\n".join(code), encoding="utf-8")
    executable = directory / "probe"
    includes = (ROOT / "src/common", ROOT / "src/common/Utilities", GAME / "Entities/Object",
                GAME / "Entities/GameObject", GAME / "RolePlay", ROOT / "src/server/database/Database",
                G3D / "include", ROOT / "tests")
    library = os.environ.get("G3D_LIB")
    dependencies = [library] if library else [G3D / "source" / (name + ".cpp")
                                             for name in ("Quat", "Matrix3", "Vector3", "g3dmath")]
    subprocess.run([os.environ.get("CXX", "g++"), "-std=c++20", "-ffunction-sections", "-fdata-sections",
                    "-Wl,--gc-sections", "-DNO_BUFFERPOOL", *(f"-I{path}" for path in includes),
                    source, *dependencies, "-lz", "-o", executable], check=True)
    return executable


def migrate(db):
    """Translate only ALTER syntax. Retain the actual defaults, checks and key columns."""
    ddl = (SQL / "2026_12_26_20_gobblueprint_hierarchy.sql").read_text(encoding="utf-8-sig")
    for table, commands in re.findall(r"'ALTER TABLE (\w+)\s+(.*?)'", ddl, re.S):
        # SQLite adds one column at a time. Attach each CHECK to its own
        # column, and use a virtual generated column on the populated table.
        commands = re.split(r",\s+(?=ADD |DROP )", commands)
        checks = {}
        for command in commands:
            if command.startswith("ADD CONSTRAINT"):
                check = command[command.index("CHECK"):]
                checks[re.search(r"CHECK \((\w+)", check)[1]] = check
        for command in commands:
            if command.startswith("ADD COLUMN"):
                command = re.sub(r"CHARACTER SET \w+ COLLATE \w+", "", command).replace("STORED", "VIRTUAL")
                db.execute(f"ALTER TABLE {table} {command} " + checks.get(command.split()[2], ""))
            elif command.startswith("DROP INDEX"):
                db.execute(command)
            elif command.startswith("ADD UNIQUE KEY"):
                index = command.split()[3]
                db.execute(f"CREATE UNIQUE INDEX {index} ON {table} " + command[command.index("("):])


@unittest.skipUnless(sys.platform.startswith("linux"), "Run the C++ probe on Linux or WSL")
class GobTransforms(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as working:
            probe = compile_probe(Path(working))
            cls.commands = subprocess.check_output([probe], text=True).splitlines()
            cls.scene = subprocess.check_output([probe, "scene"], text=True).splitlines()
            cls.near = subprocess.check_output([probe, "near"], text=True).splitlines()

    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.create_function("IF", 3, lambda condition, yes, no: yes if condition else no, deterministic=True)
        self.db.executescript("""
            PRAGMA foreign_keys=ON;
            CREATE TABLE gameobject_blueprint(id INTEGER PRIMARY KEY, owner_account_id INT DEFAULT 11,
                name TEXT DEFAULT 'bridge', deleted INT DEFAULT 0, updated_at TEXT);
            CREATE UNIQUE INDEX uniq_gbp_owner_name ON gameobject_blueprint(owner_account_id, name);
            CREATE TABLE gameobject_blueprint_part(id INTEGER PRIMARY KEY AUTOINCREMENT, blueprint_id INT
                REFERENCES gameobject_blueprint, part_type TEXT, label TEXT, source_root_guid INT);
            CREATE TABLE gameobject_blueprint_member(blueprint_id INT REFERENCES gameobject_blueprint,
                part_id INT REFERENCES gameobject_blueprint_part, sort_order INT, is_root INT, entry INT,
                offset_x REAL, offset_y REAL, offset_z REAL, offset_o REAL, rotation0 REAL, rotation1 REAL,
                rotation2 REAL, rotation3 REAL, UNIQUE(blueprint_id,sort_order));
            INSERT INTO gameobject_blueprint(id) VALUES(7);
            INSERT INTO gameobject_blueprint_part VALUES(4,7,'base','original',8);
            INSERT INTO gameobject_blueprint_member(blueprint_id,part_id,sort_order,is_root,entry)
                VALUES(7,4,0,1,100);
        """)
        migrate(self.db)

    def replace(self, commands=None):
        # Map MySQL connection variables to SQLite bindings on this connection.
        variables = {}
        with self.db:
            for sql in self.commands if commands is None else commands:
                assign = re.fullmatch(r"SET @(\w+) = (\d+|LAST_INSERT_ID\(\))", sql)
                if assign:
                    value = assign[2].replace("LAST_INSERT_ID()", "last_insert_rowid()")
                    variables[assign[1]] = self.db.execute("SELECT " + value).fetchone()[0]
                else:
                    self.db.execute(sql, variables)

    def snapshot(self):
        return [self.db.execute("SELECT * FROM gameobject_blueprint" + suffix + " ORDER BY rowid").fetchall()
                for suffix in ("", "_part", "_member")]

    def test_migration_retains_legacy_and_releases_deleted_names(self):
        header, _, members = self.snapshot()
        self.assertEqual(header[0][-3:], (1, 1, "bridge"))
        self.assertEqual(members[0][-1], -1)
        with self.assertRaises(sqlite3.IntegrityError):
            self.db.execute("INSERT INTO gameobject_blueprint(id) VALUES(8)")
        self.db.execute("UPDATE gameobject_blueprint SET deleted=1 WHERE id=7")
        self.db.execute("INSERT INTO gameobject_blueprint(id) VALUES(8)")
        self.assertEqual(self.db.execute("SELECT id,name,active_name FROM gameobject_blueprint ORDER BY id").fetchall(),
                         [(7, "bridge", None), (8, "bridge", "bridge")])

    def test_migration_rejects_bad_version_and_size(self):
        for sql in ("UPDATE gameobject_blueprint SET transform_version=3",
                    "UPDATE gameobject_blueprint_member SET size_override=0",
                    "UPDATE gameobject_blueprint_member SET size_override=-2"):
            with self.subTest(sql=sql), self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(sql)

    def test_near_conflict_in_second_batch_preserves_membership(self):
        self.assertEqual(len(self.near), 2)
        self.db.executescript("""
            CREATE TABLE gameobject_group(member_guid INTEGER PRIMARY KEY, root_guid INTEGER,
                offset_x REAL, offset_y REAL, offset_z REAL, offset_o REAL, rotation0 REAL,
                rotation1 REAL, rotation2 REAL, rotation3 REAL);
            INSERT INTO gameobject_group(member_guid,root_guid) VALUES (33, 99);
        """)
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            for statement in self.near:
                self.db.execute(statement)
        self.assertEqual(self.db.execute("SELECT member_guid,root_guid FROM gameobject_group").fetchall(), [(33, 99)])
        with self.db:
            self.db.execute("DELETE FROM gameobject_group")
            for statement in self.near:
                self.db.execute(statement)
        self.assertEqual(self.db.execute("SELECT count(*) FROM gameobject_group WHERE root_guid=100").fetchone(), (33,))

    def test_legacy_to_rigid_and_scale(self):
        self.assertEqual(sum(cmd.startswith("INSERT INTO gameobject_blueprint_member") for cmd in self.commands), 4)
        self.replace()
        header, parts, members = self.snapshot()
        self.assertEqual(header[0][-3:], (2, 2, "bridge"))
        self.assertEqual(len(parts), 1)
        self.assertEqual(parts[0][-1], 10000000001)
        self.assertEqual(len(members), 128)
        self.assertEqual({row[:2] for row in members}, {(7, parts[0][0])})
        self.assertEqual([row[-1] for row in members], [-1, .25, 1, 2.5] * 32)

    def test_seven_object_scene(self):
        self.replace(self.scene)
        # Independently recorded local offsets and rotation Z/W. Stored offsets
        # and world deltas were rounded separately, by up to 0.000068 units.
        expected = [
            (0, 0, 0, 0, 1, 1),
            (-4.88395977, -.02050030, .00449944, .40025201, .91640502, .25),
            (-4.92914009, -.01716760, .07810020, .37533399, -.92689002, 1.75),
            (-4.83782005, .05041780, .06500050, -.91811103, .39632300, .65),
            (-9.87578011, .05685070, -.06829830, .99999601, .00267723, 1),
            (-4.96877003, 4.93424988, -.33310100, .70614898, .70806301, 1),
            (-4.83891010, -4.98795986, -.08369830, -.70789999, .70631301, 1),
        ]
        rows = self.db.execute("""SELECT offset_x,offset_y,offset_z,rotation0,rotation1,rotation2,rotation3,
            size_override,is_root FROM gameobject_blueprint_member ORDER BY sort_order""").fetchall()
        self.assertEqual(len(rows), len(expected))
        for i, (row, pose) in enumerate(zip(rows, expected)):
            with self.subTest(member=i):
                self.assertEqual(row[-1], int(i == 0))
                self.assertAlmostEqual(row[-2], pose[-1], delta=1e-7)
                for actual, value in zip(row[:3], pose[:3]):
                    self.assertAlmostEqual(actual, value, delta=1e-4)
                sign = 1 if row[6] * pose[4] >= 0 else -1
                for actual, value in zip(row[3:7], (0, 0, pose[3], pose[4])):
                    self.assertAlmostEqual(actual, sign * value, delta=2e-6)

    def test_rollback_on_second_chunk(self):
        self.db.execute("""CREATE TRIGGER reject_member BEFORE INSERT ON gameobject_blueprint_member
            WHEN NEW.sort_order = 40 BEGIN SELECT RAISE(ABORT,'second chunk'); END""")
        before = self.snapshot()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "second chunk"):
            self.replace()
        self.assertEqual(self.snapshot(), before)

    def test_stale_replacement(self):
        self.replace()
        before = self.snapshot()
        with self.assertRaises(sqlite3.IntegrityError):
            self.replace()
        self.assertEqual(self.snapshot(), before)


if __name__ == "__main__":
    unittest.main()
