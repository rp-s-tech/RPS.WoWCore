"""Exercise the permanent GO editor and spawn lock with controlled world and write callbacks."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
RP = GAME / "RolePlay"

PROBE = r"""
#include "RoleplayCollectionGoEdit.h"
#include "QuaternionData.h"
#include <cassert>
#include <cmath>

using Row = RpsCollection::GoEdit::Row;
std::string replies;
unsigned publishErrors = 0;
#define TC_LOG_ERROR(...) (++publishErrors)
bool QuaternionData::isUnit() const { return std::abs(x*x+y*y+z*z+w*w-1) < 1e-5f; }
namespace Trinity {
    bool IsValidMapCoord(float x, float y, float z) { return std::isfinite(x+y+z); }
}
struct ObjectGuid {
    uint64 value = 0;
    uint64 GetCounter() const { return value; }
    bool operator==(ObjectGuid const&) const = default;
};
struct Position { float X, Y, Z; };
struct GameObject {} source;
constexpr int HOUSING_RESULT_SUCCESS = 1;
namespace WorldPackets::Housing {
    struct HousingDecorLockResponse {
        ObjectGuid DecorGuid, PlayerGuid;
        int Result = 0;
        bool Locked = true, Field_17 = false;
        auto* Write() { return this; }
    };
}
struct WorldSession {};
struct Player : WorldSession {
    bool online = true, gm = true, loaded = true;
    uint64 serial = 10, epoch = 0;
    ObjectGuid GetGUID() const { return {77}; }
    bool IsInWorld() const { return online; }
    Position GetPosition() const { return {}; }
    Player* GetMap() { return this; }
    bool IsGridLoaded(float, float) const { return loaded; }
    Player* GetSession() { return this; }
    bool PlayerLogout() const { return !online; }
    void SendPacket(WorldPackets::Housing::HousingDecorLockResponse const* p) {
        assert(!p->Locked && p->Result == HOUSING_RESULT_SUCCESS && p->PlayerGuid == GetGUID());
        assert(p->DecorGuid.value && !p->Field_17); // First UNLOCK bit wins, even when false.
        replies += " unlock";
    }
} actor;
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) { return actor.online && id == actor.GetGUID() ? &actor : nullptr; }
}

#include "RoleplayCollectionGoEdit.cpp"

constexpr uint32 privateEntry = RpsWorldDecor::Models::FileBase + 7959391;
bool synthetic = false;
unsigned sent = 0;
namespace RpsWorldDecor {
    uint64 SessionId(Player const& p) { return p.serial; }
    uint64 EditorEpoch(Player const& p) { return p.epoch; }
    bool Editing(Player const& p) { return p.epoch != 0; }
    bool CanEdit(Player const& p, Position const& target) { return p.online && target.X <= 30; }
    bool published = false;
    void Models::Send(WorldSession& client, std::span<uint32 const> entries) {
        assert(&client == &actor && synthetic && entries.size() == 1 && entries.front() == privateEntry);
        ++sent;
    }
    void RefreshStorage(Player& p, bool) {
        published = RpsCollection::GoEdit::View(p) != nullptr;
        if (published && synthetic) assert(sent == 1);
    }
    ObjectGuid Render::DecorGuid(uint64 id, uint32 entry) { return {id*100 + entry}; }
    namespace Store {
        bool writable = true;
        uint64 next = 0, reserved = 0;
        bool Writable() { return writable; }
        uint64 Reserve(uint64 owner) { assert(owner == 77 && !reserved); return reserved = ++next; }
        void Release(uint64 owner, uint64 id) { assert(owner == 77 && id && reserved == id); reserved = 0; }
    }
}
namespace RpsCollection {
    bool staff = true, permanent = true;
    bool IsWorldThread() { return true; }
    bool LibraryEnabled() { return staff; }
    bool PermanentGoEnabled() { return permanent; }
    bool CanEditPermanentGo(Player const& p) { return p.gm; }
    namespace GoView {
        bool visible = false, accept = true;
        bool Show(Player&, GameObject&, Row const& row) {
            assert(RpsWorldDecor::published && row.Id && row.Revision == 1);
            return visible = accept;
        }
        void Hide(Player&, uint64) { visible = false; }
        void Drop(uint64, uint64) { assert(!actor.online); visible = false; }
        bool Visible(Player const&, uint64) { return visible; }
    }
    namespace GoSource {
        bool allowed = true, stale = false, apply = true;
        unsigned updates = 0;
        GameObject* Resolve(Player&, uint64 spawn, Row& row, std::string&, bool editing) {
            assert(GoLock::Busy(spawn));
            row.Owner = 77; row.Entry = synthetic ? privateEntry : 70; row.GameObjectEntry = 40; row.Service = true;
            row.GameObjectPairVersion = synthetic ? 0 : (editing && stale ? 2 : 1);
            row.X = 3;
            return allowed ? &source : nullptr;
        }
        bool ApplyCommitted(uint64 spawn, uint32 entry, Row const& from, Row const& to) {
            assert(GoLock::Busy(spawn) && !GoView::visible && entry == 40 && from.X == 3 && to.X == 4);
            ++updates;
            return apply;
        }
    }
    namespace GoWrite {
        unsigned probes = 0;
        bool schema = false, accept = true;
        bool Initialize() { ++probes; return schema; }
        std::function<void(bool)> pending;
        std::optional<bool> result;
        bool Start(uint64 spawn, uint32 entry, Row const& from, Row const& to, std::function<void(bool)> done) {
            assert(!pending && GoLock::Busy(spawn) && entry == 40 && from.X == 3 && to.X == 4);
            assert((from.Entry == privateEntry && from.GameObjectPairVersion == 0) == synthetic);
            if (!accept) return false;
            pending = std::move(done);
            return true;
        }
        void Update() {
            if (!result) return;
            bool committed = *result;
            result.reset();
            auto done = std::exchange(pending, {});
            done(committed);
        }
    }
}

