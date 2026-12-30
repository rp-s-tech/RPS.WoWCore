"""Exercise guest editor packets and the fixed-pose rule without a server or database."""

import subprocess
import tempfile
import unittest
from pathlib import Path


if __package__:
    from .housing_packet_probe import COMPILER, RP, build_probe
else:
    from housing_packet_probe import COMPILER, RP, build_probe

PACKETS = r"""
#include "Define.h"
#include "RoleplayHousingResult.h"
#include "UniqueTrackablePtr.h"
#include "RoleplayCollectionGuestOffers.h"
#include <cassert>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

struct ObjectGuid {
    uint64 id = 0;
    bool IsEmpty() const { return !id; }
    uint64 GetCounter() const { return id; }
    uint64 GetRawValue(unsigned word) const { assert(word == 0); return id; }
    bool operator==(ObjectGuid const&) const = default;
};
template<> struct std::hash<ObjectGuid> {
    size_t operator()(ObjectGuid guid) const { return guid.id; }
};
// Independent client values from Enum.HousingResult in 12.1.5.70575.
static_assert(RpsHousing::WireResult(HOUSING_RESULT_INVALID_INTERACTION) == 58);
static_assert(RpsHousing::WireResult(HOUSING_RESULT_TOO_MANY_REQUESTS) == 105);
static_assert(RpsHousing::WireResult(HOUSING_RESULT_TRANSACTION_FAILURE) == 106);
static_assert(RpsHousing::WireResult(HOUSING_RESULT_UNLOCK_OPERATION_FAILED) == 112);
static_assert(RpsHousing::WireResult(static_cast<HousingResult>(255)) == 255);
struct Point3 {
    float x = 0, y = 0, z = 0;
    float GetPositionX() const { return x; }
    float GetPositionY() const { return y; }
    float GetPositionZ() const { return z; }
};
struct Reply {
    ObjectGuid player, guid;
    uint8 result;
    std::optional<bool> locked; // MOVE has no lock bit
    bool operator==(Reply const&) const = default;
};
namespace WorldPackets::Housing {
    struct HousingDecorLock { ObjectGuid DecorGuid{123}; bool Locked = true; };
    struct HousingDecorMove {
        ObjectGuid DecorGuid{123}, AttachParentGuid{}, RoomGuid{};
        struct { Point3 Pos; } Position{{7,8,9}}, Rotation{};
        std::array<float,4> Quaternion{};
        float Scale = 0;
        bool IsBasicMove = true;
    };
    struct HousingDecorMoveResponse {
        ObjectGuid PlayerGuid, DecorGuid;
        uint8 Result = 0;
        Reply Write() const { return {PlayerGuid,DecorGuid,Result,{}}; }
    };
    struct HousingDecorLockResponse {
        ObjectGuid PlayerGuid, DecorGuid;
        uint8 Result = 0;
        bool Locked = false;
        Reply Write() const { return {PlayerGuid,DecorGuid,Result,Locked}; }
    };
}
using Move = WorldPackets::Housing::HousingDecorMove;
using Lock = WorldPackets::Housing::HousingDecorLock;
std::vector<Reply> replies;
"""

