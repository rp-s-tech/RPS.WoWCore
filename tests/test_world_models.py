"""Exercise the real model registry and hotfix batches without a running world or DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


GAME = Path(__file__).resolve().parents[1] / "src/server/game"
RP = GAME / "RolePlay"


def structure(header, name):
    source = (GAME / header).read_text(encoding="utf-8")
    start = source.index(f"struct {name}\n{{")
    return source[start:source.index("\n};", start) + 3]


CONTEXT = r"""
#include "RoleplayWorldModels.h"
#include "RoleplayCollectionMode.h"
#include <array>
#include <cassert>
#include <map>
#include <string>

#define TC_LOG_ERROR(...) ((void)0)
#define TC_LOG_INFO(...) ((void)0)
constexpr uint32 Hash = 0x137145D0, SMSG_HOTFIX_MESSAGE = 0x490002;
constexpr int32 HOUSE_DECOR_FLAG_LICENSED = 0x400;
constexpr uint8 HOUSING_DECOR_TYPE_FLOOR = 1, HOUSING_DECOR_MODEL_TYPE_M2 = 1, HOUSING_DECOR_MODEL_TYPE_WMO = 2;
constexpr uint8 HOUSING_DECOR_TYPE_FLOORING = 4;
struct LocalizedString { std::array<char const*, 12> Str; };
struct DBCPosition3D { float X, Y, Z; };
#pragma pack(push,1)
@ENTRY@
#pragma pack(pop)
@VISUAL@

namespace RpsCollection {
    bool Active = true, Library = true;
    bool Enabled() { return Active; }
    bool LibraryEnabled() { return Library; }
}
struct Config {
    bool offer = true;
    std::string paths = "models.csv";
    bool GetBoolDefault(std::string_view key, bool fallback, bool) {
        assert(key == "Roleplay.ServerCollection.StaffModels" && !fallback);
        return offer;
    }
    std::string GetStringDefault(std::string_view key, std::string_view, bool) {
        assert(key == "Roleplay.ServerCollection.StaffModelPaths");
        return paths;
    }
} config;
auto* sConfigMgr = &config;
struct Objects {
    struct Object { uint32 displayId; std::string name; };
    std::map<uint32,Object> rows;
    auto const& GetGameObjectTemplates() const { return rows; }
} objects;
auto* sObjectMgr = &objects;
struct Displays {
    struct Display { uint32 ID; int32 FileDataID; };
    std::map<uint32,Display> rows;
    Display const* LookupEntry(uint32 id) const { return rows.contains(id) ? &rows.at(id) : nullptr; }
} sGameObjectDisplayInfoStore;
void add(uint32 go, uint32 display, int32 file, std::string name = "") {
    objects.rows[go] = {display, name};
    sGameObjectDisplayInfoStore.rows[display] = {display, file};
}
struct Housing {
    HouseDecorData native;
    std::map<uint32, HouseDecorData> decor;
    HouseDecorData const* GetHouseDecorData(uint32 id) const {
        if (id == 10) return &native;
        return decor.contains(id) ? &decor.at(id) : nullptr;
    }
} sHousingMgr;

struct DB2Manager {
    struct HotfixRecord {
        enum class Status { Valid = 1, Invalid = 3 };
        Status HotfixStatus = Status::Invalid;
        uint32 TableHash = 0;
        int32 RecordID = 0;
        struct { int32 PushID; uint32 UniqueID; } ID{};
    };
    std::set<int32> pushes;
    auto const& GetHotfixData() const { return pushes; }
} sDB2Manager;
struct DB2StorageBase {
    uint32 _tableHash = Hash, _layoutHash = 0x6A051268, _fieldCount = 17, _indexTableSize = 0, _minId = 0;
    char** _indexTable = nullptr;
    std::set<uint32> native;
    static inline int snapshots = 0;
    ~DB2StorageBase() { delete[] _indexTable; }
    std::string GetFileName() const { return "HouseDecor.db2"; }
    int GetLoadInfo() const { return 1; }
    uint32 GetTableHash() const { return _tableHash; }
    uint32 GetLayoutHash() const { return _layoutHash; }
    uint32 GetFieldCount() const { return _fieldCount; }
    void CommitSnapshot() { assert(_indexTable && _indexTableSize && _minId); ++snapshots; }
    bool HasRecord(uint32 id) const { return native.contains(id) || (id < _indexTableSize && _indexTable[id]); }
    HouseDecorEntry const& row(uint32 id) const {
        assert(HasRecord(id) && _indexTable);
        return *reinterpret_cast<HouseDecorEntry const*>(_indexTable[id]);
    }
    // HouseDecor has an inline ID and only one string, followed by 63 fixed bytes.
    void WriteRecord(uint32 id, int locale, std::string& bytes) const {
        assert(locale == 8);
        auto const& r = row(id);
        static_assert(sizeof(r) == sizeof(LocalizedString) + 63);
        bytes += r.Name.Str.at(locale);
        bytes += '\0';
        bytes.append(reinterpret_cast<char const*>(&r) + sizeof(LocalizedString), 63);
    }
};
template<class T> struct DB2Storage : DB2StorageBase {
    DB2Storage(char const*, int) {}
    std::vector<T const*> entries;
    auto begin() const { return entries.begin(); }
    auto end() const { return entries.end(); }
};
DB2Storage<HouseDecorEntry> sHouseDecorStore("HouseDecor.db2", 1);

