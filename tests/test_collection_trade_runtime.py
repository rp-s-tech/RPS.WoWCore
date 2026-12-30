"""Drive the real WORLD trade commands, parser, ledger and packet formatting without a server."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
RP = ROOT / "src/server/game/RolePlay"

# Only the external boundaries are simulated. Store replies are delivered explicitly
# so each test controls their order relative to logout, a new command and WORLD ticks.
ENVIRONMENT = r"""
#include "RoleplayCollectionTradeStore.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayLayer.h"
#include "RoleplayWorldModels.h"
#include "StringFormat.h"
#include <cassert>
#include <deque>
#include <map>
#include <string>

#define TC_LOG_ERROR(...) ((void)0)
#define TC_LOG_INFO(...) ((void)0)
constexpr int CHAT_MSG_WHISPER = 1, LANG_ADDON = 2, DEFAULT_LOCALE = 0;
constexpr int UNIT_NPC_FLAG_NONE = 0, UNIT_NPC_FLAG_2_NONE = 0;
struct Config {
    bool trade = true, worldDecor = true;
    bool GetBoolDefault(std::string_view key, bool fallback, bool) const {
        assert(!fallback);
        if (key == "Roleplay.WorldDecor.Enable") return worldDecor;
        assert(key == "Roleplay.ServerCollection.Trade");
        return trade;
    }
} config, *sConfigMgr = &config;
uint32 rand32() {
    static uint32 n = 0;
    return UINT32_MAX - n++ / 2;  // First ticket = 2^64-1, all outside Lua's exact double range.
}
enum class HighGuid { Player, Creature };
struct ObjectGuid {
    uint64 value = 0;
    HighGuid type = HighGuid::Player;
    static ObjectGuid const Empty;
    template<HighGuid H> static ObjectGuid Create(uint64 n) { return {n, H}; }
    uint64 GetCounter() const { return value; }
    bool IsCreature() const { return type == HighGuid::Creature; }
    bool operator==(ObjectGuid const&) const = default;
};
ObjectGuid const ObjectGuid::Empty{};
struct WorldSession {
    uint32 bnet, game;
    bool leaving = false, disconnected = false;
    std::vector<std::string> messages{};
    uint32 GetBattlenetAccountId() const { return bnet; }
    uint32 GetAccountId() const { return game; }
    bool isLogingOut() const { return leaving; }
    bool PlayerDisconnected() const { return disconnected; }
    int GetSessionDbcLocale() const { return 0; }
};
struct Creature {
    ObjectGuid id{501, HighGuid::Creature};
    uint32 entry = 99;
    bool alive = true;
    bool IsAlive() const { return alive; }
    ObjectGuid GetGUID() const { return id; }
    uint32 GetEntry() const { return entry; }
} vendor;
struct Player {
    ObjectGuid id;
    std::string name;
    mutable WorldSession session;
    RpsCollection::WorldMode mode = RpsCollection::WorldMode::Personal;
    RoleplayLayer::Context context{};
    bool inWorld = true, alive = true, combat = false, teleport = false, visible = true;
    float distance = 1;
    uint32 map = 1;
    ObjectGuid target = vendor.id;
    std::vector<std::string> packets{};
    ObjectGuid GetGUID() const { return id; }
    std::string const& GetName() const { return name; }
    WorldSession* GetSession() const { return &session; }
    bool IsAlive() const { return alive; }
    bool IsInWorld() const { return inWorld; }
    bool IsInCombat() const { return combat; }
    bool IsBeingTeleported() const { return teleport; }
    bool IsWithinDistInMap(Player const* to, float range) const {
        return map == to->map && std::max(distance, to->distance) <= range;
    }
    template<class T> bool CanSeeOrDetect(T const*) const { return visible; }
    uint32 GetMapId() const { return map; }
    ObjectGuid GetTarget() const { return target; }
    Creature* GetNPCIfCanInteractWith(ObjectGuid guid, int, int) {
        return guid == vendor.id ? &vendor : nullptr;
    }
    void SendDirectMessage(std::string const* body) { packets.push_back(*body); }
};
namespace ObjectAccessor {
    std::map<uint64, Player*> online;
    Player* FindPlayer(ObjectGuid id) {
        auto it = online.find(id.value);
        return it == online.end() ? nullptr : it->second;
    }
}
struct Phases {
    RoleplayLayer::Context GetPlayerContext(uint64 id, uint32) const {
        return ObjectAccessor::online.at(id)->context;
    }
} sRoleplayPhaseMgr;
struct ChatHandler {
    WorldSession* session;
    void SendSysMessage(std::string const& text) { session->messages.push_back(text); }
};
namespace WorldPackets::Chat {
    struct Chat {
        std::string data;
        void Initialize(int type, int lang, Player* from, Player* to, std::string const& body,
                        int, char const*, int, std::string_view prefix) {
            assert(type == CHAT_MSG_WHISPER && lang == LANG_ADDON && from == to && prefix == "NN_DTRADE");
            data = body;
        }
        std::string const* Write() const { return &data; }
    };
}
struct Catalog {
    char const* Name[1] = {"Oak"};
    Catalog const* LookupEntry(uint32 id) const { return id == 37 ? this : nullptr; }
} sHouseDecorStore;
namespace RpsWorldDecor::Store {
    bool writable = true;
    bool Writable() { return writable; }
}
namespace RpsWorldDecor::Plot {
    bool InCatalog(uint32 entry) { return entry == 37 || Models::IsReserved(entry); }
}
namespace RpsCollection {
    bool world = true, enabled = true;
    bool IsWorldThread() { return world; }
    bool Enabled() { return enabled; }
    WorldMode ResolveWorldMode(Player const& p) { return p.mode; }
    namespace World {
        Ledger ledger;
        uint64 issued = 800, finishes = 0, unloaded = 0;
        Ledger const& Inventory() { return ledger; }
        uint64 AllocateTradeItemId() { return ++issued; }
        bool HasTradeCapacity(uint32 account) { return ledger.HasTradeCapacity(account, unloaded); }
        bool ReserveTrade(Item const& item, uint64 rev, uint32 account) {
            return ledger.BeginTrade(item, rev, account);
        }
        void Finish(Batch const& batch, bool success) {
            assert(batch.size() == 1 && ledger.Pending(batch.front()));
            ++finishes;
            ledger.Finish(batch.front(), success);
        }
    }
    namespace Trade::Store {
        bool available = true;
        unsigned updates = 0;
        std::vector<Deal> writes, checks;
        std::deque<std::function<void(Outcome)>> results;
        std::deque<std::function<void(std::vector<Product>)>> reads;
        bool Update() { ++updates; return available; }
        void Commit(Deal const& d, std::function<void(Outcome)> done) {
            writes.push_back(d);
            results.push_back(std::move(done));
        }
        void Resolve(Deal const& d, std::function<void(Outcome)> done) {
            checks.push_back(d);
            results.push_back(std::move(done));
        }
        std::optional<Item> selling;
        void Products(uint32 entry, Item const* buyback, std::function<void(std::vector<Product>)> done) {
            assert(entry == 99);
            selling = buyback ? std::optional<Item>(*buyback) : std::nullopt;
            reads.push_back(std::move(done));
        }
        void reply(Outcome status) {
            assert(!results.empty());
            auto done = std::move(results.front());
            results.pop_front();
            done(status);
        }
        Product const product{37, 4, 101, 30, 2};
        void catalog(std::vector<Product> rows = {product}) {
            assert(!reads.empty());
            auto done = std::move(reads.front());
            reads.pop_front();
            done(std::move(rows));
        }
    }
}
#include "RoleplayCollectionTrade.cpp"
"""

SCENARIOS = r"""
using namespace RpsCollection;
using namespace RpsCollection::Trade;
using World::ledger;
using World::finishes;

