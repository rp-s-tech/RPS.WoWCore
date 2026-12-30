#include "RoleplayProperty.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeScene.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayPropertyEntry.h"
#include "RoleplayPropertyGuest.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyTransfer.h"
#include "RoleplayPropertyWmo.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldView.h"
#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DB2HotfixGenerator.h"
#include "DB2Stores.h"
#include "GameObjectSettingsAdapter.h"
#include "GameTime.h"
#include "HouseInteriorMap.h"
#include "Housing.h"
#include "HousingMgr.h"
#include "HousingPackets.h"
#include "HousingPlayerHouseEntity.h"
#include "Log.h"
#include "MapManager.h"
#include "Neighborhood.h"
#include "NeighborhoodMgr.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "QueryHolder.h"
#include "RBAC.h"
#include "StringFormat.h"
#include "TerrainMgr.h"
#include "WorldSession.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <utility>

struct RpsProperty::SceneWrite { };

struct RpsPropertyState
{
    enum class GuestNotice { None, Pending, Sent };
    struct SavedPosition
    {
        int64 SavedAt;
        uint32 Instance;
        uint16 Map;
        int64 X, Y, Z, Orientation;
    };

    std::map<uint64, std::unique_ptr<Housing>> Scenes;
    std::unique_ptr<Housing> GuestScene;
    RpsProperty::Visit Admission;
    uint64 Loading = 0;
    uint64 Active = 0;
    WorldLocation Return;
    std::optional<SavedPosition> BeforeReturn;
    ObjectGuid PreviousEntity;
    bool Attached = false;
    bool Revoked = false;
    bool ReturnSaved = false;
    GuestNotice Editor = GuestNotice::None;

    bool LeaveGuestEditor(Player& player)
    {
        if (!RpsCollection::IsWorldThread() || Editor == GuestNotice::None)
            return false;
        Editor = GuestNotice::None;
        RpsCollection::GuestEditor::Leave(player);
        return true;
    }
};

namespace
{
    using RpsProperty::Record;
    using ProfileKey = std::pair<uint32, uint32>;

    // Provisioning and its completion run on the world thread, even if the GM has logged out.
    std::map<ProfileKey, Record> Registry;
    std::map<uint64, ProfileKey> Profiles;
    std::map<ProfileKey, uint64> Pending;

    // Accessed by map-side editor checks, saves and the WORLD sale coordinator.
    // Expiration applies only before the transaction owns the scene. A pending
    // transaction keeps its lock until publication or a confirmed rollback.
    using Clock = std::chrono::steady_clock;
    std::mutex SceneLock;
    std::map<uint64, std::weak_ptr<RpsProperty::SceneWrite>> Writes;
    std::map<uint64, Clock::time_point> Closing;
    std::set<uint64> Locked;
    std::map<ObjectGuid, std::weak_ptr<RpsPropertyState>> Sessions;
    AsyncCallbackProcessor<TransactionCallback> Commits;
    AsyncCallbackProcessor<SQLQueryHolderCallback> Loads;
    QueryCallbackProcessor PositionChecks;
    struct LoginCheck
    {
        enum class Screen { Unknown, Visible, Closed };

        uint32 Account;
        decltype(std::declval<Player&>().GetWeakPtr()) Login;
        uint32 OutsideMap;
        Position Outside;
        RpsProperty::Visit Pending;
        Screen Loading = Screen::Unknown;
        Clock::time_point ReadyAfter{};
        Clock::time_point Expires = Clock::now() + std::chrono::minutes(2);

        bool Matches(Player const& player) const
        {
            return player.GetSession()->GetAccountId() == Account && Login.lock().get() == &player
                && player.GetMapId() == OutsideMap;
        }
    };
    std::map<ObjectGuid, std::shared_ptr<LoginCheck>> LoginChecks;
    bool ResumeEnabled = false;
    uint64 NextId = 1;
    bool Ready = false;
    bool Custom = false;
    Position Entry, Lower, Upper;

    std::shared_ptr<RpsProperty::SceneWrite> BeginWrite(uint64 id, bool playerSave)
    {
        std::lock_guard lock(SceneLock);
        if (playerSave && Locked.contains(id))
            return {};
        auto& pending = Writes[id];
        if (auto active = pending.lock())
            return active;
        auto write = std::make_shared<RpsProperty::SceneWrite>();
        pending = write;
        return write;
    }

    bool HasWrites(uint64 id)
    {
        auto it = Writes.find(id);
        return it != Writes.end() && !it->second.expired();
    }

    bool Occupied(uint64 id)
    {
        for (auto const& [guid, weak] : Sessions)
            if (auto state = weak.lock(); state && (state->Loading == id || state->Active == id))
                return true;
        return false;
    }

    Record const* FindOwned(Player const& player, uint64 id)
    {
        if (Record const* record = RpsProperty::Lookup(id); record && record->Owner == player.GetGUID().GetCounter()
            && record->Account == player.GetSession()->GetBattlenetAccountId())
            return record;
        return nullptr;
    }

    bool Register(Record const& record)
    {
        ProfileKey key{record.Account, record.Profile};
        if (Profiles.contains(record.Id) || !Registry.emplace(key, record).second)
            return false;
        Profiles.emplace(record.Id, key);
        return true;
    }

    bool HasClientProfile(uint32 profile)
    {
        if (!profile || profile > 63)
            return false;
        NeighborhoodMapData const* data = sHousingMgr.GetNeighborhoodMapData(profile);
        return data && data->MapID != HOUSE_INTERIOR_MAP_ID;
    }

    bool NativeProfileTaken(Player const& player, uint32 profile)
    {
        WorldSession* session = player.GetSession();
        if (player.GetHousingByHouseGuid(Housing::MakeHouseGuid(profile, session->GetBattlenetAccountId())))
            return true;
        for (Neighborhood const* neighborhood : sNeighborhoodMgr.GetNeighborhoodsByBnetAccount(session->GetBattlenetAccountGUID()))
            if (neighborhood->GetNeighborhoodMapID() == profile)
                return true;
        return false;
    }

    void RejectAdmission(Player& player, RpsProperty::Visit const& visit, char const* message)
    {
        ChatHandler(player.GetSession()).SendSysMessage(message);
        // An enter/preview reply acknowledges dispatch only. The physical
        // interaction is single-use, so its ID correlates even a late refusal.
        if (visit.Source && visit.UnitId && !visit.ResumeAt && RpsCollection::IsWorldThread())
            RpsProperty::Market::Reply(player,
                { "admissionFailed", std::to_string(visit.Source), visit.Source, visit.UnitId, {} }, {}, message);
    }

    bool CanStartVisit(Player const& player)
    {
        return player.IsInWorld() && !player.GetSession()->PlayerLogout() && !player.IsBeingTeleported() && !player.GetActivePropertyId()
            && player.GetMap()->IsWorldMap() && !player.GetInstanceId() && !player.GetTransport()
            && !player.IsInFlight() && !player.IsInCombat() && player.IsAlive();
    }

