"""Exercise the actual catalog allocator and Housing GUID factory without a server or DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game"
RP = GAME / "RolePlay"
OBJECT = GAME / "Entities/Object"
COMMON = ROOT / "src/common"

PROBE = r"""
#include "RoleplayCollectionCatalogKeys.h"
#include "RoleplayCollectionMode.h"
#include <cassert>
#include <optional>
#include <string_view>

ObjectGuid const ObjectGuid::Empty{};
// HOUSING_FACTORY

constexpr uint64 Base = uint64(1) << 63;
constexpr uint64 End = Base + 100000000000ULL;
bool enabled = true, world = true;
bool RpsCollection::HousingCatalogEnabled() { return enabled; }
bool RpsCollection::IsWorldThread() { return world; }
struct Realms {
    uint32 Realm = 42;
    Realms GetCurrentRealmId() const { return *this; }
} realms;
auto* sRealmList = &realms;

struct Field {
    std::optional<uint64> value;
    bool IsNull() const { return !value; }
    uint64 GetUInt64() const { return value.value(); }
};
struct Data {
    Field maximum;
    bool failed = false;
    int calls = 0;
    Field* Fetch() { return &maximum; }
    Data* PQuery(std::string_view sql, uint64 first, uint64 end) {
        ++calls;
        assert(sql == "SELECT MAX(id) FROM rps_property_decor WHERE id >= {} AND id < {}");
        assert(first == Base + 1 && end == End);
        return failed ? nullptr : this;
    }
} CharacterDatabase;
using QueryResult = Data*;
#define TC_LOG_ERROR(...) ((void)0)
#include "RoleplayCollectionCatalogKeys.cpp"

int main(int argc, char** argv) {
    using RpsCollection::Catalog::Allocate;
    using RpsCollection::Catalog::InitializeKeys;
    using RpsCollection::Catalog::IsOffer;
    assert(argc == 2);
    std::string_view scenario = argv[1];
    auto key = [](uint64 low) { return ObjectGuid::Create<HighGuid::Housing>(1, 42, 494, low); };
    assert(Allocate(494).IsEmpty());
    if (scenario == "guards") {
        enabled = false;
        InitializeKeys();
        assert(Allocate(494).IsEmpty());
        assert(IsOffer(key(Base + 1)) && IsOffer(key(End - 1)));
        assert(!IsOffer(key(Base)) && !IsOffer(key(End)));
        assert(!IsOffer(key(0x6FFF000000000001ULL)));
        assert(!IsOffer(ObjectGuid::Create<HighGuid::Housing>(2, 0, 494, Base + 1)));
        ObjectGuid wrong;
        wrong.SetRawValue((uint64(HighGuid::Player) << 58) | (uint64(1) << 53), Base + 1);
        assert(!IsOffer(wrong));
        enabled = true;
        world = false;
        InitializeKeys();
        assert(CharacterDatabase.calls == 0);
        return 0;
    }
    auto& db = CharacterDatabase;
    if (scenario == "failure")
        db.failed = true;
    if (scenario == "existing")
        db.maximum.value = Base + 755;
    if (scenario == "last")
        db.maximum.value = End - 2;
    if (scenario == "exhausted")
        db.maximum.value = End - 1;
    InitializeKeys();
    assert(db.calls == 1);
    if (scenario == "failure" || scenario == "exhausted") {
        assert(Allocate(494).IsEmpty());
        return 0;
    }
    world = false;
    assert(Allocate(494).IsEmpty());
    world = true;
    assert(Allocate(0).IsEmpty());
    uint64 low = db.maximum.value.value_or(Base) + 1;
    ObjectGuid issued = Allocate(494);
    assert(issued == key(low) && IsOffer(issued));
    db.maximum.value.reset();
    InitializeKeys();
    assert(db.calls == 1);
    if (scenario == "last")
        assert(Allocate(494).IsEmpty());
    else {
        assert(Allocate(494) == key(low + 1));
        assert(Allocate(495) == ObjectGuid::Create<HighGuid::Housing>(1, 42, 495, low + 2));
    }
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class CatalogKeys(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        source = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
        start = source.index("ObjectGuid ObjectGuidFactory::CreateHousing(")
        factory = source[start:source.index("\n}", start) + 2]
        for header in ("DatabaseEnv.h", "Log.h", "RealmList.h"):
            (tmp / header).touch()
        (tmp / "probe.cpp").write_text(PROBE.replace("// HOUSING_FACTORY", factory), encoding="utf-8")
        cls.probe = tmp / "probe"
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "-I", OBJECT, "-I", COMMON, "-I", COMMON / "Utilities",
                        "probe.cpp", "-o", cls.probe], cwd=tmp, check=True)

    def test_startup_and_allocation(self):
        for scenario in ("guards", "empty", "existing", "failure", "last", "exhausted"):
            with self.subTest(scenario=scenario):
                subprocess.run([self.probe, scenario], check=True)


if __name__ == "__main__":
    unittest.main()
