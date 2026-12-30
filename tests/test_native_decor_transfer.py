"""P05. Exercise native stock moves and the real blueprint picker without a server."""

import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile
import unittest


GAME = Path(__file__).resolve().parents[1] / "src/server/game"
RP = GAME / "RolePlay"
COMPILER = "cl.exe" if os.name == "nt" else "g++"


RECORDER = r"""
#pragma once
#include <cassert>
#include <format>
#include <iostream>
#include <string>
#include <utility>
struct Recorder {
    bool strict=false;
    void RequireSession(){strict=true;}
    template<class... T> void PAppend(std::format_string<T...> fmt, T&&... args) {
        assert(strict);
        std::cout << std::format(fmt, std::forward<T>(args)...) << '\n';
    }
};
"""

PROBE = r"""
#include "RoleplayNativeDecorStorage.h"
#include "RoleplayNativeDecorTransfer.h"
#include "DatabaseEnv.h"
#include <algorithm>
#include <cassert>
#include <unordered_map>

namespace RpsCollection::NativeDyes {
    bool requested, ready, broken;
    bool Requested(){ return requested; }
    bool Ready(){ return ready; }
    bool Usable(){ return ready || (!broken && !requested); }
}

// The seams represent a concrete, independently dyed copy in a house.
// A generated or stale pooled ID must never reach placement in tracked mode.
using Palette = std::array<uint32,3>;
constexpr Palette colors{4,5,6};
enum HousingResult { HOUSING_RESULT_SUCCESS, HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE };
enum class HighGuid { Housing };
constexpr uint8 DECOR_SOURCE_STANDARD = 0;
struct ObjectGuid {
    unsigned Id{};
    static const ObjectGuid Empty;
    bool IsEmpty() const { return !Id; }
    uint64 GetCounter() const { return Id; }
    template<HighGuid> static ObjectGuid Create(int,int,uint32,uint64){ return {88}; }
};
const ObjectGuid ObjectGuid::Empty{};
struct RealmInfo { int Realm=1; };
struct Realms { RealmInfo GetCurrentRealmId(){return {};} } realms;
auto sRealmList=&realms;
namespace Battlenet {
    struct Account {
        void RemoveHousingDecorStorageEntry(ObjectGuid){ assert(false); }
        void SetHousingDecorStorageEntry(ObjectGuid,ObjectGuid,uint8,std::string){ assert(false); }
    };
}
struct Session {
    Battlenet::Account account;
    Battlenet::Account& GetBattlenetAccount(){return account;}
};
struct Player {
    Session session;
    Session* GetSession(){return &session;}
    ObjectGuid GetGUID(){return {11};}
};
struct Frame {};
struct Quat { float X{},Y{},Z{},W{1}; };
struct HousingBlueprintDecor { uint32 DecorEntryId=126; Palette DyeSlots=colors; float Scale=1; };
struct HousingBlueprintApplyResult {
    uint32 PlacedDecor=0,SkippedDecor=0;
    std::vector<ObjectGuid> RemovedDecor;
};
void ToWorld(Frame,HousingBlueprintDecor,float& x,float& y,float& z,Quat&){x=y=z=0.f;}
struct Housing {
    struct PlacedDecor { uint32 DecorEntryId=126; ObjectGuid RoomGuid{1}; uint8 SourceType=3; std::string SourceValue; };
    bool tracked=true, missing=false, fail=false, pending=false;
    uint32 republished=0, cancelled=0, legacyDyes=0;
    std::vector<std::pair<ObjectGuid,PlacedDecor>> placed{{ObjectGuid{55},PlacedDecor{}}};
    bool TracksNativeDyes() const { return tracked; }
    auto const& GetPlacedDecorMap() const {return placed;}
    static bool IsExteriorDecorPlacement(ObjectGuid){return false;}
    PlacedDecor const* GetPlacedDecor(ObjectGuid){return &placed.front().second;}
    HousingResult RemoveDecor(ObjectGuid){placed.clear(); return HOUSING_RESULT_SUCCESS;}
    ObjectGuid GenerateDecorGuid(uint32){assert(false); return {};}
    bool IsStoragePopulated(){return false;}
    void PopulateCatalogStorageEntries(){++republished;}
    void CommitDecorDyes(ObjectGuid, Palette, bool){++legacyDyes;}
    ObjectGuid MintStorageDecorVariant(uint32 entry,HousingResult& result,Palette const& dyes) {
        assert(entry==126 && dyes==colors && tracked && !pending);
        if(missing) return {};
        result=HOUSING_RESULT_SUCCESS;
        pending=true;
        return {77};
    }
    void CancelPendingPlacement(ObjectGuid guid){assert(guid.Id==77 && pending); pending=false; ++cancelled;}
    HousingResult PlaceDecorWithGuid(ObjectGuid guid,uint32,float,float,float,float,float,float,float,ObjectGuid,float) {
        assert(guid.Id==(tracked?77u:55u));
        if(fail) return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
        pending=false;
        return HOUSING_RESULT_SUCCESS;
    }
};
uint32 CatalogCount(Housing const&,uint32){return 1;}
// BLUEPRINT

int main(){
    for(int path=0;path<4;++path){
        Housing h;
        h.tracked=path!=3; h.missing=path==1; h.fail=path==2;
        Player p;
        DecorPool pool(h);
        HousingBlueprintApplyResult result;
        TakeDecorOut(&h,false,pool,result);
        assert(result.RemovedDecor.size()==1 && pool.Entries.empty()==h.tracked);
        PlaceBlueprintDecor(&p,&h,{},ObjectGuid{1},{},pool,result);
        ReturnPoolToStorage(&p,&h,pool);
        assert(!h.pending && h.cancelled==unsigned(path==2));
        assert(result.PlacedDecor==unsigned(path==0 || path==3));
        assert(result.SkippedDecor+result.PlacedDecor==1);
        assert(h.republished==unsigned(h.tracked) && h.legacyDyes==unsigned(!h.tracked));
    }
    using namespace RpsCollection::NativeDyes;
    Recorder tx;
    requested=true; ready=false;
    assert(!TransferAvailable());
    requested=false;
    broken=true;
    assert(!TransferAvailable());
    broken=false;
    assert(TransferAvailable());
    std::cout << ":legacy\n";
    CopyStarterCatalog(&tx,10,20);
    ArchiveCatalog(&tx,10);
    RestoreCatalog(&tx,10,30);
    Inherit(&tx,10,20);
    assert(!tx.strict);
    ready=true;
    for(bool enabled:{false,true}){
        requested=enabled;
        assert(TransferAvailable());
        std::cout << (enabled?":copy\n":":rollback\n");
        CopyStarterCatalog(&tx,10,20);
    }
    std::cout << ":archive\n";
    ArchiveCatalog(&tx,10);
    std::cout << ":restore\n";
    RestoreCatalog(&tx,10,30);
    std::cout << ":inherit\n";
    tx.strict=false;
    Inherit(&tx,10,20);
    Inherit(&tx,20,20);
}
"""


