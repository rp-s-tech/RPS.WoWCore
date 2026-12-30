"""Drive the real home coordinator and callback queues with controlled database replies."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


CORE = Path(__file__).resolve().parents[1]
RP = CORE / "src/server/game/RolePlay"

PROBE = r"""
#include "AsyncCallbackProcessor.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionWorld.h"
#include <cassert>
#include <format>
#include <map>
#include <memory>

#define TC_LOG_ERROR(...) ((void)0)
#define TC_LOG_DEBUG(...) ((void)0)
struct Config {
    bool sync = false;
    bool GetBoolDefault(std::string_view name, bool fallback, bool) {
        assert(name == "Roleplay.ServerCollection.StockSync" && !fallback);
        return sync;
    }
} config, *sConfigMgr = &config;
namespace Trinity {
    template<class... T> std::string StringFormat(std::string_view format, T... values) {
        return std::vformat(format,std::make_format_args(values...));
    }
}
uint32 rand32() { static uint32 n = 0; return ++n; }
struct Transaction {
    bool pinned = false;
    bool fence = false;
    void RequireSession() { pinned = true; }
    void PAppend(std::string_view sql, uint64 id) {
        assert(pinned && id == 301 && sql == "DO (SELECT revision FROM rps_collection_item WHERE itemId={} FOR UPDATE)");
        fence = true;
    }
};
struct Field {
    std::string value;
    bool IsNull() const { return value.empty(); }
    uint64 GetUInt64() const { return std::stoull(value); }
    uint8 GetUInt8() const { return uint8(GetUInt64()); }
    std::string_view GetStringView() const { return value; }
};
struct Rows {
    Field columns[6];
    Field const* Fetch() const { return columns; }
    bool NextRow() const { return false; }
};
using QueryResult = std::shared_ptr<Rows>;
QueryResult reply;
struct TransactionCallback {
    std::function<void(bool)> done;
    void AfterComplete(auto fn) { done = fn; }
};
struct QueryCallback {
    std::function<void(QueryResult)> done;
    QueryCallback&& WithCallback(auto fn) { done = fn; return std::move(*this); }
};
// Exercise lost acknowledgements and a successful commit followed by a stale read.
bool acknowledged = false, checkReady = true;
bool InvokeAsyncCallbackIfReady(TransactionCallback& cb) { cb.done(acknowledged); return true; }
bool InvokeAsyncCallbackIfReady(QueryCallback& cb) {
    if (!checkReady) return false;
    cb.done(reply); return true;
}
using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;
struct {
    unsigned commits = 0, checks = 0, fences = 0;
    std::string verification;
    QueryResult Query(char const*) { return std::make_shared<Rows>(); } // empty startup snapshot
    CharacterDatabaseTransaction BeginTransaction() { return std::make_shared<Transaction>(); }
    TransactionCallback AsyncCommitTransaction(CharacterDatabaseTransaction const& tx) {
        assert(tx->pinned); ++(tx->fence ? fences : commits); return {};
    }
    QueryCallback AsyncQuery(char const* sql) { ++checks; verification = sql; return {}; }
} CharacterDatabase;

