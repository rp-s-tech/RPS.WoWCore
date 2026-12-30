"""Replay concurrent owner and visitor edits through the packet handlers, Plan and Ledger."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from .housing_packet_probe import COMPILER, RP, build_probe
    from .test_server_collection_guest_packets import PACKETS
else:
    from housing_packet_probe import COMPILER, RP, build_probe
    from test_server_collection_guest_packets import PACKETS


PROBE = PACKETS + r"""
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionHomePackets.h"
#include <memory>
#define TC_LOG_DEBUG(...) ((void)0)

namespace WorldPackets::Housing {
    struct HousingDecorSetEditModeResponse {
        ObjectGuid HouseGuid, BNetAccountGuid;
        uint8 Result = 0;
        auto* Write() { return this; }
    };
    struct HousingDecorPlace {
        ObjectGuid DecorGuid{123}, AttachParentGuid{}, RoomGuid{}, AnchorMeshObjectGuid{};
    };
    struct HousingDecorPlaceResponse : HousingDecorMoveResponse {};
    struct HousingDecorRemove { ObjectGuid DecorGuid{123}; };
    struct HousingDecorRemoveResponse : HousingDecorMoveResponse {};
    struct HousingDecorSystemSetDyeSlotsResponse {};
}
struct Housing {
    struct Room { ObjectGuid Guid; };
    struct PlacedDecor {
        ObjectGuid RoomGuid, ParentDecorGuid;
        std::string SourceValue = "RPS_COLLECTION";
        Point3 position;
    };
    std::unordered_map<ObjectGuid,PlacedDecor> placed;
    int mode = HOUSING_EDITOR_MODE_BASIC_DECOR;
    uint64 property = 81;
    uint64 GetPropertyId() const { return property; }
    ObjectGuid GetHouseGuid() const { return {property}; }
    Player* GetOwner() const;
    ObjectGuid GetOwnerGuid() const { return {101}; }
    int GetEditorMode() const { return mode; }
    auto const& GetPlacedDecorMap() const { return placed; }
    PlacedDecor const* GetPlacedDecor(ObjectGuid guid) const {
        return placed.contains(guid) ? &placed.at(guid) : nullptr;
    }
    uint32 GetPendingPlacementEntryId(ObjectGuid) const { return 0; }
} house;
struct Account {
    struct Storage {
        struct {
            struct Stock { ObjectGuid* HouseGUID; std::string* SourceValue; };
            ObjectGuid held{};
            ObjectGuid placed{81};
            std::string source = "RPS_COLLECTION";
            Stock stock{&placed, &source};
            Stock* Get(ObjectGuid guid) { return held == guid ? &stock : nullptr; }
        } Decor;
    } data;
    Storage* m_housingStorageData = &data;
} account;
struct WorldSession {
    Player* current;
    Player* GetPlayer() const { return current; }
    bool PlayerLogout() const { return false; }
    bool CheckHousingDecorThrottle() const { return true; }
    ObjectGuid GetBattlenetAccountGUID() const { return {42}; }
    Account& GetBattlenetAccount() { return account; }
    void SendPacket(Reply packet) { replies.push_back(packet); }
};
struct Player {
    explicit Player(uint64 id) : guid{id} {}
    ObjectGuid guid;
    WorldSession session{this};
    Trinity::unique_trackable_ptr<Player> login{this,[](Player*){}};
    struct Visit {
        uint64 UnitId = 17, PropertyId = 81, Source = 203;
        uint32 Generation = 6;
        bool Guest = true, Preview = false;
    } visit;
    uint64 grantRevision = 0;
    bool editing = false;
    uint32 instance = 93;
    Trinity::unique_weak_ptr<Player> GetWeakPtr() const { return login; }
    ObjectGuid GetGUID() const { return guid; }
    uint32 GetInstanceId() const { return instance; }
    uint64 GetActivePropertyId() const { return house.property; }
    Housing* GetHousing() const { return &house; }
    Housing* GetGuestPropertyScene(uint64 id) const { return id == house.property ? &house : nullptr; }
    bool IsInCombat() const { return false; }
    void SendDirectMessage(WorldPackets::Housing::HousingDecorSetEditModeResponse const*) { assert(false); }
    bool IsInWorld() const { return true; }
    bool HaveAtClient(Account const* a) const { return a == &account; }
    bool IsBeingTeleported() const { return false; }
    bool IsPropertyGuest() const { return guid != house.GetOwnerGuid(); }
    bool IsPropertyPreview() const { return false; }
    bool HasValidPropertyVisit() const { return true; }
    Visit const* GetPropertyVisit() const { return &visit; }
    WorldSession* GetSession() { return &session; }
    WorldSession const* GetSession() const { return &session; }
} owner{101}, guest{202}, other{303};
namespace Battlenet {
    std::vector<ObjectGuid> deletes;
    bool refreshing = false;
    struct Account {
        ObjectGuid id{};
        bool removed = false;
        Account(WorldSession* session, ObjectGuid guid, ObjectGuid) {
            assert(session == owner.GetSession() && guid == ObjectGuid{42});
        }
        void SetHousingDecorStorageEntry(ObjectGuid guid, ObjectGuid house, int) {
            assert(house.IsEmpty()); id = guid;
        }
        void RemoveHousingDecorStorageEntry(ObjectGuid guid) {
            assert(guid == id); removed = true;
        }
        void SendUpdateToPlayer(Player* player) {
            assert(player == &owner && removed);
            if (refreshing) assert(replies.empty());
            else assert(replies.size() == 1 && replies.front().guid == id);
            deletes.push_back(id);
        }
    };
}
Player* Housing::GetOwner() const { return &owner; }
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) {
        for (auto* p : {&owner,&guest,&other}) if (id == p->guid) return p;
        return nullptr;
    }
}
std::string message;
struct ChatHandler {
    WorldSession* session;
    void SendSysMessage(std::string const& msg) { message = msg; }
};
#include "RoleplayCollectionGuestPackets.cpp"
using GuidUnorderedSet = std::unordered_set<ObjectGuid>;
#include "RoleplayCollectionGuestEditor.cpp"
#include "RoleplayCollectionHomeGuard.h"
namespace RpsCollection {
    Ledger ledger;
    namespace World { Ledger const& Inventory() { return ledger; } }
}
#include "home.inc"