    void UpdateLoginChecks()
    {
        auto const now = Clock::now();
        for (auto it = LoginChecks.begin(); it != LoginChecks.end();)
        {
            auto const current = it++;
            auto& check = *current->second;
            Player* player = ObjectAccessor::FindConnectedPlayer(current->first);
            if (!player || !CanStartVisit(*player) || !check.Matches(*player) || now >= check.Expires)
            {
                LoginChecks.erase(current);
                continue;
            }
            if (!check.Pending.ResumeAt || check.Loading == LoginCheck::Screen::Visible)
                continue;
            // Some clients only report loading screens on later worldports.
            // SendInitSelf registers the mover sync before OnLogin. Observe
            // its completion here on WORLD, never mutate LoginChecks on MAP.
            bool const screenClosed = check.Loading == LoginCheck::Screen::Closed;
            if (!screenClosed && player->GetSession()->IsInitialMoverPending())
                continue;
            if (check.ReadyAfter == Clock::time_point{})
            {
                // Allow the first client UI and language updates to run before
                // asking it to unload the world again. Duplicate ACKs don't extend this.
                check.ReadyAfter = now + std::chrono::milliseconds(1500);
                TC_LOG_INFO("housing", "RPS resume {} ready on map {} via {}, property {}",
                    current->first.ToString(), check.OutsideMap, screenClosed ? "screen" : "mover", check.Pending.PropertyId);
                continue;
            }
            if (now < check.ReadyAfter)
                continue;

            // VisitProperty cancels the login token and revalidates the ACL.
            auto login = std::move(current->second);
            LoginChecks.erase(current);
            if (player->GetExactDist(&login->Outside) <= 2.0f)
                player->VisitProperty(login->Pending);
        }
    }

    bool Bind(Housing& house, Record const& record)
    {
        if (record.MapId != HOUSE_INTERIOR_MAP_ID && (record.MapId != MapManager::PropertyWmoMapId || !RpsProperty::WmoEnabled()))
            return false;
        return house.BindProperty(record.Id, record.Profile, record.MapId)
            && (record.MapId == HOUSE_INTERIOR_MAP_ID || house.SetPropertyInterior(Entry, Lower, Upper));
    }

    bool HasTerrain(uint32 mapId)
    {
        if (mapId == HOUSE_INTERIOR_MAP_ID)
            return sHousingMgr.GetNeighborhoodMapDataForWorldMap(mapId) != nullptr;
        if (!RpsProperty::WmoEnabled() || mapId != MapManager::PropertyWmoMapId || !MapManager::IsValidMapCoord(mapId, Entry))
            return false;
        GridCoord grid = Trinity::ComputeGridCoord(Entry.GetPositionX(), Entry.GetPositionY());
        return TerrainInfo::ExistMap(mapId, MAX_NUMBER_OF_GRIDS - 1 - grid.x_coord, MAX_NUMBER_OF_GRIDS - 1 - grid.y_coord);
    }

    // Both the initiating interaction and completion of the async read must still
    // resolve to the same scene. A visitor never reserves or mirrors a profile.
    Record const* ResolveVisit(Player const& player, RpsProperty::Visit const& visit, bool atSource)
    {
        if (!RpsProperty::Enabled() || !visit.PropertyId || RpsProperty::IsClosing(visit.PropertyId)
            || (visit.Preview && !visit.Guest))
            return nullptr;
        Record const* record = visit.Guest ? RpsProperty::Lookup(visit.PropertyId) : FindOwned(player, visit.PropertyId);
        if (!record || (!visit.Guest && NativeProfileTaken(player, record->Profile)))
            return nullptr;
        if (!visit.UnitId && (visit.Guest || visit.Source || visit.Generation ||
            !player.GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RPS_HOME)))
            return nullptr;
        return RpsProperty::CanVisit(player, visit, atSource) ? record : nullptr;
    }

    // Empty child sets and a failed SELECT both produce nullptr. Reject a partial scene before it can be saved.
    bool LoadScene(SQLQueryHolderBase const& results, Housing& house)
    {
        PreparedQueryResult counts = results.GetPreparedResult(5);
        if (!counts || !results.GetPreparedResult(0))
            return false;
        for (uint32 i = 0; i < 4; ++i)
        {
            PreparedQueryResult rows = results.GetPreparedResult(i + 1);
            if (counts->Fetch()[i].GetUInt64() != (rows ? rows->GetRowCount() : 0))
                return false;
        }
        return house.LoadFromDB(results.GetPreparedResult(0), results.GetPreparedResult(1),
            results.GetPreparedResult(2), results.GetPreparedResult(3), results.GetPreparedResult(4));
    }
}

bool RpsProperty::Enabled() { return Ready; }
bool RpsProperty::WmoEnabled() { return Ready && Custom; }

bool RpsProperty::HasIncomingTransfer(uint64 propertyId, uint32 mapId, uint32 instanceId)
{
    if (!propertyId || !Enabled())
        return false;

    // The destination is still empty between TeleportTo and WorldPortResponse.
    // Match the exact instance: two previews may share the same template.
    for (auto const& [guid, weak] : Sessions)
    {
        auto state = weak.lock();
        if (!state || state->Active != propertyId || state->Revoked)
            continue;

        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player || player->GetPropertyVisit() != &state->Admission || !player->IsBeingTeleportedFar())
            continue;

        auto const& dest = player->GetTeleportDest();
        if (dest.InstanceId && *dest.InstanceId == instanceId && dest.Location.GetMapId() == mapId)
            return true;
    }
    return false;
}

bool RpsProperty::Wmo::GetBounds(Position& lower, Position& upper)
{
    if (!WmoEnabled())
        return false;
    lower = Lower;
    upper = Upper;
    return true;
}

