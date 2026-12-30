"""Exercise guest permissions, delayed replies and confirmed changes to guest snapshots."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


CORE = Path(__file__).resolve().parents[1]
RP = CORE / "src/server/game/RolePlay"


def snapshot_functions():
    """Compile the snapshot path from the server without linking map and session services."""
    scene = (RP / "RoleplayCollectionHomeScene.cpp").read_text(encoding="utf-8")
    visits = (RP / "RoleplayProperty.cpp").read_text(encoding="utf-8")

    def body(source, signature):
        start = source.index(signature)
        depth = 0
        for i in range(source.index("{", start), len(source)):
            depth += (source[i] == "{") - (source[i] == "}")
            if not depth:
                return source[start:i + 1]
        raise ValueError(signature)

    return "\n".join((
        "namespace RpsCollection::HomeScene {", "struct Access {",
        body(scene, "static uint64 Id("), body(scene, "static void Apply("), "};",
        body(scene, "bool Property("), body(scene, "uint64 DbId("), body(scene, "bool Independent("),
        body(scene, "bool Matches("), body(scene, "void Mirror("), "}",
        body(visits, "void RpsProperty::Guest::SyncDecor("),
    ))


PROBE = r"""
#include "AsyncCallbackProcessor.h"
#include "UniqueTrackablePtr.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionWorld.h"
#include <algorithm>
#include <cassert>
#include <format>
#include <map>

namespace Trinity {
    template<class... T> std::string StringFormat(std::string_view f, T... args) {
        return std::vformat(f,std::make_format_args(args...));
    }
}
namespace GameTime { uint64 GetGameTime() { return 100; } }
enum class HighGuid { Player };
struct ObjectGuid {
    uint64 id = 0;
    template<HighGuid Type> static ObjectGuid Create(uint64 guid) {
        static_assert(Type == HighGuid::Player);
        return {guid};
    }
    bool IsEmpty() const { return id == 0; }
    uint64 GetCounter() const { return id; }
    auto operator<=>(ObjectGuid const&) const = default;
};
struct Player {
    uint64 id;
    uint32 instance = 93;
    bool admitted = true;
    std::vector<std::string> messages;
    Trinity::unique_trackable_ptr<Player> login{this,[](Player*){}};
    explicit Player(uint64 value) : id(value) {}
    ObjectGuid GetGUID() const { return {id}; }
    Trinity::unique_weak_ptr<Player> GetWeakPtr() const { return login; }
    void relog() { login.reset(this,[](Player*){}); } // same address, GUID and instance
    uint32 GetInstanceId() const { return instance; }
    Player* GetSession() { return this; }
    bool IsPropertyGuest() const { return id == 202; }
    uint32 GetBattlenetAccountId() const { return IsPropertyGuest() ? 49 : 42; }
    bool CheckHousingDecorThrottle() const { return true; }
} owner{101}, guest{202}, sibling{102};
struct ChatHandler {
    Player* player;
    void SendSysMessage(std::string const& msg) { player->messages.push_back(msg); }
};
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) { return id.id == 101 ? &owner : &guest; }
}
namespace RpsProperty {
    struct SceneWrite {};
    std::weak_ptr<SceneWrite> ticket;
    auto TrackWrite(uint64) { auto lock = std::make_shared<SceneWrite>(); ticket = lock; return lock; }
}
struct Field { uint64 value; uint64 GetUInt64() const { return value; } };
struct Rows {
    std::vector<std::array<Field,3>> data;
    size_t i = 0;
    Field* Fetch() { return data.at(i).data(); }
    bool NextRow() { return ++i < data.size(); }
};
using QueryResult = std::shared_ptr<Rows>;
struct Read {
    std::function<void(QueryResult)> done;
    Read&& WithCallback(auto fn) { done = fn; return std::move(*this); }
};
struct {
    std::string sql;
    QueryResult reply;
    bool ready = false;
    Read AsyncQuery(char const* query) { sql = query; ready = false; return {}; }
} CharacterDatabase;
bool InvokeAsyncCallbackIfReady(Read& read) {
    if (!CharacterDatabase.ready) return false;
    read.done(CharacterDatabase.reply); return true;
}
using QueryCallbackProcessor = AsyncCallbackProcessor<Read>;
enum HousingResult { HOUSING_RESULT_SUCCESS };
constexpr uint32 HOUSE_INTERIOR_MAP_ID = 5001, DECOR_SOURCE_STANDARD = 0;
struct Housing {
    struct PlacedDecor {
        ObjectGuid Guid{123}, RoomGuid{14}, ParentDecorGuid, PetGuid;
        uint32 DecorEntryId = 70, SourceType = DECOR_SOURCE_STANDARD;
        std::string SourceValue = "RPS_COLLECTION";
        bool Locked = false, PetFlag = false;
        std::array<uint32,3> DyeSlots{1,2,3};
        float PosX = 1;
    };
    Player* owner = nullptr;
    uint32 account = 42;
    uint64 property = 81;
    ObjectGuid houseGuid{88};
    int recalcs = 0;
    std::map<ObjectGuid,PlacedDecor> _placedDecor;
    auto GetOwner() const { return owner; }
    auto GetPropertySnapshotAccount() const { return account; }
    uint64 GetPropertyId() const { return property; }
    uint32 GetPropertyMapId() const { return HOUSE_INTERIOR_MAP_ID; }
    bool IsCustomPropertyInterior() const { return false; }
    ObjectGuid GetHouseGuid() const { return houseGuid; }
    ObjectGuid GetOwnerGuid() const { return {101}; }
    uint64 GetDecorDbId(ObjectGuid guid) const { return guid.GetCounter(); }
    bool GetRoom(ObjectGuid guid) const { return guid.id == 14; }
    auto const& GetPlacedDecorMap() const { return _placedDecor; }
    PlacedDecor const* GetPlacedDecor(ObjectGuid guid) const {
        auto it = _placedDecor.find(guid);
        return it == _placedDecor.end() ? nullptr : &it->second;
    }
    void RecalculateBudgets() { ++recalcs; }
} house;

