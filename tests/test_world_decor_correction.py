"""Drive the real MOVE completion, gesture handlers and correction queue without a map."""

import subprocess
import tempfile
import unittest
from pathlib import Path


if __package__:
    from .housing_packet_probe import COMPILER, RP, build_probe
else:
    from housing_packet_probe import COMPILER, RP, build_probe

PROBE = r"""
#include "ObjectGuid.h"
#include "HousingDefines.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayWorldDecorStore.h"
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>
#define FMT_HEADER_ONLY
#include <fmt/format.h>

#define TC_LOG_DEBUG(...) ((void)0)
using namespace RpsWorldDecor;
using RpsCollection::WorldMode;
struct Position { float X, Y, Z; };
namespace RoleplayLayer { struct Context { uint64 PhaseId = 0; uint32 LayerMask = 1; }; }
namespace Trinity {
    template<class... Args>
    std::string StringFormat(fmt::format_string<Args...> pattern, Args&&... args) {
        return fmt::format(pattern, std::forward<Args>(args)...);
    }
}
struct Player {
    ObjectGuid Guid;
    bool Near = false, Far = false, Logout = false;
    Player() { Guid.SetRawValue(uint64(HighGuid::Player) << 58, 101); }
    ObjectGuid GetGUID() const { return Guid; }
    Player* GetSession() { return this; }
    bool PlayerLogout() const { return Logout; }
    bool IsInWorld() const { return true; }
    bool IsBeingTeleportedNear() const { return Near; }
    bool IsBeingTeleportedFar() const { return Far; }
    uint64 GetActivePropertyId() const { return 0; }
    uint32 GetMapId() const { return 1; }
} actor;
struct ChatHandler { explicit ChatHandler(Player*) {} void SendSysMessage(char const*) {} };
namespace ObjectAccessor { Player* FindConnectedPlayer(ObjectGuid) { return &actor; } }
namespace RpsCollection { WorldMode ResolveWorldMode(Player const&) { return WorldMode::Personal; } }

std::string events, scaleReply;
namespace RpsWorldDecor {
    namespace Store {
        Record row;
        bool busy = false;
        Record const* Lookup(uint64 id) { return row.Id == id ? &row : nullptr; }
        bool GroupingEnabled() { return true; }
        bool Pending(uint64) { return busy; }
        std::vector<uint64> Children(uint64) { return {42}; }
    }
    namespace Render {
        bool preview = false, ready = true;
        void Refresh(uint64) {}
        ObjectGuid DecorGuid(uint64 id, uint32 entry) {
            ObjectGuid guid;
            guid.SetRawValue(entry, id);
            return guid;
        }
        uint64 Id(ObjectGuid guid) { return guid.GetRawValue(0); }
        bool HasPreview(uint64) { return preview; }
        void EndPreview(Player&, uint64) { preview = false; }
        bool ResyncRejected(Player&, uint64 id) {
            assert(id == Store::row.Id);
            if (!ready) return false;
            events += 'P';
            return true;
        }
    }
    #include "state.inc"
    bool Inside(Position, Position) { return true; }
    bool OwnsSupport(uint64, Session const&) { return true; }
    bool PreviewEnabled() { return true; }
    std::string GestureTicket(Session const&) { return "ticket"; }
    void SendPlotMessage(Player& player, std::string const& body) {
        if (body.starts_with("R|")) {
            assert(&player == &actor && scaleReply.empty());
            events += 'R';
            scaleReply = body;
        }
    }
    void ReleaseSupport(Player&, uint64 = 0);
    void ResumeGesture(Player&) {} // Input can arrive before a preview can be created.
    #include "gestures.inc"
    #include "correction.inc"
    void ReturnToStorage(uint64, ObjectGuid, uint32, uint64) {}
    void RefreshStorage(Player&) {}
    void RetireAfterAck(Player&, ObjectGuid) {}
    bool SyncRemoval(Player const&) { return false; }
    namespace Actions {
        namespace Packets {
            struct HousingDecorMove { float Scale; bool IsBasicMove; };
            struct HousingDecorPlace {};
            struct HousingDecorMoveResponse {};
            struct HousingDecorPlaceResponse {};
            struct HousingDecorRemoveResponse {};
        }
        template<class Response>
        void Reply(Player&, ObjectGuid, HousingResult result, bool = false) {
            events += result == HOUSING_RESULT_SUCCESS ? 'S' : 'E';
        }
        void ReplyLock(Player&, ObjectGuid, HousingResult, bool, bool) { events += 'U'; }
        #include "completion.inc"
        void rejectMove(float scale, bool basic = false) {
            using Packet = Packets::HousingDecorMove;
            using Response = Packets::HousingDecorMoveResponse;
            Packet packet{scale, basic};
            Player& player = actor;
            uint64 const id = Store::row.Id;
            ObjectGuid const decor = Render::DecorGuid(id, Store::row.Entry);
            #include "capture.inc"
            #include "reject.inc"
            assert(reject(HOUSING_RESULT_DB_ERROR));
        }
    }
}

Session& state = Sessions[101];
void tick() {
    Player* p = &actor;
    #include "retry.inc"
}
auto submit(float scale = 1.0f) {
    return Actions::Completion<Actions::Packets::HousingDecorMoveResponse>(actor, Render::DecorGuid(41, 70),
        false, false, TakeScaleGesture(actor, 41, scale));
}
void setup() {
    actor = {};
    events.clear();
    scaleReply.clear();
    Render::ready = true;
    ResyncOnReject = true;
    state = {};
    state.Editor = true;
    state.Mode = HOUSING_EDITOR_MODE_EXPERT_DECOR;
    state.Serial = 5;
    state.EditorEpoch = 8;
    state.Map = 1;
    Store::row = {};
    Store::row.Id = 41;
    Store::row.Owner = 101;
    Store::row.Entry = 70;
    Store::row.Map = 1;
    Store::row.Revision = 3;
    assert(SelectSupport(actor, 41, false));
}
void resize() {
    setup();
    Store::row.Scale = 0.75f;
    HandleGesture(actor, state, "ticket|3|1");
    HandleGesture(actor, state, "ticket|3|0");
}
int main() {
    auto& row = Store::row;
    // ACK and the deferred UNLOCK precede the pose, even for an async failure.
    setup();
    Actions::PendingMoves[Render::DecorGuid(41, 70)] = {actor.Guid, state.Serial, state.EditorEpoch, false};
    submit()(false, row);
    tick();
    assert(events == "EUP" && Actions::PendingMoves.empty());

    for (bool unlock : {false, true}) {
        setup();
        HandleGesture(actor, state, "ticket|3|1");
        submit()(false, row);
        tick();
        assert(events == "E" && state.Corrections.size() == 1);
        if (unlock) ReleaseSupport(actor, 41);
        else HandleGesture(actor, state, "ticket|3|0");
        tick();
        tick();
        assert(events == "EP" && state.Corrections.empty());
    }
    // A newer lock or BEGIN supersedes an old write even if already released.
    for (bool lock : {false, true}) {
        setup();
        auto late = submit();
        if (lock) assert(SelectSupport(actor, 41, false));
        else HandleGesture(actor, state, "ticket|4|1");
        ReleaseSupport(actor, 41);
        late(false, row);
        tick();
        assert(events == "E" && state.Corrections.empty());
    }
    for (auto version : {&state.Serial, &state.EditorEpoch}) {
        setup();
        auto late = submit();
        ++*version;
        late(false, row);
        assert(events.empty() && state.Corrections.empty());
    }
    for (bool* blocked : {&actor.Far, &actor.Logout}) {
        setup();
        auto late = submit();
        *blocked = true;
        late(false, row);
        assert(events.empty() && state.Corrections.empty());
    }
    for (bool* blocked : {&actor.Near, &Render::preview, &Store::busy}) {
        setup();
        HandleGesture(actor, state, "ticket|1|1");
        FinishGesture(actor, 41);
        auto late = submit();
        *blocked = true;
        late(false, row);
        tick();
        assert(events == "E" && state.Corrections.size() == 1);
        ReleaseSupport(actor, 41);
        *blocked = false;
        tick();
        assert(events == "EP" && state.Corrections.empty());
    }
    for (auto version : {&row.Revision, &state.EditorEpoch, &state.Input}) {
        setup();
        actor.Near = true;
        submit()(false, row);
        assert(state.Corrections.size() == 1);
        ++*version;
        actor.Near = false;
        tick();
        assert(events == "E" && state.Corrections.empty());
    }

    // Both synchronous and deferred rejects send the committed scale only
    // after the private pose. The same ticket may have more than one gesture.
    resize();
    Actions::rejectMove(1.5f);
    assert(events == "EPR" && scaleReply == "R|5|8|41|1|3|0.75000000");
    Actions::rejectMove(1.5f);
    assert(events == "EPREP");
    resize();
    HandleGesture(actor, state, "ticket|4|1");
    Actions::rejectMove(1.5f);
    assert(events == "EPR" && scaleReply == "R|5|8|41|1|4|0.75000000");
    resize();
    Render::ready = false;
    submit(1.5f)(false, row);
    tick();
    assert(events == "E" && state.Corrections.size() == 1);
    Render::ready = true;
    tick();
    tick();
    assert(events == "EPR" && scaleReply == "R|5|8|41|1|3|0.75000000");
    resize();
    submit(1.5f)(true, row);
    assert(events == "S");
    resize();
    ResyncOnReject = false;
    Actions::rejectMove(1.5f);
    assert(events == "E" && state.Corrections.empty());

    // No hint for Basic, a different support, unchanged scale, or an END
    // received without BEGIN. The normal pose correction still applies.
    resize();
    assert(!TakeScaleGesture(actor, 42, 1.5f));
    Actions::rejectMove(1.5f, true);
    assert(events == "EP");
    for (float scale : {0.0f, 0.75f, std::numeric_limits<float>::quiet_NaN()}) {
        resize();
        Actions::rejectMove(scale);
        assert(events == "EP");
    }
    resize();
    row.Scale = 5.0f;
    Actions::rejectMove(6.0f);
    assert(events == "EP");
    resize();
    HandleGesture(actor, state, "ticket|4|0");
    Actions::rejectMove(1.5f);
    assert(events == "EP");

    // The rejection is still owed, but a retired selection or mode change
    // cannot update a new slider. A newer BEGIN supersedes the whole retry.
    for (bool unlock : {false, true}) {
        resize();
        auto late = submit(1.5f);
        if (unlock) ReleaseSupport(actor, 41);
        else state.Mode = HOUSING_EDITOR_MODE_NONE;
        late(false, row);
        assert(events == "EP");
    }
    resize();
    Render::ready = false;
    submit(1.5f)(false, row);
    HandleGesture(actor, state, "ticket|4|1");
    HandleGesture(actor, state, "ticket|4|0");
    Render::ready = true;
    tick();
    assert(events == "E" && state.Corrections.empty());
}
"""


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


