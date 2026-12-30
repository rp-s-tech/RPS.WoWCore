#include "RoleplayProperty.h"

#include "Account.h"
#include "CharacterCache.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Housing.h"
#include "HousingMgr.h"
#include "Player.h"
#include "RealmList.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayPropertyEntry.h"
#include "RoleplayPropertyMarket.h"
#include "WorldSession.h"
#include <array>
#include <cmath>

namespace
{
    // Both Execute and CommitTransaction own their statements through completion.
    // This covers individual dye/room writes as well as a complete player save.
    class SceneStatement final : public CharacterDatabasePreparedStatement
    {
    public:
        SceneStatement(CharacterDatabaseStatements index, uint64 id)
            : CharacterDatabasePreparedStatement(index, Capacity(index)), _write(RpsProperty::TrackWrite(id)) { }

    private:
        static uint8 Capacity(CharacterDatabaseStatements index)
        {
            // Let the pool determine the parameter count, once per statement type.
            static thread_local std::array<uint8, MAX_CHARACTERDATABASE_STATEMENTS> sizes{};
            if (!sizes[index])
            {
                std::unique_ptr<CharacterDatabasePreparedStatement> probe(CharacterDatabase.GetPreparedStatement(index));
                sizes[index] = uint8(probe->GetParameters().size());
            }
            return sizes[index];
        }

        std::shared_ptr<RpsProperty::SceneWrite> _write;
    };

    bool ContainsPosition(Position const& minBounds, Position const& maxBounds, Position const& pos)
    {
        return pos.IsPositionValid()
            && pos.GetPositionX() >= minBounds.GetPositionX() && pos.GetPositionX() <= maxBounds.GetPositionX()
            && pos.GetPositionY() >= minBounds.GetPositionY() && pos.GetPositionY() <= maxBounds.GetPositionY()
            && pos.GetPositionZ() >= minBounds.GetPositionZ() && pos.GetPositionZ() <= maxBounds.GetPositionZ();
    }
}

CharacterDatabasePreparedStatement* Housing::PrepareHousingStatement(CharacterDatabaseStatements index) const
{
    if (_propertyId && RpsProperty::Market::Enabled())
        return new SceneStatement(GetPropertyStatement(index), _propertyId);
    return CharacterDatabase.GetPreparedStatement(_propertyId ? GetPropertyStatement(index) : index);
}

uint64 Housing::GetCatalogGuidBase() const
{
    return _propertyId ? PROPERTY_STORAGE_BASE + _propertyId * STORAGE_GUID_OWNER_SCALE
        : _ownerGuid.GetCounter() * STORAGE_GUID_OWNER_SCALE;
}

uint64 Housing::GetDecorDbId(ObjectGuid guid) const
{
    // GetCounter() masks the low word down to 40 bits. Housing/1 carries the entire 64-bit instance ID.
    return _propertyId ? guid.GetRawValue(0) : guid.GetCounter();
}

bool Housing::BindProperty(uint64 propertyId, uint32 profileId, uint32 mapId)
{
    if (!RpsProperty::Enabled() || _propertyId || !_houseGuid.IsEmpty() || !propertyId || propertyId >= PROPERTY_STORAGE_BASE / STORAGE_GUID_OWNER_SCALE
        || !profileId || profileId > 63 || (mapId != HOUSE_INTERIOR_MAP_ID && (mapId != CUSTOM_INTERIOR_MAP_ID || !RpsProperty::WmoEnabled())))
        return false;

    _propertyId = propertyId;
    _propertyProfileId = profileId;
    _propertyMapId = mapId;
    return true;
}

bool Housing::SetPropertyInterior(Position const& entry, Position const& minBounds, Position const& maxBounds)
{
    if (!IsCustomPropertyInterior() || !_houseGuid.IsEmpty() || !minBounds.IsPositionValid() || !maxBounds.IsPositionValid()
        || minBounds.GetPositionX() >= maxBounds.GetPositionX() || minBounds.GetPositionY() >= maxBounds.GetPositionY()
        || minBounds.GetPositionZ() >= maxBounds.GetPositionZ() || !ContainsPosition(minBounds, maxBounds, entry))
        return false;

    _propertyMin = minBounds;
    _propertyMax = maxBounds;
    _propertyEntry = entry;
    _propertyBoundsSet = true;
    return true;
}