constexpr uint64 key = 9007199254740993ULL;
constexpr uint64 revision = 9007199254740995ULL;
std::string const copyId = "9007199254740993";
std::string const sale = "give " + copyId + " 9007199254740995 102 101";
std::string const gift = "give " + copyId + " 9007199254740995 102 0";
std::string const sell = "sell " + copyId + " 9007199254740995 99";
std::string const buy = "buy 37 4 99";
Player a{{101}, "Alice", {11, 51}}, b{{102}, "Bob", {12, 52}}, c{{103}, "Cara", {13, 53}};
Player other{{104}, "Dana", {14, 54}};

Item copy(uint64 id = key) {
    Item item;
    item.Key = id; item.Revision = revision;
    item.Author = 77; item.Account = 11;
    item.Decor = 37; item.Colors = {5, 6, 9};
    return item;
}
void refused(Player& p, std::string const& args, std::string const& error = "ERR") {
    auto n = p.packets.size(), writes = Store::writes.size();
    Execute(p, args);
    assert(p.packets.size() == n + 1 && p.packets.back() == error);
    assert(Store::writes.size() == writes);
}
std::string ticket(Player const& p) {
    auto const& packet = p.packets.back();
    assert(packet.starts_with("OFFER|"));
    return packet.substr(6, packet.find('|', 6) - 6);
}
void unchanged() {
    assert(ledger.Available(11) == std::vector<uint64>{key} && ledger.Available(12).empty());
    assert(ledger.Find(key)->Revision == revision && !ledger.Pending(key));
}
void closed() {
    assert(Offers.empty() && Active.empty() && Reading.empty());
    assert(Store::results.empty() && Store::reads.empty());
    assert(!ledger.Busy(11) && !ledger.Busy(12));
}
void gates(std::string const& op) {
    if (op == "disabled") config.trade = false;
    if (op == "world_off") config.worldDecor = false;
    if (op == "collection_off") enabled = false;
    if (op == "unready") Store::available = false;
    if (op != "cold") Update();
    if (op == "map_thread") world = false;
    if (op == "readonly") RpsWorldDecor::Store::writable = false;
    assert(!CanStart(a));
    refused(a, sale);
    refused(b, buy);
    assert(Store::writes.empty() && !finishes);
    if (!config.trade || !config.worldDecor || !enabled) assert(Store::updates == 0);
    unchanged();
}
void protocol() {
    assert(Parse("accept 18446744073709551615")->Key == UINT64_MAX);
    assert(Parse("give 1 1 18446744073709551615 4294967295")->Peer == UINT64_MAX);
    assert(Commission(UINT32_MAX) == 214748365);
    for (auto args : {"list 0", "list 1 0", "list 1 4294967296", "list 1 43 extra", "list 2 43",
                      "shop 1 43", "item 01", "accept 0", "cancel -1", "accept 1.0", "accept 1e5",
                      "accept 18446744073709551616", "give 1 1 2 00", "give 1 1 2 4294967296",
                      "give 1 18446744073709551615 2 0", "sell 1 1 0", "buy 1 1 1 extra"})
        refused(a, args);
    Execute(a, "item " + copyId);
    assert(a.packets[a.packets.size()-3] == "LIST|1|1|0" && a.packets.back() == "END");
    assert(a.packets[a.packets.size()-2] == "ITEM|9007199254740993|9007199254740995|37|5|6|9");
    Execute(a, sale);
    assert(a.packets.back() == "OFFER|18446744073709551615|1|0|Bob|9007199254740993|37|5|6|9|101|6|60");
    assert(b.packets.back() == "OFFER|18446744073709551615|1|1|Alice|9007199254740993|37|5|6|9|101|6|60");
    assert(b.session.messages.back().find("Oak") != std::string::npos);
    refused(b, "accept 18446744073709551614", "ERR|18446744073709551614");
    Execute(a, "cancel 18446744073709551615");
    assert(b.packets.back() == "DONE|18446744073709551615|0|CANCELLED");
    assert(b.session.messages.back().find(copyId) == std::string::npos);
    assert(Store::writes.empty() && finishes == 1);
    unchanged();
}
void compete() {
    Execute(a, gift);
    auto token = ticket(b);
    assert(b.packets.back().ends_with("|0|1|Alice|9007199254740993|37|5|6|9|0|0|60"));
    assert(ledger.Available(11).empty() && ledger.Pending(key));
    refused(a, "accept " + token, "ERR|" + token);
    refused(c, "accept " + token, "ERR|" + token);
    refused(c, "cancel " + token, "ERR|" + token);
    refused(a, sale);
    refused(b, "shop");
    c.session.bnet = 11;  // A second character sharing the seller's shelf.
    refused(c, "give " + copyId + " 9007199254740995 104 0");
    Execute(c, "list");
    assert(c.packets[c.packets.size()-2] == "LIST|1|1|0");
    Item placed = copy();
    placed.Status = State::Placed; placed.Placed = Placement{};
    placed.Placed->Object = 7; placed.Placed->Placer = 103;
    ++placed.Revision;
    assert(!ledger.Begin(placed, revision));
    Execute(b, "cancel " + token);
    assert(a.packets.back() == "DONE|" + token + "|0|DECLINED");
    refused(b, "accept " + token, "ERR|" + token);
    assert(finishes == 1 && Store::writes.empty());
    unchanged();
    Execute(a, gift);
    auto next = ticket(b);
    assert(next != token);
    refused(b, "accept " + token, "ERR|" + token);
    Execute(b, "accept " + next);
    auto const& deal = Store::writes.at(0);
    assert(deal.Type == Kind::Gift && !deal.Price && !deal.Fee);
    Store::reply(Outcome::Committed);
    assert(ledger.Find(key)->Account == 12 && finishes == 2);
}
void invalidated(std::string const& op) {
    Execute(a, sale);
    auto token = ticket(b);
    if (op == "service") a.mode = WorldMode::Service;
    else if (op == "revoked") b.mode = WorldMode::Denied;
    else if (op == "phase") ++a.context.PhaseId;
    else if (op == "layer") b.context.LayerMask = 2;
    else if (op == "hidden") b.visible = false;
    else if (op == "far") a.distance = 15.1f;
    else if (op == "combat") b.combat = true;
    else if (op == "teleport") a.teleport = true;
    else if (op == "dead") b.alive = false;
    else if (op == "leaving") a.session.leaving = true;
    else if (op == "socket") b.session.disconnected = true;
    else if (op == "logout") Logout(a);
    else if (op == "missing") ObjectAccessor::online.erase(101);
    else if (op == "account") ++a.session.bnet;
    else if (op == "game") ++b.session.game;
    else if (op == "storage") RpsWorldDecor::Store::writable = false;
    else if (op == "timeout" || op == "late_accept")
        Offers.at(std::stoull(token)).Deadline = Clock::now();
    else assert(false);
    if (op == "socket" || op == "timeout" || op == "missing" || op == "game") Update();
    else Execute(b, "accept " + token);
    assert(Store::writes.empty() && finishes == 1);
    if (op == "game") assert(b.packets.size() == 1);
    if (op == "account") assert(a.packets.size() == 1);
    if (op == "timeout" || op == "late_accept") assert(a.packets.back() == "DONE|" + token + "|0|EXPIRED");
    if (op == "phase" || op == "logout") assert(b.packets.front().starts_with("OFFER|") && a.packets.back().ends_with("|UNAVAILABLE"));
    unchanged();
}
void payment(std::string const& op) {
    Execute(a, sale);
    auto token = ticket(b);
    Execute(b, "accept " + token);
    assert(a.packets.back() == "PENDING|" + token && b.packets.back() == a.packets.back());
    Execute(a, "cancel " + token);
    Execute(b, "accept " + token);
    assert(Store::writes.size() == 1 && !finishes && ledger.Pending(key));
    auto const& d = Store::writes.at(0);
    assert(d.Type == Kind::Sale && d.Price == 101 && d.Fee == 6);
    assert(d.Seller == 101 && d.SellerAccount == 11 && d.SellerGameAccount == 51);
    assert(d.Buyer == 102 && d.BuyerAccount == 12 && d.BuyerGameAccount == 52);
    assert(d.Next.Key == key && d.Next.Account == 12 && d.Next.Revision == revision + 1);
    assert(d.Next.Author == 77 && d.Next.Colors == copy().Colors);
    bool commit = op == "commit" || op == "resolve_commit";
    if (op.starts_with("resolve_")) {
        Logout(b);
        ObjectAccessor::online.erase(102);
        auto& pending = Offers.at(d.Token);
        pending.Deadline = Clock::now();
        Store::reply(Outcome::Unknown);
        assert(pending.Deadline > Clock::now());
        assert(ledger.Pending(key) && !finishes && Store::checks.empty());
        Execute(a, "cancel " + token);
        assert(a.packets.back() == "PENDING|" + token);
        pending.Deadline = Clock::now();  // Advance only this offer to its retry boundary.
        Update();
        assert(Store::checks.size() == 1 && Store::writes.size() == 1 && ledger.Pending(key));
        auto const& check = Store::checks.at(0);
        assert(check.Token == d.Token && check.Price == d.Price && check.Fee == d.Fee);
        assert(check.Next.Key == d.Next.Key && check.Next.Colors == d.Next.Colors);
        assert(check.Next.Revision == d.Next.Revision && check.Next.Account == d.Next.Account);
    }
    Store::reply(commit ? Outcome::Committed : op == "funds" ? Outcome::InsufficientFunds : Outcome::Rejected);
    assert(finishes == 1 && Store::writes.size() == 1);
    assert(a.packets.back() == "DONE|" + token + (commit ? "|1" : "|0|REJECTED"));
    assert((a.session.messages.back().find(copyId) != std::string::npos) == commit);
    if (op.starts_with("resolve_")) assert(b.packets.back() == "PENDING|" + token);
    else if (op == "funds") {
        assert(b.packets.back() == "DONE|" + token + "|0|FUNDS");
        assert(b.session.messages.back().find("Недостаточно") != std::string::npos);
        assert(b.session.messages.back().find(copyId) == std::string::npos);
        assert(a.session.messages.back().find("Недостаточно") == std::string::npos);
    }
    else assert(a.packets.back() == b.packets.back());
    if (!commit) unchanged();
    else {
        assert(ledger.Available(11).empty() && ledger.Available(12) == std::vector<uint64>{key});
        assert(ledger.Find(key)->Revision == revision + 1 && ledger.Find(key)->Colors == copy().Colors);
    }
    refused(a, "accept " + token, "ERR|" + token);
}