void RpsProperty::Initialize()
{
    if (!sConfigMgr->GetBoolDefault("Roleplay.Properties.Enable", false, true))
        return;

    PreparedQueryResult result = CharacterDatabase.Query(CharacterDatabase.GetPreparedStatement(CHAR_SEL_PROPERTY_REGISTRY));
    if (!result)
    {
        TC_LOG_ERROR("housing", "RPS interiors disabled: could not read rps_property");
        return;
    }
    do
    {
        Field* fields = result->Fetch();
        Record record{ fields[0].GetUInt64(), fields[1].GetUInt64(), uint32(fields[2].GetUInt64()),
            uint32(fields[3].GetUInt64()), uint32(fields[4].GetUInt64()) };
        if (!record.Id && !record.Owner && !record.Account && !record.Profile && !record.MapId)
            continue;
        if (!record.Id || record.Id > 92233719 || !record.Owner || !record.Account || !record.Profile || record.Profile > 63
            || (record.MapId != HOUSE_INTERIOR_MAP_ID && record.MapId != MapManager::PropertyWmoMapId)
            || !Register(record))
        {
            TC_LOG_ERROR("housing", "RPS interiors disabled: invalid property {}", record.Id);
            Registry.clear();
            Profiles.clear();
            return;
        }
        NextId = std::max(NextId, record.Id + 1);
    } while (result->NextRow());

    Custom = sConfigMgr->GetBoolDefault("Roleplay.Properties.Wmo.Enable", false, true);
    if (Custom)
    {
        Entry = Position(sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.X", -1000.0f, true),
            sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.Y", -1000.0f, true),
            sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.Z", -1.9f, true),
            sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.Facing", 0.0f, true));
        Custom = RpsProperty::Wmo::DiscoverBounds(Entry,
            sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.MinZ", -100.0f, true),
            sConfigMgr->GetFloatDefault("Roleplay.Properties.Wmo.MaxZ", 1000.0f, true), Lower, Upper);
        if (!Custom)
            TC_LOG_ERROR("housing", "RPS map 5001 disabled: invalid WMO bounds");
        else
            Custom = RpsProperty::Wmo::Initialize();
    }
    if (!RpsProperty::Transfer::RestoreNextId())
        return;
    ResumeEnabled = bool(CharacterDatabase.Query("SELECT 1 FROM information_schema.tables WHERE table_schema=DATABASE() AND table_name='rps_property_resume'"));
    if (!ResumeEnabled)
        TC_LOG_ERROR("housing", "RPS property resume disabled: apply characters/2026_12_27_00_rps_housing.sql");
    Ready = true;
    if (Custom)
        RpsProperty::Arrival::Initialize();
    RpsProperty::Market::Initialize();
}

void RpsProperty::Wmo::PublishClientData()
{
    if (!Ready)
        return;
    if (Custom)
    {
        // A HouseInteriorMap on the server alone leaves C_Housing outside the
        // house on a MAP_COMMON client. Publish the same classification at login.
        MapEntry const* map = sMapStore.LookupEntry(MapManager::PropertyWmoMapId);
        MapEntry const* interior = sMapStore.LookupEntry(HOUSE_INTERIOR_MAP_ID);
        if (!map || (map->InstanceType != MAP_COMMON && !map->IsHouseInterior()) || !interior || !interior->IsHouseInterior())
        {
            Custom = false;
            TC_LOG_ERROR("housing", "RPS WMO disabled: incompatible Map records for 5001 or 2783");
        }
        else if (!PublishRoom(Entry, Lower, Upper))
        {
            Custom = false;
            TC_LOG_ERROR("housing", "RPS WMO disabled: missing floor template or reserved DB2 room id {} occupied", RoomId);
        }
        else
        {
            DB2HotfixGenerator<MapEntry> fixes(sMapStore);
            fixes.ApplyHotfix(MapManager::PropertyWmoMapId, [](MapEntry* entry)
            {
                // Keep the custom WDT, area, terrain and rendering flags. Bit 9
                // is shared by the retail housing maps and garrisons in 12.1.5.
                entry->InstanceType = MAP_HOUSE_INTERIOR;
                entry->Flags[2] |= sMapStore.LookupEntry(HOUSE_INTERIOR_MAP_ID)->Flags[2] & 0x200;
            }, true);
            TC_LOG_INFO("housing", "RPS WMO: published Map hotfix for 5001, InstanceType={}, WDT={}, Flags3={}",
                int32(map->InstanceType), map->WdtFileDataID, map->Flags[2]);
        }
    }
    TC_LOG_INFO("housing", "RPS interiors: {} records, WMO enabled: {}", Registry.size(), Custom);
}

void RpsProperty::Update()
{
    Commits.ProcessReadyCallbacks();
    RpsProperty::Arrival::Update();
    if (Custom)
        RpsProperty::Wmo::Update();
    RpsProperty::Market::Update();
    Loads.ProcessReadyCallbacks();
    PositionChecks.ProcessReadyCallbacks();
    if (!LoginChecks.empty())
        UpdateLoginChecks();

    // Admission changes can arrive without another packet from this player.
    // Check only cached property sessions, not every player in the world.
    static time_t lastCheck = 0;
    time_t const now = GameTime::GetGameTime();
    if (now == lastCheck)
        return;
    lastCheck = now;
    {
        auto const deadline = Clock::now();
        std::lock_guard lock(SceneLock);
        std::erase_if(Closing, [deadline](auto const& item) { return item.second <= deadline; });
        std::erase_if(Writes, [](auto const& item) { return item.second.expired(); });
    }
    for (auto it = Sessions.begin(); it != Sessions.end();)
    {
        auto state = it->second.lock();
        if (!state)
        {
            it = Sessions.erase(it);
            continue;
        }
        ObjectGuid const guid = it++->first;
        if (!state->Active || !state->Attached)
            continue;
        if (Player* player = ObjectAccessor::FindConnectedPlayer(guid);
            player && player->IsInWorld() && !player->IsBeingTeleported() && player->GetPropertyVisit() == &state->Admission)
        {
            if (!state->Revoked && !ResolveVisit(*player, state->Admission, false))
            {
                state->Revoked = true;
                ChatHandler(player->GetSession()).SendSysMessage("Доступ к помещению закончился. Возвращаем вас ко входу.");
            }
            if (state->Revoked)
                player->LeaveProperty();
            else if (state->Editor == RpsPropertyState::GuestNotice::Pending && RpsCollection::IsWorldThread()
                && !player->GetSession()->PlayerLogout() && MapManager::GetMapPropertyId(player->FindMap()) == state->Active
                && MapManager::CanEnterPropertyMap(player->FindMap(), player))
            {
                state->Editor = RpsPropertyState::GuestNotice::Sent;
                RpsCollection::GuestEditor::Arrived(*player);
            }
        }
    }
}

RpsProperty::Record const* RpsProperty::Lookup(uint64 id)
{
    auto it = Profiles.find(id);
    if (it == Profiles.end())
        return nullptr;
    return &Registry.at(it->second);
}

WorldLocation const* RpsProperty::ReturnPoint(Player const& player)
{
    auto it = Sessions.find(player.GetGUID());
    if (it == Sessions.end())
        return nullptr;
    // The player owns the state for the lifetime of this exact admission.
    auto state = it->second.lock();
    return state && player.GetPropertyVisit() == &state->Admission ? &state->Return : nullptr;
}

void RpsProperty::EnsureNextId(uint64 next)
{
    NextId = std::max(NextId, next);
}

uint32 RpsProperty::FindProfile(Player const& player)
{
    if (!Enabled() || !player.GetSession()->GetBattlenetAccountId() || NextId > 92233719)
        return 0;
    for (uint32 profile = 1; profile <= 63; ++profile)
        if (HasClientProfile(profile) && !player.IsPropertyProfileReserved(profile) && !NativeProfileTaken(player, profile))
            return profile;
    return 0;
}

bool RpsProperty::Reserve(Player& buyer, uint32 mapId, Record& record)
{
    uint32 const profile = FindProfile(buyer);
    if (!profile || !CanStartVisit(buyer) || !HasTerrain(mapId))
        return false;
    uint32 const account = buyer.GetSession()->GetBattlenetAccountId();
    if (!Pending.emplace(ProfileKey{ account, profile }, NextId).second)
        return false;
    record = { NextId++, buyer.GetGUID().GetCounter(), account, profile, mapId };
    return true;
}

void RpsProperty::FinishReserve(Record const& record, bool success)
{
    auto pending = Pending.find({ record.Account, record.Profile });
    if (pending == Pending.end() || pending->second != record.Id)
        return;
    Pending.erase(pending);
    if (success && !Register(record))
        TC_LOG_ERROR("housing", "RPS property {} profile collision after commit", record.Id);
}

bool RpsProperty::IsInUse(uint64 id)
{
    if (!id || Occupied(id) || Wmo::IsPending(id) || IsClosing(id))
        return true;
    std::lock_guard lock(SceneLock);
    return HasWrites(id);
}

std::shared_ptr<RpsProperty::SceneWrite> RpsProperty::TrackWrite(uint64 id)
{
    return BeginWrite(id, false);
}

bool RpsProperty::IsClosing(uint64 id)
{
    if (!id)
        return false;
    std::lock_guard lock(SceneLock);
    auto it = Closing.find(id);
    return Locked.contains(id) || (it != Closing.end() && it->second > Clock::now());
}

void RpsProperty::CancelClose(uint64 id)
{
    std::lock_guard lock(SceneLock);
    Closing.erase(id);
}

void RpsProperty::CloseVisits(uint64 id)
{
    if (!id || !Lookup(id) || Market::IsTemplate(id))
        return;
    {
        std::lock_guard lock(SceneLock);
        if (Locked.contains(id))
            return;
        Closing[id] = Clock::now() + std::chrono::seconds(60);
    }

    // Invalidate pending loads and ACKs before returning occupants. A lease
    // expiry also covers an owner who was still inside when it elapsed.
    for (auto const& [guid, weak] : Sessions)
    {
        auto state = weak.lock();
        if (!state || state->Revoked || (state->Loading != id && state->Active != id))
            continue;
        state->Revoked = true;
        if (Player* guest = ObjectAccessor::FindConnectedPlayer(guid); guest && guest->IsInWorld())
        {
            ChatHandler(guest->GetSession()).SendSysMessage("Помещение закрывается. Возвращаем вас ко входу.");
            if (state->Attached && guest->GetPropertyVisit() == &state->Admission)
                guest->LeaveProperty();
        }
    }
}

bool RpsProperty::LockForSale(uint64 id)
{
    if (!id || !Lookup(id) || Market::IsTemplate(id) || Occupied(id) || Wmo::IsPending(id))
        return false;
    std::lock_guard lock(SceneLock);
    if (HasWrites(id) || !Locked.insert(id).second)
        return false;
    Closing.erase(id);
    return true;
}

void RpsProperty::FinishSale(uint64 id, bool success, bool retainOwnership)
{
    std::lock_guard lock(SceneLock);
    if (!Locked.erase(id) || !success)
        return;
    // Remove old cached owner state before a profile can be reused. No active or
    // loading visit can have crossed the sale lock.
    for (auto const& [guid, weak] : Sessions)
        if (auto state = weak.lock())
            state->Scenes.erase(id);
    // A collection-only recovery keeps the address, profile and entrance.
    if (retainOwnership)
        return;
    Arrival::Forget(id);
    if (auto it = Profiles.find(id); it != Profiles.end())
    {
        Registry.erase(it->second);
        Profiles.erase(it);
    }
}

std::vector<RpsProperty::Record> RpsProperty::List(Player const& player)
{
    std::vector<Record> result;
    uint32 account = player.GetSession()->GetBattlenetAccountId();
    for (auto it = Registry.lower_bound({ account, 0 }); it != Registry.end() && it->first.first == account; ++it)
        if (it->second.Owner == player.GetGUID().GetCounter())
            result.push_back(it->second);
    return result;
}

bool Player::IsPropertyProfileReserved(uint32 profile) const
{
    if (!RpsProperty::Enabled())
        return false;
    ProfileKey key{ GetSession()->GetBattlenetAccountId(), profile };
    return Registry.contains(key) || Pending.contains(key);
}

uint64 Player::GetActivePropertyId() const
{
    return _propertyState ? _propertyState->Active : 0;
}

Housing* Player::GetHousingByPropertyId(uint64 id) const
{
    if (GetActivePropertyId() == id && IsPropertyGuest())
        return nullptr;
    if (_propertyState)
        if (auto it = _propertyState->Scenes.find(id); it != _propertyState->Scenes.end())
            return it->second.get();
    return nullptr;
}

void RpsProperty::Guest::SyncDecor(RpsCollection::HomeScene::Change const& change)
{
    if (!RpsCollection::IsWorldThread() || !RpsCollection::HomesEnabled() || !change.Admission.UnitId
        || !change.Admission.Valid() || !change.Admission.Previewer.IsEmpty())
        return;

    // Include a snapshot already loaded while the visitor is still awaiting
    // worldport. TrackWrite protects the earlier interval up to SELECT completion.
    for (auto const& [guid, weak] : Sessions)
    {
        auto state = weak.lock();
        if (!state || state->Revoked || !state->GuestScene)
            continue;
        auto const& visit = state->Admission;
        if (visit.Guest && !visit.Preview && visit.PropertyId == change.PropertyId
            && visit.UnitId == change.Admission.UnitId && visit.Generation == change.Admission.Generation)
            RpsCollection::HomeScene::Mirror(*state->GuestScene, change);
    }
}

Housing const* Player::GetGuestPropertyScene(uint64 id) const
{
    return IsPropertyGuest() && GetActivePropertyId() == id ? _propertyState->GuestScene.get() : nullptr;
}

RpsProperty::Visit const* Player::GetPropertyVisit() const
{
    return GetActivePropertyId() ? &_propertyState->Admission : nullptr;
}

bool Player::IsPropertyGuest() const
{
    return GetActivePropertyId() && _propertyState->Admission.Guest;
}

bool Player::IsPropertyPreview() const
{
    return GetActivePropertyId() && _propertyState->Admission.Preview;
}

bool Player::HasValidPropertyVisit() const
{
    return GetActivePropertyId() && !_propertyState->Revoked && _propertyState->Admission.PropertyId == _propertyState->Active;
}

bool Player::_RecheckPropertyVisit()
{
    if (!HasValidPropertyVisit())
        return false;
    if (!ResolveVisit(*this, _propertyState->Admission, false))
        _propertyState->Revoked = true;
    return !_propertyState->Revoked;
}

void Player::CreateProperty(uint32 profile, uint32 mapId)
{
    ChatHandler chat(GetSession());
    uint32 account = GetSession()->GetBattlenetAccountId();
    if (!RpsProperty::Enabled() || !account || !HasClientProfile(profile) || NextId > 92233719)
        return chat.SendSysMessage("Нужен профиль района из NeighborhoodMap. Попробуйте 1 или 2.");
    if (!CanStartVisit(*this))
        return chat.SendSysMessage("Создайте дом в открытом мире, вне боя и транспорта.");
    if (IsPropertyProfileReserved(profile) || NativeProfileTaken(*this, profile))
        return chat.SendSysMessage("Этот профиль уже занят домом учётной записи или ожидает записи.");
    if (!HasTerrain(mapId))
        return chat.SendSysMessage("Интерьер недоступен. Проверьте карту 2783 или флаг WMO и серверный тайл 5001.");

    Record record{ NextId++, GetGUID().GetCounter(), account, profile, mapId };
    Housing house(this);
    if (!Bind(house, record) || house.Create(ObjectGuid::Empty, 0) != HOUSING_RESULT_SUCCESS)
        return chat.SendSysMessage("Создать начальную комнату не удалось. Дом не записан.");

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    auto* stmt = CharacterDatabase.GetPreparedStatement(CHAR_INS_PROPERTY_REGISTRY);
    stmt->setUInt64(0, record.Id);
    stmt->setUInt64(1, record.Owner);
    stmt->setUInt32(2, account);
    stmt->setUInt8(3, uint8(profile));
    stmt->setUInt32(4, mapId);
    trans->Append(stmt);
    house.SaveToDB(trans);

    ProfileKey key{ account, profile };
    if (!Pending.emplace(key, record.Id).second)
        return chat.SendSysMessage("Профиль дома занят другой операцией.");
    Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete([record, guid = GetGUID()](bool success)
    {
        RpsProperty::FinishReserve(record, success);
        if (!success)
            TC_LOG_ERROR("housing", "RPS property {} creation failed", record.Id);

        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (!player || player->GetSession()->GetBattlenetAccountId() != record.Account)
            return;
        ChatHandler response(player->GetSession());
        if (success)
            response.PSendSysMessage("Дом %llu создан на карте %u. Для входа .rps home enter %llu", record.Id, record.MapId, record.Id);
        else
            response.SendSysMessage("База не подтвердила создание дома. Профиль освобождён.");
    });
}

void RpsProperty::CancelResume(Player& player)
{
    LoginChecks.erase(player.GetGUID());
    // OnLogout and the start of a new visit share this hook.
    if (player.IsPropertyGuest() && player.GetSession()->PlayerLogout())
        if (auto it = Sessions.find(player.GetGUID()); it != Sessions.end())
            if (auto state = it->second.lock(); state && player.GetPropertyVisit() == &state->Admission)
                state->LeaveGuestEditor(player);
}

void RpsProperty::OnLoginScreen(Player& player, int32 clientMap, bool showing)
{
    ObjectGuid guid = player.GetGUID();
    auto it = LoginChecks.find(guid);
    if (it == LoginChecks.end())
        return;
    LoginCheck& check = *it->second;
    if (!CanStartVisit(player) || !check.Matches(player))
    {
        LoginChecks.erase(it);
        return;
    }

    // Use the map sent in LOGIN_VERIFY_WORLD, not the physical map saved in
    // characters. A later screen (including the interior) must not rearm us.
    uint32 const expected = RpsWorldDecor::View::WireMap(*player.GetSession(), check.OutsideMap);
    if (clientMap < 0 || uint32(clientMap) != expected)
    {
        TC_LOG_DEBUG("housing", "RPS resume {} waiting for login map {}, received {}", guid.ToString(), expected, clientMap);
        return;
    }
    // A real screen can finish after the mover ACK. Give it the full grace
    // period once, without restarting the timer for duplicate notifications.
    auto const next = showing ? LoginCheck::Screen::Visible : LoginCheck::Screen::Closed;
    if (check.Loading != next)
    {
        check.Loading = next;
        check.ReadyAfter = {};
    }
}

void RpsProperty::ResumeOnLogin(Player& player)
{
    if (!Enabled() || !ResumeEnabled || !CanStartVisit(player))
        return;

    // PlayerLoading() is already false here. Load the continuation now, but
    // don't start another worldport until the client has entered this world.
    ObjectGuid guid = player.GetGUID();
    uint32 const account = player.GetSession()->GetAccountId();
    auto& token = LoginChecks[guid];
    token = std::make_shared<LoginCheck>(account, player.GetWeakPtr(), player.GetMapId());
    std::weak_ptr<LoginCheck> login = token;
    auto sql = Trinity::StringFormat("SELECT propertyId,unitId,generation,interactionId,guest,mapId,posX,posY,posZ,orientation,"
        "outsideMap,outsideX,outsideY,outsideZ FROM rps_property_resume WHERE guid={} AND accountId={}", guid.GetCounter(), account);
    PositionChecks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([guid, login](QueryResult result)
    {
        auto current = login.lock();
        if (!current)
            return;
        Player* actor = ObjectAccessor::FindConnectedPlayer(guid);
        if (!result || !actor || !CanStartVisit(*actor) || !current->Matches(*actor))
        {
            LoginChecks.erase(guid);
            return;
        }
        Field* f = result->Fetch();
        Visit visit;
        visit.PropertyId = f[0].GetUInt64();
        visit.UnitId = f[1].GetUInt64();
        visit.Generation = f[2].GetUInt32();
        visit.Source = f[3].GetUInt64();
        visit.Guest = f[4].GetUInt8() != 0;
        Position outside(f[11].GetFloat(), f[12].GetFloat(), f[13].GetFloat());
        Record const* record = ResolveVisit(*actor, visit, false);
        if (!record || record->MapId != f[5].GetUInt32() || actor->GetMapId() != f[10].GetUInt32()
            || !outside.IsPositionValid() || actor->GetExactDist(&outside) > 2.0f)
        {
            LoginChecks.erase(guid);
            CharacterDatabase.PExecute("DELETE FROM rps_property_resume WHERE guid={} AND accountId={}", guid.GetCounter(), current->Account);
            return;
        }
        visit.ResumeAt.emplace(f[6].GetFloat(), f[7].GetFloat(), f[8].GetFloat(), f[9].GetFloat());
        current->Pending = visit;
        current->Outside = outside;
    }));
}

