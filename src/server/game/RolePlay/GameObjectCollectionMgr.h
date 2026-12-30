/*
 * Gameobject collections kept in memory: how many gameobjects of each template a Battle.net
 * account has stored, which spawns in the world were placed from a collection, what each
 * player chose to do with the next reticle click and the reticle clicks waiting for the world
 * thread. Knows nothing about Player, GameObject or ObjectMgr; callers pass plain ids and
 * facts, persistence goes through IGameObjectCollectionStorage.
 */

#pragma once

#include "Define.h"
#include "Duration.h"
#include "GameObjectCollectionPolicy.h"
#include "GameObjectCollectionStorage.h"
#include "GameObjectSettingsFacts.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <deque>
#include <functional>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class TC_GAME_API GameObjectCollectionMgr
{
public:
    using Result = GameObjectCollectionPolicy::Result;

    // What the next reticle click of a player does.
    enum class IntentKind : uint8
    {
        PlaceNew,       // puts a gameobject of `Entry` from the collection at the point
        MoveSelected    // moves the selected spawn to the point
    };

    struct Intent
    {
        IntentKind Kind = IntentKind::PlaceNew;
        uint32 Entry = 0;
        ObjectGuid::LowType SpawnId = 0;
    };

    // A ground point picked with the reticle spell. Casts arrive on map threads, gameobjects
    // are created and moved from the world thread.
    struct ReticleRequest
    {
        ObjectGuid::LowType PlayerGuid = 0;
        uint32 MapId = 0;
        GameObjectCollection::Point Point;
    };

    // The spawn the actor picked in the world settings mode, as it is now.
    struct SelectedFacts
    {
        GameObjectSettings::SpawnFacts Spawn;
        // 0 when the author is unknown.
        uint32 AuthorBnetAccountId = 0;
        // The actor's selection, 0 for none.
        ObjectGuid::LowType SelectedSpawnId = 0;
    };

    struct ItemState
    {
        uint32 Entry = 0;
        // In the collection.
        uint32 Stored = 0;
        // In the world, placed from the collection.
        uint32 Placed = 0;
        // Starred in the collection window.
        bool Favorite = false;
    };

    struct AccountState
    {
        // Templates the account has stored or placed, in no particular order.
        std::vector<ItemState> Items;
        uint32 PlacedTotal = 0;
        uint32 PlacedLimit = 0;
    };

    static constexpr std::size_t MaxReticleRequests = 1000;
    static constexpr std::size_t MaxReticleRequestsPerDrain = 50;

    explicit GameObjectCollectionMgr(IGameObjectCollectionStorage& storage, bool serverCollection = false);

    // Server-wide instance on top of the roleplay database.
    static GameObjectCollectionMgr& Instance();

    // Replaces the cache with what storage has. A mark whose spawn the core did not load (`spawnLoaded`)
    // and whose row is gone from the world database as well gives its gameobject back to the account:
    // the spawn was deleted while this server was not looking. With server collection enabled all
    // marks are retained for reconciliation, including those with no matching world row.
    void Load(std::function<bool(ObjectGuid::LowType /*spawnId*/)> const& spawnLoaded);

    // Gameobject types a collection may hold (config Roleplay.Collection.GameObjectTypes).
    void SetAllowedTypes(GameObjectCollectionPolicy::TypeSet const& types);
    bool IsTypeAllowed(uint32 type) const;

    // May the template be kept in a collection: GameObjectCollectionPolicy::CheckItem with the configured types.
    Result CheckItem(GameObjectCollection::ItemFacts const& item) const;

    // How many spawns placed from its collection an account may have (config Roleplay.Collection.MaxPlacedPerAccount).
    void SetMaxPlacedPerAccount(uint32 limit);

    // Staff: adds `count` gameobjects to the collection of an account.
    Result Grant(uint32 bnetAccountId, GameObjectCollection::ItemFacts const& item, uint32 count);

    // Staff: removes up to `count` stored gameobjects; `taken` gets how many were there to remove.
    // NotOwned when none is stored. The row stays, with 0 if need be.
    Result Take(uint32 bnetAccountId, uint32 entry, uint32 count, uint32* taken = nullptr);

    // Grants the set to an account that has no collection rows at all, a row with 0 counts as one.
    // True when the set was granted now.
    bool GrantStarterSet(uint32 bnetAccountId, std::vector<std::pair<uint32 /*entry*/, uint32 /*count*/>> const& items);

    // Stars or unstars a template in the collection window. Only a template the account has a row for,
    // stored or not: NotOwned otherwise. Granting, placing and picking up keep the star.
    Result SetFavorite(uint32 bnetAccountId, uint32 entry, bool favorite);

    AccountState GetState(uint32 bnetAccountId) const;
    uint32 GetStored(uint32 bnetAccountId, uint32 entry) const;

    // The spawn has a legacy collection mark.
    bool IsFromCollection(ObjectGuid::LowType spawnId) const;
    // Check before deleting a permanent spawn or touching its group, owner or live instances.
    bool IsProtectedSpawn(ObjectGuid::LowType spawnId) const;

    // The player picked a template in the collection window: the next reticle click places it.
    Result PrepareNew(GameObjectSettings::ActorFacts const& actor, GameObjectCollection::ItemFacts const& item, TimePoint now);

    // The player asked to move the selected spawn: the next reticle click moves it.
    Result PrepareMove(GameObjectSettings::ActorFacts const& actor, SelectedFacts const& selected, TimePoint now);

    // Hands out what the player prepared, once. Empty when nothing was prepared or it is older
    // than GameObjectCollectionPolicy::IntentLifetime.
    Optional<Intent> TakeIntent(ObjectGuid::LowType playerGuid, TimePoint now);
    void CancelReticle(ObjectGuid::LowType playerGuid);

    // Placing is two steps around the creation of the gameobject, so that a gameobject that could not
    // be created costs nothing. First: may the actor, standing at `actorPoint` in `place`, put `item` at `point`?
    Result CheckPlace(GameObjectSettings::ActorFacts const& actor, GameObjectCollection::ItemFacts const& item,
        GameObjectCollection::PlaceFacts const& place, GameObjectCollection::Point const& actorPoint,
        GameObjectCollection::Point const& point, TimePoint now);

    // Second, after the gameobject is saved as `spawnId`: one unit leaves the collection and the spawn is
    // marked. On a refusal nothing changed and the caller removes the gameobject.
    Result CommitPlace(uint32 bnetAccountId, uint32 entry, ObjectGuid::LowType spawnId);

    // An edit of the selected spawn (move, turn, scale): the actor is its author and the type is allowed.
    Result CheckEdit(GameObjectSettings::ActorFacts const& actor, SelectedFacts const& selected, TimePoint now);

    // The actor takes the selected spawn, placed from a collection or not, into their collection.
    // `deleteSpawn` removes the spawn from the world and the database and answers whether it did;
    // it runs outside the lock. The unit is added only after the spawn is gone.
    Result PickUp(GameObjectSettings::ActorFacts const& actor, SelectedFacts const& selected, TimePoint now,
        std::function<bool()> const& deleteSpawn);

    // The spawn row is gone, whoever deleted it: a gameobject placed from a collection returns there.
    void OnSpawnDeleted(ObjectGuid::LowType spawnId);

    // The player went offline: nothing is kept for them.
    void OnPlayerLogout(ObjectGuid::LowType playerGuid);

    // Map threads: the player clicked the ground with the reticle spell. One pending click per player.
    void QueueReticle(ReticleRequest const& request);

    // World thread: hands out the oldest queued clicks, at most MaxReticleRequestsPerDrain per call.
    std::vector<ReticleRequest> DrainReticleRequests();

private:
    struct Account
    {
        // Every row of the account, the ones with 0 too.
        std::unordered_map<uint32 /*entry*/, uint32> Stored;
        // Starred entries; each has a row in Stored.
        std::unordered_set<uint32 /*entry*/> Favorites;
        std::unordered_map<uint32 /*entry*/, uint32> Placed;
        uint32 PlacedTotal = 0;
    };

    struct PlacedSpawn
    {
        uint32 BnetAccountId = 0;
        uint32 Entry = 0;
    };

    struct PendingIntent
    {
        Intent What;
        TimePoint Created;
    };

    void CancelReticleLocked(ObjectGuid::LowType playerGuid);

    enum class PickUpState : uint8
    {
        Waiting,    // the spawn is not deleted yet
        Returned,
        Failed      // the spawn is gone, the database did not take the unit
    };

    struct PendingPickUp
    {
        uint32 BnetAccountId = 0;
        uint32 Entry = 0;
        PickUpState State = PickUpState::Waiting;
    };

    // The helpers below expect _lock to be held by the caller.
    bool AllowAction(ObjectGuid::LowType playerGuid, TimePoint now);
    Result CheckSelected(GameObjectSettings::ActorFacts const& actor, SelectedFacts const& selected) const;
    uint32 GetStoredLocked(uint32 bnetAccountId, uint32 entry) const;
    // The row of the account as it is written with a new quantity: the star goes along unchanged.
    IGameObjectCollectionStorage::Stock MakeStock(uint32 bnetAccountId, uint32 entry, uint32 quantity) const;
    void AddPlaced(ObjectGuid::LowType spawnId, PlacedSpawn const& placed);
    void RemovePlaced(ObjectGuid::LowType spawnId);
    // The spawn is gone: a gameobject placed from a collection, or one being picked up, goes to its account.
    // When the database does not confirm, the stock is unchanged.
    void ReturnDeleted(ObjectGuid::LowType spawnId);

    IGameObjectCollectionStorage& _storage;
    bool const _serverCollection;

    // Reticle clicks arrive from several map threads at once and spawns are deleted from map threads too (Eluna),
    // so all state below is guarded.
    mutable std::shared_mutex _lock;
    bool _marksVerified = false;
    GameObjectCollectionPolicy::TypeSet _allowedTypes;
    uint32 _maxPlacedPerAccount = 0;
    std::unordered_map<uint32 /*bnetAccountId*/, Account> _accounts;
    std::unordered_map<ObjectGuid::LowType /*spawnId*/, PlacedSpawn> _placed;
    std::unordered_map<ObjectGuid::LowType /*spawnId*/, PendingPickUp> _pickUps;
    std::unordered_map<ObjectGuid::LowType /*playerGuid*/, PendingIntent> _intents;
    std::unordered_map<ObjectGuid::LowType /*playerGuid*/, std::deque<TimePoint>> _actions;
    std::deque<ReticleRequest> _reticleRequests;
};

#define sGameObjectCollectionMgr GameObjectCollectionMgr::Instance()
