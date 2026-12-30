"""Compile the native stock, SQL projections and writer on a recording connection."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
RP = ROOT / "src/server/game/RolePlay"
DB = ROOT / "src/server/database/Database/Implementation"
UTF8 = ROOT / "dep/utf8cpp"

HARNESS = r"""
#include "RoleplayNativeDecorStorage.h"
#include "NativeDecorCatalog.h"
#include <cassert>
#include <format>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>
struct Field {
    uint64 value = 0;
    bool empty = true;
    std::string text;
    bool IsNull() const { return empty; }
    uint64 GetUInt64() const { return value; }
    uint32 GetUInt32() const { return uint32(value); }
    uint8 GetUInt8() const { return uint8(value); }
    std::string GetString() const { return text; }
    void set(uint64 number) { value = number; empty = false; }
};
struct ResultSet {
    Field row[3];
    Field* Fetch() { return row; }
    bool NextRow() { return true; }
};
struct MySQLConnection {
    unsigned reads = 0;
    std::string_view mode;
    std::string status;
    ResultSet* Query(char const* sql) {
        ++reads; status = sql;
        NativeDecorCatalog::Prepare(*this,true); // reconnect during metadata read
        if (mode == "broken") return nullptr;
        auto rows = new ResultSet;
        rows->row[0].set(mode == "absent" || mode == "required" ? 0 : 2);
        rows->row[1].set(mode == "partial" ? 17 : 18);
        rows->row[2].set(2);
        return rows;
    }
};
struct PreparedResultSet {
    uint32 fields = 8;
    uint64 rows = 1;
    uint32 GetFieldCount() const { return fields; }
    uint64 GetRowCount() const { return rows; }
};
struct Recorder {
    std::string sql;
    bool pinned = false;
    void RequireSession() { pinned = true; }
    template<typename... Args> void PAppend(std::format_string<Args...> sqlTemplate, Args&&... args) {
        sql += std::format(sqlTemplate,std::forward<Args>(args)...) + ";\n";
    }
};
struct Config {
    bool flag = true;
    bool GetBoolDefault(std::string_view name, bool fallback, bool) {
        assert(name == "Roleplay.ServerCollection.NativeDyes" && !fallback);
        return flag;
    }
} config;
Config* sConfigMgr = &config;
#define TC_LOG_ERROR(...) ((void)0)
#include "NativeDecorCatalog.cpp"
#include "RoleplayNativeDecorStock.cpp"
#include "RoleplayNativeDecorStorage.cpp"

using namespace RpsCollection::NativeDyes;
constexpr uint32 entry = 26708;
Copy const painted{6,"A'copie",{11,0,23}}, other{5,"12345",{11,13,23}};

void variants() {
    Stock stock;
    assert(stock.Empty() && stock.Valid(entry,0,{}));
    assert(!stock.Put(0,0,painted) && !stock.Put(1000000,1,painted));
    assert(!stock.Put(entry,100000,painted) && !stock.Put(entry,1,{2,"bad",{}}));
    assert(!stock.Put(entry,1,{0,"RPS_COLLECTION",{}}));
    assert(!stock.Put(entry,1,{6,std::string(513,'a'),{}}));
    assert(!stock.Put(entry,1,{6,std::string("a\0b",3),{}}));
    assert(stock.Empty());
    assert(stock.Put(entry,7,painted) && stock.Put(entry,99999,other));
    assert(!stock.Put(entry,7,other) && stock.Get(entry).at(7) == painted);
    assert(!stock.Valid(entry,1,{}) && !stock.Valid(entry,2,{7}));
    assert(!stock.Valid(entry,100000,{1}) && !stock.Valid(entry,2,{100000}));
    assert(stock.Free(entry,3,{7}).empty());
    assert(stock.Free(entry,4,{0,2}) == std::vector<uint32>({1,3,7,99999}));
    assert(stock.Take(entry,7) == painted && !stock.Take(entry,7));
    assert(stock.Free(entry,3,{0,2,7}) == std::vector<uint32>({1,3,99999}));
    assert(stock.Take(entry,99999) == other && stock.Empty());
    assert(stock.Put(entry,4,{0,"",{}}));
    assert(stock.Free(entry,3,{0,1,3}) == std::vector<uint32>({2,4,5}));
    assert(stock.Valid(entry,99997,{0,1,3}));
}

void permutations() {
    // Every combination of occupied, painted and ordinary slots in a
    // short range. Consuming any exact GUID must leave all others intact.
    for (uint32 state = 0; state < 729; ++state) {
        Stock stock;
        std::set<uint32> placed;
        uint32 digits = state;
        for (uint32 slot = 0; slot < 6; ++slot, digits /= 3) {
            if (digits % 3 == 1) placed.insert(slot);
            if (digits % 3 == 2) assert(stock.Put(entry,slot,slot % 2 ? painted : other));
        }
        for (uint32 count = uint32(stock.Get(entry).size()); count <= 7; ++count) {
            auto const free = stock.Free(entry,count,placed);
            std::set<uint32> unique(free.begin(),free.end());
            assert(unique.size() == count);
            for (auto const& [slot, copy] : stock.Get(entry))
                assert(unique.contains(slot));
            for (uint32 selected : free) {
                assert(!placed.contains(selected));
                Stock after = stock;
                auto old = after.Take(entry,selected);
                auto taken = placed;
                taken.insert(selected);
                auto expected = unique;
                expected.erase(selected);
                auto remaining = after.Free(entry,count-1,taken);
                assert(std::set<uint32>(remaining.begin(),remaining.end()) == expected);
                assert(after.Put(entry,selected,old.value_or(Copy{})));
                assert(after.Free(entry,count,placed) == free);
            }
        }
    }
}

