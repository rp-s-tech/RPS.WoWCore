/*
 * GameObjectCollectionMgr against an in-memory storage: no Player, ObjectMgr or database.
 */

#include "GameObjectCollectionMgr.h"
#include "GameObjectCollectionStorage.h"
#include "SharedDefines.h"

#include "catch2/catch_test_macros.hpp"

#include <limits>
#include <map>
#include <set>
#include <unordered_set>

namespace
{
class FakeStorage final : public IGameObjectCollectionStorage
{
public:
    std::map<std::pair<uint32 /*bnetAccountId*/, uint32 /*entry*/>, uint32> Stocks;
    // Rows starred in the collection window.
    std::set<std::pair<uint32 /*bnetAccountId*/, uint32 /*entry*/>> Favorites;
    std::map<ObjectGuid::LowType, SpawnRow> Spawns;
    // Spawns whose row is still in the world database although the core did not load them.
    std::unordered_set<ObjectGuid::LowType> SpawnRows;
    // Every attempt to write, failed ones too.
    std::size_t Writes = 0;
    // The database is unreachable: writes change nothing and report it.
    bool FailWrites = false;
    bool FailSpawnRead = false;
    bool FailSpawnCount = false;
    std::size_t WorldChecks = 0;

    std::vector<StockRow> LoadStocks() override
    {
        std::vector<StockRow> rows;
        for (auto const& [key, quantity] : Stocks)
            rows.push_back({ key.first, key.second, quantity, Favorites.contains(key) });
        return rows;
    }

    std::vector<SpawnRow> LoadSpawns() override
    {
        std::vector<SpawnRow> rows;
        if (FailSpawnRead)
            return rows;
        for (auto const& [spawnId, row] : Spawns)
            rows.push_back(row);
        return rows;
    }

    bool VerifySpawnCount(std::size_t loaded) override { return !FailSpawnCount && loaded == Spawns.size(); }

    bool SaveStocks(uint32 bnetAccountId, std::vector<Stock> const& stocks) override
    {
        ++Writes;
        if (FailWrites)
            return false;

        for (Stock const& stock : stocks)
            Write(bnetAccountId, stock);
        return true;
    }

    bool SavePlacement(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) override
    {
        ++Writes;
        if (FailWrites)
            return false;

        Write(bnetAccountId, stock);
        Spawns[spawnId] = { spawnId, bnetAccountId, stock.Entry };
        return true;
    }

    bool SaveReturn(ObjectGuid::LowType spawnId, uint32 bnetAccountId, Stock const& stock) override
    {
        ++Writes;
        if (FailWrites)
            return false;

        Spawns.erase(spawnId);
        Write(bnetAccountId, stock);
        return true;
    }

    bool SpawnRowExists(ObjectGuid::LowType spawnId) override
    {
        ++WorldChecks;
        return SpawnRows.contains(spawnId);
    }

    uint32 Quantity(uint32 bnetAccountId, uint32 entry) const
    {
        auto itr = Stocks.find({ bnetAccountId, entry });
        return itr != Stocks.end() ? itr->second : 0;
    }

    bool IsFavorite(uint32 bnetAccountId, uint32 entry) const { return Favorites.contains({ bnetAccountId, entry }); }

private:
    // Every write carries the whole row: the quantity and the star.
    void Write(uint32 bnetAccountId, Stock const& stock)
    {
        Stocks[{ bnetAccountId, stock.Entry }] = stock.Quantity;
        if (stock.Favorite)
            Favorites.insert({ bnetAccountId, stock.Entry });
        else
            Favorites.erase({ bnetAccountId, stock.Entry });
    }
};

using GameObjectCollection::ItemFacts;
using GameObjectCollection::PlaceFacts;
using GameObjectCollection::Point;
using Result = GameObjectCollectionPolicy::Result;
using Intent = GameObjectCollectionMgr::Intent;
using IntentKind = GameObjectCollectionMgr::IntentKind;
using SelectedFacts = GameObjectCollectionMgr::SelectedFacts;

constexpr uint32 ChairEntry = 1000;
constexpr uint32 LampEntry = 2000;
constexpr uint32 DoorEntry = 3000;
constexpr uint32 OwnerBnet = 7;
constexpr ObjectGuid::LowType OwnerGuid = 42;
constexpr uint32 PlacedLimit = 300;

TimePoint const Start = TimePoint() + 1h;
Point const ActorPoint{ 100.0f, 200.0f, 30.0f };
Point const NearPoint{ 110.0f, 205.0f, 30.0f };

GameObjectSettings::ActorFacts Actor(ObjectGuid::LowType playerGuid, uint32 bnetAccountId, bool modeActive = true)
{
    GameObjectSettings::ActorFacts actor;
    actor.PlayerGuid = playerGuid;
    actor.BnetAccountId = bnetAccountId;
    actor.AccountId = 900;
    actor.ModeActive = modeActive;
    return actor;
}

ItemFacts Item(uint32 entry, uint32 type, bool hasModel = true)
{
    ItemFacts item;
    item.Entry = entry;
    item.Exists = true;
    item.Type = type;
    item.HasModel = hasModel;
    return item;
}

ItemFacts Chair() { return Item(ChairEntry, GAMEOBJECT_TYPE_CHAIR); }
ItemFacts Lamp() { return Item(LampEntry, GAMEOBJECT_TYPE_GENERIC); }
ItemFacts Door() { return Item(DoorEntry, GAMEOBJECT_TYPE_DOOR); }

PlaceFacts OpenWorld()
{
    PlaceFacts place;
    place.MapId = 0;
    return place;
}

// The spawn the actor picked in the world settings mode and still has selected.
SelectedFacts Selected(ObjectGuid::LowType spawnId, ItemFacts const& item, uint32 authorBnetAccountId)
{
    SelectedFacts selected;
    selected.Spawn.SpawnId = spawnId;
    selected.Spawn.Entry = item.Entry;
    selected.Spawn.Type = item.Type;
    selected.AuthorBnetAccountId = authorBnetAccountId;
    selected.SelectedSpawnId = spawnId;
    return selected;
}

bool AllSpawnsExist(ObjectGuid::LowType /*spawnId*/)
{
    return true;
}

// A manager where Battle.net account 7 (player 42) may keep decor, chairs and mailboxes.
struct Collection
{
    FakeStorage Storage;
    GameObjectCollectionMgr Mgr;
    GameObjectSettings::ActorFacts Owner = Actor(OwnerGuid, OwnerBnet);