// Capture the record descriptors and payload before the socket serialization.
struct WorldPacket {
    struct Hotfix { DB2Manager::HotfixRecord Record; uint32 Size = 0; };
    std::vector<Hotfix> Hotfixes;
    std::string HotfixContent;
    uint32 opcode = 0x490003;
    void SetOpcode(uint32 op) { opcode = op; }
};
namespace WorldPackets::Hotfix {
    struct HotfixConnect : WorldPacket { WorldPacket const* Write() { return this; } };
}
class WorldSession {
public:
    std::vector<WorldPacket> packets;
    int GetSessionDbcLocale() const { return 8; }
    void SendPacket(WorldPacket const* packet, bool forced = false) {
        assert(forced && packet->opcode == SMSG_HOTFIX_MESSAGE && !packet->Hotfixes.empty());
        packets.push_back(*packet);
    }
};
#include "RoleplayWorldModels.cpp"
"""

TEST = r"""
using namespace RpsWorldDecor::Models;
constexpr uint32 Base = 65536;
constexpr int32 Push = 0x30000000;
static_assert(Limit == 1024 && FileBase == 0x40000000);
static_assert(!IsReserved(FileBase - 1) && IsReserved(FileBase) && !IsReserved(2 * FileBase));

void checkModel(uint32 file, uint32 alias, std::string const& path, uint8 type, int32 thumbnail = 0) {
    uint32 key = FileBase + file;
    assert(IsModel(key) && ClientId(key) == alias && OriginalId(alias) == key);
    auto* data = Lookup(key);
    auto* store = Storage(Hash, alias);
    assert(data && store && store != &sHouseDecorStore && !Storage(Hash + 1, alias) && !Storage(Hash, key));
    auto const& row = store->row(alias);
    assert(row.ID == alias && data->ID == key && data->Name == path);
    for (auto name : row.Name.Str)
        assert(name && name == path);
    auto check = [&](auto const& r) {
        assert(r.OrderIndex == int32(alias) && r.ModelFileDataID == int32(file) && r.ModelType == type);
        assert(r.Type == HOUSING_DECOR_TYPE_FLOOR && r.Flags == (1 | HOUSE_DECOR_FLAG_LICENSED));
        assert(r.InitialScale == 1 && r.WeightCost == 1 && r.Size == 2);
        assert(r.ThumbnailFileDataID == thumbnail);
        assert(!r.StartingQuantity && !r.GameObjectID && !r.ItemID && !r.FirstAcquisitionBonus);
    };
    check(*data);
    check(row);
}