#include "RoleplayPropertyGuest.h"
#include "RoleplayCollectionHomeScene.h"
struct RpsPropertyState {
    struct Visit {
        uint64 PropertyId = 81, UnitId = 17;
        uint32 Generation = 6;
        bool Guest = true, Preview = false;
    } Admission;
    uint64 Loading = 0, Active = 81;
    bool Attached = true, Revoked = false;
    std::unique_ptr<Housing> GuestScene = std::make_unique<Housing>();
};
std::map<ObjectGuid,std::weak_ptr<RpsPropertyState>> Sessions;

#include "RoleplayCollectionGuest.cpp"
namespace RpsWorldDecor::Store { bool Writable() { return true; } }
namespace RpsCollection {
    Scope address{Area::House,81,5001,6,0,1,17};
    Ledger ledger;
    bool closed = false, reserved = false, acceptWrite = true, editorEnabled = true;
    int refreshes = 0;
    uint32 expectedMinutes = 5;
    std::function<void(bool)> writeDone, moveDone;
    bool IsWorldThread() { return true; }
    bool HomesEnabled() { return true; }
    bool GuestMoveEnabled() { return true; }
    bool GuestEditorEnabled() { return editorEnabled; }
    void GuestEditor::Changed(ObjectGuid recipient, uint64 property) {
        assert(!reserved && recipient == guest.GetGUID() && property == 81);
        ++refreshes;
    }
    Ledger const& World::Inventory() { return ledger; }
    bool HomeAccess::Resolve(Player& p, Scope& location, std::string&) {
        location = address; return p.admitted && !closed && !p.IsPropertyGuest();
    }
    Housing const* GuestAccess::Resolve(Player& p, Scope& location, std::string&) {
        location = address; return p.admitted && !closed && p.IsPropertyGuest() ? &house : nullptr;
    }
    bool GuestAccess::Recipient(Player&, uint64 id, Scope const&, std::string&) {
        return guest.admitted && id == guest.id;
    }
    bool Home::Managed(uint64 property, uint64 object) { return property == 81 && object == 123; }
    bool Home::Pending(uint64) { return reserved; }
    bool Home::ReserveGrant(uint64 property, uint64 object) {
        assert(!reserved && Home::Managed(property,object));
        reserved = true; return true;
    }
    void Home::FinishGrant(uint64 property, uint64 object) {
        assert(reserved && Home::Managed(property,object)); reserved = false;
    }
    void GrantWrite::Update() {}
    bool GrantWrite::Start(Item const& item, uint64 actor, uint64 recipient, uint64 until, bool revoke,
                           std::function<void(bool)> done) {
        assert(reserved && !writeDone && item.Key == 301 && actor == 101 && recipient == 202);
        assert(until == (revoke ? 0u : 100u + expectedMinutes*60));
        if (acceptWrite) writeDone = std::move(done);
        return acceptWrite;
    }
    bool Home::GuestMove(Player& p, uint64 key, Grant const& grant, uint64 revision, Callback done, std::string&) {
        assert(!moveDone && &p == &guest && key == 301 && grant.ItemKey == key && grant.Character == 202);
        assert(grant.Location == address && grant.Until == 400 && revision == 77);
        moveDone = std::move(done); return true;
    }
}
#include "snapshot.inc"
using namespace RpsCollection;
std::string error;
void deliver(std::initializer_list<std::array<Field,3>> rows) {
    CharacterDatabase.reply = rows.size() ? std::make_shared<Rows>(Rows{rows}) : nullptr;
    CharacterDatabase.ready = true;
    Guest::Update();
}

