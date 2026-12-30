"""Housing owner transfer, sibling inheritance and ambiguous COMMIT results.

Compile the real completion paths with controllable DB callbacks. The optional
InnoDB cases run on a private, disposable, shared-memory-only MySQL instance.
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest
import uuid

if __package__:
    from . import test_collection_write_mysql as fixtures
else:
    import test_collection_write_mysql as fixtures


GAME = fixtures.ROOT / "src/server/game"
MANAGER = (GAME / "Housing/HousingMgr.cpp").read_text(encoding="utf-8")
HEADER = (GAME / "Housing/HousingMgr.h").read_text(encoding="utf-8")
COMPILER = "cl.exe" if os.name == "nt" else "g++"


def block(source, first, after):
    start = source.index(first)
    return source[start:source.index(after, start)]


MOCK = r"""
#include <cassert>
#include <chrono>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#define TC_LOG_ERROR(...) (void)0
using uint8 = unsigned char;
using uint32 = unsigned;
using uint64 = unsigned long long;
constexpr uint8 INVALID_PLOT_INDEX = 255;
struct ObjectGuid {
    uint64 id{};
    bool IsEmpty() const { return id == 0; }
    uint64 GetCounter() const { return id; }
    bool operator==(ObjectGuid const&) const = default;
};
template<> struct std::hash<ObjectGuid> {
    size_t operator()(ObjectGuid const& g) const noexcept {return g.id;}
};
namespace Trinity {
    template<class... T> auto StringFormat(std::format_string<T...> fmt, T&&... args) {
        return std::format(fmt, std::forward<T>(args)...);
    }
}
struct Recorder {
    bool strict = false;
    std::string sql;
    void RequireSession(){strict=true;}
    template<class... T> void PAppend(std::format_string<T...> fmt, T&&... args){
        assert(strict); sql=std::format(fmt,std::forward<T>(args)...);
    }
};
using CharacterDatabaseTransaction = std::shared_ptr<Recorder>;
struct Field { uint64 value; uint64 GetUInt64(){return value;} };
struct Result { Field pair[2]; Field* Fetch(){return pair;} };
using QueryResult = std::shared_ptr<Result>;
struct TransactionCallback {
    std::function<void(bool)> done;
    void AfterComplete(std::function<void(bool)> f){ done=std::move(f); }
};
struct QueryCallback {
    std::function<void(QueryResult)> done;
    QueryCallback& WithCallback(std::function<void(QueryResult)> f){done=std::move(f);return *this;}
};
template<class T> struct AsyncCallbackProcessor {
    T next;
    T& AddCallback(T callback){assert(!next.done); return next=std::move(callback);}
    void ProcessReadyCallbacks(){}
    template<class V> void resolve(V result){ auto fn=std::move(next.done); next.done={};fn(result); }
};
using QueryCallbackProcessor=AsyncCallbackProcessor<QueryCallback>;
struct {
    std::string submitted, check;
    auto BeginTransaction(){return std::make_shared<Recorder>();}
    TransactionCallback AsyncCommitTransaction(CharacterDatabaseTransaction const& tx){
        assert(tx->strict); submitted=tx->sql; return {};
    }
    QueryCallback AsyncQuery(char const* sql){check=sql; return {};}
} CharacterDatabase;
int transfers=0, demolished=0;
struct Neighborhood {
    bool TransferPlot(ObjectGuid,ObjectGuid){++transfers; return true;}
    void BroadcastRoster(){}
    void RefreshMirrorDataForOnlineMembers(){}
};
struct { Neighborhood district;
    Neighborhood* GetNeighborhoodByCounter(uint64){return &district;}
} sNeighborhoodMgr;
struct HousingMgr {
    bool IsOwnerChanging(ObjectGuid const&) const;
    bool IsAccountChanging(uint32) const;
"""

MAIN = r"""
void PublishDemolition(Change const&, Neighborhood&){++demolished;}
int main() {
    HousingMgr mgr;
    for (int kind=0;kind<4;++kind){
        Change plan{{11},{kind==3 ? 0ull : 12ull},7,9,2,kind!=0,kind==1};
        for (bool shouldCommit : {false,true}){
            int replies=0;
            int const before=demolished+transfers;
            auto tx=CharacterDatabase.BeginTransaction();tx->RequireSession();
            mgr.CommitOwnerChange(plan,tx,[&](bool applied){assert(applied==shouldCommit);++replies;});
            assert(mgr.IsAccountChanging(7) && mgr.IsOwnerChanging({11}));
            assert(mgr.IsOwnerChanging({12}) == (kind!=3));
            std::cout << kind << " guard " << tx->sql << '\n';
            OwnerWrites.resolve(false);
            mgr.UpdateOwnerChanges();
            assert(CharacterDatabase.submitted=="DO (SELECT guid FROM characters WHERE guid=11 FOR UPDATE)");
            OwnerWrites.resolve(false);
            assert(!replies && mgr.IsOwnerChanging({11}) && !OwnerChecks.next.done);
            OwnerJobs.at(7).CheckAt={};
            mgr.UpdateOwnerChanges();
            OwnerWrites.resolve(true);
            OwnerChecks.resolve(QueryResult{});
            assert(!replies && mgr.IsAccountChanging(7));
            OwnerJobs.at(7).CheckAt={};
            mgr.UpdateOwnerChanges();
            OwnerWrites.resolve(true);
            auto result=std::make_shared<Result>();
            OwnerChecks.resolve(result); // contradictory read
            assert(!replies && mgr.IsOwnerChanging({11}));
            OwnerJobs.at(7).CheckAt={};
            mgr.UpdateOwnerChanges();
            OwnerWrites.resolve(true);
            std::cout << kind << " check " << CharacterDatabase.check << '\n';
            result->pair[shouldCommit ? 0 : 1].value=1;
            OwnerChecks.resolve(result);
            assert(replies==1 && !mgr.IsAccountChanging(7) && !mgr.IsOwnerChanging({11}) && !mgr.IsOwnerChanging({12}));
            assert(transfers+demolished==before+int(shouldCommit));
        }
    }
    assert(transfers==3 && demolished==1);
    auto tx=CharacterDatabase.BeginTransaction();tx->RequireSession();
    int replies=0;
    mgr.CommitOwnerChange(Change{{11},{12},7,9,2,false,false},tx,[&](bool ok){assert(ok);++replies;});
    OwnerWrites.resolve(true);
    assert(!mgr.IsAccountChanging(7) && !OwnerChecks.next.done && replies==1 && transfers==4);
}
"""


def compile_owner():
    source = MOCK + block(HEADER, "    struct OwnerChange", "    bool DeleteHouseForOwner")
    source += block(HEADER, "    void CommitOwnerChange(", "    // Name generation") + "};\n"
    source += block(MANAGER, "    using Change =", "    std::optional<bool> PropertyTable")
    source += block(MANAGER, "    std::string OwnerState(", "\n}\n\nHousingMgr::HousingMgr()")
    source += block(MANAGER, "bool HousingMgr::IsOwnerChanging(", "bool HousingMgr::CheckAccountDeletion(")
    source += block(MANAGER, "void HousingMgr::CommitOwnerChange(", "\nnamespace\n") + MAIN
    with tempfile.TemporaryDirectory() as work:
        (Path(work) / "probe.cpp").write_text(source, encoding="utf-8")
        if os.name == "nt":
            cmd = ["cl.exe", "/nologo", "/W4", "/WX", "/utf-8", "/EHsc", "/std:c++20", "probe.cpp"]
        else:
            cmd = ["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "probe.cpp", "-o", "probe"]
        subprocess.run(cmd, check=True, cwd=work)
        output = subprocess.check_output([Path(work) / ("probe.exe" if os.name == "nt" else "probe")], text=True)
    return {(int(i), kind): sql + ";" for i, kind, sql in (line.split(" ", 2) for line in output.splitlines())}


@unittest.skipUnless(shutil.which(COMPILER), "C++20 compiler required")
class OwnerCallbacks(unittest.TestCase):
    def test_pending_until_acknowledged_or_verified(self):
        self.assertEqual(len(compile_owner()), 8)


def literals(body, prefix):
    return ["".join(re.findall(r'"([^"]*)"', s)) for s in
            re.findall(r'"' + re.escape(prefix) + r'[^"]*"(?:\s*"[^"]*")*', body)]


@unittest.skipUnless(shutil.which(COMPILER), "C++20 compiler required")
class OwnerCommit(fixtures.IsolatedMySQL):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        cls.statements = compile_owner()

    def setUp(self):
        name = "test_" + uuid.uuid4().hex
        self.use = ""
        self.sql("CREATE DATABASE " + name + ";")
        self.use = "USE " + name + ";\n"
        self.sql("""
          CREATE TABLE characters(guid BIGINT UNSIGNED PRIMARY KEY,account INT UNSIGNED,race TINYINT UNSIGNED,
              deleteDate INT,deleteInfos_Account INT,deleteInfos_Name VARCHAR(16),logout_time INT) ENGINE=InnoDB;
          CREATE TABLE character_housing(guid BIGINT UNSIGNED PRIMARY KEY,neighborhoodGuid BIGINT UNSIGNED,
              plotIndex TINYINT UNSIGNED) ENGINE=InnoDB;
          CREATE TABLE neighborhood_members(neighborhoodGuid BIGINT UNSIGNED,playerGuid BIGINT UNSIGNED,
              plotIndex TINYINT UNSIGNED,PRIMARY KEY(neighborhoodGuid,playerGuid)) ENGINE=InnoDB;
          CREATE TABLE rps_property(propertyId BIGINT PRIMARY KEY,ownerGuid BIGINT UNSIGNED) ENGINE=InnoDB;
          INSERT INTO characters VALUES(11,7,1,NULL,NULL,NULL,12),(12,7,1,NULL,NULL,NULL,15);
          INSERT INTO character_housing VALUES(11,9,2);
          INSERT INTO neighborhood_members VALUES(9,11,2);
        """)
        guards = literals(block(MANAGER, "bool HousingMgr::PrepareOwnerChange(", "void HousingMgr::CommitOwnerChange("),
                          "DO (SELECT guard.n")
        self.lock = guards[0].format(11, 7, 9, 2) + ";"
        self.property_free = guards[1].format(11) + ";"
        self.heir = guards[2].format(12, 7) + ";"
        self.move = "UPDATE character_housing SET guid=12; UPDATE neighborhood_members SET playerGuid=12;"

    def test_binding_and_sentinel_including_empty_account(self):
        prop = literals(MANAGER, "EXISTS (SELECT 1 FROM rps_property p")[0]
        account = literals(MANAGER, "SELECT CAST(COALESCE(c.guid,0)")[0]
        chars = literals(MANAGER, "SELECT c.guid,c.race,c.account")[0]
        self.assertEqual(self.sql(account.format(prop, 2) + ";"), "0\t0")
        self.assertCountEqual(self.sql(account.format(prop, 7) + ";").splitlines(), ["11\t1", "12\t0"])
        self.assertEqual(self.sql(chars.format("0", 11, 7, 11, 11) + ";").splitlines()[0], "11\t1\t7\t9\t2\t0")
        self.sql("INSERT INTO rps_property VALUES(8,12);")
        self.assertEqual(self.sql(chars.format(prop, 12, 7, 12, 12) + ";"), "12\t1\t7\tNULL\tNULL\t1")

    def test_move_unlink_remove_and_last_owner(self):
        for kind, change in enumerate([self.move,
                self.move + "UPDATE characters SET account=0,deleteInfos_Account=7,deleteDate=10 WHERE guid=11;",
                self.move + "DELETE FROM characters WHERE guid=11;",
                "DELETE FROM neighborhood_members; DELETE FROM character_housing; DELETE FROM characters WHERE guid=11;"]):
            check = self.statements[kind, "check"]
            sql = "START TRANSACTION;" + self.lock + self.property_free + self.heir + change
            self.assertEqual(self.sql(check + sql + self.statements[kind, "guard"] + check + "ROLLBACK;" + check),
                             "0\t1\n1\t0\n0\t1")

    def test_reject_stale_owner_or_heir_and_incomplete_move(self):
        for stale, guard in [
                ("UPDATE characters SET account=8 WHERE guid=11;", self.lock),
                ("INSERT INTO rps_property VALUES(33,11);", self.property_free),
                ("UPDATE characters SET deleteDate=1 WHERE guid=12;", self.heir),
                ("UPDATE character_housing SET guid=12;", self.statements[0, "guard"])]:
            proc = subprocess.run(self.client, input=self.use + "START TRANSACTION;" + stale + guard + "COMMIT;\n", **self.options)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("ERROR 1242", proc.stderr)
            self.assertEqual(self.sql(self.statements[0, "check"]), "0\t1")


if __name__ == "__main__":
    unittest.main()
