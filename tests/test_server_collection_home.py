"""Exercise the shared world and home collection with local sessions and no database."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from .test_server_collection_world import CONTEXT, RP
else:
    from test_server_collection_world import CONTEXT, RP


ACCESS = r"""
#include "RoleplayCollectionMode.h"
#include "RoleplayServerCollection.h"
#include <cassert>

namespace rbac { constexpr int RBAC_PERM_COMMAND_RPS_HOME = 1; }
enum class HighGuid { Player };
struct ObjectGuid {
    uint64 Character;
    template<HighGuid> static ObjectGuid Create(uint64 guid) { return {guid}; }
    uint64 GetCounter() const { return Character; }
    bool operator==(ObjectGuid const&) const = default;
};
struct Housing {
    ObjectGuid Owner{101};
    uint32 Account = 42;
    ObjectGuid GetOwnerGuid() const { return Owner; }
    uint32 GetPropertySnapshotAccount() const { return Account; }
};
namespace RpsProperty {
    struct Visit {
        uint64 PropertyId = 81, UnitId = 17, Source = 1;
        uint32 Generation = 6;
        bool Guest = false, Preview = false;
    };
    struct Record { uint64 Owner = 101; uint32 Account = 42, MapId = 5001; } Property;
    Record const* Lookup(uint64 id) { return id == 81 ? &Property : nullptr; }
    bool IsClosing(uint64) { return false; }
    bool Admitted = true;
    bool CanVisit(Player&, Visit const&, bool) { return Admitted; }
    namespace Wmo { bool IsPending(uint64) { return false; } }
    namespace Market {
        bool CanEdit(Player&, uint64) { return true; }
        constexpr int Owned = 3;
        namespace Store {
            struct Unit {
                uint64 Owner = 101, PropertyId = 81;
                uint32 Generation = 6, MapId = 5001, Status = Owned;
            } Address;
            Unit const* Get(uint64 id) { return id == 17 ? &Address : nullptr; }
            bool Saving = false;
            bool Busy(uint64) { return Saving; }
            bool PendingTemplate(uint64) { return false; }
        }
    }
}
struct Player {
    uint64 Character = 101, ActiveProperty = 81;
    bool TestHome = false, Combat = false;
    RpsProperty::Visit Visit;
    Housing const* Snapshot = nullptr;
    Housing const* GetGuestPropertyScene(uint64 id) const { return Visit.PropertyId == id ? Snapshot : nullptr; }
    RpsProperty::Visit const* GetPropertyVisit() const { return &Visit; }
    Player const* GetSession() const { return this; }
    Player const* GetRBACData() const { return this; }
    bool HasPermission(int) const { return TestHome; }
    uint32 GetBattlenetAccountId() const { return 42; }
    ObjectGuid GetGUID() const { return {Character}; }
    bool IsInWorld() const { return true; }
    bool IsInCombat() const { return Combat; }
    bool IsBeingTeleported() const { return false; }
    uint32 GetMapId() const { return 5001; }
    uint64 FindMap() const { return ActiveProperty; }
};
namespace ObjectAccessor {
    Player* ConnectedGuest = nullptr;
    Player* FindPlayer(ObjectGuid id) {
        return ConnectedGuest && ConnectedGuest->GetGUID() == id ? ConnectedGuest : nullptr;
    }
}
namespace MapManager {
    uint64 GetMapPropertyId(uint64 id) { return id % 100; }
    bool CanEnterPropertyMap(uint64,Player*) { return true; }
}
namespace RpsCollection {
    WorldMode Mode = WorldMode::Personal;
    bool GuestMoves = true;
    bool GuestMoveEnabled() { return GuestMoves; }
    namespace Home {
        bool Saving = false;
        bool Pending(uint64) { return Saving; }
    }
    bool HomesEnabled() { return true; }
    bool IsWorldThread() { return true; }
    WorldMode ResolveWorldMode(Player const&) { return Mode; }
}
#include "RoleplayCollectionHomeAccess.cpp"
#include "RoleplayCollectionGuestAccess.cpp"

