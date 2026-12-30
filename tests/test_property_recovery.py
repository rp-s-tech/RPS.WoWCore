"""Expired leases. Execute the real collection recovery plan with an isolated ledger and SQLite."""

import re
import shutil
import sqlite3
import subprocess
import tempfile
import unittest
from contextlib import closing
from pathlib import Path

if __package__:
    from . import test_property_market as market, test_server_collection_sql as collection
else:
    import test_property_market as market
    import test_server_collection_sql as collection


RP = market.GAME / "RolePlay"


def section(module, start, end):
    source = market.read(RP / f"Roleplay{module}.cpp")
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


PROBE = r"""
#include "RoleplayPropertyRecovery.h"
#include "RoleplayPropertyTrade.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayWorldDecorLinks.h"
#include "DatabaseEnv.h"
#include <cassert>
#include <mutex>
#include <shared_mutex>
#include <set>

namespace RpsProperty {
    Record const* Lookup(uint64 id) {
        static Record house{81,202,10,1,5001};
        return id == house.Id ? &house : nullptr;
    }
    bool IsClosing(uint64 id) { return id == 81; }
    namespace Market {
        bool ExpiryEnabled() { return true; }
        Route Steward;
        std::set<std::pair<uint8,uint64>> Retiring;
        bool CanBind(Endpoint const& ep) { return ep.Spawn != 99; }
        // SERVICE
        constexpr uint64 Day = 86400;
        // EXPIRY
    }
}
namespace RpsWorldDecor::Store { bool Writable() { return true; } }
namespace RpsWorldDecor::Links {
    // GUARD
}
namespace RpsCollection {
    bool HomesEnabled() { return true; }
    bool IsWorldThread() { return true; }
    namespace World {
        namespace Models { bool IsReserved(uint32) { return false; } }
        Ledger Items;
        std::map<uint32,uint64> Versions;
        // INVENTORY
        // FINISH
    }
    namespace Home {
        std::shared_mutex IndexMutex;
        std::map<uint64, std::set<uint64>> Objects;
        std::map<uint64, uint64> Reservations;
        bool Loaded = true;
        // HOME
    }
}

int main() {
    using namespace RpsCollection;
    namespace Market = RpsProperty::Market;
    Item a;
    a.Key = 7; a.Revision = 11; a.Author = 123; a.Account = 10;
    a.Colors = {13,0,29}; a.Decor = 70; a.Go = 40; a.PairVersion = 2;
    a.Status = State::Placed;
    a.Placed = Placement{{Area::House,81,5001,2,0,1,11},55,202,{}};
    Item b = a;
    b.Key = 8; b.Source = Origin::Legacy; b.Placed->Object = 56; b.Colors[0] = 77;
    assert(World::Items.Load({a,b}));
    Market::Unit lease;
    lease.Id=11; lease.TemplateId=11; lease.PropertyId=81; lease.Owner=202;
    lease.MapId=5001; lease.Generation=2; lease.Revision=3; lease.Status=Market::Owned;
    lease.PaidUntil=100; lease.GraceDays=1; lease.Price=5; lease.Rent=1; lease.Refund=4;
    lease.Routes.push_back({{1,20,10,1},31,0});
    assert(Market::ServiceAvailable(lease));
    Market::Retiring.emplace(1,20);
    assert(!Market::ServiceAvailable(lease));
    Market::Retiring.clear();
    lease.Routes.front().Source.Spawn=99;
    assert(!Market::ServiceAvailable(lease));
    lease.Routes.front() = {{1,20,10,1},Market::Enter,0};
    assert(!Market::ServiceAvailable(lease));
    lease.Routes.push_back({{2,21,10,1},Market::Renew|Market::Sell,0});
    assert(Market::ServiceAvailable(lease));
    Recorder recorder;
    auto stage = [&] { return Market::Recovery::Stage(&recorder,lease); };
    Home::Objects[81] = {55,56};
    ++lease.PaidUntil;
    assert(!stage()); // still in grace
    --lease.PaidUntil;
    Home::Reservations[81] = 56;
    assert(!stage() && Home::Reservations[81] == 56);
    Home::Reservations.clear();
    Home::Objects[81].insert(57); // stale marker after reserving two copies
    assert(!stage() && !World::Items.Busy(10) && Home::Reservations.empty());
    Home::Objects[81].erase(57);
    ++lease.Generation;
    assert(!stage() && recorder.sql.empty());
    --lease.Generation;
    auto first = stage();
    assert(first && !stage() && World::Items.Busy(10));
    assert(World::Items.Available(10).empty() && Home::Objects.at(81).size()==2);
    first->Finish(false);
    assert(!World::Items.Busy(10) && World::Items.Available(10).empty());
    assert(Home::Objects.at(81).size()==2 && World::Items.Find(7)->Revision==11);
    recorder.sql.clear();
    auto revision = World::Versions[10];
    auto second = stage();
    assert(second);
    second->Finish(true);
    assert((World::Items.Available(10) == std::vector<Id>{7,8}));
    assert(World::Versions.at(10)>revision && !Home::Objects.contains(81) && !stage());
    for (auto item : {a,b}) {
        auto stored = World::Items.Find(item.Key);
        assert(stored && !stored->Placed && stored->Colors==item.Colors && stored->Revision==12);
        assert(stored->Source==item.Source && stored->Author==item.Author && stored->PairVersion==2);
    }
    for (auto const& sql : recorder.sql) std::cout << sql << "\n";
}
"""