enum class HighGuid { Housing };
struct { struct Id { uint32 Realm = 7; }; Id GetCurrentRealmId() const { return {}; } } realmList, *sRealmList = &realmList;
struct ObjectGuid {
    uint64 value = 0;
    uint64 high = 0;
    uint64 GetCounter() const { return value; }
    template<HighGuid> static ObjectGuid Create(unsigned subtype, uint32 realm, uint32 entry, uint64 id) {
        assert(subtype == 1 && realm == 7); return {id,entry};
    }
    auto operator<=>(ObjectGuid const&) const = default;
};
namespace WorldPackets::Housing {
    class HousingDecorPlace { public: float targetX = 12; ObjectGuid DecorGuid{123}; };
    class HousingDecorMove { public: ObjectGuid DecorGuid{123}; float targetX = 37; };
}
enum HousingResult { HOUSING_RESULT_SUCCESS, HOUSING_RESULT_MAX_PLACED_DECOR_REACHED };
struct Housing {
    struct PlacedDecor {
        ObjectGuid Guid{123};
        uint32 DecorEntryId = 70;
        std::array<uint32,3> DyeSlots{};
        std::string SourceValue = "RPS_COLLECTION";
        float PosX = 1, PosY = 2, PosZ = 3, RotationX = 0, RotationY = 0, RotationZ = 0, RotationW = 1, Scale = 1;
    };
    std::map<ObjectGuid,PlacedDecor> objects;
    uint32 snapshotAccount = 0;
    ObjectGuid ownerGuid{101};
    auto const& GetPlacedDecorMap() const { return objects; }
    bool GetPlacedDecor(ObjectGuid guid) const { return objects.contains(guid); }
    ObjectGuid GenerateDecorGuid(uint32 entry) const { return {1051,entry}; }
    ObjectGuid GetOwnerGuid() const { return ownerGuid; }
    uint32 GetPropertySnapshotAccount() const { return snapshotAccount; }
} house, guestSnapshot, nextHouse;
struct Projection {
    unsigned destroys = 0;
    void DespawnDecorItem(ObjectGuid guid) {
        assert(house.objects.contains(guid) && destroys == 0);
        ++destroys;
    }
} projection;
struct Player {
    uint64 id = 101;
    uint32 account = 42;
    uint64 property = 81;
    uint32 instance = 93;
    struct Visit { uint64 UnitId = 17; uint32 Generation = 6; } visit{};
    bool teleporting = false;
    bool IsBeingTeleported() const { return teleporting; }
    Visit const* GetPropertyVisit() const { return &visit; }
    std::shared_ptr<Player> login{this, [](Player*){}};
    std::weak_ptr<Player> GetWeakPtr() const { return login; }
    uint64 GetActivePropertyId() const { return property; }
    uint32 GetInstanceId() const { return instance; }
    ObjectGuid GetGUID() const { return {id}; }
    Player* GetSession() { return this; }
    uint32 GetBattlenetAccountId() const { return account; }
    bool CheckHousingDecorThrottle() { return true; }
    Housing* GetHousingByPropertyId(uint64 property) { return property == 81 && id == 101 ? &house : nullptr; }
    Housing* GetHousing() { return property == 81 ? &house : &nextHouse; }
} owner, guest{202,49};
namespace ObjectAccessor {
    bool connected = true;
    Player* FindConnectedPlayer(ObjectGuid id) {
        if (id == guest.GetGUID()) return &guest;
        return connected && id == owner.GetGUID() ? &owner : nullptr;
    }
}
namespace RpsProperty {
    struct SceneWrite {};
    std::weak_ptr<SceneWrite> guard;
    bool Enabled() { return true; }
    std::shared_ptr<SceneWrite> TrackWrite(uint64) {
        auto ticket = std::make_shared<SceneWrite>(); guard = ticket; return ticket;
    }
}
namespace RpsWorldDecor::Store { bool Writable() { return true; } }
namespace RpsWorldDecor {
    uint64 NextRemovalTicket = 0;
    std::vector<std::string> markers;
    void SendPlotMessage(Player& player, std::string const& body) {
        assert(&player == &owner && house.objects.contains({123}));
        assert(projection.destroys == 1);
        markers.push_back(body);
    }
    #include "marker.inc"
}
namespace GameTime { uint64 GetGameTime() { return 100; } }
namespace RpsCollection {
    bool catalogEnabled = true;
    bool worldThread = true;
    bool IsWorldThread() { return worldThread; }
    bool HousingCatalogEnabled() { return catalogEnabled; }
    bool guestEditor = false;
    bool GuestEditorEnabled() { return guestEditor; }
    namespace Catalog {
        uint64 offered = 301;
        ObjectGuid placement{(uint64(1) << 63) + 3,26711};
        ObjectGuid PlacementKey(Player& player, Housing const& h, uint64 itemId, uint32 entry) {
            assert(&player == &owner && &h == &house && itemId == 301 && entry == 26711);
            return placement;
        }
        bool IsOffer(ObjectGuid guid) { return guid.value > (uint64(1) << 63); }
        uint64 Resolve(Player& player, Housing const& h, ObjectGuid guid) {
            assert(&player == &owner && &h == &house && guid.value == 123);
            return offered;
        }
        void Refresh(Player& player) { assert(&player == &owner && player.GetHousing() == &house); }
    }
}