bool Housing::IsInsidePropertyInterior(Position const& pos) const
{
    return _propertyBoundsSet && ContainsPosition(_propertyMin, _propertyMax, pos);
}

void Housing::ClearPropertyStorage()
{
    if (!_propertyId || !_owner || !_owner->GetSession() || _houseGuid.IsEmpty())
        return;

    _pendingPlacements.clear();
    ResetStoragePopulated();
    Battlenet::Account& account = _owner->GetSession()->GetBattlenetAccount();
    uint64 const base = GetCatalogGuidBase();
    // Forced exit can run after the editor context was already cleared.
    // The shared offer band is outside this property's native stock range.
    bool const clearOffers = RpsCollection::HousingCatalogEnabled() && !_owner->GetActivePropertyId();
    if (clearOffers && RpsCollection::IsWorldThread())
        RpsCollection::Catalog::Close(*_owner);
    for (auto const& [decorGuid, houseGuid] : account.GetHousingDecorStorageEntries())
    {
        uint64 const id = decorGuid.GetRawValue(0);
        bool const nativeStock = id >= base && id - base < STORAGE_GUID_OWNER_SCALE;
        bool const offer = clearOffers && RpsCollection::Catalog::IsStorageEntry(account, decorGuid);
        if (houseGuid == _houseGuid || (houseGuid.IsEmpty() && (nativeStock || offer)))
            account.RemoveHousingDecorStorageEntry(decorGuid);
    }

    // On transfer the destination's SendInitSelf will publish the cleaned storage.
    if (_owner->IsInWorld() && account.IsInWorld())
        account.SendUpdateToPlayer(_owner);
}

bool Housing::CanInitializeProperty() const
{
    return _owner && _ownerGuid == _owner->GetGUID() && _owner->GetSession()
        && _owner->GetSession()->GetBattlenetAccountId() && (!IsCustomPropertyInterior() || _propertyBoundsSet);
}

bool Housing::HasValidPropertyRooms() const
{
    Room const* entry = GetRoom(GetEntryHallRoomGuid());
    if (!entry)
        return false;

    // The WMO shell already exists in the scene. The hidden logical room supplies the editor's coordinate frame.
    return !IsCustomPropertyInterior() || (_rooms.size() == 1 && !entry->SlotIndex && !entry->GridX && !entry->GridY
        && !entry->FloorIndex && !entry->Orientation && !entry->Mirrored);
}

void Housing::SeedPropertyCatalog()
{
    // Seed in memory once. No async writes or collection rewards before the purchase has committed.
    for (auto const& [id, quantity] : sHousingMgr.GetStarterDecorWithQuantities(_owner->GetTeam()))
    {
        if (IsCustomPropertyInterior() && IsStarterDoorDecor(id))
            continue;

        CatalogEntry& entry = _catalog[id];
        entry.DecorEntryId = id;
        entry.Count = quantity;
        entry.SourceType = DECOR_SOURCE_DEFERRED;
    }
}