void guestChecks(Player& owner, RpsCollection::Scope const& home) {
    using namespace RpsCollection;
    Housing snapshot;
    Player guest;
    guest.Character = 102;
    guest.Visit.Guest = true;
    guest.Snapshot = &snapshot;
    Scope scope;
    std::string error;
    auto visit = [&] { return GuestAccess::Resolve(guest,scope,error); };
    auto grant = [&] { return GuestAccess::Recipient(owner,guest.Character,home,error); };
    auto deny = [&] { assert(!visit() && !scope.Scene && !error.empty() && !grant()); };
    assert(!grant()); // guest must be connected to receive a grant
    ObjectAccessor::ConnectedGuest = &guest;
    assert(grant() && visit() == &snapshot && scope == home);
    auto stale = home;
    ++stale.Generation;
    assert(!GuestAccess::Recipient(owner,guest.Character,stale,error));
    guest.ActiveProperty = 181; // same property, different live instance
    assert(visit() && !grant());
    guest.ActiveProperty = 81;
    guest.Character = owner.Character; deny(); guest.Character = 102;
    guest.Visit.Guest = false; deny(); guest.Visit.Guest = true;
    guest.Visit.Preview = true; deny(); guest.Visit.Preview = false;
    ++guest.Visit.Generation; deny(); --guest.Visit.Generation;
    guest.Combat = true; deny(); guest.Combat = false;
    GuestMoves = false; deny(); GuestMoves = true;
    Mode = WorldMode::Service; deny(); Mode = WorldMode::Personal;
    ++snapshot.Account; deny(); --snapshot.Account;
    ++snapshot.Owner.Character; deny(); --snapshot.Owner.Character;
    Home::Saving = true; deny(); Home::Saving = false;
    namespace Store = RpsProperty::Market::Store;
    Store::Saving = true; deny(); Store::Saving = false;
    Store::Address.Status = 1; deny(); Store::Address.Status = RpsProperty::Market::Owned;
    RpsProperty::Admitted = false; deny(); RpsProperty::Admitted = true;
    assert(visit() == &snapshot && scope == home); // no owner lookup for moves
    ObjectAccessor::ConnectedGuest = nullptr;
}

int main() {
    using namespace RpsCollection;
    Player p;
    Scope scope;
    std::string error;
    auto accepts = [&] { return HomeAccess::Resolve(p,scope,error); };
    auto deny = [&] { assert(!accepts() && !scope.Scene && !error.empty()); };
    assert(accepts() && (scope == Scope{Area::House,81,5001,6,0,1,17}));
    guestChecks(p,scope);
    p.Character = 102; deny(); p.Character = 101; // same Battle.net account
    p.Visit.Guest = true; deny(); p.Visit.Guest = false;
    p.Visit.Preview = true; deny(); p.Visit.Preview = false;
    p.ActiveProperty = 82; deny(); p.ActiveProperty = 81;
    p.Combat = true; deny(); p.Combat = false;
    Mode = WorldMode::Service; deny(); Mode = WorldMode::Personal;
    RpsProperty::Property.Account = 49; deny(); RpsProperty::Property.Account = 42;
    RpsProperty::Admitted = false; deny(); RpsProperty::Admitted = true;
    auto& address = RpsProperty::Market::Store::Address;
    ++address.Owner; deny(); --address.Owner;
    ++address.Generation; deny(); --address.Generation;
    ++address.PropertyId; deny(); --address.PropertyId;
    assert(accepts());
    p.Visit.UnitId = 0; p.Visit.Generation = 0; p.Visit.Source = 0;
    deny();
    p.TestHome = true;
    assert(accepts() && !scope.UnitId && !scope.Generation);
}
"""


HOME = r"""
namespace RpsCollection {
    bool HomesEnabled() { return true; }
}