def compile_probe(tmp):
    # Keep production reservations, ledger, guards and emitted SQL. Substitute only
    # the process services and the clock. The instant is exactly paidUntil + grace.
    code = PROBE.replace("// EXPIRY", section("PropertyTrade", "bool ExpiredForRelease(", "bool AppendExpiryReceipt("))
    code = code.replace("// SERVICE", section("PropertyMarket", "bool ServiceAvailable(", "void Initialize()"))
    code = code.replace("// GUARD", section("WorldDecorLinks", "void Guard(", "void Append("))
    code = code.replace("// INVENTORY", "\n".join((
        section("CollectionWorld", "void InvalidateStock(", "struct Preview"),
        section("CollectionWorld", "Ledger const& Inventory()", "\n"),
        section("CollectionWorld", "bool ReserveHome(", "void Forget("),
    )))
    code = code.replace("// FINISH", section("CollectionWorld", "void Finish(Batch const&", "\n}"))
    code = code.replace("// HOME", section("CollectionHome", "bool ReserveRecovery(", "bool ReserveGrant("))
    (tmp / "probe.cpp").write_text(code)
    (tmp / "Define.h").write_text(
        "#pragma once\n#include <cstdint>\n#define TC_GAME_API\n"
        "using uint8=std::uint8_t; using uint32=std::uint32_t; using uint64=std::uint64_t;\n"
        "using int32=std::int32_t;\n")
    (tmp / "GameTime.h").write_text("namespace GameTime { inline int GetGameTime(){ return 86500; } }\n")
    (tmp / "Random.h").write_text("inline unsigned rand32(){ static unsigned n=0; return ++n; }\n")
    (tmp / "Position.h").write_text("struct Position {};\n")
    (tmp / "ObjectGuid.h").write_text("class ObjectGuid {};\n")
    (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction = struct Recorder*;\n")
    (tmp / "DatabaseEnv.h").write_text(r"""
        #pragma once
        #include <format>
        #include <vector>
        #include <iostream>
        struct Recorder {
            std::vector<std::string> sql;
            void Append(char const* text) { sql.emplace_back(text); }
            template<class... T> void PAppend(std::format_string<T...> fmt, T&&... args) {
                sql.push_back(std::format(fmt, std::forward<T>(args)...));
            }
        };
    """)
    (tmp / "StringFormat.h").write_text(r"""
        #include <format>
        namespace Trinity {
            template<class... T> std::string StringFormat(std::format_string<T...> fmt, T&&... args) {
                return std::format(fmt, std::forward<T>(args)...);
            }
        }
    """)
    subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                    "probe.cpp", RP / "RoleplayServerCollection.cpp", RP / "RoleplayCollectionHomeWrite.cpp",
                    RP / "RoleplayPropertyRecovery.cpp", "-o", "probe"], cwd=tmp, check=True)
    return subprocess.check_output([tmp / "probe"], text=True).splitlines()


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class ExpiryRecovery(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as work:
            cls.commands = compile_probe(Path(work))

    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.create_function("UNIX_TIMESTAMP", 0, lambda: 86500)
        self.db.executescript("PRAGMA foreign_keys=ON;" + market.sqlite_ddl() + collection.sqlite_ddl() + """
            CREATE TABLE rps_world_decor_guard(id INTEGER PRIMARY KEY);
            INSERT INTO rps_property VALUES (11,101,20,1,5001,1),(81,202,10,1,5001,2);
            INSERT INTO rps_property_unit(unitId,templateId,propertyId,ownerGuid,mapId,generation,revision,status,
                name,price,rent,refund,paidUntil,graceDays) VALUES (11,11,81,202,5001,2,3,3,'home',5,1,4,100,1);
            INSERT INTO rps_property_rooms(propertyId,id,houseRoomId) VALUES (81,900,20);
            INSERT INTO rps_property_scene(propertyId) VALUES (81);
            INSERT INTO rps_property_transfer VALUES (81,11,11,2,202,10,1,5001,88,NULL);
            INSERT INTO rps_property_decor(propertyId,id,houseDecorId,roomGuid) VALUES (81,77,70,900);
            INSERT INTO rps_property_trade_wallet VALUES (202,11,5);
        """)
        self.db.execute(market.statement("Trade", "INSERT INTO rps_property_trade_receipt", 151, 202, 10,
                                         11, 3, 2, 81, 1, 2, 41, 123, 0, "buy", 5, 16, 11, 100))
        for key, origin in ((7, 0), (8, 2)):
            dye = 77 if origin else 13
            self.db.execute("INSERT INTO rps_collection_item VALUES (?,10,123,?,1,40,70,2,?,0,29,1,11,?)",
                            (key, origin, dye, str(key)))
            self.db.execute("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,roomGuid,"
                            "dyeSlot0,dyeSlot2,sourceValue) VALUES (81,?,70,900,?,29,'RPS_COLLECTION')", (key + 48, dye))
            self.db.execute("INSERT INTO rps_collection_placement VALUES (?,202,1,81,11,2,0,1,1,?,5001,0,0,0,0,0,0,1,1)",
                            (key, key + 48))
            self.db.execute("INSERT INTO rps_collection_grant VALUES (?,303,1,81,11,2,1,0,1)", (key,))
        self.db.commit()

    def recover(self):
        with self.db:
            closed = "generation=3,revision=4,status=0,propertyId=NULL,ownerGuid=0,paidUntil=0"
            commands = [
                *self.commands,
                market.statement("Store", "UPDATE rps_property_unit SET {}", closed, 11, 3, 2),
                market.statement("Store", "WHERE ROW_COUNT()<>1"),
                market.statement("Store", "CAST(sourceValue AS BINARY)", 11, 81, 0),
                market.statement("Trade", market.GUARD + "NOT EXISTS", 81, 11, 202, 10, 2, 4),
                market.statement("RecoveryRefund", "INSERT INTO rps_property_trade_wallet", 202)
                      .replace("ON DUPLICATE KEY UPDATE ownerGuid=ownerGuid", "ON CONFLICT(ownerGuid) DO NOTHING"),
                market.statement("Trade", "UPDATE `rps_property_trade_wallet", 4, 202, 10**12 - 4),
                market.statement("Trade", market.GUARD + "ROW_COUNT"),
                market.statement("Trade", "INSERT INTO `rps_property_trade_receipt", 152, 10, 11,
                                 4, 2, 81, 1, 4, 4, 202),
                market.statement("Trade", market.GUARD + "ROW_COUNT"),
            ]
            for sql in commands:
                # SQLite lacks row locks and the MySQL BINARY type.
                sql = sql.replace(" FOR UPDATE", "").replace("ROW_COUNT()", "changes()")
                sql = re.sub(r"CAST\(([\w.]+) AS BINARY\)", r"\1 COLLATE BINARY", sql)
                self.db.execute(sql)
            market.archive_occupancy(self.db, 11, 81, 11, 202, 10, 1, 5001, 0, 0)
            for table in ("scene", "rooms", "decor", "catalog", "fixtures", "wmo"):
                self.db.execute(market.statement("Transfer", "INSERT INTO rps_property_archive_", table, table, 81))
            self.db.execute(market.statement("Transfer", "DELETE FROM rps_property WHERE", 81, 202, 10, 1))
            market.require_one_transfer(self.db)

    def test_return_and_replay(self):
        self.recover()
        self.assertEqual(self.db.execute("SELECT itemId,origin,state,revision,dye0,dye1,dye2,pairVersion "
                                         "FROM rps_collection_item ORDER BY itemId").fetchall(),
                         [(7, 0, 0, 12, 13, 0, 29, 2), (8, 2, 0, 12, 77, 0, 29, 2)])
        self.assertEqual(self.db.execute("SELECT id FROM rps_property_archive_decor").fetchall(), [(77,)])
        self.assertEqual(self.db.execute("SELECT id FROM rps_property_decor").fetchall(), [])
        self.assertEqual(self.db.execute("SELECT balance,revision FROM rps_property_trade_wallet").fetchone(), (15, 6))
        self.assertEqual(self.db.execute("SELECT status,ownerGuid,propertyId FROM rps_property_unit").fetchone(),
                         (0, 0, None))
        for table in ("placement", "grant"):
            self.assertEqual(self.db.execute(f"SELECT count(*) FROM rps_collection_{table}").fetchone(), (0,))
        self.assertEqual(self.db.execute("SELECT count(*) FROM rps_collection_receipt").fetchone(), (2,))
        self.assert_rollback()

    def assert_rollback(self):
        before = list(self.db.iterdump())
        with self.assertRaises(sqlite3.IntegrityError):
            self.recover()
        self.assertEqual(list(self.db.iterdump()), before)

    def test_late_failure_preserves_ledger_grants_and_wallet(self):
        with self.db:
            self.db.execute("INSERT INTO rps_property_archive_decor SELECT * FROM rps_property_decor WHERE id=77")
        self.assert_rollback()

    def test_expiry_with_no_wallet_uses_zero_and_does_not_require_the_refund_migration(self):
        with self.db:
            self.db.execute("DELETE FROM rps_property_trade_wallet")
        self.recover()
        self.assertEqual(self.db.execute("SELECT balance,revision FROM rps_property_trade_wallet").fetchone(), (4, 1))
        self.assert_rollback()

    def test_changed_lease_or_second_copy_rolls_back_first(self):
        for change in (
            "UPDATE rps_property_unit SET paidUntil=101",
            "UPDATE rps_property_unit SET ownerGuid=303",
            "UPDATE rps_property_unit SET generation=3",
            "UPDATE rps_collection_item SET revision=12 WHERE itemId=8",
            "UPDATE rps_collection_item SET dye2=32 WHERE itemId=8",
            "UPDATE rps_collection_placement SET posX=5 WHERE itemId=8",
            "UPDATE rps_property_decor SET parentDecorGuid=56 WHERE id=77",
            "UPDATE rps_property_decor SET sourceValue='other' WHERE id=56",
            "UPDATE rps_property_decor SET sourceValue='RPS_COLLECTION' WHERE id=77",
            "UPDATE rps_property_trade_wallet SET balance=1000000000000",
            "DELETE FROM rps_property_trade_receipt",
        ):
            with self.subTest(change=change), closing(sqlite3.connect(":memory:")) as baseline:
                self.db.backup(baseline)
                try:
                    self.db.execute(change)
                    self.db.commit()
                    self.assert_rollback()
                finally:
                    baseline.backup(self.db)


if __name__ == "__main__":
    unittest.main()
