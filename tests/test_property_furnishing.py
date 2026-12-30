"""Exercise the server's furnishing SQL against a disposable in-memory database."""

import re
import sqlite3
import unittest

if __package__:
    from . import test_property_market as market
else:
    import test_property_market as market


SELLER, BUYER = market.OWNER, market.GUEST
MIGRATION = "property_furnishing"


class PropertyFurnishing(unittest.TestCase):
    def test_resultset_aliases_are_unique_even_with_identical_wallet_defaults(self):
        # ResultSet indexes every field by alias, including fields read by position.
        queries = [
            market.statement("Store", "SELECT u.unitId,u.templateId", column)
            for column in ("0", "u.contract")
        ] + [
            market.statement("Furnishing", "SELECT f.activeUnitId,f.propertyId"),
            market.statement("Trade", "SELECT balance,revision,CAST", 1, 0, 0, 0, 1, SELLER),
        ]
        for sql in queries:
            with self.subTest(sql=sql):
                names = [col[0].casefold() for col in self.db.execute(sql).description]
                self.assertEqual(len(names), len(set(names)), names)

    def setUp(self):
        db = self.db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.execute("PRAGMA foreign_keys = ON")
        db.create_function("UNIX_TIMESTAMP", 0, lambda: 1700000000)
        db.create_function("IF", 3, lambda cond, a, b: a if cond else b)
        db.executescript(market.sqlite_ddl())
        market.upgrade_addresses(db)
        db.executescript(market.sqlite_ddl(("property_interiors", MIGRATION)))
        # A template, its former tenant's archived layout, and a prospective
        # buyer. A personal copy in storage shares an entry with a placed item.
        with db:
            db.execute("INSERT INTO rps_property VALUES(1,901,15,1,5001,1)")
            db.execute("INSERT INTO rps_property_scene(propertyId,houseId) VALUES(1,15)")
            db.execute("INSERT INTO rps_property_rooms(propertyId,id,houseRoomId) VALUES(1,3,20)")
            db.execute("INSERT INTO rps_property_wmo VALUES(1,400017,10,20,30,1.5)")
            db.execute("INSERT INTO rps_property_unit(unitId,templateId,mapId,generation,revision,name,price,rent,refund) "
                       "VALUES(1,1,5001,3,3,'Мансарда',15,1,8)")
            db.execute("INSERT INTO rps_property_transfer VALUES(61,1,1,2,?,17,1,5001,1200,1300)", (SELLER,))
            db.execute("INSERT INTO rps_property_interior VALUES(61,61,NULL)")
            db.execute("INSERT INTO rps_property_archive_scene(propertyId,houseId,houseName) VALUES(61,17,'Личное')")
            db.execute("INSERT INTO rps_property_archive_rooms(propertyId,id,houseRoomId) VALUES(61,107,20)")
            db.execute("INSERT INTO rps_property_archive_wmo SELECT 61,entry,posX,posY,posZ,orientation "
                       "FROM rps_property_wmo WHERE propertyId=1")
            db.execute("INSERT INTO rps_property_archive_decor"
                       "(propertyId,id,houseDecorId,roomGuid,dyeSlot1,parentDecorGuid,sourceType,posZ) "
                       "VALUES(61,520,91,107,0,0,3,1.5),(61,521,92,107,12,520,0,3.25)")
            db.execute("UPDATE rps_property_archive_decor SET petGuid=123,petFlag=1 WHERE id=521")
            db.execute("INSERT INTO rps_property_archive_catalog VALUES(61,92,3,5,'personal')")
            db.execute("INSERT INTO rps_property_delivery VALUES(61,91,1),(61,92,1)")
            db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,24,0)", (BUYER,))

    def sql(self, module, marker, *args):
        return self.db.execute(market.statement(module, marker, *args))

    def archive(self):
        return {part: self.db.execute(f"SELECT * FROM rps_property_archive_{part} "
                                      "WHERE propertyId=61 ORDER BY 1,2").fetchall()
                for part in ("scene", "rooms", "wmo", "catalog", "decor", "fixtures")}

    def require_one(self):
        guard = market.statement("Furnishing", "WHERE @rps_furnishing_rows")
        self.db.execute(guard.replace("@rps_furnishing_rows", "changes()"))

    def offer(self, placed=2):
        self.sql("Furnishing", "INSERT INTO rps_property_furnishing", 1, 61, placed)
        self.require_one()

    def recall(self, *, unit=1, scene=61, owner=SELLER, account=17):
        self.sql("Interiors", "UPDATE rps_property_furnishing SET activeUnitId=NULL WHERE activeUnitId=",
                 unit, scene, owner, account)
        guard = market.statement("Interiors", "WHERE @rps_recall_rows")
        self.db.execute(guard.replace("@rps_recall_rows", "changes()"))

    def list_archive(self, *, owner=SELLER, account=17, buying=False):
        selection = ""
        if buying:
            selection = market.statement("Interiors", "AND reserved.unitId IS NULL", 1, 5001)
            selection += market.statement("Interiors", "AND f.activeUnitId IS NOT NULL")
        page = market.statement("Interiors", "SELECT a.interiorId", owner, account, selection, 10, 0)
        sql = (market.statement("Interiors", "SELECT snapshots.*") + page +
               market.statement("Interiors", ") snapshots LEFT JOIN"))
        # scene, storage-only destination, pending offer address
        return [row[9:12] for row in self.db.execute(sql) if row[0] is not None]

    def decide(self, target, *, pending=True):
        if target and pending:
            self.sql("Furnishing", "WHERE (SELECT COUNT(*) FROM rps_property_archive_decor", 61, 2)
        self.sql("Furnishing", "UPDATE rps_property_furnishing SET", target, 1, 61, target, target)
        self.require_one()

    def begin_purchase(self, *, accept):
        self.db.execute("UPDATE rps_property_unit SET propertyId=62,ownerGuid=?,generation=4,status=3,revision=4 "
                        "WHERE unitId=1", (BUYER,))
        self.sql("Trade", "UPDATE rps_property_trade_wallet", 9, BUYER, 24, 0)
        self.sql("Trade", market.GUARD + "ROW_COUNT")
        # Reserve the target before its new transfer record exists.
        self.decide(62 if accept else 0)
        self.create_scene()

    def create_scene(self):
        self.sql("Transfer", "INSERT INTO rps_property_transfer(", 18, 1, 1, 1, 62, BUYER, 5001, 3)
        market.require_one_transfer(self.db)
        self.sql("Transfer", "INSERT INTO rps_property(", 62)
        market.require_one_transfer(self.db)
        self.sql("Transfer", "previousPropertyId) VALUES ({},{},NULL)", 62, 62)
        self.sql("Transfer", "INSERT INTO rps_property_scene(", 62, 18, 1)
        market.require_one_transfer(self.db)

    def restore_placements(self, scene, room, decor):
        guard = market.GUARD + "(SELECT COUNT(*) FROM rps_property_archive_"
        self.sql("Transfer", "INSERT INTO rps_property_rooms(", scene, room, 61)
        self.sql("Transfer", guard + "rooms", 61, 8, scene, 20)
        self.sql("Transfer", "INSERT INTO rps_property_decor(", scene, decor, room, decor, 61, 61, 61)
        self.sql("Transfer", guard + "decor", 61, 64, 61, scene)

    def validate_delivery(self, *, source=61, target=62, unit=1, owner=BUYER):
        self.sql("Transfer", market.GUARD + "NOT EXISTS (SELECT 1 FROM rps_property_furnishing f JOIN",
                 source, target, unit, 1, 5001, owner, 3)

    def furnish_buyer(self):
        self.validate_delivery()
        self.restore_placements(62, 201, 611)
        self.sql("Transfer", "UPDATE rps_property_decor SET sourceType=3", 62)
        self.sql("Transfer", "INSERT INTO `rps_property_delivery`", 62, 62)

    def restore_seller(self, scene=63):
        # A later purchase by the seller uses the same archived interior in
        # another unit. The original archive is retained as immutable evidence.
        self.db.execute("INSERT INTO rps_property_transfer VALUES(?,1,1000000000,2,?,17,1,5001,1400,NULL)",
                        (scene, SELLER))
        self.sql("Transfer", "INSERT INTO rps_property(", scene)
        self.sql("Transfer", market.GUARD + "EXISTS (SELECT 1 FROM rps_property_furnishing f WHERE", 61)
        self.sql("Transfer", "SELECT {},i.interiorId,i.propertyId", scene, 61, 61, SELLER, 17, 1, 5001, 4)
        market.require_one_transfer(self.db)
        self.sql("Transfer", "INSERT INTO rps_property_scene (", scene, 17, 61)
        self.restore_placements(scene, 301, 711)
        for table in ("catalog", "fixtures", "delivery"):
            self.sql("Transfer", f"INSERT INTO rps_property_{table}(", scene, 61)
        for table in ("decor", "delivery"):
            self.sql("Transfer", f"DELETE FROM rps_property_{table} WHERE propertyId=", scene, 61)

    def placements(self, scene):
        return self.db.execute("SELECT id,houseDecorId,roomGuid,parentDecorGuid,dyeSlot1,posZ,"
                               "sourceType,sourceValue,petGuid,petFlag FROM rps_property_decor "
                               "WHERE propertyId=? ORDER BY id", (scene,)).fetchall()

    def assert_no_purchase(self):
        self.assertEqual(self.db.execute("SELECT balance,revision FROM rps_property_trade_wallet "
                                         "WHERE ownerGuid=?", (BUYER,)).fetchall(), [(24, 0)])
        self.assertEqual(self.db.execute("SELECT propertyId,ownerGuid,generation FROM rps_property_unit "
                                         "WHERE unitId=1").fetchone(), (None, 0, 3))
        for table in ("rps_property", "rps_property_transfer", "rps_property_interior", "rps_property_decor"):
            self.assertEqual(self.db.execute(f"SELECT 1 FROM {table} WHERE propertyId=62").fetchall(), [], table)

    def test_schema_preflight_rejects_missing_archive_or_nonunique_delivery(self):
        self.db.executescript("""
            ATTACH DATABASE ':memory:' AS information_schema;
            CREATE TABLE information_schema.tables AS
                SELECT 'characters' table_schema, name table_name, 'InnoDB' engine
                FROM main.sqlite_master WHERE type='table';
            CREATE TABLE information_schema.columns AS
                SELECT t.table_schema, t.table_name, c.name column_name, c.type column_type,
                       lower(replace(c.type,' unsigned','')) data_type, IF(c.[notnull], 'NO', 'YES') is_nullable
                FROM information_schema.tables t, pragma_table_info(t.table_name) c;
            CREATE TABLE information_schema.statistics AS
                SELECT 'characters' table_schema, 'rps_property_furnishing' table_name,
                       IF(l.origin='pk','PRIMARY',l.name) index_name, NULL sub_part,
                       1-l.[unique] non_unique, i.name column_name
                FROM pragma_index_list('rps_property_furnishing') l, pragma_index_info(l.name) i;
        """)
        shape = market.statement("Furnishing", "COUNT(CASE WHEN data_type='bigint'")
        indexes = market.statement("Furnishing", "COUNT(DISTINCT indexedColumn)")
        archive = market.statement("Furnishing", "c.table_name='rps_property_archive_fixtures'")
        self.assertEqual(self.db.execute(shape).fetchone(), (4, 4))
        self.assertEqual(self.db.execute(indexes).fetchone(), (3,))
        self.assertEqual(self.db.execute(archive).fetchone(), (22,))
        self.db.execute("UPDATE information_schema.statistics SET non_unique=1 WHERE column_name='targetPropertyId'")
        self.db.execute("DELETE FROM information_schema.columns WHERE table_name='rps_property_archive_fixtures'")
        self.assertEqual(self.db.execute(indexes).fetchone(), (2,))
        self.assertEqual(self.db.execute(archive).fetchone(), (21,))

    def test_offer_rechecks_the_archived_scene_before_publication(self):
        for mutation in (
            "DELETE FROM rps_property_archive_decor WHERE id=521",
            "UPDATE rps_property_archive_decor SET sourceType=5 WHERE id=521",
            "UPDATE rps_property_archive_decor SET sourceValue='personal' WHERE id=521",
            "UPDATE rps_property_archive_decor SET sourceValue=' ' WHERE id=521",
            "INSERT INTO rps_property_archive_fixtures VALUES(61,1,7)",
            "UPDATE rps_property_transfer SET archivedAt=NULL WHERE propertyId=61",
            "DELETE FROM rps_property_interior WHERE propertyId=61",
        ):
            with self.subTest(mutation=mutation), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute(mutation)
                self.offer()
        with self.db:
            self.offer()
        self.db.executescript(market.sqlite_ddl((MIGRATION,)))
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, 1, None)])
        self.db.execute("UPDATE rps_property_unit SET generation=6,status=2")
        self.assertEqual(self.sql("Furnishing", "SELECT f.activeUnitId,f.propertyId").fetchall(),
                         [(1, 61, 1, 61, 61, None, 2, SELLER, 17)])

    def test_recall_requires_exact_owner_account_and_pending_offer(self):
        before = self.archive()
        with self.db:
            self.offer()
        self.assertEqual(self.list_archive(), [(61, None, 1)])
        self.assertEqual(self.list_archive(buying=True), [])
        self.assertEqual(self.list_archive(owner=BUYER), [])
        self.assertEqual(self.list_archive(account=18), [])
        for changed in (dict(owner=BUYER), dict(account=18), dict(unit=2), dict(scene=62)):
            with self.subTest(changed=changed), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.recall(**changed)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute("UPDATE rps_property_unit SET propertyId=62,ownerGuid=?,generation=4,status=3", (BUYER,))
            self.recall()
        with self.db:
            self.recall()
        self.assertEqual(self.list_archive(buying=True), [(61, None, None)])
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.recall()
        # A buyer who opened the card before recall cannot commit the old
        # quote. Neither the stale wallet write nor the new tenant survives.
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.begin_purchase(accept=True)
        self.assert_no_purchase()
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, None, None)])
        with self.db:
            self.restore_seller()
        self.assertEqual(len(self.placements(63)), 2)
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_catalog").fetchall(),
                         [(63, 92, 3, 5, "personal")])
        self.assertEqual(self.archive(), before)

    def test_buyer_commit_prevents_late_recall_after_address_changes_again(self):
        with self.db:
            self.offer()
            self.begin_purchase(accept=True)
            self.furnish_buyer()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.recall()
        # Reopening the same address does not revive a consumed offer.
        with self.db:
            self.db.execute("UPDATE rps_property_unit SET propertyId=NULL,ownerGuid=0,generation=5,status=2")
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.recall()
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, None, 62)])
        self.assertEqual(self.list_archive(), [(61, 62, None)])
        self.assertEqual(len(self.placements(62)), 2)
        self.assertEqual(self.db.execute("SELECT balance,revision FROM rps_property_trade_wallet WHERE ownerGuid=?",
                                         (BUYER,)).fetchall(), [(9, 1)])

    def test_direct_transfer_requires_a_new_tenant_same_address_and_one_generation(self):
        # A player-to-player transfer archives a live scene while the address
        # already refers to the buyer. Translate MySQL UPDATE JOIN without
        # dropping either ON condition, just as in market.archive_occupancy.
        original = market.statement("Transfer", "UPDATE rps_property_transfer AS t JOIN",
                                    1, 61, 1, SELLER, 17, 1, 5001, 3, 62, BUYER)
        update, count = re.subn(
            r"UPDATE rps_property_transfer AS t JOIN rps_property p ON (.+?) JOIN rps_property_unit u ON (.+?) "
            r"SET t.archivedAt=UNIX_TIMESTAMP\(\) WHERE ",
            r"UPDATE rps_property_transfer AS t SET archivedAt=UNIX_TIMESTAMP() FROM rps_property p,rps_property_unit u "
            r"WHERE \1 AND \2 AND ", original)
        self.assertEqual(count, 1)
        with self.db:
            self.db.execute("UPDATE rps_property_transfer SET archivedAt=NULL WHERE propertyId=61")
            self.sql("Transfer", "INSERT INTO rps_property(", 61)
            self.db.execute("UPDATE rps_property_unit SET propertyId=62,ownerGuid=?,generation=3,status=3,paidUntil=1800000000",
                            (BUYER,))
        for mutation in ("generation=4", "ownerGuid=0", "propertyId=63", "contract=1", "paidUntil=0", "accessMask=1"):
            with self.subTest(mutation=mutation), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute(f"UPDATE rps_property_unit SET {mutation}")
                self.db.execute(update)
                market.require_one_transfer(self.db)
        with self.db:
            self.db.execute(update)
            market.require_one_transfer(self.db)
            self.sql("Transfer", "DELETE FROM rps_property WHERE", 61, SELLER, 17, 1)
            market.require_one_transfer(self.db)
            self.offer()
            self.decide(62, pending=False)
            self.create_scene()
            self.furnish_buyer()
        self.assertEqual(len(self.placements(62)), 2)
        self.assertEqual(self.db.execute("SELECT propertyId,ownerGuid FROM rps_property WHERE propertyId IN (61,62)")
                         .fetchall(), [(62, BUYER)])

    def test_wrong_recipient_and_late_error_do_not_consume_offer_or_wallet(self):
        with self.db:
            self.offer()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute("UPDATE rps_property_unit SET status=3,propertyId=62,ownerGuid=?,generation=4", (BUYER,))
            self.decide(63)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute("DELETE FROM rps_property_archive_decor WHERE id=521")
            self.begin_purchase(accept=True)
        self.assert_no_purchase()
        # Simulate another statement failing after the target, wallet and
        # address have already changed. Roll back the complete transaction.
        with self.assertRaisesRegex(sqlite3.IntegrityError, "trade_wallet"), self.db:
            self.begin_purchase(accept=True)
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,0,0)", (BUYER,))
        self.assert_no_purchase()
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, 1, None)])

    def test_accept_transfers_placement_once_and_seller_recovers_only_stock(self):
        before = self.archive()
        with self.db:
            self.offer()
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.restore_seller()
        with self.db:
            self.begin_purchase(accept=True)
            self.furnish_buyer()
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, None, 62)])
        self.assertEqual(self.db.execute("SELECT houseId,houseName FROM rps_property_scene "
                                         "WHERE propertyId=62").fetchone(), (18, ""))
        self.assertEqual(self.placements(62), [(611, 91, 201, 0, 0, 1.5, 3, "", 0, 0),
                                              (612, 92, 201, 611, 12, 3.25, 3, "", 0, 0)])
        for target in (0, 62, 63):
            with self.subTest(target=target), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.decide(target)
        for changed in (dict(source=60), dict(target=63), dict(unit=2), dict(owner=SELLER)):
            with self.subTest(changed=changed), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.validate_delivery(**changed)
        with self.db:
            self.restore_seller()
        self.assertEqual(self.placements(63), [])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_catalog").fetchall(),
                         [(63, 92, 3, 5, "personal")])
        self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_delivery WHERE propertyId<>61"),
                              [(62, 91, 1), (62, 92, 1)])
        self.assertEqual(self.archive(), before)

    def test_decline_retains_entire_archive_and_cannot_be_reversed(self):
        before = self.archive()
        with self.db:
            self.offer()
            self.begin_purchase(accept=False)
            self.sql("Transfer", "INSERT INTO rps_property_rooms ", 62, 201, 1)
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_furnishing").fetchall(), [(61, 1, None, None)])
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.decide(62)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.furnish_buyer()
        with self.db:
            self.restore_seller()
        self.assertEqual(self.placements(62), [])
        self.assertEqual(self.placements(63), [(711, 91, 301, 0, 0, 1.5, 3, "", 0, 0),
                                              (712, 92, 301, 711, 12, 3.25, 0, "", 0, 0)])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_catalog").fetchall(),
                         [(63, 92, 3, 5, "personal")])
        self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_delivery WHERE propertyId<>61"),
                              [(63, 91, 1), (63, 92, 1)])
        self.assertEqual(self.archive(), before)


if __name__ == "__main__":
    unittest.main()
