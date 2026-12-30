"""Exercise the Staff resolver with local DB2, template and script fixtures."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROLEPLAY = Path(__file__).resolve().parents[1] / "src/server/game/RolePlay"

PROBE = r"""
#include <cassert>
#include <cstdint>
#include <map>
#define TC_GAME_API
using uint8 = std::uint8_t;
using uint32 = std::uint32_t;
using int32 = std::int32_t;
constexpr uint8 GAMEOBJECT_TYPE_GENERIC = 5, GAMEOBJECT_TYPE_PHASEABLE_MO = 43;
constexpr uint8 HOUSING_DECOR_MODEL_TYPE_M2 = 1, HOUSING_DECOR_MODEL_TYPE_WMO = 2;
constexpr uint32 Decor = 28579, Go = 9045518, File = 3862269, Version = 0x80000000u | File;

struct HouseDecorData {
    uint32 ID;
    int32 ModelFileDataID;
    uint8 ModelType = 1;
    float InitialScale = 1, InitialRotation[3] = {};
    int32 GameObjectID = 674118, Flags = 35;
};
struct Display { int32 FileDataID; };
struct {
    std::map<uint32, Display> rows{{67976, {File}}, {60499, {3209345}}, {1, {1}}, {2, {0x3fffffff}}};
    Display const* LookupEntry(uint32 id) const { return rows.contains(id) ? &rows.at(id) : nullptr; }
} sGameObjectDisplayInfoStore;
struct GameObjectTemplate {
    uint32 entry, displayId;
    uint8 type = GAMEOBJECT_TYPE_GENERIC;
    float size = 1;
    bool scripted = false;
};
struct {
    std::map<uint32, GameObjectTemplate> rows;
    unsigned scans = 0;
    auto const& GetGameObjectTemplates() { ++scans; return rows; }
    GameObjectTemplate const* GetGameObjectTemplate(uint32 id) const {
        return rows.contains(id) ? &rows.at(id) : nullptr;
    }
} objects;
auto* sObjectMgr = &objects;
#include "RoleplayCollectionStaffPair.cpp"

bool world = false;
bool RpsCollection::IsWorldThread() { return world; }
uint32 RpsCollection::World::InertModelFile(GameObjectTemplate const& go) {
    auto const* display = sGameObjectDisplayInfoStore.LookupEntry(go.displayId);
    return display && (go.type == 5 || go.type == 43) && go.size == 1 && !go.scripted ? display->FileDataID : 0;
}
namespace Models = RpsWorldDecor::Models;
constexpr uint32 Synthetic = Models::FileBase + File;
HouseDecorData native{Decor, File}, synthetic{Synthetic, File};
HouseDecorData const* Models::Lookup(uint32 id) {
    return id == Decor ? &native : id == Synthetic ? &synthetic : nullptr;
}
bool Models::Enabled() { return false; }
bool RpsCollection::ConversionEnabled() { return false; }

