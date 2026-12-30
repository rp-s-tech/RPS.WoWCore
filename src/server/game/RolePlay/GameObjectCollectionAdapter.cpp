#include "GameObjectCollectionAdapter.h"
#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectData.h"
#include "GameObjectSettingsAdapter.h"
#include "GameObjectSettingsMgr.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "PhasingHandler.h"
#include "Player.h"
#include "QueryPackets.h"
#include "RBAC.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayPropertyMarket.h"
#include "SpellMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace
{
    using GameObjectCollectionPolicy::Result;

    // Reticle spell "Указать место": sql/custom/hotfixes/2026_12_04_00_collection_place_spell.sql.
    constexpr uint32 SPELL_COLLECTION_PLACE = 1500021;
    // The spell summons this gameobject, so the client draws its model at the cursor while the player
    // aims; the spell script prevents the summon itself (sql/custom/world/2026_12_05_00_collection_reticle_proxy.sql).
    constexpr uint32 GAMEOBJECT_RETICLE_PROXY = 1500021;

    // Gives the proxy the model of the template about to be placed, for this player only.
    void SendReticleModel(Player const* player, uint32 entry)
    {
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        if (!info)
            return;

        WorldPackets::Query::QueryGameObjectResponse response;
        response.GameObjectID = GAMEOBJECT_RETICLE_PROXY;
        response.Allow = true;
        response.Stats.Type = GAMEOBJECT_TYPE_GENERIC;
        response.Stats.DisplayID = info->displayId;
        response.Stats.Name[0] = info->name;
        response.Stats.Size = info->size;
        player->SendDirectMessage(response.Write());
    }

    constexpr float DEGREES_PER_RADIAN = 180.0f / float(M_PI);

    // World thread only, like everything that reads them.
    std::vector<std::pair<uint32, uint32>> StarterSet;
    GameObjectCollectionAdapter::SpawnHooks Hooks;

    GameObjectSettings::ActorFacts GatherActorFacts(Player const* player)
    {
        GameObjectSettings::ActorFacts actor;
        actor.PlayerGuid = player->GetGUID().GetCounter();
        actor.BnetAccountId = player->GetSession()->GetBattlenetAccountId();
        actor.AccountId = player->GetSession()->GetAccountId();
        actor.ModeActive = GameObjectSettingsAdapter::IsModeActive(player);
        return actor;
    }

    GameObjectDisplayInfoEntry const* GetDisplayInfo(GameObjectTemplate const& info)
    {
        return info.displayId ? sGameObjectDisplayInfoStore.LookupEntry(info.displayId) : nullptr;
    }

    GameObjectCollection::ItemFacts GatherItemFacts(uint32 entry)
    {
        GameObjectCollection::ItemFacts item;
        item.Entry = entry;

        if (GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry))
        {
            item.Exists = true;
            item.Type = info->type;
            item.HasModel = GetDisplayInfo(*info) != nullptr;
        }
        return item;
    }

    GameObjectCollection::PlaceFacts GatherPlaceFacts(Player const* player)
    {
        Map const* map = player->GetMap();
        ObjectGuid::LowType const playerGuid = player->GetGUID().GetCounter();
        WorldSession* session = player->GetSession();

        GameObjectCollection::PlaceFacts place;
        place.MapId = map->GetId();
        place.Instanced = map->Instanceable() || player->GetInstanceId() != 0;
        place.Housing = map->IsHouseInterior() || (map->GetEntry() && map->GetEntry()->IsNeighborhood());
        auto const creator = sRoleplayPhaseMgr.GetPlayerContext(playerGuid, place.MapId);
        place.RpPhaseId = creator.PhaseId;
        place.LayerMask = creator.LayerMask;
        // The same right .gob add asks for in an RP phase.
        if (place.RpPhaseId)
            place.CanEditRpPhase = sRoleplayPhaseMgr.CanEdit(place.RpPhaseId, playerGuid, session->GetAccountId(),
                session->HasPermission(rbac::RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES),
                sRoleplayPhaseMgr.CanMutateCommonWorld(session->GetSecurity()));
        return place;
    }

    GameObjectCollection::Point PointOf(Position const& position)
    {
        return { position.GetPositionX(), position.GetPositionY(), position.GetPositionZ() };
    }

    // The spawn the player picked in the world settings mode, as it is now.
    GameObjectCollectionMgr::SelectedFacts GatherSelectedFacts(GameObjectSettings::ActorFacts const& actor)
    {
        GameObjectCollectionMgr::SelectedFacts selected;
        selected.SelectedSpawnId = sGameObjectSettingsMgr.GetSelectedSpawn(actor);
        // The author may still have the collection window or a move reticle
        // open when staff bind the selected spawn to a property.
        if (selected.SelectedSpawnId && RpsProperty::Market::IsEntrance(1, selected.SelectedSpawnId))
            return {};
        selected.Spawn.SpawnId = selected.SelectedSpawnId;

        GameObjectData const* data = sObjectMgr->GetGameObjectData(selected.SelectedSpawnId);
        GameObjectTemplate const* info = data ? sObjectMgr->GetGameObjectTemplate(data->id) : nullptr;
        selected.Spawn.Exists = info != nullptr;
        if (info)
        {
            selected.Spawn.Entry = info->entry;
            selected.Spawn.Type = info->type;
        }

        selected.AuthorBnetAccountId = sGameObjectSettingsMgr.GetAuthor(selected.SelectedSpawnId).BnetAccountId;
        return selected;
    }

    // Same name the player sees in the tooltip of the gameobject.
    std::string GetLocalizedName(GameObjectTemplate const& info, LocaleConstant locale)
    {
        std::string name = info.name;
        if (GameObjectLocale const* localized = sObjectMgr->GetGameObjectLocale(info.entry))
            ObjectMgr::GetLocaleString(localized->Name, locale, name);
        return name;
    }

    bool CanEditSpawn(ObjectGuid::LowType spawnId)
    {
        // The legacy adapter identifies the account only. Bound copies must
        // go through the character-aware .gobject or .gdecor handlers.
        return !RpsCollection::GoLock::Busy(spawnId) && !RpsCollection::Spawn::Bound(spawnId)
            && (!Hooks.CanEdit || Hooks.CanEdit(spawnId));
    }

    void WriteAudit(GameObjectSettings::ActorFacts const& actor, std::string_view action, uint64 rpPhaseId, ObjectGuid::LowType spawnId, uint32 entry)
    {
        sRoleplayPhaseMgr.WriteAudit(actor.PlayerGuid, actor.AccountId, action, rpPhaseId,
            fmt::format(R"({{"spawn_id":{},"entry":{},"common_world":{}}})", spawnId, entry, rpPhaseId ? "false" : "true"));
    }

    // A move or a turn replaces the live gameobject with a fresh instance, and the old one stays on the
    // map until its next update. The newest instance is the one to work on.
    GameObject* FindLiveGameObject(Map* map, GameObjectData const& data)
    {
        map->LoadGrid(data.spawnPoint.GetPositionX(), data.spawnPoint.GetPositionY());

        GameObject* newest = nullptr;
        auto const spawns = map->GetGameObjectBySpawnIdStore().equal_range(data.spawnId);
        for (auto itr = spawns.first; itr != spawns.second; ++itr)
            if (itr->second->IsInWorld() && (!newest || newest->GetGUID().GetCounter() < itr->second->GetGUID().GetCounter()))
                newest = itr->second;
        return newest;
    }

    // Saves the gameobject as it is now and replaces it with a fresh instance loaded from the database,
    // as .gob move and .gob turn do: clients do not move a gameobject they already know.
    bool SaveAndRespawn(GameObject* object)
    {
        Map* map = object->GetMap();
        ObjectGuid::LowType const spawnId = object->GetSpawnId();

        // update which cell has this gameobject registered for loading
        sObjectMgr->RemoveGameobjectFromGrid(object->GetGameObjectData());
        object->SaveToDB();
        sObjectMgr->AddGameobjectToGrid(object->GetGameObjectData());

        object->Delete();
        if (!GameObject::CreateGameObjectFromDB(spawnId, map))
            return false;

        if (Hooks.OnTransformSaved)
            Hooks.OnTransformSaved(spawnId);
        return true;
    }

    // The checks every edit of the selected gameobject starts with. On Ok `object` is its live instance.
    Result BeginEdit(Player* player, GameObject*& object)
    {
        if (RpsCollection::ResolveWorldMode(*player) == RpsCollection::WorldMode::Denied)
            return Result::Disabled;
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        GameObjectCollectionMgr::SelectedFacts const selected = GatherSelectedFacts(actor);

        Result const allowed = sGameObjectCollectionMgr.CheckEdit(actor, selected, GameTime::Now());
        if (allowed != Result::Ok)
            return allowed;

        // The group of the spawn is being transformed right now: the player tries again in a moment.
        ObjectGuid::LowType const spawnId = selected.Spawn.SpawnId;
        if (!CanEditSpawn(spawnId))
            return Result::TooFast;

        // The player edits where they may place: on this map, in this RP phase.
        GameObjectCollection::PlaceFacts const place = GatherPlaceFacts(player);
        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data || !GameObjectCollectionPolicy::IsPlaceAllowed(place) || data->mapId != place.MapId)
            return Result::BadPlace;
        auto const scope = sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, spawnId, data->mapId);
        if (scope.PhaseId != place.RpPhaseId || (RpsCollection::Enabled() && !(scope.LayerMask & place.LayerMask)))
            return Result::BadPlace;

        object = FindLiveGameObject(player->GetMap(), *data);
        return object ? Result::Ok : Result::NoTarget;
    }

    // Moves the selected gameobject to the point; it keeps its rotation and scale.
    Result MoveSelectedTo(Player* player, GameObjectCollection::Point const& point)
    {
        GameObject* object = nullptr;
        Result const allowed = BeginEdit(player, object);
        if (allowed != Result::Ok)
            return allowed;

        if (!GameObjectCollectionPolicy::IsFinite(point))
            return Result::BadValue;

        if (!GameObjectCollectionPolicy::IsWithinPlaceDistance(PointOf(*player), point))
            return Result::TooFar;

        Position const position(point.X, point.Y, point.Z, object->GetOrientation());
        if (!MapManager::IsValidMapCoord(object->GetMapId(), position))
            return Result::BadValue;

        object->Relocate(position);
        return SaveAndRespawn(object) ? Result::Ok : Result::DbError;
    }

    // Yaw, pitch and roll in radians.
    Result TurnSelectedTo(GameObject* object, float yaw, float pitch, float roll)
    {
        object->Relocate(object->GetPositionX(), object->GetPositionY(), object->GetPositionZ(), yaw);
        object->SetLocalRotationAngles(object->GetOrientation(), pitch, roll);
        return SaveAndRespawn(object) ? Result::Ok : Result::DbError;
    }

    // Places a gameobject of the player's collection at the point, facing the player.
    Result PlaceAt(Player* player, uint32 entry, GameObjectCollection::Point const& point)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        GameObjectCollection::PlaceFacts const place = GatherPlaceFacts(player);

        Result const allowed = sGameObjectCollectionMgr.CheckPlace(actor, GatherItemFacts(entry), place, PointOf(*player), point, GameTime::Now());
        if (allowed != Result::Ok)
            return allowed;

        Map* map = player->GetMap();
        float const orientation = Position::NormalizeOrientation(std::atan2(player->GetPositionY() - point.Y, player->GetPositionX() - point.X));
        Position const position(point.X, point.Y, point.Z, orientation);
        if (!MapManager::IsValidMapCoord(map->GetId(), position))
            return Result::BadValue;

        GameObject* object = GameObject::CreateGameObject(entry, map, position, QuaternionData::fromOrientation(orientation),
            InitialPhaseShift(player), 255, GO_STATE_READY);
        if (!object)
            return Result::BadPlace;

        // fill the gameobject data and save to the db
        object->SaveToDB(map->GetId(), { map->GetDifficultyID() });
        ObjectGuid::LowType const spawnId = object->GetSpawnId();
        sGameObjectSettingsMgr.RecordAuthor(spawnId, { actor.BnetAccountId, actor.PlayerGuid });

        // The gameobject exists before the collection pays for it. Whatever fails from here on, the
        // spawn is deleted again and the collection is as it was.
        Result result = Result::Ok;
        if (!sRoleplayPhaseMgr.InitializePersistentSpawn(RoleplayPhaseSpawnType::GameObject, spawnId, { place.RpPhaseId, place.LayerMask }))
            result = Result::DbError;

        if (result == Result::Ok)
            result = sGameObjectCollectionMgr.CommitPlace(actor.BnetAccountId, entry, spawnId);

        // delete the old object and do a clean load from DB with a fresh new GameObject instance,
        // as .gob add does
        delete object;
        object = result == Result::Ok ? GameObject::CreateGameObjectFromDB(spawnId, map) : nullptr;
        if (!object)
        {
            // Deleting a spawn that is already marked gives its gameobject back to the collection.
            GameObject::DeleteFromDB(spawnId);
            return result == Result::Ok ? Result::DbError : result;
        }

        sObjectMgr->AddGameobjectToGrid(ASSERT_NOTNULL(object->GetGameObjectData()));
        WriteAudit(actor, "collection_place_spawn", place.RpPhaseId, spawnId, entry);

        // The new gameobject is highlighted and ready for the edit panel. The mode stays off when the
        // aura cannot be applied (a dead player): the gameobject is placed all the same.
        if (!actor.ModeActive)
            GameObjectSettingsAdapter::SetModeActive(player, true);
        sGameObjectSettingsMgr.SelectSpawn(actor.PlayerGuid, spawnId);
        return Result::Ok;
    }
}