using namespace RpsCollection;
namespace Store = RpsWorldDecor::Store;

Item personal(uint64 key) {
    Item item;
    item.Key = key; item.Revision = 8; item.Account = 42; item.Author = 101;
    item.Decor = 70; item.Colors = {31,0,45};
    return item;
}

void mixedSnapshot(uint32 map) {
    // The local object ID is also in use in another property and in the world.
    Item home = personal(301);
    home.Status = State::Placed;
    home.Placed = Placement{{Area::House,81,map,6,0,1,17},123,101,{2,3,4}};
    Item other = home; ++other.Key;
    other.Placed->Location = {Area::House,82,map,7,0,1,18};
    Item world = home; world.Key += 2;
    world.Placed->Location = {Area::World,0,0,0,12,3,0};
    Item support = world; support.Key = 305; support.Placed->Object = 124;
    World::Source = {home,other,world,personal(304),support};
    World::Row row;
    row.Id = 123; row.Owner = 101; row.Entry = 70; row.Revision = 2;
    row.BnetAccountId = 42; row.GameAccountId = 21; row.Phase = 12; row.Layers = 3;
    row.X = 2; row.Y = 3; row.Z = 4; row.Dyes = world.Colors;
    std::vector<World::Row> rows{row,row};
    rows.front().ParentId = support.Placed->Object;
    rows.back().Id = support.Placed->Object;
    assert(World::Load(rows) && !rows.front().Unmanaged);
    auto const& inventory = World::Inventory();
    assert(inventory.AtObject(123)->Key == world.Key);
    assert(inventory.AtHouse(81,123)->Key == home.Key && inventory.AtHouse(82,123)->Key == other.Key);
    Item returned = world; ++returned.Revision;
    returned.Status = State::Stored; returned.Placed.reset();
    assert(!World::ReserveHome(returned,world.Revision) && !World::Busy(42));
    Player owner{{101},{42},1};
    assert(Store::CanUsePlacement(owner,rows.front()));
    assert(!Store::Offer(owner,70,home.Key) && !Store::Offer(owner,70,other.Key));
    auto stock = Store::AccountStock(owner);
    assert(stock.size() == 1 && stock.front().Id == 304);

    // A linked world copy shares its local ID with two homes, even during commit.
    ObjectAccessor::Current = &owner;
    Store::AutoDetach = true;
    for (auto const& placed : rows)
        Store::Scene[placed.Id] = placed;
    for (bool commit : {false,true}) {
        World::Batch batch;
        assert(World::Stage(nullptr,row,true,91 + commit,batch,World::BatchKind::Detach));
        assert(batch == World::Batch{world.Key} && !inventory.Pending(home.Key) && !inventory.Pending(other.Key));
        World::Finish(batch,commit);
        assert(bool(inventory.AtObject(123)) == !commit && inventory.AtObject(124)->Key == support.Key);
        for (auto const* expected : {&home,&other}) {
            auto const* saved = inventory.AtHouse(expected->Placed->Location.Scene,123);
            assert(saved && saved->Placed && saved->Key == expected->Key && saved->Revision == expected->Revision
                && saved->Placed->Location == expected->Placed->Location && saved->Colors == expected->Colors);
        }
    }
    rows.clear();
    assert(!World::Load(rows)); // missing actual world row is still a conflict
}