void resume() {
    Execute(a, sale);
    auto token = ticket(b);
    auto seller = a.packets.back(), buyer = b.packets.back();
    auto deadline = Clock::now() + std::chrono::seconds(27);
    Offers.at(std::stoull(token)).Deadline = deadline;
    auto resumed = [&](Player& p, std::string const& original) {
        auto count = p.packets.size();
        Execute(p, "list");
        assert(p.packets.size() == count + 1);
        auto offset = original.rfind('|') + 1;
        assert(p.packets.back().starts_with(original.substr(0, offset)));
        int seconds = std::stoi(p.packets.back().substr(offset));
        assert(seconds > 0 && seconds <= 27 && Offers.at(std::stoull(token)).Deadline == deadline);
    };
    resumed(a, seller);
    resumed(b, buyer);
    auto count = b.packets.size();
    Execute(b, "list 1 4294967295");
    assert(b.packets.size() == count + 2 && b.packets[count] == "STATE|4294967295|" + token);
    assert(b.packets.back().starts_with(buyer.substr(0, buyer.rfind('|') + 1)));
    assert(Store::writes.empty() && ledger.Pending(key));
    Execute(b, "accept " + token);
    a.packets.clear();
    Execute(a, "list");
    assert(a.packets.size() == 1 && a.packets.back() == "PENDING|" + token);
    Execute(a, "list 1 43");
    assert(a.packets.size() == 3 && a.packets[1] == "STATE|43|" + token && a.packets[2] == "PENDING|" + token);
    Offers.at(std::stoull(token)).Deadline = Clock::now();
    Update();  // A slow initial write must not trigger an overlapping receipt check.
    assert(Store::checks.empty() && Store::writes.size() == 1 && !finishes);
    Store::reply(Outcome::Rejected);
    unchanged();
    a.packets.clear();
    Execute(a, "list 1 44");
    assert(a.packets.size() == 4 && a.packets[0] == "STATE|44|0" && a.packets[1] == "LIST|1|1|0"
        && a.packets[2].starts_with("ITEM|") && a.packets[3] == "END");
    Execute(a, gift);
    auto second = ticket(b);
    assert(second != token);
    Execute(a, "list 1 45");
    assert(a.packets[a.packets.size() - 2] == "STATE|45|" + second && ticket(a) == second);
    Execute(b, "cancel " + second);
    unchanged();
}