void thumbnails() {
    std::map<uint32, HouseDecorEntry> records;
    auto source = [&](int32 file, int32 thumbnail, uint8 type = 2, int32 flags = 3, char const* name = "Pillar") {
        uint32 id = 1000 + records.size();
        auto& row = records[id];
        row.ID = id;
        row.ModelType = type;
        row.ModelFileDataID = file;
        row.ThumbnailFileDataID = thumbnail;
        row.Flags = flags;
        row.Type = HOUSING_DECOR_TYPE_FLOOR;
        row.GameObjectID = 30;
        row.ItemID = 70;
        row.Name.Str.fill(name);
        sHousingMgr.decor[id].Name = name;
        sHouseDecorStore.entries.push_back(&row);
        sHouseDecorStore.native.insert(id);
    };
    add(1, 40, 100);
    add(2, 41, 200);
    add(9000001, 42, 301, "world/conflict.wmo");
    add(9000002, 43, 302, "world/test.wmo");
    add(9000003, 44, 303, "world/wrong-type.wmo");
    source(100, 7135488);
    source(100, 7135488);
    source(100, 0);
    source(100, -1);
    source(100, 8000, 1);
    source(100, 8001, 2, 3 | 0x40);
    source(100, 8002, 2, 3, "[DNT] Pillar");
    source(200, 8003, 1); // Keep the native 3D preview for M2.
    source(200, 8004);
    source(301, 8100);
    source(301, 8200);
    source(301, 8100); // A later duplicate cannot restore an ambiguous thumbnail.
    source(302, 8300, 2, 3, "Test Decor");
    source(303, 8400, 1);
    Initialize({}, {});
    checkModel(100, Base + 40, "world/zebra.wmo", 2, 7135488);
    checkModel(200, Base + 41, "world/apple.m2", 1);
    checkModel(301, Base + 42, "world/conflict.wmo", 2);
    checkModel(302, Base + 43, "world/test.wmo", 2);
    checkModel(303, Base + 44, "world/wrong-type.wmo", 2);
}

void catalog() {
    add(1, 150, 100); // Same FDID with two displays. Use the smallest ID.
    add(9000000, 40, 100, "world/fallback.m2");
    add(2, 199999, 200);
    add(9000001, 9500000, 300, "world/bridge.m2");
    add(9379999, 9599999, 301, "world/bridge.wmo");
    add(9380000, 25, 302, "world/outside.m2");
    add(9000002, 200000, 303, "world/outside.m2");
    add(9000003, 9600000, 304, "world/outside.m2");
    add(9000004, 30, 305, "world/bad|name.wmo");
    add(9000005, 31, -1, "world/negative.m2");
    add(9000006, 32, FileBase, "world/overflow.m2");
    add(9000007, 33, 306, "world/texture.blp");
    objects.rows[3] = {999, "missing display"};
    sGameObjectDisplayInfoStore.rows[34] = {34, 400}; // In list, no template.
    Initialize({}, {});
    assert(Enabled() && DB2StorageBase::snapshots == 1);
    assert(Lookup(10) == &sHousingMgr.native && !ClientId(10) && !OriginalId(10));
    checkModel(100, Base + 40, "world/zebra.wmo", 2);
    checkModel(200, Base + 199999, "world/apple.m2", 1);
    checkModel(300, Base + 200000, "world/bridge.m2", 1);
    checkModel(301, Base + 299999, "world/bridge.wmo", 2);
    assert(!OriginalId(Base + 150) && !IsModel(FileBase + 400));
    auto found = Search("world");
    assert(found.Total == 4 && (found.Entries == std::vector<uint32>{
        FileBase + 200, FileBase + 300, FileBase + 301, FileBase + 100}));
    assert(Search("bridge").Total == 2 && Search("dge").Total == 2);
    assert(!Search("br").Total && !Search("").Total && !Search("fallback").Total);
    Initialize({}, {});
    assert(DB2StorageBase::snapshots == 1 && sDB2Manager.pushes.empty());
}

void collisions() {
    for (uint32 i = 1; i <= 7; ++i)
        add(9000000 + i, i, 500 + i, "world/test.m2");
    sHouseDecorStore.native = { Base + 1, FileBase + 502 };
    sDB2Manager.pushes.insert(Push + Base + 3);
    Initialize({{Hash, Base + 4}, {Hash, FileBase + 505}, {Hash + 1, Base + 7}}, {Base + 6});
    for (uint32 i = 1; i <= 6; ++i) {
        uint32 key = FileBase + 500 + i;
        assert(!Lookup(key) && !ClientId(key) && !OriginalId(Base + i) && !Storage(Hash, Base + i));
    }
    assert(Search("world").Total == 1);
    checkModel(507, Base + 7, "world/test.m2", 1);
}