    explicit Collection(bool serverCollection = false) : Mgr(Storage, serverCollection)
    {
        Mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5,7,10,19"));
        Mgr.SetMaxPlacedPerAccount(PlacedLimit);
    }

    Result CheckPlace(ItemFacts const& item, TimePoint now = Start)
    {
        return Mgr.CheckPlace(Owner, item, OpenWorld(), ActorPoint, NearPoint, now);
    }

    // Both steps of placing, as the adapter runs them around the creation of the gameobject.
    Result Place(ItemFacts const& item, ObjectGuid::LowType spawnId, TimePoint now = Start)
    {
        Result const allowed = CheckPlace(item, now);
        return allowed == Result::Ok ? Mgr.CommitPlace(OwnerBnet, item.Entry, spawnId) : allowed;
    }

    // Picks the spawn up the way the core does: deleting the spawn reports it to the manager.
    Result PickUp(GameObjectSettings::ActorFacts const& actor, SelectedFacts const& selected, TimePoint now = Start)
    {
        return Mgr.PickUp(actor, selected, now, [&]
        {
            Mgr.OnSpawnDeleted(selected.Spawn.SpawnId);
            return true;
        });
    }

    uint32 Placed(uint32 entry) const
    {
        for (GameObjectCollectionMgr::ItemState const& item : Mgr.GetState(OwnerBnet).Items)
            if (item.Entry == entry)
                return item.Placed;
        return 0;
    }

    // The star as the collection window gets it.
    bool IsFavorite(uint32 entry) const
    {
        for (GameObjectCollectionMgr::ItemState const& item : Mgr.GetState(OwnerBnet).Items)
            if (item.Entry == entry)
                return item.Favorite;
        return false;
    }
};
}

TEST_CASE("Server collection keeps missing legacy spawn marks without compensating the owner", "[GameObjectCollection][server]")
{
    Collection test(true);
    test.Storage.Stocks[{ OwnerBnet, ChairEntry }] = 3;
    test.Storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    test.Storage.Spawns[101] = { 101, OwnerBnet, LampEntry };
    for (int startup = 0; startup < 2; ++startup)
    {
        test.Mgr.Load([](ObjectGuid::LowType id) { return id == 100; });
        CHECK(test.Mgr.IsProtectedSpawn(100));
        CHECK(test.Mgr.IsProtectedSpawn(101));
        CHECK_FALSE(test.Mgr.IsProtectedSpawn(102));
        test.Mgr.OnSpawnDeleted(100);
        test.Mgr.OnSpawnDeleted(101);
        CHECK(test.Mgr.IsFromCollection(100));
        CHECK(test.Mgr.IsFromCollection(101));
        CHECK(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 3);
        CHECK(test.Mgr.GetStored(OwnerBnet, LampEntry) == 0);
    }
    CHECK(test.Storage.Spawns.size() == 2);
    CHECK(test.Storage.WorldChecks == 0);
    CHECK(test.Storage.Writes == 0);
}

TEST_CASE("Permanent deletions require a verified set of legacy marks", "[GameObjectCollection][server]")
{
    Collection test(true);
    CHECK_FALSE(test.Mgr.IsProtectedSpawn(0));
    CHECK(test.Mgr.IsProtectedSpawn(102));
    test.Mgr.Load(AllSpawnsExist);
    CHECK_FALSE(test.Mgr.IsProtectedSpawn(102));

    test.Storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    test.Storage.FailSpawnRead = true;
    test.Mgr.Load(AllSpawnsExist);
    CHECK(test.Mgr.IsProtectedSpawn(100));
    CHECK(test.Mgr.IsProtectedSpawn(102));
    test.Storage.FailSpawnRead = false;
    test.Storage.FailSpawnCount = true;
    test.Mgr.Load(AllSpawnsExist);
    CHECK(test.Mgr.IsProtectedSpawn(102));
    test.Storage.FailSpawnCount = false;
    test.Mgr.Load(AllSpawnsExist);
    CHECK(test.Mgr.IsProtectedSpawn(100));
    CHECK_FALSE(test.Mgr.IsProtectedSpawn(102));
    CHECK(test.Storage.Writes == 0);
}

TEST_CASE("Server collection rejects legacy stock changes and both pickup paths before deletion", "[GameObjectCollection][server]")
{
    Collection test(true);
    test.Storage.Stocks[{ OwnerBnet, ChairEntry }] = 2;
    test.Storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    test.Mgr.Load(AllSpawnsExist);

    uint32 taken = 1;
    CHECK_FALSE(test.Mgr.GrantStarterSet(8, { { LampEntry, 1 } }));
    CHECK(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Disabled);
    CHECK(test.Mgr.Take(OwnerBnet, ChairEntry, 1, &taken) == Result::Disabled);
    CHECK(taken == 0);
    CHECK(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Disabled);
    CHECK(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::Disabled);
    CHECK(test.CheckPlace(Chair()) == Result::Disabled);
    CHECK(test.Mgr.CommitPlace(OwnerBnet, ChairEntry, 102) == Result::Disabled);
    int deleted = 0;
    for (uint32 id : { 100u, 101u })
    {
        SelectedFacts const selected = Selected(id, Chair(), OwnerBnet);
        CHECK(test.Mgr.PickUp(test.Owner, selected, Start, [&] { ++deleted; return true; }) == Result::Disabled);
    }
    CHECK(deleted == 0);
    CHECK(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
    CHECK(test.Storage.Spawns.size() == 1);
    CHECK(test.Storage.Writes == 0);
}

TEST_CASE("Server collection accepts a prepared move but never queues a bare reticle click", "[GameObjectCollection][server]")
{
    Collection test(true);
    test.Mgr.Load(AllSpawnsExist);
    test.Mgr.QueueReticle({ OwnerGuid, 0, NearPoint });
    CHECK(test.Mgr.DrainReticleRequests().empty());
    CHECK_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
    SelectedFacts const selected = Selected(101, Chair(), OwnerBnet);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, selected, Start) == Result::Ok);
    test.Mgr.QueueReticle({ OwnerGuid, 0, NearPoint });
    CHECK(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::Disabled);
    CHECK(test.Mgr.DrainReticleRequests().empty());
    CHECK_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
    REQUIRE(test.Mgr.PrepareMove(test.Owner, selected, Start) == Result::Ok);
    test.Mgr.QueueReticle({ OwnerGuid, 0, NearPoint });
    REQUIRE(test.Mgr.DrainReticleRequests().size() == 1);
    auto intent = test.Mgr.TakeIntent(OwnerGuid, Start);
    REQUIRE(intent);
    CHECK(intent->Kind == IntentKind::MoveSelected);
    CHECK(intent->SpawnId == 101);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, selected, Start) == Result::Ok);
    test.Mgr.QueueReticle({ OwnerGuid, 0, NearPoint });
    REQUIRE(test.Mgr.PrepareMove(test.Owner, Selected(102, Chair(), OwnerBnet), Start) == Result::Ok);
    CHECK(test.Mgr.DrainReticleRequests().empty());
    test.Mgr.QueueReticle({ OwnerGuid, 0, NearPoint });
    test.Mgr.CancelReticle(OwnerGuid);
    CHECK_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
    CHECK(test.Mgr.DrainReticleRequests().empty());
    CHECK(test.Mgr.CheckEdit(test.Owner, selected, Start) == Result::Ok);
    CHECK(test.Storage.Writes == 0);
}

