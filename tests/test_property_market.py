"""Local contract tests for the property market. No server, client or live database required."""

import re
import sqlite3
import unittest
from pathlib import Path

if __package__:
    from . import housing_sql
else:
    import housing_sql


ROOT = Path(__file__).resolve().parents[1]
SERVER = ROOT / "src/server"
GAME = SERVER / "game"
BASE = ("property", "property_market", "property_trade", "property_transfer")
EXTRAS = ("property_interiors", "property_starter", "property_grant")
OWNER, GUEST, SPAWN = 2**53 + 13, 2**53 + 17, 2**53 + 21
GUARD = "INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE "


def read(path):
    return path.read_text(encoding="utf-8")


def statement(module, marker, *args):
    """Run the same literal SQL as the core, including adjoining C++ strings."""
    source = read(GAME / f"RolePlay/RoleplayProperty{module}.cpp")
    strings = re.findall(r'(?:"[^"\n]*"\s*)+', source)
    joined = (re.sub(r'"\s*"', '', s.strip()[1:-1]) for s in strings)
    matches = {s for s in joined if marker in s}
    if len(matches) != 1:
        raise AssertionError(f"Expected one {module} SQL literal for {marker!r}, found {len(matches)}")
    sql = matches.pop()
    if sql.count("{}") != len(args):
        raise AssertionError(f"Wrong number of arguments for {module} SQL literal {marker!r}")
    return sql.format(*args).replace("ROW_COUNT()", "changes()")


def sqlite_ddl(sections=BASE):
    # Keep real primary, unique and foreign keys. SQLite lacks MySQL's table
    # options and inline secondary indexes. LIKE copies keys but omits FKs.
    sql = housing_sql.read("characters", *sections)
    # SQLite cannot drop an in-table UNIQUE constraint. Preserve the
    # production index name to exercise the metadata checks on rerun.
    sql, count = re.subn(r",\s+UNIQUE KEY `uq_rps_unit_address` \(`templateId`,\s*`name`\)", "", sql)
    if count:
        sql += "\nCREATE UNIQUE INDEX IF NOT EXISTS uq_rps_unit_address ON rps_property_unit(templateId,name);"
    sql = re.sub(r"\) ENGINE=[^;]+;", ");", sql)
    sql = re.sub(r"UNIQUE KEY `\w+`", "UNIQUE", sql)
    sql = re.sub(r",\s+KEY `\w+` \([^)]+\)", "", sql)
    definitions = dict(re.findall(r"CREATE TABLE IF NOT EXISTS `(\w+)` (\([^;]+\));", sql))

    def like(match):
        body = re.sub(r",\s+CONSTRAINT [^\n]+", "", definitions[match[2]])
        return f"CREATE TABLE IF NOT EXISTS `{match[1]}` {body};"

    return re.sub(r"CREATE TABLE IF NOT EXISTS `(\w+)` LIKE `(\w+)`;", like, sql)


def upgrade_addresses(db):
    """Evaluate the migration's IF guards against the installed SQLite metadata."""
    db.create_function("DATABASE", 0, lambda: "characters")
    db.executescript("""
        CREATE TEMP VIEW IF NOT EXISTS address_columns AS
            SELECT 'characters' table_schema, 'rps_property_unit' table_name, name column_name
            FROM pragma_table_info('rps_property_unit');
        CREATE TEMP VIEW IF NOT EXISTS address_indexes AS
            SELECT 'characters' table_schema, 'rps_property_unit' table_name, l.name index_name,
                   1-l.[unique] non_unique, NULL sub_part, i.seqno+1 seq_in_index, i.name column_name
            FROM pragma_index_list('rps_property_unit') l, pragma_index_info(l.name) i;
    """)
    for expr in re.findall(r"SET @rps_address_ddl = (IF\(.*?\n\));", housing_sql.read("characters", "property_addresses"), re.S):
        expr = expr.replace("information_schema.columns", "address_columns")
        expr = expr.replace("information_schema.statistics", "address_indexes")
        ddl = db.execute("SELECT " + expr).fetchone()[0]
        if ddl != "DO 0":
            ddl = re.sub(r"ALTER TABLE (`\w+`) ADD UNIQUE KEY (`\w+`)", r"CREATE UNIQUE INDEX \2 ON \1", ddl)
            ddl = re.sub(r"ALTER TABLE `\w+` DROP INDEX ", "DROP INDEX ", ddl)
            db.execute(ddl.removesuffix(" AFTER `status`"))


def archive_occupancy(db, *args):
    """Translate UPDATE JOIN to SQLite UPDATE FROM, retaining both join predicates."""
    statement_sql = statement("Transfer", "UPDATE rps_property_transfer t", *args)
    sql, count = re.subn(
        r"UPDATE rps_property_transfer t JOIN rps_property p ON (.+?) JOIN rps_property_unit u ON (.+?) "
        r"SET t.archivedAt=UNIX_TIMESTAMP\(\) WHERE ",
        r"UPDATE rps_property_transfer AS t SET archivedAt=UNIX_TIMESTAMP() FROM rps_property p,rps_property_unit u "
        r"WHERE \1 AND \2 AND ", statement_sql)
    if count != 1:
        raise AssertionError("Unexpected syntax for archiving the property transfer")
    db.execute(sql)
    require_one_transfer(db)


def require_one_transfer(db):
    guard = statement("Transfer", GUARD + "@rps_transfer_rows")
    db.execute(guard.replace("@rps_transfer_rows", "changes()"))