void decode() {
    Stock stock;
    PreparedResultSet rows;
    assert(!Load({false,136},stock,nullptr));
    assert(Load({true,3},stock,&rows));
    rows.rows = 0;
    assert(!Load({true,3},stock,&rows));
    rows.rows = 1; rows.fields = 4;
    assert(!Load({true,3},stock,&rows));
    Field data[8];
    data[4].set(0);
    assert(LoadRow(stock,data) && stock.Empty());
    data[0].set(entry); data[2].set(6); data[3].empty = false; data[3].text = painted.SourceValue;
    data[4].set(7); data[5].set(11); data[6].set(0);
    assert(!LoadRow(stock,data));
    data[7].set(23);
    data[3].text = std::string(129, 'a');
    assert(!LoadRow(stock,data));
    data[3].text = "\xC0\x80";
    assert(!LoadRow(stock,data));
    data[3].text.clear();
    for (uint32 i=0; i<128; ++i) data[3].text += "\xF0\x9F\x8F\xA0";
    assert(LoadRow(stock,data) && stock.Take(entry,7)->SourceValue == data[3].text);
    data[3].text = painted.SourceValue;
    assert(LoadRow(stock,data) && !LoadRow(stock,data));
    assert(stock.Get(entry).at(7) == painted);
    data[4].set(uint64(1) << 32);
    assert(!LoadRow(stock,data));
    assert(!stock.Valid(entry,0,{})); // orphan copy
    Recorder tx;
    Save(&tx,{true,3},stock,entry);
    assert(tx.pinned && tx.sql.find("scopeType=1 AND scopeId=3 AND houseDecorId=26708") != std::string::npos);
    assert(tx.sql.find("X'4127636F706965',11,0,23") != std::string::npos);
    assert(tx.sql.find(painted.SourceValue) == std::string::npos);
}

void emit(MySQLConnection const& connection) {
    auto output = [](std::string const& query) { std::cout << query << "\n--next\n"; };
    output(connection.status);
    output(NativeDecorCatalog::Character());
    output(NativeDecorCatalog::Property());
    output(NativeDecorCatalog::Counts());
    Stock stock;
    assert(stock.Put(entry,7,painted));
    assert(stock.Put(entry,99999,other));
    assert(stock.Put(26711,1,{0,"",{45,0,0}}));
    Recorder property, character, consume, clear;
    Save(&property,{true,136},stock);
    Save(&character,{false,136},stock);
    stock.Take(entry,7);
    Save(&consume,{true,136},stock,entry);
    Save(&clear,{true,136},{});
    output(property.sql); output(character.sql); output(consume.sql); output(clear.sql);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    MySQLConnection connection;
    auto mode = connection.mode = argv[1];
    config.flag = mode != "off" && mode != "absent" && mode != "broken" && mode != "partial";
    NativeDecorCatalog::Prepare(connection,false);
    NativeDecorCatalog::Prepare(connection,true);
    NativeDecorCatalog::Prepare(connection,false);
    assert(connection.reads == 1);
    if (mode == "absent" || mode == "required" || mode == "broken" || mode == "partial") {
        Stock stock;
        assert(!Enabled() && !Ready());
        assert(Usable() == (mode == "absent"));
        assert(Load({true,3},stock,nullptr) == (mode == "absent"));
        Recorder tx;
        Save(&tx,{true,3},stock);
        assert(tx.sql.empty() && !tx.pinned);
        return 0;
    }
    assert(Ready() && Usable() && Enabled() == (mode != "off"));
    if (mode == "emit") emit(connection);
    else if (mode == "variants") variants();
    else if (mode == "permutations") permutations();
    else decode();
}
"""


def compile_driver(folder):
    for name in ("DatabaseEnv", "Field", "MySQLConnection", "QueryResult", "Config", "Log"):
        (folder / f"{name}.h").touch()
    (folder / "Define.h").write_text(
        "#pragma once\n#include <cstdint>\n#define TC_DATABASE_API\n"
        "using uint8=std::uint8_t; using uint32=std::uint32_t; using uint64=std::uint64_t;\n")
    (folder / "DatabaseEnvFwd.h").write_text(
        "#pragma once\nstruct Recorder; struct PreparedResultSet;\n"
        "using CharacterDatabaseTransaction=Recorder*; using PreparedQueryResult=PreparedResultSet*;\n")
    (folder / "probe.cpp").write_text(HARNESS, encoding="utf-8")
    if shutil.which("cl"):
        args = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", f"/I{RP}", f"/I{DB}", f"/I{UTF8}", "probe.cpp"]
    else:
        args = ["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                "-I", DB, "-I", UTF8, "probe.cpp", "-o", "probe.exe"]
    subprocess.run(args, cwd=folder, check=True, timeout=90)
    return folder / "probe.exe"


@unittest.skipUnless(shutil.which("g++") or shutil.which("cl"), "Requires C++20 with std::format")
class NativeStock(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.driver = compile_driver(Path(temp.name))

    def test_sparse_slots_reservation_and_source_identity(self):
        subprocess.run([self.driver, "variants"], check=True)

    def test_consuming_one_of_each_arrangement_preserves_other_exact_guids(self):
        subprocess.run([self.driver, "permutations"], check=True)

    def test_empty_missing_corrupt_and_reconnect(self):
        for mode in ("absent", "required", "broken", "partial", "on"):
            with self.subTest(mode=mode):
                subprocess.run([self.driver, mode], check=True)

    def test_disabled_feature_keeps_existing_variants(self):
        subprocess.run([self.driver, "off"], check=True)


if __name__ == "__main__":
    unittest.main()