TEST_CASE("Granted gameobjects are added to the collection of the account", "[GameObjectCollection][stock]")
{
    Collection test;

    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 3) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 5);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 1);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 5);
    REQUIRE(test.Storage.Quantity(OwnerBnet, LampEntry) == 1);
    // Another account has a collection of its own.
    REQUIRE(test.Mgr.GetStored(8, ChairEntry) == 0);
}

TEST_CASE("Grant refuses a bad count", "[GameObjectCollection][stock]")
{
    Collection test;

    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 0) == Result::BadValue);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), GameObjectCollectionPolicy::MaxQuantity + 1) == Result::BadValue);
    REQUIRE(test.Mgr.Grant(0, Chair(), 1) == Result::BadValue);

    // The stored quantity never passes the limit either.
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), GameObjectCollectionPolicy::MaxQuantity) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::BadValue);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == GameObjectCollectionPolicy::MaxQuantity);
}

TEST_CASE("Taking gameobjects away never goes below zero and keeps the row", "[GameObjectCollection][stock]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 3) == Result::Ok);

    uint32 taken = 0;
    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 2, &taken) == Result::Ok);
    REQUIRE(taken == 2);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);

    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 5, &taken) == Result::Ok);
    REQUIRE(taken == 1);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 0);
    // The empty row stays: it tells that the account already had a collection.
    REQUIRE(test.Storage.Stocks.contains({ OwnerBnet, ChairEntry }));

    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 1, &taken) == Result::NotOwned);
    REQUIRE(taken == 0);
    REQUIRE(test.Mgr.Take(OwnerBnet, LampEntry, 1) == Result::NotOwned);
    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 0) == Result::BadValue);
}

TEST_CASE("Placing takes one gameobject from the collection and marks the spawn", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);

    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Mgr.IsFromCollection(100));
    REQUIRE_FALSE(test.Mgr.IsProtectedSpawn(100));
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Storage.Spawns.contains(100));
    REQUIRE(test.Storage.Spawns[100].BnetAccountId == OwnerBnet);
    REQUIRE(test.Storage.Spawns[100].Entry == ChairEntry);

    GameObjectCollectionMgr::AccountState const state = test.Mgr.GetState(OwnerBnet);
    REQUIRE(state.PlacedTotal == 1);
    REQUIRE(state.PlacedLimit == PlacedLimit);
    REQUIRE(state.Items.size() == 1);
    REQUIRE(state.Items[0].Entry == ChairEntry);
    REQUIRE(state.Items[0].Stored == 1);
    REQUIRE(state.Items[0].Placed == 1);
}

TEST_CASE("Checking a place alone costs nothing", "[GameObjectCollection][place]")
{
    // The gameobject could not be created after the check: the collection is as it was.
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    std::size_t const writes = test.Storage.Writes;

    REQUIRE(test.CheckPlace(Chair()) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 0);
    REQUIRE(test.Storage.Writes == writes);
}

TEST_CASE("Gameobject that is not in the collection cannot be placed", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);

    // Never granted.
    REQUIRE(test.Place(Lamp(), 100) == Result::NotOwned);

    // The last one is placed: nothing is left.
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Place(Chair(), 101) == Result::NotOwned);
    REQUIRE(test.Mgr.CommitPlace(OwnerBnet, ChairEntry, 101) == Result::NotOwned);

    // Someone else's collection does not help.
    REQUIRE(test.Mgr.Grant(8, Lamp(), 1) == Result::Ok);
    REQUIRE(test.Place(Lamp(), 102) == Result::NotOwned);

    REQUIRE_FALSE(test.Mgr.IsFromCollection(101));
    REQUIRE_FALSE(test.Mgr.IsFromCollection(102));
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 1);
}

TEST_CASE("Gameobject of a forbidden type cannot be granted, placed or picked up", "[GameObjectCollection][type]")
{
    Collection test;

    REQUIRE(test.Mgr.Grant(OwnerBnet, Door(), 1) == Result::TypeNotAllowed);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, DoorEntry) == 0);
    REQUIRE(test.Storage.Writes == 0);

    // A row written by hand, or the type left the list after the grant.
    test.Storage.Stocks[{ OwnerBnet, DoorEntry }] = 2;
    test.Mgr.Load(AllSpawnsExist);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, DoorEntry) == 2);

    REQUIRE(test.Mgr.PrepareNew(test.Owner, Door(), Start) == Result::TypeNotAllowed);
    REQUIRE(test.Place(Door(), 100) == Result::TypeNotAllowed);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, DoorEntry) == 2);

    // The actor's own door, placed by a staff command.
    REQUIRE(test.PickUp(test.Owner, Selected(200, Door(), OwnerBnet)) == Result::TypeNotAllowed);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, Selected(200, Door(), OwnerBnet), Start) == Result::TypeNotAllowed);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, DoorEntry) == 2);
}