namespace GameObjectCollectionAdapter
{
    void Load()
    {
        sGameObjectCollectionMgr.Load([](ObjectGuid::LowType spawnId) { return sObjectMgr->GetGameObjectData(spawnId) != nullptr; });
    }

    void Configure(GameObjectCollectionPolicy::TypeSet const& types, uint32 maxPlacedPerAccount,
        std::vector<std::pair<uint32, uint32>> starterSet)
    {
        sGameObjectCollectionMgr.SetAllowedTypes(types);
        sGameObjectCollectionMgr.SetMaxPlacedPerAccount(maxPlacedPerAccount);
        // The world settings menu is the way to a placed gameobject, so it opens for these types too.
        sGameObjectSettingsMgr.SetCollectionTypes(types);
        StarterSet = std::move(starterSet);
    }

    void ValidatePlaceSpell()
    {
        if (!sSpellMgr->GetSpellInfo(SPELL_COLLECTION_PLACE, DIFFICULTY_NONE))
        {
            TC_LOG_ERROR("server.loading", "Gameobject collection has no reticle: spell {} is missing, "
                "apply sql/custom/hotfixes/2026_12_04_00_collection_place_spell.sql", SPELL_COLLECTION_PLACE);
            return;
        }

        SpellScriptsBounds const scripts = sObjectMgr->GetSpellScriptsBounds(SPELL_COLLECTION_PLACE);
        if (scripts.first == scripts.second)
            TC_LOG_ERROR("server.loading", "Gameobject collection will not place anything at the reticle: spell {} has no script, "
                "apply sql/custom/world/2026_12_04_00_collection_place_spell_script.sql", SPELL_COLLECTION_PLACE);
    }

