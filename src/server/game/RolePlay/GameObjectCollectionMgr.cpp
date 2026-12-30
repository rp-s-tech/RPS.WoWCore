#include "GameObjectCollectionMgr.h"
#include "Log.h"
#include "RoleplayCollectionMode.h"
#include "Timer.h"

#include <algorithm>
#include <mutex>

GameObjectCollectionMgr::GameObjectCollectionMgr(IGameObjectCollectionStorage& storage, bool serverCollection)
    : _storage(storage), _serverCollection(serverCollection)
{
}

GameObjectCollectionMgr& GameObjectCollectionMgr::Instance()
{
    static GameObjectCollectionDatabaseStorage storage;
    static GameObjectCollectionMgr instance(storage, RpsCollection::Enabled());
    return instance;
}

void GameObjectCollectionMgr::Load(std::function<bool(ObjectGuid::LowType)> const& spawnLoaded)
{
    uint32 const oldMSTime = getMSTime();

    std::unordered_map<uint32, Account> accounts;
    uint64 storedCount = 0;
    for (IGameObjectCollectionStorage::StockRow const& stock : _storage.LoadStocks())
    {
        Account& account = accounts[stock.BnetAccountId];
        account.Stored[stock.Entry] = stock.Quantity;
        if (stock.Favorite)
            account.Favorites.insert(stock.Entry);
        storedCount += stock.Quantity;
    }
    std::size_t const collectionCount = accounts.size();

    // A mark is kept while the spawn row exists, loaded by the core or not. When the row is gone the
    // spawn was deleted behind the back of this server (by hand, or the server stopped between the
    // delete and the return): its gameobject goes back to the collection now.
    std::unordered_map<ObjectGuid::LowType, PlacedSpawn> placed;
    std::size_t returned = 0;
    for (IGameObjectCollectionStorage::SpawnRow const& spawn : _storage.LoadSpawns())
    {
        // The server collection must reconcile even missing spawns before any compensation.
        if (_serverCollection || spawnLoaded(spawn.SpawnId) || _storage.SpawnRowExists(spawn.SpawnId))
        {
            placed[spawn.SpawnId] = { spawn.BnetAccountId, spawn.Entry };
            Account& account = accounts[spawn.BnetAccountId];
            ++account.Placed[spawn.Entry];
            ++account.PlacedTotal;
            continue;
        }

        Account& owner = accounts[spawn.BnetAccountId];
        uint32& stored = owner.Stored[spawn.Entry];
        if (!_storage.SaveReturn(spawn.SpawnId, spawn.BnetAccountId, { spawn.Entry, stored + 1, owner.Favorites.contains(spawn.Entry) }))
        {
            TC_LOG_ERROR("server.loading", "Gameobject {} of the deleted spawn {} was not returned to the collection of Battle.net account {}: "
                "the database did not confirm the write", spawn.Entry, spawn.SpawnId, spawn.BnetAccountId);
            continue;
        }

        ++stored;
        ++storedCount;
        ++returned;
    }

    std::size_t const placedCount = placed.size();
    if (_serverCollection && !_storage.VerifySpawnCount(placedCount))
    {
        TC_LOG_ERROR("server.loading", "Cannot verify legacy collection marks. Permanent gameobject deletion is blocked.");
        std::unique_lock lock(_lock);
        _marksVerified = false;
        return;
    }

    {
        std::unique_lock lock(_lock);
        _accounts = std::move(accounts);
        _placed = std::move(placed);
        _pickUps.clear();
        _marksVerified = true;
    }

    TC_LOG_INFO("server.loading", ">> Loaded {} gameobject collections with {} stored gameobjects and {} placed gameobjects in {} ms. "
        "Returned {} gameobjects whose spawn is gone", collectionCount, storedCount, placedCount, GetMSTimeDiffToNow(oldMSTime), returned);
}