void staleActor() {
    Execute(a, sale);
    auto token = ticket(b);
    Player previous = b;
    previous.packets.clear();
    // Same GUID and accounts, but the currently registered Player is b.
    Execute(previous, "list");
    Execute(previous, "accept " + token);
    Execute(previous, "cancel " + token);
    assert(previous.packets.empty() && Store::writes.empty() && !finishes && ledger.Pending(key));
    b.session.disconnected = true;
    Execute(b, "accept " + token);
    Execute(b, "cancel " + token);
    assert(b.packets.size() == 1 && Store::writes.empty() && !finishes);
    Update();
    assert(finishes == 1);
    unchanged();
}

void denied() {
    b.session.bnet = 11;
    refused(a, sale);
    b.session.bnet = 12;
    a.mode = WorldMode::Service;
    refused(a, sale);
    a.mode = WorldMode::Personal;
    refused(b, "give " + copyId + " 9007199254740995 103 0");
    refused(a, "give " + copyId + " 1 102 101");
    World::unloaded = TradeOwnershipLimit;
    refused(a, sale);
    World::unloaded = 0;
    auto legacy = copy(3), reserved = copy(4);
    legacy.Source = Origin::Legacy;
    reserved.Decor = RpsWorldDecor::Models::FileBase + 1;
    assert(ledger.Load({legacy, reserved}));
    refused(a, "item 3");
    refused(a, "item 4");
    refused(a, "give 3 9007199254740995 102 0");
    refused(a, "give 4 9007199254740995 102 0");
    assert(Store::writes.empty() && !finishes);
}
void lateRead(std::string const& op) {
    Execute(b, buy);
    refused(a, gift);  // Recipient is waiting on the merchant.
    if (op == "logout") Logout(b);
    else {
        Reading.at(102).Deadline = Clock::now();
        if (op == "tick") Update();
        else {
            Store::catalog();  // A callback arriving after expiry but before the next tick.
            assert(b.packets.empty() && Reading.empty() && World::issued == 800);
            Execute(b, "shop");
            Store::catalog();
            assert(b.packets.back() == "END");
            return;
        }
    }
    Execute(b, "shop");
    auto n = b.packets.size();
    Store::catalog();  // Response to the old buy must not erase the new lookup.
    assert(b.packets.size() == n && World::issued == 800);
    Store::catalog({{38, 4, 9, 0, 1}, {RpsWorldDecor::Models::FileBase, 1, 4, 1, 2}, Store::product});
    assert(b.packets.size() == n + 3 && b.packets[n] == "LIST|1|1|99");
    assert(b.packets[n+1] == "PRODUCT|37|4|101|30|2" && b.packets.back() == "END");
    Execute(a, sell);
    auto changed = copy();
    ++changed.Revision;
    assert(ledger.Load({changed}));
    Store::catalog();
    assert(a.packets.back() == "ERR" && !ledger.Pending(key) && Store::writes.empty());
}
void lastProduct() {
    for (Player* buyer : {&a, &b}) {
        Execute(*buyer, buy);
        Store::catalog({{37, 4, 101, 30, 1}});
        Execute(*buyer, "accept " + ticket(*buyer));
    }
    assert(Store::writes.size() == 2 && ledger.Pending(801) && ledger.Pending(802));
    Store::reply(Outcome::Committed);
    Store::reply(Outcome::Rejected);
    assert(ledger.Find(801)->Account == 11 && !ledger.Find(802) && !ledger.Pending(802));
    assert(a.packets.back() == "DONE|" + std::to_string(Store::writes[0].Token) + "|1");
    assert(a.session.messages.back().find("Экземпляр №801") != std::string::npos);
    assert(b.packets.back() == "DONE|" + std::to_string(Store::writes[1].Token) + "|0|REJECTED");
    auto const& message = b.session.messages.back();
    assert(message.find("802") == std::string::npos && message.find("Экземпляр") == std::string::npos);
    assert(message.find("Товары НИП") != std::string::npos && message.find("остаток") != std::string::npos);
}
void merchant() {
    assert(CanStart(a));
    a.inWorld = false;
    assert(!CanStart(a));
    a.inWorld = true;
    refused(b, sell);
    refused(a, "sell " + copyId + " 1 99");
    assert(Store::reads.empty());
    Execute(a, sell);
    assert(!CanStart(a));
    assert(Store::selling && Store::selling->Key == key && Store::selling->Account == 11
        && Store::selling->Revision == revision && Store::selling->Author == 77);
    auto packetCount = a.packets.size();
    Store::catalog({}); // Storage found no eligible purchase of this exact copy.
    assert(a.packets.size() == packetCount + 1 && a.packets.back() == "ERR");
    assert(Store::writes.empty() && Offers.empty() && !ledger.Pending(key));
    assert(CanStart(a));
    refused(a, "buy 37 4 98");
    Execute(a, "buy 37 3 99");
    assert(!Store::selling);
    Store::catalog();
    assert(a.packets.back() == "ERR");
    Execute(a, buy);
    Store::catalog({{37, 4, 101, 30, 0}});
    assert(a.packets.back() == "ERR" && World::issued == 800);
    Execute(a, buy);
    ++vendor.id.value;
    a.target = vendor.id;  // A different spawn of the same vendor entry.
    Store::catalog();
    assert(a.packets.back() == "ERR" && World::issued == 800);
    Execute(a, buy);
    Store::catalog();
    assert(a.packets.back().ends_with("|2|1|НИП 99|0|37|0|0|0|101|0|60"));
    auto token = ticket(a);
    a.packets.clear();
    Execute(a, "list");
    assert(ticket(a) == token && a.packets.back().find("|2|1|НИП 99|") != std::string::npos);
    ++vendor.entry;
    Execute(a, "accept " + token);
    assert(Store::writes.empty() && !ledger.Pending(801) && !ledger.Find(801));
    --vendor.entry;
    Execute(a, buy);
    Store::catalog();
    Execute(a, "accept " + ticket(a));
    auto const& purchase = Store::writes.at(0);
    assert(purchase.Type == Kind::BuyNpc && purchase.Next.Key == 802 && purchase.Next.Author == 101);
    assert(purchase.Price == 101 && purchase.Version == 4 && purchase.Vendor == 99);
    assert(!ledger.Find(802) && ledger.Pending(802));
    Store::reply(Outcome::Committed);
    assert(ledger.Find(802)->Account == 11 && ledger.Find(802)->Revision == 1);
    Execute(a, "sell 802 1 99");
    assert(Store::selling && Store::selling->Key == 802 && Store::selling->Revision == 1);
    Store::catalog({{37, 5, 101, 30, 1}});
    assert(!CanStart(a));
    Execute(a, "accept " + ticket(a));
    auto const& resale = Store::writes.at(1);
    assert(resale.Type == Kind::SellNpc && resale.Price == 30 && resale.Version == 5);
    assert(resale.Next.Status == State::Retired && ledger.Find(802));
    Store::reply(Outcome::Committed);
    assert(!ledger.Find(802) && finishes == 3);
    unchanged();
}
int main(int argc, char** argv) {
    assert(argc == 3 && ledger.Load({copy()}));
    ObjectAccessor::online = {{101, &a}, {102, &b}, {103, &c}, {104, &other}};
    std::string group = argv[1], op = argv[2];
    if (group == "gates") gates(op);
    else {
        Update();
        if (group == "protocol") protocol();
        else if (group == "competition") compete();
        else if (group == "denied") denied();
        else if (group == "invalidation") invalidated(op);
        else if (group == "payment") payment(op);
        else if (group == "resume") resume();
        else if (group == "stale") staleActor();
        else if (group == "late") lateRead(op);
        else if (group == "last_product") lastProduct();
        else if (group == "merchant") merchant();
        else return 1;
    }
    closed();
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class TradeRuntimeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        # A byte-for-byte copy lets quoted includes use the fixture's phase manager.
        shutil.copyfile(RP / "RoleplayCollectionTrade.cpp", tmp / "RoleplayCollectionTrade.cpp")
        for header in ("RoleplayPhaseMgr", "Chat", "ChatPackets", "Config", "Creature", "DB2Stores",
                       "Log", "ObjectAccessor", "Player", "Random", "WorldSession"):
            (tmp / (header + ".h")).touch()
        (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction = void*;\n")
        (tmp / "probe.cpp").write_text(ENVIRONMENT + SCENARIOS, encoding="utf-8")
        includes = (tmp, RP, ROOT / "src/common", ROOT / "src/common/Utilities", ROOT / "dep/fmt/include")
        cls.probe = tmp / "trade"
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-DFMT_HEADER_ONLY",
                        *(f"-I{p}" for p in includes),
                        "probe.cpp", RP / "RoleplayServerCollection.cpp", ROOT / "src/common/Utilities/StringFormat.cpp",
                        "-o", cls.probe], cwd=tmp, check=True)

    def exercise(self, group, *scenarios):
        for scenario in scenarios or (group,):
            with self.subTest(scenario=scenario):
                subprocess.run([self.probe, group, scenario], cwd=self.probe.parent, check=True, timeout=10)

    def test_idle_until_enabled_ready_and_writable_on_world(self):
        self.exercise("gates", "cold", "disabled", "world_off", "collection_off", "unready", "map_thread", "readonly")

    def test_exact_unsigned_ids_commission_and_private_packets(self):
        self.exercise("protocol")

    def test_personal_ownership_revision_capacity_and_model_filters(self):
        self.exercise("denied")

    def test_recipient_only_acceptance_contested_copy_cancel_then_reoffer(self):
        self.exercise("competition")

    def test_revalidate_both_participants_before_submit_and_during_idle_tick(self):
        self.exercise("invalidation", "service", "revoked", "phase", "layer", "hidden", "far", "combat",
                      "teleport", "dead", "leaving", "socket", "logout", "missing", "account", "game",
                      "storage", "timeout", "late_accept")

    def test_one_payment_and_unknown_reconciliation_across_disconnect(self):
        self.exercise("payment", "commit", "reject", "funds", "resolve_commit", "resolve_reject")

    def test_resume_preserves_participant_roles_and_remaining_time_without_resubmitting(self):
        self.exercise("resume")

    def test_stale_player_cannot_resume_accept_or_cancel_for_current_session(self):
        self.exercise("stale")

    def test_late_catalog_after_logout_timeout_and_changed_copy(self):
        self.exercise("late", "logout", "tick", "callback")

    def test_vendor_selection_version_stock_purchase_and_retirement(self):
        self.exercise("merchant")

    def test_only_confirmed_purchase_reports_item_id_when_two_buyers_accept_the_last_unit(self):
        self.exercise("last_product")


if __name__ == "__main__":
    unittest.main()