    void SetSpawnHooks(SpawnHooks hooks)
    {
        Hooks = std::move(hooks);
    }

    void OnLogin(Player* player)
    {
        if (RpsCollection::LegacyGoEnabled())
        {
            // Entries the collection cannot hold (a type off the list, no model) are left out of the set.
            std::vector<std::pair<uint32, uint32>> starterSet;
            for (auto const& item : StarterSet)
                if (sGameObjectCollectionMgr.CheckItem(GatherItemFacts(item.first)) == Result::Ok)
                    starterSet.push_back(item);
            sGameObjectCollectionMgr.GrantStarterSet(player->GetSession()->GetBattlenetAccountId(), starterSet);
        }

        // A secure button casts only a spell the character knows. A missing spell is reported once at
        // startup and is not taught: an unknown spell id would only be thrown away on the next login.
        if (sSpellMgr->GetSpellInfo(SPELL_COLLECTION_PLACE, DIFFICULTY_NONE) && !player->HasSpell(SPELL_COLLECTION_PLACE))
            player->LearnSpell(SPELL_COLLECTION_PLACE, false, 0, true);
    }

    StateView GetState(Player const* player)
    {
        return GetState(player->GetSession()->GetBattlenetAccountId(), player->GetSession()->GetSessionDbLocaleIndex());
    }

