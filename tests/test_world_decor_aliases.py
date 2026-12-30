"""Compile the real plot map initializer and record every client-only hotfix."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


GAME = Path(__file__).resolve().parents[1] / "src/server/game"
RP = GAME / "RolePlay"
COMPILER = shutil.which("g++") or shutil.which("cl.exe") or shutil.which("clang++")

PROBE = r"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#define TC_GAME_API
#define TC_LOG_ERROR(...) ((void)0)
#define TC_LOG_WARN(...) ((void)0)
#define TC_LOG_INFO(...) ((void)0)
using uint8 = std::uint8_t;
using int8 = std::int8_t;
using uint32 = std::uint32_t;
using uint64 = std::uint64_t;
using int32 = std::int32_t;
struct LocalizedString { char const* text; };
struct DBCPosition3D { float coords[3]; };
#pragma pack(push,1)
#include "records.inc"
#pragma pack(pop)
constexpr uint32 MAX_HOUSING_DYE_SLOTS = 3;
constexpr int32 HOUSE_DECOR_FLAG_LICENSED = 0x400;
constexpr uint8 HOUSING_DECOR_TYPE_FLOOR = 1, HOUSING_DECOR_TYPE_FLOORING = 4;
constexpr uint8 HOUSING_DECOR_MODEL_TYPE_M2 = 1, HOUSING_DECOR_MODEL_TYPE_WMO = 2;
bool IsStarterDoorDecor(uint32 id) { return id == 9144 || id == 10952; }
bool enableHomeCatalog = true;
namespace RpsCollection { bool HousingCatalogEnabled() { return enableHomeCatalog; } }
struct Config { bool GetBoolDefault(char const*, bool, bool) { return true; } } config;
auto* sConfigMgr = &config;
constexpr int32 MAP_HOUSE_NEIGHBORHOOD = 8;
struct MapEntry {
    uint32 ID = 0;
    int32 WdtFileDataID = 5, InstanceType = 0, Flags[3]{};
    char const* Directory = "Azeroth";
    bool IsWorldMap() const { return true; }
    bool IsGarrison() const { return false; }
};
struct NeighborhoodMapEntry { uint32 ID; int32 MapID; };
struct NeighborhoodPlotEntry { uint32 ID, PlotIndex, NeighborhoodMapID; };
enum class DB2RecordLoadResult { Loaded };
struct DB2RecordUpdate { uint32 Id; DB2RecordLoadResult Result; std::unique_ptr<char[]> Data; };
class DB2StorageBase {
public:
    uint32 _tableHash = 0, _layoutHash = 100, _fieldCount = 5;
    virtual ~DB2StorageBase() = default;
    virtual bool HasRecord(uint32) const = 0;
    uint32 GetTableHash() const { return _tableHash; }
    uint32 GetLayoutHash() const { return _layoutHash; }
    uint32 GetFieldCount() const { return _fieldCount; }
    uint32 GetLoadInfo() const { return 0; }
    std::string GetFileName() const { return "fixture.db2"; }
};
template<class T> struct DB2Storage : DB2StorageBase {
    explicit DB2Storage(uint32 hash) { _tableHash = hash; }
    DB2Storage(char const*, uint32) {}
    std::map<uint32,T> owned;
    std::vector<T const*> rows;
    auto begin() const { return rows.begin(); }
    auto end() const { return rows.end(); }
    bool HasRecord(uint32 id) const override { return owned.contains(id); }
    T const* LookupEntry(uint32 id) const { return HasRecord(id) ? &owned.at(id) : nullptr; }
    void add(T row) {
        auto [it,ok] = owned.emplace(uint32(row.ID), row);
        assert(ok);
        rows.push_back(&it->second);
    }
    void CommitRecord(DB2RecordUpdate update) {
        T copy;
        std::memcpy(&copy, update.Data.get(), sizeof(T));
        assert(copy.ID == update.Id);
        add(copy);
    }
    void clear() { rows.clear(); owned.clear(); }
};
DB2Storage<MapEntry> sMapStore(1);
DB2Storage<NeighborhoodMapEntry> sNeighborhoodMapStore(2);
DB2Storage<NeighborhoodPlotEntry> sNeighborhoodPlotStore(3);
DB2Storage<HouseDecorEntry> sHouseDecorStore(4);
DB2Storage<DecorDyeSlotEntry> sDecorDyeSlotStore(5);
struct HouseDecorData { std::string Name = "Board"; };
struct HousingMgr {
    HouseDecorData board;
    HouseDecorData const* GetHouseDecorData(uint32) { return &board; }
} sHousingMgr;
struct DB2Manager {
    struct HotfixRecord {
        enum class Status { Valid, RecordRemoved, NotPublic, Invalid };
        uint32 TableHash;
        int32 RecordID;
        Status HotfixStatus;
        uint32 AvailableLocalesMask;
    };
    struct Push { std::vector<HotfixRecord> Records; };
    std::map<int32,Push> pushes;
    auto const& GetHotfixData() const { return pushes; }
} sDB2Manager;
std::set<std::pair<uint32,uint32>> pushes;
bool modelsReady = false;
struct DB2HotfixGeneratorBase {
    static void AddClientHotfix(uint32 hash,uint32 id) {
        if (hash == 5) assert(modelsReady);
        assert(pushes.emplace(hash,id).second);
    }
};
namespace RpsWorldDecor::Models {
    void Initialize(std::set<std::pair<uint32,uint32>> const&, std::set<int32> const&) { modelsReady = true; }
    uint32 ClientId(uint32) { return 0; }
    uint32 OriginalId(uint32) { return 0; }
    DB2StorageBase const* Storage(uint32,uint32) { return nullptr; }
}
#include "RoleplayWorldPlotMap.cpp"

using namespace RpsWorldDecor::Plot;
HouseDecorEntry board(uint32 id, int32 order, int32 flags = 387) {
    HouseDecorEntry row{};
    row.ID = id; row.Flags = flags; row.Type = 1; row.ModelType = 1;
    row.OrderIndex = order; row.ItemID = 274907; row.ModelFileDataID = 7789440;
    row.FirstAcquisitionBonus = 3; row.StartingQuantity = 4;
    return row;
}
template<class T> T const* projected(uint32 hash,uint32 id) {
    auto* store = ClientStorage(hash,id);
    if (!store) return nullptr;
    assert(store->GetLayoutHash() == 100 && store->GetFieldCount() == 5);
    return static_cast<DB2Storage<T> const*>(store)->LookupEntry(id);
}
int main(int argc, char** argv) {
    assert(argc == 2);
    std::string test = argv[1];
    using Status = DB2Manager::HotfixRecord::Status;
    auto& fixes = sDB2Manager.pushes[8].Records;
    sMapStore.add(MapEntry{});
    enableHomeCatalog = test != "world";
    if (test == "pre-order") sHouseDecorStore.add(board(30500,11638,3));
    if (test == "pre-parent") sDecorDyeSlotStore.add({999,1,56638,2,1});
    if (test == "pre-id") sDecorDyeSlotStore.add({35853,1,20000,0,1});
    ReserveDecorKeys(sHouseDecorStore);
    ReserveDecorKeys(sDecorDyeSlotStore);
    sHouseDecorStore.clear();
    sDecorDyeSlotStore.clear();
    auto original = board(23870,3446);
    sHouseDecorStore.add(original);
    sHouseDecorStore.add(board(26711,3783,3));
    sHouseDecorStore.add(board(101,1,129)); // exterior only
    sHouseDecorStore.add(board(102,2,163)); // proxy
    sHouseDecorStore.add(board(9144,3));
    auto chest = board(103,4);
    chest.GameObjectID = 123;
    sHouseDecorStore.add(chest);
    sDecorDyeSlotStore.add({3084,2,23870,0,0});
    sDecorDyeSlotStore.add({3085,test == "category" ? 2 : 1,23870,
        test == "order" ? 0 : 1, test == "channel" ? 0 : test == "invalid" ? 3 : 2});
    sDecorDyeSlotStore.add({99,2,26711,0,0});
    if (test == "native") sDecorDyeSlotStore.add({35853,1,26711,1,1});
    if (test == "hotfix") fixes.push_back({5,35853,Status::Valid,1});
    if (test == "removed") fixes.push_back({5,35853,Status::RecordRemoved,0});
    if (test == "hidden") fixes.push_back({5,35852,Status::NotPublic,0});
    if (test == "source") fixes.push_back({5,3085,Status::Invalid,0});
    if (test == "decor") fixes.push_back({4,56638,Status::RecordRemoved,0});
    if (test == "wide") sDecorDyeSlotStore.add({65536,1,23870,2,1});
    if (test == "parent") sDecorDyeSlotStore.add({6,3,56638,0,0});
    ReserveDecorKeys(sHouseDecorStore);
    ReserveDecorKeys(sDecorDyeSlotStore);
    assert(!ClientStorage(5,35852) && HomeDecor(23870) == 23870);
    assert(InitializeMaps() && InitializeMaps());
    assert(!IsHomeAlias(23870) && HomeDecor(26711) == 26711 && !ClientStorage(4,26711));
    for (uint32 id : {101u,102u,103u,9144u})
        assert(HomeDecor(id) == id && !IsHomeAlias(ClientDecor(id)));
    assert(!sHouseDecorStore.HasRecord(56638) && !sDecorDyeSlotStore.HasRecord(35852));
    assert(!ClientStorage(5,3084) && !ClientStorage(5,32867) && !ClientStorage(4,35852));
    assert(sHouseDecorStore.LookupEntry(23870)->Flags == 387);
    assert(sDecorDyeSlotStore.LookupEntry(3085)->HouseDecorID == 23870);
    bool const blocked = test == "pre-order" || test == "pre-parent" || test == "parent" || test == "decor";
    if (blocked) {
        assert(!ClientStorage(4,56638) && !IsHomeAlias(56638) && ClientDecor(23870) == 23870);
    } else {
        auto copy = projected<HouseDecorEntry>(4,56638);
        assert(copy && copy->OrderIndex == 11638 && copy->ItemID == 0 && copy->StartingQuantity == 0);
        assert(!copy->FirstAcquisitionBonus && !copy->GameObjectID && copy->ModelFileDataID == original.ModelFileDataID);
        assert(copy->Flags == (enableHomeCatalog ? 0x403 : 0x401));
        assert(IsHomeAlias(56638) == enableHomeCatalog && HomeDecor(23870) == (enableHomeCatalog ? 56638u : 23870u));
        assert(ClientDecor(23870) == 56638 && OriginalDecor(56638) == 23870);
    }
    bool const valid = test == "sparse" || test == "world" || test == "category";
    for (uint32 id : {35852u,35853u}) {
        auto slot = projected<DecorDyeSlotEntry>(5,id);
        assert(bool(slot) == valid && pushes.contains({5,id}) == valid);
        if (!valid) continue;
        auto expected = *sDecorDyeSlotStore.LookupEntry(id-32768);
        expected.HouseDecorID = 56638;
        expected.ID = id;
        static_assert(sizeof(expected) == 20);
        assert(!std::memcmp(&expected,slot,sizeof(expected)));
    }
}
"""