void reservations(Origin origin) {
    Item item = personal((Id(1) << 55) + 1);
    item.Source = origin;
    World::Source = {item};
    std::vector<World::Row> rows;
    assert(World::Load(rows));
    auto const& inventory = World::Inventory();
    Player sibling{{102},{42},1};
    World::Row preview;
    preview.Owner = 102; preview.Entry = 70; preview.BnetAccountId = 42;
    preview.Id = Store::Offer(sibling,70,item.Key);
    assert(World::ResolveOffer(preview));

    Actor owner;
    owner.Account = 42; owner.Character = 101; owner.CanBuild = owner.CanDecorateHouse = true;
    Request req;
    req.Op = Action::Place; req.ExpectedRevision = item.Revision;
    req.Location = {Area::House,81,5001,6,0,1,17};
    req.ScopeAllowed = req.Capacity = true;
    req.NewObject = (Id(1) << 49) + 123;
    auto place = Plan(owner,item,req);
    assert(place && place.Next.Colors == item.Colors);
    auto before = World::Version(42);
    // Neither a world placement nor a newly minted service copy can use the home writer.
    Item invalid = place.Next;
    invalid.Decor = RpsWorldDecor::Models::Entry;
    assert(!World::ReserveHome(invalid,item.Revision));
    invalid = place.Next;
    invalid.Placed->Location = {Area::World,0,0,0,12,3,0};
    assert(!World::ReserveHome(invalid,item.Revision));
    invalid.Source = Origin::Staff; invalid.Account = 0; invalid.Revision = 1; ++invalid.Key;
    assert(IsValidItem(invalid) && !World::ReserveHome(invalid,0));
    invalid.Placed->Location = req.Location;
    assert(!World::ReserveHome(invalid,0));
    // A projected staff model is a world-only copy, including after reload.
    invalid.Placed->Location = {Area::World,0,0,0,12,3,0};
    invalid.Key = (Id(1) << 63) + invalid.Placed->Object;
    invalid.Kind = Form::GameObject; invalid.Go = 9000012;
    invalid.Decor = RpsWorldDecor::Models::Entry;
    invalid.PairVersion = StaffPairVersion(1013304); invalid.Colors = {};
    assert(IsValidItem(invalid) && !World::ReserveHome(invalid,1));
    invalid.Placed->Location = req.Location;
    assert(!IsValidItem(invalid) && !World::ReserveHome(invalid,1));
    assert(!World::ReserveHome(place.Next,0) && !World::ReserveHome(place.Next,item.Revision+1));
    assert(!World::Busy(42) && World::Version(42) == before && World::ResolveOffer(preview));
    assert(World::ReserveHome(place.Next,item.Revision));
    assert(World::Version(42) != before && World::Busy(42) && !World::ResolveOffer(preview));
    assert(!inventory.AtHouse(81,req.NewObject) && !World::ReserveHome(place.Next,item.Revision));
    World::Finish({item.Key},false);
    assert(!World::Busy(42) && World::ResolveOffer(preview) && inventory.Find(item.Key)->Revision == item.Revision);
    assert(World::ReserveHome(place.Next,item.Revision));
    World::Finish({item.Key},true);
    auto const* placed = inventory.AtHouse(81,req.NewObject);
    assert(placed && placed->Key == item.Key && !inventory.AtObject(req.NewObject));
    assert(Store::AccountStock(sibling).empty());

    req.Op = Action::Return; req.ExpectedRevision = placed->Revision;
    Actor other = owner; other.Character = 102;
    assert(!Plan(other,*placed,req)); // shared shelf does not grant access to this home
    ++req.Location.Generation;
    assert(!Plan(owner,*placed,req));
    --req.Location.Generation;
    // The automatic detach policy belongs to world batches only.
    Store::AutoDetach = Store::DissolveRoot = true;
    req.Attached = true;
    assert(Plan(owner,*placed,req).Result == Error::Attached);
    req.Attached = false;
    auto back = Plan(owner,*placed,req);
    assert(back && World::ReserveHome(back.Next,req.ExpectedRevision));
    World::Finish({item.Key},false);
    assert(inventory.AtHouse(81,req.NewObject) && Store::AccountStock(sibling).empty());
    assert(World::ReserveHome(back.Next,req.ExpectedRevision));
    World::Finish({item.Key},true);
    assert(!World::ReserveHome(back.Next,req.ExpectedRevision) && !inventory.AtHouse(81,req.NewObject));
    auto stock = Store::AccountStock(sibling);
    assert(stock.size() == 1 && stock.front().Id == item.Key && stock.front().Colors == item.Colors);
    assert(!World::ResolveOffer(preview)); // stale preview from before placement
}

