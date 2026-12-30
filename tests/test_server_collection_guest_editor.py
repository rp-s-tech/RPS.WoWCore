"""Drive the real guest editor through arrival, grant reads, editing and forced exit."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")

PROBE = r"""
#include "ObjectGuid.h"
#include "RoleplayProperty.h"
#include <cassert>
#include <functional>
#include <map>
#include <memory>

ObjectGuid const ObjectGuid::Empty{};
ObjectGuid makeGuid(uint64 id) {
    ObjectGuid guid;
    guid.SetRawValue(uint64(HighGuid::Player) << 58,id);
    return guid;
}
struct Housing {
    ObjectGuid GetHouseGuid() const { return makeGuid(81); }
} scene;
constexpr int HOUSING_RESULT_SUCCESS = 0, HOUSING_RESULT_INVALID_INTERACTION = 1;
namespace WorldPackets::Housing {
    struct HousingDecorSetEditModeResponse {
        ObjectGuid HouseGuid, BNetAccountGuid;
        int Result = -1;
        auto* Write() { return this; }
    };
}
struct WorldSession {
    bool throttle = true;
    bool CheckHousingDecorThrottle() const { return throttle; }
    bool PlayerLogout() const { return false; }
    ObjectGuid GetBattlenetAccountGUID() const { return makeGuid(42); }
};
struct ChatHandler {
    explicit ChatHandler(WorldSession*) {}
    void SendSysMessage(char const*) {}
};
struct Player {
    explicit Player(uint64 id) : guid(makeGuid(id)) {}
    ObjectGuid guid;
    RpsProperty::Visit visit{17,81,6,412,false,true};
    uint32 instance = 93;
    bool online = true, gm = false, combat = false, access = true, editing = false;
    WorldSession session;
    std::shared_ptr<Player> login{this, [](Player*) {}};
    std::weak_ptr<Player> GetWeakPtr() const { return login; }
    ObjectGuid GetGUID() const { return guid; }
    bool IsInWorld() const { return online; }
    bool IsBeingTeleported() const { return false; }
    bool IsInCombat() const { return combat; }
    bool IsPropertyGuest() const { return visit.Guest; }
    bool IsPropertyPreview() const { return visit.Preview; }
    uint32 GetInstanceId() const { return instance; }
    uint64 GetActivePropertyId() const { return visit.PropertyId; }
    auto* GetPropertyVisit() const { return &visit; }
    Housing* GetGuestPropertyScene(uint64 id) const { return id == visit.PropertyId ? &scene : nullptr; }
    WorldSession* GetSession() { return &session; }
    std::vector<std::pair<uint32,bool>> replies;
    std::vector<bool> permissions;
    std::vector<int> responses;
    unsigned stops = 0;
    void SendDirectMessage(WorldPackets::Housing::HousingDecorSetEditModeResponse const* packet) {
        assert(packet->HouseGuid == scene.GetHouseGuid() && packet->BNetAccountGuid == session.GetBattlenetAccountGUID());
        responses.push_back(packet->Result);
    }
} guest(201), other(202), owner(101);
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) {
        for (auto* p : {&guest,&other,&owner}) if (p->online && p->guid == id) return p;
        return nullptr;
    }
}

#include "RoleplayCollectionGuestEditor.cpp"