@unittest.skipUnless(COMPILER, "Requires a C++20 compiler")
class DecorAliasTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        for stub in ("Config", "DB2Stores", "DB2Structure", "Define", "HousingDefines",
                     "HousingMgr", "Log", "DB2HotfixGenerator"):
            (tmp / (stub + ".h")).touch()
        db2 = (GAME / "DataStores/DB2Structure.h").read_text(encoding="utf-8")
        with (tmp / "records.inc").open("w", encoding="utf-8") as records:
            for name in ("HouseDecorEntry", "DecorDyeSlotEntry"):
                begin = db2.index("struct " + name + "\n")
                records.write(db2[begin:db2.index("\n};", begin) + 3] + "\n")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        cls.exe = tmp / "probe.exe"
        if Path(COMPILER).name.lower() == "cl.exe":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/W4", "/WX", f"/I{tmp}", f"/I{RP}", "/Fe:probe.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{tmp}", f"-I{RP}", "-o", "probe.exe"]
        subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)

    def cases(self, *modes):
        for mode in modes:
            with self.subTest(mode=mode):
                subprocess.run([self.exe, mode], cwd=self.exe.parent, check=True, timeout=10)

    def test_sparse_slots_copied_for_both_scenes_without_touching_originals(self):
        self.cases("sparse", "world", "category")

    def test_conflicting_order_channel_or_slot_blocks_the_entire_group(self):
        self.cases("channel", "order", "invalid", "wide", "native")

    def test_every_push_reserves_its_keys_including_unavailable_locales_and_deletes(self):
        self.cases("hotfix", "removed", "hidden", "source", "decor")

    def test_preload_reserves_replaced_order_slot_and_orphan_parent(self):
        self.cases("parent", "pre-parent", "pre-id", "pre-order")


if __name__ == "__main__":
    unittest.main()