void GameObjectCollectionMgr::SetAllowedTypes(GameObjectCollectionPolicy::TypeSet const& types)
{
    std::unique_lock lock(_lock);
    _allowedTypes = types;
}

bool GameObjectCollectionMgr::IsTypeAllowed(uint32 type) const
{
    std::shared_lock lock(_lock);
    return GameObjectSettingsPolicy::IsTypeAllowed(_allowedTypes, type);
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::CheckItem(GameObjectCollection::ItemFacts const& item) const
{
    std::shared_lock lock(_lock);
    return GameObjectCollectionPolicy::CheckItem(item, _allowedTypes);
}

void GameObjectCollectionMgr::SetMaxPlacedPerAccount(uint32 limit)
{
    std::unique_lock lock(_lock);
    _maxPlacedPerAccount = limit;
}

// The actions below hold the lock across the database writes: the cache and the rows change together.

GameObjectCollectionMgr::Result GameObjectCollectionMgr::Grant(uint32 bnetAccountId, GameObjectCollection::ItemFacts const& item, uint32 count)
{
    if (_serverCollection)
        return Result::Disabled;

    if (!bnetAccountId || !count || count > GameObjectCollectionPolicy::MaxQuantity)
        return Result::BadValue;

    std::unique_lock lock(_lock);
    Result const allowed = GameObjectCollectionPolicy::CheckItem(item, _allowedTypes);
    if (allowed != Result::Ok)
        return allowed;

    uint32 const stored = GetStoredLocked(bnetAccountId, item.Entry);
    if (stored > GameObjectCollectionPolicy::MaxQuantity - count)
        return Result::BadValue;

    if (!_storage.SaveStocks(bnetAccountId, { MakeStock(bnetAccountId, item.Entry, stored + count) }))
    {
        TC_LOG_ERROR("roleplay", "Gameobject {} was not added to the collection of Battle.net account {}: the database did not confirm the write",
            item.Entry, bnetAccountId);
        return Result::DbError;
    }

    _accounts[bnetAccountId].Stored[item.Entry] = stored + count;
    return Result::Ok;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::Take(uint32 bnetAccountId, uint32 entry, uint32 count, uint32* taken /*= nullptr*/)
{
    if (taken)
        *taken = 0;

    if (_serverCollection)
        return Result::Disabled;

    if (!count)
        return Result::BadValue;

    std::unique_lock lock(_lock);
    uint32 const stored = GetStoredLocked(bnetAccountId, entry);
    if (!stored)
        return Result::NotOwned;

    uint32 const removed = std::min(count, stored);
    if (!_storage.SaveStocks(bnetAccountId, { MakeStock(bnetAccountId, entry, stored - removed) }))
    {
        TC_LOG_ERROR("roleplay", "Gameobject {} was not removed from the collection of Battle.net account {}: the database did not confirm the write",
            entry, bnetAccountId);
        return Result::DbError;
    }

    _accounts[bnetAccountId].Stored[entry] = stored - removed;
    if (taken)
        *taken = removed;
    return Result::Ok;
}

bool GameObjectCollectionMgr::GrantStarterSet(uint32 bnetAccountId, std::vector<std::pair<uint32, uint32>> const& items)
{
    if (_serverCollection || !bnetAccountId || items.empty())
        return false;

    std::unique_lock lock(_lock);
    auto account = _accounts.find(bnetAccountId);
    if (account != _accounts.end() && !account->second.Stored.empty())
        return false;

    std::vector<IGameObjectCollectionStorage::Stock> stocks;
    stocks.reserve(items.size());
    for (auto const& [entry, count] : items)
        stocks.push_back({ entry, count, false });

    if (!_storage.SaveStocks(bnetAccountId, stocks))
    {
        TC_LOG_ERROR("roleplay", "Starter set was not added to the collection of Battle.net account {}: the database did not confirm the write",
            bnetAccountId);
        return false;
    }

    Account& granted = _accounts[bnetAccountId];
    for (auto const& [entry, count] : items)
        granted.Stored[entry] = count;
    return true;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::SetFavorite(uint32 bnetAccountId, uint32 entry, bool favorite)
{
    if (_serverCollection)
        return Result::Disabled;

    std::unique_lock lock(_lock);
    auto account = _accounts.find(bnetAccountId);
    if (account == _accounts.end())
        return Result::NotOwned;

    auto stored = account->second.Stored.find(entry);
    if (stored == account->second.Stored.end())
        return Result::NotOwned;

    if (account->second.Favorites.contains(entry) == favorite)
        return Result::Ok;

    if (!_storage.SaveStocks(bnetAccountId, { { entry, stored->second, favorite } }))
    {
        TC_LOG_ERROR("roleplay", "Favorite mark of gameobject {} in the collection of Battle.net account {} was not saved: "
            "the database did not confirm the write", entry, bnetAccountId);
        return Result::DbError;
    }

    if (favorite)
        account->second.Favorites.insert(entry);
    else
        account->second.Favorites.erase(entry);
    return Result::Ok;
}

GameObjectCollectionMgr::AccountState GameObjectCollectionMgr::GetState(uint32 bnetAccountId) const
{
    AccountState state;

    std::shared_lock lock(_lock);
    state.PlacedLimit = _maxPlacedPerAccount;

    auto itr = _accounts.find(bnetAccountId);
    if (itr == _accounts.end())
        return state;

    Account const& account = itr->second;
    state.PlacedTotal = account.PlacedTotal;

    auto placedOf = [&](uint32 entry)
    {
        auto placed = account.Placed.find(entry);
        return placed != account.Placed.end() ? placed->second : 0;
    };

    for (auto const& [entry, stored] : account.Stored)
        if (uint32 const placed = placedOf(entry); stored || placed)
            state.Items.push_back({ entry, stored, placed, account.Favorites.contains(entry) });

    // Placed from a row that is gone since (edited by hand): still worth showing.
    for (auto const& [entry, placed] : account.Placed)
        if (placed && !account.Stored.contains(entry))
            state.Items.push_back({ entry, 0, placed, false });

    return state;
}

uint32 GameObjectCollectionMgr::GetStored(uint32 bnetAccountId, uint32 entry) const
{
    std::shared_lock lock(_lock);
    return GetStoredLocked(bnetAccountId, entry);
}

bool GameObjectCollectionMgr::IsFromCollection(ObjectGuid::LowType spawnId) const
{
    std::shared_lock lock(_lock);
    return _placed.contains(spawnId);
}

bool GameObjectCollectionMgr::IsProtectedSpawn(ObjectGuid::LowType spawnId) const
{
    if (!_serverCollection || !spawnId)
        return false;

    std::shared_lock lock(_lock);
    return !_marksVerified || _placed.contains(spawnId);
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::PrepareNew(GameObjectSettings::ActorFacts const& actor,
    GameObjectCollection::ItemFacts const& item, TimePoint now)
{
    std::unique_lock lock(_lock);
    if (_serverCollection)
    {
        // A stale catalog button can still cast the same spell used by GobMover.
        // Never reinterpret that click as the player's previous move.
        CancelReticleLocked(actor.PlayerGuid);
        return Result::Disabled;
    }

    Result const allowed = GameObjectCollectionPolicy::CheckItem(item, _allowedTypes);
    if (allowed != Result::Ok)
        return allowed;

    if (!GetStoredLocked(actor.BnetAccountId, item.Entry))
        return Result::NotOwned;

    _intents[actor.PlayerGuid] = { { IntentKind::PlaceNew, item.Entry }, now };
    return Result::Ok;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::PrepareMove(GameObjectSettings::ActorFacts const& actor,
    SelectedFacts const& selected, TimePoint now)
{
    std::unique_lock lock(_lock);
    if (_serverCollection)
        CancelReticleLocked(actor.PlayerGuid);
    Result const allowed = CheckSelected(actor, selected);
    if (allowed != Result::Ok)
        return allowed;

    _intents[actor.PlayerGuid] = { { IntentKind::MoveSelected, selected.Spawn.Entry, selected.Spawn.SpawnId }, now };
    return Result::Ok;
}

Optional<GameObjectCollectionMgr::Intent> GameObjectCollectionMgr::TakeIntent(ObjectGuid::LowType playerGuid, TimePoint now)
{
    std::unique_lock lock(_lock);
    auto node = _intents.extract(playerGuid);
    if (!node || now - node.mapped().Created > GameObjectCollectionPolicy::IntentLifetime
        || (_serverCollection && node.mapped().What.Kind == IntentKind::PlaceNew))
        return {};

    return node.mapped().What;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::CheckPlace(GameObjectSettings::ActorFacts const& actor,
    GameObjectCollection::ItemFacts const& item, GameObjectCollection::PlaceFacts const& place,
    GameObjectCollection::Point const& actorPoint, GameObjectCollection::Point const& point, TimePoint now)
{
    if (_serverCollection)
        return Result::Disabled;

    std::unique_lock lock(_lock);
    if (!AllowAction(actor.PlayerGuid, now))
        return Result::TooFast;

    Result const allowed = GameObjectCollectionPolicy::CheckItem(item, _allowedTypes);
    if (allowed != Result::Ok)
        return allowed;

    if (!GetStoredLocked(actor.BnetAccountId, item.Entry))
        return Result::NotOwned;

    if (!GameObjectCollectionPolicy::IsPlaceAllowed(place))
        return Result::BadPlace;

    if (!GameObjectCollectionPolicy::IsFinite(point))
        return Result::BadValue;

    if (!GameObjectCollectionPolicy::IsWithinPlaceDistance(actorPoint, point))
        return Result::TooFar;

    auto account = _accounts.find(actor.BnetAccountId);
    if (account != _accounts.end() && account->second.PlacedTotal >= _maxPlacedPerAccount)
        return Result::Limit;

    return Result::Ok;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::CommitPlace(uint32 bnetAccountId, uint32 entry, ObjectGuid::LowType spawnId)
{
    if (_serverCollection)
        return Result::Disabled;

    if (!spawnId)
        return Result::NoTarget;

    std::unique_lock lock(_lock);
    // Checked again: the stock and the limit are spent here, not in CheckPlace.
    uint32 const stored = GetStoredLocked(bnetAccountId, entry);
    if (!stored)
        return Result::NotOwned;

    if (_accounts[bnetAccountId].PlacedTotal >= _maxPlacedPerAccount)
        return Result::Limit;

    if (!_storage.SavePlacement(spawnId, bnetAccountId, MakeStock(bnetAccountId, entry, stored - 1)))
    {
        TC_LOG_ERROR("roleplay", "Gameobject {} of Battle.net account {} was not placed as spawn {}: the database did not confirm the write",
            entry, bnetAccountId, spawnId);
        return Result::DbError;
    }

    _accounts[bnetAccountId].Stored[entry] = stored - 1;
    AddPlaced(spawnId, { bnetAccountId, entry });
    return Result::Ok;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::CheckEdit(GameObjectSettings::ActorFacts const& actor,
    SelectedFacts const& selected, TimePoint now)
{
    std::unique_lock lock(_lock);
    if (!AllowAction(actor.PlayerGuid, now))
        return Result::TooFast;

    return CheckSelected(actor, selected);
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::PickUp(GameObjectSettings::ActorFacts const& actor,
    SelectedFacts const& selected, TimePoint now, std::function<bool()> const& deleteSpawn)
{
    if (_serverCollection)
        return Result::Disabled;

    ObjectGuid::LowType const spawnId = selected.Spawn.SpawnId;

    {
        std::unique_lock lock(_lock);
        if (!AllowAction(actor.PlayerGuid, now))
            return Result::TooFast;

        Result const allowed = CheckSelected(actor, selected);
        if (allowed != Result::Ok)
            return allowed;

        // OnSpawnDeleted finds this when the spawn goes and adds the unit there, so the spawn is
        // gone before the collection grows, whatever path the delete takes.
        _pickUps[spawnId] = { actor.BnetAccountId, selected.Spawn.Entry, PickUpState::Waiting };
    }

    // Outside the lock: deleting the spawn calls back into OnSpawnDeleted.
    bool const deleted = deleteSpawn();

    std::unique_lock lock(_lock);
    // The delete path did not report the spawn: it is settled here.
    if (deleted)
        ReturnDeleted(spawnId);

    auto node = _pickUps.extract(spawnId);
    if (!node)
        return Result::NoTarget;

    switch (node.mapped().State)
    {
        case PickUpState::Waiting:
            // Nothing was deleted, nothing is added.
            return Result::NoTarget;
        case PickUpState::Returned:
            return Result::Ok;
        case PickUpState::Failed:
            break;
    }

    return Result::DbError;
}

void GameObjectCollectionMgr::OnSpawnDeleted(ObjectGuid::LowType spawnId)
{
    if (_serverCollection)
        return;

    // Most deleted spawns have nothing to do with collections: they stay on the shared lock.
    {
        std::shared_lock lock(_lock);
        if (!_placed.contains(spawnId) && !_pickUps.contains(spawnId))
            return;
    }

    std::unique_lock lock(_lock);
    ReturnDeleted(spawnId);
}

void GameObjectCollectionMgr::OnPlayerLogout(ObjectGuid::LowType playerGuid)
{
    std::unique_lock lock(_lock);
    CancelReticleLocked(playerGuid);
    _actions.erase(playerGuid);
}

void GameObjectCollectionMgr::CancelReticle(ObjectGuid::LowType playerGuid)
{
    std::unique_lock lock(_lock);
    CancelReticleLocked(playerGuid);
}

void GameObjectCollectionMgr::CancelReticleLocked(ObjectGuid::LowType playerGuid)
{
    _intents.erase(playerGuid);
    std::erase_if(_reticleRequests, [playerGuid](ReticleRequest const& request) { return request.PlayerGuid == playerGuid; });
}

void GameObjectCollectionMgr::QueueReticle(ReticleRequest const& request)
{
    std::unique_lock lock(_lock);
    // Keep the spell available for GobMover. A bare or stale placement click must not
    // become the destination of a subsequently prepared move.
    if (_serverCollection)
    {
        auto intent = _intents.find(request.PlayerGuid);
        if (intent == _intents.end() || intent->second.What.Kind != IntentKind::MoveSelected)
            return;
    }

    // One pending click per player, so a player who spams casts cannot fill the queue for everyone.
    // A full queue means the world thread is not draining it; the player simply clicks again.
    auto pending = std::ranges::find_if(_reticleRequests, [&](ReticleRequest const& queued) { return queued.PlayerGuid == request.PlayerGuid; });
    if (pending != _reticleRequests.end())
        *pending = request;
    else if (_reticleRequests.size() < MaxReticleRequests)
        _reticleRequests.push_back(request);
}

std::vector<GameObjectCollectionMgr::ReticleRequest> GameObjectCollectionMgr::DrainReticleRequests()
{
    std::vector<ReticleRequest> requests;

    // The world thread asks on every update: an empty queue stays on the shared lock.
    {
        std::shared_lock lock(_lock);
        if (_reticleRequests.empty())
            return requests;
    }

    std::unique_lock lock(_lock);
    for (std::size_t taken = 0; taken < MaxReticleRequestsPerDrain && !_reticleRequests.empty(); ++taken)
    {
        requests.push_back(_reticleRequests.front());
        _reticleRequests.pop_front();
    }
    return requests;
}

bool GameObjectCollectionMgr::AllowAction(ObjectGuid::LowType playerGuid, TimePoint now)
{
    std::deque<TimePoint>& actions = _actions[playerGuid];
    while (!actions.empty() && now - actions.front() >= GameObjectCollectionPolicy::ActionWindow)
        actions.pop_front();

    // A refused attempt is not counted, so it does not prolong the wait.
    if (actions.size() >= GameObjectCollectionPolicy::MaxActions)
        return false;

    actions.push_back(now);
    return true;
}

GameObjectCollectionMgr::Result GameObjectCollectionMgr::CheckSelected(GameObjectSettings::ActorFacts const& actor,
    SelectedFacts const& selected) const
{
    return GameObjectCollectionPolicy::FromMenuAction(GameObjectSettingsPolicy::CheckMenuAction(actor, selected.Spawn, _allowedTypes,
        selected.AuthorBnetAccountId, selected.SelectedSpawnId));
}

uint32 GameObjectCollectionMgr::GetStoredLocked(uint32 bnetAccountId, uint32 entry) const
{
    auto account = _accounts.find(bnetAccountId);
    if (account == _accounts.end())
        return 0;

    auto stored = account->second.Stored.find(entry);
    return stored != account->second.Stored.end() ? stored->second : 0;
}

IGameObjectCollectionStorage::Stock GameObjectCollectionMgr::MakeStock(uint32 bnetAccountId, uint32 entry, uint32 quantity) const
{
    auto account = _accounts.find(bnetAccountId);
    return { entry, quantity, account != _accounts.end() && account->second.Favorites.contains(entry) };
}

void GameObjectCollectionMgr::AddPlaced(ObjectGuid::LowType spawnId, PlacedSpawn const& placed)
{
    // A mark left on the spawn id by an earlier gameobject is replaced, in the database as well.
    RemovePlaced(spawnId);

    _placed[spawnId] = placed;
    Account& account = _accounts[placed.BnetAccountId];
    ++account.Placed[placed.Entry];
    ++account.PlacedTotal;
}

void GameObjectCollectionMgr::RemovePlaced(ObjectGuid::LowType spawnId)
{
    auto node = _placed.extract(spawnId);
    if (!node)
        return;

    Account& account = _accounts[node.mapped().BnetAccountId];
    if (uint32& placed = account.Placed[node.mapped().Entry])
        --placed;
    if (account.PlacedTotal)
        --account.PlacedTotal;
}

void GameObjectCollectionMgr::ReturnDeleted(ObjectGuid::LowType spawnId)
{
    auto placed = _placed.find(spawnId);
    auto pickUp = _pickUps.find(spawnId);
    bool const pickedUp = pickUp != _pickUps.end() && pickUp->second.State == PickUpState::Waiting;
    if (placed == _placed.end() && !pickedUp)
        return;

    // A spawn placed from a collection returns to that collection, whoever takes or deletes it.
    uint32 const bnetAccountId = placed != _placed.end() ? placed->second.BnetAccountId : pickUp->second.BnetAccountId;
    uint32 const entry = placed != _placed.end() ? placed->second.Entry : pickUp->second.Entry;

    uint32 const stored = GetStoredLocked(bnetAccountId, entry);
    bool const returned = _storage.SaveReturn(spawnId, bnetAccountId, MakeStock(bnetAccountId, entry, stored + 1));
    if (returned)
        _accounts[bnetAccountId].Stored[entry] = stored + 1;
    else
        // The mark of a placed spawn stays in the database then, and the next startup returns the gameobject.
        TC_LOG_ERROR("roleplay", "Gameobject {} of the deleted spawn {} was not returned to the collection of Battle.net account {}: "
            "the database did not confirm the write", entry, spawnId, bnetAccountId);

    // The spawn is gone either way: it no longer counts as placed.
    RemovePlaced(spawnId);
    if (pickedUp)
        pickUp->second.State = returned ? PickUpState::Returned : PickUpState::Failed;
}
