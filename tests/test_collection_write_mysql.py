r"""Opt-in InnoDB transaction tests, from an x64 VS Developer PowerShell.

    $env:RPS_TEST_MYSQL_BIN = 'C:\Program Files\MySQL\MySQL Server 8.0\bin'
    python -B tests/test_collection_write_mysql.py -v

Only the directory of the binaries is configurable. The test owns its server,
empty datadir and random shared-memory endpoint. No TCP or existing service.
"""

import ast
import os
import re
import subprocess
import tempfile
import time
import unittest
import uuid
from pathlib import Path

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
ROLEPLAY = ROOT / "src/server/game/RolePlay"
DDL = ROOT / "sql/custom/characters"
MYSQL_BIN = os.environ.get("RPS_TEST_MYSQL_BIN")


def compile_probe(directory):
    # Keep the production formatter, SQL generator, world write and ROW_COUNT
    # guard. Replace only the transaction sink and the in-memory world cache.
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

    def function(unit, name, returns="void", indent="    "):
        source = (ROLEPLAY / unit).read_text(encoding="utf-8")
        start = source.index(indent + returns + " " + name + "(")
        end = "\n" + indent + "}"
        return source[start:source.index(end, start) + len(end)]

    source = r"""
        #include "DatabaseEnv.h"
        #include "RoleplayWorldDecorLinks.h"
        #include "RoleplayCollectionLedger.h"
        #include "RoleplayServerCollection.cpp"
        #include "RoleplayCollectionWrite.cpp"
        #include "StringFormat.cpp"
        #include <sstream>
        #include <vector>
        namespace RpsCollection::World {
            // Adapt mysql --batch output to the production snapshot decoder.
            struct Field {
                std::string Value;
                bool IsNull() const { return Value == "NULL"; }
                uint64 GetUInt64() const { return std::stoull(Value); }
                uint32 GetUInt32() const { return std::stoul(Value); }
                uint8 GetUInt8() const { return uint8(GetUInt32()); }
                double GetDouble() const { return std::stod(Value); }
            };
    """ + function("RoleplayCollectionLoad.cpp", "ReadItem", "Item", indent="        ") + r"""
            using Batch = std::vector<uint64>;
            struct Previous {
                Item Copy;
                Item const* Find(uint64 id) const { return id == Copy.Key ? &Copy : nullptr; }
            } Items;
    """ + function("RoleplayCollectionWorld.cpp", "CheckPreviousCopies", "std::string") + r"""
        }
        namespace RpsWorldDecor::Links {
    """ + function("RoleplayWorldDecorLinks.cpp", "Guard") + r"""
        }
        namespace RpsWorldDecor::Store {
            enum class Action { Create, Restore, Move, Remove, Transfer, Dye };
            std::unordered_map<uint64, Record> Objects;
            Record const* Lookup(uint64 id) { return Objects.contains(id) ? &Objects.at(id) : nullptr; }
    """ + function("RoleplayWorldDecorStore.cpp", "AppendWrite") + function("RoleplayWorldDecorStore.cpp", "AppendColors") + r"""
        }
        int main(int, char** argv) {
            using namespace RpsCollection;
            using Dyes = RpsWorldDecor::Dyes::Slots;
            namespace Store = RpsWorldDecor::Store;
            std::string op = argv[1];
            uint64 expected = std::stoull(argv[2]), nonce = std::stoull(argv[4]);
            bool staff = std::stoi(argv[7]) == 1;
            bool fromGo = std::stoi(argv[10]), unpaired = std::stoi(argv[11]);
            bool bound = std::stoi(argv[16]);
            bool group = std::stoi(argv[17]);
            uint32 pairFile = std::stoul(argv[12]);
            uint32 version = std::stoul(argv[13]);
            uint32 go = staff ? 9000040 : 40;
            std::string fault = argv[14];
            Store::Record r;
            r.Revision = std::stoull(argv[3]);
            r.Id = std::stoull(argv[6]);
            r.ParentId = std::stoull(argv[18]);
            r.Owner = 202;
            r.BnetAccountId = 10;
            r.Service = staff;
            // Painted staff copies use real HouseDecor IDs. Synthetic files have no dye channels.
            r.Entry = staff && !std::stoi(argv[9]) ? 0x40000000u + (version & 0x3FFFFFFFu) : 70;
            r.Phase = 42;
            r.Layers = 3;
            r.X = op == "move" || std::stoi(argv[15]) ? 9.5f : -1.25f;
            r.Y = 11.5f;
            r.Z = 12;
            r.RotZ = 1;
            r.RotW = 0;
            r.Scale = 1.5f;
            if (!staff || std::stoi(argv[9]))
                r.Dyes = std::stoi(argv[9]) ? Dyes{0,77,29} : Dyes{13,0,29};
            Item next;
            next.Key = staff ? (uint64(1) << 63) + r.Id : std::stoull(argv[5]);
            next.Author = staff ? r.Owner : 101;
            next.Account = staff ? 0 : r.BnetAccountId;
            next.Source = Origin(std::stoi(argv[7]));
            next.Decor = r.Entry;
            next.Go = (staff && !fromGo) || unpaired ? 0 : go;
            next.PairVersion = next.Go ? version : 0;
            next.Colors = r.Dyes;
            next.Kind = fromGo ? Form::GameObject : Form::Decor;
            next.Status = r.Revision ? State::Placed : State::Stored;
            next.Revision = expected;
            if (op == "stock" || op == "replace") {
                std::vector<Item> items;
                std::string line;
                while (std::getline(std::cin, line)) {
                    std::istringstream row(line);
                    World::Field fields[31];
                    for (auto& f : fields)
                        if (!std::getline(row, f.Value, '\t'))
                            return 2;
                    items.push_back(World::ReadItem(fields));
                }
                Ledger ledger;
                if (!ledger.Load(std::move(items)))
                    return 3;
                auto keys = ledger.Available(r.BnetAccountId);
                if (op == "stock") {
                    for (auto key : keys) {
                        auto const& item = *ledger.Find(key);
                        std::cout << item.Key << ' ' << item.Revision << ' ' << item.Decor;
                        for (auto dye : item.Colors)
                            std::cout << ' ' << dye;
                        std::cout << '\n';
                    }
                    return 0;
                }
                if (std::find(keys.begin(), keys.end(), next.Key) == keys.end())
                    return 4;
                next = *ledger.Find(next.Key);
                r.Dyes = next.Colors;
            }
            auto pose = Placement{{Area::World,r.Map,r.Map,0,r.Phase,r.Layers,0},r.Id,r.Owner,
                {r.X,r.Y,r.Z},{r.RotX,r.RotY,r.RotZ,r.RotW},r.Scale};
            if (r.Revision) {
                next.Placed = pose;
                if (op == "move")
                    next.Placed->Position.X = -1.25f;
            }
            if (op == "prior") {
                if (!staff || expected)
                    World::Items.Copy = next;
                World::Batch keys{next.Key};
                if (group)
                    keys.push_back(next.Key + 1);
                std::cout << World::CheckPreviousCopies(keys, "SELECT 0 AS nonce") << ";\n";
                return 0;
            }
            Item previous = next;
            if (fault == "spawnPose") {
                pose.Position = {r.X=9.5f,r.Y=-3.25f,r.Z=88.5f};
                pose.Rotation = {r.RotX=0.5f,r.RotY=-0.5f,r.RotZ=0.5f,r.RotW=0.5f};
                pose.Scale = r.Scale = 2.25f;
            }
            if (op == "paint")
                previous.Colors = {13,0,29};
            next.Revision = expected + 1;
            if (op == "convert") {
                next.Kind = fromGo ? Form::Decor : Form::GameObject;
                next.Go = staff && fromGo ? 0 : go;
                next.PairVersion = next.Go ? version : 0;
            }
            if (op == "remove") {
                next.Kind = Form::Decor;
                next.Status = staff ? State::Retired : State::Stored;
                next.Placed.reset();
            } else {
                next.Status = State::Placed;
                next.Placed = pose;
            }
            r.GameObjectEntry = next.Kind == Form::GameObject ? next.Go : 0;
            r.GameObjectPairVersion = r.GameObjectEntry ? next.PairVersion : 0;
            if (fault == "parent") r.ParentId = 56;
            if (fault == "personal") r.Service = false;
            if (fault == "pin") ++r.GameObjectPairVersion;
            if (fault == "owner") ++previous.Placed->Placer;
            if (fault == "author") previous.Author = next.Author = 203;
            if (fault == "key") previous.Key = next.Key = 7;
            if (fault == "scope") previous.Placed->Location.Type = Area::House;
            if (fault == "recolor") ++previous.Colors[2];
            if (fault == "pose") ++previous.Placed->Position.Y;
            if (fault == "account") previous.Account = next.Account = 10;
            if (fault == "retained") {
                next.Go = previous.Go;
                next.PairVersion = previous.PairVersion;
            }
            Recorder tx;
            auto& old = Store::Objects[r.Id] = r;
            old.SpawnGuid = bound ? 50004903 : 0;
            old.GameObjectEntry = fromGo ? previous.Go : 0;
            old.GameObjectPairVersion = fromGo ? previous.PairVersion : 0;
            old.Dyes = previous.Colors;
            if (previous.Placed) {
                old.X = previous.Placed->Position.X;
                old.Y = previous.Placed->Position.Y;
                old.Z = previous.Placed->Position.Z;
                old.RotX = previous.Placed->Rotation[0];
                old.RotY = previous.Placed->Rotation[1];
                old.RotZ = previous.Placed->Rotation[2];
                old.RotW = previous.Placed->Rotation[3];
                old.Scale = previous.Placed->Scale;
            }
            if (group && op == "convert" && !fromGo)
                r.SpawnGuid = 50000000 + r.Id;
            Store::AppendWrite(&tx, r, !r.Revision ? Store::Action::Create :
                op == "remove" ? Store::Action::Remove : Store::Action::Move, nonce);
            RpsWorldDecor::Links::Guard(&tx);
            World::AppendCollectionWrite(&tx, r, next, expected, nonce, std::stoi(argv[8]),
                expected ? &previous : nullptr, pairFile, group);
            Store::AppendColors(&tx, r, !r.Revision ? Store::Action::Create : op == "remove" ? Store::Action::Remove :
                op == "paint" ? Store::Action::Dye : Store::Action::Move);
        }
    """
    (directory / "probe.cpp").write_text(source, encoding="utf-8")
    includes = (directory, ROLEPLAY, ROOT / "src/common", ROOT / "src/common/Utilities", ROOT / "dep/fmt/include")
    if os.name == "nt":
        command = ["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                   *(f"/I{path}" for path in includes), "probe.cpp"]
    else:
        command = ["g++", "-std=c++20", "-DFMT_HEADER_ONLY", *(f"-I{path}" for path in includes),
                   "probe.cpp", "-o", "probe.exe"]
    subprocess.run(command, cwd=directory, check=True)
    return directory / "probe.exe"


def write(op, expected, revision, nonce, *, item=7, obj=55, origin=0, root=True, painted=False,
          from_go=False, unpaired=False, pair_file=None, version=None, fault="", moved=False, bound=False, probe=None,
          group=False, parent=0, snapshot=None):
    if pair_file is None:
        pair_file = 100 if op == "convert" or (from_go and (op == "remove" or origin == 1)) else 0
    if version is None:
        version = 0x80000064 if origin == 1 else 1
    args = (op, expected, revision, nonce, item, obj, origin, int(root), int(painted),
            int(from_go), int(unpaired), pair_file, version, fault, int(moved), int(bound), int(group), parent)
    return subprocess.check_output([probe or CollectionWrite.probe, *map(str, args)], text=True, input=snapshot)


@unittest.skipUnless(os.name == "nt" and MYSQL_BIN, "Set RPS_TEST_MYSQL_BIN on Windows to run isolated MySQL")
class IsolatedMySQL(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        directory = Path(temp.name)
        data = directory / "data"
        binaries = Path(MYSQL_BIN).resolve(strict=True)
        base = "rps_" + uuid.uuid4().hex
        env = {k: v for k, v in os.environ.items() if not k.startswith("MYSQL")}
        env["MYSQL_TEST_LOGIN_FILE"] = str(directory / "unused.cnf")
        cls.options = dict(cwd=directory, env=env, text=True, encoding="utf-8", capture_output=True, timeout=30)
        cls.client = [binaries / "mysql.exe", "--no-defaults", "--protocol=MEMORY", "--user=root",
                      "--skip-password", "--shared-memory-base-name=" + base, "--skip-reconnect",
                      "--default-character-set=utf8mb4", "--batch", "--skip-column-names", "--raw", "--connect-timeout=2"]
        server = [binaries / "mysqld.exe", "--no-defaults", "--console", "--skip-networking", "--mysqlx=0",
                  "--shared-memory", "--shared-memory-base-name=" + base, "--skip-log-bin", "--secure-file-priv=NULL",
                  f"--basedir={binaries.parent}", f"--datadir={data}", f"--tmpdir={directory}"]
        subprocess.run([*server, "--initialize-insecure"], cwd=directory, env=env, check=True, timeout=90)
        process = subprocess.Popen(server, cwd=directory, env=env)

        def stop():
            if process.poll() is None:
                process.kill()
                process.wait(timeout=20)

        cls.addClassCleanup(stop)
        for _ in range(100):
            if process.poll() is not None:
                raise RuntimeError("The temporary mysqld exited during startup")
            check = subprocess.run(cls.client, input="SELECT @@datadir;\n", **cls.options)
            if check.returncode == 0:
                if not data.samefile(check.stdout.strip()):
                    raise RuntimeError("Unexpected MySQL datadir, refusing to execute test SQL")
                break
            time.sleep(.2)
        else:
            raise RuntimeError(check.stderr)

        def shutdown():
            subprocess.run(cls.client, input="SHUTDOWN;\n", **cls.options, check=True)
            process.wait(timeout=30)

        cls.addClassCleanup(shutdown)

    def sql(self, sql, conflict=None):
        result = subprocess.run(self.client, input=self.use + sql + "\n", **self.options)
        if conflict:
            self.assertNotEqual(result.returncode, 0)
            self.assertRegex(result.stderr, "ERROR 1062 .*" + conflict)
        else:
            self.assertEqual(result.returncode, 0, result.stderr + sql)
        return result.stdout.strip()

    def setUp(self):
        database = "test_" + uuid.uuid4().hex
        self.use = ""
        self.sql(f"CREATE DATABASE {database};")
        self.use = f"USE {database};\n"
        # Exercise the actual consolidated migration, including its legacy DDL guards.
        self.sql(housing_sql.read("characters"))


class StaffProjectionCases:
    """Run the same C++ world writer through the offline and InnoDB fixtures."""

    def staff(self, op, revision, nonce, **options):
        commands = write(op, revision, revision, nonce, origin=1, probe=self.probe, **options)
        self.assertNotIn("rps_collection_pair", commands)
        return commands

    def test_group_export_and_bound_import_commit_together(self):
        def commands(op, rev, nonce, **opts):
            return (self.staff(op, rev, nonce, group=True, **opts)
                    + self.staff(op, rev, nonce, obj=56, group=True, root=False, parent=55, **opts))

        edge = "INSERT INTO rps_world_decor_link VALUES (56,55,0,0,0,0,0,0,1)"
        self.commit(commands("place", 0, 90))
        self.sql(edge)
        self.commit(commands("convert", 1, 91))
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement WHERE objectType=0"), "2")
        reverse = commands("convert", 2, 92, from_go=True, bound=True, fault="spawnPose")
        self.sql("UPDATE rps_collection_placement SET scale=2 WHERE objectId=56")
        self.commit(reverse, "rps_world_decor_guard")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement WHERE objectType=0"), "2")
        self.sql("UPDATE rps_collection_placement SET scale=1.5 WHERE objectId=56")
        self.commit(reverse)
        for table in ("rps_world_decor", "rps_collection_placement"):
            self.assertEqual(self.sql(f"SELECT COUNT(*) FROM {table} WHERE posX=9.5 AND posY=-3.25 AND posZ=88.5 "
                                      "AND rotX=0.5 AND rotY=-0.5 AND rotZ=0.5 AND rotW=0.5 AND scale=2.25"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement WHERE objectType=1"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_link WHERE parentId=55 AND childId=56"), "1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_receipt"), "3")

    def test_staff_projection_moves_and_unpins_without_stock(self):
        def verify(revision, form, x):
            key = 2**63 + 55
            go, version = (9000040, 0x80000064) if form == 0 else (0, 0)
            self.assertEqual(self.sql("""
                SELECT i.itemId,i.authorGuid,i.bnetAccountId,i.sourceKey,i.origin,i.form,i.state,i.revision,
                       i.goEntry,i.decorEntry,i.pairVersion,i.dye0,i.dye1,i.dye2,
                       p.objectType,p.objectId,p.placerGuid,p.scopeType,p.scopeId,p.mapId,p.phaseId,p.layerMask,
                       p.posX,p.posY,p.posZ,p.rotX,p.rotY,p.rotZ,p.rotW,p.scale
                  FROM rps_collection_item i JOIN rps_collection_placement p ON p.itemId=i.itemId
            """).split(), f"{key} 202 0 staff:world:55 1 {form} 1 {revision} {go} 1073741924 {version} 0 0 0 "
                          f"{form} 55 202 0 0 0 42 3 {x} 11.5 12 0 0 1 0 1.5".split())
            self.assertEqual(self.sql("SELECT id,creatorGuid,ownerGuid,decorEntry,removed,revision,nonce,posX "
                                      "FROM rps_world_decor").split(),
                             f"55 202 202 1073741924 0 {revision} {89 + revision} {x}".split())
            self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item"), "1")
            self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_dye"), "0")

        self.commit(self.staff("place", 0, 90))
        verify(1, 1, -1.25)
        self.commit(self.staff("convert", 1, 91))
        verify(2, 0, -1.25)
        self.commit(self.staff("move", 2, 92, from_go=True))
        verify(3, 0, 9.5)
        back = self.staff("convert", 3, 93, from_go=True, moved=True)
        self.commit(back)
        self.commit(back, "rps_world_decor_guard")
        verify(4, 1, 9.5)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_pair"), "0")
        for nonce, forms in ((91, "1,0"), (93, "0,1")):
            receipt = self.sql(f"SELECT payload FROM rps_collection_receipt WHERE actorGuid=202 AND requestId={nonce}")
            self.assertIn(f":forms={forms}:pair=2147483748,9000040,100:", receipt)

    def test_staff_projection_pins_dyes_across_placement_move_and_return(self):
        painted = dict(painted=True)
        self.commit(self.staff("place", 0, 90, **painted))
        for revision, op, reverse in ((1, "convert", False), (2, "move", True), (3, "convert", True)):
            command = self.staff(op, revision, 90 + revision, from_go=reverse, moved=revision == 3, **painted)
            self.sql("DELETE FROM rps_world_decor_dye WHERE id=55")
            self.commit(command, "rps_world_decor_guard")
            self.sql("INSERT INTO rps_world_decor_dye VALUES (55,0,77,30)")
            self.commit(command, "rps_world_decor_guard")
            self.sql("UPDATE rps_world_decor_dye SET dye2=29 WHERE id=55")
            self.commit(command)
            self.assertEqual(self.sql("SELECT origin,bnetAccountId,state,form,dye0,dye1,dye2 "
                                      "FROM rps_collection_item").split(),
                             f"1 0 1 {int(revision == 3)} 0 77 29".split())
            self.assertEqual(self.sql("SELECT * FROM rps_world_decor_dye").split(), "55 0 77 29".split())
        self.commit(self.staff("remove", 4, 94, moved=True, **painted))
        self.assertEqual(self.sql("SELECT origin,bnetAccountId,state FROM rps_collection_item").split(), "1 0 3".split())

    def test_staff_projection_guard_rolls_back_both_directions(self):
        self.commit(self.staff("place", 0, 90))
        self.commit(self.staff("place", 0, 91, obj=56))
        guard = "rps_world_decor_guard"
        for revision, reverse in ((1, False), (2, True)):
            convert = self.staff("convert", revision, 92 + revision, from_go=reverse)
            self.commit(self.staff("convert", revision, 90, from_go=reverse), "rps_collection_receipt")
            self.commit(write("convert", revision + 1, revision, 97, origin=1,
                              from_go=reverse, probe=self.probe), guard)
            for child, parent in ((55, 56), (56, 55)):
                self.sql(f"INSERT INTO rps_world_decor_link VALUES ({child},{parent},0,0,0,0,0,0,1)")
                self.commit(convert, guard)
                self.sql("DELETE FROM rps_world_decor_link")
            self.sql("INSERT INTO rps_world_decor_dye VALUES (55,0,77,0)")
            self.commit(convert, guard)
            self.sql("DELETE FROM rps_world_decor_dye")
            for field, altered, expected in (("placerGuid", 203, 202), ("posY", 1, 11.5),
                                             ("objectType", int(reverse), int(not reverse))):
                self.sql(f"UPDATE rps_collection_placement SET {field}={altered} WHERE objectId=55")
                self.commit(convert, guard)
                self.sql(f"UPDATE rps_collection_placement SET {field}={expected} WHERE objectId=55")
            if reverse:
                self.commit(self.staff("remove", revision, 96, from_go=True), guard)
                self.sql("UPDATE rps_collection_item SET pairVersion=2147483749 WHERE form=0")
                self.commit(convert, guard)
                self.sql("UPDATE rps_collection_item SET pairVersion=2147483748 WHERE form=0")
            self.commit(convert)

    def test_bound_go_import_writes_new_pose_in_both_rows(self):
        guard = "rps_world_decor_guard"
        self.commit(self.staff("place", 0, 90))
        self.commit(self.staff("convert", 1, 91))
        self.commit(self.staff("convert", 2, 92, from_go=True, fault="spawnPose"), guard)
        self.commit(self.staff("remove", 2, 92, from_go=True, bound=True), guard)
        restore = self.staff("convert", 2, 92, from_go=True, bound=True, fault="spawnPose")
        for column, value, altered in (("posY", 11.5, 3), ("rotZ", 1, -1), ("scale", 1.5, 2)):
            self.sql(f"UPDATE rps_collection_placement SET {column}={altered}")
            self.commit(restore, guard)
            self.sql(f"UPDATE rps_collection_placement SET {column}={value}")
        self.commit(restore)
        for table in ("rps_world_decor", "rps_collection_placement"):
            self.assertEqual(self.sql(f"SELECT posX,posY,posZ,rotX,rotY,rotZ,rotW,scale FROM {table}").split(),
                             "9.5 -3.25 88.5 0.5 -0.5 0.5 0.5 2.25".split())
        self.assertEqual(self.sql("SELECT origin,state,form,goEntry,pairVersion FROM rps_collection_item").split(),
                         "1 1 1 0 0".split())
        self.commit(restore, guard)

    def test_personal_bound_go_import_retains_pair_and_dyes(self):
        self.sql("INSERT INTO rps_collection_item VALUES (7,10,101,0,1,40,70,1,13,0,29,0,11,'seed:7')")
        self.sql("INSERT INTO rps_collection_pair VALUES (1,40,70,100,1)")
        self.commit(write("place", 11, 0, 90, probe=self.probe))
        self.commit(write("convert", 12, 1, 91, probe=self.probe))
        self.commit(write("remove", 13, 2, 92, from_go=True, bound=True, probe=self.probe), "rps_world_decor_guard")
        self.commit(write("convert", 13, 2, 92, from_go=True, bound=True, fault="spawnPose", probe=self.probe))
        self.assertEqual(self.sql("SELECT itemId,origin,state,form,goEntry,pairVersion,dye0,dye1,dye2 "
                                  "FROM rps_collection_item").split(), "7 0 1 1 40 1 13 0 29".split())
        self.assertEqual(self.sql("SELECT objectId,objectType,posY,rotY,scale FROM rps_collection_placement").split(),
                         "55 1 -3.25 -0.5 2.25".split())

    def test_staff_projection_rejects_bad_runtime_input_before_item_write(self):
        for reverse in (False, True):
            for options in ({"pair_file": 0, "version": 0x80000000},
                            {"pair_file": 0x40000000, "version": 0xC0000000},
                            {"pair_file": 101}, {"version": 1}, {"fault": "recolor"},
                            *({"fault": field} for field in ("account", "owner", "author", "key", "scope", "parent", "pin",
                                                            "personal", "pose"))):
                with self.subTest(reverse=reverse, options=options):
                    sql = self.staff("convert", 1, 91, from_go=reverse, **options)
                    self.assertIn("rps_world_decor_guard(id) VALUES (1),(1)", sql)
                    self.assertNotIn("UPDATE rps_collection_item", sql)
            for file in (1, 0x3FFFFFFF):
                sql = self.staff("convert", 1, 91, from_go=reverse, pair_file=file, version=0x80000000 | file)
                self.assertIn("UPDATE rps_collection_item", sql)
        self.assertNotIn("UPDATE rps_collection_item", self.staff("convert", 2, 92, from_go=True, fault="retained"))
        self.assertNotIn("UPDATE rps_collection_item", self.staff("move", 2, 92, from_go=True, pair_file=0))


class CollectionWrite(StaffProjectionCases, IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name))
        super().setUpClass()

    def seed(self, item=7, origin=0):
        self.sql("INSERT INTO rps_collection_item (itemId, bnetAccountId, authorGuid, origin, form, "
                 "goEntry, decorEntry, pairVersion, dye0, dye1, dye2, state, revision, sourceKey) "
                 f"VALUES ({item},10,101,{origin},1,40,70,1,13,0,29,0,11,'seed:{item}');")

    def test_rollback_probe_checks_unexpected_service_member_keys(self):
        check = write("prior", 0, 0, 0, origin=1, group=True)
        self.assertEqual(self.sql(check), "0\t0")
        self.commit(self.staff("place", 0, 90, obj=56))
        self.assertEqual(self.sql(check), "0\t1")
        self.commit(self.staff("place", 0, 91, obj=55))
        self.assertEqual(self.sql(check), "0\t2")

    def pair(self):
        self.sql("INSERT INTO rps_collection_pair (version,goEntry,decorEntry,fileDataId,enabled) "
                 "VALUES (1,40,70,100,1)")

    def commit(self, commands, conflict=None):
        # mysql batch mode stops at the first SQL error. Closing the connection
        # then rolls back the open transaction, including earlier world writes.
        snapshot = """
            SELECT * FROM rps_world_decor ORDER BY id;
            SELECT * FROM rps_world_decor_link ORDER BY childId;
            SELECT * FROM rps_world_decor_dye ORDER BY id;
            SELECT * FROM rps_world_decor_guard;
            SELECT * FROM rps_collection_item ORDER BY itemId;
            SELECT * FROM rps_collection_placement ORDER BY itemId;
            SELECT * FROM rps_collection_pair ORDER BY version,goEntry;
            SELECT actorGuid,requestId,HEX(payload),HEX(result),createdAt FROM rps_collection_receipt
                ORDER BY actorGuid,requestId;
        """
        if conflict:
            before = self.sql(snapshot)
        self.sql("START TRANSACTION;\n" + commands + "\nCOMMIT;", conflict)
        if conflict:
            self.assertEqual(self.sql(snapshot), before)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_guard"), "0")

    def loader_queries(self):
        source = (ROLEPLAY / "RoleplayCollectionLoad.cpp").read_text(encoding="utf-8")
        # Both the SQL and the required signatures use adjacent C++ literals.
        # Parse only those literals, including signatures split over two lines.
        checks = re.findall(r"CheckMetadata\(CharacterDatabase\.Query\((.*?)\),\s*\{(.*?)\}\)", source, re.S)
        snapshots = re.findall(r"QueryResult rows = CharacterDatabase\.Query\((.*?)\);", source, re.S)
        self.assertEqual(len(checks), 3)
        self.assertEqual(len(snapshots), 1)
        metadata = [(ast.literal_eval(f"({sql})"), set(ast.literal_eval(f"[{required}]")))
                    for sql, required in checks]
        self.assertTrue(all(required for _, required in metadata))
        return metadata, ast.literal_eval(f"({snapshots[0]})")

    def test_load_schema_requires_columns_keys_and_grant_cascade(self):
        checks, _ = self.loader_queries()

        def missing():
            return set().union(*(required.difference(self.sql(sql).splitlines()) for sql, required in checks))

        self.assertEqual(missing(), set())
        self.sql("""
            ALTER TABLE rps_collection_receipt MODIFY createdAt BIGINT NOT NULL DEFAULT 0;
            ALTER TABLE rps_world_decor_guard DROP PRIMARY KEY;
            ALTER TABLE rps_collection_grant DROP FOREIGN KEY fk_collection_grant_placement;
        """)
        self.assertEqual(missing(), {
            "rps_collection_receipt:bigint:actorGuid,createdAt,requestId",
            "rps_world_decor_guard:PRIMARY:id",
            "rps_collection_grant:itemId,scopeType,scopeId,unitId,generation:"
            "rps_collection_placement:itemId,scopeType,scopeId,unitId,generation:cascade",
        })

    def test_load_snapshot_selects_stock_and_both_world_forms(self):
        _, snapshot = self.loader_queries()
        self.assertEqual(self.sql(snapshot).split("\t"), ["NULL"] * 31)
        self.seed()
        self.seed(8, origin=2)
        self.pair()
        self.commit(write("place", 11, 0, 90))
        self.commit(write("place", 0, 0, 91, obj=56, origin=1))
        for item in (9, 10, 11, 12):
            self.seed(item)
        # Both forms share one world ID space in the C++ ledger. Reuse 55 only
        # in a house, where the placement ID is local to the property.
        self.commit(write("place", 11, 0, 92, item=11, obj=57))
        self.commit(write("convert", 12, 1, 93, item=11, obj=57))
        self.sql("""
            UPDATE rps_collection_item SET bnetAccountId=20 WHERE itemId=8;
            UPDATE rps_collection_item SET state=2 WHERE itemId=9;
            UPDATE rps_collection_item SET state=3 WHERE itemId=10;
            UPDATE rps_collection_item SET state=1 WHERE itemId=12;
            INSERT INTO rps_collection_placement (itemId,placerGuid,scopeType,scopeId,unitId,generation,phaseId,
                layerMask,objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale) VALUES
                (12,202,1,81,11,2,0,1,1,55,5001,0,0,0,0,0,0,1,1);
        """)
        placed, stored, go, staff = [line.split("\t") for line in self.sql(snapshot).splitlines()]
        self.assertEqual(placed[:14], "7 12 101 10 0 1 1 40 70 1 13 0 29 seed:7".split())
        self.assertEqual(placed[14:23], "55 202 0 0 0 0 42 3 0".split())
        self.assertEqual(list(map(float, placed[23:])), [-1.25, 11.5, 12, 0, 0, 1, 0, 1.5])
        self.assertEqual(stored, "8 11 101 20 2 1 0 40 70 1 13 0 29 seed:8".split() + ["NULL"] * 17)
        self.assertEqual(go[:15], "11 13 101 10 0 0 1 40 70 1 13 0 29 seed:11 57".split())
        self.assertEqual(go[15:], placed[15:])
        self.assertEqual(staff[:7], f"{2**63 + 56} 1 202 0 1 1 1".split())
        self.assertEqual(staff[14], "56")
        # A conflicting placement invalidates the snapshot, including other
        # owners' free stock. It must not look like the valid empty sentinel.
        self.sql("UPDATE rps_collection_item SET state=0 WHERE itemId=7")
        self.assertEqual(self.sql(snapshot), "")

    def test_verify_rollback_checks_prior_copy_not_just_scene_nonce(self):
        self.seed()
        original = write("prior", 11, 0, 0)
        self.assertEqual(self.sql(original), "0\t1")
        self.assertEqual(self.sql(write("prior", 11, 0, 0, painted=True)), "0\t0")
        self.assertEqual(self.sql(write("prior", 0, 0, 0, origin=1)), "0\t0")
        self.commit(write("place", 11, 0, 91))
        self.assertEqual(self.sql(original), "0\t0")
        self.assertEqual(self.sql(write("prior", 12, 1, 0)), "0\t1")

    def assert_world_form(self, form, revision, nonce, x="-1.25"):
        # A conversion keeps the original decor entry in the world row.
        # Only the item and placement change representation, never identity.
        self.assertEqual(self.sql("""
            SELECT i.itemId,i.authorGuid,i.bnetAccountId,i.sourceKey,i.origin,i.form,i.state,i.revision,
                   i.goEntry,i.decorEntry,i.pairVersion,i.dye0,i.dye1,i.dye2,
                   p.objectType,p.objectId,p.placerGuid,p.scopeType,p.scopeId,p.mapId,p.phaseId,p.layerMask,
                   p.posX,p.posY,p.posZ,p.rotX,p.rotY,p.rotZ,p.rotW,p.scale
              FROM rps_collection_item i JOIN rps_collection_placement p ON p.itemId=i.itemId
        """).split(), f"7 101 10 seed:7 0 {form} 1 {revision} 40 70 1 13 0 29 "
                      f"{form} 55 202 0 0 0 42 3 {x} 11.5 12 0 0 1 0 1.5".split())
        self.assertEqual(self.sql("""
            SELECT id,creatorGuid,ownerGuid,decorEntry,removed,revision,nonce,mapId,phaseId,layerMask,
                   posX,posY,posZ,rotX,rotY,rotZ,rotW,scale FROM rps_world_decor
        """).split(), f"55 202 202 70 0 {revision - 11} {nonce} 0 42 3 {x} 11.5 12 0 0 1 0 1.5".split())
        self.assertEqual(self.sql("SELECT * FROM rps_world_decor_dye"), "55\t13\t0\t29")

    def test_round_trip_keeps_one_world_row_and_pinned_pair(self):
        self.seed()
        self.pair()
        self.commit(write("place", 11, 0, 90))
        # A different version cannot invalidate an already pinned copy.
        self.sql("INSERT INTO rps_collection_pair VALUES (2,41,70,100,1)")
        self.commit(write("convert", 12, 1, 91))
        self.assert_world_form(0, 13, 91)
        self.assertEqual(self.sql(write("prior", 13, 2, 0, from_go=True)), "0\t1")
        self.assertEqual(self.sql(write("prior", 13, 2, 0)), "0\t0")
        self.commit(write("convert", 13, 2, 92, from_go=True))
        self.assert_world_form(1, 14, 92)
        receipts = self.sql("SELECT requestId,payload,result FROM rps_collection_receipt "
                            "WHERE actorGuid=202 AND requestId>90 ORDER BY requestId").splitlines()
        self.assertEqual(len(receipts), 2)
        for line, forms, revision in zip(receipts, ("1,0", "0,1"), (13, 14)):
            self.assertIn(f":forms={forms}:pair=1,40,100:", line)
            self.assertTrue(line.endswith(f"\tok:7:{revision}:55"))

    def test_first_pair_resolution_requires_unique_active_endpoints(self):
        self.seed()
        self.sql("UPDATE rps_collection_item SET goEntry=0,pairVersion=0")
        self.commit(write("place", 11, 0, 90, unpaired=True))
        convert = write("convert", 12, 1, 91, unpaired=True)
        self.commit(convert, "rps_world_decor_guard")
        self.pair()
        for go, decor in ((41, 70), (40, 71)):
            with self.subTest(go=go, decor=decor):
                self.sql(f"INSERT INTO rps_collection_pair VALUES (2,{go},{decor},100,1)")
                self.commit(convert, "rps_world_decor_guard")
                self.sql("DELETE FROM rps_collection_pair WHERE version=2")
        self.sql("INSERT INTO rps_collection_pair VALUES (2,41,70,100,0)")
        self.commit(convert)
        self.assert_world_form(0, 13, 91)
        self.commit(write("move", 13, 2, 92, from_go=True))
        self.assert_world_form(0, 14, 92, x="9.5")

    def test_direct_go_return_requires_pair_and_only_restores_decor_once(self):
        self.seed()
        self.pair()
        self.commit(write("place", 11, 0, 90))
        self.commit(write("convert", 12, 1, 91))
        take = write("remove", 13, 2, 92, from_go=True)
        self.sql("UPDATE rps_collection_pair SET enabled=0")
        self.commit(take, "rps_world_decor_guard")
        self.commit(write("convert", 13, 2, 93, from_go=True), "rps_world_decor_guard")
        self.sql("UPDATE rps_collection_pair SET enabled=1")
        self.commit(write("remove", 13, 2, 92), "rps_world_decor_guard")
        self.commit(write("remove", 13, 2, 91, from_go=True), "rps_collection_receipt")
        self.commit(take)
        self.commit(take, "rps_world_decor_guard")
        self.assertEqual(self.sql("SELECT itemId,authorGuid,bnetAccountId,sourceKey,form,state,revision,"
                                  "goEntry,decorEntry,pairVersion,dye0,dye1,dye2 FROM rps_collection_item"),
                         "7\t101\t10\tseed:7\t1\t0\t14\t40\t70\t1\t13\t0\t29")
        self.assertEqual(self.sql("SELECT id,removed,revision,nonce FROM rps_world_decor"), "55\t1\t3\t92")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_dye"), "0")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "0")
        self.commit(write("place", 14, 0, 93, obj=56))
        self.assertEqual(self.sql("SELECT itemId,form,state,objectType,objectId FROM rps_collection_item "
                                  "JOIN rps_collection_placement USING(itemId)"), "7\t1\t1\t1\t56")
        self.assertEqual(self.sql("SELECT * FROM rps_world_decor_dye"), "56\t13\t0\t29")

    def test_convert_rejects_stale_world_item_placement_and_pair(self):
        self.seed()
        self.pair()
        self.commit(write("place", 11, 0, 90))
        guard = "rps_world_decor_guard"
        self.commit(write("convert", 12, 2, 91), guard)
        self.commit(write("convert", 11, 1, 91), guard)
        self.commit(write("convert", 12, 1, 91, pair_file=0), guard)
        self.commit(write("convert", 12, 1, 91, pair_file=101), guard)
        self.commit(write("convert", 12, 1, 90), "rps_collection_receipt")
        convert = write("convert", 12, 1, 91)
        for table, changed, original in (
            ("item", "form=0", "form=1"),
            ("item", "pairVersion=2", "pairVersion=1"),
            ("item", "dye0=17", "dye0=13"),
            ("placement", "objectType=0", "objectType=1"),
            ("placement", "mapId=1,scopeId=1", "mapId=0,scopeId=0"),
            ("placement", "phaseId=44", "phaseId=42"),
        ):
            with self.subTest(table=table, changed=changed):
                self.sql(f"UPDATE rps_collection_{table} SET {changed}")
                self.commit(convert, guard)
                self.sql(f"UPDATE rps_collection_{table} SET {original}")
        self.assert_world_form(1, 12, 90)
        self.commit(convert)
        self.assert_world_form(0, 13, 91)

    def test_existing_go_cannot_be_overwritten_by_a_conversion(self):
        self.seed()
        self.seed(8)
        self.pair()
        self.commit(write("place", 11, 0, 90))
        # Simulate another writer claiming the GO key after the snapshot.
        # The unique key fails after both the world and item revisions changed.
        self.sql("""
            UPDATE rps_collection_item SET form=0,state=1 WHERE itemId=8;
            INSERT INTO rps_collection_placement (itemId,placerGuid,scopeType,scopeId,unitId,generation,phaseId,
                layerMask,objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)
            VALUES (8,202,0,0,0,0,42,3,0,55,0,0,0,0,0,0,0,1,1);
        """)
        self.commit(write("convert", 12, 1, 91), "rps_collection_placement")

    def test_return_and_replace_keep_identity_and_sparse_dyes(self):
        self.seed()
        self.commit(write("place", 11, 0, 89, painted=True), "rps_world_decor_guard")
        self.commit(write("place", 11, 0, 90))
        self.assertEqual(self.sql("SELECT placerGuid,scopeType,scopeId,unitId,generation,phaseId,layerMask,"
                                  "objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale "
                                  "FROM rps_collection_placement"),
                         "202\t0\t0\t0\t0\t42\t3\t1\t55\t0\t-1.25\t11.5\t12\t0\t0\t1\t0\t1.5")
        self.commit(write("paint", 12, 1, 91, painted=True))
        self.assertEqual(self.sql("SELECT * FROM rps_world_decor_dye"), "55\t0\t77\t29")
        self.assertEqual(self.sql("SELECT dye0,dye1,dye2 FROM rps_collection_item"), "0\t77\t29")
        self.assertEqual(self.sql("SELECT result FROM rps_collection_receipt WHERE actorGuid=202 AND requestId=91"),
                         "ok:7:13:55")
        self.commit(write("remove", 13, 2, 92, painted=True))
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_dye"), "0")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "0")
        self.assertEqual(self.sql("SELECT state,revision,dye0,dye1,dye2 FROM rps_collection_item"), "0\t14\t0\t77\t29")
        self.commit(write("place", 14, 0, 93, obj=56, painted=True))
        self.assertEqual(self.sql("SELECT * FROM rps_world_decor_dye"), "56\t0\t77\t29")
        self.assertEqual(self.sql("SELECT itemId,authorGuid,bnetAccountId,sourceKey,form,state,revision,"
                                  "dye0,dye1,dye2,objectId FROM rps_collection_item "
                                  "JOIN rps_collection_placement USING(itemId)"),
                         "7\t101\t10\tseed:7\t1\t1\t15\t0\t77\t29\t56")

    def test_same_model_personal_copies_reload_and_replace_by_id(self):
        _, query = self.loader_queries()

        def reload(rev7, rev8, obj7=None, obj8=None):
            snapshot = self.sql(query)
            copies, free, active = [], [], {}
            for item, rev, obj, colors in ((7, rev7, obj7, "13 0 29"), (8, rev8, obj8, "0 77 29")):
                state = 1 if obj else 0
                copies.append(f"{item} {rev} 101 10 0 1 {state} 40 70 1 {colors} seed:{item} {obj or 'NULL'}")
                if obj:
                    active[obj] = colors
                else:
                    free.append(f"{item} {rev} 70 {colors}")
            self.assertEqual([" ".join(row.split("\t")[:15]) for row in snapshot.splitlines()], copies)
            self.assertEqual(write("stock", 0, 0, 0, snapshot=snapshot).splitlines(), free)
            self.assertEqual(self.sql("SELECT id FROM rps_world_decor WHERE removed=0 ORDER BY id").splitlines(),
                             [str(obj) for obj in sorted(active)])
            dyes = self.sql("SELECT id,dye0,dye1,dye2 FROM rps_world_decor_dye ORDER BY id")
            self.assertEqual(dyes.replace("\t", " ").splitlines(), [f"{obj} {active[obj]}" for obj in sorted(active)])
            return snapshot

        self.seed(7)
        self.seed(8)
        self.commit(write("place", 11, 0, 90))
        self.commit(write("place", 11, 0, 91, item=8, obj=56))
        self.commit(write("paint", 12, 1, 92, item=8, obj=56, painted=True))
        reload(12, 13, obj7=55, obj8=56)
        self.commit(write("remove", 12, 1, 93))
        reload(13, 13, obj8=56)
        self.commit(write("remove", 13, 2, 94, item=8, obj=56, painted=True))
        stock = reload(13, 14)

        # Select the higher key first. The reloaded copy supplies all three
        # channels, including zeroes, without passing a paint flag to placement.
        self.commit(write("replace", 14, 0, 95, item=8, obj=57, snapshot=stock))
        remaining = reload(13, 15, obj8=57)
        self.commit(write("replace", 14, 0, 96, item=8, obj=58, snapshot=stock), "rps_world_decor_guard")
        self.commit(write("replace", 13, 0, 97, item=7, obj=58, snapshot=remaining))
        reload(14, 15, obj7=58, obj8=57)

        self.commit(write("remove", 15, 1, 98, item=8, obj=57, painted=True))
        reload(14, 16, obj7=58)
        self.commit(write("remove", 14, 1, 99, item=7, obj=58))
        stock = reload(15, 16)
        self.commit(write("replace", 15, 0, 100, item=7, obj=59, snapshot=stock))
        remaining = reload(16, 16, obj7=59)
        self.commit(write("replace", 16, 0, 101, item=8, obj=60, snapshot=remaining))
        reload(16, 17, obj7=59, obj8=60)

    def test_stale_cas_wrong_placement_and_nonce_collision_roll_back_world(self):
        self.seed()
        self.commit(write("place", 11, 0, 0), "rps_world_decor_guard")
        place = write("place", 11, 0, 90)
        self.commit(place)
        self.commit(place, "rps_world_decor")
        self.commit(write("move", 11, 1, 91), "rps_world_decor_guard")
        self.commit(write("paint", 12, 1, 90, painted=True), "rps_collection_receipt")
        self.commit(write("remove", 12, 1, 90), "rps_collection_receipt")
        self.sql("UPDATE rps_collection_placement SET placerGuid=303")
        self.commit(write("remove", 12, 1, 92), "rps_world_decor_guard")

    def test_stale_follower_rolls_back_root_and_group_uses_one_receipt(self):
        self.seed()
        self.seed(8, origin=2)
        child = dict(item=8, obj=56, origin=2)
        self.commit(write("place", 11, 0, 90))
        self.commit(write("place", 11, 0, 91, **child))
        move = write("move", 12, 1, 92)
        self.commit(move + write("move", 11, 1, 92, root=False, **child), "rps_world_decor_guard")
        self.commit(move + write("move", 12, 1, 92, root=False, **child))
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_receipt WHERE actorGuid=202 AND requestId=92"), "1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item JOIN rps_collection_placement USING(itemId) "
                                  "WHERE revision=13 AND posX=9.5"), "2")

    def test_detach_uses_innodb_topology_guards_and_returns_just_one_copy(self):
        # Keep FOR UPDATE in the production guards. The SQLite fixture only
        # tests the predicates. Simulate an extra edge after the graph snapshot.
        if __package__:
            from .test_gdecor_group_store import sql
        else:
            from test_gdecor_group_store import sql
        guard = "INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        support = sql(guard + "WHERE NOT EXISTS (SELECT 1 FROM rps_world_decor WHERE id=")
        topology = sql(guard + "WHERE EXISTS (SELECT 1 FROM rps_world_decor_link WHERE childId IN (")
        for i in range(4):
            self.seed(7 + i)
            self.commit(write("place", 11, 0, 90 + i, item=7 + i, obj=55 + i))
        self.sql("INSERT INTO rps_world_decor_link (childId,parentId,localX,localY,localZ,rotX,rotY,rotZ,rotW) "
                 "VALUES (56,55,0,0,0,0,0,0,1),(57,56,0,0,0,0,0,0,1),(58,57,0,0,0,0,0,0,1)")
        scene = ("SELECT objectId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale,dye0,dye1,dye2 "
                 "FROM rps_collection_placement JOIN rps_collection_item USING(itemId) "
                 "WHERE objectId<>56 ORDER BY objectId")
        before = self.sql(scene)
        # A stale root plan missed the last edge. Even the receipt and dyes
        # written before the guard have to roll back.
        stale = (write("remove", 12, 1, 94)
                 + write("unlink", 12, 1, 94, item=8, obj=56, root=False)
                 + write("unlink", 12, 1, 94, item=9, obj=57, root=False)
                 + "DELETE FROM rps_world_decor_link WHERE childId IN (56,57);\n"
                 + topology.format("55,56,57", "55,56,57") + ";")
        self.commit(stale, "rps_world_decor_guard")
        middle = (write("remove", 12, 1, 94, item=8, obj=56)
                  + write("unlink", 12, 1, 94, item=9, obj=57, root=False)
                  + "DELETE FROM rps_world_decor_link WHERE childId IN (56,57);\n"
                  + topology.format("56,57", "56") + ";")
        self.commit(support.format(55, 202, 2, 0, 42, 3) + ";\n" + middle, "rps_world_decor_guard")
        valid = support.format(55, 202, 1, 0, 42, 3) + ";\n" + middle
        self.commit(valid)
        self.commit(valid, "rps_world_decor_guard")
        self.assertEqual(self.sql(scene), before)
        self.assertEqual(self.sql("SELECT childId,parentId FROM rps_world_decor_link"), "58\t57")
        self.assertEqual(self.sql("SELECT itemId,dye0,dye1,dye2 FROM rps_collection_item WHERE state=0"),
                         "8\t13\t0\t29")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_receipt WHERE requestId=94"), "1")

    def test_staff_deletion_retires_copy_without_producing_stock(self):
        self.commit(write("place", 0, 0, 90, origin=1))
        self.commit(write("remove", 1, 1, 91, origin=1))
        self.assertEqual(self.sql("SELECT itemId,authorGuid,bnetAccountId,origin,state,revision FROM rps_collection_item"),
                         f"{2**63 + 55}\t202\t0\t1\t3\t2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "0")
        self.assertEqual(self.sql("SELECT removed FROM rps_world_decor"), "1")


if __name__ == "__main__":
    unittest.main()