namespace RpsCollection {
    bool enabled = true, pending = false, locksEnabled = true;
    bool IsWorldThread() { return true; }
    bool GuestEditorEnabled() { return enabled; }
    bool GuestEditorLocksEnabled() { return enabled && locksEnabled; }
    WorldMode ResolveWorldMode(Player const& p) { return p.gm ? WorldMode::Service : WorldMode::Personal; }
    bool Home::Pending(uint64) { return pending; }
    Housing const* GuestAccess::Resolve(Player& p, Scope& out, std::string&) {
        auto const& v = p.visit;
        out = {Area::House,v.PropertyId,5001,v.Generation,0,1,v.UnitId};
        return p.access && !pending && !p.gm && v.Guest && !v.Preview ? &scene : nullptr;
    }
    namespace GuestOffers {
        std::map<ObjectGuid,std::function<void(bool)>> reads;
        std::map<ObjectGuid,bool> ready;
        unsigned count = 0;
        bool Request(Player& p, std::function<void(bool)> done) {
            ++count;
            reads[p.guid] = std::move(done);
            return true;
        }
        bool Ready(Player& p) { return ready[p.guid] && p.access; }
        void Drop(ObjectGuid id) { reads.erase(id); ready.erase(id); }
        void finish(Player& p, bool ok) {
            auto read = reads.extract(p.guid);
            assert(!read.empty());
            ready[p.guid] = ok;
            read.mapped()(ok);
        }
        std::function<void()> tick;
        void Update() { if (tick) std::exchange(tick,{})(); }
    }
    namespace GuestPackets {
        std::map<ObjectGuid,unsigned> cleared;
        void Clear(ObjectGuid id) { ++cleared[id]; }
    }
    namespace GuestLocks {
        std::map<ObjectGuid,std::vector<char>> sent;
        std::map<ObjectGuid,unsigned> scans;
        void Refresh(View& view, Player& p, ObjectGuid house, bool revoke) {
            assert(p.visit.Guest && !p.visit.Preview && scene.GetHouseGuid() == house);
            assert(view.RequestId && !p.replies.empty());
            if (!view.Sent) assert(p.replies.back()==std::pair(view.RequestId,true));
            assert(revoke || GuestOffers::Ready(p));
            ++scans[p.guid];
            view.NextCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            if (view.Sent && view.Allowed.empty()==revoke) return;
            sent[p.guid].push_back(revoke ? 'R' : 'L');
            view.Sent=true;
            if (revoke) view.Allowed.clear(); else view.Allowed.insert(makeGuid(101));
        }
    }
    namespace GuestMirror {
        void Permissions(Player& p, ObjectGuid house, bool ok) {
            assert(scene.GetHouseGuid() == house);
            p.permissions.push_back(ok);
        }
        void Reply(Player& p, uint32 id, Housing const* house, bool list) {
            assert(list==bool(id && house && GuestEditorLocksEnabled()));
            p.replies.emplace_back(id,house != nullptr);
        }
    }
    namespace GuestMode {
        bool Set(Player& p, Housing const& house, bool enter) {
            assert(&house == &scene);
            p.editing = enter;
            return true;
        }
        void Stop(Player& p, ObjectGuid house) {
            assert(p.editing && scene.GetHouseGuid() == house);
            p.editing = false;
            ++p.stops;
        }
        ObjectGuid forgotten;
        void Forget(ObjectGuid guest) { forgotten = guest; }
    }
}

