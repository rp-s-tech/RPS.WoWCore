"""Opt-in house transactions and restart queries. Run like test_collection_write_mysql.py.

The probe calls HomeWrite::Append or AppendGuest. It supplies the native property statements
and their parameters in HomeScene order without a live Housing instance.
Each snapshot is read from a new connection using the startup SQL.
"""

import ast
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

if __package__:
    from . import test_collection_write_mysql as mysql
else:
    import test_collection_write_mysql as mysql


def startup_query(name):
    source = (mysql.ROLEPLAY / "RoleplayCollectionLoad.cpp").read_text(encoding="utf-8")
    match = re.search(rf"QueryResult {name} = CharacterDatabase\.Query\((.*?)\);", source, re.S)
    if not match:
        raise ValueError(f"Missing startup query {name}")
    return ast.literal_eval(f"({match[1]})")


def property_statement(name):
    path = mysql.ROOT / "src/server/database/Database/Implementation/CharacterDatabase.cpp"
    match = re.search(rf'PrepareStatement\({name},\s*("[^"]*"),\s*CONNECTION_ASYNC\);',
                      path.read_text(encoding="utf-8"))
    if not match:
        raise ValueError(f"Missing property statement {name}")
    return match[1].replace("?", "{}")


def room_capacity():
    limits = (mysql.ROLEPLAY.parent / "Housing/HousingDefines.h").read_text(encoding="utf-8")
    return int(re.search(r"MAX_HOUSING_DECOR_PER_ROOM\s*=\s*(\d+);", limits)[1])


