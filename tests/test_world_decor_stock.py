"""Exercise the WORLD stock publisher and REMOVE callback with a recording account."""

import subprocess
import tempfile
import unittest
from pathlib import Path


if __package__:
    from .housing_packet_probe import COMPILER, GAME, RP, build_probe
else:
    from housing_packet_probe import COMPILER, GAME, RP, build_probe

OBJECT = GAME / "Entities/Object"

PROBE = r"""
#include "ObjectGuid.h"
#include "RoleplayHousingResult.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayCollectionTrade.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldStock.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <format>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>

ObjectGuid const ObjectGuid::Empty{};
#include "housing_guid.inc"
#define TC_LOG_DEBUG(...) ((void)sizeof(std::make_tuple(__VA_ARGS__)))
#define TC_LOG_ERROR(...) ((void)0)
namespace Trinity {
    template<class... T> std::string StringFormat(std::string_view format, T... args) {
        return std::vformat(format, std::make_format_args(args...));
    }
}

using RpsCollection::WorldMode;
using RpsWorldDecor::Dyes::Slots;
struct Config {
    bool Enabled = true;
    bool GetBoolDefault(std::string_view key, bool, bool) {
        assert(key == "Roleplay.ServerCollection.StockSync");
        return Enabled;
    }
} config, *sConfigMgr = &config;
struct Position {};
struct UpdateData {};
namespace RoleplayLayer { struct Context {}; }
namespace WorldPackets::Housing {
    struct HousingDecorRemoveResponse {};
    struct HousingDecorPlaceResponse {};
    struct HousingDecorMoveResponse {};
    struct HousingRedeemDeferredDecorResponse {
        ObjectGuid DecorGuid;
        uint32 SequenceIndex = 0;
        uint8 Result{};
        auto* Write() { return this; }
    };
}

// Keep CREATE and VALUES separate. A delete must target a key explicitly
// inserted into the temporary account, just as in Account::RemoveHousingDecorStorageEntry.
struct Entry {
    ObjectGuid House;
    bool Deleted = false;
    Slots Colors{};
};
struct Entries : std::map<ObjectGuid, Entry> {
    using map::map;
    Entry const* Get(ObjectGuid key) const { return contains(key) ? &at(key) : nullptr; }
};
struct Event {
    enum Kind { Values, Create, Ack, Error, Marker } Type;
    Entries Keys;
};
std::vector<Event> events;
struct WorldSession;
namespace Battlenet {
    struct Account {
        ObjectGuid Guid;
        Entries Decor;
        Account* m_housingStorageData = this;
        Account(WorldSession*, ObjectGuid id, std::string) : Guid(id) {}
        ObjectGuid GetGUID() const { return Guid; }
        void SetHousingDecorStorageEntry(ObjectGuid id, ObjectGuid house, int, std::string = {}, int = 0) {
            Decor[id] = Entry{house};
        }
        void SetHousingDecorDyeSlots(ObjectGuid id, Slots colors) { Decor.at(id).Colors = colors; }
        void RemoveHousingDecorStorageEntry(ObjectGuid id) { Decor.at(id).Deleted = true; }
        void SendUpdateToPlayer(Player* player);
        void BuildUpdateChangesMask() {}
        void ClearUpdateMask(bool) {}
        void BuildCreateUpdateBlockForPlayer(UpdateData*, Player*) {
            for (auto const& [id, entry] : Decor)
                assert(!entry.Deleted);
            events.push_back({Event::Create, Decor});
        }
    };
}
struct WorldSession {
    Battlenet::Account Account{this, ObjectGuid::Empty, {}};
    WorldPackets::Housing::HousingRedeemDeferredDecorResponse LastRedeem;
    void SendPacket(decltype(LastRedeem)* response) { LastRedeem = *response; }
    uint32 GetBattlenetAccountId() const { return 42; }
    WorldSession() { Account.Guid.SetRawValue(10, 42); }
    Battlenet::Account& GetBattlenetAccount() { return Account; }
    ObjectGuid GetBattlenetAccountGUID() const { return Account.Guid; }
    bool PlayerLogout() const { return false; }
};
struct Player {
    WorldSession Client;
    ObjectGuid Guid;
    std::set<ObjectGuid> m_clientGUIDs;
    bool Near = false;
    Player() { Guid.SetRawValue(uint64(HighGuid::Player) << 58, 101); }
    WorldSession* GetSession() { return &Client; }
    ObjectGuid GetGUID() const { return Guid; }
    bool HaveAtClient(Battlenet::Account const* account) const { return m_clientGUIDs.contains(account->GetGUID()); }
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return Near; }
    bool IsBeingTeleportedNear() const { return Near; }
    bool IsBeingTeleportedFar() const { return false; }
    uint64 GetActivePropertyId() const { return 0; }
    uint32 GetMapId() const { return 0; }
    Position GetPosition() const { return {}; }
} actor;
void Battlenet::Account::SendUpdateToPlayer(Player* player) {
    assert(player->HaveAtClient(this));
    events.push_back({Event::Values, Decor});
}
struct ChatHandler {
    explicit ChatHandler(WorldSession*) {}
    void SendSysMessage(char const*) {}
};
namespace ObjectAccessor {
    bool connected = true;
    Player* FindConnectedPlayer(ObjectGuid id) { return connected && actor.Guid == id ? &actor : nullptr; }
}
namespace RpsWorldDecor {
    namespace Models {
        uint32 OriginalId(uint32) { return 0; }
        bool IsReserved(uint32) { return false; }
        void Send(WorldSession&, std::vector<uint32> const&) {}
    }
    namespace Plot {
        uint32 ClientDecor(uint32 entry) { return entry; }
        uint32 OriginalDecor(uint32 entry) { return entry; }
        bool InCatalog(uint32 entry) { return entry == 70; }
    }
    namespace Store {
        Record live;
        uint64 pending = 0, offer = 0;
        bool GroupingEnabled() { return false; }
        Record const* Lookup(uint64 id) { return id == live.Id ? &live : nullptr; }
        bool Pending(uint64 id) { return id == pending; }
        bool IsStored(uint64, uint64, uint32) { return false; } // No legacy returns.
        bool MatchesOffer(uint64 owner, uint64 id, uint64 key) { return owner == 101 && id == offer && key == 0; }
    }
    namespace Render {
        void Refresh(uint64) {}
        struct RealmList {
            uint32 Realm = 3;
            RealmList const& GetCurrentRealmId() const { return *this; }
        } realms, *sRealmList = &realms;
        #include "render.inc"
    }
    #include "state.inc"
    std::vector<std::string> messages;
    void SendPlotMessage(Player&, std::string const& message) {
        messages.push_back(message);
        if (message.starts_with("W|"))
            events.push_back({Event::Marker, {}});
    }
    #include "publish.inc"
    Stock desired;
    bool CanEdit(Player&, Position) { return true; }
    void FillPreviews(Player&, Session&) {}
    void SyncHouse(Player&) {}
    void SendCount(Player&, Session*, bool) {}
    Stock CollectStock(Player&, Session&) { return desired; }
    void RefreshStorage(Player&, bool send = true);
    #include "refresh.inc"
    namespace Packets = WorldPackets::Housing;
    namespace Collection {
        Stock available;
        uint64 Version(uint32 account) { assert(account == 42); return 0; }
        bool ResolveOffer(Store::Record& row) {
            assert(row.Owner == 101 && row.BnetAccountId == 42 && row.Entry == 70);
            auto it = available.find(Render::DecorGuid(row.Id, row.Entry));
            if (it == available.end() || Store::Pending(row.Id))
                return false;
            row.Dyes = it->second.Dyes;
            return true;
        }
    }
    #include "redeem.inc"
    void ReturnToStorage(uint64, ObjectGuid, uint32, uint64) {}
    uint64 rejectedInput = 0;
    void CorrectAfterReject(Player&, ObjectGuid, uint64 input, uint64 = 0) { rejectedInput = input; }
    void Stop(Player&) {}
    void Release(uint64, Offers const&) {}
    #include "retire.inc"
    namespace Actions {
        namespace Packets = WorldPackets::Housing;
        template<class Response>
        void Reply(Player&, ObjectGuid id, HousingResult result, bool = false) {
            events.push_back({result == HOUSING_RESULT_SUCCESS ? Event::Ack : Event::Error, {{id, {}}}});
        }
        void ReplyLock(Player&, ObjectGuid, HousingResult, bool, bool) { assert(false); }
        #include "completion.inc"
    }
}
namespace RpsCollection {
    namespace Trade {
        Player const* loggedOut = nullptr;
        void Logout(Player const& player) { loggedOut = &player; }
    }
    WorldMode ResolveWorldMode(Player const& p) { return RpsWorldDecor::Sessions.at(p.GetGUID().GetCounter()).Source; }
}
using namespace RpsWorldDecor;

// Identical catalog entry and truncated counter, distinct 64-bit housing keys.
ObjectGuid const a = ObjectGuid::Create<HighGuid::Housing>(1, 3, 70, 0x6FFF000000000047ULL);
ObjectGuid const b = ObjectGuid::Create<HighGuid::Housing>(1, 3, 70, 0x6FFF010000000047ULL);
Session& state = Sessions[101];
void setup(WorldMode mode = WorldMode::Service) {
    assert(PendingRemovals.empty() && ClosingKeys.empty());
    config.Enabled = true;
    state = {};
    state.Serial = 1;
    state.Editor = true;
    state.Source = mode;
    state.House = ObjectGuid::Create<HighGuid::Housing>(2, 3, 42, 81);
    state.Published = {{a, {true}}, {b, {false}}};
    state.Inventory.Previews[70] = {b};
    desired = {{b, {false}}};
    actor.Near = false;
    actor.m_clientGUIDs.insert(actor.Client.GetBattlenetAccountGUID());
    events.clear();
    messages.clear();
    WorldCatalog = false;
}
void checkDelete(size_t index, ObjectGuid key) {
    auto const& event = events.at(index);
    assert(event.Type == Event::Values && event.Keys.size() == 1 && event.Keys.at(key).Deleted);
}
auto removeCallback(ObjectGuid id = a) {
    return Actions::Completion<WorldPackets::Housing::HousingDecorRemoveResponse>(actor, id);
}
std::string checkMarker() {
    assert(events.at(0).Type == Event::Ack && events[0].Keys.contains(a));
    assert(events.at(1).Type == Event::Marker && messages.size() == 1);
    assert(messages[0].starts_with("W|1|") && messages[0].size() > 4);
    return messages[0];
}
// Model a client completing REMOVE at frame end, after applying the VALUES
// already in that batch. An immediate second DELETE would still leave a free key.
void clientFrame(std::set<ObjectGuid>& visible, size_t& next) {
    std::set<ObjectGuid> returned;
    for (; next < events.size(); ++next) {
        auto const& event = events[next];
        for (auto const& [id, entry] : event.Keys) {
            if (event.Type == Event::Ack)
                returned.insert(id);
            else if (entry.Deleted || !entry.House.IsEmpty())
                visible.erase(id);
            else
                visible.insert(id);
        }
    }
    visible.merge(returned);
}
void removeCases() {
    Store::Record row;
    row.Id = 71; row.Owner = 101; row.Entry = 70; row.Service = true;
    setup();
    std::set<ObjectGuid> visible{b}; // Only b is free before REMOVE.
    size_t next = 0;
    ClosingKeys[actor.Guid].insert(a); // Unsent close from a previous plot.
    removeCallback()(true, row);
    RefreshStorage(actor);
    FlushClosedPlots();
    clientFrame(visible, next);
    assert(visible.contains(a) && visible.contains(b));
    if (!messages.empty())
        HandleStockAck(actor, messages.front());
    FlushClosedPlots();
    clientFrame(visible, next);
    assert(visible.size() == 1 && visible.contains(b));
    std::string marker = checkMarker();
    assert(events.size() == 3 && state.Published == desired);
    checkDelete(2, a);
    HandleStockAck(actor, marker);
    FlushClosedPlots();
    RefreshStorage(actor);
    assert(events.size() == 3 && PendingRemovals.empty());
    uint32 entry = 0;
    assert(!Consume(state.Inventory.Previews, a, entry));
    assert(Consume(state.Inventory.Previews, b, entry) && entry == 70);
    assert(!Consume(state.Inventory.Previews, b, entry));

    setup();
    state.Input = 17;
    auto failure = removeCallback();
    ++state.Input;
    failure(false, row);
    assert(rejectedInput == 17);
    assert(events.size() == 1 && events[0].Type == Event::Error && state.Published.contains(a) && messages.empty());
    for (auto version : {&state.Serial, &state.EditorEpoch}) {
        setup();
        auto late = removeCallback();
        ++*version;
        late(true, row);
        assert(events.size() == 1 && messages.empty());
        checkDelete(0, a);
    }
    setup(WorldMode::Personal);
    row.Service = false;
    desired[b].Dyes = {0, 7, 9};
    state.Shelf = desired;
    removeCallback()(true, row);
    marker = checkMarker();
    assert(events.size() == 3 && events[2].Type == Event::Values && events[2].Keys.size() == 1);
    assert(!events[2].Keys.at(b).Deleted && events[2].Keys.at(b).Colors == desired.at(b).Dyes);
    HandleStockAck(actor, marker);
    FlushClosedPlots();
    checkDelete(3, a);
    assert(state.Published == desired && state.Shelf == desired);
    RetireAfterAck(actor, b);
    assert(events.size() == 4 && state.Published == desired);
    setup();
    config.Enabled = false;
    row.Service = true;
    removeCallback()(true, row);
    assert(events.size() == 2 && events[1].Type == Event::Ack && messages.empty());
    checkDelete(0, a);
    setup();
    RetireAfterAck(actor, ObjectGuid::Create<HighGuid::Housing>(1, 4, 70, a.GetRawValue(0)));
    assert(events.empty());
    for (auto id : {&Store::live.Id, &Store::pending, &Store::offer}) {
        *id = 71;
        RetireAfterAck(actor, a);
        assert(events.empty() && state.Published.contains(a));
        *id = 0;
    }
}
void unavailableCases() {
    for (auto mode : {WorldMode::Service, WorldMode::Personal}) {
        setup(mode);
        actor.m_clientGUIDs.clear();
        RefreshStorage(actor);
        assert(events.empty() && state.Published.contains(a) && state.RetryStock);
        actor.m_clientGUIDs.insert(actor.Client.GetBattlenetAccountGUID());
        RefreshStorage(actor);
        assert(events.size() == 1 && state.Published == desired && !state.RetryStock);
        checkDelete(0, a);
        RefreshStorage(actor);
        assert(events.size() == 1);
    }

    setup();
    config.Enabled = false;
    actor.m_clientGUIDs.clear();
    RefreshStorage(actor);
    assert(events.empty() && !state.RetryStock && state.Published == desired);

    for (bool restore : {false, true}) {
        setup();
        actor.m_clientGUIDs.clear();
        UpdateData data;
        assert(BuildStorage(actor, data));
        assert(events.size() == 1 && events[0].Type == Event::Create);
        assert(events[0].Keys.size() == 1 && events[0].Keys.contains(b));
        if (restore)
            desired.emplace(a, StockEntry{true});
        RefreshStorage(actor);
        assert(events.size() == 2 && events[1].Type == Event::Values);
        assert(events[1].Keys.size() == 1 && events[1].Keys.at(a).Deleted == !restore);
        RefreshStorage(actor);
        assert(events.size() == 2);
    }
}
void deferredCases() {
    Store::Record row;
    row.Id = 71; row.Owner = 101; row.Entry = 70; row.Service = true;
    for (bool teleport : {false, true}) {
        setup();
        if (teleport)
            actor.Near = true;
        else
            actor.m_clientGUIDs.clear();
        removeCallback()(true, row);
        HandleStockAck(actor, checkMarker());
        FlushClosedPlots();
        assert(events.size() == 2 && !state.Published.contains(a));
        assert(teleport ? state.RefreshAfterTeleport : state.RetryStock);
        actor.Near = false;
        actor.m_clientGUIDs.insert(actor.Client.GetBattlenetAccountGUID());
        FlushClosedPlots();
        RefreshStorage(actor);
        FlushClosedPlots();
        assert(events.size() == 3 && !state.RefreshAfterTeleport && !state.RetryStock);
        checkDelete(2, a);
    }
}
void echoCases() {
    Store::Record row;
    row.Id = 71; row.Owner = 101; row.Entry = 70; row.Service = true;
    setup();
    removeCallback()(true, row);
    std::string marker = checkMarker();
    Player other;
    other.Guid.SetRawValue(actor.Guid.GetRawValue(1), 102);
    HandleStockAck(other, marker);
    HandleStockAck(actor, "W|2|" + marker.substr(4));
    HandleStockAck(actor, marker + "0");
    FlushClosedPlots();
    assert(events.size() == 2);

    // Missing addon or lost echo. Force expiry without sleeping.
    auto& queue = PendingRemovals.at(actor.Guid);
    assert(queue.size() == 1 && queue.begin()->second.Decor == a);
    queue.begin()->second.Deadline = Clock::now() - std::chrono::seconds(1);
    FlushClosedPlots();
    checkDelete(2, a);
    HandleStockAck(actor, marker);
    FlushClosedPlots();
    assert(events.size() == 3 && PendingRemovals.empty());

    // An earlier plot's echo must never delete a key restored by its successor
    // or by the native account. Let the timeout run as well if the echo is stale.
    for (auto* restored : {&state.Shelf, &state.Published}) {
        setup();
        removeCallback()(true, row);
        ++state.Serial;
        restored->emplace(a, StockEntry{});
        HandleStockAck(actor, checkMarker());
        FlushClosedPlots();
        if (auto it = PendingRemovals.find(actor.Guid); it != PendingRemovals.end())
            for (auto& [ticket, pending] : it->second)
                pending.Deadline = Clock::now();
        FlushClosedPlots();
        assert(events.size() == 2 && restored->contains(a) && PendingRemovals.empty());
    }
    setup();
    removeCallback()(true, row);
    actor.Client.Account.Decor[a] = {};
    HandleStockAck(actor, checkMarker());
    FlushClosedPlots();
    assert(events.size() == 2 && PendingRemovals.empty());
    actor.Client.Account.Decor.erase(a);

    setup();
    removeCallback()(true, row);
    HandleStockAck(actor, checkMarker());
    ObjectAccessor::connected = false;
    FlushClosedPlots();
    ObjectAccessor::connected = true;
    HandleStockAck(actor, checkMarker());
    FlushClosedPlots();
    assert(events.size() == 2 && PendingRemovals.empty());

    setup();
    removeCallback()(true, row);
    Logout(actor);
    assert(RpsCollection::Trade::loggedOut == &actor);
    HandleStockAck(actor, checkMarker());
    FlushClosedPlots();
    assert(events.size() == 2 && PendingRemovals.empty() && ClosingKeys.empty());

    // Two removals can finish before either echo. Reply in reverse order.
    setup();
    state.Inventory.Previews.clear();
    state.Published.at(b).Placed = desired.at(b).Placed = true;
    removeCallback()(true, row);
    marker = checkMarker();
    desired.clear();
    row.Id = Render::Id(b);
    removeCallback(b)(true, row);
    assert(messages.size() == 2 && messages[1] != marker);
    assert(events.size() == 4 && events[2].Type == Event::Ack && events[2].Keys.contains(b));
    HandleStockAck(actor, messages[1]);
    FlushClosedPlots();
    checkDelete(4, b);
    HandleStockAck(actor, messages[1]);
    FlushClosedPlots();
    assert(events.size() == 5);
    HandleStockAck(actor, marker);
    FlushClosedPlots();
    checkDelete(5, a);
    assert(events.size() == 6 && PendingRemovals.empty());
}
void catalogCases() {
    setup(WorldMode::Personal);
    desired[b].Dyes = {31, 0, 45};
    state.Shelf = desired;
    desired.emplace(a, StockEntry{}); // In-flight, absent from the spendable shelf.
    RefreshStorage(actor);
    assert(messages.empty());
    WorldCatalog = true;
    RefreshStorage(actor);
    assert(messages.size() == 1 && messages.back() == "S|1|1|1|1|70,70,31,0,45,1,0");
    state.Shelf.clear();
    RefreshStorage(actor);
    assert(messages.size() == 2 && messages.back() == "S|1|2|1|1|");
    desired[a].Placed = true;
    Store::live.Id = 71;
    Store::live.Service = true;
    RefreshStorage(actor);
    assert(messages.back() == "S|1|3|1|1|");
    Store::live.Service = false;
    RefreshStorage(actor);
    assert(messages.back() == "S|1|4|1|1|70,70,0,0,0,0,1");
    // A malformed catalog key must never be reported as a valid empty shelf.
    state.Shelf.emplace(ObjectGuid::Empty, StockEntry{});
    desired = state.Shelf;
    RefreshStorage(actor);
    assert(messages.back() == "S|1|5|0|0|");
    state.Source = WorldMode::Service;
    RefreshStorage(actor);
    assert(messages.size() == 5);
}
void closeCases() {
    // Close missed its first delta. A native key restored by the ordinary
    // storage snapshot must never be dropped by the subsequent retry.
    setup();
    actor.m_clientGUIDs.clear();
    ObjectGuid native = ObjectGuid::Create<HighGuid::Housing>(1, 3, 70, 71);
    ObjectGuid other = ObjectGuid::Create<HighGuid::Housing>(1, 3, 70, 72);
    state.DeferredDeletes.insert(native);
    state.Published.emplace(other, StockEntry{});
    PublishStock(actor, state, {}, nullptr);
    assert(events.empty() && state.RetryStock);
    actor.Client.Account.Decor[native] = {};
    actor.Client.Account.Decor[other] = {};
    actor.m_clientGUIDs.insert(actor.Client.GetBattlenetAccountGUID());
    RetryAfterStop(actor, state);
    assert(!state.RetryStock && state.Published.empty() && state.DeferredDeletes.empty());
    assert(events.size() == 1 && events[0].Keys.size() == 2);
    assert(events[0].Keys.at(a).Deleted && events[0].Keys.at(b).Deleted);

    // A transfer skips the normal close. Only the old private world keys
    // survive. The next plot already published b before this update tick.
    setup();
    actor.Near = true;
    state.Published.emplace(native, StockEntry{});
    state.DeferredDeletes.insert(other);
    DeferClose(actor, state);
    assert(ClosingKeys.at(actor.Guid).size() == 2);
    state.Published = desired;
    state.DeferredDeletes.clear();
    FlushClosedPlots();
    assert(events.empty() && !ClosingKeys.empty());
    actor.Near = false;
    actor.m_clientGUIDs.clear();
    FlushClosedPlots();
    assert(events.empty() && !ClosingKeys.empty());
    actor.m_clientGUIDs.insert(actor.Client.GetBattlenetAccountGUID());
    FlushClosedPlots();
    FlushClosedPlots();
    assert(events.size() == 1 && ClosingKeys.empty());
    checkDelete(0, a);

    setup(WorldMode::Personal);
    DeferClose(actor, state);
    state.Published.clear();
    actor.Client.Account.Decor[a] = {};
    state.Shelf = desired;
    FlushClosedPlots();
    assert(events.empty() && ClosingKeys.empty());
    config.Enabled = false;
    state.Published = desired;
    DeferClose(actor, state);
    assert(ClosingKeys.empty());
}
void redeemCases() {
    auto expect = [](ObjectGuid guid) {
        auto before = state.Inventory.Previews;
        assert(Redeem(actor, 70, 44));
        auto const& reply = actor.Client.LastRedeem;
        assert(reply.SequenceIndex == 44 && reply.DecorGuid == guid);
        assert(reply.Result == RpsHousing::WireResult(guid.IsEmpty() ? HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE : HOUSING_RESULT_SUCCESS));
        assert(state.Inventory.Previews == before);
    };
    setup(WorldMode::Personal);
    state.Inventory.Previews[70] = {a, b};
    state.Published = state.Shelf = Collection::available = {{a, {}}, {b, {false, {0, 7, 9}}}};
    expect(a);
    expect(a);
    state.Published.erase(a);
    expect({});
    state.Published[a] = {true};
    expect({});
    state.Published[a] = {};
    state.Shelf.erase(a);
    expect({});
    state.Shelf[a] = {};
    Store::pending = Render::Id(a);
    expect({});
    Store::pending = 0;
    Collection::available.erase(a);
    expect({});
    Collection::available[a].Dyes = {31, 0, 45};
    expect({});
    state.Published = state.Shelf = Collection::available;
    expect({});
    // PLACE carries the exact GUID and consumes the selected dyed copy once.
    uint32 entry = 0;
    assert(TakePending(actor, b, entry) && entry == 70);
    assert(!TakePending(actor, b, entry));
    assert(state.Inventory.Previews.at(70) == std::vector<ObjectGuid>{a});
    for (auto mode : {WorldMode::Legacy, WorldMode::Service}) {
        setup(mode);
        state.Inventory.Previews[70] = {a, b};
        expect(b);
    }
}
int main(int argc, char** argv) {
    assert(argc == 2);
    assert(a != b && a.GetCounter() == b.GetCounter());
    std::string_view scenario = argv[1];
    if (scenario == "remove") removeCases();
    else if (scenario == "absent") unavailableCases();
    else if (scenario == "ack") deferredCases();
    else if (scenario == "echo") echoCases();
    else if (scenario == "close") closeCases();
    else if (scenario == "catalog") catalogCases();
    else if (scenario == "redeem") redeemCases();
    else assert(false);
}
"""