int main() {
    using namespace RpsCollection;
    namespace E = GuestEditor;
    namespace Offers = GuestOffers;
    owner.visit.Guest = false;
    auto reply = [](uint32 id, bool ok) {
        assert(!guest.replies.empty() && guest.replies.back() == std::pair(id,ok));
    };
    auto grant = [](Player& p) {
        E::Arrived(p);
        Offers::finish(p,true);
        assert(E::Allowed(p) && E::Handle(p,true) && E::Active(p));
    };
    assert(!E::Handle(owner,true));
    assert(E::Handle(guest,true) && guest.responses.back() == HOUSING_RESULT_INVALID_INTERACTION);
    guest.access = false;
    E::Request(guest,1); reply(1,false);
    guest.access = true;
    enabled = false;
    E::Request(guest,2); reply(2,false);
    enabled = true;
    assert(!Offers::count && guest.permissions.empty());
    E::Arrived(guest);
    E::Request(guest,3); E::Request(guest,4);
    assert(Offers::count == 1 && !E::Allowed(guest) && guest.replies.size() == 2);
    Offers::finish(guest,true);
    assert(guest.replies.size() == 3 && E::Allowed(guest) && !E::Active(guest));
    reply(4,true);
    auto& locks = GuestLocks::sent[guest.guid];
    auto& scans = GuestLocks::scans[guest.guid];
    assert(locks == std::vector<char>{'L'} && E::Visits.at(guest.guid).Locks.RequestId==4);
    E::Request(guest,5); reply(5,true);
    assert(locks.size()==2 && locks.back()=='L' && E::Visits.at(guest.guid).Locks.RequestId==5);
    assert(Offers::count == 1 && !E::Allowed(other));

    pending = true;
    E::Request(guest,99); reply(99,false);
    assert(E::Visits.at(guest.guid).Locks.RequestId==5 && locks.size()==2);
    assert(E::Handle(guest,true) && !guest.editing);
    pending = false;
    assert(E::Handle(guest,true) && E::Active(guest));
    assert(locks.size()==2 && scans==3);
    E::Update();
    assert(scans==3); // No per-tick rescan.
    E::Visits.at(guest.guid).Locks.NextCheck = {};
    pending = true;
    E::Update();
    assert(scans==3); // Keep the current list during MOVE.
    pending = false;
    E::Update();
    assert(scans==4 && locks.size()==2);
    auto cleared = GuestPackets::cleared.at(guest.guid);
    // Basic and Expert both send ENTER. A switch must preserve the same editor.
    assert(E::Handle(guest,true) && E::Active(guest));
    assert(GuestPackets::cleared.at(guest.guid) == cleared && !guest.stops);
    assert(E::Handle(guest,false) && !E::Active(guest) && E::Allowed(guest));
    assert(locks.size() == 3 && locks.back() == 'R');
    assert(GuestPackets::cleared.at(guest.guid) == cleared+1 && !guest.editing);
    assert(E::Handle(guest,true) && guest.editing);

    grant(other);
    E::Changed(guest.guid,82);
    assert(E::Active(guest) && E::Active(other));
    E::Changed(guest.guid,81);
    assert(!E::Active(guest) && E::Active(other));
    assert(locks.back() == 'R' && GuestLocks::sent[other.guid].empty()); // Other has no addon handshake.
    Offers::finish(guest,true); // Only the first item was revoked.
    assert(locks.back() == 'L');
    assert(E::Active(guest) && guest.editing && guest.stops == 0);
    E::Changed(guest.guid,81);
    assert(locks.back()=='R'); // Close immediately, before the asynchronous result.
    auto revoked=locks.size();
    Offers::finish(guest,false); // Revoked by owner.
    assert(locks.size()==revoked && locks.back()=='R');
    assert(!guest.permissions.back() && guest.stops == 1 && !guest.editing);
    assert(E::Handle(guest,false) && guest.responses.back() == HOUSING_RESULT_SUCCESS);
    assert(E::Active(other) && other.permissions.size() == 1 && other.replies.empty());
    grant(guest);
    Offers::ready[guest.guid] = false; // Expired.
    E::Update();
    assert(!guest.editing && guest.stops == 2 && !guest.permissions.back());
    grant(guest);
    guest.gm = true;
    E::Update();
    assert(!guest.editing && guest.stops == 3 && !E::Allowed(guest));
    guest.gm = false;
    assert(!E::Allowed(guest));

    E::Request(guest,6);
    auto late = Offers::reads.at(guest.guid);
    E::Leave(guest);
    size_t before = guest.replies.size();
    late(true);
    assert(guest.replies.size() == before && !E::Allowed(guest));
    E::Request(guest,7);
    ++guest.visit.Source;
    Offers::finish(guest,true);
    assert(guest.replies.size() == before && !E::Allowed(guest));
    E::Request(guest,8);
    guest.login.reset(&guest, [](Player*) {});
    E::Update();
    assert(!Offers::reads.contains(guest.guid) && guest.replies.size() == before);

    E::Request(guest,9);
    E::Visits.at(guest.guid).Deadline = {}; // Advance only this request's deadline.
    E::Update();
    reply(9,false);
    assert(!Offers::reads.contains(guest.guid) && !E::Allowed(guest));
    E::Request(guest,10);
    E::Visits.at(guest.guid).Deadline = {};
    Offers::tick = [] { if (Offers::reads.contains(guest.guid)) Offers::finish(guest,true); };
    E::Update();
    reply(10,false);
    assert(!E::Allowed(guest));

    E::Request(guest,11);
    Offers::finish(guest,false);
    reply(11,false);
    assert(!E::Allowed(guest));
    grant(guest);
    ++guest.visit.Source;
    before = guest.responses.size();
    assert(E::Handle(guest,false) && !guest.editing && guest.stops == 4);
    assert(guest.responses.size() == before); // GuestMode::Stop owns the forced exit reply.
    grant(guest);
    E::Leave(guest);
    assert(!guest.editing && !E::Allowed(guest) && E::Active(other));
    other.online = false;
    E::Update();
    assert(GuestMode::forgotten == other.guid && !E::Allowed(other));
    assert(E::Visits.empty() && owner.permissions.empty() && owner.replies.empty() && owner.responses.empty());
    // Permission loss while waiting for native entry must revoke the addon list too.
    E::Request(guest,12);
    Offers::finish(guest,true);
    assert(locks.back()=='L' && !E::Active(guest));
    E::Leave(guest);
    assert(locks.back()=='R');
    auto end=locks.size();
    locksEnabled=false;
    E::Request(guest,13);
    Offers::finish(guest,true);
    reply(13,true);
    assert(E::Handle(guest,true) && E::Active(guest));
    E::Update();
    E::Leave(guest);
    assert(locks.size()==end);
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class GuestEditorTest(unittest.TestCase):
    def test_registration_access_and_late_reads(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("Chat", "Housing", "HousingPackets", "ObjectAccessor", "Player", "WorldSession"):
                (tmp / (name + ".h")).touch()
            (tmp / "Position.h").write_text("#pragma once\nstruct Position {};\n")
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            includes = (GAME / "RolePlay", GAME / "Entities/Object", SRC / "common", SRC / "common/Utilities",
                        SRC / "server/database/Database")
            if Path(COMPILER).name.lower() == "cl.exe":
                flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
            else:
                flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
            subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe.exe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