int main() {
    using RpsCollection::World::FindStaffPair;
    static_assert(!RpsCollection::StaffPairVersion(0));
    static_assert(!RpsCollection::StaffPairVersion(0x40000000u));
    static_assert(!RpsCollection::StaffPairVersion(uint32(-1)));
    auto& rows = objects.rows;
    rows[Go] = {Go, 67976};
    rows[9043068] = {9043068, 60499};
    rows[8999999] = {8999999, 67976};
    rows[9380000] = {9380000, 67976};
    rows[9000000] = {9000000, 1};
    rows[9379999] = {9379999, 2};
    rows[9000001] = {9000001, 67976, 10};
    rows[9000002] = {9000002, 67976, 5, 1, true};
    rows[9154068] = {9154068, 9519522, 43};
    rows[9154071] = {9154071, 9519525, 43};
    sGameObjectDisplayInfoStore.rows[9519522] = {1026572};
    sGameObjectDisplayInfoStore.rows[9519525] = {1026739};
    assert(!FindStaffPair(Decor, 0, 0).Version);
    world = true;
    assert(!FindStaffPair(0, Go, Version).Version);
    assert(!FindStaffPair(123, 0, 0).Version);
    assert(!objects.scans);
    auto pair = FindStaffPair(Decor, 0, 0);
    assert(pair.Version == Version && pair.Decor == Decor && pair.Go == Go);
    assert(pair.File == File && pair.GoFile == File && pair.DecorFile == File);
    assert(pair.Enabled && pair.StaticModel && pair.Inert && pair.CompatiblePivot && pair.Unambiguous);
    assert(FindStaffPair(Synthetic, Go, Version).Decor == Synthetic);
    assert(FindStaffPair(Decor, Go, 0).Version == Version);
    assert(FindStaffPair(Decor, 0, Version).Go == Go);
    assert(!FindStaffPair(Decor, Go, Version - 1).Version);
    assert(!FindStaffPair(Decor, 9043068, Version).Version);
    assert(!FindStaffPair(Decor, 9043068, 0).Version);

    // Two garrison wall variants. Verify the pinned identity as well as export.
    for (auto [entry, file] : {std::pair{9154068u, 1026572u}, std::pair{9154071u, 1026739u}}) {
        native.ModelType = HOUSING_DECOR_MODEL_TYPE_WMO;
        native.ModelFileDataID = file;
        auto wall = FindStaffPair(Decor, 0, 0);
        assert(wall.Enabled && wall.Go == entry && wall.Version == (0x80000000u | file));
        assert(FindStaffPair(Decor, entry, wall.Version).File == file);
        assert(!FindStaffPair(Decor, entry, Version).Enabled);
        rows[entry].scripted = true;
        assert(!FindStaffPair(Decor, entry, wall.Version).Enabled);
        rows[entry].scripted = false;
        native.ModelType = HOUSING_DECOR_MODEL_TYPE_M2;
        assert(!FindStaffPair(Decor, entry, 0).Enabled);
    }
    native.ModelFileDataID = File;

    // Neither a pinned GO nor an earlier successful check bypasses new ambiguity or hooks.
    rows[9000002].scripted = false;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    assert(!FindStaffPair(Synthetic, 0, 0).Version);
    rows[Go].scripted = true;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    assert(FindStaffPair(Decor, 0, 0).Go == 9000002);
    rows[9000002].scripted = true;
    assert(!FindStaffPair(Decor, 0, 0).Version);
    rows[Go].scripted = false;
    rows[Go].size = 2;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    rows[Go].size = 1;
    rows[Go].displayId = 60499;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    rows[Go].displayId = 67976;

    synthetic.ID = 67976; // A client alias must never replace the server key.
    assert(!FindStaffPair(Synthetic, Go, Version).Version);
    synthetic.ID = Synthetic;
    synthetic.ModelFileDataID = 3209345;
    assert(!FindStaffPair(Synthetic, 0, 0).Version);
    native.ModelType = 2;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    native.ModelType = 1;
    native.InitialScale = 1.5;
    assert(!FindStaffPair(Decor, Go, Version).Version);
    native.InitialScale = 0;
    assert(FindStaffPair(Decor, Go, Version).Go == Go);
    for (float& angle : native.InitialRotation) {
        angle = 0.1f;
        assert(!FindStaffPair(Decor, Go, Version).Version);
        angle = 0;
    }
    for (int32 file : {-1, 0, 0x40000000}) {
        native.ModelFileDataID = file;
        assert(!FindStaffPair(Decor, 0, 0).Version);
    }
    native.ModelFileDataID = 1;
    assert(FindStaffPair(Decor, 9000000, 0).Version == 0x80000001u);
    native.ModelFileDataID = 0x3fffffff;
    assert(FindStaffPair(Decor, 9379999, 0).Version == 0xbfffffffu);
    assert(objects.scans == 1);
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class StaffPair(unittest.TestCase):
    def test_static_projection(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("Define", "DB2Stores", "GameObjectData", "HousingDefines", "HousingMgr", "ObjectMgr"):
                (tmp / (name + ".h")).touch()
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", ROLEPLAY,
                            "probe.cpp", "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], check=True)


if __name__ == "__main__":
    unittest.main()