TEST_CASE("Template without a model cannot be granted or placed", "[GameObjectCollection][type]")
{
    Collection test;
    ItemFacts const invisible = Item(ChairEntry, GAMEOBJECT_TYPE_CHAIR, false);

    REQUIRE(test.Mgr.Grant(OwnerBnet, invisible, 1) == Result::NoModel);

    // The model was there when the gameobject was granted.
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.PrepareNew(test.Owner, invisible, Start) == Result::NoModel);
    REQUIRE(test.Place(invisible, 100) == Result::NoModel);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Gameobjects are placed in the common world and in an RP phase the actor may edit", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 5) == Result::Ok);

    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, NearPoint, Start) == Result::Ok);

    PlaceFacts ownPhase = OpenWorld();
    ownPhase.RpPhaseId = 55;
    ownPhase.CanEditRpPhase = true;
    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), ownPhase, ActorPoint, NearPoint, Start) == Result::Ok);
}

TEST_CASE("Dungeon, battleground, Housing map and someone else's RP phase are bad places", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 5) == Result::Ok);

    // A dungeon and a battleground are both instanced copies of a map.
    PlaceFacts dungeon = OpenWorld();
    dungeon.MapId = 36;
    dungeon.Instanced = true;
    PlaceFacts battleground = OpenWorld();
    battleground.MapId = 489;
    battleground.Instanced = true;
    PlaceFacts housing = OpenWorld();
    housing.MapId = GameObjectSettingsPolicy::HousingMapId;
    PlaceFacts houseInterior = OpenWorld();
    houseInterior.MapId = 2900;
    houseInterior.Housing = true;
    PlaceFacts foreignPhase = OpenWorld();
    foreignPhase.RpPhaseId = 55;

    for (PlaceFacts const& place : { dungeon, battleground, housing, houseInterior, foreignPhase })
        REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), place, ActorPoint, NearPoint, Start) == Result::BadPlace);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 5);
}

TEST_CASE("Point farther than 40 yards from the actor is too far", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 5) == Result::Ok);

    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { 140.0f, 200.0f, 30.0f }, Start) == Result::Ok);
    // What a forged packet may carry: the other end of the map.
    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { 150.0f, 200.0f, 30.0f }, Start) == Result::TooFar);
    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { -9000.0f, 4000.0f, 30.0f }, Start) == Result::TooFar);
}

TEST_CASE("Point that is not a number is a bad value", "[GameObjectCollection][place]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 5) == Result::Ok);

    float const nan = std::numeric_limits<float>::quiet_NaN();
    float const infinity = std::numeric_limits<float>::infinity();

    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { nan, 200.0f, 30.0f }, Start) == Result::BadValue);
    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { 100.0f, infinity, 30.0f }, Start) == Result::BadValue);
    REQUIRE(test.Mgr.CheckPlace(test.Owner, Chair(), OpenWorld(), ActorPoint, { 100.0f, 200.0f, -infinity }, Start) == Result::BadValue);
}

TEST_CASE("Account cannot place more gameobjects than its limit", "[GameObjectCollection][limit]")
{
    Collection test;
    test.Mgr.SetMaxPlacedPerAccount(2);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 5) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 5) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Place(Lamp(), 101) == Result::Ok);

    // The limit counts all templates together.
    REQUIRE(test.Place(Chair(), 102) == Result::Limit);
    REQUIRE(test.Place(Lamp(), 102) == Result::Limit);
    REQUIRE(test.Mgr.CommitPlace(OwnerBnet, ChairEntry, 102) == Result::Limit);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 4);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 2);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedLimit == 2);

    // One comes back: one more may go out.
    REQUIRE(test.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet)) == Result::Ok);
    REQUIRE(test.Place(Lamp(), 102) == Result::Ok);
    REQUIRE(test.Place(Lamp(), 103) == Result::Limit);

    // Another account has a limit of its own.
    REQUIRE(test.Mgr.Grant(8, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.CheckPlace(Actor(50, 8), Chair(), OpenWorld(), ActorPoint, NearPoint, Start) == Result::Ok);
}

TEST_CASE("Gameobjects placed without the collection do not count towards the limit", "[GameObjectCollection][limit]")
{
    // The limit is about spawns placed from a collection; staff commands and blueprints have their own rules.
    Collection test;
    test.Mgr.SetMaxPlacedPerAccount(1);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);

    // The owner authored spawn 500 with a staff command: the manager never heard of it.
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 1);
}

TEST_CASE("Reticle click without a choice in the window does nothing", "[GameObjectCollection][intent]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);

    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
}

TEST_CASE("Choice made in the window is used by one reticle click", "[GameObjectCollection][intent]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);

    // The mode is not needed to pick a template from the collection.
    REQUIRE(test.Mgr.PrepareNew(Actor(OwnerGuid, OwnerBnet, false), Chair(), Start) == Result::Ok);

    Optional<Intent> const intent = test.Mgr.TakeIntent(OwnerGuid, Start + 5s);
    REQUIRE(intent);
    REQUIRE(intent->Kind == IntentKind::PlaceNew);
    REQUIRE(intent->Entry == ChairEntry);

    // A second click, or a replayed packet, finds nothing.
    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start + 6s));
    // Preparing costs nothing by itself.
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
}

TEST_CASE("Choice older than a minute is not used", "[GameObjectCollection][intent]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);

    REQUIRE(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::Ok);
    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start + 61s));
    // It is gone, not waiting for the clock to turn back.
    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start + 1s));

    REQUIRE(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::Ok);
    REQUIRE(test.Mgr.TakeIntent(OwnerGuid, Start + 60s));
}

TEST_CASE("New choice replaces the previous one and players do not share choices", "[GameObjectCollection][intent]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.Mgr.PrepareNew(test.Owner, Lamp(), Start) == Result::Ok);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, Selected(100, Chair(), OwnerBnet), Start + 1s) == Result::Ok);

    REQUIRE_FALSE(test.Mgr.TakeIntent(43, Start + 2s));

    Optional<Intent> const intent = test.Mgr.TakeIntent(OwnerGuid, Start + 2s);
    REQUIRE(intent);
    REQUIRE(intent->Kind == IntentKind::MoveSelected);
    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start + 2s));
}

TEST_CASE("Choice is refused for a gameobject the account does not have", "[GameObjectCollection][intent]")
{
    Collection test;

    REQUIRE(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::NotOwned);
    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
}