void Player::EnterProperty(uint64 id)
{
    VisitProperty({ 0, id });
}

void Player::VisitProperty(RpsProperty::Visit const& visit)
{
    if (!CanStartVisit(*this))
        return RejectAdmission(*this, visit, "Вход доступен из открытого мира, вне боя и транспорта. Чтобы сменить дом, сначала выйдите.");
    uint64 const id = visit.PropertyId;
    Record const* record = ResolveVisit(*this, visit, !visit.ResumeAt);
    if (!record || !HasClientProfile(record->Profile))
        return RejectAdmission(*this, visit, "Дом недоступен. Проверьте права, профиль дома или откройте его у входа заново.");
    if (!HasTerrain(record->MapId))
        return RejectAdmission(*this, visit, "Интерьер отключён или отсутствует тайл серверной карты.");
    bool const collection = RpsCollection::HomesEnabled();
    if (collection && RpsCollection::Home::Pending(id))
        return RejectAdmission(*this, visit, "Дом сохраняется. Повторите вход через несколько секунд.");
    if (!_propertyState)
    {
        _propertyState = std::make_shared<RpsPropertyState>();
        Sessions[GetGUID()] = _propertyState;
    }
    if (_propertyState->Loading)
        return RejectAdmission(*this, visit, "Дождитесь загрузки интерьера.");
    RpsProperty::CancelResume(*this);
    _propertyState->Admission = visit;
    _propertyState->BeforeReturn.reset();
    if (visit.ResumeAt)
        _propertyState->Return = GetWorldLocation();
    _propertyState->Revoked = false;
    _propertyState->ReturnSaved = visit.ResumeAt.has_value();
    if (!visit.Guest && GetHousingByPropertyId(id))
        return _VisitLoadedProperty(id);

    auto holder = std::make_shared<CharacterDatabaseQueryHolder>();
    constexpr std::array queries{ CHAR_SEL_PROPERTY, CHAR_SEL_PROPERTY_DECOR, CHAR_SEL_PROPERTY_ROOMS,
        CHAR_SEL_PROPERTY_FIXTURES, CHAR_SEL_PROPERTY_CATALOG, CHAR_SEL_PROPERTY_COUNTS };
    holder->SetSize(queries.size());
    for (size_t i = 0; i < queries.size(); ++i)
    {
        auto* stmt = CharacterDatabase.GetPreparedStatement(queries[i]);
        for (uint8 param = 0; param < (queries[i] == CHAR_SEL_PROPERTY_COUNTS ? 4 : 1); ++param)
            stmt->setUInt64(param, id);
        if (!holder->SetPreparedQuery(i, stmt))
            return RejectAdmission(*this, visit, "Ошибка подготовки загрузки интерьера.");
    }

    // Home::Submit requires an exclusive scene ticket. Keep this read alive
    // through publication so a guest cannot move decor between SELECT and
    // installation of the owner's cached scene, even after a logout.
    auto read = collection ? RpsProperty::TrackWrite(id) : nullptr;
    _propertyState->Loading = id;
    // Session callbacks also run in map updates. Resolve the physical endpoint
    // and current group/ACL on the world thread, without retaining a session.
    Loads.AddCallback(CharacterDatabase.DelayQueryHolder(holder)).AfterComplete(
        [guid = GetGUID(), id, state = std::weak_ptr<RpsPropertyState>(_propertyState),
         source = GetMapId(), read = std::move(read)](SQLQueryHolderBase const& results)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        auto locked = state.lock();
        if (!player || !locked || player->_propertyState != locked || locked->Loading != id)
            return;
        locked->Loading = 0;
        Record const* current = !locked->Revoked && CanStartVisit(*player) && player->GetMapId() == source
            && (!locked->Admission.ResumeAt || player->GetExactDist(&locked->Return) <= 2.0f)
            ? ResolveVisit(*player, locked->Admission, !locked->Admission.ResumeAt) : nullptr;
        if (!current)
            return RejectAdmission(*player, locked->Admission, "Условия входа изменились. Повторите вход.");
        auto house = locked->Admission.Guest ? RpsProperty::Guest::Create(*current) : std::make_unique<Housing>(player);
        if (!house || !Bind(*house, *current) || !LoadScene(results, *house))
        {
            TC_LOG_ERROR("housing", "RPS property {} refused an incomplete scene", id);
            return RejectAdmission(*player, locked->Admission, "Не удалось полностью загрузить дом. Сохранение отключено.");
        }
        if (locked->Admission.Guest)
            locked->GuestScene = std::move(house);
        else
            locked->Scenes.emplace(id, std::move(house));
        player->_VisitLoadedProperty(id);
    });
}

