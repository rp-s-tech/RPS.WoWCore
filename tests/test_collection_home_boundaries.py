"""Room limits and concurrent world/house placement in the private MySQL fixture."""

from pathlib import Path
import subprocess
import tempfile
import unittest

if __package__:
    from . import test_collection_home_mysql as home
    from . import test_collection_trade_stress as stress
else:
    import test_collection_home_mysql as home
    import test_collection_trade_stress as stress


class HomeBoundaries(home.HomeFixture):
    @staticmethod
    def probe_source():
        # Give each input copy its own scene id. Only fixture inputs differ
        # from HomeFixture. Use the actual guard, writer and property SQL.
        pose = "Placement pose{home,55,202,"
        source = home.probe_source()
        if source.count(pose) != 1:
            raise RuntimeError("House placement fixture changed")
        return source.replace(pose, "Placement pose{home,std::stoull(argv[5])+48,actor,")

    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        cls.world = home.mysql.compile_probe(Path(work.name))
        super().setUpClass()

    def occupants(self, room, count):
        values = ",".join(f"(81,{room*100+i},71,{room})" for i in range(count))
        self.sql("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,roomGuid) VALUES " + values)

    def room_count(self, room):
        return int(self.sql(f"SELECT COUNT(*) FROM rps_property_decor WHERE propertyId=81 AND roomGuid={room}"))

    def test_owner_49_50_51_keeps_last_copy_available(self):
        self.assertEqual(home.room_capacity(), 50)
        self.occupants(901, 48)
        self.occupants(902, 50)
        for item in (7, 8, 9):
            home.mysql.CollectionWrite.seed(self, item)
        for item, total in ((7, 49), (8, 50)):
            self.write("place", 11, 100 + item, item=item)
            self.assertEqual(self.room_count(901), total)
        # A stale view can pass the local limit. The durable room already
        # contains 50 objects, including native furniture without a copy id.
        self.write("place", 11, 109, item=9, conflict=home.GUARD)
        self.assertEqual(self.room_count(901), 50)
        self.assertEqual(self.sql("SELECT itemId,state,revision FROM rps_collection_item ORDER BY itemId"),
                         "7\t1\t12\n8\t1\t12\n9\t0\t11")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_receipt"), "2")
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_collection_placement"), "2")
        snapshot = [line.split() for line in self.sql(self.homes).splitlines()]
        self.assertCountEqual([(row[0], row[6], row[14]) for row in snapshot],
                              [("7", "1", "55"), ("8", "1", "56"), ("9", "0", "NULL")])

    def test_owner_room_change_checks_destination_and_allows_reposition_at_50(self):
        home.mysql.CollectionWrite.seed(self)
        self.occupants(902, 50)
        self.write("place", 11, 107)
        self.write("room", 12, 108, conflict=home.GUARD)
        self.assertEqual(self.room_count(901), 1)
        self.sql("DELETE FROM rps_property_decor WHERE propertyId=81 AND id=90200")
        self.write("room", 12, 109)
        self.write("same_room", 13, 110)
        self.assertEqual((self.room_count(901), self.room_count(902)), (0, 50))
        self.assertEqual(self.sql("SELECT roomGuid,posX FROM rps_property_decor WHERE id=55"), "902\t9.5")

    def test_last_copy_house_and_world_wait_on_same_revision(self):
        # Two characters of account 10. Both requests see the same last copy.
        self.sql("""
            UPDATE rps_property SET ownerGuid=203 WHERE propertyId=81;
            UPDATE rps_property_unit SET ownerGuid=203 WHERE unitId=11;
        """)
        home.mysql.CollectionWrite.seed(self)
        house = subprocess.check_output([self.probe, "place", "11", "301", "203", "7", "0", "0"], text=True)
        world = home.mysql.write("place", 11, 0, 302, probe=self.world)
        clients = [f"START TRANSACTION;\n{write}\nCOMMIT;" for write in (house, world)]
        results = stress.TradeStress.blocked(
            self, "SELECT itemId FROM rps_collection_item WHERE itemId=7 FOR UPDATE;", clients)
        won = [not result.returncode for result in results]
        self.assertEqual(sum(won), 1, [r.stderr for r in results])
        winner = won.index(True)
        self.assertRegex(results[1-winner].stderr, r"ERROR 1062 .*rps_world_decor_guard")
        self.assertEqual(self.sql("SELECT itemId,revision,state,authorGuid,dye0,dye1,dye2 FROM rps_collection_item"),
                         "7\t12\t1\t101\t13\t0\t29")
        self.assertEqual(self.sql("SELECT itemId,scopeType,placerGuid FROM rps_collection_placement"),
                         "7\t1\t203" if won[0] else "7\t0\t202")
        self.assertEqual(self.sql("SELECT actorGuid,requestId FROM rps_collection_receipt"),
                         "203\t301" if won[0] else "202\t302")
        self.assertEqual(self.room_count(901), int(won[0]))
        for table in ("rps_world_decor", "rps_world_decor_dye"):
            self.assertEqual(self.sql(f"SELECT COUNT(*) FROM {table}"), str(int(won[1])))
        self.assertEqual(self.sql("SELECT COUNT(*) FROM rps_world_decor_guard"), "0")


if __name__ == "__main__":
    unittest.main()