void competingPlacements(bool homeFirst, bool abortFirst) {
    // Both clients chose the same physical copy before either reached WORLD.
    Player resident{{101},{42,21},1}, visitor{{102},{42,22},2};
    ObjectAccessor::Current = &visitor;
    Item item = personal((Id(1) << 55) + 1);
    World::Source = {item};
    std::vector<World::Row> rows;
    assert(World::Load(rows));
    auto const& inventory = World::Inventory();
    auto checkShelf = [&](size_t count) {
        for (auto* p : {&resident,&visitor}) {
            auto stock = Store::AccountStock(*p);
            assert(stock.size() == count);
            if (count)
                assert(stock[0].Id == item.Key && stock[0].Colors == item.Colors);
        }
    };
    checkShelf(1);
    Actor owner;
    owner.Account = resident.GetSession()->GetBattlenetAccountId();
    owner.Character = resident.GetGUID().GetCounter();
    owner.CanBuild = owner.CanDecorateHouse = true;
    Request req;
    req.Op = Action::Place;
    req.ExpectedRevision = item.Revision;
    req.Location = {Area::House,81,5001,6,0,1,17};
    req.ScopeAllowed = req.Capacity = true;
    req.NewObject = (Id(1) << 49) + 123;
    auto home = Plan(owner,item,req);
    assert(home);
    World::Row world;
    world.Owner = visitor.GetGUID().GetCounter();
    world.BnetAccountId = visitor.GetSession()->GetBattlenetAccountId();
    world.GameAccountId = visitor.GetSession()->GetAccountId();
    world.Entry = item.Decor; world.Phase = 12; world.Layers = 3;
    world.Id = Store::Offer(visitor,item.Decor,item.Key);
    assert(World::ResolveOffer(world) && world.Dyes == item.Colors);
    uint64 nonce = 100;
    auto reserve = [&](bool house) {
        if (house)
            return World::ReserveHome(home.Next,item.Revision);
        World::Batch batch;
        bool ok = World::Stage(nullptr,world,false,++nonce,batch);
        assert(ok ? batch == World::Batch{item.Key} : batch.empty());
        return ok;
    };
    // WORLD serializes staging, but the first write has no receipt yet.
    auto contend = [&](bool house) {
        assert(reserve(house));
        assert(World::Busy(42) && inventory.Pending(item.Key));
        assert(!reserve(!house));
        assert(!inventory.AtObject(world.Id) && !inventory.AtHouse(81,req.NewObject));
        checkShelf(0);
    };
    contend(homeFirst);
    if (abortFirst) {
        World::Finish({item.Key},false);
        assert(!World::Busy(42) && inventory.Find(item.Key)->Revision == item.Revision);
        checkShelf(1);
        contend(!homeFirst);
    }
    bool const inHouse = homeFirst != abortFirst;
    World::Finish({item.Key},true);
    assert(!reserve(!inHouse) && !World::Busy(42));
    auto checkPlacement = [&] {
        auto* saved = inventory.Find(item.Key);
        assert(saved && saved->Revision == item.Revision + 1 && saved->Status == State::Placed);
        assert(saved->Colors == item.Colors && saved->Author == item.Author && saved->Account == item.Account);
        assert(saved->Placed && saved->Placed->Placer == (inHouse ? owner.Character : world.Owner));
        assert(inventory.AtObject(world.Id) == (inHouse ? nullptr : saved));
        assert(inventory.AtHouse(81,req.NewObject) == (inHouse ? saved : nullptr));
        checkShelf(0);
    };
    checkPlacement();
    World::Source = {*inventory.Find(item.Key)};
    if (!inHouse) {
        rows.push_back(world);
        ++rows.back().Revision;
        Store::Scene[world.Id] = rows.back();
    }
    assert(World::Load(rows));
    checkPlacement();
    if (inHouse) {
        req.Op = Action::Return;
        ++req.ExpectedRevision;
        auto back = Plan(owner,*inventory.Find(item.Key),req);
        assert(back && World::ReserveHome(back.Next,req.ExpectedRevision));
    } else {
        World::Batch batch;
        assert(World::Stage(nullptr,rows.front(),true,++nonce,batch) && batch == World::Batch{item.Key});
    }
    World::Finish({item.Key},true);
    assert(!inventory.AtObject(world.Id) && !inventory.AtHouse(81,req.NewObject));
    assert(!reserve(true) && !reserve(false)); // both pre-return offers are stale
    assert(!World::Busy(42) && inventory.Find(item.Key)->Revision == item.Revision + 2);
    checkShelf(1);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string scenario = argv[1];
    if (scenario == "snapshot") mixedSnapshot(5001);
    else if (scenario == "snapshot-interior") mixedSnapshot(2783);
    else if (scenario == "reservations") {
        reservations(Origin::Personal);
        reservations(Origin::Legacy);
    }
    else if (scenario == "home-first" || scenario == "world-first")
        competingPlacements(scenario == "home-first",false);
    else if (scenario == "home-rollback" || scenario == "world-rollback")
        competingPlacements(scenario == "home-rollback",true);
    else return 1;
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class HomeSessionTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Log", "ObjectAccessor", "Player", "RoleplayWorldDecor", "RoleplayWorldPlotMap", "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using uint32=std::uint32_t;\nusing uint64=std::uint64_t;\nusing int32=std::int32_t;\n")
        (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction=void*;\n")
        (tmp / "StringFormat.h").write_text(
            "namespace Trinity { template<class... T> std::string StringFormat(T...) { return {}; } }\n")
        shutil.copyfile(RP / "RoleplayCollectionWorld.cpp", tmp / "RoleplayCollectionWorld.cpp")
        (tmp / "test.cpp").write_text(CONTEXT + HOME)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "test.cpp", RP / "RoleplayServerCollection.cpp", "-o", "test"], cwd=tmp, check=True)

    def test_world_and_home_snapshot(self):
        subprocess.run([self.tmp / "test", "snapshot"], cwd=self.tmp, check=True)

    def test_world_detach_preserves_house_interior_copies(self):
        subprocess.run([self.tmp / "test", "snapshot-interior"], cwd=self.tmp, check=True)

    def test_home_reservation_rollback_and_return_against_world_preview(self):
        subprocess.run([self.tmp / "test", "reservations"], cwd=self.tmp, check=True)

    def test_two_game_sessions_last_copy_world_and_home_commit_reload_and_return(self):
        for first in ("home", "world"):
            for outcome in ("first", "rollback"):
                with self.subTest(first=first, outcome=outcome):
                    subprocess.run([self.tmp / "test", first + "-" + outcome], cwd=self.tmp, check=True)

    def test_owner_visit_and_generation_checked_for_each_edit(self):
        tmp = self.tmp
        for name in ("Housing", "MapManager", "RBAC", "RoleplayProperty", "RoleplayPropertyStore", "RoleplayPropertyWmo"):
            (tmp / (name + ".h")).touch()
        shutil.copyfile(RP / "RoleplayCollectionHomeAccess.cpp", tmp / "RoleplayCollectionHomeAccess.cpp")
        shutil.copyfile(RP / "RoleplayCollectionGuestAccess.cpp", tmp / "RoleplayCollectionGuestAccess.cpp")
        (tmp / "access.cpp").write_text(ACCESS)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "access.cpp", "-o", "access"], cwd=tmp, check=True)
        subprocess.run([tmp / "access"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