def compile_probe(tmp):
    source = (GAME / "Housing/HousingBlueprintMgr.cpp").read_text(encoding="utf-8")
    begin = source.index("struct PooledDecor")
    end = source.index("\n}\n\nHousingBlueprintMgr&", begin)
    (tmp / "probe.cpp").write_text(PROBE.replace("// BLUEPRINT", source[begin:end]), encoding="utf-8")
    (tmp / "Define.h").write_text(
        "#pragma once\n#include <cstdint>\n"
        "using uint8=std::uint8_t; using uint32=std::uint32_t; using uint64=std::uint64_t;\n")
    (tmp / "DatabaseEnvFwd.h").write_text(
        "#pragma once\nusing CharacterDatabaseTransaction=struct Recorder*;\n"
        "using PreparedQueryResult=struct Result*;\n")
    (tmp / "DatabaseEnv.h").write_text(RECORDER)
    inputs = ["probe.cpp", str(RP / "RoleplayNativeDecorTransfer.cpp")]
    if os.name == "nt":
        command = [COMPILER, "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/W4", "/WX",
                   "/I.", f"/I{RP}", *inputs, "/Feprobe.exe"]
    else:
        command = [COMPILER, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", str(RP),
                   *inputs, "-o", "probe"]
    subprocess.run(command, cwd=tmp, check=True)
    output = subprocess.check_output([tmp / ("probe.exe" if os.name == "nt" else "probe")], cwd=tmp, text=True)
    groups = {}
    for sql in output.splitlines():
        if sql.startswith(":"):
            statements = groups[sql[1:]] = []
        else:
            statements.append(sql)
    return groups