using namespace RpsCollection;
constexpr Scope location{Area::House,81,5001,6,0,1,17};
constexpr float oldZ = -1.84523f, raisedZ = -1.5439f;
Home::Callback pending;
uint64 key = 301;
Item const& current() { return *ledger.Find(key); }
bool stage(Player& player, Action action, Point3 pose, Home::Callback done, std::optional<Grant> grant = {}) {
    assert(!pending);
    Actor actor{player.guid.id, uint32(player.guid.id)};
    actor.CanBuild = actor.CanDecorateHouse = !player.IsPropertyGuest();
    Request request;
    request.Op = action;
    request.ExpectedRevision = current().Revision;
    request.Location = location;
    request.Now = 100;
    request.ScopeAllowed = request.Capacity = true;
    request.NewObject = 123;
    request.ExistingGrant = grant;
    request.Destination = {pose.x,pose.y,pose.z};
    auto change = Plan(actor,current(),request);
    assert(change && ledger.Begin(change.Next,request.ExpectedRevision));
    pending = std::move(done);
    return true;
}
namespace RpsCollection {
    bool IsWorldThread() { return true; }
    bool HomesEnabled() { return true; }
    bool HousingCatalogEnabled() { return true; }
    bool GuestEditorEnabled() { return true; }
    bool GuestEditorLocksEnabled() { return false; }
    WorldMode ResolveWorldMode(Player const&) { return WorldMode::Personal; }
    Housing const* GuestAccess::Resolve(Player& p, Scope& out, std::string&) {
        out = location;
        return p.IsPropertyGuest() && !pending ? &house : nullptr;
    }
    bool GuestMode::Set(Player& p, Housing const&, bool value) { p.editing = value; return true; }
    void GuestMode::Stop(Player& p, ObjectGuid) { p.editing = false; }
    void GuestMode::Forget(ObjectGuid) {}
    void GuestMirror::Permissions(Player&, ObjectGuid, bool) {}
    void GuestMirror::Reply(Player&, uint32, Housing const*, bool) {}
    void GuestLocks::Refresh(View&, Player&, ObjectGuid, bool) { assert(false); }
    namespace GuestOffers {
        std::unordered_map<ObjectGuid,std::function<void(bool)>> reads;
        bool Request(Player& p, std::function<void(bool)> done) {
            return reads.emplace(p.guid,std::move(done)).second;
        }
        bool Ready(Player& p) { return p.grantRevision != 0; }
        void Drop(ObjectGuid guid) {
            reads.erase(guid);
            ObjectAccessor::FindConnectedPlayer(guid)->grantRevision = 0;
        }
        void Update() {}
        void complete(Player& p, uint64 revision) {
            auto read = reads.extract(p.guid);
            assert(!read.empty());
            p.grantRevision = revision;
            read.mapped()(revision != 0);
        }
    }
    bool Catalog::IsOffer(ObjectGuid guid) { return guid.id == 123; }
    bool missing = false;
    uint64 Catalog::Resolve(Player&, Housing const&, ObjectGuid) { return missing ? 0 : key; }
    ObjectGuid retired{};
    std::vector<ObjectGuid> Home::RetiredFor(Player& p) {
        assert(&p == &owner);
        return retired.IsEmpty() ? std::vector<ObjectGuid>{} : std::vector<ObjectGuid>{retired};
    }
    bool Home::ConsumeRetired(Player& p, ObjectGuid guid) {
        if (&p != &owner || guid != retired) return false;
        retired = {};
        return true;
    }
    void Catalog::Close(Player&) {}
    void Catalog::Refresh(Player&) {}
    uint64 HomeScene::DbId(Housing const&, ObjectGuid guid) { return guid.id; }
    bool Home::Managed(uint64 property, uint64 id) {
        return house.placed.contains({id}) && ledger.AtHouse(property,id);
    }
    bool Home::Pending(uint64) { return bool(pending); }
    HousingResult HomeScene::Move(Player&, Housing&, ::Move const& packet, HomeScene::Change& next) {
        next.Decor.position = packet.Position.Pos;
        return HOUSING_RESULT_SUCCESS;
    }
    bool Home::Move(Player& p, ObjectGuid, HomeScene::Change const& next, Callback done, std::string&) {
        return stage(p,Action::Move,next.Decor.position,std::move(done));
    }
    bool Home::PlaceNative(Player& p, uint64 item, WorldPackets::Housing::HousingDecorPlace const&,
                           Callback done, std::string&) {
        assert(item == key);
        return stage(p,Action::Place,{1,-998,oldZ},std::move(done));
    }
    bool Home::Return(Player& p, ObjectGuid, Callback done, std::string&) {
        return stage(p,Action::Return,{},std::move(done));
    }
    unsigned removalReplies = 0;
    void Home::RemovalReplied(Player& p, ObjectGuid guid) {
        assert(&p == &owner && guid == ObjectGuid{123});
        assert(replies.size() == 1 && (replies.front() == Reply{p.guid,guid,HOUSING_RESULT_SUCCESS,{}}));
        ++removalReplies;
    }
    std::optional<GuestOffers::Offer> GuestOffers::Resolve(Player& p, ObjectGuid guid) {
        auto* item = ledger.AtHouse(81,guid.id);
        if (!p.IsPropertyGuest() || !p.grantRevision || !item || ledger.Pending(item->Key)) return {};
        return GuestOffers::Offer{{item->Key,p.guid.id,location,400,1},p.grantRevision,item->Revision};
    }
    bool Home::GuestMoveNative(Player& p, uint64 item, Grant const& grant, uint64 revision,
                               ::Move const& packet, Callback done, std::string&) {
        assert(item == key && revision == p.grantRevision);
        return stage(p,Action::Move,packet.Position.Pos,std::move(done),grant);
    }
}
void enter(Player& p, uint64 grantRevision = 77) {
    GuestEditor::Arrived(p);
    GuestOffers::complete(p,grantRevision);
    assert(GuestEditor::Handle(p,true) && GuestEditor::Active(p) && p.editing);
}
void setup(bool placed = true) {
    Item item;
    item.Key = key;
    item.Author = item.Account = 101;
    item.Decor = 37;
    item.Revision = 4;
    if (placed) {
        item.Revision = 5;
        item.Status = State::Placed;
        item.Placed = Placement{location,123,101,{1,-998,oldZ}};
        house.placed[{123}] = {};
    }
    assert(ledger.Load({item}));
    for (Player* p : {&guest,&other})
        if (!p->editing) enter(*p);
}
void finish(bool committed = true) {
    assert(pending);
    bool placing = !current().Placed;
    ledger.Finish(key,committed);
    if (!current().Placed) house.placed.clear();
    std::exchange(pending,{})(committed); // PLACE receipt precedes mesh creation
    if (placing && committed) house.placed[{123}] = {};
}
void send(Player& player, auto packet) {
    message.clear();
    assert(GuestPackets::Handle(player,packet) || HomePackets::Handle(player,house,packet));
}
void expect(Player& p, HousingResult result, std::optional<bool> locked = {}) {
    Reply expected{p.guid,{123},RpsHousing::WireResult(result),locked};
    assert(!replies.empty() && replies.front() == expected);
    replies.erase(replies.begin());
}
void selectCopy(Player& p) {
    send(p,Lock{});
    expect(p,HOUSING_RESULT_SUCCESS,true);
}
Move drag(float y, float z, bool basic = false) {
    Move packet;
    packet.Position.Pos = {1,y,z};
    packet.IsBasicMove = basic;
    return packet;
}
void writeMove(Player& p, Move packet, bool committed = true) {
    send(p,packet);
    assert(pending && replies.empty());
    finish(committed);
    expect(p,committed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
}
void deny(Player& p, Move packet, bool conflict = false) {
    auto const before = current();
    send(p,packet);
    expect(p,HOUSING_RESULT_INVALID_INTERACTION);
    assert(!pending && current().Revision == before.Revision && current().Placed->Position == before.Placed->Position);
    if (conflict) assert(message.find("заново") != std::string::npos);
}
void race(Player& a, Player& b, bool basic) {
    setup();
    house.mode = basic ? HOUSING_EDITOR_MODE_BASIC_DECOR : HOUSING_EDITOR_MODE_EXPERT_DECOR;
    selectCopy(a);
    selectCopy(b);
    writeMove(a,drag(-999,oldZ,basic));
    assert(current().Revision == 6);
    deny(b,drag(-998,raisedZ,basic),true);
    selectCopy(b);
    writeMove(b,drag(-999,raisedZ,basic));
    assert(current().Revision == 7);
    deny(a,drag(-999.262f,oldZ,basic),true);
    deny(a,drag(-999.262f,oldZ,!basic));
    assert((current().Placed->Position == Point{1,-999,raisedZ}));
    selectCopy(a);
    writeMove(a,drag(-999.262f,raisedZ,basic));
    assert(current().Revision == 8 && current().Placed->Position.Z == raisedZ);
}
void place() {
    setup(false);
    assert(HomePackets::Handle(owner,house,WorldPackets::Housing::HousingDecorPlace{}));
    finish();
    expect(owner,HOUSING_RESULT_SUCCESS);
    writeMove(owner,drag(-999,oldZ,true));
    house.mode = HOUSING_EDITOR_MODE_EXPERT_DECOR;
    writeMove(owner,drag(-998,oldZ),false);
    writeMove(owner,drag(-997,oldZ));
    selectCopy(guest);
    writeMove(guest,drag(-997,raisedZ));
    deny(owner,drag(-999,oldZ,true),true);
}
void delayed() {
    setup();
    Move packet = drag(-999,oldZ,true);
    deny(owner,packet);
    selectCopy(owner);
    send(owner,packet);
    send(owner,Lock{{123},false});
    assert(replies.empty());
    send(owner,Lock{});
    expect(owner,HOUSING_RESULT_TOO_MANY_REQUESTS,false);
    finish();
    expect(owner,HOUSING_RESULT_SUCCESS);
    expect(owner,HOUSING_RESULT_SUCCESS,false);
    deny(owner,packet);
    selectCopy(owner);
    send(owner,packet);
    HomePackets::EndEditor(owner);
    finish();
    assert(replies.empty());
    deny(owner,packet);
}
void identity() {
    setup();
    Move packet = drag(-999,oldZ);
    selectCopy(owner);
    ++owner.instance;
    deny(owner,packet);
    selectCopy(owner);
    owner.login.reset(&owner,[](Player*){});
    deny(owner,packet);
    selectCopy(owner);
    ++owner.visit.Generation;
    deny(owner,packet);
    --owner.visit.Generation;
    selectCopy(owner);
    ++key;
    setup(); // same GUID, entry, revision and coordinates but a different physical copy
    deny(owner,packet);
    packet.DecorGuid = {456};
    assert(!HomePackets::Handle(owner,house,packet));
    assert(!HomePackets::Handle(owner,house,Lock{{456},true}));
}
void returnCopy(bool basic) {
    setup();
    house.mode = basic ? HOUSING_EDITOR_MODE_BASIC_DECOR : HOUSING_EDITOR_MODE_EXPERT_DECOR;
    auto remove = [] {
        assert(HomePackets::Handle(owner,house,WorldPackets::Housing::HousingDecorRemove{}));
        assert(pending && replies.empty() && removalReplies == 0);
    };
    remove();
    finish(false);
    expect(owner,HOUSING_RESULT_DB_ERROR);
    remove();
    ++owner.instance;
    finish();
    assert(replies.empty() && removalReplies == 0);
    setup();
    remove();
    finish();
    expect(owner,HOUSING_RESULT_SUCCESS);
    assert(removalReplies == 1);
}
void staleReturn(bool basic) {
    setup(false);
    missing = true;
    house.mode = basic ? HOUSING_EDITOR_MODE_BASIC_DECOR : HOUSING_EDITOR_MODE_EXPERT_DECOR;
    auto reject = [](ObjectGuid guid) {
        WorldPackets::Housing::HousingDecorPlace packet;
        packet.DecorGuid = guid;
        assert(HomePackets::Handle(owner,house,packet));
        auto result = guid.id == 123 ? HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE : HOUSING_RESULT_INVALID_INTERACTION;
        assert(replies.size() == 1 && (replies.front() == Reply{owner.guid,guid,result,{}}));
        replies.clear();
        assert(!pending && current().Revision == 4 && !current().Placed && house.placed.empty());
    };
    for (auto guid : {ObjectGuid{123}, ObjectGuid{1051}}) {
        Battlenet::deletes.clear();
        retired = guid;
        Battlenet::refreshing = true;
        account.data.Decor.held = guid;
        HomePackets::RefreshCatalog(owner,house); // still a live offer
        account.data.Decor.held = {};
        house.placed.emplace(guid,Housing::PlacedDecor{});
        HomePackets::RefreshCatalog(owner,house); // still in the house
        house.placed.clear();
        HomePackets::RefreshCatalog(guest,house); // never the owner's shelf
        assert(Battlenet::deletes.empty() && retired == guid);
        HomePackets::RefreshCatalog(owner,house); // editor reopened after /reload
        assert(Battlenet::deletes == std::vector<ObjectGuid>{guid} && retired == guid);
        Battlenet::deletes.clear();
        Battlenet::refreshing = false;
        reject({1052}); // forged
        account.data.Decor.held = guid;
        reject(guid); // an active account row must never be purged
        account.data.Decor.held = {};
        assert(Battlenet::deletes.empty() && retired == guid);
        reject(guid);
        reject(guid); // duplicate
        assert(Battlenet::deletes == std::vector<ObjectGuid>{guid});
    }
}
void contention() {
    setup();
    selectCopy(owner);
    selectCopy(guest);
    send(guest,drag(-998,raisedZ));
    send(owner,drag(-999,oldZ));
    expect(owner,HOUSING_RESULT_TOO_MANY_REQUESTS);
    finish(false);
    expect(guest,HOUSING_RESULT_DB_ERROR);
    writeMove(owner,drag(-999,oldZ)); // guest rollback did not invalidate the owner
    deny(guest,drag(-998,raisedZ),true);
    selectCopy(guest);
    send(guest,drag(-999,raisedZ));
    send(owner,drag(-997,oldZ));
    expect(owner,HOUSING_RESULT_TOO_MANY_REQUESTS);
    finish();
    expect(guest,HOUSING_RESULT_SUCCESS);
    deny(owner,drag(-997,oldZ),true);
    assert(current().Revision == 7 && current().Placed->Position.Z == raisedZ);
}
void pendingRace(Player& a, Player& b, bool basic) {
    setup();
    house.mode = basic ? HOUSING_EDITOR_MODE_BASIC_DECOR : HOUSING_EDITOR_MODE_EXPERT_DECOR;
    selectCopy(a);
    selectCopy(b);
    auto loser = drag(-999,oldZ,basic);
    send(a,drag(-998,raisedZ,basic));
    assert(pending && ledger.Pending(key) && replies.empty());
    GuestEditor::Update();
    assert(GuestEditor::Active(guest) && GuestEditor::Active(other));
    send(b,loser);
    // B's actual rejection must precede A's receipt and cannot replace A's write.
    expect(b,b.IsPropertyGuest() ? HOUSING_RESULT_INVALID_INTERACTION : HOUSING_RESULT_TOO_MANY_REQUESTS);
    assert(pending && ledger.Pending(key) && replies.empty());
    assert((current().Revision == 5 && current().Placed->Position == Point{1,-998,oldZ}));
    finish();
    expect(a,HOUSING_RESULT_SUCCESS);
    assert((current().Revision == 6 && current().Placed->Position == Point{1,-998,raisedZ}));
    deny(b,loser);
    selectCopy(b);
    writeMove(b,drag(-999,raisedZ,basic));
    assert((current().Revision == 7 && current().Placed->Position == Point{1,-999,raisedZ}));
    deny(a,drag(-998,oldZ,basic),true);
}
void revokeAndReenter(bool basic) {
    setup();
    house.mode = basic ? HOUSING_EDITOR_MODE_BASIC_DECOR : HOUSING_EDITOR_MODE_EXPERT_DECOR;
    selectCopy(owner);
    selectCopy(guest);
    auto packet = drag(-998,raisedZ,basic);
    GuestEditor::Changed(guest.guid,house.property);
    deny(guest,packet); // the refreshed permission is still being read
    GuestOffers::complete(guest,0);
    assert(!guest.editing && !GuestEditor::Active(guest) && GuestEditor::Active(other));
    send(guest,Lock{});
    expect(guest,HOUSING_RESULT_INVALID_INTERACTION,false);
    deny(guest,packet);
    enter(guest,78);
    deny(guest,packet); // same revision and object, no new selection
    selectCopy(guest);
    GuestEditor::Leave(guest);
    deny(guest,packet);
    guest.login.reset(&guest,[](Player*){});
    enter(guest,78);
    deny(guest,packet);
    selectCopy(guest);
    send(guest,packet);
    assert(pending && replies.empty());
    GuestEditor::Leave(guest);
    finish();
    assert(replies.empty() && current().Revision == 6 && current().Placed->Position.Z == raisedZ);
    enter(guest,78);
    deny(guest,packet);
    deny(owner,drag(-999,oldZ,basic),true);
    selectCopy(guest);
    writeMove(guest,drag(-999,raisedZ,basic));
    assert(current().Revision == 7);
}
int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    std::string_view test = argv[1];
    bool basic = argc == 3 && std::string_view(argv[2]) == "basic";
    if (test == "owner") race(owner,guest,false);
    else if (test == "basic") race(owner,guest,true);
    else if (test == "guests") race(guest,other,false);
    else if (test == "place") place();
    else if (test == "return") returnCopy(basic);
    else if (test == "retired") staleReturn(basic);
    else if (test == "unlock") delayed();
    else if (test == "identity") identity();
    else if (test == "contention") contention();
    else if (test == "owner-first") pendingRace(owner,guest,basic);
    else if (test == "guest-first") pendingRace(guest,owner,basic);
    else if (test == "two-guests") pendingRace(guest,other,basic);
    else if (test == "revoke") revokeAndReenter(basic);
    else return 1;
    assert(replies.empty() && !pending);
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class HomePacketTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Chat", "Housing", "HousingPackets", "ObjectAccessor", "ObjectGuid",
                     "Player", "WorldSession", "RoleplayProperty"):
            (tmp / (name + ".h")).touch()
        shutil.copyfile(RP / "RoleplayCollectionGuestEditor.cpp", tmp / "RoleplayCollectionGuestEditor.cpp")
        # Exercise the unmodified packet implementations up to the unrelated dye and delete handlers.
        source = (RP / "RoleplayCollectionHomePackets.cpp").read_text(encoding="utf-8")
        start = source.index("namespace RpsCollection::HomePackets")
        end = source.index("    bool Handle(Player& player, Housing& house, Packets::HousingDecorSetDyeSlots")
        (tmp / "home.inc").write_text(source[start:end] + "}\n", encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        build_probe(tmp, RP / "RoleplayServerCollection.cpp")

    def test_owner_expert_does_not_restore_stale_guest_height(self):
        subprocess.run([self.tmp / "probe", "owner"], cwd=self.tmp, check=True)

    def test_basic_and_expert_share_the_same_selection_guard(self):
        subprocess.run([self.tmp / "probe", "basic"], cwd=self.tmp, check=True)

    def test_two_authorized_guests_must_reselect_after_each_others_moves(self):
        subprocess.run([self.tmp / "probe", "guests"], cwd=self.tmp, check=True)

    def test_place_auto_selection_and_rollback_preserve_continuous_edit(self):
        subprocess.run([self.tmp / "probe", "place"], cwd=self.tmp, check=True)

    def test_return_marker_only_after_successful_reply_in_original_instance(self):
        for mode in ("basic", "expert"):
            with self.subTest(mode=mode):
                subprocess.run([self.tmp / "probe", "return", mode], cwd=self.tmp, check=True)

    def test_rejected_stale_drag_only_repeats_a_confirmed_removal_once(self):
        for mode in ("basic", "expert"):
            with self.subTest(mode=mode):
                subprocess.run([self.tmp / "probe", "retired", mode], cwd=self.tmp, check=True)

    def test_early_unlock_and_exit_retire_selection_and_late_reply(self):
        subprocess.run([self.tmp / "probe", "unlock"], cwd=self.tmp, check=True)

    def test_login_instance_generation_item_identity_and_native_fallback(self):
        subprocess.run([self.tmp / "probe", "identity"], cwd=self.tmp, check=True)

    def test_move_during_guest_write_cannot_skip_result_or_revive_stale_pose(self):
        subprocess.run([self.tmp / "probe", "contention"], cwd=self.tmp, check=True)

    def test_second_editor_gets_refusal_before_first_commit_and_cannot_replay_after(self):
        for mode in ("basic", "expert"):
            for case in ("owner-first", "guest-first", "two-guests"):
                with self.subTest(mode=mode, case=case):
                    subprocess.run([self.tmp / "probe", case, mode], cwd=self.tmp, check=True)

    def test_revoke_regrant_and_reentry_require_new_selection_and_suppress_late_reply(self):
        for mode in ("basic", "expert"):
            with self.subTest(mode=mode):
                subprocess.run([self.tmp / "probe", "revoke", mode], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
