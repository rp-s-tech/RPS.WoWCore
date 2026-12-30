"""Exercise owner, model selection and support checks in the world editor packet handlers."""

import subprocess
import tempfile
import unittest
from pathlib import Path


if __package__:
    from .housing_packet_probe import COMPILER, RP, build_probe
else:
    from housing_packet_probe import COMPILER, RP, build_probe

PROBE = r"""
#define FMT_HEADER_ONLY
#include <fmt/format.h>
#include "HousingDefines.h"
#include "RoleplayHousingResult.h"
#include "ObjectGuid.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecorActions.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <utility>

#define TC_LOG_DEBUG(...) ((void)0)
using namespace RpsWorldDecor;
using Row = Store::Record;
static_assert(RpsHousing::WireResult(HOUSING_RESULT_NOT_ON_OWNED_PLOT) == 85);
static_assert(RpsHousing::WireResult(HOUSING_RESULT_TOO_MANY_REQUESTS) == 105);
std::optional<uint8> reply;
std::string events;
namespace Trinity {
    template<class... Args>
    std::string StringFormat(fmt::format_string<Args...> pattern, Args&&... args) {
        return fmt::format(pattern, std::forward<Args>(args)...);
    }
}
struct Position {
    float x = 1, y = 2, z = 3;
    float GetPositionX() const { return x; }
    float GetPositionY() const { return y; }
    float GetPositionZ() const { return z; }
    bool IsPositionValid() const { return true; }
    bool IsInDist(float,float,float,float) const { return false; }
};
struct QuaternionData {
    float x=0, y=0, z=0, w=1;
    static QuaternionData fromEulerAnglesZYX(float,float,float) { return {}; }
};
namespace WorldPackets::Housing { struct HousingDecorLockResponse; }
struct HouseInfo {
    ObjectGuid CurrentHouse[1];
    uint8 EditorMode[1] = {HOUSE_EDITING_CONTEXT_DECOR};
};
struct Player {
    bool gm = false;
    bool logout = false, teleport = false;
    bool settings = true;
    void AddAura(int,Player*) { settings=true; }
    void RemoveAurasDueToSpell(int);
    uint64 property = 0;
    std::optional<HouseInfo> m_playerHouseInfoComponentData = HouseInfo{};
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return teleport; }
    bool PlayerLogout() const { return logout; }
    uint64 GetActivePropertyId() const { return property; }
    void SendPacket(WorldPackets::Housing::HousingDecorLockResponse const* p);
    template<class Response>
    void SendPacket(Response const* p) { reply = p->Result; events += 'M'; }
    bool IsGameMaster() const { return gm; }
    ObjectGuid GetGUID() const {
        ObjectGuid guid;
        guid.SetRawValue(uint64(HighGuid::Player) << 58, 101);
        return guid;
    }
    uint32 GetMapId() const { return 1; }
    uint32 GetAccountId() const { return 17; }
    uint32 GetBattlenetAccountId() const { return 19; }
    Position GetPosition() const { return {}; }
    Player* GetSession() { return this; }
    bool CheckHousingDecorThrottle() { return true; }
} actor;
struct ChatHandler { explicit ChatHandler(Player*) {} void PSendSysMessage(char const*,uint64) {} };
struct Context { uint64 PhaseId = 12; uint32 LayerMask = 3; };
struct Phases { Context GetPlayerContext(uint64,uint32) { return {}; } } sRoleplayPhaseMgr;
struct HouseDecorData { float InitialScale = 1; } model;
namespace WorldPackets::Housing {
    struct Point { Position Pos; };
    struct HousingDecorPlace {
        ObjectGuid DecorGuid, RoomGuid, AttachParentGuid;
        Point Position, Rotation;
        float Scale = 1;
    };
    struct HousingDecorMove : HousingDecorPlace { bool IsBasicMove = false; };
    struct HousingDecorRemove { ObjectGuid DecorGuid; };
    struct HousingDecorLock { ObjectGuid DecorGuid; bool Locked = true, Field_49 = false; };
    struct HousingDecorLockResponse {
        ObjectGuid DecorGuid, PlayerGuid;
        uint8 Result = HOUSING_RESULT_INVALID_INTERACTION;
        bool Locked = true, Field_17 = true;
        auto Write() const { return this; }
    };
    struct HousingDecorRemoveResponse {
        ObjectGuid DecorGuid;
        uint8 Result = 0;
        auto Write() const { return this; }
    };
    struct HousingDecorPlaceResponse : HousingDecorRemoveResponse { ObjectGuid PlayerGuid; };
    struct HousingDecorMoveResponse : HousingDecorPlaceResponse { bool Field_26 = false; };
}

Row item, support, written;
unsigned writes = 0, selections = 0;
void Player::RemoveAurasDueToSpell(int) { settings=false; events += 'A'; }
WorldPackets::Housing::HousingDecorLockResponse release;
void Player::SendPacket(WorldPackets::Housing::HousingDecorLockResponse const* p) {
    release = *p;
    reply = p->Result;
    events += 'U';
}
namespace GameObjectSettingsAdapter {
    uint32 filteredEntry = 0;
    bool AcceptDecor(Player const&, uint32 entry) { return entry != filteredEntry; }
}
namespace RpsCollection {
    bool Enabled() { return true; }
    WorldMode ResolveWorldMode(Player const& p) { return p.gm ? WorldMode::Service : WorldMode::Personal; }
    namespace GoEdit {
        Row const* source = nullptr;
        void Close(Player&) { events += 'G'; }
        Row const* View(Player const&) { return source; }
        bool Select(Player&,uint64,ObjectGuid) { return true; }
        bool WaitForMove(Player&,uint64,bool) { return false; }
        bool Move(Player&,Row const&,auto) { ++writes; return true; }
    }
}
namespace RpsWorldDecor {
    namespace Packets = WorldPackets::Housing;
    struct Session {
        uint64 Serial = 1, EditorEpoch = 1;
        uint32 Map = 1;
        bool Editor = true;
        ObjectGuid House;
        #include "selected.inc"
    };
    std::unordered_map<uint64, Session> Sessions;
    bool Active(Player const&) { return true; }
    bool Editing(Player const&) { return true; }
    bool ExpertEditing(Player const&) { return true; }
    bool CanEdit(Player const&,Position) { return true; }
    uint64 SessionId(Player const& p) { return Sessions.at(p.GetGUID().GetCounter()).Serial; }
    uint64 EditorEpoch(Player const& p) { return Sessions.at(p.GetGUID().GetCounter()).EditorEpoch; }
    void SendPlotMessage(Player& p, std::string const& body) {
        assert(&p == &actor && body == "Y|" + std::to_string(SessionId(p)) + "|" + std::to_string(EditorEpoch(p)));
        events += 'Y';
    }
    uint64 EditorInput(Player const&) { return 1; }
    uint64 TakeScaleGesture(Player&,uint64,float) { return 0; }
    void FinishGesture(Player&,uint64) {}
    void CorrectAfterReject(Player&,ObjectGuid,uint64,uint64) {}
    bool ticket = true;
    bool SelectSupport(Player&,uint64,bool) { ++selections; return ticket; }
    void ReleaseSupport(Player&,uint64) {}
    bool TakePending(Player&,ObjectGuid,uint32& entry) { entry = 70; return true; }
    void CancelCommandOffer(Player&,ObjectGuid,uint32) {}
    HouseDecorData const* Models::Lookup(uint32) { return &model; }
    namespace Render {
        ObjectGuid DecorGuid(uint64 id,uint32 entry) {
            ObjectGuid guid;
            guid.SetRawValue(entry,id);
            return guid;
        }
        ObjectGuid RoomGuid(uint64 owner) { return DecorGuid(owner,1); }
        ObjectGuid HouseGuid(uint64 owner) { return DecorGuid(owner,2); }
        uint64 Id(ObjectGuid guid) { return guid.GetRawValue(0); }
        bool visible = true;
        bool VisibleTo(Player const&,Row const&) { return visible; }
        void EndPreview(Player&) { events += 'P'; }
        bool EditorModel(Player const&,Row const&) { return true; }
        bool Supports(uint32) { return true; }
    }
    namespace Store {
        Record const* Lookup(uint64 id) { return id == item.Id ? &item : id == support.Id ? &support : nullptr; }
        // Leave the secondary checks permissive to isolate authorization in the packet handlers.
        bool CanUsePlacement(Player const&,Record const&) { return true; }
        bool busy = false;
        bool Pending(uint64) { return busy; }
        bool GroupingEnabled() { return true; }
        bool CanSelectMovingChild(uint64,uint64,uint64) { return false; }
        bool AutoDetachEnabled() { return true; }
        bool DissolveRootEnabled() { return true; }
        std::vector<uint64> Children(uint64) { return {}; }
        bool CheckMove(Record const&,std::function<bool(Record const&)> const&) { return true; }
        bool CheckRemove(uint64,std::function<bool(Record const&)> const&) { return true; }
        bool HasCapacity(uint32,uint32,uint32,bool) { return true; }
        void Release(uint64,uint64) {}
        bool Create(Record row,Callback) { ++writes; written=row; return true; }
        bool Move(uint64,Record row,Callback,uint64) { ++writes; written=row; return true; }
        bool Remove(uint64,uint64,uint64,Callback) { ++writes; return true; }
    }
    #include "selection.inc"
    void Start(Player&) { events += 'S'; }
}
struct { void CancelReticle(uint64) { events += 'R'; } } sGameObjectCollectionMgr;
struct { void ClearSelection(uint64) { events += 'C'; } } sGameObjectSettingsMgr;
namespace GameObjectSettingsAdapter {
    constexpr int SPELL_WORLD_SETTINGS_MODE = 1500020;
    bool IsModeActive(Player const* p) { return p->settings; }
    #include "toggle.inc"
}

#include "actions.inc"

void checkClose(ObjectGuid guid) {
    auto& state = Sessions[101];
    state.House = Render::HouseGuid(101);
    *actor.m_playerHouseInfoComponentData->CurrentHouse = state.House;
    ticket = false; // Single decor without a support gesture.
    item.Owner = 101;
    support = item;
    support.Id = 42;
    auto second = Render::DecorGuid(support.Id, support.Entry);
    auto select = [&](ObjectGuid g, bool bit=false) {
        assert(Actions::Lock(actor,{g,true,bit}) && reply == HOUSING_RESULT_SUCCESS);
    };
    auto close = [&](bool expected, ObjectGuid expectedGuid = {}, bool expectedBit = false) {
        events.clear();
        reply.reset();
        unsigned before = writes;
        Stop(actor);
        assert(events == (expected ? "YUGP" : "GP") && reply.has_value() == expected && writes == before);
        assert(!state.Selected);
        if (expected) {
            assert(release.PlayerGuid == actor.GetGUID() && release.DecorGuid == expectedGuid);
            assert(release.Result == HOUSING_RESULT_SUCCESS && !release.Locked && release.Field_17 == expectedBit);
        }
    };

    // Cancel the palette preview before unlocking and removing the settings aura.
    state.Serial = 3;
    state.EditorEpoch = 2;
    actor.gm = item.Service = true;
    select(guid);
    events.clear();
    reply.reset();
    GameObjectSettingsAdapter::SetModeActive(&actor,false);
    assert(events=="YUGPARC" && !actor.settings && !state.Selected && reply == HOUSING_RESULT_SUCCESS && !writes);
    assert(release.DecorGuid==guid && release.Result==HOUSING_RESULT_SUCCESS && !release.Locked && !release.Field_17);
    events.clear();
    GameObjectSettingsAdapter::SetModeActive(&actor,true);
    assert(events=="SRC" && actor.settings);
    state.Serial = 4;
    state.EditorEpoch = 1;
    actor.gm = item.Service = false;
    select(guid);
    close(true, guid);
    close(false); // No duplicate forced release.
    select(guid);
    select(second, true);
    assert(Actions::Lock(actor,{guid,false}));
    close(true, second, true); // Late unlock of another selection.
    select(guid);
    assert(Actions::Lock(actor,{guid,false}));
    close(false);
    support.Owner = 102;
    assert(Actions::Lock(actor,{second}) && reply == RpsHousing::WireResult(HOUSING_RESULT_NOT_ON_OWNED_PLOT));
    close(false);
    support.Owner = 101;
    select(guid);
    RpsCollection::GoEdit::source = &support;
    select(second);
    close(false); // GO selections have a separate lifetime.
    RpsCollection::GoEdit::source = nullptr;
    select(guid); ++state.Serial; close(false); --state.Serial;
    select(guid); ++state.EditorEpoch; close(false); --state.EditorEpoch;
    select(guid); actor.logout = true; close(false); actor.logout = false;
    select(guid); actor.teleport = true; close(false); actor.teleport = false;
    select(guid); actor.property = 1; close(false); actor.property = 0;
    select(guid); item.Owner = 102; close(false); item.Owner = 101;
    select(guid); item.Entry = 71; close(false); item.Entry = 70;
    select(guid); item.Id = 99; close(false); item.Id = 41;
    select(guid); Render::visible = false; close(false); Render::visible = true;
    select(guid); *actor.m_playerHouseInfoComponentData->CurrentHouse = second; close(false);
    *actor.m_playerHouseInfoComponentData->CurrentHouse = state.House;

    select(guid);
    WorldPackets::Housing::HousingDecorMove move;
    move.DecorGuid = guid;
    assert(Actions::Move(actor, move) && writes == 1 && Actions::PendingMoves.contains(guid));
    Store::busy = true;
    close(true, guid);
    assert(Actions::PendingMoves.contains(guid));
    assert(Actions::Lock(actor,{guid}) && reply == RpsHousing::WireResult(HOUSING_RESULT_TOO_MANY_REQUESTS));
    close(false);
}

int main(int argc, char**) {
    using namespace WorldPackets::Housing;
    Sessions.try_emplace(actor.GetGUID().GetCounter());
    item.Id = 41; item.Entry = 70; item.Revision = 8; item.Map = 1; item.Phase = 12; item.Layers = 3;
    item.GameAccountId = actor.GetAccountId(); item.BnetAccountId = actor.GetBattlenetAccountId();
    ObjectGuid guid = Render::DecorGuid(item.Id,item.Entry);
    if (argc > 1) { checkClose(guid); return 0; }
    HousingDecorMove move;
    move.DecorGuid = guid;
    auto reject = [&](bool consumed) {
        assert(consumed && reply == RpsHousing::WireResult(HOUSING_RESULT_NOT_ON_OWNED_PLOT) && !writes && !selections);
        reply.reset();
    };
    for (bool staff : {false,true}) {
        actor.gm = item.Service = staff;
        item.Owner = 102; // Same accounts, map, phase and layers, different character.
        reject(Actions::Lock(actor,{guid}));
        reject(Actions::Move(actor,move));
        reject(Actions::Remove(actor,{guid}));
    }
    actor.gm = item.Service = false;
    item.Owner = 101;
    item.Layers = 1; // Shared visibility is weaker than an exact editing context.
    reject(Actions::Move(actor,move));
    item.Layers = 3;
    // Filtering a direct target also rejects a stale manipulation after a mask change.
    // An outstanding release must still reach the normal unlock path.
    GameObjectSettingsAdapter::filteredEntry = item.Entry;
    reject(Actions::Lock(actor,{guid}));
    reject(Actions::Move(actor,move));
    reject(Actions::Remove(actor,{guid}));
    assert(!Actions::EditablePlacement(actor,item.Id,guid));
    assert(Actions::Lock(actor,{guid,false}) && reply == HOUSING_RESULT_SUCCESS);
    GameObjectSettingsAdapter::filteredEntry = 71;
    assert(Actions::Lock(actor,{guid}) && reply == HOUSING_RESULT_SUCCESS && selections == 1);
    assert(Actions::Remove(actor,{guid}) && writes == 1);

    // A non-selectable WMO remains a surface. Ownership still governs attachment.
    support = item; support.Id = 42; support.Entry = 71; support.Owner = 102;
    move.AttachParentGuid = Render::DecorGuid(support.Id,support.Entry);
    HousingDecorPlace place = move;
    place.DecorGuid = Render::DecorGuid(43,70);
    assert(Actions::Place(actor,place) && writes == 2 && written.Id == 43 && !written.ParentId);
    assert(Actions::Move(actor,move) && writes == 3 && written.Id == item.Id && !written.ParentId);
    // An Expert edit with no contact must not preserve a stale cross-owner edge.
    item.ParentId = support.Id;
    move.AttachParentGuid.Clear();
    reply.reset();
    assert(Actions::Move(actor,move) && reply == HOUSING_RESULT_INVALID_INTERACTION && writes == 3);
    support.Owner = item.Owner;
    assert(Actions::Move(actor,move) && writes == 4 && written.ParentId == support.Id);
    place.DecorGuid = Render::DecorGuid(44,70);
    assert(Actions::Place(actor,place) && writes == 5 && written.Id == 44 && written.ParentId == support.Id);

    // Private GO editing has a separate handler, before the ordinary decor checks.
    RpsCollection::GoEdit::source = &support;
    move.DecorGuid = place.AttachParentGuid;
    assert(Actions::Lock(actor,{move.DecorGuid}) && reply == HOUSING_RESULT_INVALID_INTERACTION);
    assert(Actions::Move(actor,move) && reply == HOUSING_RESULT_INVALID_INTERACTION && writes == 5);
    assert(Actions::Lock(actor,{move.DecorGuid,false}) && reply == HOUSING_RESULT_SUCCESS);
    GameObjectSettingsAdapter::filteredEntry = 0;
    assert(Actions::Lock(actor,{move.DecorGuid}) && reply == HOUSING_RESULT_SUCCESS);
    assert(Actions::Move(actor,move) && writes == 6);
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class WorldDecorAccessTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = (RP / "RoleplayWorldDecorActions.cpp").read_text(encoding="utf-8")
        world = (RP / "RoleplayWorldDecor.cpp").read_text(encoding="utf-8")
        adapter = (RP / "GameObjectSettingsAdapter.cpp").read_text(encoding="utf-8")
        # Record actual packet results. Stop at the store enqueue boundary.
        actions = source[source.index("namespace RpsWorldDecor::Actions"):source.index("Store::Callback Completion(")]
        actions += """
        Store::Callback Completion(Player&,ObjectGuid,bool = false,bool = false,uint64 = 0) { return {}; }
        """
        actions += source[source.index("HousingResult ResolveParent("):]
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        root = cls.root = Path(work.name)
        (root / "actions.inc").write_text(actions, encoding="utf-8")
        selected = world[world.index("struct EditorSelection"):world.index("struct Correction")]
        # Execute Stop up to the point where it detaches the old session.
        start = world.index("void TrackSelection(")
        selection = world[start:world.index("Session state = std::move(it->second);", start)] + "}\n"
        (root / "selected.inc").write_text(selected, encoding="utf-8")
        (root / "selection.inc").write_text(selection, encoding="utf-8")
        start = adapter.index("void SetModeActive(")
        (root / "toggle.inc").write_text(adapter[start:adapter.index("void OnAddToWorld(", start)], encoding="utf-8")
        (root / "probe.cpp").write_text(PROBE, encoding="utf-8")
        build_probe(root, gnu_flags=("-Wno-unused-variable",))

    def test_foreign_placement_and_support(self):
        subprocess.run([self.root / "probe"], cwd=self.root, check=True)

    def test_forced_exit_releases_only_live_selection_before_teardown_and_never_acks_move(self):
        subprocess.run([self.root / "probe", "release"], cwd=self.root, check=True)


if __name__ == "__main__":
    unittest.main()