void Player::_VisitLoadedProperty(uint64 id)
{
    auto const& admission = _propertyState->Admission;
    if (admission.UnitId && !_propertyState->ReturnSaved)
    {
        // A crash before the next autosave must leave the character at this
        // entrance. Use the existing position writer, never teleport on queueing.
        // Guard against a concurrent logout, later save or account change.
        ObjectGuid const guid = GetGUID();
        uint32 const account = GetSession()->GetAccountId();
        if (!_propertyState->BeforeReturn)
        {
            // A normal autosave updates logout_time, and the last save can
            // still refer to a dungeon. Match that row under lock instead of
            // treating either as a logout. Quantize on the DB side both times
            // so text conversion of FLOAT values cannot change the comparison.
            std::string sql = Trinity::StringFormat(
                "SELECT logout_time,instance_id,map,CAST(ROUND(position_x*1000) AS SIGNED),"
                "CAST(ROUND(position_y*1000) AS SIGNED),CAST(ROUND(position_z*1000) AS SIGNED),"
                "CAST(ROUND(orientation*10000) AS SIGNED) FROM characters WHERE guid={} AND account={} "
                "AND `online`=1 AND deleteDate IS NULL AND logout_time<={}",
                guid.GetCounter(), account, GameTime::GetGameTime());
            _propertyState->Loading = id;
            PositionChecks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
                [guid, account, id, source = GetMapId(), state = std::weak_ptr<RpsPropertyState>(_propertyState)](QueryResult result)
            {
                auto locked = state.lock();
                Player* player = ObjectAccessor::FindConnectedPlayer(guid);
                if (!locked || !player || player->_propertyState != locked || locked->Loading != id)
                    return;
                locked->Loading = 0;
                if (!result || locked->Revoked || player->GetSession()->GetAccountId() != account
                    || !CanStartVisit(*player) || player->GetMapId() != source
                    || !ResolveVisit(*player, locked->Admission, true))
                {
                    locked->GuestScene.reset();
                    return RejectAdmission(*player, locked->Admission, "Условия входа изменились. Откройте меню у входа заново.");
                }
                Field* row = result->Fetch();
                locked->BeforeReturn = RpsPropertyState::SavedPosition{ row[0].GetInt64(), row[1].GetUInt32(), row[2].GetUInt16(),
                    row[3].GetInt64(), row[4].GetInt64(), row[5].GetInt64(), row[6].GetInt64() };
                player->_VisitLoadedProperty(id);
            }));
            return;
        }
        auto const saved = *_propertyState->BeforeReturn;
        _propertyState->BeforeReturn.reset();
        WorldLocation const outside = GetWorldLocation();
        if (!MapManager::IsValidMapCoord(outside) || outside.GetMapId() > 0xFFFF || GetZoneId() > 0xFFFF)
            return RejectAdmission(*this, admission, "Не удалось определить безопасную точку возврата.");

        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        tx->PAppend("SET @rps_return_guid=(SELECT guid FROM characters WHERE guid={} AND account={} "
            "AND `online`=1 AND deleteDate IS NULL AND logout_time={} AND instance_id={} AND map={} "
            "AND ROUND(position_x*1000)={} AND ROUND(position_y*1000)={} AND ROUND(position_z*1000)={} "
            "AND ROUND(orientation*10000)={} FOR UPDATE)",
            guid.GetCounter(), account, saved.SavedAt, saved.Instance, saved.Map, saved.X, saved.Y, saved.Z, saved.Orientation);
        tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE @rps_return_guid IS NULL");
        // SavePositionInDB updates the map and coordinates only.
        if (saved.Instance)
            tx->PAppend("UPDATE characters SET instance_id=0 WHERE guid={}", guid.GetCounter());
        SavePositionInDB(outside, uint16(GetZoneId()), guid, tx);
        // The arrival and any later edits belong to this exact door and
        // ownership generation, even if an administrator moves the route.
        tx->PAppend("INSERT INTO rps_property_admission "
            "(actorGuid,interactionId,unitId,propertyId,generation,kind,spawnId,entry,mapId,returnX,returnY,returnZ,returnO,mode,createdAt) "
            "SELECT {},{},u.unitId,{},u.generation,r.kind,r.spawnId,r.entry,r.mapId,{},{},{},{},{},UNIX_TIMESTAMP() "
            "FROM rps_property_unit u JOIN rps_property_route r ON r.unitId=u.unitId "
            "WHERE u.unitId={} AND u.generation={} AND COALESCE(u.propertyId,u.templateId)={} "
            "AND r.kind={} AND r.spawnId={} AND r.entry={} AND r.mapId={} AND (r.flags & {})<>0",
            guid.GetCounter(), admission.Source, id, outside.GetPositionX(), outside.GetPositionY(), outside.GetPositionZ(),
            outside.GetOrientation(), admission.Preview ? 2 : admission.Guest ? 1 : 0, admission.UnitId, admission.Generation,
            id, admission.Kind, admission.Spawn, admission.Entry, outside.GetMapId(),
            uint32(admission.Preview ? RpsProperty::Market::Preview : RpsProperty::Market::Enter));
        tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE ROW_COUNT()<>1");
        _propertyState->Loading = id;
        Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [guid, account, outside, id, token = admission.Source, state = std::weak_ptr<RpsPropertyState>(_propertyState)](bool committed)
        {
            if (state.expired())
                return;
            std::string sql = Trinity::StringFormat(
                "SELECT guid FROM characters WHERE guid={} AND account={} AND `online`=1 AND deleteDate IS NULL "
                "AND instance_id=0 AND map={} AND ABS(position_x-({}))<0.01 AND ABS(position_y-({}))<0.01 "
                "AND ABS(position_z-({}))<0.01 AND ABS(orientation-({}))<0.001 "
                "AND EXISTS (SELECT 1 FROM rps_property_admission WHERE actorGuid={} AND interactionId={} AND propertyId={})",
                guid.GetCounter(), account, outside.GetMapId(), outside.GetPositionX(), outside.GetPositionY(),
                outside.GetPositionZ(), outside.GetOrientation(), guid.GetCounter(), token, id);
            PositionChecks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
                [guid, account, outside, id, state, committed](QueryResult result)
            {
                auto locked = state.lock();
                Player* player = ObjectAccessor::FindConnectedPlayer(guid);
                if (!locked || !player || player->_propertyState != locked || locked->Loading != id)
                    return;
                locked->Loading = 0;
                if (!committed || !result || locked->Revoked || player->GetSession()->GetAccountId() != account
                    || !CanStartVisit(*player) || player->GetMapId() != outside.GetMapId()
                    || !ResolveVisit(*player, locked->Admission, true))
                {
                    locked->GuestScene.reset();
                    return RejectAdmission(*player, locked->Admission,
                        "Не удалось подтвердить точку возврата или доступ. Откройте меню у входа заново.");
                }
                locked->Return = outside;
                locked->ReturnSaved = true;
                player->_VisitLoadedProperty(id);
            }));
        });
        return;
    }

    Housing const* house = admission.Guest ? _propertyState->GuestScene.get() : GetHousingByPropertyId(id);
    if (!house)
        return RejectAdmission(*this, admission, "Интерьер больше не доступен. Повторите вход.");
    uint32 mapId = house->GetPropertyMapId();
    HouseInteriorMap* map = sMapMgr->FindOrCreatePropertyMap(mapId, id, house->GetOwnerGuid(),
        admission.Preview ? GetGUID() : ObjectGuid::Empty, admission.UnitId, admission.Generation);
    if (!map || (!admission.Guest && (!m_playerHouseInfoComponentData.has_value() || !GetSession()->HasHousingPlayerHouseEntity())))
    {
        _propertyState->GuestScene.reset();
        return RejectAdmission(*this, admission, "Не удалось подготовить карту или данные дома.");
    }

    if (!_propertyState->ReturnSaved)
        _propertyState->Return = GetWorldLocation();
    // Only tear down the outdoor editor after admission and map validation.
    // Stop alone would leave the settings aura and the selected GO in the house.
    bool const editingWorld = RpsWorldDecor::Active(*this) || GameObjectSettingsAdapter::IsModeActive(this);
    if (editingWorld)
    {
        TC_LOG_INFO("housing", "RPS property: {} leaving world editor map={} plot={} epoch={} for property={} map={}",
            GetGUID().ToString(), GetMapId(), RpsWorldDecor::SessionId(*this), RpsWorldDecor::EditorEpoch(*this), id, mapId);
        GameObjectSettingsAdapter::SetModeActive(this, false);
    }
    _propertyState->Active = id;
    Position target = RpsProperty::Arrival::Destination(*house, admission.UnitId);
    if (auto const& saved = admission.ResumeAt; saved && saved->IsPositionValid()
        && !house->FindRoomGuidAtPosition(saved->GetPositionX(), saved->GetPositionY(), saved->GetPositionZ()).IsEmpty())
        target = *saved;
    if (admission.ResumeAt)
        TC_LOG_INFO("housing", "RPS resume {} property {} map {} at {}", GetGUID().ToString(), id, mapId, target.ToString());
    if (!TeleportTo(WorldLocation(mapId, target), TELE_TO_NONE, map->GetInstanceId()))
    {
        _propertyState->Active = 0;
        _propertyState->GuestScene.reset();
        RejectAdmission(*this, admission, editingWorld
            ? "Перенос в дом отклонён. Для возобновления настройки мира введите .worldsettings."
            : "Перенос в дом отклонён.");
    }
}