#include "RoleplayCollectionGuestAccess.h"
#include "RoleplayCollectionHome.cpp"
namespace RpsCollection {
    namespace World {
        Ledger ledger;
        Ledger const& Inventory() { return ledger; }
        bool ReserveHome(Item const& next, uint64 rev) { return ledger.Begin(next,rev); }
        void Finish(Batch const& keys, bool ok) { for (auto key : keys) ledger.Finish(key,ok); }
    }
    bool HomeAccess::Resolve(Player&, Scope& scope, std::string&) {
        scope = {Area::House,81,5001,6,0,1,17}; return true;
    }
    Housing const* GuestAccess::Resolve(Player& actor, Scope& scope, std::string&) {
        scope = {Area::House,81,5001,6,0,1,17};
        return &actor == &guest && !Home::Pending(81) ? &guestSnapshot : nullptr;
    }
    void HomeWrite::Append(CharacterDatabaseTransaction const&, Item const& old, Item const& next,
                           uint64 actor, uint64 nonce) {
        assert(actor == 101 && nonce && old.Revision+1 == next.Revision && old.Colors == next.Colors);
    }
    void HomeWrite::AppendDye(CharacterDatabaseTransaction const&, Item const& old, Item const& next,
                              uint64 actor, uint64 nonce) {
        assert(actor == 101 && nonce && old.Revision+1 == next.Revision && old.Colors != next.Colors);
        assert(old.Key == next.Key && old.Placed && next.Placed && old.Placed->Object == next.Placed->Object);
        assert(old.Placed->Position == next.Placed->Position && old.Placed->Rotation == next.Placed->Rotation);
    }
    unsigned guestWrites = 0;
    void HomeWrite::AppendGuest(CharacterDatabaseTransaction const&, Item const& old, Item const& next,
                                uint64 actor, uint64 nonce, uint64 grantRevision) {
        assert(actor == 202 && nonce && grantRevision == 77 && old.Revision + 1 == next.Revision);
        assert(next.Account == 42 && next.Placed->Placer == 101 && next.Placed->Object == 123);
        assert(old.Colors == next.Colors && old.Placed->Position.X == 12 && next.Placed->Position.X == (guestEditor ? 37 : 23));
        assert(old.Placed->Rotation == next.Placed->Rotation && old.Placed->Scale == next.Placed->Scale);
        ++guestWrites;
    }
    namespace HomeScene {
        uint64 DbId(Housing const&, ObjectGuid guid) { return guid.value; }
        bool Matches(Housing const& h, Change const& change) {
            return h.objects.contains(change.Decor.Guid) && change.OwnerGuid == h.GetOwnerGuid();
        }
        Projection* Interior(Player& player, Housing const& h) {
            return &player == &owner && player.GetHousing() == &h && !player.teleporting ? &projection : nullptr;
        }
        bool SameInstance(Projection const&, Change const& change) { return change.InstanceId == owner.instance; }
        #include "scene.inc"
        void snapshot(Change& out, Operation op) {
            out.PropertyId = 81; out.DecorId = 123; out.Op = op;
            out.MapId = 5001; out.InstanceId = 93; out.Admission = {17,6,{}};
            out.OwnerGuid = owner.GetGUID(); out.HouseGuid = {88};
        }
        HousingResult Place(Player&, Housing&, uint64 itemId, uint32 entry, std::array<uint32,3> const& dyes, Change& out) {
            assert(itemId == 301);
            snapshot(out,Operation::Place); out.Decor.DecorEntryId = entry; out.Decor.DyeSlots = dyes;
            return HOUSING_RESULT_SUCCESS;
        }
        HousingResult PlaceNative(Player& player, Housing& h, uint32 entry, std::array<uint32,3> const& dyes,
                                   WorldPackets::Housing::HousingDecorPlace const& packet, Change& out) {
            assert(&player == &owner && &h == &house && entry == 70);
            Place(player,h,301,entry,dyes,out); out.Decor.PosX = packet.targetX;
            return HOUSING_RESULT_SUCCESS;
        }
        HousingResult GuestMove(Player& actor, Housing const& h, ObjectGuid guid, Change& out) {
            assert(&actor == &guest && &h == &guestSnapshot);
            snapshot(out,Operation::Move); out.Decor = h.objects.at(guid); out.Decor.PosX = 23;
            return HOUSING_RESULT_SUCCESS;
        }
        unsigned nativeMoves = 0;
        void (*alterScene)(Change&) = nullptr;
        HousingResult GuestMoveNative(Player& actor, Housing const& h,
                                      WorldPackets::Housing::HousingDecorMove const& packet, Change& out) {
            assert(&actor == &guest && &h == &guestSnapshot && packet.DecorGuid == ObjectGuid{123});
            ++nativeMoves;
            snapshot(out,Operation::Move);
            out.Decor = h.objects.at(packet.DecorGuid);
            out.Decor.PosX = packet.targetX;
            if (alterScene) alterScene(out);
            return HOUSING_RESULT_SUCCESS;
        }
        HousingResult Remove(Player&, Housing& h, ObjectGuid guid, Change& out) {
            snapshot(out,Operation::Remove); out.Decor = h.objects.at(guid); return HOUSING_RESULT_SUCCESS;
        }
        bool Append(Housing const&, CharacterDatabaseTransaction const&, Change const&) { return true; }
        bool Publish(Player& player, Housing& h, Change const& change) {
            assert(&player == &owner && &h == &house && player.GetGUID() == change.OwnerGuid);
            assert(Home::Pending(81) && !RpsProperty::guard.expired());
            if (change.Op == Operation::Remove) h.objects.erase(change.Decor.Guid);
            else h.objects.insert_or_assign(change.Decor.Guid,change.Decor);
            return true;
        }
        unsigned offlineUpdates = 0;
        void PublishAbsent(Change const& change) {
            assert(!ObjectAccessor::connected && Home::Pending(81) && !RpsProperty::guard.expired());
            assert(change.PropertyId == 81 && change.DecorId == 123 && change.Op == Operation::Place);
            assert(change.InstanceId == 93 && change.OwnerGuid == owner.GetGUID() && change.Admission.Generation == 6);
            ++offlineUpdates;
        }
    }
}