def section(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


@unittest.skipUnless(COMPILER, "Requires C++20")
class WorldStockTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        world = (RP / "RoleplayWorldDecor.cpp").read_text(encoding="utf-8")
        actions = (RP / "RoleplayWorldDecorActions.cpp").read_text(encoding="utf-8")
        render = (RP / "RoleplayWorldDecorRender.cpp").read_text(encoding="utf-8")
        guid = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        files = {
            "DatabaseEnvFwd.h": "#pragma once\nusing CharacterDatabaseTransaction = int;\n",
            "housing_guid.inc": section(guid, "ObjectGuid ObjectGuidFactory::CreateHousing(", "\n}") + "\n}",
            "render.inc": section(render, "constexpr uint64 DecorPrefix", "constexpr uint64 HousePrefix")
            + section(render, "ObjectGuid DecorGuid(", "ObjectGuid HouseGuid("),
            "state.inc": section(world, "using Offers =", "bool Allowed(")
            + section(world, "bool Consume(", "void SendPlotMessage(")
            + section(world, "uint64 SessionId(", "ObjectGuid CurrentHouse(")
            + section(world, "bool Editing(", "static HousingEditorMode ConfirmedMode(")
            + section(world, "uint64 EditorEpoch(", "bool ExpertEditing("),
            "publish.inc": section(world, "bool SyncStockEnabled(", "Stock CollectStock("),
            "refresh.inc": section(world, "void SendCatalogPages(", "void ChangeModels(")
            + section(world, "void RefreshStorage(", "void ReturnToStorage("),
            "redeem.inc": section(world, "static bool OfferedReturn(", "bool TakeForCommand(")
            + section(world, "bool TakePending(", "bool Storage("),
            "retire.inc": section(world, "std::string SendStockMarker(", "void RefreshStorage(")
            + section(world, "void Logout(", "void InvalidateOwner("),
            "completion.inc": section(actions, "struct PendingMove", "void ReplyLock(")
            + section(actions, "template<class Response>\n        Store::Callback Completion", "HousingResult ResolveParent("),
            "probe.cpp": PROBE,
        }
        for name, content in files.items():
            (tmp / name).write_text(content, encoding="utf-8")
        build_probe(tmp)

    def test_remove_order_exact_guid_and_gates(self):
        subprocess.run([self.tmp / "probe", "remove"], cwd=self.tmp, check=True)

    def test_missed_values_and_create_then_restore(self):
        subprocess.run([self.tmp / "probe", "absent"], cwd=self.tmp, check=True)

    def test_remove_when_account_missing(self):
        subprocess.run([self.tmp / "probe", "ack"], cwd=self.tmp, check=True)

    def test_remove_echo_scope_timeout_and_replay(self):
        subprocess.run([self.tmp / "probe", "echo"], cwd=self.tmp, check=True)

    def test_close_retry_preserves_native_stock(self):
        subprocess.run([self.tmp / "probe", "close"], cwd=self.tmp, check=True)

    def test_catalog_filters_inflight_and_service_offers(self):
        subprocess.run([self.tmp / "probe", "catalog"], cwd=self.tmp, check=True)

    def test_redeem_requires_a_published_available_blank_personal_copy(self):
        subprocess.run([self.tmp / "probe", "redeem"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