class CharacterDeletion(unittest.TestCase):
    def test_request_has_one_house_action_even_for_soft_delete(self):
        source = (GAME / "Handlers/CharacterHandler.cpp").read_text(encoding="utf-8")
        handler = source.split("void WorldSession::HandleCharDeleteOpcode(", 1)[1].split("\n}", 1)[0]
        self.assertNotIn("DeleteHouseForOwner(", handler)
        self.assertEqual(handler.count("Player::DeleteFromDB(charDelete.Guid, accountId, true, false, finish)"), 1)
        failure = handler.split("if (!applied)", 1)[1]
        self.assertIn("SendCharDelete(CHAR_DELETE_FAILED);", failure.split("return;", 1)[0])
        self.assertLess(failure.index("return;"), failure.index("RemoveAllPlayerEventsAndInvites"))
        self.assertIn("finish(false);", handler.split("if (!Player::DeleteFromDB(", 1)[1])
        self.assertIn("sHousingMgr.IsAccountChanging(account)", source)
        self.assertIn("characterInfo->IsDeleted", handler)
        source = (GAME / "Entities/Player/Player.cpp").read_text(encoding="utf-8")
        removal = source.split("Player::DeleteFromDB(ObjectGuid playerguid,", 1)[1].split("\n}", 1)[0]
        self.assertEqual(removal.count("sHousingMgr.DeleteHouseForOwner("), 1)
        before, after = removal.split("sHousingMgr.DeleteHouseForOwner(", 1)
        self.assertIn("CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction()", before)
        self.assertTrue(after.startswith("playerguid, accountId, bool(done), trans, change)"))
        self.assertLess(after.index("if (applied)"), after.index("DeleteCharacterCacheEntry"))
        self.assertLess(after.index("if (applied)"), after.index("LoginDatabase.CommitTransaction"))
        self.assertIn("sHousingMgr.CommitOwnerChange(change, trans, std::move(publish))", after)
        self.assertIn("case CHAR_DELETE_UNLINK:", after)
        self.assertIn("case CHAR_DELETE_REMOVE:", after)
        self.assertLess(after.index("CHAR_UPD_DELETE_INFO"), after.rindex("CharacterDatabase.CommitTransaction(trans)"))
        manager = (GAME / "Housing/HousingMgr.cpp").read_text(encoding="utf-8")
        body = manager.split("bool HousingMgr::DeleteHouseForOwner(", 1)[1].split("\n}", 1)[0]
        self.assertNotIn("CharacterDatabase.CommitTransaction", body)
        self.assertNotIn("CharacterDatabase.BeginTransaction", body)
        self.assertLess(body.index("BusyOwner(owner)"), body.index("CharacterDatabase.PQuery"))
        self.assertLess(body.index("if (!rows"), body.index("if (fields[3].IsNull())"))
        self.assertIn("!canConfirm", body)
        self.assertIn("NativeDyes::BusyCharacter(guid.GetCounter())", manager)
        body = manager.split("bool HousingMgr::PrepareOwnerChange(", 1)[1].split("\n}", 1)[0]
        self.assertLess(body.index("BusyOwner(heir)"), body.index("district->TransferPlot"))
        self.assertIn("NativeDyes::Inherit(trans, owner.GetCounter(), heir.GetCounter())", body)
        self.assertIn("Housing::DeleteFromDB(owner.GetCounter(), trans)", body)
        self.assertLess(body.index("!RpsCollection::NativeDyes::TransferAvailable()"), body.index("Housing::DeleteFromDB"))

    def test_account_and_commands_handle_refusal(self):
        source = (GAME / "Accounts/AccountMgr.cpp").read_text(encoding="utf-8")
        delete = source.split("AccountMgr::DeleteAccount(uint32", 1)[1].split("\n}", 1)[0]
        self.assertLess(delete.index("CheckAccountDeletion"), delete.index("KickPlayer("))
        refused = delete.split("if (!Player::DeleteFromDB(", 1)[1]
        self.assertLess(refused.index("AOR_DB_INTERNAL_ERROR"), refused.index("CHAR_DEL_TUTORIALS"))
        commands = (GAME.parent / "scripts/Commands/cs_character.cpp").read_text(encoding="utf-8")
        self.assertEqual(commands.count("if (!Player::DeleteFromDB("), 2)

    def test_owner_change_publishes_only_after_callback(self):
        source = (GAME / "Housing/Housing.cpp").read_text(encoding="utf-8")
        body = source.split("HousingResult Housing::ChangeOwner(", 1)[1].split("\n}", 1)[0]
        self.assertLess(body.index("CommitOwnerChange"), body.index("if (applied)"))
        self.assertLess(body.index("if (applied)"), body.index("_ownerGuid = change.Heir"))
        self.assertIn("ref.lock().get() != player", body)
        self.assertNotIn("CharacterDatabase.CommitTransaction", body)
        self.assertIn("sHousingMgr.UpdateOwnerChanges()", source)
        district = (GAME / "Housing/Neighborhood.cpp").read_text(encoding="utf-8")
        transfer = district.split("bool Neighborhood::TransferPlot(", 1)[1].split("\n}", 1)[0]
        self.assertLess(transfer.rindex("trans->Append"), transfer.index("oldItr->PlayerGuid = newOwnerGuid"))


