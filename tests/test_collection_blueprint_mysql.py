"""Opt-in InnoDB tests on an isolated MySQL. See test_collection_write_mysql.py.

Run the blueprint schema probe and save formatter from the server. Replay the
world and copy CAS statements with a stale last member or a repeated token.
Every verification reconnects to the test's private shared-memory endpoint.
"""

import ast
import re
import struct
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

if __package__:
    from . import test_collection_home_mysql as home
else:
    import test_collection_home_mysql as home


mysql = home.mysql
STORAGE = mysql.ROLEPLAY / "RoleplayCollectionBlueprintStorage.cpp"


def statement(method, *args):
    """Keep the live server's filters and member ordering in the SQL under test."""
    source = STORAGE.read_text(encoding="utf-8").split(f"    bool {method}(", 1)[1]
    query = re.search(r'(?:StringFormat|PAppend)\(\s*((?:"[^"]*"\s*)+),', source.split("\n    }", 1)[0])
    return ast.literal_eval(f"({query[1]})").format(*args) + ";"


def probe_source():
    source = STORAGE.read_text(encoding="utf-8")

    def function(unit, signature, indent):
        body = (mysql.ROLEPLAY / unit).read_text(encoding="utf-8")
        start = body.index(signature)
        end = body.index("\n" + " " * indent + "}", start)
        return body[start:end+indent+2]

    def block(tag):
        body = source.split("// BEGIN BLUEPRINT " + tag, 1)[1]
        body, end, _ = body.partition("// END BLUEPRINT " + tag)
        if not end:
            raise ValueError(f"Unterminated blueprint {tag} block")
        return body

    return r"""
        #include "DatabaseEnv.h"
        #include "StringFormat.cpp"
        #include "RoleplayCollectionBlueprint.h"
        #include "RoleplayCollectionBlueprintStorage.h"
        #include "RoleplayWorldDecorLinks.h"
        namespace RpsWorldDecor::Links {
    """ + function("RoleplayWorldDecorLinks.cpp", "void Guard(", 4) + r"""
        }
        namespace RpsCollection::Blueprint {
        namespace Decor = RpsWorldDecor;
        namespace Store = Decor::Store;
    """ + block("SCHEMA") + block("SAVE") + function("RoleplayCollectionBlueprint.cpp", "Store::Payment Receipt(", 8) + r"""
        }
        int main(int argc, char** argv) {
            using namespace RpsCollection::Blueprint;
            if (argc == 1) {
                std::cout << Schema << ";";
                return 0;
            }
            Recorder tx;
            if (argc == 7) {
                Context scope{};
                scope.Actor = std::stoull(argv[2]);
                scope.Bnet = std::stoul(argv[4]);
                scope.Service = std::stoi(argv[5]) != 0;
                Receipt(scope, std::stoull(argv[1]), std::stoull(argv[3]), std::stoul(argv[6]))(&tx);
                return 0;
            }
            bool service = std::stoi(argv[2]) != 0;
            std::vector<Part> parts(3);
            for (unsigned i = 0; i != parts.size(); ++i) {
                auto& row = parts[i];
                row.Entry = 70;
                row.Parent = i;
                row.Dyes = {13+i, 98-i, i};
            }
            parts.back().Parent = std::stoul(argv[5]);
            parts.back().X = -2.81235671f;
            parts.back().Y = 1.125f;
            parts.back().Z = 3.75f;
            parts.back().RotX = 0.5f;
            parts.back().RotY = -0.5f;
            parts.back().RotZ = parts.back().RotW = 0.5f;
            parts.back().Scale = 1.1726824f;
            AppendSave(&tx, std::stoul(argv[1]), service, argv[3], parts, std::stoull(argv[4]));
        }
    """