void batches() {
    for (uint32 i = 1; i <= 1033; ++i)
        add(9000000 + i, i, 1000 + i, "objects/" + std::to_string(i) + ".m2");
    Initialize({}, {});
    auto found = Search("objects");
    assert(found.Total == 1033 && found.Entries.size() == 1024);
    assert(DB2StorageBase::snapshots == 1 && sDB2Manager.pushes.empty());
    WorldSession session;
    std::array<uint32, 3> unknown{10, 0, FileBase + 1};
    Send(session, unknown);
    assert(session.packets.empty());
    Send(session, found.Entries);
    assert(session.packets.size() == 8);
    size_t i = 0;
    std::set<uint32> keys;
    for (auto const& packet : session.packets) {
        assert(packet.Hotfixes.size() == 128);
        size_t offset = 0;
        for (auto const& hotfix : packet.Hotfixes) {
            uint32 key = found.Entries.at(i++), alias = ClientId(key);
            assert(keys.insert(key).second);
            auto const& r = hotfix.Record;
            assert(r.TableHash == Hash && r.RecordID == int32(alias));
            assert(r.ID.PushID == Push + int32(alias) && r.HotfixStatus == DB2Manager::HotfixRecord::Status::Valid);
            auto const& name = Lookup(key)->Name;
            assert(hotfix.Size == name.size() + 64 && packet.HotfixContent.substr(offset, name.size() + 1) == name + '\0');
            auto row = std::string_view(packet.HotfixContent).substr(offset, hotfix.Size);
            boost::crc_32_type crc;
            crc.process_bytes(row.data(), row.size());
            assert(r.ID.UniqueID == crc.checksum());
            offset += hotfix.Size;
        }
        assert(packet.HotfixContent.size() == offset);
    }
    session.packets.clear();
    Send(session, std::span(found.Entries).first(129));
    assert(session.packets.size() == 2 && session.packets[0].Hotfixes.size() == 128 && session.packets[1].Hotfixes.size() == 1);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string mode = argv[1];
    if (mode == "catalog") catalog();
    else if (mode == "thumbnails") thumbnails();
    else if (mode == "collisions") collisions();
    else if (mode == "batches") batches();
    else if (mode == "fallback") {
        config.paths = "bad.csv";
        add(1, 40, 100);
        add(9000000, 41, 101, "world/local.m2");
        add(9000001, 42, 102, std::string(101, 'a') + ".m2");
        Initialize({}, {});
        assert(Enabled() && !Lookup(FileBase + 100) && Search("world").Total == 1);
        assert(Search(std::string(100, 'a')).Total == 1 && !Search(std::string(101, 'a')).Total);
        checkModel(101, Base + 41, "world/local.m2", 1);
    } else {
        RpsCollection::Active = mode != "disabled";
        RpsCollection::Library = mode != "library-off";
        config.offer = mode != "staff-off";
        add(1, 40, 100);
        Initialize({}, {});
        assert(!Enabled() && Search("world").Entries.empty() && !Search("world").Total);
        if (RpsCollection::Active) // Existing placements remain readable after retiring new offers.
            checkModel(100, Base + 40, "world/zebra.wmo", 2);
        else
            assert(!IsModel(FileBase + 100) && !Storage(Hash, Base + 40) && !DB2StorageBase::snapshots);
    }
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class WorldModelsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Config", "DB2Stores", "GameObjectData", "HotfixPackets", "HousingDefines",
                     "HousingMgr", "Log", "ObjectMgr", "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using int8=std::int8_t;\nusing uint32=std::uint32_t;\nusing int32=std::int32_t;\n")
        (tmp / "models.csv").write_bytes(b"100;world/zebra.wmo\r\n200;world/apple.m2\r\n400;world/no-go.m2\r\n")
        (tmp / "bad.csv").write_bytes(b"100;world/zebra.wmo\n100;world/duplicate.m2\n")
        context = CONTEXT.replace("@ENTRY@", structure("DataStores/DB2Structure.h", "HouseDecorEntry"))
        context = context.replace("@VISUAL@", structure("Housing/HousingMgr.h", "HouseDecorData"))
        shutil.copyfile(RP / "RoleplayWorldModels.cpp", tmp / "RoleplayWorldModels.cpp")
        (tmp / "test.cpp").write_text(context + TEST, encoding="utf-8")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "test.cpp", "-o", "test"], cwd=tmp, check=True)

    def scenario(self, mode):
        subprocess.run([self.tmp / "test", mode], cwd=self.tmp, check=True)

    def test_file_identity_aliases_paths_and_filters(self):
        self.scenario("catalog")

    def test_only_unambiguous_retail_wmo_thumbnails(self):
        self.scenario("thumbnails")

    def test_native_reserved_order_and_push_collisions(self):
        self.scenario("collisions")

    def test_search_limit_and_targeted_hotfix_batches(self):
        self.scenario("batches")

    def test_corrupt_index_uses_only_valid_go_paths(self):
        self.scenario("fallback")

    def test_disabled_modes_and_existing_placements(self):
        for mode in ("disabled", "library-off", "staff-off"):
            with self.subTest(mode=mode):
                self.scenario(mode)


if __name__ == "__main__":
    unittest.main()