int main(int argc, char** argv) {
    using namespace RpsCollection;
    Item item;
    item.Key = 301; item.Account = 42; item.Author = 101; item.Decor = 70;
    item.Revision = 8; item.Colors = {31,0,45};
    assert(World::ledger.Load({item}));
    Home::Initialize();
    std::vector<bool> results;
    std::string error;
    auto done = [&](bool ok) {
        assert(!Home::Pending(81) && !World::ledger.Pending(301) && RpsProperty::guard.expired());
        results.push_back(ok);
    };
    auto pending = [&] {
        assert(Home::Pending(81) && Home::Managed(81,123) && Home::Occupied(81));
        assert(World::ledger.Pending(301) && !RpsProperty::guard.expired());
        assert(!Home::Place(owner,301,done,error));
    };
    // Columns returned by Verify: revision, state, receipt, property, object, source.
    auto read = [](std::string revision, bool placed, std::string receipt) {
        reply = std::make_shared<Rows>(Rows{{{revision},{placed ? "1" : "0"},{receipt},
            {placed ? "81" : ""},{placed ? "123" : ""},{placed ? "RPS_COLLECTION" : ""}}});
        Home::Update();
    };
    if (argc == 2) {
        if (std::string_view(argv[1]) == "key") {
            Housing::PlacedDecor decor;
            auto assign = [&] { return HomeScene::AssignPlacementGuid(owner,house,decor,26711,301,nullptr); };
            assert(assign() && decor.Guid.value == 1051);
            config.sync = true;
            catalogEnabled = false;
            assert(assign() && decor.Guid.value == 1051);
            catalogEnabled = true;
            assert(assign() && decor.Guid == Catalog::placement);
            WorldPackets::Housing::HousingDecorPlace drag;
            drag.DecorGuid = Catalog::placement;
            house.objects.emplace(decor.Guid,decor);
            assert(!assign());
            house.objects.clear();
            Catalog::placement = {};
            assert(!assign());
            Catalog::placement = {1051,26711};
            assert(!assign());
            Catalog::placement = {drag.DecorGuid.value,26712};
            assert(!assign());
            assert(HomeScene::AssignPlacementGuid(owner,house,decor,26711,0,&drag) && decor.Guid == drag.DecorGuid);
            drag.DecorGuid = {1051,26711};
            assert(!HomeScene::AssignPlacementGuid(owner,house,decor,26711,0,&drag));
            return 0;
        }
        // A commit acknowledgement cannot publish the native packet pose by itself.
        WorldPackets::Housing::HousingDecorPlace packet;
        acknowledged = true;
        checkReady = false;
        auto nativeAck = [&](bool ok) {
            // The client must receive the ACK after verification but before the scene's CREATE.
            assert(ok && Home::Pending(81) && !RpsProperty::guard.expired());
            assert(World::ledger.AtHouse(81,123) && house.objects.empty());
            results.push_back(ok);
        };
        Catalog::offered = 302;
        assert(!Home::PlaceNative(owner,301,packet,nativeAck,error));
        Catalog::offered = 301;
        assert(Home::PlaceNative(owner,301,packet,nativeAck,error));
        Home::Update();
        pending();
        assert(CharacterDatabase.commits == 1 && CharacterDatabase.checks == 1);
        assert(results.empty() && house.objects.empty() && !World::ledger.AtHouse(81,123));
        checkReady = true;
        read("9",true,"ok:301:9:123");
        assert(results.size() == 1 && results.back() && house.objects.at({123}).PosX == packet.targetX);
        auto current = [] { return World::ledger.AtHouse(81,123); };
        assert(current()->Placed->Position.X == packet.targetX && current()->Colors == item.Colors);
        if (std::string_view(argv[1]) == "native") return 0;

        std::string_view test = argv[1];
        if (test.starts_with("return-")) {
            config.sync = test != "return-off";
            catalogEnabled = test != "return-no-catalog";
            auto& markers = RpsWorldDecor::markers;
            auto removeReply = [&](bool ok) {
                assert(ok && Home::Pending(81) && current() && house.objects.contains({123}));
                assert(markers.empty() && projection.destroys == 1);
                results.push_back(ok);
                if (test != "return-stale")
                    Home::RemovalReplied(owner,{123});
            };
            bool legacy = !config.sync || !catalogEnabled || test == "return-rollback";
            bool command = test.starts_with("return-command");
            if (command)
                assert(Home::ReturnItem(owner,301,done,error));
            else if (legacy)
                assert(Home::Return(owner,{123},done,error));
            else
                assert(Home::Return(owner,{123},removeReply,error));
            Home::RemovalReplied(owner,{123});
            assert(projection.destroys == 0 && markers.empty() && !Home::AcknowledgeRemoval(owner,"W|81|1"));
            if (test == "return-rollback") {
                acknowledged = false;
                read("9",true,"");
                assert(projection.destroys == 0 && markers.empty() && results.size() == 2 && !results.back());
                assert(!Home::Pending(81) && current() && house.objects.contains({123}));
                return 0;
            }
            if (test == "return-lost") {
                acknowledged = false;
                reply.reset();
                Home::Update();
                pending();
                assert(markers.empty() && results.size() == 1);
                Home::Writes.at(81).Retry = {};
                Home::Update();
            }
            if (test == "return-command-left") ++owner.instance;
            if (test == "return-command-relogin") owner.login = std::shared_ptr<Player>(&owner, [](Player*){});
            read("10",false,"ok:301:10:123");
            if (legacy || test == "return-command-left" || test == "return-command-relogin" || test == "return-stale") {
                assert(!Home::ConsumeRetired(owner,{123}));
                assert(projection.destroys == unsigned(test == "return-stale"));
                assert(markers.empty() && results.size() == 2 && results.back());
                assert(!Home::Pending(81) && !current() && house.objects.empty());
                return 0;
            }
            pending();
            assert(markers == std::vector<std::string>{"W|81|1"} && results.size() == (command ? 1u : 2u));
            assert(current() && house.objects.contains({123}) && World::ledger.Available(42).empty());
            auto const checks = CharacterDatabase.checks;
            auto marker = markers.front();
            Player reconnect{101};
            assert(!Home::AcknowledgeRemoval(reconnect,marker));
            assert(!Home::AcknowledgeRemoval(guest,marker));
            assert(!Home::AcknowledgeRemoval(owner,marker+"0"));
            ++owner.instance;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            --owner.instance;
            ++owner.property;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            --owner.property;
            ++owner.visit.Generation;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            --owner.visit.Generation;
            ++owner.visit.UnitId;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            --owner.visit.UnitId;
            owner.teleporting = true;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            owner.teleporting = false;
            worldThread = false;
            assert(!Home::AcknowledgeRemoval(owner,marker));
            worldThread = true;
            Home::Update();
            pending();
            auto& wait = *Home::Writes.at(81).Waiting;
            assert(wait.Deadline <= Home::Clock::now() + std::chrono::milliseconds(750));
            if (test.ends_with("-timeout")) {
                wait.Deadline = Home::Clock::now();
                assert(!Home::AcknowledgeRemoval(owner,marker));
            } else if (test == "return-relogin") {
                owner.login.reset();
                assert(!Home::AcknowledgeRemoval(owner,marker));
            } else if (test == "return-switch") {
                nextHouse.objects.emplace(ObjectGuid{123},Housing::PlacedDecor{});
                ++owner.property;
                ++owner.instance;
                assert(!Home::AcknowledgeRemoval(owner,marker));
                wait.Deadline = Home::Clock::now();
            } else {
                assert(Home::AcknowledgeRemoval(owner,marker));
                assert(!Home::AcknowledgeRemoval(owner,marker));
                pending();
            }
            Home::Update();
            assert(!Home::AcknowledgeRemoval(owner,marker));
            Home::Update();
            assert(!Home::Pending(81) && !Home::Occupied(81) && !World::ledger.Pending(301));
            if (test == "return-switch")
                assert(owner.GetHousing() == &nextHouse && nextHouse.objects.contains({123}));
            assert(house.objects.empty() && !current() && World::ledger.Available(42) == std::vector<Id>{301});
            assert(World::ledger.Find(301)->Colors == item.Colors && World::ledger.Find(301)->Revision == 10);
            assert(results.size() == 2 && markers.size() == 1 && CharacterDatabase.commits == 2);
            assert(CharacterDatabase.checks == checks);
            assert(!Home::ConsumeRetired(owner,{123,1}) && !Home::ConsumeRetired(guest,{123}));
            assert(!Home::ConsumeRetired(reconnect,{123}));
            ++owner.visit.Generation;
            assert(!Home::ConsumeRetired(owner,{123}));
            --owner.visit.Generation;
            ++owner.instance;
            assert(!Home::ConsumeRetired(owner,{123}));
            --owner.instance;
            assert(Home::RetiredFor(guest).empty() && Home::RetiredFor(reconnect).empty());
            if (test != "return-switch" && test != "return-relogin") {
                assert(Home::RetiredFor(owner) == std::vector<ObjectGuid>{{123}});
                assert(Home::ConsumeRetired(owner,{123}));
                assert(Home::RetiredFor(owner) == std::vector<ObjectGuid>{{123}});
                owner.teleporting = true;
                assert(Home::RetiredFor(owner).empty());
                owner.teleporting = false;
                ++owner.visit.Generation;
                assert(Home::RetiredFor(owner).empty());
                --owner.visit.Generation;
                owner.login.reset();
                Home::Update();
                assert(Home::RetiredFor(owner).empty());
            } else assert(Home::RetiredFor(owner).empty());
            assert(!Home::ConsumeRetired(owner,{123}));
            return 0;
        }

        if (std::string_view(argv[1]) == "dye") {
            HomeScene::Change change;
            HomeScene::snapshot(change, HomeScene::Operation::Dye);
            change.Decor = house.objects.at({123});
            change.PreviousDyes = item.Colors;
            change.Decor.DyeSlots = {11,0,11};
            unsigned charges = 0, refunds = 0;
            auto charge = [&](auto const& tx, uint64 nonce) {
                assert(nonce && nonce == Home::Writes.at(81).Nonce);
                assert(tx->pinned && Home::Pending(81) && World::ledger.Pending(301));
                ++charges;
            };
            auto settle = [&](bool applied) { done(applied); if (!applied) ++refunds; };
            auto paint = [&] { return Home::Dye(owner,change,charge,settle,error); };
            assert(!Home::Dye(guest,change,charge,settle,error));
            assert(!Home::Dye(owner,change,{},settle,error));
            ++change.PreviousDyes[0]; assert(!paint()); --change.PreviousDyes[0];
            ++change.Decor.Scale; assert(!paint()); --change.Decor.Scale;
            ++change.Decor.PosX; assert(!paint()); --change.Decor.PosX;
            ++change.DecorId; assert(!paint()); --change.DecorId;
            change.Op = HomeScene::Operation::Move; assert(!paint());
            assert(!Home::Move(owner,{123},change,done,error));
            change.Op = HomeScene::Operation::Dye;
            assert(charges == 0 && refunds == 0);
            acknowledged = false;
            assert(paint()); pending();
            assert(!paint() && charges == 1 && refunds == 0 && current()->Colors == item.Colors);
            Home::Update(); // No COMMIT response.
            Home::Update(); // A failed barrier must not release the debit.
            pending();
            assert(refunds == 0);
            Home::Writes.at(81).Retry = {};
            Home::Update();
            acknowledged = true;
            read("9",true,"");
            assert(refunds == 1 && current()->Colors == item.Colors && house.objects.at({123}).DyeSlots == item.Colors);
            acknowledged = false;
            assert(paint()); pending();
            reply.reset();
            Home::Update(); pending();
            assert(charges == 2 && refunds == 1 && current()->Colors == item.Colors);
            acknowledged = true;
            Home::Update();
            Home::Writes.at(81).Retry = {};
            Home::Update();
            read("10",true,"ok:301:10:123"); // commit reply lost, receipt present
            assert(current()->Colors == change.Decor.DyeSlots && current()->Revision == 10);
            assert(house.objects.at({123}).DyeSlots == current()->Colors && charges == 2 && refunds == 1);
            assert(!paint()); // stale snapshot
            change.PreviousDyes = current()->Colors;
            assert(paint() && charges == 2 && refunds == 1 && CharacterDatabase.commits == 3);
            assert(CharacterDatabase.fences == 3);
            assert(Home::Return(owner,{123},done,error));
            read("11",false,"ok:301:11:123");
            assert(World::ledger.Find(301)->Colors == change.Decor.DyeSlots && World::ledger.Available(42) == std::vector<Id>{301});
            assert(Home::Place(owner,301,done,error));
            read("12",true,"ok:301:12:123");
            assert(current()->Key == 301 && house.objects.at({123}).DyeSlots == change.Decor.DyeSlots);
            return 0;
        }

        guestSnapshot = house;
        Grant grant{301,202,current()->Placed->Location,0,1};
        bool const native = std::string_view(argv[1]) == "guest-native";
        WorldPackets::Housing::HousingDecorMove request;
        auto move = [&](Grant const& permission, uint64 revision = 77) {
            return native ? Home::GuestMoveNative(guest,301,permission,revision,request,done,error)
                          : Home::GuestMove(guest,301,permission,revision,done,error);
        };
        if (native) {
            guestSnapshot.snapshotAccount = owner.account;
            assert(!move(grant)); // Guest move commands can be enabled without the native editor.
            guestEditor = true;
            request.DecorGuid.high = 5; // Same database number, different GUID.
            assert(!move(grant));
            request.DecorGuid = {124};
            guestSnapshot.objects[{124}] = house.objects.at({123});
            guestSnapshot.objects.at({124}).Guid = {124};
            assert(!move(grant));
            request.DecorGuid = {123};
            guestSnapshot.ownerGuid = guest.GetGUID();
            assert(!move(grant));
            guestSnapshot.ownerGuid = owner.GetGUID();
            assert(!HomeScene::nativeMoves);
            // Even a malformed scene result must not promote a move into another operation.
            auto blocked = [&](void (*alter)(HomeScene::Change&)) {
                HomeScene::alterScene = alter;
                assert(!move(grant) && !Home::Pending(81) && !guestWrites && CharacterDatabase.commits == 1);
                HomeScene::alterScene = nullptr;
            };
            blocked([](auto& c){ ++c.Decor.Guid.high; });
            blocked([](auto& c){ ++c.DecorId; });
            blocked([](auto& c){ ++c.OwnerGuid.high; });
            blocked([](auto& c){ ++c.MapId; });
            blocked([](auto& c){ ++c.Admission.Generation; });
            blocked([](auto& c){ ++c.Admission.UnitId; });
            blocked([](auto& c){ c.Admission.Previewer = guest.GetGUID(); });
            blocked([](auto& c){ c.Op = HomeScene::Operation::Remove; });
            blocked([](auto& c){ ++c.Decor.DyeSlots[1]; });
            blocked([](auto& c){ c.Decor.Scale = 2; });
            blocked([](auto& c){ c.Decor.RotationZ = 1; c.Decor.RotationW = 0; });
        }
        guestSnapshot.snapshotAccount = guest.account;
        assert(!move(grant));
        guestSnapshot.snapshotAccount = owner.account;
        Grant wrong = grant; ++wrong.Character; assert(!move(wrong));
        wrong = grant; ++wrong.Location.Generation; assert(!move(wrong));
        wrong = grant; ++wrong.ItemKey; assert(!move(wrong));
        wrong = grant; wrong.Until = GameTime::GetGameTime(); assert(!move(wrong));
        wrong = grant; wrong.Actions = 2; assert(!move(wrong));
        assert(!move(grant,0));
        assert(!guestWrites && !Home::Pending(81));

        // The guest owns the receipt. The item, account and published scene remain the owner's.
        acknowledged = false;
        assert(move(grant)); pending();
        assert(!move(grant));
        read("9",true,"");
        assert(results.size() == 2 && !results.back() && guestWrites == 1);
        assert(current()->Revision == 9 && house.objects.at({123}).PosX == packet.targetX);
        assert(move(grant)); pending();
        read("10",true,"ok:301:10:123");
        assert(results.size() == 3 && results.back() && guestWrites == 2);
        assert(CharacterDatabase.verification.find("r.actorGuid=202 ") != std::string::npos);
        assert(CharacterDatabase.verification.find("i.bnetAccountId=42 ") != std::string::npos);
        float targetX = native ? request.targetX : 23;
        assert(current()->Revision == 10 && current()->Placed->Position.X == targetX && current()->Account == 42);
        assert(current()->Placed->Placer == 101 && current()->Colors == item.Colors);
        assert(house.objects.at({123}).PosX == targetX && guestSnapshot.objects.at({123}).PosX == packet.targetX);
        assert(!Home::ReturnItem(guest,301,done,error) && CharacterDatabase.commits == 3);
        return 0;
    }

    assert(Home::Place(owner,301,done,error)); pending();
    read("8",false,"");
    assert(results.size() == 1 && !results.back() && !Home::Occupied(81) && house.objects.empty());
    assert(World::ledger.Available(42) == std::vector<Id>{301});

    assert(Home::Place(owner,301,done,error));
    read("9",true,"ok:999:9:123"); // another item's receipt is inconclusive
    pending();
    assert(results.size() == 1 && house.objects.empty() && !World::ledger.AtHouse(81,123));
    Home::Writes.at(81).Retry = {}; // advance only the retry deadline
    Home::Update();
    read("9",true,"ok:301:9:123");
    assert(CharacterDatabase.commits == 2 && CharacterDatabase.checks == 3);
    assert(results.size() == 2 && results.back() && Home::Managed(81,123));
    assert(house.objects.at({123}).DyeSlots == item.Colors && World::ledger.AtHouse(81,123)->Key == 301);

    Player sibling{102};
    assert(!Home::ReturnItem(sibling,301,done,error));
    assert(!Home::Return(sibling,{123},done,error));
    assert(Home::ReturnItem(owner,301,done,error)); pending();
    read("9",true,"");
    assert(results.size() == 3 && !results.back() && Home::Occupied(81) && house.objects.size() == 1);
    assert(World::ledger.Available(42).empty());
    assert(Home::Return(owner,{123},done,error)); pending();
    read("10",false,"ok:301:10:123");
    assert(results.size() == 4 && results.back() && !Home::Occupied(81) && house.objects.empty());
    assert(World::ledger.Available(42) == std::vector<Id>{301} && World::ledger.Find(301)->Colors == item.Colors);
    assert(!Home::ReturnItem(owner,301,done,error) && CharacterDatabase.commits == 4);

    // The owner leaves after enqueue. The live guest scene still needs one notification.
    assert(Home::Place(owner,301,done,error));
    ObjectAccessor::connected = false;
    acknowledged = true;
    read("10",false,"");
    pending();
    assert(results.size() == 4 && World::ledger.Available(42).empty());
    Home::Writes.at(81).Retry = {};
    Home::Update();
    read("11",true,"ok:301:11:123");
    assert(results.size() == 5 && results.back() && HomeScene::offlineUpdates == 1);
    assert(house.objects.empty() && Home::Managed(81,123) && World::ledger.Available(42).empty());
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class HomeCommitTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("DatabaseEnv", "GameTime", "Housing", "HousingPackets", "Log", "ObjectAccessor", "ObjectGuid", "Player",
                     "Random", "RoleplayProperty", "StringFormat", "WorldSession", "Config", "RoleplayWorldDecor"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using uint32=std::uint32_t;\nusing uint64=std::uint64_t;\n")
        (tmp / "DatabaseEnvFwd.h").write_text(
            "#pragma once\n#include <memory>\nusing CharacterDatabaseTransaction=std::shared_ptr<struct Transaction>;\n")
        shutil.copyfile(RP / "RoleplayCollectionHome.cpp", tmp / "RoleplayCollectionHome.cpp")
        scene = (RP / "RoleplayCollectionHomeScene.cpp").read_text(encoding="utf-8")
        (tmp / "scene.inc").write_text(
            scene[scene.index("bool AssignPlacementGuid("):scene.index("bool SameRotation(")] +
            scene[scene.index("bool HideRemoval("):scene.index("static void RetireStorage(")], encoding="utf-8")
        world = (RP / "RoleplayWorldDecor.cpp").read_text(encoding="utf-8")
        start = world.index("std::string SendStockMarker(")
        (tmp / "marker.inc").write_text(world[start:world.index("void RetireAfterAck(", start)], encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "-I", CORE / "src/common/Utilities", "probe.cpp", RP / "RoleplayServerCollection.cpp",
                        "-o", "probe"], cwd=tmp, check=True)

    def test_receipt_confirmation_rollback_and_retry(self):
        subprocess.run([self.tmp / "probe"], cwd=self.tmp, check=True)

    def test_native_place_waits_for_receipt_before_publishing(self):
        subprocess.run([self.tmp / "probe", "native"], cwd=self.tmp, check=True)

    def test_command_and_packet_share_only_the_exact_offer_under_stock_sync(self):
        subprocess.run([self.tmp / "probe", "key"], cwd=self.tmp, check=True)

    def test_return_barrier_after_verified_native_or_command_removal(self):
        for case in ("echo", "timeout", "lost", "relogin", "switch", "stale", "rollback", "off", "no-catalog",
                     "command", "command-timeout", "command-left", "command-relogin"):
            with self.subTest(case=case):
                subprocess.run([self.tmp / "probe", "return-" + case], cwd=self.tmp, check=True)

    def test_owner_dye_validates_price_path_before_reservation_and_preserves_return(self):
        subprocess.run([self.tmp / "probe", "dye"], cwd=self.tmp, check=True)

    def test_guest_move_receipt_belongs_to_guest_and_scene_to_owner(self):
        subprocess.run([self.tmp / "probe", "guest"], cwd=self.tmp, check=True)

    def test_guest_native_move_requires_the_exact_object_and_a_translation_only(self):
        subprocess.run([self.tmp / "probe", "guest-native"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
