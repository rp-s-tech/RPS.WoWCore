"""Exercise GO projection and the startup decor validator without worldserver or a database.

Run on Linux/WSL with python3 -B tests/test_server_collection_projection.py -v.
The map, client visibility, GO factory and pair verdict are test doubles.
"""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"

PROBE = r"""
#include "RoleplayCollectionProjection.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayWorldModels.h"
#include "QuaternionData.h"
#include <algorithm>
#include <any>
#include <cassert>
#include <cmath>
#include <memory>
#include <unordered_map>

namespace P = RpsCollection::Projection;
constexpr uint32 File = 12345, Model = 0x40000000u + File, Pin = 0x80000000u | File, StaffGo = 9000012;
namespace RpsWorldDecor::Models {
    bool IsModel(uint32 entry) { return entry == Model; }
}
struct {
    bool Collision = false;
    bool HasRecord(uint32 entry) const { return entry == 70 || (Collision && entry == Model); }
} sHouseDecorStore;
struct Slot { int32 Channel; };
struct {
    std::vector<Slot const*> GetDyeSlotsForDecor(uint32 entry) const {
        static Slot slot{2};
        return {entry == 70 ? &slot : nullptr};
    }
} sHousingMgr;
struct Color { int32 ItemID; };
struct { Color const* LookupEntry(uint32 id) const {
    static Color dye{274473};
    return id == 23 ? &dye : nullptr;
} } sDyeColorStore;
namespace RpsCollection {
    bool OnWorld = true, SafePair = true;
    bool IsWorldThread() { return OnWorld; }
    bool Enabled() { return true; }
    namespace World {
        bool CanProject(uint32 decor, uint32 go, uint32 version) {
            return SafePair && decor == 70 && go == 40 && version == 3;
        }
        Pair Staff{ Pin, StaffGo, Model, File, File, File, true, true, true, true, true };
        Pair FindStaffPair(uint32 decor, uint32 go, uint32 version) {
            return decor == Staff.Decor && go == StaffGo && version == Pin ? Staff : Pair{};
        }
        #include "load.inc"
    }
}
namespace Trinity {
    bool IsValidMapCoord(float x, float y, float z) { return std::isfinite(x + y + z); }
}
using ObjectGuid = uint64;
struct InitialPhaseShift {};
struct Position { float X, Y, Z, Yaw; };
void QuaternionData::toEulerAnglesZYX(float& yaw, float& pitch, float& roll) const { yaw = pitch = roll = 0; }
constexpr int GO_STATE_READY = 1, GO_FLAG_NOT_SELECTABLE = 2;
struct GameObject {
    struct {
        std::unordered_map<std::string, std::any> Values;
        bool Exist(std::string const& k) const { return Values.contains(k); }
        template<class T> void Set(std::string const& k, T value) { Values[k] = value; }
        template<class T> T GetValue(std::string const& k) const { return Exist(k) ? std::any_cast<T>(Values.at(k)) : T{}; }
    } Variables;
    static inline uint64 Created = 0, Destroyed = 0;
    ObjectGuid Guid = ++Created;
    uint32 Entry = 0;
    float X = 0, Scale = 0;
    QuaternionData Rotation;
    bool Inert = false;
    std::unique_ptr<int> m_model = std::make_unique<int>(1);
    ~GameObject() { ++Destroyed; }
    bool Create(uint32 entry, Map*, InitialPhaseShift, Position pos, QuaternionData rot,
                int, int, int, bool, uint64 spawn, float scale, float) {
        assert(!spawn && P::IsManaged(*this)); // Before zone and script hooks.
        Entry = entry; X = pos.X; Rotation = rot; Scale = scale;
        return true;
    }
    ObjectGuid GetGUID() const { return Guid; }
    uint64 GetSpawnId() const { return 0; }
    uint32 GetEntry() const { return Entry; }
    bool IsInWorld() const { return true; }
    void SetFlag(int flag) { Inert = flag == GO_FLAG_NOT_SELECTABLE; }
};
struct Map {
    bool Loaded = true, Reject = false;
    std::unique_ptr<GameObject> Slot;
    uint32 GetId() const { return 0; }
    uint32 GetInstanceId() const { return 0; }
    bool IsWorldMap() const { return true; }
    bool IsGridLoaded(float, float) const { return Loaded; }
    float GetVisibilityRange() const { return 90; }
    void RemoveInfiniteGameObject(ObjectGuid) {}
    GameObject* GetGameObject(ObjectGuid guid) { return Slot && Slot->Guid == guid ? Slot.get() : nullptr; }
    bool AddToMap(GameObject* go) {
        assert(!Slot && !go->m_model && go->Inert);
        if (Reject) return false;
        Slot.reset(go);
        return true;
    }
    void RemoveFromMap(GameObject* go, bool destroy) { assert(destroy && go == Slot.get()); Slot.reset(); }
} Grid;
struct Maps { Map* FindMap(uint32 map, uint32 instance) { return !map && !instance ? &Grid : nullptr; } } Manager;
Maps* sMapMgr = &Manager;
struct WorldObject { RoleplayLayer::Context Phase{42, 4}; };
namespace RoleplayVisibilityContext {
    RoleplayLayer::Context ResolveContext(WorldObject const& object) { return object.Phase; }
}
struct Player : WorldObject {
    struct Options { bool DistanceCheck; };
    bool Known = true, InRange = true;
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return false; }
    Map* FindMap() const { return &Grid; }
    bool HaveAtClient(GameObject*) const { return Known; }
    bool CanSeeOrDetect(GameObject*, Options opts) const { return opts.DistanceCheck && InRange; }
};

#include "RoleplayCollectionProjection.cpp"

void CheckStaffLoad() {
    using namespace RpsCollection;
    Item item;
    item.Key = (uint64(1) << 63) + 19;
    item.Author = 77; item.Revision = 2;
    item.Source = Origin::Staff; item.Kind = Form::GameObject; item.Status = State::Placed;
    item.Decor = Model; item.Go = StaffGo; item.PairVersion = Pin;
    item.Placed = Placement{ {}, 19, 77, {} };
    auto valid = [](Item const& copy) { return IsValidItem(copy) && World::ValidDecor(copy); };
    assert(valid(item));
    auto bad = item;
    bad.Account = 11; assert(!valid(bad));
    bad = item; ++bad.Author; assert(!valid(bad));
    bad = item; ++bad.Key; assert(!valid(bad));
    bad = item; bad.Placed->Location = {Area::House, 82, 2783}; assert(!valid(bad));
    bad = item; bad.Placed->Scale = 4; assert(!valid(bad));
    bad = item; bad.Colors[0] = 9; assert(!valid(bad));
    bad = item; bad.Go = 40; assert(!valid(bad));
    bad = item; ++bad.PairVersion; assert(!valid(bad));
    bad = item; bad.Status = State::Stored; bad.Placed.reset(); assert(!valid(bad));
    sHouseDecorStore.Collision = true; assert(!valid(item)); sHouseDecorStore.Collision = false;
    World::Staff.File = 1; assert(!valid(item)); World::Staff.File = File;
    Item decor = item;
    decor.Kind = Form::Decor; assert(!valid(decor));
    decor.Go = 0; assert(!valid(decor));
    decor.PairVersion = 0; assert(valid(decor));
    ++decor.Decor; assert(!valid(decor));
    item.Decor = World::Staff.Decor = 70; assert(valid(item));
    item.Colors[2] = 23; assert(valid(item));
    bad = item; bad.Colors[0] = 23; assert(!valid(bad));
    bad = item; bad.Colors[2] = 999; assert(!valid(bad));
    item.Kind = Form::Decor; assert(!valid(item));
    item.Go = item.PairVersion = 0; assert(valid(item));
    World::Staff.Decor = Model;
    item.Source = Origin::Personal; item.Account = 11; item.Key = 20;
    item.Go = 40; item.PairVersion = 3; assert(valid(item)); // personal decor keeps its pin
    item.Kind = Form::GameObject; assert(valid(item));
    item.Decor = Model; assert(!valid(item));
}

int main() {
    CheckStaffLoad();
    Player viewer;
    RpsWorldDecor::Store::Record row{};
    row.Id = (uint64(1) << 40) + 19; row.Owner = 77; row.Revision = 2;
    row.Entry = 70; row.GameObjectEntry = 40; row.GameObjectPairVersion = 3;
    row.Phase = 42; row.Layers = 4; row.X = 3; row.Scale = 2;
    row.RotZ = 0.6f; row.RotW = 0.8f;
    auto& go = Grid.Slot;
    assert(P::Show(Grid, row) && P::Show(Grid, row) && GameObject::Created == 1);
    assert(P::Id(*go) == row.Id && P::ContextFor(*go)->Shares(viewer.Phase));
    assert(go->Scale == 2 && go->X == 3 && go->Rotation.z == row.RotZ);
    assert(P::VisibleTo(viewer, row));
    viewer.Phase = {21, 4}; assert(!P::VisibleTo(viewer, row));
    viewer.Phase = {42, 2}; assert(!P::VisibleTo(viewer, row));
    viewer.Phase = {42, 6}; assert(P::VisibleTo(viewer, row));
    viewer.Known = false; assert(!P::VisibleTo(viewer, row)); viewer.Known = true;
    viewer.InRange = false; assert(!P::VisibleTo(viewer, row)); viewer.InRange = true;

    ++row.Revision; row.X = 55;
    assert(!P::VisibleTo(viewer, row));
    RpsCollection::OnWorld = false;
    P::Hide(row.Id);
    assert(go && !P::Show(Grid, row));
    RpsCollection::OnWorld = true;
    assert(P::Show(Grid, row) && go->X == 55 && GameObject::Destroyed == 1);
    go.reset(); // Grid unload, unchanged row and revision.
    assert(!P::VisibleTo(viewer, row) && P::Show(Grid, row) && P::VisibleTo(viewer, row));
    RpsCollection::SafePair = false;
    assert(!P::Show(Grid, row) && !go);
    RpsCollection::SafePair = true;
    Grid.Loaded = false; assert(!P::Show(Grid, row)); Grid.Loaded = true;
    Grid.Reject = true; assert(!P::Show(Grid, row) && !go); Grid.Reject = false;
    row.ParentId = 8; assert(!P::Show(Grid, row)); row.ParentId = 0;
    row.GameObjectPairVersion = 2; assert(!P::Show(Grid, row)); row.GameObjectPairVersion = 3;
    row.RotW = 0; assert(!P::Show(Grid, row)); row.RotW = 0.8f;
    assert(P::Show(Grid, row));
    ObjectGuid reused = go->Guid;
    go = std::make_unique<GameObject>();
    go->Guid = reused;
    P::Hide(row.Id); // A different object now owns the old runtime GUID.
    assert(go && !P::IsManaged(*go) && !P::ContextFor(*go));
    go.reset();
    assert(P::Show(Grid, row));
    P::Hide(row.Id); P::Hide(row.Id);
    assert(!go && GameObject::Created == GameObject::Destroyed);

    // Staff projections never borrow an approved personal pair. A service
    // placement can still carry its author's account ID for map quota.
    row.Service = true; row.BnetAccountId = 11;
    assert(!P::Show(Grid, row));
    row.Entry = Model; row.GameObjectEntry = StaffGo; row.GameObjectPairVersion = Pin;
    RpsCollection::SafePair = false;
    assert(P::Show(Grid, row) && P::VisibleTo(viewer, row));
    assert(go->Entry == StaffGo && !go->GetSpawnId() && !go->m_model && go->Inert);
    go.reset();
    assert(P::Show(Grid, row) && P::Id(*go) == row.Id);
    auto& pair = RpsCollection::World::Staff;
    pair.Enabled = false; assert(!P::VisibleTo(viewer, row) && !P::Show(Grid, row) && !go); pair.Enabled = true;
    row.Dyes[1] = 4; assert(!P::Show(Grid, row)); row.Dyes[1] = 0;
    pair.File = File + 1; assert(!P::Show(Grid, row)); pair.File = File;
    ++pair.Go; assert(!P::Show(Grid, row)); --pair.Go;
    ++pair.Version; assert(!P::Show(Grid, row)); --pair.Version;
    row.Unmanaged = true; assert(!P::Show(Grid, row)); row.Unmanaged = false;
    row.ParentId = 5; assert(!P::Show(Grid, row)); row.ParentId = 0;
    row.GameObjectPairVersion = 0; assert(!P::Show(Grid, row)); row.GameObjectPairVersion = Pin;
    row.Service = false; assert(!P::Show(Grid, row)); row.Service = true;
    pair.Decor = row.Entry = 70;
    row.Dyes[2] = 23;
    assert(P::Show(Grid, row) && !go->m_model && go->Inert);
    row.GameObjectEntry = row.GameObjectPairVersion = 0;
    assert(!P::Show(Grid, row) && !go && GameObject::Created == GameObject::Destroyed);
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class CollectionProjection(unittest.TestCase):
    def test_creation_visibility_replacement_and_grid_unload(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("GameObject", "GameObjectModel", "GridDefines", "Map", "MapManager", "PhasingHandler", "Player"):
                (tmp / (name + ".h")).touch()
            includes = (GAME / "RolePlay", GAME / "Entities/GameObject", SRC / "server/database/Database",
                        SRC / "common", SRC / "common/Utilities")
            source = (GAME / "RolePlay/RoleplayCollectionLoad.cpp").read_text(encoding="utf-8")
            start = source.index("        bool ValidStaff(")
            (tmp / "load.inc").write_text(source[start:source.index("        Item ReadItem(", start)], encoding="utf-8")
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.",
                            *(f"-I{path}" for path in includes), "probe.cpp", GAME / "RolePlay/RoleplayServerCollection.cpp",
                            "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