PROBE = PACKETS + r"""
struct WorldSession {
    Player* current;
    bool logout = false, throttle = true;
    Player* GetPlayer() { return current; }
    bool PlayerLogout() const { return logout; }
    bool CheckHousingDecorThrottle() const { return throttle; }
    void SendPacket(Reply packet) { replies.push_back(packet); }
};
struct Player {
    WorldSession session{this};
    Trinity::unique_trackable_ptr<Player> login{this,[](Player*){}};
    uint32 instance = 93;
    uint64 property = 81;
    bool guest = true, preview = false, active = true;
    Trinity::unique_weak_ptr<Player> GetWeakPtr() const { return login; }
    ObjectGuid GetGUID() const { return {202}; }
    uint32 GetInstanceId() const { return instance; }
    uint64 GetActivePropertyId() const { return property; }
    bool IsPropertyGuest() const { return guest; }
    bool IsPropertyPreview() const { return preview; }
    WorldSession* GetSession() { return &session; }
} actor;
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) { return id == actor.GetGUID() ? &actor : nullptr; }
}
std::string message;
struct ChatHandler {
    WorldSession* session;
    void SendSysMessage(std::string const& msg) { message = msg; }
};
#include "RoleplayCollectionGuestPackets.cpp"

// Model two adjacent rooms and use Z-axis rotations in the probe.
struct Housing {
    struct PlacedDecor { ObjectGuid RoomGuid{14}; float Scale = 2; };
    ObjectGuid GetHouseGuid() const { return {88}; }
};
struct HouseInteriorMap {};
struct QuaternionData {
    float x,y,z,w;
    static QuaternionData fromEulerAnglesZYX(float z, float y, float x) {
        assert(!y && !x);
        return {0,0,std::sin(z/2),std::cos(z/2)};
    }
};
namespace RpsCollection {
    HousingResult PositionInRoom(Housing const&, HouseInteriorMap const&, Housing::PlacedDecor& decor,
                                 Point3 pos, QuaternionData q) {
        if (!(pos.x >= 0 && pos.x <= 10)) return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;
        assert(pos.y == 8 && pos.z == 9 && q.x == 0 && q.y == 0 && q.z == 0 && q.w == 1);
        decor.RoomGuid = {pos.x > 5 ? 15u : 14u};
        return HOUSING_RESULT_SUCCESS;
    }
    #include "pose.inc"
    bool enabled = true, allowed = true, twinAllowed = false, world = true;
    GuestOffers::Offer offer{{301,202,{Area::House,81,5001,6,0,1,17},400,1},77,8};
    Home::Callback pending;
    bool basic = false;
    bool IsWorldThread() { return world; }
    bool GuestEditorEnabled() { return enabled; }
    bool GuestEditor::Active(Player& p) { return p.active; }
    std::optional<GuestOffers::Offer> GuestOffers::Resolve(Player& p, ObjectGuid guid) {
        assert(&p == &actor);
        if (allowed && guid == ObjectGuid{123}) return offer;
        if (twinAllowed && guid == ObjectGuid{124}) {
            auto twin = offer;
            twin.Permission.ItemKey = 302;
            return twin;
        }
        return {};
    }
    bool Home::GuestMoveNative(Player& p, uint64 key, Grant const& grant, uint64 revision,
                               WorldPackets::Housing::HousingDecorMove const& packet, Callback done, std::string& error) {
        assert(&p == &actor && !pending && key == 301 && revision == 77 && packet.DecorGuid.id == 123);
        assert(grant.ItemKey == key && grant.Character == 202 && grant.Location == offer.Permission.Location);
        assert(grant.Until == 400 && grant.Actions == 1);
        Placement stored;
        stored.Scale = 2;
        Housing::PlacedDecor decor;
        if (PacketPose(Housing{},HouseInteriorMap{},decor,packet,&stored) != HOUSING_RESULT_SUCCESS) {
            error = "invalid pose"; return false;
        }
        assert(decor.RoomGuid.id == 15 && decor.Scale == stored.Scale);
        basic = packet.IsBasicMove;
        pending = std::move(done);
        return true;
    }
}
using namespace RpsCollection;
void send(auto packet) { assert(GuestPackets::Handle(actor,packet)); }
void expect(HousingResult result, std::optional<bool> lock = {}, uint64 guid = 123) {
    Reply expected{actor.GetGUID(),{guid},RpsHousing::WireResult(result),lock};
    assert(!replies.empty() && replies.front() == expected);
    replies.erase(replies.begin());
}
void finish(bool committed) {
    assert(pending);
    if (committed) ++offer.ItemRevision;
    std::exchange(pending,{})(committed);
}
void selectCopy() {
    send(Lock{}); expect(HOUSING_RESULT_SUCCESS,true);
}
void drag() {
    selectCopy();
    send(Move{}); assert(pending && basic && replies.empty());
    send(Move{}); expect(HOUSING_RESULT_TOO_MANY_REQUESTS);
    send(Lock{}); expect(HOUSING_RESULT_TOO_MANY_REQUESTS,false);
    send(Lock{{124},false}); expect(HOUSING_RESULT_TOO_MANY_REQUESTS,false,124);
    send(Lock{{123},false}); assert(replies.empty());
    finish(true); expect(HOUSING_RESULT_SUCCESS); expect(HOUSING_RESULT_SUCCESS,false);
    send(Move{}); expect(HOUSING_RESULT_INVALID_INTERACTION); assert(!pending);
    selectCopy();
    send(Move{}); send(Lock{{123},false}); assert(replies.empty());
    finish(false); expect(HOUSING_RESULT_DB_ERROR); expect(HOUSING_RESULT_SUCCESS,false);
}
void delayed() {
    selectCopy();
    send(Move{}); send(Lock{{123},false});
    auto old = std::exchange(pending,{});
    GuestPackets::Clear(actor.GetGUID());
    selectCopy();
    send(Move{}); old(true); // same GUID, session, object and grant
    assert(replies.empty() && pending);
    finish(true); expect(HOUSING_RESULT_SUCCESS);
    auto stale = [](auto invalidate) {
        auto saved = offer;
        selectCopy();
        send(Move{}); send(Lock{{123},false});
        invalidate(); finish(true);
        assert(replies.empty());
        offer = saved;
    };
    stale([] { ++offer.Revision; });
    stale([] { ++offer.Permission.ItemKey; });
    stale([] { ++offer.Permission.Location.Generation; });
    stale([] { ++offer.Permission.Until; });
    stale([] { allowed = false; }); allowed = true;
    stale([] { ++actor.instance; });
    stale([] { ++actor.property; }); --actor.property;
    stale([] { actor.session.logout = true; }); actor.session.logout = false;
    stale([] { actor.login.reset(&actor,[](Player*){}); });
    stale([] { actor.active = false; }); actor.active = true;
    selectCopy();
    send(Move{}); finish(true); expect(HOUSING_RESULT_SUCCESS);
}
void denied() {
    actor.guest = false; assert(!GuestPackets::Handle(actor,Move{})); actor.guest = true;
    enabled = false; assert(!GuestPackets::Handle(actor,Lock{})); enabled = true;
    for (bool* flag : {&actor.active,&actor.preview,&world,&allowed}) {
        *flag = !*flag;
        send(Lock{}); expect(HOUSING_RESULT_INVALID_INTERACTION,false);
        send(Move{}); expect(HOUSING_RESULT_INVALID_INTERACTION);
        *flag = !*flag;
    }
    send(Move{{124}}); expect(HOUSING_RESULT_INVALID_INTERACTION,{},124);
    actor.session.throttle = false; send(Move{}); expect(HOUSING_RESULT_TOO_MANY_REQUESTS);
    actor.session.throttle = true;
    auto reject = [](auto& field, auto bad) {
        auto saved = std::exchange(field,bad);
        send(Lock{}); expect(HOUSING_RESULT_INVALID_INTERACTION,false);
        send(Move{}); expect(HOUSING_RESULT_INVALID_INTERACTION);
        field = saved;
    };
    reject(offer.Revision,0);
    reject(offer.ItemRevision,0);
    reject(offer.Permission.ItemKey,0);
    reject(offer.Permission.Actions,3);
    reject(offer.Permission.Character,203);
    reject(offer.Permission.Location.Type,Area::World);
    reject(offer.Permission.Location.Scene,82);
}
void translation() {
    for (bool isBasic : {true,false}) {
        selectCopy();
        Move packet;
        packet.IsBasicMove = isBasic;
        packet.RoomGuid = {14}; packet.AttachParentGuid = {88};
        if (!isBasic) { packet.Scale = 2; packet.Quaternion = {0,0,0,-1}; }
        send(packet); assert(basic == isBasic && replies.empty());
        finish(true); expect(HOUSING_RESULT_SUCCESS);
        auto invalid = [&](auto change) {
            auto other = packet; change(other); message.clear(); send(other);
            assert(!pending && message == "invalid pose"); expect(HOUSING_RESULT_TRANSACTION_FAILURE);
        };
        invalid([](Move& p){ p.Scale = 1.5f; });
        invalid([](Move& p){ p.Rotation.Pos.x = 0.3f; });
        invalid([](Move& p){ p.Quaternion = {0,0,1,0}; });
        invalid([](Move& p){ p.Quaternion[0] = std::numeric_limits<float>::quiet_NaN(); });
        invalid([](Move& p){ p.AttachParentGuid = {125}; });
        invalid([](Move& p){ p.RoomGuid = {16}; });
        invalid([](Move& p){ p.Position.Pos.x = -1; });
    }
}
void staleSelection() {
    for (bool isBasic : {true,false}) {
        Move packet;
        packet.IsBasicMove = isBasic;
        auto denied = [&] {
            send(packet);
            assert(!pending);
            expect(HOUSING_RESULT_INVALID_INTERACTION);
        };
        denied(); // A live grant alone does not establish a selection.
        selectCopy();
        send(Lock{{123},false}); expect(HOUSING_RESULT_SUCCESS,false);
        denied();
        selectCopy();
        GuestPackets::Clear(actor.GetGUID()); // revoked, then regranted to the same visitor
        denied();
        selectCopy();
        ++offer.Revision;
        denied();
        --offer.Revision;
        selectCopy();
        ++actor.instance;
        denied();
        selectCopy();
        actor.login.reset(&actor,[](Player*){});
        denied();
        selectCopy();
        allowed = false; // expired or returned
        denied();
        allowed = true;
        denied();
        selectCopy();
        send(Move{{124}}); expect(HOUSING_RESULT_INVALID_INTERACTION,{},124);
        assert(!pending);
        send(Lock{{123},false}); expect(HOUSING_RESULT_SUCCESS,false);
    }
}
void competingMoves() {
    for (bool isBasic : {true,false}) {
        Move packet;
        packet.IsBasicMove = isBasic;
        selectCopy();
        allowed = false; // Owner write in flight, no item or grant resolution.
        send(packet); expect(HOUSING_RESULT_INVALID_INTERACTION); assert(!pending);
        allowed = true;
        selectCopy();
        ++offer.ItemRevision; // Owner moved the same item, grant unchanged.
        send(packet); expect(HOUSING_RESULT_INVALID_INTERACTION); assert(!pending);
        selectCopy();
        send(packet); finish(true); expect(HOUSING_RESULT_SUCCESS);
        send(packet); finish(false); expect(HOUSING_RESULT_DB_ERROR);
        send(packet); finish(true); expect(HOUSING_RESULT_SUCCESS);
        send(Lock{{123},false}); expect(HOUSING_RESULT_SUCCESS,false);
    }
}
void switchCopy() {
    twinAllowed = true;
    for (bool isBasic : {true,false}) {
        Move packet;
        packet.IsBasicMove = isBasic;
        send(Lock{{124},true}); expect(HOUSING_RESULT_SUCCESS,true,124);
        selectCopy();
        packet.DecorGuid = {124};
        send(packet); expect(HOUSING_RESULT_INVALID_INTERACTION,{},124); assert(!pending);
        send(Lock{{124},false}); expect(HOUSING_RESULT_SUCCESS,false,124);
        packet.DecorGuid = {123};
        send(packet); finish(true); expect(HOUSING_RESULT_SUCCESS);
        GuestPackets::Clear(actor.GetGUID()); // refresh after revoking only 124
        twinAllowed = false;
        send(Lock{{124},true}); expect(HOUSING_RESULT_INVALID_INTERACTION,false,124);
        selectCopy();
        send(packet); finish(true); expect(HOUSING_RESULT_SUCCESS);
        twinAllowed = true;
    }
}
int main(int argc, char** argv) {
    assert(argc == 2);
    std::string_view test = argv[1];
    if (test == "drag") drag();
    else if (test == "delayed") delayed();
    else if (test == "denied") denied();
    else if (test == "translation") translation();
    else if (test == "stale") staleSelection();
    else if (test == "competing") competingMoves();
    else if (test == "switch") switchCopy();
    else return 1;
    assert(!pending && replies.empty());
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class GuestPacketTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Chat", "HousingPackets", "ObjectAccessor", "ObjectGuid", "Player", "WorldSession"):
            (tmp / (name + ".h")).touch()
        scene = (RP / "RoleplayCollectionHomeScene.cpp").read_text(encoding="utf-8")
        pose = scene[scene.index("bool SameRotation("):scene.index("HousingResult PreparePlace(")]
        (tmp / "pose.inc").write_text(pose, encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        build_probe(tmp)

    def test_lock_move_unlock_waits_for_receipt(self):
        subprocess.run([self.tmp / "probe", "drag"], cwd=self.tmp, check=True)

    def test_late_reply_requires_original_request_grant_and_visit(self):
        subprocess.run([self.tmp / "probe", "delayed"], cwd=self.tmp, check=True)

    def test_invalid_selection_or_permission(self):
        subprocess.run([self.tmp / "probe", "denied"], cwd=self.tmp, check=True)

    def test_basic_and_expert_are_translation_only(self):
        subprocess.run([self.tmp / "probe", "translation"], cwd=self.tmp, check=True)

    def test_move_requires_current_selection_in_basic_and_expert(self):
        subprocess.run([self.tmp / "probe", "stale"], cwd=self.tmp, check=True)

    def test_owner_write_invalidates_drag_but_own_receipt_advances_it(self):
        subprocess.run([self.tmp / "probe", "competing"], cwd=self.tmp, check=True)

    def test_late_move_or_unlock_cannot_target_another_permitted_copy(self):
        subprocess.run([self.tmp / "probe", "switch"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
