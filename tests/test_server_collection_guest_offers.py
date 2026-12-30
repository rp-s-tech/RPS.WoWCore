"""Exercise guest editor offers with controlled time, visit changes and out-of-order reads."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
RP = GAME / "RolePlay"
OBJECT = GAME / "Entities/Object"

PROBE = r"""
#include "AsyncCallbackProcessor.h"
#include "ObjectGuid.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayProperty.h"
#include <cassert>
#include <format>
#include <map>
#include <memory>

namespace Trinity {
    template<class... T> std::string StringFormat(std::string_view format, T... values) {
        return std::vformat(format,std::make_format_args(values...));
    }
}
namespace GameTime {
    time_t now = 100;
    time_t GetGameTime() { return now; }
}
struct Field {
    uint64 value;
    uint64 GetUInt64() const { return value; }
};
struct Rows {
    std::vector<std::array<Field,4>> rows;
    size_t cursor = 0;
    Field* Fetch() { return rows.at(cursor).data(); }
    bool NextRow() { return ++cursor < rows.size(); }
};
using QueryResult = std::shared_ptr<Rows>;
struct QueryCallback {
    unsigned id;
    std::function<void(QueryResult)> done;
    QueryCallback&& WithCallback(auto fn) { done = fn; return std::move(*this); }
};
struct {
    unsigned issued = 0;
    std::map<unsigned,QueryResult> replies;
    QueryCallback AsyncQuery(std::string const& sql) {
        for (auto predicate : {"g.characterGuid=202","g.scopeId=81","g.unitId=17","g.generation=6","g.actions=1"})
            assert(sql.find(predicate) != std::string::npos);
        return {++issued,{}};
    }
} CharacterDatabase;
bool InvokeAsyncCallbackIfReady(QueryCallback& cb) {
    auto answer = CharacterDatabase.replies.extract(cb.id);
    if (answer.empty()) return false;
    cb.done(answer.mapped());
    return true;
}
using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;

ObjectGuid const ObjectGuid::Empty{};
#include "housing_guid.inc"
ObjectGuid character(uint64 id) {
    ObjectGuid guid;
    guid.SetRawValue(uint64(HighGuid::Player) << 58,id);
    return guid;
}
enum HousingResult {};
struct Housing {
    struct PlacedDecor {
        ObjectGuid Guid;
        uint32 DecorEntryId;
        std::array<uint32,3> DyeSlots;
        std::string SourceValue = "RPS_COLLECTION";
        ObjectGuid ParentDecorGuid{}, PetGuid{};
        bool Locked = false, PetFlag = false;
    };
    std::map<ObjectGuid,PlacedDecor> objects;
    uint32 account = 42;
    uint32 GetPropertySnapshotAccount() const { return account; }
    ObjectGuid GetOwnerGuid() const { return character(101); }
    ObjectGuid GetHouseGuid() const { return ObjectGuid::Create<HighGuid::Housing>(2,3,42,81); }
    auto const& GetPlacedDecorMap() const { return objects; }
    PlacedDecor const* GetPlacedDecor(ObjectGuid guid) const {
        return objects.contains(guid) ? &objects.at(guid) : nullptr;
    }
} house;
struct Player {
    uint64 id = 202;
    uint32 instance = 93;
    RpsProperty::Visit visit{17,81,6,412,false,true};
    std::shared_ptr<Player> login{this, [](Player*) {}};
    std::weak_ptr<Player> GetWeakPtr() const { return login; }
    uint32 GetInstanceId() const { return instance; }
    ObjectGuid GetGUID() const { return character(id); }
    auto* GetPropertyVisit() const { return &visit; }
} guest;
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) { return id == guest.GetGUID() ? &guest : nullptr; }
}
namespace RpsCollection {
    bool enabled = true, admitted = true;
    bool GuestEditorEnabled() { return enabled; }
    bool IsWorldThread() { return true; }
    Scope scope{Area::House,81,5001,6,0,1,17};
    namespace Home {
        bool busy = false;
        bool Pending(uint64) { return busy; }
        bool Managed(uint64 property, uint64 object) { return property == 81 && object; }
    }
    namespace GuestAccess {
        Housing const* Resolve(Player&, Scope& out, std::string&) {
            out = scope;
            return admitted && !Home::Pending(out.Scene) ? &house : nullptr;
        }
    }
    namespace HomeScene {
        uint64 DbId(Housing const&, ObjectGuid guid) { return guid.GetRawValue(0); }
    }
    namespace World {
        Ledger ledger;
        Ledger const& Inventory() { return ledger; }
    }
}
namespace RpsWorldDecor::Store { bool Writable() { return true; } }