@unittest.skipUnless(COMPILER, "Requires C++20")
class WorldCorrectionTest(unittest.TestCase):
    def test_move_rejection_and_deferred_pose(self):
        world = (RP / "RoleplayWorldDecor.cpp").read_text(encoding="utf-8")
        actions = (RP / "RoleplayWorldDecorActions.cpp").read_text(encoding="utf-8")
        files = {
            "DatabaseEnvFwd.h": "#pragma once\nusing CharacterDatabaseTransaction = int;\n",
            "state.inc": section(world, "using Offers =", "bool Allowed(")
            + section(world, "uint64 SessionId(", "ObjectGuid CurrentHouse(")
            + section(world, "bool AcceptsMode(", "std::string ModeCapability(")
            + section(world, "bool Editing(", "bool SelectSupport("),
            "gestures.inc": section(world, "bool SelectSupport(", "void ResumeGesture(")
            + section(world, "static void HandleGesture(", "void HandleEditorMode("),
            "correction.inc": section(world, "uint64 TakeScaleGesture(", "void RetireAfterAck("),
            "capture.inc": section(actions, "uint64 scaleGesture = 0;", "constexpr char const* action"),
            "reject.inc": section(actions, "auto reject =", "uint64 const owner"),
            "retry.inc": section(world, "std::erase_if(state.Corrections,", "SendCount(*p, &state"),
            "completion.inc": section(actions, "struct PendingMove", "void ReplyLock(")
            + section(actions, "template<class Response>\n        Store::Callback Completion", "HousingResult ResolveParent("),
            "probe.cpp": PROBE,
        }
        with tempfile.TemporaryDirectory() as work:
            for name, content in files.items():
                (Path(work) / name).write_text(content, encoding="utf-8")
            build_probe(Path(work))
            subprocess.run([Path(work) / "probe"], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