void edits() {
    assert(!Guest::Allow(sibling,301,202,5,error)); // same account, different placer
    assert(!Guest::Allow(owner,301,203,5,error));
    assert(!Guest::Allow(owner,301,202,0,error) && !Guest::Allow(owner,301,202,10081,error));
    assert(Guest::Allow(owner,301,202,5,error) && reserved && !RpsProperty::ticket.expired());
    assert(!Guest::Deny(owner,301,202,error) && !refreshes);
    std::exchange(writeDone,{})(true);
    assert(!reserved && RpsProperty::ticket.expired() && owner.messages.size() == 1 && refreshes == 1);
    guest.admitted = false;
    assert(!Guest::Allow(owner,301,202,5,error));
    assert(Guest::Deny(owner,301,202,error)); // revocation works after departure
    owner.relog();
    std::exchange(writeDone,{})(true);
    assert(!reserved && owner.messages.size() == 1 && refreshes == 2);
    assert(Guest::Deny(owner,301,202,error));
    std::exchange(writeDone,{})(false); // refresh even when the receipt failed
    assert(!reserved && refreshes == 3 && owner.messages.size() == 2);
    acceptWrite = false;
    assert(!Guest::Deny(owner,301,202,error) && !reserved && RpsProperty::ticket.expired());
    assert(refreshes == 3);
    acceptWrite = true;
    editorEnabled = false;
    assert(Guest::Deny(owner,301,202,error));
    std::exchange(writeDone,{})(true);
    assert(!reserved && refreshes == 3 && owner.messages.size() == 3);
    guest.admitted = true;
    for (uint32 minutes : {1u,10080u}) {
        expectedMinutes = minutes;
        assert(Guest::Allow(owner,301,202,minutes,error) && reserved);
        std::exchange(writeDone,{})(true);
        assert(!reserved);
    }
}

void lists() {
    assert(!Guest::List(guest,0,error) && Guest::List(guest,1,error));
    assert(CharacterDatabase.sql.find("g.characterGuid=202") != std::string::npos);
    assert(!Guest::Move(guest,301,error)); // one outstanding read per character
    deliver({{{301,202,400}},{{301,999,400}},{{301,202,100}}});
    assert(guest.messages.size() == 2 && guest.messages.back().find("301") != std::string::npos);
    assert(guest.messages.back().find("202") != std::string::npos && guest.messages.back().find("999") == std::string::npos);
    assert(Guest::List(owner,1,error));
    assert(CharacterDatabase.sql.find("g.characterGuid=") == std::string::npos);
    deliver({{{301,202,400}},{{301,999,400}}});
    assert(owner.messages.size() == 2);
    assert(Guest::List(guest,1,error));
    guest.relog(); deliver({{{301,202,400}}});
    assert(guest.messages.size() == 2);
}

void delayedMove() {
    assert(!Guest::Move(owner,301,error));
    auto begin = [] {
        assert(Guest::Move(guest,301,error));
        assert(CharacterDatabase.sql.find("g.itemId=301 AND g.characterGuid=202") != std::string::npos);
        Guest::Update(); assert(!moveDone);
    };
    auto reply = [] { deliver({{{400,77,0}}}); };
    begin(); guest.relog(); reply(); assert(!moveDone);
    begin(); ++guest.instance; reply(); assert(!moveDone);
    begin(); closed = true; reply(); assert(!moveDone); closed = false;
    begin(); ++address.Generation; reply(); assert(!moveDone); --address.Generation;
    assert(guest.messages.empty());
    begin(); deliver({}); // permission revoked before the read completed
    assert(!moveDone && guest.messages.size() == 1);
    begin();
    Item newer = *ledger.Find(301); ++newer.Revision; ++newer.Placed->Position.X;
    assert(ledger.Begin(newer,8)); ledger.Finish(301,true);
    reply(); assert(!moveDone && guest.messages.size() == 2);
    begin(); reply(); assert(moveDone);
    guest.admitted = false;
    std::exchange(moveDone,{})(true);
    assert(guest.messages.size() == 2);
}