bool Player::LeaveProperty()
{
    if (!GetActivePropertyId() || IsBeingTeleported() || MapManager::GetMapPropertyId(FindMap()) != GetActivePropertyId())
        return false;
    // Doors and spells can run on MAP. Never delay those teleports or touch
    // WORLD editor state there. The destination ACK handles the detach.
    bool const detached = _propertyState->LeaveGuestEditor(*this);
    if (TeleportTo(_propertyState->Return) || TeleportTo(m_homebind))
        return true;
    if (detached && HasValidPropertyVisit())
        _propertyState->Editor = RpsPropertyState::GuestNotice::Pending;
    return false;
}

WorldLocation const* Player::_PropertyReturn() const
{
    return GetActivePropertyId() ? &_propertyState->Return : nullptr;
}

void Player::_SaveProperties(CharacterDatabaseTransaction const& trans)
{
    // Same transaction as the character's safe outside position. A preview is
    // temporary, and an in-flight worldport is not a confirmed room position.
    if (ResumeEnabled && _propertyState)
    {
        auto const& v = _propertyState->Admission;
        auto const& outside = _propertyState->Return;
        if (_propertyState->Attached && HasValidPropertyVisit() && !v.Preview && !IsBeingTeleported()
            && MapManager::GetMapPropertyId(FindMap()) == v.PropertyId && IsPositionValid() && outside.IsPositionValid())
            trans->PAppend("REPLACE INTO rps_property_resume (guid,accountId,propertyId,unitId,generation,interactionId,guest,"
                "mapId,posX,posY,posZ,orientation,outsideMap,outsideX,outsideY,outsideZ) VALUES ({},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{})",
                GetGUID().GetCounter(), GetSession()->GetAccountId(), v.PropertyId, v.UnitId, v.Generation, v.Source, uint32(v.Guest),
                GetMapId(), GetPositionX(), GetPositionY(), GetPositionZ(), GetOrientation(), outside.GetMapId(),
                outside.GetPositionX(), outside.GetPositionY(), outside.GetPositionZ());
        else if (!_propertyState->Loading)
            trans->PAppend("DELETE FROM rps_property_resume WHERE guid={}", GetGUID().GetCounter());
    }
    if (_propertyState)
        for (auto const& [id, house] : _propertyState->Scenes)
        {
            // A save already being assembled wins against the transfer. The
            // queued statements retain its token once this scope has ended.
            if (auto write = BeginWrite(id, true); write && FindOwned(*this, id)
                && !RpsProperty::Market::IsTemplate(id) && !RpsProperty::Market::Store::PendingTemplate(id))
                house->SaveToDB(trans);
        }
}