    StateView GetState(uint32 bnetAccountId, LocaleConstant locale)
    {
        if (RpsCollection::Enabled())
            return {};

        GameObjectCollectionMgr::AccountState const state = sGameObjectCollectionMgr.GetState(bnetAccountId);

        StateView view;
        view.PlacedTotal = state.PlacedTotal;
        view.PlacedLimit = state.PlacedLimit;
        view.Items.reserve(state.Items.size());
        for (GameObjectCollectionMgr::ItemState const& item : state.Items)
        {
            // A template deleted from the world database has nothing to show.
            GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(item.Entry);
            if (!info)
                continue;

            ItemView tile;
            tile.Entry = item.Entry;
            tile.Name = GetLocalizedName(*info, locale);
            if (GameObjectDisplayInfoEntry const* display = GetDisplayInfo(*info))
                tile.FileDataId = display->FileDataID > 0 ? uint32(display->FileDataID) : 0;
            tile.Stored = item.Stored;
            tile.Placed = item.Placed;
            tile.Favorite = item.Favorite;
            view.Items.push_back(std::move(tile));
        }

        std::ranges::sort(view.Items, [](ItemView const& left, ItemView const& right)
        {
            if (left.Favorite != right.Favorite)
                return left.Favorite;

            return left.Name != right.Name ? left.Name < right.Name : left.Entry < right.Entry;
        });
        if (view.Items.size() > MaxStateItems)
            view.Items.resize(MaxStateItems);
        return view;
    }