def probe_source(extra_definitions="", extra_handlers=""):
    scene = (mysql.ROLEPLAY / "RoleplayCollectionHomeScene.cpp").read_text(encoding="utf-8")
    room_check, capacity_check = re.findall(
        r'tx->PAppend\(((?:"[^"]*"\s*)+),\s*change\.PropertyId, room\.Guid', scene)
    capacity_condition = re.search(r'if \((house\.GetPropertySnapshotAccount\(\).*?)\)\s*tx->PAppend', scene)[1]
    links = (mysql.ROLEPLAY / "RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
    start = links.index("    void Guard(")
    guard = links[start:links.index("\n    }", start) + 6]
    return r"""
        #include "DatabaseEnv.h"
        #include "StringFormat.cpp"
        #include "RoleplayWorldDecorLinks.h"
        #include "RoleplayServerCollection.cpp"
        #include "RoleplayCollectionHomeWrite.cpp"
        namespace RpsWorldDecor::Links {
    """ + guard + r"""
        }
    """ + extra_definitions + r"""
        int main(int argc, char** argv) {
            using namespace RpsCollection;
            using RpsWorldDecor::Links::Guard;
            std::string op = argv[1];
            uint64 nonce = std::stoull(argv[3]), actor = std::stoull(argv[4]);
            bool standalone = std::stoi(argv[6]);
            Scope home = standalone ? Scope{Area::House,82,2783,0,0,1,0} : Scope{Area::House,81,5001,2,0,1,11};
            Placement pose{home,55,202,{-1.25f,11.5f,12},{0,0,1,0},1.5f};
            if (op.starts_with("catalog_")) {
                pose.Object = (uint64(1) << 63) + 55;
                op.erase(0, 8);
            }
            bool const xyz = op.starts_with("xyz");
            uint64 const room = op == "place" || xyz ? 901 : 902;
            Item before;
            before.Key = std::stoull(argv[5]);
            before.Author = 101;
            before.Account = 10;
            before.Source = Origin(std::stoi(argv[7]));
            before.Revision = std::stoull(argv[2]);
            before.Go = 40;
            before.Decor = 70;
            before.PairVersion = 1;
            before.Colors = {13,0,29};
            if (op != "place") {
                before.Status = State::Placed;
                before.Placed = pose;
                if (op == "return_moved" || op == "repeat_room")
                    before.Placed->Position.X = 9.5f;
            }
            Item after = before;
            ++after.Revision;
            if (op == "return" || op == "return_moved") {
                after.Placed.reset();
                after.Status = State::Stored;
            } else {
                after.Status = State::Placed;
                after.Placed = pose;
                if (op == "move" || op == "same_room")
                    after.Placed->Position.X = 9.5f;
                if (xyz)
                    after.Placed->Position = {9.5f,-3.25f,13.75f};
                if (op == "rotate" || op == "xyz_rotate")
                    after.Placed->Rotation = {0,0,0,1};
                if (op == "resize" || op == "xyz_resize")
                    after.Placed->Scale = 1.25f;
                if (op == "recolor")
                    after.Colors[1] = 77;
                if (op == "reassign")
                    after.Placed->Placer = actor;
            }
            Recorder tx;
    """ + extra_handlers + r"""
            if (argc > 8)
                HomeWrite::AppendGuest(&tx, before, after, actor, nonce, std::stoull(argv[8]));
            else
                HomeWrite::Append(&tx, before, after, actor, nonce);
            if (after.Placed)
                tx.PAppend(""" + room_check + r""", home.Scene, room, 0, 0, 0, 0);
            // Run the production capacity predicate even if the guest believes
            // this is a move within one room and the persisted room differs.
            struct House {
                bool Guest;
                bool GetPropertySnapshotAccount() const { return Guest; }
            } house{argc > 8};
            enum class Operation { Place, Move, Remove };
            struct Edit { Operation Op; bool ChangedRoom; } change{
                !before.Placed ? Operation::Place : !after.Placed ? Operation::Remove : Operation::Move,
                before.Placed && after.Placed && !xyz && op != "same_room" && op != "repeat_room"};
            if (after.Placed && (""" + capacity_condition + r"""))
                tx.PAppend(""" + capacity_check + ", home.Scene, room, pose.Object, " + str(room_capacity()) + r""");
            if (before.Placed) {
                tx.PAppend(""" + property_statement("CHAR_DEL_PROPERTY_DECOR_SINGLE") + r""", home.Scene, pose.Object);
                Guard(&tx);
            }
            if (after.Placed) {
                auto const& p = *after.Placed;
                tx.PAppend(""" + property_statement("CHAR_INS_PROPERTY_DECOR") + r""",
                    home.Scene, p.Object, after.Decor, p.Position.X, p.Position.Y, p.Position.Z,
                    p.Rotation[0], p.Rotation[1], p.Rotation[2], p.Rotation[3], p.Scale,
                    after.Colors[0], after.Colors[1], after.Colors[2], room,
                    0, 1000, 0, "'RPS_COLLECTION'", 0, 0, 0);
                Guard(&tx);
            }
        }
    """


def compile_probe(directory, source=None):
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
    (directory / "probe.cpp").write_text(source or probe_source(), encoding="utf-8")
    includes = (directory, mysql.ROLEPLAY, mysql.ROOT / "src/common", mysql.ROOT / "src/common/Utilities",
                mysql.ROOT / "dep/fmt/include")
    subprocess.run(["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/DFMT_HEADER_ONLY",
                    *(f"/I{path}" for path in includes), "probe.cpp"], cwd=directory, check=True)
    return directory / "probe.exe"


GUARD = "rps_world_decor_guard"


class HomeFixture(mysql.IsolatedMySQL):
    probe_source = staticmethod(probe_source)

    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.probe = compile_probe(Path(temp.name), cls.probe_source())
        cls.homes = startup_query("homes")
        cls.schema = startup_query("schema")
        super().setUpClass()

    def setUp(self):
        super().setUp()
        self.sql("""
            INSERT INTO rps_property (propertyId,ownerGuid,bnetAccountId,profileId,mapId,generation) VALUES
                (80,303,20,1,5001,1),(81,202,10,1,5001,2),(82,202,10,2,2783,1);
            INSERT INTO rps_property_scene (propertyId) VALUES (80),(81),(82);
            INSERT INTO rps_property_rooms (propertyId,id,houseRoomId) VALUES
                (81,901,701),(81,902,702),(82,901,701),(82,902,702);
            INSERT INTO rps_property_unit (unitId,templateId,propertyId,ownerGuid,mapId,generation,revision,
                status,contract,name) VALUES (11,80,81,202,5001,2,1,3,1,'A');
        """)

    def write(self, op, revision, nonce, *, actor=202, item=7, standalone=False, origin=0,
              grant_revision=None, conflict=None, expire_before_receipt=False):
        args = (op, revision, nonce, actor, item, int(standalone), origin)
        if grant_revision is not None:
            args += (grant_revision,)
        commands = subprocess.check_output([self.probe, *map(str, args)], text=True)
        if expire_before_receipt:
            # Advance only this connection's clock. Do not interrupt a SQL
            # statement/ROW_COUNT guard pair or depend on real lock latency.
            receipt = "INSERT INTO rps_collection_receipt"
            self.assertEqual(commands.count(receipt), 1)
            commands = "SET timestamp=1700000000;\n" + commands.replace(
                receipt, "SET timestamp=1700000001;\n" + receipt)
        snapshot = """
            SELECT * FROM rps_property_decor ORDER BY propertyId,id;
            SELECT * FROM rps_collection_item ORDER BY itemId;
            SELECT * FROM rps_collection_placement ORDER BY itemId;
            SELECT * FROM rps_collection_grant ORDER BY itemId,characterGuid;
            SELECT * FROM rps_collection_receipt ORDER BY actorGuid,requestId;
        """
        if conflict:
            before = self.sql(snapshot)
        self.sql("START TRANSACTION;\n" + commands + "\nCOMMIT;", conflict)
        if conflict:
            self.assertEqual(self.sql(snapshot), before)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_guard"), "0")


class HomeTransactions(HomeFixture):
    def verify(self, nonce, actor=202, decor_id=55):
        source = (mysql.ROLEPLAY / "RoleplayCollectionHome.cpp").read_text(encoding="utf-8")
        query = re.search(r'std::string sql = Trinity::StringFormat\(\s*((?:"[^"]*"\s*)+),\s*([^,]+),', source)
        self.assertEqual(query[2], "write.ActorGuid.GetCounter()")
        return self.sql(ast.literal_eval(f"({query[1]})").format(actor, nonce, 81, decor_id, 7, 10)).split()

    def allow_guest(self):
        self.sql("INSERT INTO rps_collection_grant (itemId,characterGuid,scopeType,scopeId,unitId,generation,"
                 "actions,expiresAt,revision) VALUES (7,404,1,81,11,2,1,0,5)")

    def test_address_upgrade_keeps_legacy_index_until_replacement_is_valid(self):
        # Reconstruct a legacy address with a conflicting, unrelated index.
        self.sql("""
            ALTER TABLE rps_property_unit ADD UNIQUE KEY uq_rps_unit_template(templateId);
            ALTER TABLE rps_property_unit DROP INDEX uq_rps_unit_address, DROP COLUMN contract;
            ALTER TABLE rps_property_unit ADD INDEX uq_rps_unit_address(name);
        """)
        migration = mysql.housing_sql.read("characters")
        refused = subprocess.run(self.client, input=self.use + migration, **self.options)
        self.assertNotEqual(refused.returncode, 0)
        self.assertRegex(refused.stderr, "ERROR 1061 .*uq_rps_unit_address")
        indexes = """
            SELECT index_name,non_unique,GROUP_CONCAT(column_name ORDER BY seq_in_index)
            FROM information_schema.statistics
            WHERE table_schema=DATABASE() AND table_name='rps_property_unit'
              AND index_name IN ('uq_rps_unit_template','uq_rps_unit_address')
            GROUP BY index_name, non_unique ORDER BY index_name;
        """
        self.assertEqual(self.sql(indexes), "uq_rps_unit_address\t1\tname\nuq_rps_unit_template\t0\ttemplateId")
        self.sql("ALTER TABLE rps_property_unit DROP INDEX uq_rps_unit_address;")
        self.sql(migration)
        self.sql("INSERT INTO rps_property_unit(unitId,templateId,mapId,generation,revision,name,contract) "
                 "VALUES(12,80,5001,1,1,'B',2);")
        self.sql(migration)
        self.assertEqual(self.sql(indexes), "uq_rps_unit_address\t0\ttemplateId,name")
        self.assertEqual(self.sql("SELECT unitId,ownerGuid,propertyId,contract FROM rps_property_unit ORDER BY unitId"),
                         "11\t202\t81\t0\n12\t0\tNULL\t2")

    def test_catalog_guid_preserves_high_bit_through_restart_guest_move_and_return(self):
        mysql.CollectionWrite.seed(self)
        guid = (1 << 63) + 55
        self.write("catalog_place", 11, 90)
        self.assertEqual(self.verify(90, decor_id=guid),
                         ["12", "1", f"ok:7:12:{guid}", "81", str(guid), "RPS_COLLECTION"])
        self.assertEqual(self.sql(self.homes).split()[14], str(guid))
        self.allow_guest()
        self.write("catalog_move", 12, 91, actor=404, grant_revision=5)
        self.assertEqual(self.verify(91, 404, guid)[2], f"ok:7:13:{guid}")
        self.assertEqual(self.sql(self.homes).split()[14], str(guid))
        self.write("catalog_return_moved", 13, 92)
        self.assertEqual(self.verify(92, decor_id=guid), ["14", "0", f"ok:7:14:{guid}"] + ["NULL"] * 3)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_grant"), "0")
        self.assertEqual(self.sql("SELECT dye0,dye1,dye2 FROM rps_collection_item"), "13\t0\t29")

    def test_guest_catalog_xyz_changes_only_position_and_revision_for_exact_unsigned_id(self):
        mysql.CollectionWrite.seed(self)
        guid = (1 << 63) + 55
        # A native row sharing the low bits must not be modified by the move.
        self.sql("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,roomGuid) VALUES (81,55,71,901)")
        self.write("catalog_place", 11, 90)
        self.allow_guest()
        untouched = """
            SELECT ownerGuid,bnetAccountId FROM rps_property WHERE propertyId=81;
            SELECT * FROM rps_property_decor WHERE id=55;
            SELECT * FROM rps_collection_grant;
        """
        original = self.sql(untouched)
        for op, revision, grant in (("xyz_rotate", 12, 5), ("xyz_resize", 12, 5), ("xyz", 11, 5), ("xyz", 12, 4)):
            with self.subTest(op=op, revision=revision, grant=grant):
                self.write("catalog_" + op, revision, 91, actor=404, grant_revision=grant, conflict=GUARD)
        self.write("catalog_xyz", 12, 91, actor=404, grant_revision=5)
        self.assertEqual(self.sql(untouched), original)
        self.assertEqual(self.sql(self.homes).split(),
                         f"7 13 101 10 0 1 1 40 70 1 13 0 29 seed:7 {guid} 202 1 81 5001 2 0 1 11 "
                         "9.5 -3.25 13.75 0 0 1 0 1.5".split())
        self.assertEqual(self.sql("SELECT propertyId,id,houseDecorId,roomGuid,posX,posY,posZ,rotX,rotY,rotZ,rotW,"
                                  "scale,dyeSlot0,dyeSlot1,dyeSlot2,placementTime,sourceValue FROM rps_property_decor "
                                  f"WHERE id={guid}").split(),
                         f"81 {guid} 70 901 9.5 -3.25 13.75 0 0 1 0 1.5 13 0 29 1000 RPS_COLLECTION".split())
        self.assertEqual(self.verify(91, 404, guid),
                         ["13", "1", f"ok:7:13:{guid}", "81", str(guid), "RPS_COLLECTION"])

    def test_guest_moves_rooms_and_position_with_own_receipt_but_owner_keeps_the_copy(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        self.allow_guest()
        # The owner and guest may independently use nonce 90.
        self.write("room", 12, 90, actor=404, grant_revision=5)
        self.assertEqual(self.sql("SELECT roomGuid FROM rps_property_decor"), "902")
        self.assertEqual(self.verify(90, 404), ["13", "1", "ok:7:13:55", "81", "55", "RPS_COLLECTION"])
        self.assertEqual(self.verify(90, 202)[2], "ok:7:12:55")
        self.write("same_room", 13, 90, actor=404, grant_revision=5, conflict="rps_collection_receipt")
        self.sql("UPDATE rps_collection_grant SET expiresAt=UNIX_TIMESTAMP()+600, revision=6")
        self.write("same_room", 13, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.write("same_room", 13, 91, actor=404, grant_revision=6)
        self.assertEqual(self.sql(self.homes).split(),
                         "7 14 101 10 0 1 1 40 70 1 13 0 29 seed:7 55 202 1 81 5001 2 0 1 11 "
                         "9.5 11.5 12 0 0 1 0 1.5".split())
        payload, result = self.sql("SELECT payload,result FROM rps_collection_receipt "
                                   "WHERE actorGuid=404 AND requestId=91").split("\t")
        self.assertIn(":grant=6", payload)
        self.assertEqual(result, "ok:7:14:55")
        self.write("return_moved", 14, 92, actor=404, grant_revision=6, conflict=GUARD)
        self.write("return_moved", 14, 92)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_grant"), "0")
        self.assertEqual(self.sql("SELECT bnetAccountId,state,revision FROM rps_collection_item"), "10\t0\t15")

    def test_guest_permission_is_move_only_and_rechecked_in_the_transaction(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        self.write("move", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.allow_guest()
        for op in ("rotate", "resize", "recolor", "reassign", "return"):
            with self.subTest(op=op):
                self.write(op, 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.write("move", 12, 91, actor=404, grant_revision=0, conflict=GUARD)
        self.write("move", 12, 91, actor=405, grant_revision=5, conflict=GUARD)
        self.sql("UPDATE rps_collection_grant SET characterGuid=202")
        self.write("move", 12, 91, actor=202, grant_revision=5, conflict=GUARD)
        self.sql("UPDATE rps_collection_grant SET characterGuid=404,expiresAt=1")
        self.write("move", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.sql("UPDATE rps_collection_grant SET expiresAt=0")
        self.sql("UPDATE rps_property_unit SET generation=3")
        self.write("move", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.sql("UPDATE rps_property_unit SET generation=2")
        # Simulate an older schema lacking the current move-only CHECK.
        self.sql("ALTER TABLE rps_collection_grant DROP CHECK chk_collection_grant; "
                 "UPDATE rps_collection_grant SET actions=2")
        self.write("move", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.sql("UPDATE rps_collection_grant SET actions=1")
        self.write("move", 12, 91, actor=404, grant_revision=5)

    def test_guest_grant_cannot_follow_an_object_number_into_another_home(self):
        mysql.CollectionWrite.seed(self)
        mysql.CollectionWrite.seed(self, 8, origin=2)
        self.write("place", 11, 90)
        self.write("place", 11, 91, item=8, origin=2, standalone=True)
        self.allow_guest()
        self.write("move", 12, 92, actor=404, item=8, origin=2, standalone=True, grant_revision=5, conflict=GUARD)
        self.write("move", 12, 92, actor=404, grant_revision=5)
        self.assertEqual(self.sql("SELECT propertyId,id,posX FROM rps_property_decor ORDER BY propertyId"),
                         "81\t55\t9.5\n82\t55\t-1.25")

    def test_guest_grant_expiring_during_write_rolls_back_pose_and_receipt(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        self.allow_guest()
        self.sql("UPDATE rps_collection_grant SET expiresAt=1700000001")
        self.write("move", 12, 91, actor=404, grant_revision=5, expire_before_receipt=True, conflict=GUARD)
        self.sql("UPDATE rps_collection_grant SET expiresAt=1700000002")
        self.write("move", 12, 91, actor=404, grant_revision=5, expire_before_receipt=True)
        self.assertEqual(self.sql("SELECT createdAt FROM rps_collection_receipt WHERE actorGuid=404"), "1700000001")

    def test_guest_room_change_checks_capacity_against_persisted_decor(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        self.allow_guest()
        limit = room_capacity()
        occupants = ",".join(f"(81,{n + 100},71,902)" for n in range(limit))
        self.sql("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,roomGuid) VALUES " + occupants)
        self.write("room", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        # The guest still sees item 55 in room 902. It is now in 901, so all
        # slots in 902 belong to other copies, even with ChangedRoom=false.
        self.write("same_room", 12, 91, actor=404, grant_revision=5, conflict=GUARD)
        self.sql("DELETE FROM rps_property_decor WHERE propertyId=81 AND id=100")
        self.write("room", 12, 91, actor=404, grant_revision=5)
        self.write("same_room", 13, 92, actor=404, grant_revision=5)
        self.write("repeat_room", 14, 93, actor=404, grant_revision=5)
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_property_decor WHERE roomGuid=902"), str(limit))
        self.assertEqual(self.sql("SELECT roomGuid,posX FROM rps_property_decor WHERE id=55"), "902\t-1.25")

    def test_confirm_and_missing_room(self):
        mysql.CollectionWrite.seed(self)
        self.sql("UPDATE rps_property_rooms SET gridX=1 WHERE propertyId=81")
        self.write("place", 11, 90, conflict=GUARD)
        self.assertEqual(self.verify(90), ["11", "0"] + ["NULL"] * 4)
        self.sql("UPDATE rps_property_rooms SET gridX=0 WHERE propertyId=81 AND id=901")
        self.write("place", 11, 91)
        self.assertEqual(self.verify(91), ["12", "1", "ok:7:12:55", "81", "55", "RPS_COLLECTION"])
        self.write("move", 12, 92, conflict=GUARD)
        self.write("return", 12, 93)
        self.assertEqual(self.verify(93), ["13", "0", "ok:7:13:55"] + ["NULL"] * 3)

    def test_roundtrip_reopens_each_state_and_rolls_back_receipt_collision(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        self.assertEqual(self.sql(self.homes).split(),
                         "7 12 101 10 0 1 1 40 70 1 13 0 29 seed:7 55 202 1 81 5001 2 0 1 11 "
                         "-1.25 11.5 12 0 0 1 0 1.5".split())
        self.write("place", 11, 91, conflict=GUARD)
        self.write("move", 11, 91, conflict=GUARD)
        self.write("move", 12, 91)
        self.assertEqual(self.sql(self.homes).split()[23:], "9.5 11.5 12 0 0 1 0 1.5".split())
        self.assertEqual(self.sql("SELECT roomGuid FROM rps_property_decor"), "902")
        self.sql("INSERT INTO rps_collection_grant (itemId,characterGuid,scopeType,scopeId,unitId,generation,"
                 "actions,expiresAt) VALUES (7,404,1,81,11,2,1,0)")
        self.write("return_moved", 13, 91, conflict="rps_collection_receipt")
        self.write("return_moved", 13, 92)
        self.write("return_moved", 13, 93, conflict=GUARD)
        self.assertEqual(self.sql(self.homes).split(),
                         "7 14 101 10 0 1 0 40 70 1 13 0 29 seed:7".split() + ["NULL"] * 17)
        for table in ("rps_property_decor", "rps_collection_placement", "rps_collection_grant"):
            self.assertEqual(self.sql(f"SELECT COUNT(*) FROM {table}"), "0")
        self.assertEqual(self.sql("SELECT result FROM rps_collection_receipt WHERE actorGuid=202 ORDER BY requestId"),
                         "ok:7:12:55\nok:7:13:55\nok:7:14:55")

    def test_same_object_number_in_addressed_and_standalone_homes(self):
        mysql.CollectionWrite.seed(self)
        mysql.CollectionWrite.seed(self, 8, origin=2)
        self.write("place", 11, 90)
        self.write("place", 11, 91, item=8, origin=2, standalone=True)
        rows = [line.split() for line in self.sql(self.homes).splitlines()]
        self.assertEqual([row[14:23] for row in rows], [
            "55 202 1 81 5001 2 0 1 11".split(), "55 202 1 82 2783 0 0 1 0".split()])
        self.write("return", 12, 92, item=8, origin=2, standalone=True)
        self.assertEqual(self.sql("SELECT propertyId,id FROM rps_property_decor"), "81\t55")
        self.assertEqual(self.sql(self.homes).splitlines()[0].split(), rows[0])

    def test_room_only_move_and_template_or_attached_decor_are_guarded(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90)
        # A move between rooms can leave the entire transform unchanged.
        self.write("room", 12, 91)
        self.assertEqual(self.sql("SELECT roomGuid FROM rps_property_decor"), "902")
        self.assertEqual(self.sql(self.homes).split()[23:], "-1.25 11.5 12 0 0 1 0 1.5".split())
        self.sql("INSERT INTO rps_property_unit (unitId,templateId,mapId,generation,revision,name) "
                 "VALUES (12,81,5001,1,1,'B')")
        self.assertEqual(self.sql(self.homes), "")
        self.write("return", 13, 92, conflict=GUARD)
        self.sql("DELETE FROM rps_property_unit WHERE unitId=12")
        self.sql("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,roomGuid,parentDecorGuid) "
                 "VALUES (81,56,71,902,55)")
        self.assertEqual(self.sql(self.homes), "")
        self.write("move", 13, 92, conflict=GUARD)
        self.sql("DELETE FROM rps_property_decor WHERE id=56")
        self.write("return", 13, 92)

    def test_stale_owner_lease_and_copy_are_not_spent(self):
        mysql.CollectionWrite.seed(self)
        self.write("place", 11, 90, actor=404, conflict=GUARD)
        for table, change, undo in (
            ("rps_collection_item", "dye1=19", "dye1=0"),
            ("rps_collection_item", "bnetAccountId=20", "bnetAccountId=10"),
            ("rps_property_unit", "contract=0,paidUntil=1", "contract=1,paidUntil=0"),
            ("rps_property_unit", "generation=3", "generation=2"),
            ("rps_property_unit", "status=0", "status=3"),
        ):
            with self.subTest(change=change):
                self.sql(f"UPDATE {table} SET {change}")
                self.write("place", 11, 90, conflict=GUARD)
                self.sql(f"UPDATE {table} SET {undo}")
        self.write("place", 11, 90)
        self.sql("UPDATE rps_property_unit SET contract=0,paidUntil=1")
        self.assertEqual(self.sql(self.homes).split()[14], "55")
        self.write("move", 12, 91, conflict=GUARD)

    def test_broken_scene_rejects_the_entire_snapshot_and_house_write(self):
        mysql.CollectionWrite.seed(self)
        mysql.CollectionWrite.seed(self, 8)
        self.write("place", 11, 90)
        valid = self.sql(self.homes)
        self.assertEqual(len(valid.splitlines()), 2)
        for table, change, undo in (
            ("rps_property_unit", "ownerGuid=303", "ownerGuid=202"),
            ("rps_property_unit", "generation=3", "generation=2"),
            ("rps_property_decor", "houseDecorId=71", "houseDecorId=70"),
            ("rps_property_decor", "posX=11", "posX=-1.25"),
            ("rps_property_decor", "dyeSlot1=99", "dyeSlot1=0"),
            ("rps_property_decor", "sourceValue='rps_collection'", "sourceValue='RPS_COLLECTION'"),
            ("rps_property_decor", "roomGuid=0", "roomGuid=901"),
            ("rps_property_decor", "roomGuid=999", "roomGuid=901"),
            ("rps_property_decor", "locked=1", "locked=0"),
            ("rps_collection_placement", "objectId=56", "objectId=55"),
        ):
            with self.subTest(change=change):
                self.sql(f"UPDATE {table} SET {change}")
                self.assertEqual(self.sql(self.homes), "")
                self.write("return", 12, 91, conflict=GUARD)
                self.sql(f"UPDATE {table} SET {undo}")
                self.assertEqual(self.sql(self.homes), valid)
        self.sql("DELETE FROM rps_property_decor")
        self.assertEqual(self.sql(self.homes), "")
        self.write("move", 12, 91, conflict=GUARD)

    def test_room_coordinates_ignore_display_width_but_require_signed_int(self):
        self.sql("ALTER TABLE rps_property_rooms MODIFY gridX INT(11) NOT NULL DEFAULT 0")
        try:
            self.assertEqual(self.sql(self.schema), "42")
            self.sql("ALTER TABLE rps_property_rooms MODIFY gridX INT UNSIGNED NOT NULL DEFAULT 0")
            self.assertEqual(self.sql(self.schema), "41")
        finally:
            self.sql("ALTER TABLE rps_property_rooms MODIFY gridX INT NOT NULL DEFAULT 0")

    def test_orphan_marker_is_not_an_empty_snapshot_or_free_stock(self):
        self.assertEqual(self.sql(self.schema), "42")
        self.sql("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,roomGuid) VALUES (81,55,70,901)")
        self.assertEqual(self.sql(self.homes).split(), ["NULL"] * 31)
        self.sql("UPDATE rps_property_decor SET sourceValue='RPS_COLLECTION'")
        self.assertEqual(self.sql(self.homes), "")
        mysql.CollectionWrite.seed(self)
        self.assertEqual(self.sql(self.homes), "")
        self.sql("ALTER TABLE rps_property_decor RENAME COLUMN roomGuid TO missingRoom")
        self.assertNotEqual(self.sql(self.schema), "42")


if __name__ == "__main__":
    unittest.main()
