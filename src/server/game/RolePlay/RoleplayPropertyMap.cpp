#include "RoleplayProperty.h"
#include "CharacterCache.h"
#include "DB2Stores.h"
#include "HouseInteriorMap.h"
#include "Housing.h"
#include "Log.h"
#include "MapManager.h"
#include "Player.h"
#include "ScriptMgr.h"
#include <limits>
#include <mutex>

HouseInteriorMap* MapManager::FindOrCreatePropertyMap(uint32 mapId, uint64 propertyId, ObjectGuid owner,
    ObjectGuid previewer, uint64 unitId, uint32 generation)
{
    if (!propertyId || !RpsProperty::Enabled() || (mapId != HOUSE_INTERIOR_MAP_ID && mapId != PropertyWmoMapId))
        return nullptr;

    if (mapId == PropertyWmoMapId && !RpsProperty::WmoEnabled())
        return nullptr;

    MapEntry const* entry = sMapStore.LookupEntry(mapId);
    if (!entry || (!entry->IsHouseInterior() && !(mapId == PropertyWmoMapId && entry->InstanceType == MAP_COMMON)))
        return nullptr;

    HouseInteriorMap::PropertyKey key{ unitId, generation, previewer };
    if (!key.Valid() || owner.IsEmpty())
        return nullptr;
    std::scoped_lock lock(_mapsLock);
    for (auto itr = i_maps.lower_bound({ mapId, FirstPropertyInstanceId }); itr != i_maps.end() && itr->first.first == mapId; ++itr)
    {
        auto* interior = dynamic_cast<HouseInteriorMap*>(itr->second.get());
        // A server template may serve several units. Only entrances into the same
        // unit and generation share an instance. A preview is private to the viewer.
        if (!interior || interior->GetPropertyId() != propertyId || interior->GetPropertyKey() != key)
            continue;

        if (interior->GetOwnerGuid() != owner)
            return nullptr;

        interior->ScheduleUnloadWhenEmpty();
        return interior;
    }

    // Never truncate the persistent id or recycle an id that could still have a worldport ACK in flight.
    while (_nextPropertyInstanceId != std::numeric_limits<uint32>::max())
    {
        uint32 instanceId = _nextPropertyInstanceId++;
        if (FindMap_i(mapId, instanceId) || sCharacterCache->HasCharacterCacheEntry(ObjectGuid::Create<HighGuid::Player>(instanceId)))
            continue;

        auto* interior = new HouseInteriorMap(mapId, i_gridCleanUpDelay, instanceId, owner, propertyId, key);
        interior->InitSpawnGroupState();
        interior->ScheduleUnloadWhenEmpty();

        Trinity::unique_trackable_ptr<Map>& ptr = i_maps[{ mapId, instanceId }];
        ptr.reset(interior);
        interior->SetWeakPtr(ptr);
        sScriptMgr->OnCreateMap(interior);
        return interior;
    }

    TC_LOG_ERROR("maps", "MapManager::FindOrCreatePropertyMap: no instance ids available for property {}", propertyId);
    return nullptr;
}

uint64 MapManager::GetMapPropertyId(Map const* map)
{
    if (!map || map->GetInstanceId() < FirstPropertyInstanceId ||
        (map->GetId() != HOUSE_INTERIOR_MAP_ID && map->GetId() != PropertyWmoMapId))
        return 0;

    if (auto const* interior = dynamic_cast<HouseInteriorMap const*>(map))
        return interior->GetPropertyId();

    return 0;
}

bool MapManager::CanEnterPropertyMap(Map const* map, Player const* player)
{
    if (!map || !player)
        return false;

    uint64 propertyId = GetMapPropertyId(map);
    if (!propertyId)
        return map->GetId() != PropertyWmoMapId || !RpsProperty::WmoEnabled();

    // An instance id alone (summon, GM teleport, etc.) is not a property admission.
    if (!RpsProperty::Enabled() || player->GetActivePropertyId() != propertyId ||
        (map->GetId() == PropertyWmoMapId && !RpsProperty::WmoEnabled()))
        return false;

    auto const* interior = static_cast<HouseInteriorMap const*>(map);
    RpsProperty::Visit const* visit = player->GetPropertyVisit();
    if (!visit || !player->HasValidPropertyVisit())
        return false;

    HouseInteriorMap::PropertyKey key{ visit->UnitId, visit->Generation, visit->Preview ? player->GetGUID() : ObjectGuid::Empty };
    Housing const* housing = visit->Guest ? player->GetGuestPropertyScene(propertyId) : player->GetHousingByPropertyId(propertyId);
    return housing && housing->GetPropertyId() == propertyId && housing->GetPropertyMapId() == map->GetId()
        && housing->GetOwnerGuid() == interior->GetOwnerGuid()
        && interior->GetPropertyKey().Admits(key, player->GetGUID(), interior->GetOwnerGuid(), visit->Guest,
            housing->GetPropertySnapshotAccount() != 0);
}

Housing* HouseInteriorMap::ResolveOwnerHousing(Player const* player) const
{
    if (!_propertyId)
        return player->GetHousingByOwner(_owner);

    RpsProperty::Visit const* visit = player->GetPropertyVisit();
    if (player->GetGUID() != _owner || !visit || visit->Guest || visit->PropertyId != _propertyId
        || _propertyKey != PropertyKey{ visit->UnitId, visit->Generation, ObjectGuid::Empty })
        return nullptr;

    Housing* housing = player->GetHousingByPropertyId(_propertyId);
    if (!housing || housing->GetOwnerGuid() != _owner || housing->GetPropertyMapId() != GetId())
        return nullptr;
    return housing;
}

bool HouseInteriorMap::HasInteriorOccupants() const
{
    if (!_propertyId)
        return HavePlayers();

    return RpsProperty::HasInteriorOccupant(GetPlayers());
}