void Player::_UpdatePropertyMap(Map* map)
{
    uint64 id = GetActivePropertyId();
    if (!id)
        return;
    if (ResumeEnabled && MapManager::GetMapPropertyId(map) != id)
        CharacterDatabase.PExecute("DELETE FROM rps_property_resume WHERE guid={}", GetGUID().GetCounter());
    if (IsPropertyGuest())
    {
        // A visitor must never install the owner's catalog or account mirrors.
        if (MapManager::GetMapPropertyId(map) == id)
        {
            // SetMap precedes AddPlayerToMap, which can still fail. Notify
            // only after WORLD sees this admission in the destination map.
            if (!_propertyState->Attached && !IsPropertyPreview() && _propertyState->Admission.UnitId
                && RpsCollection::GuestEditorEnabled())
                _propertyState->Editor = RpsPropertyState::GuestNotice::Pending;
            _propertyState->Attached = true;
        }
        else
        {
            // Also covers summons and direct teleports bypassing LeaveProperty.
            _propertyState->LeaveGuestEditor(*this);
            _propertyState->Editor = RpsPropertyState::GuestNotice::None;
            _propertyState->Active = 0;
            _propertyState->Attached = false;
            _propertyState->GuestScene.reset();
        }
        return;
    }
    Housing* house = GetHousingByPropertyId(id);
    HousingPlayerHouseEntity& entity = GetSession()->GetHousingPlayerHouseEntity();
    if (MapManager::GetMapPropertyId(map) == id)
    {
        if (_propertyState->Attached)
            return;
        _propertyState->Attached = true;
        _propertyState->PreviousEntity = entity.GetGUID();
        UF::PlayerMirrorHouse& mirror = AddDynamicUpdateFieldValue(
            m_values.ModifyValue(&Player::m_playerHouseInfoComponentData, 0)
                .ModifyValue(&UF::PlayerHouseInfoComponentData::Houses));
        mirror.HouseGUID = house->GetHouseGuid();
        mirror.NeighborhoodGUID = ObjectGuid::Empty;
        mirror.MapID = house->GetPropertyMapId();
        mirror.PlotID = house->GetPlotIndex();
        mirror.Level = house->GetLevel();
        mirror.Favor = house->GetFavor();
        SetCurrentHouse(house->GetHouseGuid());
        house->SyncUpdateFields();
        house->PopulateCatalogStorageEntries();
        return;
    }

    _propertyState->Active = 0;
    if (!_propertyState->Attached)
        return;
    _propertyState->Attached = false;
    GetSession()->ForceExitHousingEditorModes(house->GetHouseGuid());
    house->ClearPropertyStorage();
    SetCurrentHouse(ObjectGuid::Empty);
    WorldPackets::Housing::HousingHouseStatusResponse status;
    status.HouseGuid = house->GetHouseGuid();
    status.AccountGuid = GetSession()->GetBattlenetAccountGUID();
    status.OwnerPlayerGuid = house->GetOwnerGuid();
    GetSession()->SendPacket(status.Write());
    auto const& mirrors = m_playerHouseInfoComponentData->Houses;
    for (size_t i = 0; i < mirrors.size(); ++i)
        if (mirrors[i].HouseGUID == house->GetHouseGuid())
        {
            RemoveDynamicUpdateFieldValue(m_values.ModifyValue(&Player::m_playerHouseInfoComponentData, 0)
                .ModifyValue(&UF::PlayerHouseInfoComponentData::Houses), i);
            break;
        }
    if (Housing* ordinary = GetHousing())
    {
        ordinary->SyncUpdateFields();
        ordinary->PopulateCatalogStorageEntries();
    }
    else
    {
        entity.SetGuid(_propertyState->PreviousEntity);
        entity.SetEntityGUID(ObjectGuid::Empty);
        entity.SetCosmeticOwner(ObjectGuid::Empty);
        entity.SetLevel(0);
        entity.SetFavor(0);
        entity.SetBudgets(0, 0, 0, 0);
    }
}