TEST_CASE("Moving is prepared only for the actor's own selected spawn", "[GameObjectCollection][intent]")
{
    Collection test;

    REQUIRE(test.Mgr.PrepareMove(Actor(OwnerGuid, OwnerBnet, false), Selected(100, Chair(), OwnerBnet), Start) == Result::NoMode);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, Selected(100, Chair(), 8), Start) == Result::NotAuthor);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, Selected(0, Chair(), OwnerBnet), Start) == Result::NoTarget);
    REQUIRE(test.Mgr.PrepareMove(test.Owner, Selected(100, Door(), OwnerBnet), Start) == Result::TypeNotAllowed);

    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start));
}

TEST_CASE("Logout forgets the choice of the player", "[GameObjectCollection][intent]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.PrepareNew(test.Owner, Chair(), Start) == Result::Ok);

    test.Mgr.OnPlayerLogout(OwnerGuid);

    REQUIRE_FALSE(test.Mgr.TakeIntent(OwnerGuid, Start + 1s));
}

TEST_CASE("Author picks a placed gameobject up: it is back in the collection and the mark is gone", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet)) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
    REQUIRE_FALSE(test.Mgr.IsFromCollection(100));
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 0);
    REQUIRE(test.Placed(ChairEntry) == 0);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 2);
    REQUIRE_FALSE(test.Storage.Spawns.contains(100));
}

TEST_CASE("Another character of the author's Battle.net account picks the gameobject up too", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.PickUp(Actor(43, OwnerBnet), Selected(100, Chair(), OwnerBnet)) == Result::Ok);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Player who is not the author picks nothing up", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    std::size_t const writes = test.Storage.Writes;
    bool deleteAsked = false;

    GameObjectSettings::ActorFacts const stranger = Actor(50, 8);
    REQUIRE(test.Mgr.PickUp(stranger, Selected(100, Chair(), OwnerBnet), Start, [&]
    {
        deleteAsked = true;
        return true;
    }) == Result::NotAuthor);

    // The spawn was not touched and neither collection changed.
    REQUIRE_FALSE(deleteAsked);
    REQUIRE(test.Mgr.IsFromCollection(100));
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 0);
    REQUIRE(test.Mgr.GetStored(8, ChairEntry) == 0);
    REQUIRE(test.Storage.Writes == writes);
}

TEST_CASE("Pick up needs the mode and the selected spawn", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.PickUp(Actor(OwnerGuid, OwnerBnet, false), Selected(100, Chair(), OwnerBnet)) == Result::NoMode);

    // Nothing is selected, or another spawn than the selected one.
    SelectedFacts nothing = Selected(100, Chair(), OwnerBnet);
    nothing.SelectedSpawnId = 0;
    REQUIRE(test.PickUp(test.Owner, nothing) == Result::NoTarget);
    SelectedFacts another = Selected(100, Chair(), OwnerBnet);
    another.SelectedSpawnId = 101;
    REQUIRE(test.PickUp(test.Owner, another) == Result::NoTarget);

    SelectedFacts gone = Selected(100, Chair(), OwnerBnet);
    gone.Spawn.Exists = false;
    REQUIRE(test.PickUp(test.Owner, gone) == Result::NoTarget);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 0);
    REQUIRE(test.Mgr.IsFromCollection(100));
}

TEST_CASE("Second pick up of the same gameobject adds nothing", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet)) == Result::Ok);

    // The core finds no spawn to delete any more.
    REQUIRE(test.Mgr.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet), Start, [] { return false; }) == Result::NoTarget);
    // The adapter reports the same when the selection is gone with the spawn.
    SelectedFacts gone = Selected(100, Chair(), OwnerBnet);
    gone.Spawn.Exists = false;
    REQUIRE(test.PickUp(test.Owner, gone) == Result::NoTarget);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Gameobject is added only after its spawn is deleted", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    uint32 storedWhileDeleting = 99;
    REQUIRE(test.Mgr.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet), Start, [&]
    {
        storedWhileDeleting = test.Mgr.GetStored(OwnerBnet, ChairEntry);
        test.Mgr.OnSpawnDeleted(100);
        return true;
    }) == Result::Ok);

    REQUIRE(storedWhileDeleting == 0);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Pick up works when the delete path does not report the spawn", "[GameObjectCollection][pickup]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.Mgr.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet), Start, [] { return true; }) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE_FALSE(test.Mgr.IsFromCollection(100));

    // A late report of the same spawn adds nothing.
    test.Mgr.OnSpawnDeleted(100);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Placed gameobject deleted by any other path returns to its owner", "[GameObjectCollection][return]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Place(Chair(), 101) == Result::Ok);

    // A GM deleted the spawn with .gob delete.
    test.Mgr.OnSpawnDeleted(100);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE_FALSE(test.Mgr.IsFromCollection(100));
    REQUIRE(test.Mgr.IsFromCollection(101));
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 1);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 1);
    REQUIRE_FALSE(test.Storage.Spawns.contains(100));

    // Reported twice: returned once.
    test.Mgr.OnSpawnDeleted(100);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Deleted spawn that was not placed from a collection returns nothing", "[GameObjectCollection][return]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    std::size_t const writes = test.Storage.Writes;

    test.Mgr.OnSpawnDeleted(500);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Storage.Writes == writes);
}

TEST_CASE("Own gameobject placed without the collection is picked up into it", "[GameObjectCollection][pickup]")
{
    // The actor placed spawn 500 with .gob add: no mark, but the author is the actor.
    Collection test;

    REQUIRE(test.PickUp(test.Owner, Selected(500, Lamp(), OwnerBnet)) == Result::Ok);

    REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 1);
    REQUIRE(test.Storage.Quantity(OwnerBnet, LampEntry) == 1);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 0);
}

TEST_CASE("Gameobject without an author is not picked up", "[GameObjectCollection][pickup]")
{
    Collection test;
    bool deleteAsked = false;

    REQUIRE(test.Mgr.PickUp(test.Owner, Selected(500, Lamp(), 0), Start, [&]
    {
        deleteAsked = true;
        return true;
    }) == Result::NotAuthor);
    // Unknown author 0 matches nobody, not even account 0.
    REQUIRE(test.PickUp(Actor(OwnerGuid, 0), Selected(500, Lamp(), 0)) == Result::NotAuthor);

    REQUIRE_FALSE(deleteAsked);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 0);
    REQUIRE(test.Storage.Writes == 0);
}