bool Housing::SeedPropertyDoors(bool hasStoredDoor)
{
    // Both looks belong to the property. They share a single placement slot.
    // Do this in the scene, not through AddToCatalog (account rewards and an
    // immediate write before a new property has committed).
    uint32 placed = 0;
    for (auto const& [guid, item] : _placedDecor)
        if (IsStarterDoorDecor(item.DecorEntryId))
        {
            if (placed)
                return false;
            placed = item.DecorEntryId;
        }

    // A withdrawn door stays withdrawn. Guests see the same layout when they
    // arrive first at an old property, but never receive its inventory.
    if (!placed && !hasStoredDoor && _placedDecor.size() < MAX_HOUSING_DECOR_PER_ROOM)
    {
        bool const horde = _owner ? _owner->GetTeam() == HORDE : sCharacterCache->GetCharacterTeamByGuid(_ownerGuid) == HORDE;
        uint32 const id = horde ? STARTER_DOOR_DECOR_ID_HORDE : STARTER_DOOR_DECOR_ID_ALLIANCE;
        HouseDecorData const* data = sHousingMgr.GetHouseDecorData(id);
        uint32 const cost = sHousingMgr.GetDecorWeightCost(id);
        Position const entry = RpsProperty::Arrival::Get(_propertyId).value_or(_propertyEntry);
        Position const pos = entry.GetPositionWithOffset(Position(-2.52f, 0.0f, 0.02f));
        if (data && data->GameObjectID > 0 && IsInsidePropertyInterior(pos) && _interiorDecorWeightUsed + cost <= GetMaxInteriorDecorBudget())
        {
            PlacedDecor door;
            door.Guid = ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, id,
                GetCatalogGuidBase() + uint64(id) * STORAGE_GUID_ENTRY_SCALE);
            door.DecorEntryId = id;
            door.RoomGuid = GetEntryHallRoomGuid();
            door.PosX = pos.GetPositionX();
            door.PosY = pos.GetPositionY();
            door.PosZ = pos.GetPositionZ();
            door.RotationZ = std::sin(entry.GetOrientation() * 0.5f);
            door.RotationW = std::cos(entry.GetOrientation() * 0.5f);
            door.Scale = data->InitialScale >= 0.01f ? data->InitialScale : 1.0f;
            door.PlacementTime = GameTime::GetGameTime();
            door.SourceType = DECOR_SOURCE_DEFERRED;
            if (door.RoomGuid.IsEmpty() || !_placedDecor.emplace(door.Guid, door).second)
                return false;
            placed = id;
            _interiorDecorWeightUsed += cost;
        }
    }

    if (!_propertySnapshotAccount)
        for (uint32 id : { STARTER_DOOR_DECOR_ID_ALLIANCE, STARTER_DOOR_DECOR_ID_HORDE })
        {
            auto it = _catalog.find(id);
            if (it != _catalog.end() && it->second.Count)
            {
                if (placed == id || it->second.Count != 1)
                    return false;
                continue;
            }
            if (placed != id)
            {
                CatalogEntry& entry = _catalog[id];
                entry.DecorEntryId = id;
                entry.Count = 1;
                entry.SourceType = DECOR_SOURCE_DEFERRED;
                entry.SourceValue.clear();
            }
        }
    return true;
}

bool Housing::OwnsPropertyDecorGuid(ObjectGuid guid, uint32 entryId) const
{
    if (GetPendingPlacementEntryId(guid) == entryId)
        return true;

    // A client may supply a stock GUID without a pending placement. Only this property's stock is valid.
    auto itr = _catalog.find(entryId);
    if (itr == _catalog.end() || entryId >= STORAGE_GUID_OWNER_SCALE / STORAGE_GUID_ENTRY_SCALE)
        return false;

    uint64 const id = guid.GetRawValue(0);
    uint64 const start = GetCatalogGuidBase() + uint64(entryId) * STORAGE_GUID_ENTRY_SCALE;
    if (id < start || id - start >= STORAGE_GUID_ENTRY_SCALE
        || guid != ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, entryId, id))
        return false;

    uint64 copies = itr->second.Count;
    for (auto const& [placedGuid, decor] : _placedDecor)
        if (decor.DecorEntryId == entryId)
            ++copies;
    return id - start < copies;
}

bool Housing::CanAttachPropertyDecor(ObjectGuid guid, ObjectGuid parentGuid, ObjectGuid roomGuid) const
{
    // Resolve the complete parent chain within this house before applying the move. Cycles would never unwind.
    for (std::size_t depth = 0; !parentGuid.IsEmpty(); ++depth)
    {
        PlacedDecor const* parent = GetPlacedDecor(parentGuid);
        if (!parent || parent->RoomGuid != roomGuid || parentGuid == guid || depth >= _placedDecor.size())
            return false;
        parentGuid = parent->ParentDecorGuid;
    }
    return true;
}