class BlueprintTransactions(mysql.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        for name, compile_test in (("layout", lambda path: home.compile_probe(path, probe_source())),
                                   ("world", mysql.compile_probe)):
            directory = tempfile.TemporaryDirectory()
            cls.addClassCleanup(directory.cleanup)
            setattr(cls, name, compile_test(Path(directory.name)))
        cls.schema = subprocess.check_output([cls.layout], text=True)
        super().setUpClass()

    def snapshot(self):
        return self.sql("""
            SELECT * FROM rps_collection_blueprint ORDER BY blueprintId;
            SELECT * FROM rps_collection_blueprint_part ORDER BY blueprintId,partNo;
            SELECT * FROM rps_collection_blueprint_receipt ORDER BY token;
            SELECT * FROM rps_world_decor ORDER BY id;
            SELECT * FROM rps_world_decor_link ORDER BY childId;
            SELECT * FROM rps_world_decor_dye ORDER BY id;
            SELECT * FROM rps_world_decor_guard;
            SELECT * FROM rps_collection_item ORDER BY itemId;
            SELECT * FROM rps_collection_placement ORDER BY itemId;
            SELECT * FROM rps_collection_receipt ORDER BY actorGuid,requestId;
        """)

    def transaction(self, statements, conflict=None):
        if conflict:
            before = self.snapshot()
        self.sql("START TRANSACTION;\n" + statements + "\nCOMMIT;", conflict)
        if conflict:
            self.assertEqual(self.snapshot(), before)

    def save(self, bnet=10, service=False, name="Фонарь '🦊'", request=81, parent=2):
        return subprocess.check_output([self.layout, str(bnet), str(int(service)), name.encode().hex(),
                                        str(request), str(parent)], text=True)

    def receipt(self, token, *, layout=0, bnet=10, service=False, count=3):
        args = (token, 202, layout, bnet, int(service), count)
        return subprocess.check_output([self.layout, *map(str, args)], text=True)

    def test_roundtrip_keeps_geometry_chain_and_separate_colors_on_rerun(self):
        self.assertEqual(self.sql(self.schema), "24\t5\t1")
        self.transaction(self.save())
        before = self.snapshot()
        self.sql(mysql.housing_sql.read("characters"))
        self.assertEqual(self.snapshot(), before)
        self.assertEqual(self.sql("SELECT name,partCount FROM rps_collection_blueprint"), "Фонарь '🦊'\t3")
        rows = [line.split("\t") for line in self.sql(statement("Read", 10, 0, 1, 129)).splitlines()]
        self.assertEqual([r[3:6] + r[14:] for r in rows], [
            "1 0 70 13 98 0".split(), "2 1 70 14 97 1".split(), "3 2 70 15 96 2".split()])
        self.assertEqual(struct.pack("8f", *map(float, rows[-1][6:14])),
                         struct.pack("8f", -2.81235671, 1.125, 3.75, .5, -.5, .5, .5, 1.1726824))

    def test_startup_rejects_missing_receipt_key(self):
        self.sql("ALTER TABLE rps_collection_blueprint_receipt DROP PRIMARY KEY")
        self.assertEqual(self.sql(self.schema), "24\t4\t1")

    def test_scope_and_nonreplayable_save(self):
        self.transaction(self.save())
        self.transaction(self.save(request=82), "uq_blueprint_name")
        self.transaction(self.save(name="Повтор"), "uq_blueprint_request")
        self.transaction(self.save(service=True))
        self.transaction(self.save(bnet=20))
        before = self.snapshot()
        for bnet, service in ((20, 0), (10, 1)):
            self.assertEqual(self.sql(statement("Read", bnet, service, 1, 129)), "")
            self.sql(statement("Erase", bnet, service, 1))
            self.assertEqual(self.snapshot(), before)
        self.assertEqual(self.sql(statement("List", 10, 0, 10, 0)), "1\tФонарь '🦊'\t3")
        self.assertEqual(self.sql(statement("List", 10, 0, 10, 10)), "NULL\tNULL\tNULL")
        self.sql(statement("Erase", 10, 0, 1))
        self.assertEqual(self.sql("SELECT bnetAccountId,service,COUNT(*),SUM(dye0) FROM "
                                  "rps_collection_blueprint JOIN rps_collection_blueprint_part USING(blueprintId) "
                                  "GROUP BY bnetAccountId,service ORDER BY bnetAccountId").split(),
                         "10 1 3 42 20 0 3 42".split())
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item"), "0")

    def test_invalid_last_parent_rolls_back_whole_layout(self):
        for parent in (0, 3, 4):
            with self.subTest(parent=parent):
                result = subprocess.run(self.client, input=self.use + "START TRANSACTION;\n"
                                        + self.save(parent=parent) + "\nCOMMIT;\n", **self.options)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("chk_blueprint_part_order", result.stderr)
                self.assertEqual(self.snapshot(), "")

    def batch(self, token, nonce, *, remove=False, stale=False, conflict=None, **options):
        # Use the same SQL generators as the normal editor. The blueprint
        # receipt is deliberately last, after all copies and edges changed.
        commands = ""
        for i in range(3):
            rev = 12 if remove else 11
            commands += mysql.write("remove" if remove else "place", rev - int(stale and i == 2),
                                    int(remove), nonce, item=7+i, obj=55+i, root=i == 0,
                                    parent=54+i if i else 0, painted=i == 1, probe=self.world)
            if i:
                if remove:
                    commands += f"DELETE FROM rps_world_decor_link WHERE childId={55+i};\n"
                else:
                    commands += f"INSERT INTO rps_world_decor_link VALUES ({55+i},{54+i},0,0,0,0,0,0,1);\n"
        self.transaction(commands + self.receipt(token, **options), conflict)

    def test_spawn_requires_existing_layout_with_matching_owner_mode_and_member_count(self):
        self.transaction(self.save())
        for key in (7, 8, 9):
            mysql.CollectionWrite.seed(self, key)
        self.sql("UPDATE rps_collection_item SET dye0=0,dye1=77 WHERE itemId=8")
        for wrong in (dict(bnet=20), dict(service=True), dict(count=2)):
            self.batch(110, 97, layout=1, conflict=home.GUARD, **wrong)
        self.batch(110, 97, layout=1)
        self.sql(statement("Erase", 10, 0, 1))
        self.assertEqual(self.sql("SELECT token FROM rps_collection_blueprint_receipt"), "110")
        self.transaction(self.receipt(111, layout=1), home.GUARD)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "3")

    def test_final_copy_cas_and_duplicate_token_abort_all_inventory_and_link_writes(self):
        for key in (7, 8, 9):
            mysql.CollectionWrite.seed(self, key)
        self.sql("UPDATE rps_collection_item SET dye0=0,dye1=77 WHERE itemId=8")
        self.batch(100, 91, stale=True, conflict=home.GUARD)
        self.batch(100, 92)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_link"), "2")
        self.batch(100, 93, remove=True, conflict="rps_collection_blueprint_receipt")
        self.batch(101, 94, remove=True, stale=True, conflict=home.GUARD)
        self.batch(101, 95, remove=True)
        self.assertEqual(self.sql("SELECT itemId,state,revision,dye0,dye1,dye2 FROM "
                                  "rps_collection_item ORDER BY itemId").split(),
                         "7 0 13 13 0 29 8 0 13 0 77 29 9 0 13 13 0 29".split())
        for table in ("rps_collection_placement", "rps_world_decor_link", "rps_world_decor_dye"):
            self.assertEqual(self.sql(f"SELECT COUNT(*) FROM {table}"), "0")
        self.assertEqual(self.sql("SELECT token FROM rps_collection_blueprint_receipt ORDER BY token").split(),
                         ["100", "101"])

    def test_staff_concurrent_same_token_with_fresh_spawn_ids_publishes_only_one_group(self):
        # Staff placement never consumes stock. Neither a stale item revision
        # nor duplicate world IDs can stop this replay. Only the receipt can.
        def commands(root):
            parent = mysql.write("place", 0, 0, root, obj=root, origin=1, probe=self.world)
            child = mysql.write("place", 0, 0, root, obj=root+1, origin=1, probe=self.world,
                                root=False, parent=root)
            edge = f"INSERT INTO rps_world_decor_link VALUES ({root+1},{root},0,0,0,0,0,0,1);"
            return (self.use + "START TRANSACTION;\n" + parent + child + edge + "\n"
                    + self.receipt(118, service=True, count=2) + "\nCOMMIT;\n")

        with ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(lambda sql: subprocess.run(self.client, input=sql, **self.options),
                                    [commands(55), commands(70)]))
        winner, loser = sorted(results, key=lambda result: result.returncode)
        self.assertEqual(winner.returncode, 0, winner.stderr)
        self.assertRegex(loser.stderr, "ERROR 1062 .*rps_collection_blueprint_receipt")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_blueprint_receipt"), "1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_link"), "1")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_item WHERE origin=1 AND state=1"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "2")


if __name__ == "__main__":
    unittest.main()