    Optional<SelectedView> GetSelected(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        GameObjectCollectionMgr::SelectedFacts const selected = GatherSelectedFacts(actor);
        if (!selected.SelectedSpawnId || !selected.Spawn.Exists
            || !selected.AuthorBnetAccountId || selected.AuthorBnetAccountId != actor.BnetAccountId)
            return {};

        GameObjectData const* data = sObjectMgr->GetGameObjectData(selected.SelectedSpawnId);
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(data->id);

        SelectedView view;
        view.Entry = info->entry;
        view.Name = GetLocalizedName(*info, player->GetSession()->GetSessionDbLocaleIndex());
        view.X = data->spawnPoint.GetPositionX();
        view.Y = data->spawnPoint.GetPositionY();
        view.Z = data->spawnPoint.GetPositionZ();

        float yaw = 0.0f;
        float pitch = 0.0f;
        float roll = 0.0f;
        data->rotation.toEulerAnglesZYX(yaw, pitch, roll);
        view.Yaw = yaw * DEGREES_PER_RADIAN;
        view.Pitch = pitch * DEGREES_PER_RADIAN;
        view.Roll = roll * DEGREES_PER_RADIAN;

        // A spawn without a scale of its own has the scale of its template.
        view.Scale = data->size > 0.0f ? data->size : info->size;
        view.FromCollection = sGameObjectCollectionMgr.IsFromCollection(selected.SelectedSpawnId);
        return view;
    }