void mirrors() {
    auto visit = [] {
        auto state = std::make_shared<RpsPropertyState>();
        Sessions.emplace(ObjectGuid{Sessions.size()+1},state);
        return state;
    };
    auto active = visit(), entering = visit(), loading = visit();
    // Both SELECT and the subsequent admission commit use Loading. Only
    // the latter has a snapshot, and the visitor is not attached yet.
    for (auto state : {loading,entering}) {
        state->Loading = 81; state->Active = 0; state->Attached = false;
    }
    loading->GuestScene.reset();
    visit(); // expired session
    std::array<std::shared_ptr<RpsPropertyState>,10> excluded;
    for (auto& state : excluded) state = visit();
    ++excluded[0]->Admission.Generation;
    ++excluded[1]->Admission.UnitId;
    ++excluded[2]->Admission.PropertyId;
    excluded[3]->Admission.Preview = true;
    excluded[4]->Admission.Guest = false;
    excluded[5]->Revoked = true;
    excluded[6]->GuestScene->owner = &owner;
    excluded[7]->GuestScene->account = 0;
    ++excluded[8]->GuestScene->property; // stale snapshot despite matching admission
    excluded[9]->GuestScene->houseGuid = {89};

    auto const SyncDecor = RpsProperty::Guest::SyncDecor;
    HomeScene::Change change{81,123,{},HomeScene::Operation::Place,5001,93,{101},{88},{17,6,{}}};
    auto invalid = change; invalid.Admission.Previewer = {202};
    SyncDecor(invalid);
    invalid = change; invalid.OwnerGuid = {102};
    SyncDecor(invalid);
    invalid = change; ++invalid.MapId;
    SyncDecor(invalid);
    assert(!active->GuestScene->recalcs && !entering->GuestScene->recalcs);
    SyncDecor(change);
    for (auto state : {active,entering})
        assert(state->GuestScene->recalcs == 1 && state->GuestScene->GetPlacedDecor({123}));

    entering->Loading = 0; entering->Active = 81; // worldport pending
    change.Op = HomeScene::Operation::Move;
    change.Decor.PosX = 12;
    invalid = change; ++invalid.Decor.DyeSlots[1];
    SyncDecor(invalid);
    SyncDecor(change);
    for (auto state : {active,entering})
        assert(state->GuestScene->recalcs == 2 && state->GuestScene->_placedDecor.at({123}).PosX == 12);
    change.Op = HomeScene::Operation::Remove;
    SyncDecor(change);
    for (auto state : {active,entering})
        assert(state->GuestScene->recalcs == 3 && state->GuestScene->_placedDecor.empty());
    for (auto state : excluded)
        assert(!state->GuestScene->recalcs && state->GuestScene->_placedDecor.empty());
    assert(!loading->GuestScene);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    Item item;
    item.Key = 301; item.Revision = 8; item.Account = 42; item.Author = 101; item.Decor = 70;
    item.Status = State::Placed; item.Placed = Placement{address,123,101,{1,2,3}};
    assert(ledger.Load({item}));
    std::string_view test = argv[1];
    if (test == "edits") edits();
    else if (test == "lists") lists();
    else if (test == "move") delayedMove();
    else if (test == "mirror") mirrors();
    else return 1;
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class GuestTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Chat", "DatabaseEnv", "GameTime", "Housing", "ObjectAccessor", "ObjectGuid", "Player", "RoleplayProperty",
                     "StringFormat", "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using uint32=std::uint32_t;\nusing uint64=std::uint64_t;\n")
        (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction=void*;\n")
        shutil.copyfile(RP / "RoleplayCollectionGuest.cpp", tmp / "RoleplayCollectionGuest.cpp")
        (tmp / "snapshot.inc").write_text(snapshot_functions(), encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "-I", CORE / "src/common/Utilities", "probe.cpp", RP / "RoleplayServerCollection.cpp",
                        "-o", "probe"], cwd=tmp, check=True)

    def test_owner_grant_and_revoke(self):
        subprocess.run([self.tmp / "probe", "edits"], cwd=self.tmp, check=True)

    def test_list_filters_and_login(self):
        subprocess.run([self.tmp / "probe", "lists"], cwd=self.tmp, check=True)

    def test_delayed_move_requires_same_visit_and_copy(self):
        subprocess.run([self.tmp / "probe", "move"], cwd=self.tmp, check=True)

    def test_confirmed_changes_reach_matching_guests_during_entry(self):
        subprocess.run([self.tmp / "probe", "mirror"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