class PropertyContracts(unittest.TestCase):
    def test_consumed_entrance_cannot_start_a_second_visit(self):
        market = read(GAME / "RolePlay/RoleplayPropertyMarket.cpp")
        handle = market.split("void Handle(Player& player,", 1)[1].split("bool CheckVisit(", 1)[0]
        self.assertLess(handle.index("session->AdmissionUsed"), handle.index("Visit visit{"))
        self.assertLess(handle.index("!CanVisit(player, visit, true)"), handle.index("session->AdmissionUsed = true"))
        self.assertLess(handle.index("session->AdmissionUsed = true"), handle.index("player.VisitProperty(visit)"))
        # A consumed menu is still resolved against the live object for its in-flight visit.
        check = market.split("bool CheckVisit(", 1)[1].split("bool RpsProperty::CanVisit", 1)[0]
        self.assertIn("Current(player, visit.Source)", check)
        current = market.split("Interaction* Current(", 1)[1].split("bool IsOwner(", 1)[0]
        self.assertNotIn("AdmissionUsed", current)
        for condition in ("!Resolve(player, current.Guid, live)", "current.Source != live",
                          "!IsEntrance(live.Kind, live.Spawn)"):
            self.assertIn(condition, current)
        entry = read(GAME / "RolePlay/RoleplayProperty.cpp").split("void Player::_VisitLoadedProperty(", 1)[1]
        self.assertGreaterEqual(entry.count("!ResolveVisit(*player, locked->Admission, true)"), 2)

    def test_failed_physical_admission_reports_the_consumed_door(self):
        source = read(GAME / "RolePlay/RoleplayProperty.cpp")
        fail = source.split("void RejectAdmission(", 1)[1].split("bool CanStartVisit(", 1)[0]
        self.assertIn("ChatHandler(player.GetSession()).SendSysMessage(message)", fail)
        self.assertIn("visit.Source && visit.UnitId && !visit.ResumeAt && RpsCollection::IsWorldThread()", fail)
        self.assertIn('"admissionFailed", std::to_string(visit.Source), visit.Source, visit.UnitId', fail)
        entry = source.split("void Player::VisitProperty(", 1)[1].split("bool Player::LeaveProperty(", 1)[0]
        self.assertNotIn(".SendSysMessage(", entry)
        self.assertIn("return RejectAdmission(*player, locked->Admission,", entry)

    def test_flags_are_opt_in(self):
        config = read(SERVER / "worldserver/worldserver.conf.dist")
        for suffix in ("", "Market.", "Trade.", "Wmo.", "Interiors.", "Expiry.", "Grants."):
            key = re.escape(f"Roleplay.Properties.{suffix}Enable")
            self.assertEqual(re.findall(rf"^{key}\s*=\s*(\S+)", config, re.M), ["0"])
            module = "" if suffix in ("", "Wmo.") else "Market"
            source = read(GAME / f"RolePlay/RoleplayProperty{module}.cpp")
            self.assertRegex(source, rf'GetBoolDefault\("{key}",\s*false\b')
        market = read(GAME / "RolePlay/RoleplayPropertyMarket.cpp")
        self.assertIn("Expiry = Payments && Interiors &&", market)
        self.assertIn("Grants = Payments &&", market)
        transfer = read(GAME / "RolePlay/RoleplayPropertyTransfer.cpp")
        self.assertIn("if (!Initialize() || !InteriorSchema)", transfer)
        trade = read(GAME / "RolePlay/RoleplayPropertyTrade.cpp")
        self.assertIn("return StarterReady && TradeEnabled() && InteriorsEnabled()", trade)
        self.assertIn("!ExpiryEnabled() || !ExpiredForRelease(oldUnit, Now())", trade)

    def test_steward_requires_exact_spawn_and_does_not_open_visits(self):
        config = read(SERVER / "worldserver/worldserver.conf.dist")
        self.assertRegex(config, r"(?m)^Roleplay\.Properties\.Steward\.Spawn = 0$")
        market = read(GAME / "RolePlay/RoleplayPropertyMarket.cpp")
        self.assertIn("entry > 0 && map >= 0 && CanBind(ep)", market)
        self.assertIn("Steward = { ep, Renew | Sell, 0 }", market)
        self.assertIn("source == Steward.Source && !unit.Contract && IsOwner(player, unit)", market)
        self.assertIn("FindRoute(player, *unit, Steward.Source) == &Steward", market)
        self.assertIn("!HasService(player, unit, quote.Source, required)",
                      read(GAME / "RolePlay/RoleplayPropertyTrade.cpp"))

    def test_bad_lease_window_is_rejected_for_new_sales_without_rewriting_old_terms(self):
        admin = read(GAME / "RolePlay/RoleplayPropertyAdmin.cpp")
        self.assertIn("static_assert(!ValidTerm(14, 14, 0))", admin)
        self.assertIn("!ValidTerm(unit.Days, unit.MaxDays, unit.GraceDays)", admin)
        self.assertIn("!ValidPrice(unit.Price, unit.Rent, unit.Refund)", admin)
        trade = read(GAME / "RolePlay/RoleplayPropertyTrade.cpp")
        self.assertRegex(trade, r"quote.Action == Buy && \(unit.Price - unit.Refund < unit.Rent\s*\|\|"
                                r"\s*unit.MaxDays == unit.Days\s*\|\|\s*unit.GraceDays >= unit.Days\)")
        self.assertIn("unit.MaxDays < unit.Days", trade)
        self.assertIn("unit.Status == Owned && !unit.Contract && unit.PaidUntil && unit.PaidUntil <= now", trade)
        self.assertIn("now - unit.PaidUntil >= unit.GraceDays * Day", trade)

    def test_strict_transactions_are_opt_in(self):
        database = SERVER / "database/Database"
        self.assertIn("_requireSession = false", read(database / "Transaction.h"))
        self.assertIn("->RequireSession()", read(GAME / "RolePlay/RoleplayPropertyStore.cpp"))
        implementation = read(database / "MySQLConnection.cpp")
        self.assertIn("ExecuteStatement(TransactionData::ToExecutable(data), !strict)", implementation)
        self.assertIn('ExecuteStatement("COMMIT", false)', implementation)

    def test_collection_writes_and_entrance_changes_exclude_each_other(self):
        store = read(GAME / "RolePlay/RoleplayPropertyStore.cpp").split("void Save(Unit desired", 1)[1]
        before_tx = store.split("CharacterDatabase.BeginTransaction()", 1)[0]
        self.assertIn("uint64 const previousProperty = old ? old->PropertyId : 0", before_tx)
        self.assertRegex(before_tx, r"old && previousProperty && \(old->Access != desired.Access \|\| "
                                    r"old->Keys != desired.Keys\)\s*&& RpsCollection::Home::Pending\(previousProperty\)")
        visitor = read(GAME / "RolePlay/RoleplayCollectionGuestAccess.cpp")
        self.assertIn("Market::Store::Busy(visit->UnitId)", visitor)
        access = read(GAME / "RolePlay/RoleplayPropertyAccess.cpp").split("void AccessRequest(", 1)[1]
        self.assertLess(access.index("if (unit.Access == *value)"), access.index("updated.Access = *value"))
        self.assertLess(access.index("if (updated.Keys.contains(guest))"), access.index("updated.Keys.emplace(guest"))

    def test_parked_contract_preserves_owner_and_requires_an_atomic_transfer(self):
        header = read(GAME / "RolePlay/RoleplayPropertyMarket.h")
        self.assertIn("Parked = 4", header)
        store = read(GAME / "RolePlay/RoleplayPropertyStore.cpp")
        self.assertIn("!ValidParkingTransition(old, desired, bool(append))", store)
        self.assertIn("!InteriorsEnabled() && (Extended(desired) || (old && Extended(*old)))", store)
        self.assertIn("old->Owner != desired.Owner || old->Contract != desired.Contract || old->Price != desired.Price", store)
        self.assertIn("return transfer && (old->Status == Owned || desired.Status == Owned)", store)
        self.assertIn("desired.Generation == old->Generation + 1", store)
        self.assertIn("!desired.Access && desired.Keys.empty()", store)
        policy = read(GAME / "RolePlay/RoleplayPropertyAccessPolicy.h")
        self.assertIn("unit.Contract && unit.Owner && !unit.PropertyId && !unit.PaidUntil && !unit.Access && unit.Keys.empty()",
                      policy)
        trade = read(GAME / "RolePlay/RoleplayPropertyTrade.cpp")
        self.assertIn("return action == Park || action == Resume", trade)
        self.assertIn("ReserveOperation(quote.Action) ? Enter : quote.Action", trade)
        self.assertIn("ReserveOperation(quote.Action) && (unit.Owner != quote.Owner || quote.Amount)", trade)
        self.assertRegex(trade, r"if \(ReserveOperation\(quote.Action\)\)\s*RequireReserveHistory\(tx, quote\);"
                                r"\s*else if \(quote.Contract == 2\)")
        self.assertIn("desired.Owner = quote.Action == Park ? owner : 0", trade)
        self.assertIn("desired.Status = quote.Action == Park ? Parked : Closed", trade)
        self.assertIn("ReserveOperation(quote.Action) ? quote.Generation + 1 : quote.Generation", trade)

    def test_permissions_are_independent_and_conflict_safe(self):
        header = read(GAME / "Accounts/RBAC.h")
        constants = dict(re.findall(r"RBAC_PERM_RPS_PROPERTY_(\w+)\s*=\s*(\d+)", header))
        expected = {"ROUTES": "3104", "FINANCE": "3105", "VISIT": "3106", "LEAVE": "3107", "GRANT": "3108"}
        self.assertEqual({name: constants[name] for name in expected}, expected)
        # Preserve the migration's role assignment predicates on both a clean
        # database and one where the money permission belongs to someone else.
        sql = housing_sql.sqlite_auth()
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.create_function("IF", 3, lambda cond, a, b: a if cond else b)
        db.executescript("CREATE TABLE rbac_permissions(id INT PRIMARY KEY, name TEXT);"
                         "CREATE TABLE rbac_linked_permissions(id INT, linkedId INT, PRIMARY KEY(id,linkedId));"
                         "INSERT INTO rbac_permissions VALUES (196,'Role: Administrator Commands'),"
                         "(197,'Role: Gamemaster Commands'),(199,'Role: Player Commands');"
                         "INSERT INTO rbac_permissions VALUES(3105,'unrelated'),(3108,'collision');")
        db.executescript(sql)
        self.assertCountEqual(db.execute("SELECT * FROM rbac_linked_permissions WHERE linkedId BETWEEN 3104 AND 3108"),
                              [(197, 3104), (197, 3106), (199, 3107)])
        self.assertEqual(db.execute("SELECT name FROM rbac_permissions WHERE id=3105").fetchone(), ("unrelated",))
        db.execute("DELETE FROM rbac_permissions WHERE id IN (3105,3108)")
        db.executescript(sql)
        db.executescript(sql)
        self.assertCountEqual(db.execute("SELECT * FROM rbac_linked_permissions WHERE linkedId BETWEEN 3104 AND 3108"),
                              [(197, 3104), (196, 3105), (197, 3106), (199, 3107), (196, 3108)])