    bool CanPickUp(uint32 type)
    {
        return sGameObjectCollectionMgr.IsTypeAllowed(type);
    }

    Result SetFavorite(Player const* player, uint32 entry, bool favorite)
    {
        return sGameObjectCollectionMgr.SetFavorite(player->GetSession()->GetBattlenetAccountId(), entry, favorite);
    }

    Result PrepareNew(Player const* player, uint32 entry)
    {
        Result const allowed = sGameObjectCollectionMgr.PrepareNew(GatherActorFacts(player), GatherItemFacts(entry), GameTime::Now());
        if (allowed == Result::Ok)
            SendReticleModel(player, entry);
        return allowed;
    }

    Result PrepareMove(Player const* player)
    {
        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        GameObjectCollectionMgr::SelectedFacts const selected = GatherSelectedFacts(actor);

        Result const allowed = sGameObjectCollectionMgr.PrepareMove(actor, selected, GameTime::Now());
        if (allowed != Result::Ok)
            return allowed;

        // Told now, not after the click on the ground; the click checks it again.
        if (!CanEditSpawn(selected.Spawn.SpawnId))
            return Result::TooFast;

        SendReticleModel(player, selected.Spawn.Entry);
        return Result::Ok;
    }

    void ShowReticleModel(Player const* player, uint32 entry)
    {
        if (entry && RpsCollection::Enabled())
            return;

        if (!entry)
            entry = GatherSelectedFacts(GatherActorFacts(player)).Spawn.Entry;
        SendReticleModel(player, entry);
    }

    Optional<ReticleOutcome> HandleReticle(Player* player, GameObjectCollectionMgr::ReticleRequest const& request)
    {
        Optional<GameObjectCollectionMgr::Intent> const intent = sGameObjectCollectionMgr.TakeIntent(player->GetGUID().GetCounter(), GameTime::Now());
        if (!intent)
            return {};

        ReticleOutcome outcome;
        outcome.Kind = intent->Kind;
        // The player left the map between the cast and the world thread.
        if (!player->IsInWorld() || request.MapId != player->GetMapId())
            outcome.Outcome = Result::BadPlace;
        else if (intent->Kind == GameObjectCollectionMgr::IntentKind::PlaceNew)
            outcome.Outcome = PlaceAt(player, intent->Entry, request.Point);
        else if (RpsCollection::Enabled() && intent->SpawnId != sGameObjectSettingsMgr.GetSelectedSpawn(GatherActorFacts(player)))
            outcome.Outcome = Result::NoTarget;
        else
            outcome.Outcome = MoveSelectedTo(player, request.Point);
        return outcome;
    }

    Result Nudge(Player* player, std::string_view direction, float step)
    {
        GameObject* object = nullptr;
        Result const allowed = BeginEdit(player, object);
        if (allowed != Result::Ok)
            return allowed;

        Optional<GameObjectCollectionPolicy::Direction> const parsed = GameObjectCollectionPolicy::ParseDirection(direction);
        if (!parsed || !GameObjectCollectionPolicy::IsValidStep(step))
            return Result::BadValue;

        // Step by step the gameobject must not walk away from its author either.
        GameObjectCollection::Point const point = GameObjectCollectionPolicy::Nudge(PointOf(*object), player->GetOrientation(), *parsed, step);
        if (!GameObjectCollectionPolicy::IsWithinPlaceDistance(PointOf(*player), point))
            return Result::TooFar;

        Position const position(point.X, point.Y, point.Z, object->GetOrientation());
        if (!MapManager::IsValidMapCoord(object->GetMapId(), position))
            return Result::BadValue;

        object->Relocate(position);
        return SaveAndRespawn(object) ? Result::Ok : Result::DbError;
    }