TEST_CASE("Failed write is reported and leaves the collection as it was", "[GameObjectCollection][db]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    test.Storage.FailWrites = true;

    SECTION("grant")
    {
        REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::DbError);
        REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::DbError);
        REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 0);
    }

    SECTION("take")
    {
        uint32 taken = 5;
        REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 1, &taken) == Result::DbError);
        REQUIRE(taken == 0);
    }

    SECTION("place: the gameobject exists, the unit was not taken, the caller removes the gameobject")
    {
        REQUIRE(test.CheckPlace(Chair()) == Result::Ok);
        REQUIRE(test.Mgr.CommitPlace(OwnerBnet, ChairEntry, 101) == Result::DbError);
        REQUIRE_FALSE(test.Mgr.IsFromCollection(101));

        // The caller deletes the spawn it created: nothing returns for it.
        test.Mgr.OnSpawnDeleted(101);
    }

    SECTION("starter set")
    {
        REQUIRE_FALSE(test.Mgr.GrantStarterSet(8, { { ChairEntry, 1 } }));
        REQUIRE(test.Mgr.GetStored(8, ChairEntry) == 0);
    }

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 1);
    REQUIRE(test.Mgr.IsFromCollection(100));
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 1);
}

TEST_CASE("Pick up with a failed write reports it and adds nothing", "[GameObjectCollection][db]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    test.Storage.FailWrites = true;

    SECTION("a spawn placed from the collection")
    {
        REQUIRE(test.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet)) == Result::DbError);

        // The spawn is gone, so it is not counted as placed; its mark stays in the database
        // and the next startup returns the gameobject.
        REQUIRE_FALSE(test.Mgr.IsFromCollection(100));
        REQUIRE(test.Mgr.GetState(OwnerBnet).PlacedTotal == 0);
        REQUIRE(test.Storage.Spawns.contains(100));

        test.Storage.FailWrites = false;
        test.Mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });
        REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
        REQUIRE_FALSE(test.Storage.Spawns.contains(100));
    }

    SECTION("an own spawn placed without the collection")
    {
        REQUIRE(test.PickUp(test.Owner, Selected(500, Lamp(), OwnerBnet)) == Result::DbError);
        REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 0);
    }

    SECTION("a spawn deleted by another path")
    {
        test.Mgr.OnSpawnDeleted(100);
        REQUIRE_FALSE(test.Mgr.IsFromCollection(100));
    }

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == (test.Storage.FailWrites ? 1u : 2u));
}

TEST_CASE("Twenty first action within ten seconds is too fast", "[GameObjectCollection][rate]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 100) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    SelectedFacts const selected = Selected(100, Chair(), OwnerBnet);

    // The placing above was the first action; edits and placings share the counter.
    for (uint32 action = 2; action <= GameObjectCollectionPolicy::MaxActions; ++action)
    {
        CAPTURE(action);
        if (action % 2)
        {
            REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start + Milliseconds(action * 100)) == Result::Ok);
        }
        else
        {
            REQUIRE(test.CheckPlace(Chair(), Start + Milliseconds(action * 100)) == Result::Ok);
        }
    }

    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start + 5s) == Result::TooFast);
    REQUIRE(test.CheckPlace(Chair(), Start + 5s) == Result::TooFast);
    REQUIRE(test.PickUp(test.Owner, selected, Start + 5s) == Result::TooFast);
    REQUIRE(test.Mgr.IsFromCollection(100));

    // Players do not hold each other back.
    REQUIRE(test.Mgr.CheckEdit(Actor(43, OwnerBnet), selected, Start + 5s) == Result::Ok);

    // Ten seconds after the first action one slot is free again; refused attempts did not prolong the wait.
    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start + 9999ms) == Result::TooFast);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start + 10s) == Result::Ok);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start + 10s) == Result::TooFast);
}

TEST_CASE("Edit is allowed only for the author of the selected spawn", "[GameObjectCollection][edit]")
{
    Collection test;

    // Placed from the collection or not: being the author is what counts.
    REQUIRE(test.Mgr.CheckEdit(test.Owner, Selected(500, Lamp(), OwnerBnet), Start) == Result::Ok);

    REQUIRE(test.Mgr.CheckEdit(Actor(50, 8), Selected(500, Lamp(), OwnerBnet), Start) == Result::NotAuthor);
    REQUIRE(test.Mgr.CheckEdit(Actor(OwnerGuid, OwnerBnet, false), Selected(500, Lamp(), OwnerBnet), Start) == Result::NoMode);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, Selected(0, Lamp(), OwnerBnet), Start) == Result::NoTarget);
}

TEST_CASE("Starter set is granted once to an account without a collection", "[GameObjectCollection][starter]")
{
    Collection test;
    std::vector<std::pair<uint32, uint32>> const starter = { { ChairEntry, 2 }, { LampEntry, 1 } };

    REQUIRE(test.Mgr.GrantStarterSet(OwnerBnet, starter));

    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
    REQUIRE(test.Mgr.GetStored(OwnerBnet, LampEntry) == 1);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 2);

    REQUIRE_FALSE(test.Mgr.GrantStarterSet(OwnerBnet, starter));
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
}

TEST_CASE("Starter set is not granted again to an account whose collection is empty", "[GameObjectCollection][starter]")
{
    Collection test;
    std::vector<std::pair<uint32, uint32>> const starter = { { ChairEntry, 2 } };
    REQUIRE(test.Mgr.GrantStarterSet(OwnerBnet, starter));

    // Everything is placed or taken away: the rows stay with 0.
    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 2) == Result::Ok);
    REQUIRE_FALSE(test.Mgr.GrantStarterSet(OwnerBnet, starter));
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 0);

    // The same after a restart: the row with 0 is loaded.
    GameObjectCollectionMgr restarted(test.Storage);
    restarted.Load(AllSpawnsExist);
    REQUIRE_FALSE(restarted.GrantStarterSet(OwnerBnet, starter));

    // An empty set grants nothing and does not mark the account.
    REQUIRE_FALSE(test.Mgr.GrantStarterSet(8, {}));
    REQUIRE(test.Mgr.GrantStarterSet(8, starter));
}