class PropertyStorage(unittest.TestCase):
    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.execute("PRAGMA foreign_keys=ON")
        self.db.create_function("UNIX_TIMESTAMP", 0, lambda: 1700000000)
        self.db.create_function("IF", 3, lambda cond, a, b: a if cond else b)
        self.db.executescript(sqlite_ddl())
        with self.db:
            for unit in (1, 2):
                self.db.execute("INSERT INTO rps_property(propertyId,ownerGuid,bnetAccountId,profileId,mapId) "
                                "VALUES(?,?,17,?,5001)", (unit, OWNER, unit))
                self.db.execute("INSERT INTO rps_property_unit(unitId,templateId,mapId,generation,revision,name) "
                                "VALUES(?,?,5001,1,1,?)", (unit, unit, f"Комната {unit}"))

    def wallet_quote(self, owner, *, allowed=1, archive=0, placed=0, stored=0, starter=1):
        return self.db.execute(statement("Trade", "SELECT balance,revision,CAST", allowed, archive, placed,
                                         stored, starter, owner)).fetchone()

    def reserve_history(self, action, scene, generation, price, balance, revision):
        self.db.execute(statement("Trade", GUARD + "NOT (EXISTS", scene, 1, GUEST, 18, generation,
                                  "park" if action == "resume" else "resume", int(action == "park"), price,
                                  1, GUEST, 18, price, generation, GUEST, balance, revision))

    def test_admission_accepts_prior_save_but_rejects_replaced_character_state(self):
        self.db.execute("""CREATE TABLE characters(guid INTEGER PRIMARY KEY,account,online,deleteDate,
                        logout_time,instance_id,map,position_x,position_y,position_z,orientation)""")
        now = 1700000000
        self.db.execute("INSERT INTO characters VALUES(?,17,1,NULL,?,0,1,-22.125,3,7,1.3)", (GUEST, now))
        snapshot = statement("", "SELECT logout_time,instance_id,map,", GUEST, 17, now)

        def guarded_character():
            sql = statement("", "SET @rps_return_guid=", GUEST, 17, *saved)
            sql = sql.removeprefix("SET @rps_return_guid=(").removesuffix(" FOR UPDATE)")
            return self.db.execute(sql).fetchone()

        # The ordinary save path writes logout_time while the player is still online.
        saved = self.db.execute(snapshot).fetchone()
        self.assertEqual(guarded_character(), (GUEST,))
        self.db.execute("UPDATE characters SET instance_id=177,logout_time=logout_time-5")
        saved = self.db.execute(snapshot).fetchone()
        self.assertEqual(guarded_character(), (GUEST,))
        for change in ("online=0", "account=19", "deleteDate=1", "logout_time=logout_time+1",
                       "instance_id=178", "map=0", "position_x=2", "position_y=5", "position_z=-2", "orientation=2"):
            with self.subTest(change=change):
                self.db.execute("SAVEPOINT concurrent")
                self.db.execute("UPDATE characters SET " + change)
                self.assertIsNone(guarded_character())
                self.db.execute("ROLLBACK TO concurrent")
                self.db.execute("RELEASE concurrent")
        self.db.execute(statement("", "UPDATE characters SET instance_id=0 WHERE guid=", GUEST))
        self.assertEqual(self.db.execute("SELECT instance_id FROM characters").fetchone(), (0,))
        self.db.execute("UPDATE characters SET logout_time=?", (now + 1,))
        self.assertIsNone(self.db.execute(snapshot).fetchone())

    def test_admission_is_bound_to_physical_route_generation_and_actor(self):
        self.db.execute("INSERT INTO rps_property_route VALUES(1,2,?,0,777,1,1)", (SPAWN,))

        def admit(token, generation=1, spawn=SPAWN, kind=2, flags=1, entry=777, scene=1):
            return self.db.execute(statement("", "INSERT INTO rps_property_admission ",
                                             GUEST, token, scene, -20.5, 23, 24, 1.5, 1,
                                             1, generation, scene, kind, spawn, entry, 0, flags)).rowcount

        self.assertEqual(admit(51), 1)
        with self.assertRaises(sqlite3.IntegrityError):
            admit(51)
        for changed in (dict(generation=2), dict(spawn=SPAWN + 1), dict(kind=1), dict(flags=2),
                        dict(entry=999), dict(scene=2)):
            self.assertEqual(admit(52, **changed), 0)
        self.assertEqual(self.db.execute("SELECT actorGuid,spawnId,returnX,returnO FROM rps_property_admission").fetchall(),
                         [(GUEST, SPAWN, -20.5, 1.5)])

    def test_wmo_restore_checks_shell_and_current_bounds_before_charging(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,3)", (GUEST,))
            self.db.execute("INSERT INTO rps_property_archive_wmo VALUES(51,123,0,0,0,1.5)")
            self.db.execute("INSERT INTO rps_property_wmo VALUES(1,123,0,0,0,1.5)")

        def purchase(x=10, y=-10, z=10, entry=97, archive=51):
            with self.db:
                self.db.execute("UPDATE rps_property_trade_wallet SET balance=balance-4")
                self.db.execute(statement("Transfer", "INSERT INTO rps_property_wmo ", 2, 1))
                self.db.execute("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,posX,posY,posZ) "
                                "VALUES(2,7,?,?,?,?)", (entry, x, y, z))
                if archive:
                    self.db.execute(statement("Transfer", "rps_property_archive_wmo a JOIN", archive, 2))
                self.db.execute(statement("Transfer", "placement.posX NOT BETWEEN", 2, 2,
                                          -10, 10, -10, 10, -10, 10))
                self.db.execute(statement("Transfer", "doors.houseDecorId IN", 2, 9144, 10952, 2, 2, 9144, 10952))

        for change in (dict(x=10.1), dict(y=-11), dict(z=-11), dict(entry=9144, x=11), dict(archive=52),
                       dict(entry=10952, archive=0, z=-12)):
            with self.subTest(change=change), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
                purchase(**change)
        for change in ("orientation=1", "entry=124", "posX=1", "posY=-1", "posZ=1"):
            with self.db:
                self.db.execute("UPDATE rps_property_wmo SET orientation=1.5,entry=123,posX=0,posY=0,posZ=0")
                self.db.execute(f"UPDATE rps_property_wmo SET {change}")
            with self.subTest(change=change), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
                purchase()
        with self.db:
            self.db.execute("UPDATE rps_property_wmo SET posZ=11")
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            purchase(archive=0)
        self.assertEqual(self.db.execute("SELECT balance FROM rps_property_trade_wallet").fetchone(), (9,))
        self.assertIsNone(self.db.execute("SELECT id FROM rps_property_decor WHERE propertyId=2").fetchone())
        with self.db:
            self.db.execute("UPDATE rps_property_wmo SET posZ=0")
        purchase(entry=9144)
        self.assertEqual(self.db.execute("SELECT balance FROM rps_property_trade_wallet").fetchone(), (5,))

    def test_wmo_door_is_one_placement_with_two_interchangeable_looks(self):
        guard = statement("Transfer", "doors.houseDecorId IN", 1, 9144, 10952, 1, 1, 9144, 10952)
        place = "INSERT INTO rps_property_decor(propertyId,id,houseDecorId) VALUES(1,?,?)"
        with self.db:
            self.db.execute(place, (7, 9144))
            self.db.execute("INSERT INTO rps_property_catalog VALUES(1,10952,1,3,'')")
            self.db.execute(guard)
        for second in (9144, 10952):
            with self.subTest(second=second), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute("DELETE FROM rps_property_catalog")
                self.db.execute(place, (8, second))
                self.db.execute(guard)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute("INSERT INTO rps_property_catalog VALUES(1,9144,1,3,'')")
            self.db.execute(guard)
        with self.db:
            self.db.execute("UPDATE rps_property_catalog SET houseDecorId=9144")
            self.db.execute("UPDATE rps_property_decor SET houseDecorId=10952")
            self.db.execute(guard)

    def test_rerun_does_not_publish_or_charge(self):
        self.db.executescript(sqlite_ddl())
        self.assertEqual(self.db.execute("SELECT count(*) FROM rps_property_trade_wallet").fetchone(), (0,))
        self.assertEqual(self.db.execute("SELECT count(*) FROM rps_property_route").fetchone(), (0,))
        self.assertCountEqual(self.db.execute("SELECT unitId,status,ownerGuid,propertyId FROM rps_property_unit"),
                              [(1, 0, 0, None), (2, 0, 0, None)])

    def test_address_upgrade_keeps_legacy_terms_and_supports_distinct_names(self):
        # Reconstruct the pre-address schema. New installs already have a
        # contract column and a unique (templateId, name) pair.
        self.db.executescript("""
            DROP INDEX uq_rps_unit_address;
            CREATE UNIQUE INDEX uq_rps_unit_template ON rps_property_unit(templateId);
            ALTER TABLE rps_property_unit DROP COLUMN contract;
        """)
        insert = ("INSERT INTO rps_property_unit(unitId,templateId,mapId,generation,revision,name)"
                  " VALUES(?,1,5001,1,1,?)")
        with self.db:
            self.db.execute("UPDATE rps_property_unit SET periodDays=14,maxDays=14,graceDays=0 WHERE unitId=1")
            self.db.execute("INSERT INTO rps_property_route VALUES(1,2,?,0,777,1,1)", (SPAWN,))
            self.db.execute("INSERT INTO rps_property_key VALUES(1,1,?,0)", (GUEST,))
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute(insert, (1000000000, "Другая квартира"))
        self.assertEqual(len(self.db.execute(statement("Store", "SELECT u.unitId,u.templateId", 0)).fetchall()), 2)
        upgrade_addresses(self.db)
        probe = statement("Store", "COUNT(CASE WHEN index_name='uq_rps_unit_template'")
        probe = probe.replace("information_schema.columns", "address_columns")
        probe = probe.replace("information_schema.statistics", "address_indexes")
        self.assertEqual(self.db.execute(probe).fetchone(), (1, 0, 2, 2))
        with self.db:
            self.db.execute(insert, (1000000000, "Другая квартира"))
            self.db.execute("UPDATE rps_property_unit SET contract=1,periodDays=0,maxDays=0,graceDays=0,price=4 "
                            "WHERE unitId=1000000000")
        upgrade_addresses(self.db)
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute(insert, (1000000001, "Другая квартира"))
        self.assertCountEqual(self.db.execute("SELECT unitId,contract FROM rps_property_unit WHERE templateId=1"),
                              [(1, 0), (1000000000, 1)])
        legacy = self.db.execute("SELECT r.spawnId,k.guestGuid,u.periodDays,u.maxDays,u.graceDays FROM rps_property_unit u "
                                 "JOIN rps_property_route r USING(unitId) JOIN rps_property_key k USING(unitId)")
        self.assertEqual(legacy.fetchall(), [(SPAWN, GUEST, 14, 14, 0)])
        loaded = self.db.execute(statement("Store", "SELECT u.unitId,u.templateId", "u.contract"))
        self.assertCountEqual([(row[0], row[-1]) for row in loaded], [(1, 0), (2, 0), (1000000000, 1)])

    def test_archive_browser_filters_owner_account_successors_and_parked_generations(self):
        # A previous portable generation and the current reserve can refer to
        # the same address. Only the latter is tied to the parked contract.
        with self.db:
            self.db.execute("UPDATE rps_property_unit SET status=4,generation=10,ownerGuid=? WHERE unitId=1", (OWNER,))
            for scene, gen, actor, account in ((301, 1, OWNER, 17), (302, 2, OWNER, 17),
                                               (303, 3, GUEST, 17), (304, 4, OWNER, 18),
                                               (305, 8, OWNER, 17), (306, 9, OWNER, 17)):
                self.db.execute("INSERT INTO rps_property_transfer VALUES(?,1,1,?,?,?,1,5001,1,?)",
                                (scene, gen, actor, account, gen))
                self.db.execute("INSERT INTO rps_property_archive_scene(propertyId,houseId) VALUES(?,?)",
                                (scene, account))
        self.db.executescript(sqlite_ddl(EXTRAS))
        self.db.execute("UPDATE rps_property_interior SET interiorId=301,previousPropertyId=301 WHERE propertyId=302")

        def page(offset=0, template=None):
            selection = statement("Interiors", "AND reserved.unitId IS NULL", template, 5001) if template else ""
            sql = statement("Interiors", "SELECT a.interiorId", OWNER, 17, selection, 2, offset)
            return [(row[0], row[5], row[8]) for row in self.db.execute(sql) if row[0] is not None]

        self.assertEqual(page(), [(306, 3, 1), (305, 3, None)])
        self.assertEqual(page(2), [(301, 3, None)])
        self.assertEqual(page(template=1), [(305, 2, None), (301, 2, None)])
        self.assertEqual(page(template=2), [])

    def test_old_interiors_become_roots_and_restoration_uses_a_snapshot_once(self):
        transfer = "INSERT INTO rps_property_transfer VALUES(?,1,?,?,?,17,1,5001,1000,?)"
        with self.db:
            self.db.execute(transfer, (61, 1, 2, OWNER, 1100))
            self.db.execute(transfer, (62, 1, 4, GUEST, None))
            self.db.execute("INSERT INTO rps_property_archive_scene(propertyId,houseId) VALUES(61,17),(62,17)")
        self.db.executescript(sqlite_ddl(EXTRAS))
        self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_interior"),
                              [(61, 61, None), (62, 62, None)])

        def find(owner=OWNER, account=17, template=1, world=5001, interior=61):
            return self.db.execute(statement("Transfer", "SELECT t.propertyId FROM rps_property_transfer t",
                                             owner, account, template, world, interior, 4)).fetchall()

        self.assertEqual(find(), [(61,)])
        for changes in (dict(owner=GUEST), dict(account=18), dict(template=2), dict(world=2783),
                        dict(owner=GUEST, interior=62)):
            self.assertEqual(find(**changes), [])
        self.db.execute("INSERT INTO rps_property_archive_decor(propertyId,id,houseDecorId,petGuid) VALUES(61,7,92,9)")
        self.assertEqual(find(), [(61,)])
        self.db.execute("DELETE FROM rps_property_archive_decor WHERE propertyId=61")

        def restore(to, owner=OWNER, template=1):
            return self.db.execute(statement("Transfer", "SELECT {},i.interiorId,i.propertyId",
                                             to, 61, 61, owner, 17, template, 5001, 4)).rowcount

        with self.db:
            self.db.execute(transfer, (63, 1000000000, 2, OWNER, None))
            self.assertEqual(restore(63, owner=GUEST), 0)
            self.assertEqual(restore(63, template=2), 0)
            self.assertEqual(restore(63), 1)
        self.db.executescript(sqlite_ddl(EXTRAS))
        self.assertEqual(find(), [])
        with self.assertRaisesRegex(sqlite3.IntegrityError, "previousPropertyId"), self.db:
            self.db.execute(transfer, (64, 1000000001, 2, OWNER, None))
            self.assertEqual(restore(64), 0)
            self.db.execute("INSERT INTO rps_property_interior VALUES(64,61,61)")
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_interior WHERE propertyId=63").fetchall(),
                         [(63, 61, 61)])
        self.assertIsNone(self.db.execute("SELECT propertyId FROM rps_property_transfer WHERE propertyId=64").fetchone())

    def test_parking_reserves_one_address_and_resume_requires_the_next_generation(self):
        upgrade_addresses(self.db)
        self.db.executescript(sqlite_ddl(EXTRAS))

        def transfer(marker, *args):
            return self.db.execute(statement("Transfer", marker, *args))

        def change(status, scene, generation, contract=2):
            fields = statement("Store", "templateId={},propertyId={}", 1, scene or "NULL", GUEST, 5001, generation,
                               generation, status, "41", 0, 0, 0, 0, 0, 0, 0, 0)
            self.db.execute(statement("Store", "UPDATE rps_property_unit SET ", fields + f",contract={contract}",
                                      1, generation - 1, generation - 1))
            self.db.execute(statement("Store", GUARD + "ROW_COUNT"))

        def reserved(owner=GUEST, account=18, unit=1, template=1, world=5001):
            return transfer("SELECT held.propertyId FROM rps_property_transfer held", owner, account,
                            unit, template, world, 4).fetchall()

        def receipt(quote, action, scene, generation):
            self.db.execute(statement("Trade", "INSERT INTO rps_property_trade_receipt", quote, GUEST, 18,
                                      1, generation, generation, scene, 3, 2, SPAWN, 123, 0, action, 0, 9, 9, 0))

        with self.db:
            change(3, 61, 2)
            transfer("INSERT INTO rps_property_transfer(", 18, 3, 1, 1, 61, GUEST, 5001, 3)
            transfer("INSERT INTO rps_property(", 61)
            self.db.execute("INSERT INTO rps_property_scene(propertyId,houseId) VALUES(61,18)")
            self.db.execute("INSERT INTO rps_property_key VALUES(1,2,?,0)", (OWNER,))
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,3)", (GUEST,))
            self.db.execute("INSERT INTO rps_property_starter VALUES(18,?,1,61,72,1000)", (GUEST,))
            receipt(72, "buy", 61, 2)

        def park(contract=2, remove_keys=True, expected_owner=GUEST):
            with self.db:
                change(4, None, 3, contract)
                if remove_keys:
                    self.db.execute(statement("Store", "DELETE FROM rps_property_key", 1))
                self.reserve_history("park", 61, 2, 0, 9, 3)
                receipt(73, "park", 61, 3)
                transfer("u.paidUntil=0 AND u.accessMask=0", 1, 5001)
                archive_occupancy(self.db, 1, 61, 1, GUEST, 18, 3, 5001, 4, expected_owner)
                transfer("SELECT t.propertyId,t.propertyId,NULL", 61)
                transfer("INSERT INTO rps_property_archive_", "scene", "scene", 61)
                transfer("DELETE FROM rps_property WHERE", 61, GUEST, 18, 3)
                self.db.execute(statement("Store", GUARD + "NOT EXISTS", 1, 3, 3, 1, 0))

        for changes in (dict(contract=0), dict(remove_keys=False), dict(expected_owner=OWNER)):
            with self.subTest(changes=changes), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
                park(**changes)
            self.assertEqual(self.db.execute("SELECT propertyId,status FROM rps_property_unit WHERE unitId=1").fetchone(),
                             (61, 3))
        park()
        self.assertEqual(reserved(), [(61,)])
        archive = statement("Transfer", "SELECT held.propertyId FROM rps_property_transfer held", GUEST, 18, 1, 1, 5001, 4)
        interior = statement("Trade", "SELECT interiorId FROM rps_property_interior WHERE propertyId=", archive)
        self.assertEqual(self.wallet_quote(GUEST, archive=archive, starter=interior), (9, 3, 1, 61, 0, 0, 61))
        self.assertEqual(self.db.execute("SELECT ownerGuid,propertyId,status,contract,generation "
                                         "FROM rps_property_unit WHERE unitId=1").fetchone(), (GUEST, None, 4, 2, 3))
        for changed in (dict(owner=OWNER), dict(account=17), dict(unit=2), dict(template=2), dict(world=2783)):
            self.assertEqual(reserved(**changed), [])
        self.assertEqual(transfer("SELECT t.propertyId FROM rps_property_transfer t", GUEST, 18, 1, 5001, 61, 4).fetchall(),
                         [])
        # A regular buy must not bind a reserved snapshot, even after its quote.
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute("INSERT INTO rps_property_transfer VALUES(62,1,1000000000,2,?,18,3,5001,1400,NULL)", (GUEST,))
            transfer("SELECT {},i.interiorId,i.propertyId", 62, 61, 61, GUEST, 18, 1, 5001, 4)
            require_one_transfer(self.db)

        def resume(archive=61, unit=1, scene=62, advance=False):
            with self.db:
                change(3, 62, 4)
                if advance:
                    self.db.execute("UPDATE rps_property_unit SET generation=5 WHERE unitId=1")
                self.reserve_history("resume", 61, 3, 0, 9, 3)
                receipt(74, "resume", 62, 4)
                transfer("INSERT INTO rps_property_transfer(", 18, 3, 1, 1, 62, GUEST, 5001, 3)
                transfer("INSERT INTO rps_property(", 62)
                transfer("AND u.generation=held.generation+2", archive, unit, scene, 3)
                transfer("SELECT {},i.interiorId,i.propertyId", 62, 61, 61, GUEST, 18, 1, 5001, 4)
                require_one_transfer(self.db)
                self.db.execute(statement("Store", GUARD + "NOT EXISTS", 1, 4, 4, 1, 62))

        for changed in (dict(archive=60), dict(unit=2), dict(scene=61), dict(advance=True)):
            with self.subTest(changed=changed), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
                resume(**changed)
            self.assertEqual(reserved(), [(61,)])
        resume()
        self.assertEqual(reserved(), [])
        self.assertEqual(self.wallet_quote(GUEST, archive=archive, starter=interior), (9, 3, 1, None, 0, 0, None))
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            resume()
        self.assertEqual(self.db.execute("SELECT propertyId,ownerGuid,status,generation FROM rps_property_unit "
                                         "WHERE unitId=1").fetchone(), (62, GUEST, 3, 4))
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_key").fetchall(), [])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet").fetchall(), [(GUEST, 9, 3)])
        self.assertEqual(self.db.execute("SELECT propertyId FROM rps_property_starter").fetchall(), [(61,)])
        self.assertEqual(self.db.execute("SELECT operation,amount,balanceBefore,balanceAfter,propertyId "
                                         "FROM rps_property_trade_receipt ORDER BY quoteId").fetchall(),
                         [("buy", 0, 9, 9, 61), ("park", 0, 9, 9, 61), ("resume", 0, 9, 9, 62)])
        self.reserve_history("park", 62, 4, 0, 9, 3)

    def test_paid_reserve_checks_purchase_price_archive_history_and_wallet_version(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,3)", (GUEST,))
            self.db.execute(statement("Trade", "INSERT INTO rps_property_trade_receipt", 73, GUEST, 18,
                                      1, 3, 3, 61, 3, 2, SPAWN, 123, 0, "park", 0, 9, 9, 0))
        # A park receipt alone is not proof of purchase.
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.reserve_history("resume", 61, 3, 15, 9, 3)
        with self.db:
            self.db.execute(statement("Trade", "INSERT INTO rps_property_trade_receipt", 72, GUEST, 18,
                                      1, 2, 2, 61, 3, 2, SPAWN, 123, 0, "buy", 15, 24, 9, 0))
        self.reserve_history("park", 61, 2, 15, 9, 3)
        self.reserve_history("resume", 61, 3, 15, 9, 3)
        for args in ((61, 2, 15, 9, 3), (61, 3, 14, 9, 3), (62, 3, 15, 9, 3),
                     (61, 3, 15, 8, 3), (61, 3, 15, 9, 2)):
            with self.subTest(args=args), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.reserve_history("resume", *args)

    def test_schema_preflight_matches_migrations(self):
        # Feed the production schema checks metadata from the actual migrated
        # tables, including the guard's required primary key.
        upgrade_addresses(self.db)
        self.db.executescript(sqlite_ddl(EXTRAS))
        self.db.create_function("DATABASE", 0, lambda: "characters")
        self.db.executescript("""
            ATTACH DATABASE ':memory:' AS information_schema;
            CREATE TABLE information_schema.tables AS
                SELECT 'characters' table_schema, name table_name, 'InnoDB' engine
                FROM main.sqlite_master WHERE type='table';
            CREATE TABLE information_schema.columns AS
                SELECT t.table_schema, t.table_name, c.name column_name, IF(c.pk, 'PRI', '') column_key,
                       c.cid + 1 ordinal_position, c.type column_type, lower(replace(c.type,' unsigned','')) data_type
                FROM information_schema.tables t, pragma_table_info(t.table_name) c;
            CREATE TABLE information_schema.statistics AS
                SELECT 'characters' table_schema, 'rps_property_interior' table_name, l.name index_name,
                       1-l.[unique] non_unique, i.name column_name
                FROM pragma_index_list('rps_property_interior') l, pragma_index_info(l.name) i;
        """)
        for module, count, omitted in (("Store", 55, "rps_property_guard"), ("Trade", 21, "rps_property_trade_wallet"),
                                       ("Trade", 6, "rps_property_starter"), ("Transfer", 3, "rps_property_interior"),
                                       ("Grant", 15, "rps_property_grant_week")):
            with self.subTest(module=module):
                check = statement(module, f"c.table_name='{omitted}'")
                self.assertEqual(self.db.execute(check).fetchone(), (count,))
                self.db.execute("DELETE FROM information_schema.columns WHERE table_name=?", (omitted,))
                self.assertLess(self.db.execute(check).fetchone()[0], count)
        indexes = statement("Transfer", "COUNT(DISTINCT indexedColumn)")
        self.assertEqual(self.db.execute(indexes).fetchone(), (2,))
        self.db.execute("UPDATE information_schema.statistics SET non_unique=1 WHERE column_name='previousPropertyId'")
        self.assertEqual(self.db.execute(indexes).fetchone(), (1,))
        shape = statement("Transfer", "COUNT(live.column_name)")
        archived, matching, live = self.db.execute(shape).fetchone()
        self.assertGreater(live, 0)
        self.assertEqual((archived, matching), (live, live))
        self.db.execute("UPDATE information_schema.columns SET ordinal_position=999 "
                        "WHERE table_name='rps_property_archive_decor' AND column_name='roomGuid'")
        self.assertEqual(self.db.execute(shape).fetchone(), (live, live - 1, live))

    def test_starter_claim_allows_missing_wallet_and_survives_scene_retirement(self):
        self.db.executescript(sqlite_ddl(EXTRAS))

        def claim(account, owner, scene, quote, balance=0, revision=0):
            with self.db:
                self.db.execute(statement("Trade", "INSERT INTO rps_property_starter(", account, owner,
                                          1, scene, quote, owner, balance, revision))
                self.db.execute(statement("Trade", GUARD + "ROW_COUNT"))

        eligible = statement("Trade", "SELECT COUNT(*)=0 FROM rps_property_starter", 17)
        self.assertEqual(self.wallet_quote(OWNER, starter=eligible), (None, None, 1, 0, 0, 0, 1))
        self.db.execute("INSERT INTO rps_property VALUES(61,?,17,3,5001,2)", (OWNER,))
        claim(17, OWNER, 61, 110)
        self.assertIsNone(self.db.execute("SELECT * FROM rps_property_trade_wallet").fetchone())
        self.db.execute("DELETE FROM rps_property WHERE propertyId=61")
        self.db.executescript(sqlite_ddl(EXTRAS))
        self.assertEqual(self.wallet_quote(GUEST, starter=eligible), (None, None, 1, 0, 0, 0, 0))
        for account, scene, quote in ((17, 62, 111), (18, 61, 111), (18, 62, 110)):
            with self.subTest(account=account, scene=scene, quote=quote), self.assertRaises(sqlite3.IntegrityError):
                claim(account, GUEST, scene, quote)
        with self.db:
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,3)", (GUEST,))
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            claim(18, GUEST, 62, 111, balance=9, revision=2)
        claim(18, GUEST, 62, 111, balance=9, revision=3)
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet").fetchall(), [(GUEST, 9, 3)])
        self.assertCountEqual(self.db.execute("SELECT bnetAccountId,ownerGuid FROM rps_property_starter"),
                              [(17, OWNER), (18, GUEST)])

    def test_expiry_refund_requires_matching_purchase_and_cannot_replay(self):
        def refund(receipt, amount=8, owner=OWNER, generation=2):
            with self.db:
                self.db.execute(statement("Trade", GUARD + "NOT EXISTS", 61, 1, owner, 17, generation, amount))
                self.db.execute(statement("Trade", "UPDATE `rps_property_trade_wallet`", amount, owner, 10**12 - amount))
                self.db.execute(statement("Trade", GUARD + "ROW_COUNT"))
                self.db.execute(statement("Trade", "INSERT INTO `rps_property_trade_receipt`", receipt, 17, 1,
                                          3, generation, 61, 1, amount, amount, owner))
                self.db.execute(statement("Trade", GUARD + "ROW_COUNT"))

        with self.db:
            self.db.execute(statement("Trade", "INSERT INTO rps_property_trade_receipt", 151, OWNER, 17,
                                      1, 2, 2, 61, 1, 2, SPAWN, 123, 0, "buy", 15, 24, 9, 1800))
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            refund(152)  # Wallet was removed.
        with self.db:
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,?,5)", (OWNER, 10**12 - 7))
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            refund(152)  # Would exceed the wallet cap.
        with self.db:
            self.db.execute("UPDATE rps_property_trade_wallet SET balance=9")
        for changes in (dict(owner=GUEST), dict(generation=3), dict(amount=16)):
            with self.subTest(changes=changes), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
                refund(152, **changes)
        refund(152)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "receipt.unitId"):
            refund(153)
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet").fetchall(), [(OWNER, 17, 6)])
        self.assertEqual(self.db.execute("SELECT quoteId,amount,balanceBefore,balanceAfter,spawnId "
                                         "FROM rps_property_trade_receipt WHERE operation='expired'").fetchall(),
                         [(152, 8, 9, 17, 0)])

    def test_event_grant_is_capped_per_account_and_unique_across_weeks(self):
        self.db.executescript(sqlite_ddl(EXTRAS))
        week = 1700438400
        following = week + 7 * 86400

        def credit(event, player=OWNER, start=week, amount=1, account=17, nonce=71):
            with self.db:
                for marker, args in (("INSERT INTO rps_property_grant_week ", (account, start)),
                                     ("INSERT INTO rps_property_trade_wallet ", (player,))):
                    sql = statement("Grant", marker, *args)
                    self.db.execute(re.sub(r"ON DUPLICATE KEY UPDATE (\w+)=\1", "ON CONFLICT DO NOTHING", sql))
                self.db.execute(statement("Grant", "INSERT INTO rps_property_grant ", event, 7, 42,
                                          amount, amount, nonce, player, event, account, start,
                                          2 - amount, 10**12 - amount))
                self.db.execute(statement("Grant", "UPDATE rps_property_trade_wallet", amount, player))
                self.db.execute(statement("Grant", "UPDATE rps_property_grant_week", amount, account, start))
            return self.db.execute(statement("Grant", "SELECT g.ownerGuid,g.amount,g.nonce",
                                             account, event, account, start, player)).fetchone()

        # A replay returns the original receiver and nonce, even for an alt
        # or after a new allowance begins. Every accepted grant revises the wallet.
        self.assertEqual(credit("a"), (OWNER, 1, 71, 1, 1, 1))
        self.assertEqual(credit("a", nonce=72), (OWNER, 1, 71, 1, 1, 1))
        self.assertEqual(credit("a", GUEST), (OWNER, 1, 71, 1, 1, 0))
        self.assertEqual(credit("b", GUEST, nonce=73), (GUEST, 1, 73, 1, 2, 1))
        self.assertEqual(credit("c"), (None, None, None, None, 2, 1))
        self.assertEqual(credit("b", OWNER, following), (GUEST, 1, 73, 1, 0, 1))
        self.assertEqual(credit("c", OWNER, following, amount=2), (OWNER, 2, 71, 3, 2, 3))
        self.assertEqual(credit("a", OWNER + 1, account=18), (OWNER + 1, 1, 71, 1, 1, 1))
        self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet"),
                              [(OWNER, 3, 2), (GUEST, 1, 1), (OWNER + 1, 1, 1)])
        self.assertEqual(self.db.execute("SELECT count(*) FROM rps_property_grant").fetchone(), (4,))
        self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(777,?,88)", (10**12,))
        self.assertEqual(credit("d", 777, account=19), (None, None, None, None, 0, 10**12))

    def test_revision_and_generation_guard_with_receipt_readback(self):
        guard = statement("Store", GUARD + "ROW_COUNT")
        readback = statement("Store", "SELECT c.nonce", 1, 2, 1)
        self.assertEqual(self.db.execute(readback).fetchone(), (None, 1, 1))
        with self.db:
            self.db.execute(statement("Store", "UPDATE rps_property_unit SET ", "revision=2,generation=2", 1, 1, 1))
            self.db.execute(guard)
            self.db.execute(statement("Store", "INSERT INTO rps_property_change ", 1, 2, 2, OWNER, "627579", 73))
        self.assertEqual(self.db.execute(readback).fetchone(), (73, 2, 2))
        for revision, generation in ((1, 2), (2, 1)):
            with self.subTest(revision=revision, generation=generation), self.assertRaisesRegex(
                sqlite3.IntegrityError, r"rps_property_guard\.id"
            ), self.db:
                # A stale UPDATE is legal SQL. The production guard must fail
                # the entire transaction even when the prior write succeeded.
                self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,9,1)", (OWNER,))
                self.db.execute(statement("Store", "UPDATE rps_property_unit SET ",
                                          "revision=3", 1, revision, generation))
                self.db.execute(guard)
            self.assertEqual(self.db.execute("SELECT count(*) FROM rps_property_trade_wallet").fetchone(), (0,))
            self.assertEqual(self.db.execute(readback).fetchone(), (73, 2, 2))

    def test_scene_owner_guard_rejects_missing_foreign_or_reused_scene(self):
        # A purchase writes the unit before the new registry row. The second
        # guard checks the final relationship after the purchase extension ran.
        with self.db:
            self.db.execute("INSERT INTO rps_property VALUES(3,?,17,3,5001,1)", (GUEST,))
        for scene in (42, 3, 2):
            with self.subTest(scene=scene), self.assertRaisesRegex(
                sqlite3.IntegrityError, r"rps_property_guard\.id"
            ), self.db:
                self.db.execute("UPDATE rps_property_unit SET propertyId=?,ownerGuid=? WHERE unitId=1", (scene, OWNER))
                self.db.execute(statement("Store", GUARD + "NOT EXISTS", 1, 1, 1, 1, scene))
        self.assertEqual(self.db.execute("SELECT propertyId FROM rps_property_unit WHERE unitId=1").fetchone(), (None,))

    def test_portal_and_agent_share_addresses_not_permissions(self):
        insert = "INSERT INTO rps_property_route(unitId,kind,spawnId,mapId,entry,flags) VALUES(?,?,?,0,123,?)"
        with self.db:
            self.db.executemany(insert, [(1, 1, SPAWN, 1), (2, 1, SPAWN, 1), (1, 2, SPAWN, 12)])
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute(insert, (1, 1, SPAWN, 31))
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute(insert, (3, 1, SPAWN, 1))
        with self.db:
            self.db.execute("DELETE FROM rps_property_route WHERE unitId=1 AND kind=1")
        self.assertCountEqual(self.db.execute("SELECT unitId,kind,spawnId,flags FROM rps_property_route"),
                              [(2, 1, SPAWN, 1), (1, 2, SPAWN, 12)])

    def test_key_scope_and_template_protection(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_key(unitId,generation,guestGuid) VALUES(1,1,?)", (GUEST,))
            self.db.execute("UPDATE rps_property_unit SET generation=2 WHERE unitId=1")
        active = "SELECT guestGuid FROM rps_property_key JOIN rps_property_unit USING(unitId,generation)"
        self.assertEqual(self.db.execute(active).fetchall(), [])
        with self.db:
            self.db.execute("INSERT INTO rps_property_key(unitId,generation,guestGuid) VALUES(1,2,?)", (GUEST,))
        self.assertEqual(self.db.execute(active).fetchall(), [(GUEST,)])
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.db.execute("DELETE FROM rps_property WHERE propertyId=1")

    def test_wallet_and_receipt_rollback_on_replay_or_competing_buyer(self):
        def purchase(quote, buyer, unit, revision):
            self.db.execute(statement("Trade", "UPDATE rps_property_trade_wallet", 9, buyer, 24, 0))
            self.db.execute(statement("Trade", GUARD + "ROW_COUNT"))
            self.db.execute(statement("Trade", "INSERT INTO rps_property_trade_receipt", quote, buyer, 17,
                                      unit, revision, 2, 61, 1, 2, SPAWN, 123, 0, "buy", 15, 24, 9, 1800))

        with self.db:
            self.db.execute("INSERT INTO rps_property_trade_wallet(ownerGuid) VALUES(?)", (GUEST,))
            self.assertEqual(self.db.execute("SELECT balance,revision FROM rps_property_trade_wallet").fetchone(),
                             (0, 0))
            self.db.execute("UPDATE rps_property_trade_wallet SET balance=24")
            self.db.execute("INSERT INTO rps_property_trade_wallet VALUES(?,24,0)", (OWNER,))
            purchase(151, OWNER, 1, 2)
        # A stale wallet, a reused receipt ID, and a competing buyer at the
        # same revision all abort through independent database constraints.
        for args, reason in (((153, OWNER, 2, 3), "guard"), ((151, GUEST, 2, 3), "receipt.quoteId"),
                             ((152, GUEST, 1, 2), "receipt.unitId")):
            with self.subTest(args=args), self.assertRaisesRegex(sqlite3.IntegrityError, reason), self.db:
                purchase(*args)
            self.assertCountEqual(self.db.execute("SELECT * FROM rps_property_trade_wallet"),
                                  [(OWNER, 9, 1), (GUEST, 24, 0)])
        self.assertEqual(self.db.execute("SELECT quoteId,ownerGuid FROM rps_property_trade_receipt").fetchall(),
                         [(151, OWNER)])
        self.db.execute(statement("Trade", GUARD + "NOT EXISTS", 61, 1, OWNER, 17, 2, 8))
        for args in ((61, 1, OWNER, 17, 2, 16), (61, 1, GUEST, 17, 2, 8), (61, 1, OWNER, 17, 3, 8)):
            with self.subTest(args=args), self.assertRaises(sqlite3.IntegrityError), self.db:
                self.db.execute(statement("Trade", GUARD + "NOT EXISTS", *args))

    def test_purchase_rekeys_parent_and_room_then_buyback_archives_all_tables(self):
        def transfer(marker, *args):
            return self.db.execute(statement("Transfer", marker, *args))

        with self.db:
            self.db.execute("INSERT INTO rps_property_scene(propertyId,houseId) VALUES(1,17)")
            self.db.execute("INSERT INTO rps_property_wmo VALUES(1,400017,10,20,30,1.5)")
            self.db.execute("INSERT INTO rps_property_rooms(propertyId,id,houseRoomId) VALUES(1,98,20)")
            self.db.execute("INSERT INTO rps_property_catalog VALUES(1,92,3,3,'')")
            self.db.execute("INSERT INTO rps_property_decor"
                            "(propertyId,id,houseDecorId,roomGuid,dyeSlot1,parentDecorGuid) "
                            "VALUES(1,911,92,98,12,710),(1,710,91,98,0,0)")
            self.db.execute("UPDATE rps_property_unit SET propertyId=61,ownerGuid=?,generation=2,status=3 "
                            "WHERE unitId=1", (GUEST,))
            transfer("INSERT INTO rps_property_transfer(", 18, 1, 1, 1, 61, GUEST, 5001, 3)
            transfer("INSERT INTO rps_property(", 61)
            transfer("INSERT INTO rps_property_scene(", 61, 18, 1)
            transfer("INSERT INTO rps_property_rooms ", 61, 107, 1)
            transfer("NOT BETWEEN 1", 61, 8, 61, 20)
            transfer("INSERT INTO rps_property_decor ", 61, 520, 107, 520, 1, 1, 1)
            transfer(GUARD + "(SELECT COUNT(*) FROM rps_property_decor", 61, 64, 1, 61)
            transfer("INSERT INTO rps_property_catalog ", 61, 1)
            transfer("INSERT INTO rps_property_delivery ", 61, 61, 61)
            transfer("INSERT INTO rps_property_wmo ", 61, 1)
            self.db.execute("INSERT INTO rps_property_fixtures VALUES(61,1,7)")
            eligible = statement("Transfer", "NOT EXISTS (SELECT houseDecorId", 61, 61, 61, 9144, 10952, 61, 5001)
        transfer(GUARD + "NOT ({})", eligible)
        self.assertCountEqual(self.db.execute("SELECT houseDecorId,quantity FROM rps_property_delivery"),
                              [(91, 1), (92, 4)])

        # A failed archive copy must leave the entire live scene accessible.
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            for _ in range(2):
                transfer("INSERT INTO rps_property_archive_", "scene", "scene", 61)
        self.assertEqual(self.db.execute("SELECT COUNT(*) FROM rps_property_archive_scene").fetchone(), (0,))
        tables = ("scene", "rooms", "decor", "catalog", "fixtures", "wmo")
        with self.db:
            self.db.execute("UPDATE rps_property_unit SET propertyId=NULL,ownerGuid=0,status=0,generation=3 WHERE unitId=1")
            archive_occupancy(self.db, 1, 61, 1, GUEST, 18, 1, 5001, 0, 0)
            for table in tables:
                transfer("INSERT INTO rps_property_archive_", table, table, 61)
            transfer("DELETE FROM rps_property WHERE", 61, GUEST, 18, 1)
        for table in tables:
            with self.subTest(table=table):
                live = f"SELECT count(*) FROM rps_property_{table} WHERE propertyId=61"
                archive = f"SELECT count(*) FROM rps_property_archive_{table} WHERE propertyId=61"
                self.assertEqual(self.db.execute(live).fetchone(), (0,))
                self.assertGreater(self.db.execute(archive).fetchone()[0], 0)
        self.assertCountEqual(self.db.execute("SELECT id,roomGuid,dyeSlot1,parentDecorGuid "
                                              "FROM rps_property_archive_decor"),
                              [(520, 107, 0, 0), (521, 107, 12, 520)])
        self.assertCountEqual(self.db.execute("SELECT propertyId,entry FROM rps_property_wmo"), [(1, 400017)])
        self.assertEqual(self.db.execute("SELECT max(propertyId) FROM rps_property_transfer").fetchone(), (61,))

    def test_restore_keeps_private_items_and_parent_links_but_drops_pet_binding(self):
        def transfer(marker, *args):
            return self.db.execute(statement("Transfer", marker, *args))

        with self.db:
            self.db.execute("INSERT INTO rps_property_transfer VALUES(61,1,1,2,?,18,1,5001,1200,1300)", (GUEST,))
            self.db.execute("INSERT INTO rps_property_archive_scene(propertyId,houseId,houseName) VALUES(61,18,'Лофт')")
            self.db.execute("INSERT INTO rps_property_archive_rooms(propertyId,id,houseRoomId) VALUES(61,107,20)")
            self.db.execute("INSERT INTO rps_property_archive_decor"
                            "(propertyId,id,houseDecorId,roomGuid,dyeSlot1,parentDecorGuid,sourceType,sourceValue,petGuid,petFlag) "
                            "VALUES(61,520,91,107,0,0,3,'',0,0),(61,521,92,107,12,520,5,'personal',123,1)")
            self.db.execute("INSERT INTO rps_property_archive_catalog VALUES(61,92,3,5,'personal')")
            self.db.execute("INSERT INTO rps_property_archive_fixtures VALUES(61,1,7)")
            self.db.execute("INSERT INTO rps_property_delivery VALUES(61,91,1)")
        upgrade_addresses(self.db)
        self.db.executescript(sqlite_ddl(EXTRAS))

        def restore():
            with self.db:
                self.db.execute("INSERT INTO rps_property_transfer VALUES(62,1,1000000000,2,?,18,3,5001,1400,NULL)",
                                (GUEST,))
                transfer("INSERT INTO rps_property(", 62)
                transfer("SELECT {},i.interiorId,i.propertyId", 62, 61, 61, GUEST, 18, 1, 5001, 4)
                require_one_transfer(self.db)
                transfer("INSERT INTO rps_property_scene (", 62, 18, 61)
                transfer("INSERT INTO rps_property_rooms(", 62, 501, 61)
                transfer(GUARD + "(SELECT COUNT(*) FROM rps_property_archive_rooms", 61, 8, 62, 20)
                transfer("INSERT INTO rps_property_decor(", 62, 711, 501, 711, 61, 61, 61)
                transfer(GUARD + "(SELECT COUNT(*) FROM rps_property_archive_decor", 61, 64, 61, 62)
                transfer("INSERT INTO rps_property_catalog(", 62, 61)
                transfer("INSERT INTO rps_property_fixtures(", 62, 61)
                transfer("INSERT INTO rps_property_delivery(", 62, 61)

        # A broken parent reference must not burn the snapshot or leave a
        # partially rebuilt live scene. The whole restore is retryable.
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"):
            self.db.execute("UPDATE rps_property_archive_decor SET parentDecorGuid=777 WHERE id=521")
            restore()
        self.assertEqual(self.db.execute("SELECT propertyId FROM rps_property_interior").fetchall(), [(61,)])
        restore()
        self.assertEqual(self.db.execute("SELECT houseName FROM rps_property_scene WHERE propertyId=62").fetchone(),
                         ("Лофт",))
        self.assertCountEqual(self.db.execute("SELECT id,roomGuid,dyeSlot1,parentDecorGuid,sourceType,sourceValue,"
                                              "petGuid,petFlag FROM rps_property_decor WHERE propertyId=62"),
                              [(711, 501, 0, 0, 3, "", 0, 0), (712, 501, 12, 711, 5, "personal", 0, 0)])
        self.assertEqual(self.db.execute("SELECT petGuid,petFlag FROM rps_property_archive_decor WHERE id=521").fetchone(),
                         (123, 1))
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_catalog").fetchall(), [(62, 92, 3, 5, "personal")])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_fixtures").fetchall(), [(62, 1, 7)])
        self.assertEqual(self.db.execute("SELECT * FROM rps_property_delivery WHERE propertyId=62").fetchall(),
                         [(62, 91, 1)])
        transfer(GUARD + "NOT ({})", statement("Transfer", "EXISTS (SELECT 1 FROM rps_property_scene WHERE", 62, 62))

    def test_collection_decor_fences_rebinding_retirement_and_restore(self):
        def local(sql):
            # SQLite text comparison is binary by default and has no FOR UPDATE.
            return re.sub(r"CAST\(((?:d\.)?sourceValue) AS BINARY\)", r"\1", sql).replace(" FOR UPDATE", "")

        with self.db:
            self.db.execute("INSERT INTO rps_property_scene(propertyId) VALUES(1)")
            self.db.execute("INSERT INTO rps_property_wmo VALUES(1,400017,0,0,0,0)")
            self.db.execute("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,sourceValue) "
                            "VALUES(1,100,92,'RPS_COLLECTION'),(1,101,93,'personal')")
            self.db.execute("INSERT INTO rps_property_archive_decor SELECT * FROM rps_property_decor")
        for ids in ((1, 0, 0), (2, 1, 0), (2, 0, 1)):
            guard = local(statement("Store", "WHERE propertyId IN ({},{},{})", *ids))
            with self.subTest(ids=ids), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute("UPDATE rps_property_unit SET generation=2 WHERE unitId=1")
                self.db.execute(guard)
            self.assertEqual(self.db.execute("SELECT generation FROM rps_property_unit WHERE unitId=1").fetchone(), (1,))
        allowed = local(statement("Transfer", "EXISTS (SELECT 1 FROM rps_property_scene WHERE", 1, 1))
        restore = local(statement("Transfer", "FROM rps_property_archive_decor WHERE propertyId={} AND CAST", 1))
        shell = local(statement("Wmo", "INSERT INTO rps_property_wmo SELECT", 1))
        self.assertEqual(self.db.execute("SELECT " + allowed).fetchone(), (0,))
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute(restore)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "rps_property_wmo"), self.db:
            self.db.execute(shell)
        with self.db:
            self.db.execute("DELETE FROM rps_property_decor WHERE id=100")
            self.db.execute("DELETE FROM rps_property_archive_decor WHERE id=100")
            self.db.execute(restore)
            self.db.execute(shell)
            self.db.execute(local(statement("Store", "WHERE propertyId IN ({},{},{})", 2, 1, 0)))
            self.assertEqual(self.db.execute("SELECT " + allowed).fetchone(), (1,))

    def test_legacy_sale_requires_initial_stock_and_no_interior_link(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_transfer VALUES(1,10,10,1,?,17,1,5001,1200,NULL)", (OWNER,))
            self.db.execute("INSERT INTO rps_property_catalog VALUES(1,92,3,3,'')")
            self.db.execute("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,sourceType) VALUES(1,100,92,3)")
            self.db.execute(statement("Transfer", "INSERT INTO rps_property_delivery ", 1, 1, 1))
            self.db.execute("DELETE FROM rps_property_decor WHERE id=100")
            self.db.execute("UPDATE rps_property_catalog SET quantity=4 WHERE propertyId=1")
        eligible = statement("Transfer", "NOT EXISTS (SELECT houseDecorId", 1, 1, 1, 9144, 10952, 1, 5001)
        guard = statement("Transfer", GUARD + "NOT ({})", eligible)
        self.db.execute(guard)
        with self.db:
            self.db.execute("INSERT INTO rps_property_catalog VALUES(1,9144,1,3,'')")
            self.db.execute(guard)
        for change in ("UPDATE rps_property SET mapId=2783 WHERE propertyId=1",
                       "UPDATE rps_property_catalog SET quantity=2 WHERE houseDecorId=9144",
                       "UPDATE rps_property_catalog SET sourceType=5 WHERE houseDecorId=9144"):
            with self.subTest(change=change), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute(change)
                self.db.execute(guard)
        with self.db:
            self.db.execute("DELETE FROM rps_property_catalog WHERE houseDecorId=9144")
        for change in ("sourceType=5", "sourceValue='personal'", "quantity=3", "quantity=5"):
            with self.subTest(change=change), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute(f"UPDATE rps_property_catalog SET {change} WHERE propertyId=1")
                self.db.execute(guard)
            stock = self.db.execute("SELECT quantity,sourceType,sourceValue FROM rps_property_catalog")
            self.assertEqual(stock.fetchone(), (4, 3, ""))
        self.db.executescript(sqlite_ddl(EXTRAS))
        unlinked = statement("Transfer", " AND NOT EXISTS (SELECT 1 FROM rps_property_interior WHERE propertyId=", 1)
        with self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
            self.db.execute(statement("Transfer", GUARD + "NOT ({})", eligible + unlinked))

    def test_bad_template_attachments_and_personal_decor_abort_copy(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_rooms(propertyId,id,houseRoomId) VALUES(1,98,20),(1,99,21)")
            self.db.execute("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,roomGuid) "
                            "VALUES(1,710,91,98),(1,911,92,99)")
        for change in ("parentDecorGuid=710", "sourceType=5", "sourceType=6", "petGuid=128"):
            with self.subTest(change=change), self.assertRaisesRegex(sqlite3.IntegrityError, "guard"), self.db:
                self.db.execute(f"UPDATE rps_property_decor SET {change} WHERE propertyId=1 AND id=911")
                self.db.execute(statement("Transfer", "INSERT INTO rps_property_decor ", 2, 520, 107, 520, 1, 1, 1))
                self.db.execute(statement("Transfer", GUARD + "(SELECT COUNT(*) FROM rps_property_decor", 2, 64, 1, 2))
            self.assertEqual(self.db.execute("SELECT count(*) FROM rps_property_decor WHERE propertyId=2").fetchone(),
                             (0,))


if __name__ == "__main__":
    unittest.main()