int main() {
    using namespace RpsCollection;
    using namespace GoEdit;
    namespace Stock = RpsWorldDecor::Store;
    std::string error;
    for (bool* option : {&staff, &permanent}) {
        *option = false;
        assert(!Initialize() && !Open(actor,55,error) && !error.empty() && !GoWrite::probes);
        *option = true;
    }
    assert(!Open(actor,55,error) && !GoWrite::probes);
    assert(!Initialize() && !Open(actor,55,error) && GoWrite::probes == 1);
    GoWrite::schema = true;
    assert(Initialize() && Initialize() && GoWrite::probes == 2);
    Stock::writable = false;
    assert(!Open(actor,55,error) && !Stock::next);
    Stock::writable = true;
    GoSource::allowed = false;
    assert(!Open(actor,55,error) && !GoLock::Busy(55));
    GoSource::allowed = true;
    GoView::accept = false;
    assert(!Open(actor,55,error) && !GoLock::Busy(55) && !Stock::reserved && !RpsWorldDecor::published);
    GoView::accept = true;

    auto open = [&] {
        actor.epoch = 0;
        replies.clear();
        assert(Open(actor,55,error) && !Open(actor,55,error) && GoLock::Busy(55));
        Row row = *View(actor);
        auto guid = RpsWorldDecor::Render::DecorGuid(row.Id,row.Entry);
        assert(!Select(actor,row.Id,guid));
        ++actor.epoch;
        assert(Select(actor,row.Id,guid) && !Select(actor,row.Id,{}));
        row.X = 4;
        return row;
    };
    auto done = [](Player&, bool ok) { replies += ok ? "move" : "rollback"; };
    auto enqueue = [&] {
        auto row = open();
        assert(Move(actor,row,done) && !Move(actor,row,done));
        assert(WaitForMove(actor,row.Id,false) && WaitForMove(actor,row.Id,true));
        assert(!WaitForMove(actor,row.Id+1,true) && replies.empty());
    };
    auto finish = [](bool committed, std::string expected) {
        assert(GoLock::Busy(55) && Stock::reserved && GoWrite::pending && replies.empty());
        unsigned before = GoSource::updates;
        GoWrite::result = committed;
        Update();
        assert(GoSource::updates == before + committed && replies == expected);
        assert(!GoLock::Busy(55) && !Stock::reserved && !GoView::visible && !View(actor));
    };
    Row row = open();
    Row bad = row; bad.ParentId = 12; assert(!Move(actor,bad,done));
    bad = row; bad.Scale = NAN; assert(!Move(actor,bad,done));
    bad = row; bad.RotW = 0; assert(!Move(actor,bad,done));
    bad = row; bad.X = 31; assert(!Move(actor,bad,done));
    actor.loaded = false; assert(!Move(actor,row,done)); actor.loaded = true;
    GoSource::stale = true; assert(!Move(actor,row,done)); GoSource::stale = false;
    GoWrite::accept = false;
    assert(!Move(actor,row,done) && !WaitForMove(actor,row.Id,true));
    GoWrite::accept = true;
    assert(Close(actor) && !Close(actor) && !GoLock::Busy(55) && !Stock::reserved);

    enqueue(); finish(true,"move unlock");
    enqueue(); finish(false,"rollback unlock");
    enqueue(); assert(!Close(actor) && !GoView::visible); ++actor.serial; finish(true,"");
    enqueue(); ++actor.epoch; finish(true,"");
    enqueue(); actor.gm = false; Update(); finish(true,""); actor.gm = true;
    enqueue(); actor.online = false; Update(); finish(true,""); actor.online = true;
    GoSource::apply = false; // A confirmed transaction cannot be rolled back by a failed world refresh.
    enqueue(); finish(true,"move unlock"); assert(publishErrors == 1);
    open(); GoView::visible = false; Update();
    assert(!GoLock::Busy(55) && !Stock::reserved && !View(actor));
    assert(!sent);
    synthetic = GoSource::apply = true;
    row = open();
    assert(row.Entry == privateEntry && row.GameObjectPairVersion == 0);
    bad = row; bad.GameObjectPairVersion = 70575; assert(!Move(actor,bad,done));
    bad = row; bad.Entry++; assert(!Move(actor,bad,done));
    synthetic = false; assert(!Move(actor,row,done)); synthetic = true;
    assert(Move(actor,row,done) && WaitForMove(actor,row.Id,false));
    finish(true,"move unlock");
    assert(sent == 1 && !RpsWorldDecor::published);
    sent = 0;
    enqueue(); finish(false,"rollback unlock");
    assert(sent == 1 && !RpsWorldDecor::published);
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20 and ASan/UBSan")
class GoEditTest(unittest.TestCase):
    def test_preview_commit_rollback_and_delayed_unlock(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            for name in ("GameObjectData", "GridDefines", "HousingDefines", "HousingPackets", "Log",
                         "Map", "ObjectAccessor", "ObjectGuid", "Player", "Position", "WorldSession"):
                (tmp / (name + ".h")).touch()
            includes = (RP, GAME / "Entities/GameObject", SRC / "server/database/Database",
                        SRC / "common", SRC / "common/Utilities")
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
                            *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayCollectionGoLock.cpp",
                            "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