TEST_CASE("Load fills the collections and the placed spawns from storage", "[GameObjectCollection][load]")
{
    FakeStorage storage;
    storage.Stocks[{ OwnerBnet, ChairEntry }] = 3;
    storage.Stocks[{ 8, LampEntry }] = 1;
    storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    storage.Spawns[101] = { 101, OwnerBnet, LampEntry };
    GameObjectCollectionMgr mgr(storage);
    mgr.SetMaxPlacedPerAccount(PlacedLimit);

    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 0);

    mgr.Load(AllSpawnsExist);

    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 3);
    REQUIRE(mgr.GetStored(8, LampEntry) == 1);
    REQUIRE(mgr.IsFromCollection(100));
    REQUIRE(mgr.IsFromCollection(101));

    GameObjectCollectionMgr::AccountState const state = mgr.GetState(OwnerBnet);
    REQUIRE(state.PlacedTotal == 2);
    // The lamp has no stock row: it is listed by its placed spawn.
    REQUIRE(state.Items.size() == 2);
    REQUIRE(storage.Writes == 0);
}

TEST_CASE("Load returns gameobjects whose spawn row is gone", "[GameObjectCollection][load]")
{
    // The spawn was deleted while this server was not looking: by hand, or right before a crash.
    FakeStorage storage;
    storage.Stocks[{ OwnerBnet, ChairEntry }] = 1;
    storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    storage.Spawns[101] = { 101, OwnerBnet, ChairEntry };
    storage.Spawns[102] = { 102, 8, LampEntry };
    GameObjectCollectionMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType spawnId) { return spawnId == 101; });

    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 2);
    REQUIRE(mgr.GetStored(8, LampEntry) == 1);
    REQUIRE_FALSE(mgr.IsFromCollection(100));
    REQUIRE(mgr.IsFromCollection(101));
    REQUIRE(mgr.GetState(OwnerBnet).PlacedTotal == 1);
    REQUIRE(storage.Quantity(OwnerBnet, ChairEntry) == 2);
    REQUIRE(storage.Quantity(8, LampEntry) == 1);
    REQUIRE(storage.Spawns.size() == 1);
    REQUIRE(storage.Spawns.contains(101));
}

TEST_CASE("Load keeps the mark of a spawn the core did not load while its row exists", "[GameObjectCollection][load]")
{
    // The core skips a spawn row at startup for many reasons (no template, no map). The gameobject is still placed.
    FakeStorage storage;
    storage.Stocks[{ OwnerBnet, ChairEntry }] = 1;
    storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    storage.SpawnRows = { 100 };
    GameObjectCollectionMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });

    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(mgr.IsFromCollection(100));
    REQUIRE(mgr.GetState(OwnerBnet).PlacedTotal == 1);
    REQUIRE(storage.Writes == 0);
}

TEST_CASE("Load does not return a gameobject when the write fails", "[GameObjectCollection][load]")
{
    FakeStorage storage;
    storage.Stocks[{ OwnerBnet, ChairEntry }] = 1;
    storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    storage.FailWrites = true;
    GameObjectCollectionMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });

    // Neither placed nor returned: the mark waits in the database for the next startup.
    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE_FALSE(mgr.IsFromCollection(100));
    REQUIRE(storage.Spawns.contains(100));
}

TEST_CASE("State lists what the account has stored or placed", "[GameObjectCollection][state]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 2) == Result::Ok);
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Mgr.Take(OwnerBnet, LampEntry, 2) == Result::Ok);

    GameObjectCollectionMgr::AccountState const state = test.Mgr.GetState(OwnerBnet);

    // The chair is all in the world, the lamps are all taken away: only the chair is worth a tile.
    REQUIRE(state.Items.size() == 1);
    REQUIRE(state.Items[0].Entry == ChairEntry);
    REQUIRE(state.Items[0].Stored == 0);
    REQUIRE(state.Items[0].Placed == 1);
    REQUIRE(state.PlacedTotal == 1);

    // An account nobody heard of has an empty collection and the same limit.
    GameObjectCollectionMgr::AccountState const unknown = test.Mgr.GetState(8);
    REQUIRE(unknown.Items.empty());
    REQUIRE(unknown.PlacedTotal == 0);
    REQUIRE(unknown.PlacedLimit == PlacedLimit);
}

TEST_CASE("Reticle clicks wait in a queue, one per player", "[GameObjectCollection][reticle]")
{
    Collection test;

    test.Mgr.QueueReticle({ OwnerGuid, 0, { 1.0f, 2.0f, 3.0f } });
    test.Mgr.QueueReticle({ 43, 530, { 4.0f, 5.0f, 6.0f } });
    // The player clicked again before the world thread got to the first click.
    test.Mgr.QueueReticle({ OwnerGuid, 1, { 7.0f, 8.0f, 9.0f } });

    std::vector<GameObjectCollectionMgr::ReticleRequest> const requests = test.Mgr.DrainReticleRequests();

    REQUIRE(requests.size() == 2);
    REQUIRE(requests[0].PlayerGuid == OwnerGuid);
    REQUIRE(requests[0].MapId == 1);
    REQUIRE(requests[0].Point.X == 7.0f);
    REQUIRE(requests[1].PlayerGuid == 43);
    REQUIRE(requests[1].MapId == 530);
    REQUIRE(test.Mgr.DrainReticleRequests().empty());
}

TEST_CASE("Reticle queue is bounded and drained in batches", "[GameObjectCollection][reticle]")
{
    Collection test;
    for (ObjectGuid::LowType player = 1; player <= GameObjectCollectionMgr::MaxReticleRequests + 1; ++player)
        test.Mgr.QueueReticle({ player, 0, {} });

    std::vector<GameObjectCollectionMgr::ReticleRequest> const first = test.Mgr.DrainReticleRequests();
    REQUIRE(first.size() == GameObjectCollectionMgr::MaxReticleRequestsPerDrain);
    REQUIRE(first.front().PlayerGuid == 1);

    std::size_t handedOut = first.size();
    for (auto requests = test.Mgr.DrainReticleRequests(); !requests.empty(); requests = test.Mgr.DrainReticleRequests())
        handedOut += requests.size();

    REQUIRE(handedOut == GameObjectCollectionMgr::MaxReticleRequests);
}