    Result Rotate(Player* player, float yaw, float pitch, float roll)
    {
        GameObject* object = nullptr;
        Result const allowed = BeginEdit(player, object);
        if (allowed != Result::Ok)
            return allowed;

        if (!GameObjectCollectionPolicy::IsValidRotationDelta(yaw) || !GameObjectCollectionPolicy::IsValidRotationDelta(pitch)
            || !GameObjectCollectionPolicy::IsValidRotationDelta(roll))
            return Result::BadValue;

        float currentYaw = 0.0f;
        float currentPitch = 0.0f;
        float currentRoll = 0.0f;
        object->GetLocalRotation().toEulerAnglesZYX(currentYaw, currentPitch, currentRoll);
        return TurnSelectedTo(object, currentYaw + yaw / DEGREES_PER_RADIAN, currentPitch + pitch / DEGREES_PER_RADIAN,
            currentRoll + roll / DEGREES_PER_RADIAN);
    }

    Result ResetRotation(Player* player)
    {
        GameObject* object = nullptr;
        Result const allowed = BeginEdit(player, object);
        if (allowed != Result::Ok)
            return allowed;

        return TurnSelectedTo(object, object->GetOrientation(), 0.0f, 0.0f);
    }

    Result SetScale(Player* player, float scale)
    {
        GameObject* object = nullptr;
        Result const allowed = BeginEdit(player, object);
        if (allowed != Result::Ok)
            return allowed;

        if (!GameObjectCollectionPolicy::IsValidScale(scale))
            return Result::BadValue;

        // as .gob set scale does
        const_cast<GameObjectData*>(object->GetGameObjectData())->size = scale;
        object->SetObjectScale(scale);
        return SaveAndRespawn(object) ? Result::Ok : Result::DbError;
    }

    Result PickUp(Player* player)
    {
        if (RpsCollection::Enabled())
            return Result::Disabled;

        GameObjectSettings::ActorFacts const actor = GatherActorFacts(player);
        GameObjectCollectionMgr::SelectedFacts const selected = GatherSelectedFacts(actor);
        ObjectGuid::LowType const spawnId = selected.Spawn.SpawnId;

        // The group of the spawn is being transformed right now. Asked before the manager, which goes
        // on to delete the spawn; a spawn id of 0 is the manager's to refuse.
        if (spawnId && selected.Spawn.Exists && !CanEditSpawn(spawnId))
            return Result::TooFast;

        uint64 const rpPhaseId = sRoleplayPhaseMgr.GetSpawnPhaseId(RoleplayPhaseSpawnType::GameObject, spawnId);
        Result const result = sGameObjectCollectionMgr.PickUp(actor, selected, GameTime::Now(), [spawnId]
        {
            // Removes the live gameobjects, the spawn row and, through OnSpawnDeleted, its author,
            // its teleport or note and its place in the collection count.
            if (!GameObject::DeleteFromDB(spawnId))
                return false;

            if (Hooks.OnDeleted)
                Hooks.OnDeleted(spawnId);
            return true;
        });

        if (result == Result::Ok || result == Result::DbError)
            WriteAudit(actor, "collection_pick_up_spawn", rpPhaseId, spawnId, selected.Spawn.Entry);
        return result;
    }

    Result Grant(uint32 bnetAccountId, uint32 entry, uint32 count)
    {
        return sGameObjectCollectionMgr.Grant(bnetAccountId, GatherItemFacts(entry), count);
    }

    Result Take(uint32 bnetAccountId, uint32 entry, uint32 count, uint32* taken /*= nullptr*/)
    {
        return sGameObjectCollectionMgr.Take(bnetAccountId, entry, count, taken);
    }
}