@unittest.skipUnless(shutil.which(COMPILER), "C++20 compiler required")
class NativeTransfer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as work:
            cls.statements = compile_probe(Path(work))

    def setUp(self):
        db = self.db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.create_function("OCTET_LENGTH", 1, lambda x: len(x.encode()) if isinstance(x, str) else len(x))
        db.create_function("LOCATE", 2, lambda part, value: value.find(part)+1)
        db.execute("CREATE TABLE rps_property_guard(id INTEGER PRIMARY KEY)")
        for prefix in ("", "archive_"):
            db.execute(f"CREATE TABLE rps_property_{prefix}catalog("
                       "propertyId,houseDecorId,quantity,sourceType,sourceValue,PRIMARY KEY(propertyId,houseDecorId))")
            db.execute(f"CREATE TABLE rps_native_decor_{prefix}stock("
                       "scopeType,scopeId,houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2,"
                       "PRIMARY KEY(scopeType,scopeId,houseDecorId,slotIndex))")
        db.executemany("INSERT INTO rps_property_catalog VALUES(10,?,?,?,?)",
                       [(126, 4, 3, ""), (177, 2, 6, "paid"), (188, 1, 0, "private")])
        db.executemany("INSERT INTO rps_native_decor_stock VALUES(?,?,?,?,?,?,?,?,?)", [
            (1, 10, 126, 99999, 3, "", 4, 5, 6),
            (1, 10, 126, 2, 5, "grant", 91, 0, 7),
            (1, 10, 177, 8, 3, "", 42, 0, 0),
            (1, 10, 188, 0, 0, "private", 1, 2, 3),
            (0, 10, 126, 8, 6, "source", 61, 62, 63),
            (0, 20, 126, 1, 6, "stale", 8, 9, 10)])
        db.commit()

    def apply(self, action):
        for sql in self.statements[action]:
            self.db.execute(sql)

    def stock(self, scope, owner, archive=False):
        table = "rps_native_decor_archive_stock" if archive else "rps_native_decor_stock"
        return list(self.db.execute("SELECT houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2 "
                                    f"FROM {table} WHERE scopeType=? AND scopeId=? ORDER BY 1,2", (scope, owner)))

    def test_starter_counts_no_origin_leak_or_double_grant(self):
        self.assertEqual(self.statements["copy"], self.statements["rollback"])
        original = self.stock(1, 10)
        self.apply("copy")
        self.assertEqual(list(self.db.execute("SELECT houseDecorId,quantity,sourceType,sourceValue "
                                             "FROM rps_property_catalog WHERE propertyId=20 ORDER BY 1")),
                         [(126, 3, 3, ""), (177, 1, 3, "")])
        # A fresh template includes starter quantities only. The original dye
        # channels of those unplaced copies remain with their actual owner.
        self.assertFalse(self.stock(1, 20))
        self.assertEqual(self.stock(1, 10), original)

    def test_sale_and_restore_rekey_only_personal_archive(self):
        before, ordinary = self.stock(1, 10), self.stock(0, 10)
        with self.db:
            self.db.execute("INSERT INTO rps_property_archive_catalog SELECT * FROM rps_property_catalog")
            self.apply("archive")
            self.db.execute("DELETE FROM rps_property_catalog WHERE propertyId=10")
        self.assertFalse(self.stock(1, 10))
        self.assertEqual(self.stock(1, 10, True), before)
        self.apply("restore")
        self.assertEqual(self.stock(1, 30), before)
        self.assertEqual(self.stock(0, 10), ordinary)
        with self.assertRaises(sqlite3.IntegrityError):
            self.apply("restore")

    def test_late_failure_rolls_back_both_scopes(self):
        original = self.stock(1, 10)
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.apply("archive")
            self.db.execute("INSERT INTO rps_property_guard VALUES(1),(1)")
        self.assertEqual(self.stock(1, 10), original)
        self.assertFalse(self.stock(1, 10, True))

    def test_malformed_sources_fail_closed(self):
        for mutation in ["DELETE FROM rps_property_catalog WHERE houseDecorId=126",
                         "UPDATE rps_property_catalog SET quantity=1 WHERE houseDecorId=126",
                         "UPDATE rps_property_catalog SET quantity=100001 WHERE houseDecorId=126",
                         "UPDATE rps_native_decor_stock SET sourceValue='RPS_COLLECTION'",
                         "UPDATE rps_native_decor_stock SET sourceType=7",
                         "UPDATE rps_native_decor_stock SET slotIndex=100000 WHERE slotIndex=99999"]:
            with self.subTest(mutation=mutation), self.assertRaises(sqlite3.IntegrityError), self.db:
                self.db.execute(mutation)
                self.apply("copy")
            self.assertFalse(self.stock(1, 20))

    def test_character_inheritance_preserves_property_with_same_id(self):
        source, property_stock = self.stock(0, 10), self.stock(1, 10)
        self.apply("inherit")
        self.assertFalse(self.stock(0, 10))
        self.assertEqual(self.stock(0, 20), source)
        self.assertEqual(self.stock(1, 10), property_stock)

    def test_failed_character_unlink_cannot_commit_rekey(self):
        source, old_heir = self.stock(0, 10), self.stock(0, 20)
        self.db.execute("CREATE TABLE characters(guid PRIMARY KEY, deleted INTEGER CHECK(deleted<>1))")
        self.db.execute("INSERT INTO characters VALUES(10,0)")
        self.db.commit()
        with self.assertRaises(sqlite3.IntegrityError), self.db:
            self.apply("inherit")
            self.db.execute("UPDATE characters SET deleted=1 WHERE guid=10")
        self.assertEqual(self.stock(0, 10), source)
        self.assertEqual(self.stock(0, 20), old_heir)

    def test_disabled_without_tables_uses_legacy_queries_only(self):
        self.db.execute("DROP TABLE rps_native_decor_stock")
        self.db.execute("DROP TABLE rps_native_decor_archive_stock")
        self.assertEqual(self.statements["legacy"], [])

    @unittest.skipUnless(shutil.which("mysqlsh"), "MySQL Shell offline parser required")
    def test_mysql_syntax(self):
        sql = [stmt for group in self.statements.values() for stmt in group]
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "check.js"
            path.write_text("for(let sql of "+json.dumps(sql)+") mysql.parseStatementAst(sql);")
            subprocess.run(["mysqlsh", "--no-wizard", "--js", "-f", str(path)], check=True)


if __name__ == "__main__":
    unittest.main()