TEST_CASE("Logout drops the queued reticle click and the action counter of the player", "[GameObjectCollection][reticle]")
{
    Collection test;
    SelectedFacts const selected = Selected(500, Lamp(), OwnerBnet);
    for (std::size_t action = 0; action < GameObjectCollectionPolicy::MaxActions; ++action)
        REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start) == Result::Ok);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start) == Result::TooFast);
    test.Mgr.QueueReticle({ OwnerGuid, 0, {} });
    test.Mgr.QueueReticle({ 43, 0, {} });

    test.Mgr.OnPlayerLogout(OwnerGuid);

    std::vector<GameObjectCollectionMgr::ReticleRequest> const requests = test.Mgr.DrainReticleRequests();
    REQUIRE(requests.size() == 1);
    REQUIRE(requests[0].PlayerGuid == 43);
    REQUIRE(test.Mgr.CheckEdit(test.Owner, selected, Start) == Result::Ok);
}

TEST_CASE("Template of the collection is starred and unstarred", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);
    REQUIRE_FALSE(test.IsFavorite(ChairEntry));

    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Ok);

    REQUIRE(test.IsFavorite(ChairEntry));
    REQUIRE_FALSE(test.IsFavorite(LampEntry));
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));
    // The star changes nothing else in the row.
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 2);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 2);

    // Starring twice is fine.
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Ok);
    REQUIRE(test.IsFavorite(ChairEntry));

    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, false) == Result::Ok);
    REQUIRE_FALSE(test.IsFavorite(ChairEntry));
    REQUIRE_FALSE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 2);
}

TEST_CASE("Star is refused for a template the account never had", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(8, Chair(), 1) == Result::Ok);
    std::size_t const writes = test.Storage.Writes;

    // No row at all, an account nobody heard of, someone else's row.
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::NotOwned);
    REQUIRE(test.Mgr.SetFavorite(9, ChairEntry, true) == Result::NotOwned);
    REQUIRE(test.Mgr.SetFavorite(8, LampEntry, true) == Result::NotOwned);
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, false) == Result::NotOwned);

    REQUIRE(test.Storage.Writes == writes);
    REQUIRE(test.Storage.Favorites.empty());
    // The refusal made no row either: the starter set is still to come for this account.
    REQUIRE(test.Mgr.GrantStarterSet(OwnerBnet, { { LampEntry, 1 } }));
}

TEST_CASE("Star works on a template whose stored quantity is zero", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    // The only chair stands in the world: its tile is still in the window.
    REQUIRE(test.Place(Chair(), 100) == Result::Ok);

    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Ok);

    REQUIRE(test.IsFavorite(ChairEntry));
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 0);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 0);
}

TEST_CASE("Star survives granting, taking, placing, picking up and a returned spawn", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Ok);

    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 3) == Result::Ok);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));

    REQUIRE(test.Mgr.Take(OwnerBnet, ChairEntry, 1) == Result::Ok);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));

    REQUIRE(test.Place(Chair(), 100) == Result::Ok);
    REQUIRE(test.Place(Chair(), 101) == Result::Ok);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));

    REQUIRE(test.PickUp(test.Owner, Selected(100, Chair(), OwnerBnet)) == Result::Ok);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));

    // A GM deleted the other one.
    test.Mgr.OnSpawnDeleted(101);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));

    REQUIRE(test.IsFavorite(ChairEntry));
    REQUIRE(test.Mgr.GetStored(OwnerBnet, ChairEntry) == 4);
    REQUIRE(test.Storage.Quantity(OwnerBnet, ChairEntry) == 4);

    // A template that was never starred stays so through the same changes.
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);
    REQUIRE(test.Place(Lamp(), 102) == Result::Ok);
    REQUIRE(test.PickUp(test.Owner, Selected(102, Lamp(), OwnerBnet)) == Result::Ok);
    REQUIRE_FALSE(test.Storage.IsFavorite(OwnerBnet, LampEntry));
    REQUIRE_FALSE(test.IsFavorite(LampEntry));
}

TEST_CASE("Star survives a restart", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 2) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::Ok);

    GameObjectCollectionMgr restarted(test.Storage);
    restarted.Load(AllSpawnsExist);

    GameObjectCollectionMgr::AccountState const state = restarted.GetState(OwnerBnet);
    REQUIRE(state.Items.size() == 2);
    for (GameObjectCollectionMgr::ItemState const& item : state.Items)
        REQUIRE(item.Favorite == (item.Entry == ChairEntry));

    // And the loaded star is written back with the next change of the row.
    REQUIRE(restarted.Take(OwnerBnet, ChairEntry, 1) == Result::Ok);
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));
}

TEST_CASE("Star of a spawn returned at startup stays", "[GameObjectCollection][favorite]")
{
    FakeStorage storage;
    storage.Stocks[{ OwnerBnet, ChairEntry }] = 0;
    storage.Favorites.insert({ OwnerBnet, ChairEntry });
    storage.Spawns[100] = { 100, OwnerBnet, ChairEntry };
    GameObjectCollectionMgr mgr(storage);

    // The spawn row is gone: the chair comes back while the collections load.
    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });

    REQUIRE(mgr.GetStored(OwnerBnet, ChairEntry) == 1);
    REQUIRE(storage.Quantity(OwnerBnet, ChairEntry) == 1);
    REQUIRE(storage.IsFavorite(OwnerBnet, ChairEntry));
    REQUIRE(mgr.GetState(OwnerBnet).Items[0].Favorite);
}

TEST_CASE("Failed write of a star is reported and leaves it as it was", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);
    REQUIRE(test.Mgr.Grant(OwnerBnet, Lamp(), 1) == Result::Ok);
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, LampEntry, true) == Result::Ok);
    test.Storage.FailWrites = true;

    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, true) == Result::DbError);
    REQUIRE(test.Mgr.SetFavorite(OwnerBnet, LampEntry, false) == Result::DbError);

    REQUIRE_FALSE(test.IsFavorite(ChairEntry));
    REQUIRE(test.IsFavorite(LampEntry));
    REQUIRE_FALSE(test.Storage.IsFavorite(OwnerBnet, ChairEntry));
    REQUIRE(test.Storage.IsFavorite(OwnerBnet, LampEntry));
}

TEST_CASE("Starring is not an action for the rate limit", "[GameObjectCollection][favorite]")
{
    Collection test;
    REQUIRE(test.Mgr.Grant(OwnerBnet, Chair(), 1) == Result::Ok);

    for (std::size_t click = 0; click < GameObjectCollectionPolicy::MaxActions * 2; ++click)
        REQUIRE(test.Mgr.SetFavorite(OwnerBnet, ChairEntry, click % 2 == 0) == Result::Ok);

    REQUIRE(test.CheckPlace(Chair()) == Result::Ok);
}