#include "RoleplayCollectionGuestOffers.cpp"

int main() {
    using namespace RpsCollection;
    namespace Offers = GuestOffers;
    auto make = [](uint64 key, uint64 id) {
        Item item;
        item.Key = key; item.Account = 42; item.Author = 101; item.Decor = 70;
        item.Status = State::Placed; item.Revision = 8; item.Colors = {31,0,45};
        auto& placement = item.Placed.emplace();
        placement.Location = scope; placement.Object = id; placement.Placer = 101;
        auto guid = ObjectGuid::Create<HighGuid::Housing>(1,3,item.Decor,id);
        house.objects.emplace(guid,Housing::PlacedDecor{guid,item.Decor,item.Colors});
        return std::pair{item,guid};
    };
    // Same visible model, dyes and truncated counter, distinct 64-bit object IDs.
    uint64 const id = (uint64(1) << 63) + 71;
    auto [first,guid] = make(301,id);
    auto [second,twin] = make(302,71);
    assert(guid != twin && guid.GetCounter() == twin.GetCounter());
    assert(World::ledger.Load({first,second}));
    std::vector<bool> results;
    auto request = [&] {
        return Offers::Request(guest,[&](bool ok) { results.push_back(ok); });
    };
    auto begin = [&] {
        assert(request());
        return CharacterDatabase.issued;
    };
    auto answer = [&](unsigned query, uint64 key, uint64 object, uint64 until = 200) {
        QueryResult reply;
        if (key) {
            reply = std::make_shared<Rows>();
            reply->rows.push_back({Field{key},Field{until},Field{9},Field{object}});
        }
        CharacterDatabase.replies.emplace(query,reply);
        Offers::Update();
    };
    enabled = false;
    assert(!request() && !CharacterDatabase.issued && results.empty());
    enabled = true;
    auto old = begin();
    Offers::Drop(guest.GetGUID());
    answer(old,301,id);
    assert(results.empty() && !Offers::Ready(guest));
    old = begin();
    auto current = begin();
    answer(current,301,id);
    answer(old,302,71);
    assert(results == std::vector<bool>{true} && Offers::Ready(guest));
    assert(Offers::Movable(guest) == GuidUnorderedSet{guid});
    auto offer = Offers::Resolve(guest,guid);
    assert(offer && offer->Permission.ItemKey == 301 && offer->Permission.Character == 202);
    assert(offer->Revision == 9 && offer->Permission.Until == 200 && offer->Permission.Location == scope);
    assert(offer->ItemRevision == first.Revision);
    assert(!Offers::Resolve(guest,twin));
    assert(!Offers::Resolve(guest,ObjectGuid::Create<HighGuid::Housing>(1,4,70,id)));
    assert(!Offers::Resolve(guest,ObjectGuid::Create<HighGuid::Housing>(1,3,71,id)));
    Player intruder;
    intruder.id = 203;
    assert(!Offers::Ready(intruder) && !Offers::Resolve(intruder,guid));
    auto& decor = house.objects.at(guid);
    auto snapshot = decor;
    auto denied = [&] { assert(!Offers::Resolve(guest,guid) && !Offers::Movable(guest).contains(guid)); };
    decor.DyeSlots[1] = 51; denied(); decor = snapshot;
    decor.Locked = true; denied(); decor = snapshot;
    decor.ParentDecorGuid = twin; denied(); decor = snapshot;
    decor.SourceValue.clear(); denied(); decor = snapshot;
    ++house.account; denied(); --house.account;
    admitted = false; denied(); admitted = true;

    // The guest may keep the editor open while an accepted MOVE is pending.
    // The item changes revision, the matching grant keeps its own revision.
    Item moved = first;
    ++moved.Revision;
    moved.Placed->Position.X = 7;
    assert(World::ledger.Begin(moved,first.Revision));
    denied();
    Home::busy = true;
    assert(Offers::Ready(guest) && !request());
    denied();
    World::ledger.Finish(first.Key,true);
    Home::busy = false;
    assert(Offers::Resolve(guest,guid).value().Revision == 9);
    assert(Offers::Resolve(guest,guid).value().ItemRevision == moved.Revision);
    GameTime::now = 200;
    assert(!Offers::Resolve(guest,guid) && !Offers::Ready(guest));

    results.clear();
    old = begin();
    ++guest.visit.Source;
    answer(old,301,id,300);
    assert(results.empty() && !Offers::Ready(guest));
    old = begin();
    guest.login.reset(&guest, [](Player*) {});
    answer(old,301,id,300);
    assert(results.empty() && !Offers::Ready(guest));
    old = begin();
    ++guest.instance;
    answer(old,301,id,300);
    assert(results.empty() && !Offers::Ready(guest));
    answer(begin(),301,id,200); // Expired while waiting for the database.
    assert(results == std::vector<bool>{false} && !Offers::Ready(guest));
    answer(begin(),301,71,300); // Grant and scene row refer to different copies.
    assert(!results.back() && !Offers::Resolve(guest,guid) && !Offers::Resolve(guest,twin));
    auto both = std::make_shared<Rows>();
    both->rows.push_back({Field{301},Field{250},Field{9},Field{id}});
    both->rows.push_back({Field{302},Field{300},Field{7},Field{71}});
    CharacterDatabase.replies.emplace(begin(),both);
    Offers::Update();
    assert(Offers::Resolve(guest,guid).value().Permission.ItemKey == 301);
    auto another = Offers::Resolve(guest,twin).value();
    assert(another.Permission.ItemKey == 302 && another.Revision == 7);
    assert(Offers::Movable(guest).size() == 2);
    GameTime::now = 250;
    assert(Offers::Ready(guest) && Offers::Movable(guest) == GuidUnorderedSet{twin});
    assert(!Offers::Resolve(guest,guid) && Offers::Resolve(guest,twin));
    auto remaining = std::make_shared<Rows>();
    remaining->rows.push_back({Field{302},Field{300},Field{7},Field{71}});
    CharacterDatabase.replies.emplace(begin(),remaining);
    Offers::Update();
    assert(Offers::Ready(guest) && !Offers::Resolve(guest,guid) && Offers::Resolve(guest,twin));
    old = begin();
    assert(!Offers::Ready(guest) && !Offers::Resolve(guest,twin));
    answer(old,0,0); // Grant revoked, no active result.
    assert(!results.back() && !Offers::Ready(guest) && !Offers::Resolve(guest,guid));

    answer(begin(),301,id,0); // No expiry, but returning the copy still ends access.
    assert(Offers::Resolve(guest,guid));
    Item stored = moved;
    ++stored.Revision;
    stored.Status = State::Stored;
    stored.Placed.reset();
    assert(World::ledger.Begin(stored,moved.Revision));
    World::ledger.Finish(stored.Key,true);
    denied();
    moved.Revision = stored.Revision + 1;
    moved.Placed->Object = id + 1;
    assert(World::ledger.Begin(moved,stored.Revision));
    World::ledger.Finish(moved.Key,true);
    assert(!Offers::Ready(guest) && !Offers::Resolve(guest,guid));
    house.objects.erase(guid);
    auto replacement = ObjectGuid::Create<HighGuid::Housing>(1,3,70,id+1);
    snapshot.Guid = replacement;
    house.objects.emplace(replacement,snapshot);
    assert(!Offers::Resolve(guest,replacement));
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class GuestOffersTest(unittest.TestCase):
    def test_exact_grants_and_cancelled_reads(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("DatabaseEnv", "GameTime", "Housing", "ObjectAccessor", "Player", "StringFormat", "WorldSession"):
                (tmp / (name + ".h")).touch()
            (tmp / "Position.h").write_text("#pragma once\nstruct Position {};\n")
            (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction = int;\n")
            source = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
            start = source.index("ObjectGuid ObjectGuidFactory::CreateHousing(")
            (tmp / "housing_guid.inc").write_text(source[start:source.index("\n}", start) + 2], encoding="utf-8")
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            includes = (RP, OBJECT, SRC / "common", SRC / "common/Utilities")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.",
                            *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayServerCollection.cpp",
                            "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
