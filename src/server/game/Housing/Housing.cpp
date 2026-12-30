/*
 * This file is part of the TrinityCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "Housing.h"
#include "AsyncCallbackProcessor.h"
#include "ObjectAccessor.h"
#include <chrono>
#include "Account.h"
#include "DatabaseEnv.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionHomeGuard.h"
#include "RoleplayNativeDecorStorage.h"
#include "RoleplayNativeDyePayment.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyWmo.h"
#include "RoleplayWorldPlotMap.h"
#include "RoleplayWorldPlotMirror.h"
#include "DB2Stores.h"
#include "DBCEnums.h"
#include "GameTime.h"
#include "HousingMgr.h"
#include "HousingPlayerHouseEntity.h"
#include "HousingPackets.h"
#include "Log.h"
#include "Neighborhood.h"
#include "NeighborhoodMgr.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RealmList.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Util.h"
#include "World.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <queue>
#include <unordered_set>

namespace
{
    namespace HomeGuard = RpsCollection::HomeGuard;
    namespace NativeDyes = RpsCollection::NativeDyes;

    // Normalize to a unit quaternion so cardinal angles round-trip through FLOAT columns exactly; degenerate input falls back to identity.
    void NormalizeDecorRotation(float& x, float& y, float& z, float& w)
    {
        float len = std::sqrt(x * x + y * y + z * z + w * w);
        if (!std::isfinite(len) || len < 1e-6f)
        {
            x = y = z = 0.0f;
            w = 1.0f;
            return;
        }
        float inv = 1.0f / len;
        x *= inv; y *= inv; z *= inv; w *= inv;
    }

    // Scale clamps shared by the place/move paths (sniffed scale range 0.45 - 1.62).
    constexpr float MIN_DECOR_SCALE = 0.01f;
    constexpr float MAX_DECOR_SCALE = 5.0f;

    void DeleteHousingScene(uint64 key, bool property, CharacterDatabaseTransaction const& trans, uint64 pendingDye = 0,
        bool skipStock = false)
    {
        for (CharacterDatabaseStatements index : { CHAR_DEL_CHARACTER_HOUSING_DECOR, CHAR_DEL_CHARACTER_HOUSING_ROOMS,
            CHAR_DEL_CHARACTER_HOUSING_FIXTURES, CHAR_DEL_CHARACTER_HOUSING_CATALOG, CHAR_DEL_CHARACTER_HOUSING })
        {
            // Property interiors never load exterior fixtures. Leave their rows
            // intact for the archive, including a cached owner's final save.
            if (property && index == CHAR_DEL_CHARACTER_HOUSING_FIXTURES)
                continue;
            if (skipStock && (index == CHAR_DEL_CHARACTER_HOUSING_DECOR || index == CHAR_DEL_CHARACTER_HOUSING_CATALOG))
                continue;
            if (pendingDye && index == CHAR_DEL_CHARACTER_HOUSING_DECOR)
            {
                // The in-flight payment owns this row until its result is known.
                if (property)
                    trans->PAppend("DELETE FROM rps_property_decor WHERE propertyId={} AND id<>{} AND CAST(sourceValue AS BINARY)<>'{}'",
                        key, pendingDye, RpsCollection::HomeScene::Source);
                else
                    trans->PAppend("DELETE FROM character_housing_decor WHERE ownerGuid={} AND id<>{}", key, pendingDye);
                continue;
            }
            if (property && index == CHAR_DEL_CHARACTER_HOUSING_DECOR)
            {
                // A player save queued before a placement can run after it. Match
                // the durable marker at execution time, even if Homes is now off.
                trans->PAppend("DELETE FROM rps_property_decor WHERE propertyId={} AND CAST(sourceValue AS BINARY)<>'{}'",
                    key, RpsCollection::HomeScene::Source);
                continue;
            }
            CharacterDatabasePreparedStatement* stmt = CharacterDatabase.GetPreparedStatement(property ? GetPropertyStatement(index) : index);
            stmt->setUInt64(0, key);
            trans->Append(stmt);
        }
    }

    // House type (HouseExteriorWmoData) of the component a hook hangs on, 0 if unknown.
    uint32 GetHookOwnerWmo(uint32 hookId)
    {
        ExteriorComponentHookEntry const* hook = sExteriorComponentHookStore.LookupEntry(hookId);
        if (!hook)
            return 0;
        ExteriorComponentEntry const* owner = sExteriorComponentStore.LookupEntry(hook->ExteriorComponentID);
        return owner ? owner->HouseExteriorWmoDataID : 0;
    }
}

// Global DB ID generators - initialized from MAX(id) at server startup
std::atomic<uint64> Housing::s_nextDecorDbId{1};
std::atomic<uint64> Housing::s_nextRoomDbId{1};

Housing::Housing(Player* owner, ObjectGuid ownerGuid /*= ObjectGuid::Empty*/)
    : _owner(owner)
    , _ownerGuid(ownerGuid.IsEmpty() ? owner->GetGUID() : ownerGuid)
    , _plotIndex(INVALID_PLOT_INDEX)
    , _level(1)
    , _favor(0)
    , _settingsFlags(HOUSE_SETTING_DEFAULT)
    , _editorMode(HOUSING_EDITOR_MODE_NONE)
{
}

void Housing::InitializeDbIdGenerators()
{
    bool const properties = RpsProperty::Enabled();
    {
        QueryResult result = properties
            ? CharacterDatabase.Query("SELECT CAST(GREATEST(COALESCE((SELECT MAX(id) FROM character_housing_decor), 0), "
                "COALESCE((SELECT MAX(id) FROM rps_property_decor WHERE id < 9223372036854775808), 0)) AS UNSIGNED)")
            : CharacterDatabase.Query("SELECT COALESCE(MAX(id), 0) FROM character_housing_decor");
        uint64 maxDecorId = result ? (*result)[0].GetUInt64() : 0;
        s_nextDecorDbId.store(maxDecorId + 1);
        TC_LOG_INFO("housing", "Housing::InitializeDbIdGenerators: Decor ID generator starting at {} (MAX in DB: {})",
            maxDecorId + 1, maxDecorId);
    }
    {
        QueryResult result = properties
            ? CharacterDatabase.Query("SELECT CAST(GREATEST(COALESCE((SELECT MAX(id) FROM character_housing_rooms), 0), "
                "COALESCE((SELECT MAX(id) FROM rps_property_rooms), 0)) AS UNSIGNED)")
            : CharacterDatabase.Query("SELECT COALESCE(MAX(id), 0) FROM character_housing_rooms");
        uint64 maxRoomId = result ? (*result)[0].GetUInt64() : 0;
        s_nextRoomDbId.store(maxRoomId + 1);
        TC_LOG_INFO("housing", "Housing::InitializeDbIdGenerators: Room ID generator starting at {} (MAX in DB: {})",
            maxRoomId + 1, maxRoomId);
    }
}

bool Housing::LoadFromDB(PreparedQueryResult housing, PreparedQueryResult decor,
    PreparedQueryResult rooms, PreparedQueryResult fixtures, PreparedQueryResult catalog)
{
    if (!housing || (_propertySnapshotAccount
        ? (!_propertyId || _owner || _ownerGuid.IsEmpty() || (IsCustomPropertyInterior() && !_propertyBoundsSet))
        : (_propertyId && !CanInitializeProperty())))
        return false;

    Field* fields = housing->Fetch();
    // fields[0] is the DB2 entry id, not a GUID counter: the house GUID is rebuilt from the Battle.net account id.
    uint32 bnetAccountId = _propertySnapshotAccount ? _propertySnapshotAccount : _owner->GetSession()->GetBattlenetAccountId();
    // Take the neighborhood's real GUID from the manager: arg1 is its NeighborhoodMapID and goes out to the client.
    _neighborhoodGuid.Clear();
    uint32 neighborhoodMapId = 0;
    if (_propertyId)
        neighborhoodMapId = _propertyProfileId;
    else if (Neighborhood const* neighborhood = sNeighborhoodMgr.GetNeighborhoodByCounter(fields[1].GetUInt64()))
    {
        _neighborhoodGuid = neighborhood->GetGuid();
        neighborhoodMapId = neighborhood->GetNeighborhoodMapID();
    }
    else
        TC_LOG_ERROR("housing", "Housing::LoadFromDB: house references neighborhood counter {} which is not loaded",
            fields[1].GetUInt64());
    _houseGuid = MakeHouseGuid(neighborhoodMapId, bnetAccountId);
    _plotIndex = fields[2].GetUInt8();
    _level = fields[3].GetUInt32();
    _favor = fields[4].GetUInt32();
    _settingsFlags = fields[5].GetUInt32();
    _exteriorLocked = fields[6].GetUInt8() != 0;
    _houseSize = fields[7].GetUInt8();
    _houseType = fields[8].GetUInt32();
    _createTime = fields[9].GetUInt32();

    _housePosX = fields[10].GetFloat();
    _housePosY = fields[11].GetFloat();
    _housePosZ = fields[12].GetFloat();
    _houseFacing = fields[13].GetFloat();
    _hasCustomPosition = (_housePosX != 0.0f || _housePosY != 0.0f || _housePosZ != 0.0f);
    _houseName = fields[14].GetString();
    _houseDescription = fields[15].GetString();

    // Load rooms first so decor can look up roomEntryId for GUID arg2
    if (rooms)
    {
        do
        {
            fields = rooms->Fetch();

            uint64 roomDbId = fields[0].GetUInt64();
            uint32 roomEntryId = fields[1].GetUInt32();

            // Fix up roomDbId=0 from old saves that used ObjectGuid::Empty (all rooms would share one GUID key).
            if (roomDbId == 0)
                roomDbId = GenerateRoomDbId();

            // arg2=roomEntryId matches the retail Housing GUID format
            ObjectGuid roomGuid = ObjectGuid::Create<HighGuid::Housing>(/*subType*/ 2, 0,
                IsCustomPropertyInterior() ? RpsProperty::Wmo::RoomId : roomEntryId, roomDbId);

            Room& room = _rooms[roomGuid];
            room.Guid = roomGuid;
            room.RoomEntryId = roomEntryId;
            room.SlotIndex = fields[2].GetUInt32();
            room.GridX = fields[3].GetInt32();
            room.GridY = fields[4].GetInt32();
            room.FloorIndex = fields[5].GetInt32();
            // Backward compat: old grid index (0-20, no Y and no floor stored) -> yards
            if (room.GridX >= 0 && room.GridX <= 20 && room.GridX == static_cast<int32>(room.SlotIndex) && room.SlotIndex > 0
                && room.GridY == 0 && room.FloorIndex == 0)
                room.GridX = static_cast<int32>(room.SlotIndex) * static_cast<int32>(HOUSING_ROOM_GRID_SPACING);
            // Backward compat: FloorIndex was once stored as a yard offset; convert legacy multiples of 12 to floor numbers
            if (room.FloorIndex >= 12 && (room.FloorIndex % 12) == 0)
                room.FloorIndex /= 12;
            room.Orientation = fields[6].GetUInt32();
            room.Mirrored = fields[7].GetBool();
            room.ThemeId = fields[8].GetUInt32();
            room.WallTextureId = fields[9].GetUInt32();
            room.FloorTextureId = fields[10].GetUInt32();
            room.CeilingTextureId = fields[11].GetUInt32();
            room.ColorOverride = fields[12].GetInt32();
            room.DoorTypeId = fields[13].GetUInt32();
            room.DoorSlot = fields[14].GetUInt8();
            room.CeilingTypeId = fields[15].GetUInt32();
            room.CeilingSlot = fields[16].GetUInt8();
            room.WallThemeId = fields[17].GetUInt32();
            room.FloorThemeId = fields[18].GetUInt32();
            room.CeilingThemeId = fields[19].GetUInt32();
            LoadDoorTypes(room, fields[20].GetString());
            LoadComponentStyles(room, fields[21].GetString());
            // Legacy rows have all three per-surface themes = 0: seed them from the single ThemeId.
            if (!room.WallThemeId && !room.FloorThemeId && !room.CeilingThemeId && room.ThemeId)
            {
                room.WallThemeId = room.ThemeId;
                room.FloorThemeId = room.ThemeId;
                room.CeilingThemeId = room.ThemeId;
            }

            // Advance global generator if needed (safety net)
            uint64 expected = s_nextRoomDbId.load();
            while (roomDbId >= expected && !s_nextRoomDbId.compare_exchange_weak(expected, roomDbId + 1))
                ;
        } while (rooms->NextRow());
    }

    // A property already has a separately validated layout. Never migrate it to the native starter layout.
    if (_propertyId)
    {
        if (!HasValidPropertyRooms())
            return false;
    }
    else
    {
        // Migrate the exterior geobox room entry to the entry hall entry (the geobox entry is exterior-plot only).
        // 12.1 starters legitimately hold BOTH base entries, so only a save that lacks an entry hall
        // is a pre-fixup one - and only its slot-0 room is converted.
        uint32 entryHallEntry = sHousingMgr.GetEntryHallRoomEntryId();
        uint32 extGeoboxEntry = sHousingMgr.GetBaseRoomEntryId();
        if (entryHallEntry != extGeoboxEntry)
        {
            bool hasEntryHall = false;
            for (auto const& [guid, room] : _rooms)
            {
                if (room.RoomEntryId == entryHallEntry)
                {
                    hasEntryHall = true;
                    break;
                }
            }

            if (!hasEntryHall)
                for (auto& [guid, room] : _rooms)
                {
                    if (room.RoomEntryId == extGeoboxEntry && room.SlotIndex == 0)
                    {
                        TC_LOG_INFO("housing", "Housing::LoadFromDB: Migrating interior base room {} -> {} "
                            "in slot {} for house {} (entry hall fixup)",
                            extGeoboxEntry, entryHallEntry, room.SlotIndex, _houseGuid.ToString());
                        room.RoomEntryId = entryHallEntry;
                        break;
                    }
                }
        }

        bool hasBaseRoom = false;
        for (auto const& [guid, room] : _rooms)
        {
            if (sHousingMgr.IsBaseRoom(room.RoomEntryId))
            {
                hasBaseRoom = true;
                break;
            }
        }

        if (!hasBaseRoom)
        {
            uint32 entryHallRoomEntry = sHousingMgr.GetEntryHallRoomEntryId();
            HousingResult baseResult = PlaceRoom(entryHallRoomEntry, /*slotIndex*/ 0, /*orientation*/ 0, /*mirrored*/ false);
            TC_LOG_INFO("housing", "Housing::LoadFromDB: Auto-placed entry hall room (entry {}) in slot 0 "
                "for house {} (migration fixup, result={})",
                entryHallRoomEntry, _houseGuid.ToString(), baseResult);
        }

        // Only add a default visual room when the house has no other room beyond the entry hall.
        uint32 correctVisualRoom = sHousingMgr.GetDefaultVisualRoomEntry();
        bool hasVisualRoom = false;
        ObjectGuid wrongRoomGuid;

        for (auto const& [guid, room] : _rooms)
        {
            // Only the entry hall is skipped: the default visual room is itself a base
            // floor plan in 12.1 (the base layout), so a base entry can satisfy the check.
            if (room.RoomEntryId == sHousingMgr.GetEntryHallRoomEntryId())
                continue;

            if (room.RoomEntryId == correctVisualRoom)
            {
                hasVisualRoom = true;
                break;
            }

            // If not the correct one and it's the only other room, replace it
            if (wrongRoomGuid.IsEmpty())
                wrongRoomGuid = guid;
            else
                hasVisualRoom = true; // Multiple visual rooms - don't mess with them
        }

        if (!hasVisualRoom && wrongRoomGuid.IsEmpty() && correctVisualRoom)
        {
            // Find the next free slot (slot 0 is base room)
            uint32 nextSlot = 1;
            for (auto const& [guid, room] : _rooms)
            {
                if (room.SlotIndex >= nextSlot)
                    nextSlot = room.SlotIndex + 1;
            }

            HousingResult placeResult = PlaceRoom(correctVisualRoom, nextSlot, /*orientation*/ 0, /*mirrored*/ false);
            TC_LOG_INFO("housing", "Housing::LoadFromDB: Auto-placed visual room entry {} in slot {} "
                "for house {} (migration fixup, result={})",
                correctVisualRoom, nextSlot, _houseGuid.ToString(), placeResult);
        }
    }

    // Load placed decor (after rooms so RoomGuid can use the room's actual GUID key)
    std::unordered_map<uint64, ObjectGuid> roomGuidByDbId;
    for (auto const& [rGuid, r] : _rooms)
        roomGuidByDbId[rGuid.GetCounter()] = rGuid;

    // The parent reference stores only its counter; the entry id lives in the parent's own GUID.
    std::vector<std::pair<ObjectGuid, uint64>> pendingParents;

    if (decor)
    {
        do
        {
            fields = decor->Fetch();

            uint64 decorDbId = fields[0].GetUInt64();
            uint32 decorEntryId = fields[1].GetUInt32();
            std::string sourceValue = fields[17].GetString();
            // Rebuild the same client GUID for the owner and guest snapshots.
            // The database and all HousingMgr lookups keep the native entry.
            uint32 const clientEntry = _propertyId && sourceValue == RpsCollection::HomeScene::Source
                ? RpsWorldDecor::Plot::HomeDecor(decorEntryId) : decorEntryId;
            ObjectGuid decorGuid = ObjectGuid::Create<HighGuid::Housing>(
                /*subType*/ 1,
                /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
                /*arg2*/ clientEntry,
                decorDbId);

            PlacedDecor& placed = _placedDecor[decorGuid];
            placed.Guid = decorGuid;
            placed.DecorEntryId = decorEntryId;
            placed.PosX = fields[2].GetFloat();
            placed.PosY = fields[3].GetFloat();
            placed.PosZ = fields[4].GetFloat();
            placed.RotationX = fields[5].GetFloat();
            placed.RotationY = fields[6].GetFloat();
            placed.RotationZ = fields[7].GetFloat();
            placed.RotationW = fields[8].GetFloat();
            placed.Scale = fields[9].GetFloat();
            if (placed.Scale < MIN_DECOR_SCALE)
                placed.Scale = 1.0f;
            placed.DyeSlots[0] = fields[10].GetUInt32();
            placed.DyeSlots[1] = fields[11].GetUInt32();
            placed.DyeSlots[2] = fields[12].GetUInt32();
            uint64 roomDbId = fields[13].GetUInt64();
            if (roomDbId)
            {
                // Use the room's actual GUID key from _rooms: room migration changes RoomEntryId but not the key's arg2.
                if (auto itr = roomGuidByDbId.find(roomDbId); itr != roomGuidByDbId.end())
                    placed.RoomGuid = itr->second;
            }
            if (_propertyId && (placed.RoomGuid.IsEmpty() || (IsCustomPropertyInterior() &&
                !IsInsidePropertyInterior(Position(placed.PosX, placed.PosY, placed.PosZ)))))
                return false;

            placed.Locked = fields[14].GetUInt8() != 0;
            placed.PlacementTime = static_cast<time_t>(fields[15].GetUInt64());
            placed.SourceType = fields[16].GetUInt8();
            placed.SourceValue = std::move(sourceValue);
            if (uint64 petCounter = fields[18].GetUInt64())
                placed.PetGuid = ObjectGuid::Create<HighGuid::BattlePet>(petCounter);
            placed.PetFlag = fields[19].GetUInt8();
            if (uint64 parentCounter = fields[20].GetUInt64())
                pendingParents.emplace_back(placed.Guid, parentCounter);

            uint64 expected = s_nextDecorDbId.load();
            while (decorDbId < PROPERTY_STORAGE_BASE && decorDbId >= expected && !s_nextDecorDbId.compare_exchange_weak(expected, decorDbId + 1))
                ;
        } while (decor->NextRow());
    }

    // Resolve stacked-decor parents now that every GUID is known.
    for (auto const& [childGuid, parentCounter] : pendingParents)
        if (auto itr = _placedDecor.find(childGuid); itr != _placedDecor.end())
            for (auto const& [candidateGuid, candidate] : _placedDecor)
                if (GetDecorDbId(candidateGuid) == parentCounter)
                {
                    itr->second.ParentDecorGuid = candidateGuid;
                    break;
                }

    // A missing or cyclic link would otherwise corrupt a stack on the next save, move or removal.
    if (_propertyId)
        for (auto const& [childGuid, parentCounter] : pendingParents)
        {
            PlacedDecor const& child = _placedDecor.at(childGuid);
            if (GetDecorDbId(child.ParentDecorGuid) != parentCounter ||
                HomeGuard::Managed(*this, childGuid) || HomeGuard::Managed(*this, child.ParentDecorGuid) ||
                !CanAttachPropertyDecor(childGuid, child.ParentDecorGuid, child.RoomGuid))
                return false;
        }

    // Load fixtures
    if (!_propertyId && fixtures)
    {
        do
        {
            fields = fixtures->Fetch();

            uint32 fixturePointId = fields[0].GetUInt32();
            Fixture& fixture = _fixtures[fixturePointId];
            fixture.FixturePointId = fixturePointId;
            fixture.OptionId = fields[1].GetUInt32();
        } while (fixtures->NextRow());

        // A fixture of one house type on a hook of another never spawns, yet it counted as the house's entrance.
        for (auto itr = _fixtures.begin(); itr != _fixtures.end();)
        {
            ExteriorComponentEntry const* comp = itr->second.OptionId ? sExteriorComponentStore.LookupEntry(itr->second.OptionId) : nullptr;
            uint32 const hookWmo = comp ? GetHookOwnerWmo(itr->first) : 0;
            if (comp && hookWmo && comp->HouseExteriorWmoDataID && comp->HouseExteriorWmoDataID != hookWmo)
            {
                TC_LOG_INFO("housing", "Housing::LoadFromDB: dropping fixture comp {} (wmo {}) on hook {} of wmo {}",
                    itr->second.OptionId, comp->HouseExteriorWmoDataID, itr->first, hookWmo);
                CharacterDatabasePreparedStatement* del = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
                del->setUInt64(0, GetStorageKey());
                del->setUInt32(1, itr->first);
                CharacterDatabase.Execute(del);
                itr = _fixtures.erase(itr);
            }
            else
                ++itr;
        }
    }

    // A Small-only item facade saved on a bigger house: the client shows no base/roof style when the roots do not match the size.
    if (!_propertyId && _houseType && _houseSize > HOUSING_FIXTURE_SIZE_SMALL && !sHousingMgr.IsHouseSizeAvailableForType(_houseType, _houseSize))
    {
        if (uint8 const size = sHousingMgr.GetLargestHouseSizeForType(_houseType, _houseSize - 1))
        {
            TC_LOG_INFO("housing", "Housing::LoadFromDB: house {} type {} has no size {}, shrinking to {}",
                _houseGuid.ToString(), _houseType, _houseSize, size);
            _houseSize = size;
            CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_HOUSE_SIZE);
            stmt->setUInt8(0, _houseSize);
            stmt->setUInt64(1, GetStorageKey());
            CharacterDatabase.Execute(stmt);
        }
    }
    if (!_propertyId && _houseSize >= HOUSING_FIXTURE_SIZE_SMALL)
        RemapFixturesForHouseSize(_houseSize);

    // Migration: houses created before fixture persistence may miss their starter roots (Base/Roof) or door.
    bool hasBaseRoot = false, hasRoofRoot = false, hasDoor = false;
    for (auto const& [pointId, fix] : _fixtures)
    {
        if (fix.OptionId == 0)
        {
            ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fix.FixturePointId);
            if (!comp)
                continue;
            if (_houseType != 0 && comp->HouseExteriorWmoDataID != static_cast<uint32>(_houseType))
                continue;
            if (comp->Type == HOUSING_FIXTURE_TYPE_BASE) hasBaseRoot = true;
            if (comp->Type == HOUSING_FIXTURE_TYPE_ROOF) hasRoofRoot = true;
        }
    }
    hasDoor = HasCurrentTypeDoor();

    if (!_propertyId && (!hasBaseRoot || !hasRoofRoot || !hasDoor) && _houseType != 0)
    {
        TC_LOG_INFO("housing", "Housing::LoadFromDB: Missing starter fixtures (base={}, roof={}, door={}) for house {} - populating (migration)",
            hasBaseRoot, hasRoofRoot, hasDoor, _houseGuid.ToString());
        PopulateStarterFixtures();
    }

    // Load catalog
    bool hasStoredDoor = false;
    _nativeStockLoaded = _propertySnapshotAccount || NativeDyes::Load({ bool(_propertyId), GetStorageKey() }, _nativeStock, catalog);
    if (catalog && (!_propertySnapshotAccount || IsCustomPropertyInterior()))
    {
        do
        {
            fields = catalog->Fetch();
            if (catalog->GetFieldCount() > 4 && !fields[4].IsNull())
            {
                if (!_propertySnapshotAccount && !NativeDyes::LoadRow(_nativeStock, fields))
                    _nativeStockLoaded = false;
                continue;
            }

            uint32 decorEntryId = fields[0].GetUInt32();
            if (IsCustomPropertyInterior() && IsStarterDoorDecor(decorEntryId) && fields[1].GetUInt32())
                hasStoredDoor = true;
            if (_propertySnapshotAccount)
                continue; // Only check whether the owner deliberately stored the door.
            CatalogEntry& entry = _catalog[decorEntryId];
            entry.DecorEntryId = decorEntryId;
            entry.Count = fields[1].GetUInt32();
            entry.SourceType = fields[2].GetUInt8();
            entry.SourceValue = fields[3].GetString();
            if (_propertyId && entry.SourceValue == RpsCollection::HomeScene::Source)
                return false; // Collection copies are never native catalog stock.
        } while (catalog->NextRow());
    }

    // On rollback there may be no free variants because every copy is
    // placed. Even after clearing all dyes, item and spell sources must
    // still survive returning two copies of the same model.
    _nativeDyeHistory = !_nativeStock.Empty();
    if (NativeDyes::Ready() && !NativeDyes::Enabled() && !_nativeDyeHistory)
    {
        std::unordered_map<uint32, uint8> sources;
        auto distinct = [&sources](auto const& copy)
        {
            if (copy.SourceType == DECOR_SOURCE_ITEM || copy.SourceType == DECOR_SOURCE_SPELL || !copy.SourceValue.empty())
                return true;
            auto [it, first] = sources.try_emplace(copy.DecorEntryId, copy.SourceType);
            return !first && it->second != copy.SourceType;
        };
        for (auto const& [entry, stock] : _catalog)
            if (distinct(stock))
            {
                _nativeDyeHistory = true;
                break;
            }
        for (auto const& [guid, decor] : _placedDecor)
            if (decor.SourceValue != RpsCollection::HomeScene::Source
                && (decor.DyeSlots != std::array<uint32, MAX_HOUSING_DYE_SLOTS>{} || distinct(decor)))
            {
                _nativeDyeHistory = true;
                break;
            }
    }
    if (TracksNativeDyes() && !ValidateNativeStock())
        _nativeStockLoaded = false;
    if (!_nativeStockLoaded)
        TC_LOG_ERROR("housing", "Housing::LoadFromDB: disabled inconsistent native catalog for house {}", _houseGuid.ToString());

    // Fixup: houses created before the catalog was populated start with the starter decor.
    if (NativeStockReady() && !_propertyId && _catalog.empty() && !_houseGuid.IsEmpty() && _owner
        && (!TracksNativeDyes() || _placedDecor.empty()))
    {
        // The house's neighborhood, not the loading character: another character of the account may be of the other faction.
        auto starterDecorWithQty = sHousingMgr.GetStarterDecorWithQuantities(GetNeighborhoodFaction() == NEIGHBORHOOD_FACTION_HORDE ? HORDE : ALLIANCE);
        if (!starterDecorWithQty.empty())
        {
            for (auto const& [decorId, qty] : starterDecorWithQty)
            {
                CatalogEntry& entry = _catalog[decorId];
                entry.DecorEntryId = decorId;
                entry.Count = qty;
                entry.SourceType = DECOR_SOURCE_DEFERRED; // starter copies retire the client's StartingQuantity credit (see purchase handler)
            }
            TC_LOG_INFO("housing", "Housing::LoadFromDB: Catalog was empty for house {} - auto-populated {} starter decor types for player {}",
                _houseGuid.ToString(), uint32(starterDecorWithQty.size()), _ownerGuid.ToString());

            // Persist the fixup so it only happens once
            if (_owner->GetSession())
            {
                CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
                for (auto const& [entryId, entry] : _catalog)
                {
                    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_CATALOG);
                    uint8 idx = 0;
                    stmt->setUInt64(idx++, GetStorageKey());
                    stmt->setUInt32(idx++, entry.DecorEntryId);
                    stmt->setUInt32(idx++, entry.Count);
                    stmt->setUInt8(idx++, entry.SourceType);
                    stmt->setString(idx++, entry.SourceValue);
                    trans->Append(stmt);
                }
                CharacterDatabase.CommitTransaction(trans);
            }
        }
    }

    // Starter decor is placed once on purchase - no top-up, or a cleared house would get the set back each login.

    RecalculateBudgets();

    if (IsCustomPropertyInterior() && !SeedPropertyDoors(hasStoredDoor))
        return false;

    // FHousingStorage_C is NOT populated at login - the client only expects it on edit mode / REQUEST_STORAGE.

    SyncUpdateFields();

    return true;
}

// Single place binding the CHAR_INS_CHARACTER_HOUSING_DECOR column list, shared by every insert site.
void Housing::BindDecorInsert(CharacterDatabasePreparedStatement* stmt, ObjectGuid decorGuid, PlacedDecor const& decor) const
{
    uint8 index = 0;
    stmt->setUInt64(index++, GetStorageKey());
    stmt->setUInt64(index++, GetDecorDbId(decorGuid));
    stmt->setUInt32(index++, decor.DecorEntryId);
    stmt->setFloat(index++, decor.PosX);
    stmt->setFloat(index++, decor.PosY);
    stmt->setFloat(index++, decor.PosZ);
    stmt->setFloat(index++, decor.RotationX);
    stmt->setFloat(index++, decor.RotationY);
    stmt->setFloat(index++, decor.RotationZ);
    stmt->setFloat(index++, decor.RotationW);
    stmt->setFloat(index++, decor.Scale);
    stmt->setUInt32(index++, decor.DyeSlots[0]);
    stmt->setUInt32(index++, decor.DyeSlots[1]);
    stmt->setUInt32(index++, decor.DyeSlots[2]);
    stmt->setUInt64(index++, !decor.RoomGuid.IsEmpty() && !Housing::IsExteriorDecorPlacement(decor.RoomGuid)
        ? decor.RoomGuid.GetCounter() : 0);
    stmt->setUInt8(index++, decor.Locked ? 1 : 0);
    stmt->setUInt64(index++, static_cast<uint64>(decor.PlacementTime));
    stmt->setUInt8(index++, decor.SourceType);
    stmt->setString(index++, decor.SourceValue);
    stmt->setUInt64(index++, decor.PetGuid.IsEmpty() ? 0 : decor.PetGuid.GetCounter());
    stmt->setUInt8(index++, decor.PetFlag);
    stmt->setUInt64(index++, decor.ParentDecorGuid.IsEmpty() ? 0 : GetDecorDbId(decor.ParentDecorGuid));
}

void Housing::SaveToDB(CharacterDatabaseTransaction trans)
{
    if (_propertySnapshotAccount || !NativeStockReady() || (!_propertyId && sHousingMgr.IsOwnerChanging(_ownerGuid)))
        return;

    ObjectGuid::LowType storageKey = GetStorageKey();

    // Keep native rooms and stock durable during collection edits. Take the
    // property lock before its child rows, in the same order as HomeWrite.
    if (_propertyId && RpsCollection::HomesEnabled())
        trans->PAppend("UPDATE rps_property SET propertyId=propertyId WHERE propertyId={}", storageKey);

    bool skipStock = false;
    uint64 const pendingDye = NativeDyes::TrackSave(*this, trans, &skipStock);
    if (skipStock)
        DeleteHousingScene(storageKey, _propertyId != 0, trans, 0, true);
    else if (pendingDye)
        DeleteHousingScene(storageKey, _propertyId != 0, trans, pendingDye);
    else
        DeleteHousingScene(storageKey, _propertyId != 0, trans);

    // Save main housing record
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING);
    stmt->setUInt64(0, storageKey);
    stmt->setUInt64(1, _houseGuid.GetCounter());
    stmt->setUInt64(2, _neighborhoodGuid.GetCounter());
    stmt->setUInt8(3, _plotIndex);
    stmt->setUInt32(4, _level);
    stmt->setUInt32(5, _favor);
    stmt->setUInt32(6, _settingsFlags);
    stmt->setUInt8(7, _exteriorLocked ? 1 : 0);
    stmt->setUInt8(8, _houseSize);
    stmt->setUInt32(9, _houseType);
    // A full property save replaces the row but must preserve the scene's creation time.
    uint8 field = 10;
    if (_propertyId)
        stmt->setUInt32(field++, _createTime);
    stmt->setFloat(field++, _housePosX);
    stmt->setFloat(field++, _housePosY);
    stmt->setFloat(field++, _housePosZ);
    stmt->setFloat(field++, _houseFacing);
    stmt->setString(field++, _houseName);
    stmt->setString(field, _houseDescription);
    trans->Append(stmt);

    // Save placed decor
    for (auto const& [guid, decor] : _placedDecor)
    {
        // Only the collection transaction may create, update or return this row.
        if (skipStock || HomeGuard::Managed(*this, guid))
            continue;
        if (pendingDye && GetDecorDbId(guid) == pendingDye)
            continue;
        stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_DECOR);
        BindDecorInsert(stmt, guid, decor);
        trans->Append(stmt);
    }

    // Save rooms
    for (auto const& [guid, room] : _rooms)
    {
        stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_ROOMS);
        uint8 index = 0;
        stmt->setUInt64(index++, storageKey);
        stmt->setUInt64(index++, guid.GetCounter());
        stmt->setUInt32(index++, room.RoomEntryId);
        stmt->setUInt32(index++, room.SlotIndex);
        stmt->setInt32(index++, room.GridX);
        stmt->setInt32(index++, room.GridY);
        stmt->setInt32(index++, room.FloorIndex);
        stmt->setUInt32(index++, room.Orientation);
        stmt->setBool(index++, room.Mirrored);
        stmt->setUInt32(index++, room.ThemeId);
        stmt->setUInt32(index++, room.WallTextureId);
        stmt->setUInt32(index++, room.FloorTextureId);
        stmt->setUInt32(index++, room.CeilingTextureId);
        stmt->setInt32(index++, room.ColorOverride);
        stmt->setUInt32(index++, room.DoorTypeId);
        stmt->setUInt8(index++, room.DoorSlot);
        stmt->setUInt32(index++, room.CeilingTypeId);
        stmt->setUInt8(index++, room.CeilingSlot);
        stmt->setUInt32(index++, room.WallThemeId);
        stmt->setUInt32(index++, room.FloorThemeId);
        stmt->setUInt32(index++, room.CeilingThemeId);
        stmt->setString(index++, SerializeDoorTypes(room));
        stmt->setString(index++, SerializeComponentStyles(room));
        trans->Append(stmt);
    }

    if (!_propertyId)
    {
        for (auto const& [pointId, fixture] : _fixtures)
        {
            stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
            uint8 index = 0;
            stmt->setUInt64(index++, storageKey);
            stmt->setUInt32(index++, fixture.FixturePointId);
            stmt->setUInt32(index++, fixture.OptionId);
            trans->Append(stmt);
        }
    }

    if (skipStock)
        return;

    // Only native stock belongs to the catalog. Collection offers are a
    // temporary Account view, never an additional copy of a stored item.
    for (auto const& [entryId, entry] : _catalog)
    {
        if (_propertyId && entry.SourceValue == RpsCollection::HomeScene::Source)
            continue;
        stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_CATALOG);
        uint8 index = 0;
        stmt->setUInt64(index++, storageKey);
        stmt->setUInt32(index++, entry.DecorEntryId);
        stmt->setUInt32(index++, entry.Count);
        stmt->setUInt8(index++, entry.SourceType);
        stmt->setString(index++, entry.SourceValue);
        trans->Append(stmt);
    }
    if (TracksNativeDyes())
        NativeDyes::Save(trans, { bool(_propertyId), storageKey }, _nativeStock);
}

void Housing::DeleteFromDB(ObjectGuid::LowType ownerGuid, CharacterDatabaseTransaction trans)
{
    DeleteHousingScene(ownerGuid, false, trans);
    if (NativeDyes::Ready())
        NativeDyes::Save(trans, { false, ownerGuid }, {});
}

void Housing::SetEditorMode(HousingEditorMode mode)
{
    _editorMode = mode;

    // The update field carries the editing context (decor=1, room=2, fixture=3), not HousingEditorMode.
    HouseEditingContext context = HOUSE_EDITING_CONTEXT_NONE;
    switch (mode)
    {
        case HOUSING_EDITOR_MODE_BASIC_DECOR:
        case HOUSING_EDITOR_MODE_EXPERT_DECOR:
        case HOUSING_EDITOR_MODE_CLEANUP:
            context = HOUSE_EDITING_CONTEXT_DECOR;
            break;
        case HOUSING_EDITOR_MODE_LAYOUT:
        case HOUSING_EDITOR_MODE_CUSTOMIZE:
            context = HOUSE_EDITING_CONTEXT_ROOM;
            break;
        case HOUSING_EDITOR_MODE_EXTERIOR_CUSTOMIZATION:
            context = HOUSE_EDITING_CONTEXT_FIXTURE;
            break;
        default:
            break;
    }

    if (_owner)
    {
        _owner->SetHousingEditorModeUpdateField(static_cast<uint8>(context));

        // The "Disable All the Things" auras belong to one editor each; leaving it (or the map) drops them.
        if (context != HOUSE_EDITING_CONTEXT_DECOR)
            _owner->RemoveAurasDueToSpell(SPELL_HOUSING_EDIT_MODE_AURA);
        if (context != HOUSE_EDITING_CONTEXT_ROOM)
        {
            // The removal itself restores root/gravity through the aura's effects; the flag
            // checks below only matter for an aura that is missing from the DB.
            _owner->RemoveAurasDueToSpell(SPELL_HOUSING_ROOM_EDIT_MODE_AURA);

            if (_owner->HasUnitState(UNIT_STATE_ROOT))
                _owner->SetControlled(false, UNIT_STATE_ROOT);
            if (_owner->IsGravityDisabled())
                _owner->SetDisableGravity(false);
        }
    }
}

HousingResult Housing::Create(ObjectGuid neighborhoodGuid, uint8 plotIndex)
{
    if (!NativeStockReady())
        return HOUSING_RESULT_DB_ERROR;
    if (_propertyId && (!neighborhoodGuid.IsEmpty() || plotIndex != 0 || !CanInitializeProperty()))
        return HOUSING_RESULT_INVALID_HOUSE;

    if (!_houseGuid.IsEmpty())
        return HOUSING_RESULT_INVALID_HOUSE;

    if (plotIndex >= MAX_NEIGHBORHOOD_PLOTS)
        return HOUSING_RESULT_PLOT_NOT_FOUND;

    _neighborhoodGuid = neighborhoodGuid;
    _plotIndex = plotIndex;
    _level = 1;
    _favor = 0;
    _settingsFlags = HOUSE_SETTING_DEFAULT;
    _editorMode = HOUSING_EDITOR_MODE_NONE;
    _exteriorLocked = false;
    _houseSize = HOUSING_FIXTURE_SIZE_SMALL;
    // Racial house style: Night Elf -> 55, Blood Elf -> 56, other Alliance -> 9, other Horde -> 87
    _houseType = HousingMgr::GetRacialWmoDataID(_owner->GetRace(), _owner->GetTeam());
    _createTime = static_cast<uint32>(GameTime::GetGameTime());
    _hasCustomPosition = false;
    _housePosX = _housePosY = _housePosZ = _houseFacing = 0.0f;

    // HouseGUID.Low must be the Battle.net account counter, not a player GUID counter, or client lookups break.
    uint32 bnetAccountId = _owner->GetSession() ? _owner->GetSession()->GetBattlenetAccountId() : 0;
    if (bnetAccountId == 0)
    {
        TC_LOG_ERROR("housing", "Housing::Create: BNetAccountId is 0 for player {} - falling back to player GUID counter",
            _ownerGuid.ToString());
        bnetAccountId = static_cast<uint32>(_ownerGuid.GetCounter());
    }
    if (_propertyId)
        _houseGuid = MakeHouseGuid(_propertyProfileId, bnetAccountId);
    else
    {
        Neighborhood const* neighborhood = sNeighborhoodMgr.GetNeighborhood(neighborhoodGuid);
        _houseGuid = MakeHouseGuid(neighborhood ? neighborhood->GetNeighborhoodMapID() : 0, bnetAccountId);
    }

    SyncUpdateFields();

    // Every new house starts with an entry hall room (the exterior geobox room is handled by SpawnRoomForPlot).
    HousingResult entryResult = PlaceRoom(sHousingMgr.GetEntryHallRoomEntryId(), /*slotIndex*/ 0, /*orientation*/ 0, /*mirrored*/ false);
    if (_propertyId)
    {
        if (entryResult != HOUSING_RESULT_SUCCESS)
            return entryResult;

        SeedPropertyCatalog();
        if (IsCustomPropertyInterior())
            return SeedPropertyDoors(false) ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_INVALID_DECOR_ITEM;
    }

    // Also place a default visual room so the interior renders walls/floor/ceiling.
    uint32 visualRoom = sHousingMgr.GetDefaultVisualRoomEntry();
    if (visualRoom)
    {
        // Dock the starter room onto the entry hall's +X door: the two opposing door offsets
        // give the exact center spacing (the old square-room pair worked out to 3 - (-12) = 15).
        int32 gridX = 15;
        int32 gridY = 0;
        {
            for (RoomDoor const& door : GetRoomDoors(sHousingMgr.GetEntryHallRoomEntryId(), 0.0f, 0.0f, 0))
                if (door.DirX > 0)
                {
                    gridY = int32(std::round(door.Y));
                    for (RoomDoor const& visualDoor : GetRoomDoors(visualRoom, 0.0f, 0.0f, 0))
                        if (visualDoor.DirX < 0)
                        {
                            gridX = int32(std::round(door.Local.GetPositionX() - visualDoor.Local.GetPositionX()));
                            break;
                        }
                    break;
                }
        }

        HousingResult visualResult = PlaceRoom(visualRoom, /*slotIndex*/ 1, /*orientation*/ 0, /*mirrored*/ false, nullptr, gridX, gridY);
        if (_propertyId && visualResult != HOUSING_RESULT_SUCCESS)
            return visualResult;
        if (visualResult == HOUSING_RESULT_SUCCESS)
        {
            TC_LOG_DEBUG("housing", "Housing::Create: Auto-placed visual room entry {} in slot 1 at grid ({}, {}) for player {}",
                visualRoom, gridX, gridY, _owner->GetName());
        }
        else
        {
            TC_LOG_ERROR("housing", "Housing::Create: PlaceRoom FAILED for visual room entry {} - result={} - "
                "interior will be empty for player {}",
                visualRoom, visualResult, _owner->GetName());
        }
    }
    else
    {
        if (_propertyId)
            return HOUSING_RESULT_ROOM_NOT_FOUND;
        TC_LOG_ERROR("housing", "Housing::Create: No visual room entry found - interior will be empty for player {}",
            _owner->GetName());
    }

    // A standalone interior has no facade. Its first write is the complete purchase transaction.
    if (!_propertyId)
        PopulateStarterFixtures();

    return HOUSING_RESULT_SUCCESS;
}

ObjectGuid Housing::GetPlotGuid() const
{
    if (_propertyId)
        return ObjectGuid::Empty;

    // Deterministic PlotGUID: subType=2 encodes neighborhood + plot index
    return ObjectGuid::Create<HighGuid::Housing>(
        /*subType*/ 2,
        /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
        /*arg2*/ _plotIndex,
        _neighborhoodGuid.GetCounter());
}

namespace
{
    struct PlotPayment
    {
        ObjectGuid Payer;
        ObjectGuid NeighborhoodGuid;
        uint8 OldPlot, NewPlot;
        std::function<void(Player*, bool)> Done;
        bool Settled = false;
        std::chrono::steady_clock::time_point CheckAt = std::chrono::steady_clock::time_point::max();
    };

    // WORLD only. A second character on the account can load the same house.
    std::unordered_map<ObjectGuid, PlotPayment> PlotPayments;
    AsyncCallbackProcessor<TransactionCallback> PlotWrites;
    QueryCallbackProcessor PlotChecks;

    void FinishPlotWrite(ObjectGuid owner, bool committed)
    {
        auto payment = PlotPayments.extract(owner);
        if (payment.empty())
            return;

        Player* player = ObjectAccessor::FindConnectedPlayer(payment.mapped().Payer);
        if (player && player->IsPayingForPlot(owner))
            player->FinishPlotPayment(committed);
        else
            player = nullptr; // A new session loads the committed wallet from the database.
        payment.mapped().Done(player, committed);
    }
}

bool Housing::PaymentPending(ObjectGuid owner)
{
    return sHousingMgr.IsOwnerChanging(owner) || PlotPayments.contains(owner) || std::any_of(PlotPayments.begin(), PlotPayments.end(),
        [owner](auto const& entry) { return entry.second.Payer == owner; });
}

void Housing::CommitPayment(CharacterDatabaseTransaction const& trans, ObjectGuid owner, ObjectGuid payer,
    ObjectGuid neighborhood, uint8 oldPlot, uint8 newPlot, std::function<void(Player*, bool)> done)
{
    ASSERT(!PaymentPending(owner) && !PaymentPending(payer));
    PlotPayments.emplace(owner, PlotPayment{ payer, neighborhood, oldPlot, newPlot, std::move(done) });
    trans->RequireSession();
    PlotWrites.AddCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete([owner](bool acknowledged)
    {
        if (acknowledged)
            FinishPlotWrite(owner, true);
        else
            PlotPayments.at(owner).CheckAt = std::chrono::steady_clock::now();
    });
}

void Housing::UpdatePayments()
{
    sHousingMgr.UpdateOwnerChanges();
    PlotWrites.ProcessReadyCallbacks();
    PlotChecks.ProcessReadyCallbacks();
    auto const now = std::chrono::steady_clock::now();
    for (auto& [owner, payment] : PlotPayments)
    {
        if (payment.CheckAt > now)
            continue;

        payment.CheckAt = std::chrono::steady_clock::time_point::max();
        if (!payment.Settled)
        {
            // The original transaction holds the payer row through COMMIT.
            // MariaDB ignores FOR UPDATE in autocommit. Wait on a DB worker
            // in a separate transaction before interpreting an absent scene.
            auto barrier = CharacterDatabase.BeginTransaction();
            barrier->RequireSession();
            barrier->PAppend("DO (SELECT guid FROM characters WHERE guid={} FOR UPDATE)", payment.Payer.GetCounter());
            PlotWrites.AddCallback(CharacterDatabase.AsyncCommitTransaction(barrier)).AfterComplete([owner](bool settled)
            {
                PlotPayment& pending = PlotPayments.at(owner);
                pending.Settled = settled;
                pending.CheckAt = std::chrono::steady_clock::now() + (settled ? std::chrono::seconds(0) : std::chrono::seconds(3));
            });
            continue;
        }

        // A move keeps the same scene GUID. Both the scene and roster must
        // agree on the old or the new plot before we can release the wallet.
        std::string sql = Trinity::StringFormat(
            "SELECT COALESCE((SELECT IF(neighborhoodGuid={},plotIndex,256) FROM character_housing WHERE guid={}),255),"
            "COALESCE((SELECT plotIndex FROM neighborhood_members WHERE neighborhoodGuid={} AND playerGuid={}),255)",
            payment.NeighborhoodGuid.GetCounter(), owner.GetCounter(), payment.NeighborhoodGuid.GetCounter(), owner.GetCounter());
        PlotChecks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([owner](QueryResult result)
        {
            PlotPayment& pending = PlotPayments.at(owner);
            if (result)
            {
                Field const* row = result->Fetch();
                uint64 const plot = row[0].GetUInt64();
                if (plot == row[1].GetUInt64() && (plot == pending.NewPlot || plot == pending.OldPlot))
                    return FinishPlotWrite(owner, plot == pending.NewPlot);
            }
            pending.CheckAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        }));
    }
}

void Housing::Delete(bool alreadyDeleted)
{
    // Plot deletion may never orphan a property. Its lifecycle belongs to the property registry.
    if (_propertyId || (!alreadyDeleted && NativeMutationBlocked()))
        return;

    if (!alreadyDeleted)
    {
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        DeleteFromDB(_ownerGuid.GetCounter(), trans);
        CharacterDatabase.CommitTransaction(trans);
    }

    // The payment callback already released the claim. A second queued write
    // could run after a new purchase on the same plot.
    if (!alreadyDeleted && !_neighborhoodGuid.IsEmpty())
    {
        if (Neighborhood* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
            neighborhood->ReleasePlot(_ownerGuid);
    }

    // Remove this house's decor storage entries from the account UpdateField: the placed
    // instances by their real GUIDs, and the unplaced catalog stock by the synthetic GUIDs
    // PopulateOwnStorageEntries emitted (both must go, or the client keeps ghost copies).
    if (_storagePopulated && _owner->GetSession())
    {
        Battlenet::Account& account = _owner->GetSession()->GetBattlenetAccount();
        for (auto const& [decorGuid, decor] : _placedDecor)
            account.RemoveHousingDecorStorageEntry(decorGuid);

        std::unordered_map<uint32, uint32> placedCountByEntry;
        for (auto const& [decorGuid, decor] : _placedDecor)
            ++placedCountByEntry[decor.DecorEntryId];

        uint64 const catalogGuidBase = GetCatalogGuidBase();
        for (auto const& [entryId, entry] : _catalog)
        {
            if (TracksNativeDyes())
            {
                for (uint32 slot : _nativeStock.Free(entryId, entry.Count, NativePlacedSlots(entryId)))
                    account.RemoveHousingDecorStorageEntry(NativeGuid(entryId, slot));
                continue;
            }
            uint32 const placedOfType = placedCountByEntry.count(entryId) ? placedCountByEntry[entryId] : 0;
            for (uint32 i = 0; i < entry.Count + placedOfType; ++i)
            {
                ObjectGuid catalogDecorGuid = ObjectGuid::Create<HighGuid::Housing>(
                    /*subType*/ 1,
                    /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
                    /*arg2*/ entryId,
                    catalogGuidBase + uint64(entryId) * STORAGE_GUID_ENTRY_SCALE + i);
                if (!_placedDecor.contains(catalogDecorGuid))
                    account.RemoveHousingDecorStorageEntry(catalogDecorGuid);
            }
        }
    }

    _houseGuid.Clear();
    _neighborhoodGuid.Clear();
    _plotIndex = INVALID_PLOT_INDEX;
    _level = 1;
    _favor = 0;
    _settingsFlags = HOUSE_SETTING_DEFAULT;
    _editorMode = HOUSING_EDITOR_MODE_NONE;
    _exteriorLocked = false;
    _houseSize = HOUSING_FIXTURE_SIZE_SMALL;
    _houseType = 0;
    _hasCustomPosition = false;
    _housePosX = _housePosY = _housePosZ = _houseFacing = 0.0f;
    _placedDecor.clear();
    _rooms.clear();
    _fixtures.clear();
    _catalog.clear();
    _nativeStock = {};
    _nativeStockLoaded = true;
    _nativeDyeHistory = false;
}

ObjectGuid Housing::GenerateDecorGuid(uint32 decorEntryId)
{
    return ObjectGuid::Create<HighGuid::Housing>(
        /*subType*/ 1, /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
        /*arg2*/ decorEntryId, GenerateDecorDbId());
}

ObjectGuid Housing::StartPlacingNewDecor(uint32 catalogEntryId, HousingResult& result)
{
    if (!NativeStockReady() || TracksNativeDyes())
    {
        ObjectGuid const guid = MintStorageDecorInstance(catalogEntryId, result);
        if (!guid.IsEmpty())
            _pendingPlacements[guid] = catalogEntryId;
        return guid;
    }

    if (_houseGuid.IsEmpty())
    {
        result = HOUSING_RESULT_HOUSE_NOT_FOUND;
        return ObjectGuid::Empty;
    }

    // Validate entry exists in catalog
    auto catalogItr = _catalog.find(catalogEntryId);
    if (catalogItr == _catalog.end() || catalogItr->second.Count == 0)
    {
        result = HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
        return ObjectGuid::Empty;
    }

    // Must use subType=1 (decor GUID format) - subType=0 returns ObjectGuid::Empty!
    uint64 newDbId = GenerateDecorDbId();
    ObjectGuid decorGuid = ObjectGuid::Create<HighGuid::Housing>(
        /*subType*/ 1, /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
        /*arg2*/ catalogEntryId, newDbId);

    _pendingPlacements[decorGuid] = catalogEntryId;

    result = HOUSING_RESULT_SUCCESS;
    return decorGuid;
}

uint32 Housing::GetPendingPlacementEntryId(ObjectGuid decorGuid) const
{
    auto itr = _pendingPlacements.find(decorGuid);
    return itr != _pendingPlacements.end() ? itr->second : 0;
}

void Housing::CancelPendingPlacement(ObjectGuid decorGuid)
{
    _pendingPlacements.erase(decorGuid);
}

// HouseDecor.db2 InitialScale: the size the client previews a decor item at before the player resizes it.
static float GetDecorInitialScale(uint32 decorEntryId)
{
    HouseDecorData const* decorData = sHousingMgr.GetHouseDecorData(decorEntryId);
    return decorData && decorData->InitialScale >= 0.01f ? decorData->InitialScale : 1.0f;
}

static HousingResult ValidateDecorPosition(Housing const& house, uint32 entry, ObjectGuid room, float x, float y, float z)
{
    Position const target(x, y, z);
    if (house.IsCustomPropertyInterior())
    {
        // The extracted island can extend past the generic 1024-yard guard.
        // Only use a point as its own anchor after validating its room and world bounds.
        if (HousingResult result = house.CheckInteriorDecorBounds(room, x, y, z); result != HOUSING_RESULT_SUCCESS)
            return result;
        return sHousingMgr.ValidateDecorPlacement(entry, target, target, house.GetLevel());
    }

    HousingResult result = sHousingMgr.ValidateDecorPlacement(entry, target, house.GetDecorPlacementAnchor(room), house.GetLevel());
    return result == HOUSING_RESULT_SUCCESS ? house.CheckInteriorDecorBounds(room, x, y, z) : result;
}

HousingResult Housing::PlaceDecorWithGuid(ObjectGuid decorGuid, uint32 decorEntryId, float x, float y, float z,
    float rotX, float rotY, float rotZ, float rotW, ObjectGuid roomGuid, float scale,
    ObjectGuid parentDecorGuid /*= ObjectGuid::Empty*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    if (NativeMutationBlocked())
        return HOUSING_RESULT_TOO_MANY_REQUESTS;
    if (HomeGuard::Pending(*this) || HomeGuard::Managed(*this, decorGuid) || HomeGuard::Managed(*this, parentDecorGuid)
        || (_propertyId && RpsCollection::HousingCatalogEnabled() && RpsCollection::Catalog::IsOffer(decorGuid)))
        return HOUSING_RESULT_INVALID_INTERACTION;

    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !std::isfinite(rotX) || !std::isfinite(rotY) || !std::isfinite(rotZ) || !std::isfinite(rotW))
        return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

    if (HousingResult result = ValidateDecorPosition(*this, decorEntryId, roomGuid, x, y, z); result != HOUSING_RESULT_SUCCESS)
        return result;

    // The client always sends a non-Empty RoomGuid; exterior placements use the plot's base room identity,
    // routed to the exterior budget with the RoomGuid preserved as-sent.
    bool const isExterior = IsExteriorDecorPlacement(roomGuid);

    // Enforce the outdoor "two lights cannot overlap" rule before charging.
    if (HousingResult overlap = CheckLightOverlap(decorEntryId, x, y, z, isExterior);
        overlap != HOUSING_RESULT_SUCCESS)
        return overlap;

    uint32 weightCost = sHousingMgr.GetDecorWeightCost(decorEntryId);
    if (isExterior)
    {
        if (_exteriorDecorWeightUsed + weightCost > GetMaxExteriorDecorBudget())
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }
    else
    {
        if (_interiorDecorWeightUsed + weightCost > GetMaxInteriorDecorBudget())
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }

    if (!isExterior)
    {
        auto roomItr = _rooms.find(roomGuid);
        if (roomItr == _rooms.end())
            return HOUSING_RESULT_ROOM_NOT_FOUND;

        uint32 roomDecorCount = 0;
        for (auto const& [guid, decor] : _placedDecor)
        {
            if (decor.RoomGuid == roomGuid)
                ++roomDecorCount;
        }
        if (roomDecorCount >= MAX_HOUSING_DECOR_PER_ROOM)
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }

    auto catalogItr = _catalog.find(decorEntryId);
    if (catalogItr == _catalog.end() || catalogItr->second.Count == 0)
        return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;

    // Only one exterior door decor may be placed per house.
    if (IsStarterDoorDecor(decorEntryId))
        for (auto const& [placedGuid, placed] : _placedDecor)
            if (IsStarterDoorDecor(placed.DecorEntryId))
                return HOUSING_RESULT_INVALID_DECOR_ITEM;

    // Client-supplied GUID (no matching pending placement): refuse an occupied GUID and advance the generator past it.
    if (_placedDecor.contains(decorGuid))
        return HOUSING_RESULT_INVALID_DECOR_ITEM;

    if (_propertyId && ((!TracksNativeDyes() && !OwnsPropertyDecorGuid(decorGuid, decorEntryId))
        || !CanAttachPropertyDecor(decorGuid, parentDecorGuid, roomGuid)))
        return HOUSING_RESULT_INVALID_DECOR_ITEM;

    uint64 const clientDbId = GetDecorDbId(decorGuid);
    NativeDyes::Copy copy;
    if (HousingResult result = TakeNativeCopy(decorGuid, catalogItr->second, copy); result != HOUSING_RESULT_SUCCESS)
        return result;

    uint64 expectedDbId = s_nextDecorDbId.load();
    while (clientDbId < PROPERTY_STORAGE_BASE && clientDbId >= expectedDbId && !s_nextDecorDbId.compare_exchange_weak(expectedDbId, clientDbId + 1))
        ;

    _pendingPlacements.erase(decorGuid);

    NormalizeDecorRotation(rotX, rotY, rotZ, rotW);

    PlacedDecor& decor = _placedDecor[decorGuid];
    decor.Guid = decorGuid;
    decor.DecorEntryId = decorEntryId;
    decor.PosX = x;
    decor.PosY = y;
    decor.PosZ = z;
    decor.RotationX = rotX;
    decor.RotationY = rotY;
    decor.RotationZ = rotZ;
    decor.RotationW = rotW;
    // Place at the scale the client sent; dropping it would spawn resized decor bigger than the preview.
    decor.Scale = std::isfinite(scale) && scale >= MIN_DECOR_SCALE ? std::min(scale, MAX_DECOR_SCALE) : GetDecorInitialScale(decorEntryId);
    decor.DyeSlots = copy.Dyes;
    decor.RoomGuid = roomGuid;
    decor.ParentDecorGuid = parentDecorGuid;
    // A stack never crosses rooms: the child belongs to the parent's room regardless of the packet.
    if (!parentDecorGuid.IsEmpty())
        if (auto parentItr = _placedDecor.find(parentDecorGuid); parentItr != _placedDecor.end())
            decor.RoomGuid = parentItr->second.RoomGuid;
    decor.PlacementTime = GameTime::GetGameTime();
    decor.SourceType = copy.SourceType;
    decor.SourceValue = std::move(copy.SourceValue);

    catalogItr->second.Count--;
    if (catalogItr->second.Count == 0)
        _catalog.erase(catalogItr);

    // Charge the same budget the check validated.
    if (isExterior)
        _exteriorDecorWeightUsed += weightCost;
    else
        _interiorDecorWeightUsed += weightCost;

    PersistNativePlacement(decor, true);
    if (_nativeDraft)
        return HOUSING_RESULT_SUCCESS;

    // CriteriaType::PlaceDecor (270); miscValue1 = HouseDecor entry so decor-scoped conditions can discriminate.
    if (!_propertyId)
    {
        _owner->UpdateCriteria(CriteriaType::PlaceDecor, decorEntryId);
        sScriptMgr->OnPlayerHousingDecorAdd(_owner, decorEntryId);
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::PlaceDecor(uint32 decorEntryId, float x, float y, float z,
    float rotX, float rotY, float rotZ, float rotW, ObjectGuid roomGuid)
{
    if (NativeMutationBlocked() || HomeGuard::Pending(*this))
        return HOUSING_RESULT_TOO_MANY_REQUESTS;

    if (IsCustomPropertyInterior() && IsStarterDoorDecor(decorEntryId))
        for (auto const& [guid, placed] : _placedDecor)
            if (IsStarterDoorDecor(placed.DecorEntryId))
                return HOUSING_RESULT_INVALID_DECOR_ITEM;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !std::isfinite(rotX) || !std::isfinite(rotY) || !std::isfinite(rotZ) || !std::isfinite(rotW))
        return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

    if (HousingResult result = ValidateDecorPosition(*this, decorEntryId, roomGuid, x, y, z); result != HOUSING_RESULT_SUCCESS)
        return result;

    uint32 weightCost = sHousingMgr.GetDecorWeightCost(decorEntryId);
    bool const isExterior = IsExteriorDecorPlacement(roomGuid);

    // Enforce the outdoor "two lights cannot overlap" rule before charging.
    if (HousingResult overlap = CheckLightOverlap(decorEntryId, x, y, z, isExterior);
        overlap != HOUSING_RESULT_SUCCESS)
        return overlap;

    if (isExterior)
    {
        if (_exteriorDecorWeightUsed + weightCost > GetMaxExteriorDecorBudget())
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }
    else
    {
        if (_interiorDecorWeightUsed + weightCost > GetMaxInteriorDecorBudget())
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }

    if (!isExterior)
    {
        auto roomItr = _rooms.find(roomGuid);
        if (roomItr == _rooms.end())
            return HOUSING_RESULT_ROOM_NOT_FOUND;

        uint32 roomDecorCount = 0;
        for (auto const& [guid, decor] : _placedDecor)
        {
            if (decor.RoomGuid == roomGuid)
                ++roomDecorCount;
        }
        if (roomDecorCount >= MAX_HOUSING_DECOR_PER_ROOM)
            return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;
    }

    auto catalogItr = _catalog.find(decorEntryId);
    if (catalogItr == _catalog.end() || catalogItr->second.Count == 0)
        return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;

    ObjectGuid decorGuid;
    if (TracksNativeDyes())
    {
        HousingResult result;
        decorGuid = MintStorageDecorInstance(decorEntryId, result);
        if (result != HOUSING_RESULT_SUCCESS)
            return result;
    }
    else
        decorGuid = GenerateDecorGuid(decorEntryId);
    NativeDyes::Copy copy;
    if (HousingResult result = TakeNativeCopy(decorGuid, catalogItr->second, copy); result != HOUSING_RESULT_SUCCESS)
        return result;

    NormalizeDecorRotation(rotX, rotY, rotZ, rotW);

    PlacedDecor& decor = _placedDecor[decorGuid];
    decor.Guid = decorGuid;
    decor.DecorEntryId = decorEntryId;
    decor.PosX = x;
    decor.PosY = y;
    decor.PosZ = z;
    decor.RotationX = rotX;
    decor.RotationY = rotY;
    decor.RotationZ = rotZ;
    decor.RotationW = rotW;
    decor.Scale = GetDecorInitialScale(decorEntryId);
    decor.DyeSlots = copy.Dyes;
    decor.RoomGuid = roomGuid;
    decor.PlacementTime = GameTime::GetGameTime();
    decor.SourceType = copy.SourceType;
    decor.SourceValue = std::move(copy.SourceValue);

    catalogItr->second.Count--;
    if (catalogItr->second.Count == 0)
        _catalog.erase(catalogItr);

    // Charge the same budget the check validated.
    if (isExterior)
        _exteriorDecorWeightUsed += weightCost;
    else
        _interiorDecorWeightUsed += weightCost;

    PersistNativePlacement(decor, _storagePopulated);
    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

void Housing::PersistNativePlacement(PlacedDecor const& decor, bool updateAccount)
{
    uint32 const decorEntryId = decor.DecorEntryId;
    ObjectGuid const decorGuid = decor.Guid;
    NativeBatch batch(*this);
    CharacterDatabaseTransaction trans = _nativeBatch;
    if (!trans && _propertyId)
        trans = CharacterDatabase.BeginTransaction();
    {
        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_DECOR);
        BindDecorInsert(stmt, decorGuid, decor);
        CharacterDatabase.ExecuteOrAppend(trans, stmt);
    }

    {
        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_CATALOG_COUNT);
        auto catItr = _catalog.find(decorEntryId);
        stmt->setUInt32(0, catItr != _catalog.end() ? catItr->second.Count : 0);
        stmt->setUInt64(1, GetStorageKey());
        stmt->setUInt32(2, decorEntryId);
        CharacterDatabase.ExecuteOrAppend(trans, stmt);
        if (_nativeDraft)
            RpsWorldDecor::Links::Guard(trans);
    }
    if (_nativeBatch)
        _nativeEntries.insert(decorEntryId);
    else if (trans)
        CharacterDatabase.CommitTransaction(trans);

    if (!_nativeDraft && updateAccount && _owner->GetSession())
    {
        bool const isExterior = IsExteriorDecorPlacement(decor.RoomGuid);
        _owner->GetSession()->GetBattlenetAccount().SetHousingDecorStorageEntry(decorGuid, _houseGuid, decor.SourceType, decor.SourceValue,
            isExterior ? std::optional<uint8>(HOUSING_DECOR_PLACED_PLOT) : std::nullopt);
        if (TracksNativeDyes())
            _owner->GetSession()->GetBattlenetAccount().SetHousingDecorDyeSlots(decorGuid, decor.DyeSlots);
    }
}

namespace
{
    // Hamilton product out * in that order: applying (a then b) in world frame is b * a.
    QuaternionData QuatMultiply(QuaternionData const& a, QuaternionData const& b)
    {
        return QuaternionData(
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z);
    }

    void RotateByQuat(float& x, float& y, float& z, QuaternionData const& q)
    {
        float const tx = 2.0f * (q.y * z - q.z * y);
        float const ty = 2.0f * (q.z * x - q.x * z);
        float const tz = 2.0f * (q.x * y - q.y * x);
        x += q.w * tx + (q.y * tz - q.z * ty);
        y += q.w * ty + (q.z * tx - q.x * tz);
        z += q.w * tz + (q.x * ty - q.y * tx);
    }
}

// Reject the entire move before changing the first item if it would carry a child through a WMO boundary.
bool Housing::IsPropertyStackInBounds(ObjectGuid guid, Position const& oldPos, Position const& newPos, QuaternionData const& rotation) const
{
    if (!IsCustomPropertyInterior())
        return true;

    struct Level
    {
        ObjectGuid Guid;
        Position Old;
        Position New;
    };
    std::vector<Level> pending = { { guid, oldPos, newPos } };
    std::size_t visited = 0;
    while (!pending.empty())
    {
        if (++visited > _placedDecor.size())
            return false;

        Level const level = pending.back();
        pending.pop_back();
        for (auto const& [childGuid, child] : _placedDecor)
        {
            if (child.ParentDecorGuid != level.Guid)
                continue;

            float dx = child.PosX - level.Old.GetPositionX();
            float dy = child.PosY - level.Old.GetPositionY();
            float dz = child.PosZ - level.Old.GetPositionZ();
            RotateByQuat(dx, dy, dz, rotation);
            Position const target(level.New.GetPositionX() + dx, level.New.GetPositionY() + dy, level.New.GetPositionZ() + dz);
            if (!IsInsidePropertyInterior(target))
                return false;
            pending.push_back({ childGuid, Position(child.PosX, child.PosY, child.PosZ), target });
        }
    }
    return true;
}

HousingResult Housing::MoveDecor(ObjectGuid decorGuid, float x, float y, float z,
    float rotX, float rotY, float rotZ, float rotW, float scale /*= 1.0f*/,
    ObjectGuid parentDecorGuid /*= ObjectGuid::Empty*/,
    std::vector<ObjectGuid>* movedChildren /*= nullptr*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !std::isfinite(rotX) || !std::isfinite(rotY) || !std::isfinite(rotZ) || !std::isfinite(rotW))
        return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

    // Clamp scale to a reasonable range (sniffs show values like 0.45 to 1.62)
    if (!std::isfinite(scale) || scale < MIN_DECOR_SCALE)
        scale = 1.0f;
    if (scale > MAX_DECOR_SCALE)
        scale = MAX_DECOR_SCALE;

    auto itr = _placedDecor.find(decorGuid);
    if (itr == _placedDecor.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND;

    if (NativeMutationBlocked() || HomeGuard::BlocksStack(*this, decorGuid) || HomeGuard::Managed(*this, parentDecorGuid))
        return HOUSING_RESULT_INVALID_INTERACTION;

    // Validate the move target like a placement so an item cannot be flung to arbitrary coordinates.
    if (HousingResult result = ValidateDecorPosition(*this, itr->second.DecorEntryId, itr->second.RoomGuid, x, y, z); result != HOUSING_RESULT_SUCCESS)
        return result;

    // excludeGuid skips the decor being moved so an in-place nudge never collides with itself.
    if (HousingResult overlap = CheckLightOverlap(itr->second.DecorEntryId, x, y, z,
            IsExteriorDecorPlacement(itr->second.RoomGuid), decorGuid);
        overlap != HOUSING_RESULT_SUCCESS)
        return overlap;

    NormalizeDecorRotation(rotX, rotY, rotZ, rotW);

    PlacedDecor& decor = itr->second;

    // A stacked move carries the children: the rigid transform the parent underwent (delta rotation
    // about its old position plus the translation) is applied to every item standing on it.
    Position const oldPos(decor.PosX, decor.PosY, decor.PosZ);
    QuaternionData const oldRot(decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW);
    QuaternionData const newRot(rotX, rotY, rotZ, rotW);
    QuaternionData const invOldRot(-oldRot.x, -oldRot.y, -oldRot.z, oldRot.w);
    QuaternionData const stackRotation = QuatMultiply(newRot, invOldRot);

    if (_propertyId && (!CanAttachPropertyDecor(decorGuid, parentDecorGuid, decor.RoomGuid)
        || !IsPropertyStackInBounds(decorGuid, oldPos, Position(x, y, z), stackRotation)))
        return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

    // The client's AttachParentGuid is the full truth: empty means the drop broke the stack link.
    bool const parentChanged = parentDecorGuid != decor.ParentDecorGuid;
    if (parentChanged)
        decor.ParentDecorGuid = parentDecorGuid;
    decor.PosX = x;
    decor.PosY = y;
    decor.PosZ = z;
    decor.RotationX = rotX;
    decor.RotationY = rotY;
    decor.RotationZ = rotZ;
    decor.RotationW = rotW;
    decor.Scale = scale;

    // A placed stack and its attachment links must move together.
    CharacterDatabaseTransaction trans = _propertyId ? CharacterDatabase.BeginTransaction() : nullptr;
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION);
    stmt->setFloat(0, x);
    stmt->setFloat(1, y);
    stmt->setFloat(2, z);
    stmt->setFloat(3, rotX);
    stmt->setFloat(4, rotY);
    stmt->setFloat(5, rotZ);
    stmt->setFloat(6, rotW);
    stmt->setFloat(7, scale);
    stmt->setUInt64(8, GetStorageKey());
    stmt->setUInt64(9, GetDecorDbId(decorGuid));
    CharacterDatabase.ExecuteOrAppend(trans, stmt);

    if (parentChanged)
    {
        CharacterDatabasePreparedStatement* parentStmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_PARENT);
        parentStmt->setUInt64(0, GetDecorDbId(decor.ParentDecorGuid));
        parentStmt->setUInt64(1, GetStorageKey());
        parentStmt->setUInt64(2, GetDecorDbId(decorGuid));
        CharacterDatabase.ExecuteOrAppend(trans, parentStmt);
    }

    // Transform the stack level by level: each child rides its own parent's old->new placement.
    struct StackLevel
    {
        ObjectGuid ParentGuid;
        Position OldParentPos;
        Position NewParentPos;
    };
    std::vector<StackLevel> levels = { { decorGuid, oldPos, Position(x, y, z) } };
    while (!levels.empty())
    {
        StackLevel level = levels.back();
        levels.pop_back();

        for (auto& [childGuid, child] : _placedDecor)
        {
            if (child.ParentDecorGuid != level.ParentGuid)
                continue;

            float dx = child.PosX - level.OldParentPos.GetPositionX();
            float dy = child.PosY - level.OldParentPos.GetPositionY();
            float dz = child.PosZ - level.OldParentPos.GetPositionZ();
            RotateByQuat(dx, dy, dz, stackRotation);

            Position const childOldPos(child.PosX, child.PosY, child.PosZ);
            child.PosX = level.NewParentPos.GetPositionX() + dx;
            child.PosY = level.NewParentPos.GetPositionY() + dy;
            child.PosZ = level.NewParentPos.GetPositionZ() + dz;

            QuaternionData const childRot(child.RotationX, child.RotationY, child.RotationZ, child.RotationW);
            QuaternionData const turned = QuatMultiply(stackRotation, childRot);
            child.RotationX = turned.x;
            child.RotationY = turned.y;
            child.RotationZ = turned.z;
            child.RotationW = turned.w;

            CharacterDatabasePreparedStatement* childStmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION);
            childStmt->setFloat(0, child.PosX);
            childStmt->setFloat(1, child.PosY);
            childStmt->setFloat(2, child.PosZ);
            childStmt->setFloat(3, child.RotationX);
            childStmt->setFloat(4, child.RotationY);
            childStmt->setFloat(5, child.RotationZ);
            childStmt->setFloat(6, child.RotationW);
            childStmt->setFloat(7, child.Scale);
            childStmt->setUInt64(8, GetStorageKey());
            childStmt->setUInt64(9, GetDecorDbId(childGuid));
            CharacterDatabase.ExecuteOrAppend(trans, childStmt);

            if (movedChildren)
                movedChildren->push_back(childGuid);
            levels.push_back({ childGuid, childOldPos, Position(child.PosX, child.PosY, child.PosZ) });
        }
    }

    if (trans)
        CharacterDatabase.CommitTransaction(trans);
    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

bool Housing::StageNativeReturns(std::vector<ObjectGuid> const& removed)
{
    // Validate the entire stack before changing budgets, stock or placement.
    // An old server-generated GUID has no catalog slot. Reserve existing free
    // and placed slots first so such a return cannot displace another copy.
    NativeDyes::Stock staged;
    std::map<uint32, std::set<uint32>> occupied;
    for (ObjectGuid guid : removed)
    {
        auto const& decor = _placedDecor.at(guid);
        uint32 const entry = decor.DecorEntryId;
        auto [it, first] = occupied.try_emplace(entry);
        auto& used = it->second;
        if (first)
        {
            used = NativePlacedSlots(entry);
            auto const cat = _catalog.find(entry);
            uint32 const count = cat == _catalog.end() ? 0 : cat->second.Count;
            if (!_nativeStock.Valid(entry, count, used))
                return false;
            auto const free = _nativeStock.Free(entry, count, used);
            used.insert(free.begin(), free.end());
        }
        auto slot = NativeSlot(guid, entry, true);
        if (!slot)
        {
            if (used.size() == NativeDyes::Stock::SlotLimit)
                return false;
            uint32 next = 0;
            while (used.contains(next))
                ++next;
            used.insert(next);
            slot = next;
        }
        if (!staged.Put(entry, *slot, { decor.SourceType, decor.SourceValue, decor.DyeSlots }))
            return false;
    }

    for (auto const& [entry, copies] : staged.All())
        for (auto const& [slot, copy] : copies)
            _nativeStock.Put(entry, slot, copy);
    _nativeDyeHistory = true;
    return true;
}

HousingResult Housing::RemoveDecor(ObjectGuid decorGuid, std::vector<RemovedDecor>* removedChildren /*= nullptr*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _placedDecor.find(decorGuid);
    if (itr == _placedDecor.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND;

    if (NativeMutationBlocked())
        return HOUSING_RESULT_TOO_MANY_REQUESTS;
    if (HomeGuard::BlocksStack(*this, decorGuid))
        return HOUSING_RESULT_INVALID_INTERACTION;

    std::vector<ObjectGuid> stack{ decorGuid };
    for (size_t i = 0; i < stack.size(); ++i)
        for (auto const& [childGuid, child] : _placedDecor)
            if (child.ParentDecorGuid == stack[i])
            {
                if (stack.size() >= _placedDecor.size())
                    return HOUSING_RESULT_INVALID_INTERACTION; // Cycle in old data.
                stack.push_back(childGuid);
            }
    bool const track = TracksNativeDyes();
    if (track && !StageNativeReturns(stack))
        return HOUSING_RESULT_INVALID_INTERACTION;

    // Lock only prevents OTHER editors from modifying; the owner can always remove their own decor.

    // Refund the budget the placement charged
    uint32 decorEntryId = itr->second.DecorEntryId;
    uint32 weightCost = sHousingMgr.GetDecorWeightCost(decorEntryId);
    if (IsExteriorDecorPlacement(itr->second.RoomGuid))
    {
        if (_exteriorDecorWeightUsed >= weightCost)
            _exteriorDecorWeightUsed -= weightCost;
        else
            _exteriorDecorWeightUsed = 0;
    }
    else
    {
        if (_interiorDecorWeightUsed >= weightCost)
            _interiorDecorWeightUsed -= weightCost;
        else
            _interiorDecorWeightUsed = 0;
    }

    // Return decor to catalog, preserving source info
    CatalogEntry& catEntry = _catalog[decorEntryId];
    catEntry.DecorEntryId = decorEntryId;
    catEntry.Count++;
    if (!track && (itr->second.SourceType != DECOR_SOURCE_STANDARD || !itr->second.SourceValue.empty()))
    {
        catEntry.SourceType = itr->second.SourceType;
        catEntry.SourceValue = itr->second.SourceValue;
    }

    _placedDecor.erase(itr);

    NativeBatch batch(*this);
    CharacterDatabaseTransaction trans = _nativeBatch;
    if (!trans && _propertyId)
        trans = CharacterDatabase.BeginTransaction();
    auto persistRemoval = [&](ObjectGuid removedGuid, CatalogEntry const& stock)
    {
        CharacterDatabasePreparedStatement* del = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_DECOR_SINGLE);
        del->setUInt64(0, GetStorageKey());
        del->setUInt64(1, GetDecorDbId(removedGuid));
        CharacterDatabase.ExecuteOrAppend(trans, del);
        if (_nativeDraft)
            RpsWorldDecor::Links::Guard(trans);

        if (track)
            _nativeEntries.insert(stock.DecorEntryId);
        if (trans)
        {
            // A full save omits depleted stock. Returning its first copy must recreate that row.
            CharacterDatabasePreparedStatement* restore = PrepareHousingStatement(CHAR_REP_CHARACTER_HOUSING_CATALOG);
            restore->setUInt64(0, GetStorageKey());
            restore->setUInt32(1, stock.DecorEntryId);
            restore->setUInt32(2, stock.Count);
            restore->setUInt8(3, stock.SourceType);
            restore->setString(4, stock.SourceValue);
            trans->Append(restore);
        }
        else
        {
            CharacterDatabasePreparedStatement* update = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_CATALOG_COUNT);
            update->setUInt32(0, stock.Count);
            update->setUInt64(1, GetStorageKey());
            update->setUInt32(2, stock.DecorEntryId);
            CharacterDatabase.Execute(update);
        }
    };

    for (size_t i = 1; i < stack.size(); ++i)
    {
        ObjectGuid const childGuid = stack[i];
        auto childItr = _placedDecor.find(childGuid);
        if (childItr == _placedDecor.end())
            continue;

        uint32 const childEntryId = childItr->second.DecorEntryId;
        uint8 const childSourceType = childItr->second.SourceType;
        std::string const childSourceValue = childItr->second.SourceValue;
        uint32 const childWeight = sHousingMgr.GetDecorWeightCost(childEntryId);
        if (IsExteriorDecorPlacement(childItr->second.RoomGuid))
            _exteriorDecorWeightUsed = _exteriorDecorWeightUsed > childWeight ? _exteriorDecorWeightUsed - childWeight : 0;
        else
            _interiorDecorWeightUsed = _interiorDecorWeightUsed > childWeight ? _interiorDecorWeightUsed - childWeight : 0;

        CatalogEntry& childCat = _catalog[childEntryId];
        childCat.DecorEntryId = childEntryId;
        childCat.Count++;
        if (!track && (childSourceType != DECOR_SOURCE_STANDARD || !childSourceValue.empty()))
        {
            childCat.SourceType = childSourceType;
            childCat.SourceValue = childSourceValue;
        }

        _placedDecor.erase(childItr);

        persistRemoval(childGuid, childCat);

        if (!_nativeDraft && _storagePopulated && _owner->GetSession())
            _owner->GetSession()->GetBattlenetAccount().RemoveHousingDecorStorageEntry(childGuid);

        if (!_nativeDraft && !_propertyId)
        {
            _owner->UpdateCriteria(CriteriaType::RemoveDecor, childEntryId);
            sScriptMgr->OnPlayerHousingDecorRemove(_owner, childEntryId);
        }

        if (removedChildren)
        {
            RemovedDecor& removed = removedChildren->emplace_back();
            removed.Guid = childGuid;
            removed.DecorEntryId = childEntryId;
            removed.SourceType = childSourceType;
            removed.SourceValue = childSourceValue;
        }
    }

    persistRemoval(decorGuid, _catalog.at(decorEntryId));
    if (_nativeDraft)
        return HOUSING_RESULT_SUCCESS;
    if (trans && !_nativeBatch)
        CharacterDatabase.CommitTransaction(trans);

    // Remove from account decor storage UpdateField (only if storage is populated)
    if (_storagePopulated && _owner->GetSession())
        _owner->GetSession()->GetBattlenetAccount().RemoveHousingDecorStorageEntry(decorGuid);

    // CriteriaType::RemoveDecor (271, "Remove any decor"); miscValue1 = the HouseDecor entry removed.
    if (!_propertyId)
    {
        _owner->UpdateCriteria(CriteriaType::RemoveDecor, decorEntryId);
        sScriptMgr->OnPlayerHousingDecorRemove(_owner, decorEntryId);
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::CommitDecorDyes(ObjectGuid decorGuid, std::array<uint32, MAX_HOUSING_DYE_SLOTS> const& dyeSlots, bool consumeDyes /*= true*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _placedDecor.find(decorGuid);
    if (itr == _placedDecor.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND;

    if (NativeMutationBlocked() || HomeGuard::Pending(*this) || HomeGuard::Managed(*this, decorGuid))
        return HOUSING_RESULT_INVALID_INTERACTION;

    // A color of 0 clears the slot; each newly dyed slot consumes one DyeColor.ItemID from the bags.
    std::map<uint32, uint32> dyeItems; // itemId -> count
    for (std::size_t i = 0; i < dyeSlots.size(); ++i)
    {
        uint32 const dyeColorId = dyeSlots[i];
        if (!dyeColorId)
            continue;

        DyeColorEntry const* dyeColor = sDyeColorStore.LookupEntry(dyeColorId);
        if (!dyeColor)
            return HOUSING_RESULT_MISSING_DYE;

        if (consumeDyes && dyeColorId != itr->second.DyeSlots[i] && dyeColor->ItemID > 0)
            ++dyeItems[uint32(dyeColor->ItemID)];
    }

    for (auto const& [itemId, count] : dyeItems)
        if (!_owner->HasItemCount(itemId, count))
            return HOUSING_RESULT_MISSING_DYE;

    for (auto const& [itemId, count] : dyeItems)
        _owner->DestroyItemCount(itemId, count, true);

    itr->second.DyeSlots = dyeSlots;
    if (NativeDyes::Ready() && dyeSlots != std::array<uint32, MAX_HOUSING_DYE_SLOTS>{})
        _nativeDyeHistory = true;

    // The account storage entry carries the dyes too (FHousingStorage_C Decor[guid].DyeSlots).
    if (_owner->GetSession())
        _owner->GetSession()->GetBattlenetAccount().SetHousingDecorDyeSlots(decorGuid, dyeSlots);

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_DYES);
    stmt->setUInt32(0, dyeSlots[0]);
    stmt->setUInt32(1, dyeSlots[1]);
    stmt->setUInt32(2, dyeSlots[2]);
    stmt->setUInt64(3, GetStorageKey());
    stmt->setUInt64(4, GetDecorDbId(decorGuid));
    NativeBatch batch(*this);
    CharacterDatabase.ExecuteOrAppend(_nativeBatch, stmt);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::SetDecorLocked(ObjectGuid decorGuid, bool locked)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _placedDecor.find(decorGuid);
    bool const tracked = TracksNativeDyes();
    if (tracked)
    {
        // HousingDecorShared.isLocked is another editor's selection. Do not
        // persist a new selection or expose an uncommitted draft to the map.
        if ((!_propertyId && sHousingMgr.IsOwnerChanging(_ownerGuid)) || (locked && NativeMutationBlocked())
            || !NativeDyes::Selection(*this, decorGuid, locked))
            return itr == _placedDecor.end() ? HOUSING_RESULT_DECOR_NOT_FOUND : HOUSING_RESULT_INVALID_INTERACTION;
        if (!locked && itr != _placedDecor.end())
            itr->second.Locked = false;
        return HOUSING_RESULT_SUCCESS;
    }
    if (itr == _placedDecor.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND;
    if (NativeMutationBlocked() || HomeGuard::Pending(*this) || HomeGuard::Managed(*this, decorGuid))
        return HOUSING_RESULT_INVALID_INTERACTION;

    itr->second.Locked = locked;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_LOCKED);
    stmt->setUInt8(0, locked ? 1 : 0);
    stmt->setUInt64(1, GetStorageKey());
    stmt->setUInt64(2, GetDecorDbId(decorGuid));
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::SetDecorPet(ObjectGuid decorGuid, ObjectGuid petGuid, uint8 petFlag)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _placedDecor.find(decorGuid);
    if (itr == _placedDecor.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND;

    if (NativeMutationBlocked() || HomeGuard::Pending(*this) || HomeGuard::Managed(*this, decorGuid))
        return HOUSING_RESULT_INVALID_INTERACTION;

    itr->second.PetGuid = petGuid;
    itr->second.PetFlag = petFlag;

    // Immediate targeted persist for crash safety (mirrors SetDecorLocked).
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_PET);
    stmt->setUInt64(0, petGuid.IsEmpty() ? 0 : petGuid.GetCounter());
    stmt->setUInt8(1, petFlag);
    stmt->setUInt64(2, GetStorageKey());
    stmt->setUInt64(3, GetDecorDbId(decorGuid));
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::ResetDecor(uint8 scope, uint32* outRemoved /*= nullptr*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    // HousingHouseScope: 1 = Interior, 2 = Exterior. Anything else is rejected.
    if (scope != 1 && scope != 2)
        return HOUSING_RESULT_GENERIC_FAILURE;

    if (NativeMutationBlocked() || HomeGuard::Pending(*this))
        return HOUSING_RESULT_TOO_MANY_REQUESTS;

    bool wantExterior = (scope == 2);

    // Snapshot the matching guids first - RemoveDecor mutates _placedDecor.
    std::vector<ObjectGuid> toRemove;
    toRemove.reserve(_placedDecor.size());
    for (auto const& [guid, decor] : _placedDecor)
    {
        if (IsExteriorDecorPlacement(decor.RoomGuid) == wantExterior)
        {
            if (HomeGuard::Managed(*this, guid))
                return HOUSING_RESULT_INVALID_INTERACTION;
            toRemove.push_back(guid);
        }
    }

    uint32 removed = 0;
    NativeBatch batch(*this);
    for (ObjectGuid const& guid : toRemove)
    {
        // RemoveDecor refunds budget, returns the item to the catalog and deletes the DB row per item.
        if (RemoveDecor(guid) == HOUSING_RESULT_SUCCESS)
            ++removed;
    }

    if (outRemoved)
        *outRemoved = removed;

    return HOUSING_RESULT_SUCCESS;
}

Housing::PlacedDecor const* Housing::GetPlacedDecor(ObjectGuid decorGuid) const
{
    auto itr = _placedDecor.find(decorGuid);
    if (itr != _placedDecor.end())
        return &itr->second;

    return nullptr;
}

std::vector<Housing::PlacedDecor const*> Housing::GetAllPlacedDecor() const
{
    std::vector<PlacedDecor const*> result;
    result.reserve(_placedDecor.size());
    for (auto const& [guid, decor] : _placedDecor)
        result.push_back(&decor);
    return result;
}

HousingResult Housing::PlaceRoom(uint32 roomEntryId, uint32 slotIndex, uint32 orientation, bool mirrored, ObjectGuid* outRoomGuid, int32 gridX, int32 gridY, int32 floorIndex)
{
    if (IsCustomPropertyInterior() && (!_rooms.empty() || roomEntryId != sHousingMgr.GetEntryHallRoomEntryId()
        || slotIndex || orientation || mirrored || gridX || gridY || floorIndex))
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    // Validate room entry exists
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(roomEntryId);
    if (!roomData)
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // Validate orientation (0-3 for cardinal directions)
    if (orientation > 3)
        return HOUSING_RESULT_PLOT_NOT_FOUND;

    // First room placed must be a base room
    if (_rooms.empty() && !roomData->IsBaseRoom())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // Base floor plans are one-per-kind: the entry hall and the base layout coexist in a
    // starter, but the same plan cannot be placed twice.
    if (roomData->IsBaseRoom())
    {
        for (auto const& [guid, existingRoom] : _rooms)
        {
            if (existingRoom.RoomEntryId == roomEntryId)
                return HOUSING_RESULT_ROOM_UPDATE_FAILED;
        }
    }

    // Non-base rooms require at least one existing room in the house
    if (!roomData->IsBaseRoom() && _rooms.empty())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // Check room count limit
    if (_rooms.size() >= MAX_HOUSING_ROOMS_PER_HOUSE)
        return HOUSING_RESULT_GENERIC_FAILURE;

    // Check WeightCost-based room budget
    uint32 roomWeightCost = GetRoomWeightCost(roomEntryId, gridX, gridY, floorIndex, ObjectGuid::Empty);
    if (_roomWeightUsed + roomWeightCost > GetMaxRoomBudget())
        return HOUSING_RESULT_GENERIC_FAILURE;

    // Check for slot collision
    for (auto const& [guid, room] : _rooms)
    {
        if (room.SlotIndex == slotIndex)
            return HOUSING_RESULT_PLOT_NOT_FOUND;
    }

    // NOTE: Doorway components (Type 7) are optional in DB2; standard rooms use wall segments instead.

    // arg2=roomEntryId matches the retail Housing GUID format
    uint64 newDbId = GenerateRoomDbId();
    ObjectGuid roomGuid = ObjectGuid::Create<HighGuid::Housing>(/*subType*/ 2, 0,
        IsCustomPropertyInterior() ? RpsProperty::Wmo::RoomId : roomEntryId, newDbId);

    Room& room = _rooms[roomGuid];
    room.Guid = roomGuid;
    room.RoomEntryId = roomEntryId;
    room.SlotIndex = slotIndex;
    room.GridX = gridX;
    room.GridY = gridY;
    room.FloorIndex = floorIndex;
    room.Orientation = orientation;
    room.Mirrored = mirrored;
    room.ThemeId = 0;

    if (outRoomGuid)
        *outRoomGuid = roomGuid;

    _roomWeightUsed += roomWeightCost;

    // No SMSG_ACCOUNT_ROOM_COLLECTION_UPDATE here: retail sends it once per login, never after an add.

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::RemoveRoom(ObjectGuid roomGuid)
{
    if (IsCustomPropertyInterior() || NativeMutationBlocked() || HomeGuard::Pending(*this))
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // The entry hall anchors the front door and the interior entry point; every other room -
    // the base layout included - is deletable through the layout editor.
    if (itr->second.RoomEntryId == sHousingMgr.GetEntryHallRoomEntryId())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // Can't remove the last room
    if (_rooms.size() <= 1)
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // Verify remaining rooms stay connected after removal (BFS from base room) - before touching its decor
    if (!IsRoomGraphConnectedWithout(roomGuid))
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // Auto-remove any placed decor in this room (return to catalog); the front door is exempt -
    // it re-anchors to the nearest surviving room instead of dropping to storage, so a rebuilt
    // room lands on the same wall spot and the door is still standing.
    std::vector<ObjectGuid> doorGuids;
    std::vector<ObjectGuid> decorToRemove;
    for (auto const& [guid, decor] : _placedDecor)
    {
        if (decor.RoomGuid != roomGuid)
            continue;

        if (HomeGuard::Managed(*this, guid))
            return HOUSING_RESULT_ROOM_UPDATE_FAILED;

        if (IsStarterDoorDecor(decor.DecorEntryId))
            doorGuids.push_back(guid);
        else
            decorToRemove.push_back(guid);
    }
    NativeBatch batch(*this);
    for (ObjectGuid const& decorGuid : decorToRemove)
    {
        if (_placedDecor.contains(decorGuid) && RemoveDecor(decorGuid) != HOUSING_RESULT_SUCCESS)
            return HOUSING_RESULT_ROOM_UPDATE_FAILED;
    }

    // Refund room WeightCost budget
    uint32 roomWeightCost = GetRoomWeightCost(itr->second.RoomEntryId, itr->second.GridX, itr->second.GridY, itr->second.FloorIndex, roomGuid);
    if (_roomWeightUsed >= roomWeightCost)
        _roomWeightUsed -= roomWeightCost;
    else
        _roomWeightUsed = 0;

    _rooms.erase(itr);

    // The door keeps its world position; only its owning room moves to whatever still stands
    // closest to it.
    if (NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID))
        for (ObjectGuid const& doorGuid : doorGuids)
        {
            auto doorItr = _placedDecor.find(doorGuid);
            if (doorItr == _placedDecor.end())
                continue;

            Room const* nearest = nullptr;
            float nearestSq = 0.0f;
            for (auto const& [survivingGuid, room] : _rooms)
            {
                float const distSq = (doorItr->second.PosX - (interior->Origin[0] + float(room.GridX)))
                    * (doorItr->second.PosX - (interior->Origin[0] + float(room.GridX)))
                    + (doorItr->second.PosY - (interior->Origin[1] + float(room.GridY)))
                    * (doorItr->second.PosY - (interior->Origin[1] + float(room.GridY)));
                if (!nearest || distSq < nearestSq)
                {
                    nearest = &room;
                    nearestSq = distSq;
                }
            }

            if (nearest)
                doorItr->second.RoomGuid = nearest->Guid;
        }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::RotateRoom(ObjectGuid roomGuid, bool clockwise)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    Room& room = itr->second;
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
    if (!roomData || roomData->IsBaseRoom())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // A room turns a quarter per step, skipping headings where any room attached to it would lose its door.
    std::vector<Room const*> rooms = GetRooms();
    // A stairwell turns as its whole column of stacked halves.
    std::vector<Room const*> column = GetStairwellColumn(room);
    if (column.empty())
        column.push_back(&room);

    if (NativeMutationBlocked() || HomeGuard::BlocksColumn(*this, column))
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    auto attachedRooms = [](Room const& r, std::vector<Room const*> const& layout)
    {
        std::vector<ObjectGuid> attached;
        for (RoomDoor const& door : GetRoomDoors(r))
            if (!door.IsVertical())
                if (Room const* other = FindRoomAtDoor(layout, r, door))
                    attached.push_back(other->Guid);
        return attached;
    };
    auto keepsAll = [](std::vector<ObjectGuid> const& before, std::vector<ObjectGuid> const& after)
    {
        return std::all_of(before.begin(), before.end(), [&](ObjectGuid const& guid) { return std::find(after.begin(), after.end(), guid) != after.end(); });
    };

    std::vector<std::vector<ObjectGuid>> attachedBefore;
    for (Room const* half : column)
        attachedBefore.push_back(attachedRooms(*half, rooms));

    int32 const gridX = room.GridX;
    int32 const gridY = room.GridY;
    uint32 orientation = room.Orientation;
    bool placed = false;
    for (uint32 step = 1; step < 4 && !placed; ++step)
    {
        uint32 const candidate = clockwise ? (room.Orientation + 4 - step) % 4 : (room.Orientation + step) % 4;

        bool allFit = true;
        for (Room const* half : column)
            if (!RoomFits(rooms, half->RoomEntryId, gridX, gridY, half->FloorIndex, candidate, half->Guid))
            {
                allFit = false;
                break;
            }
        if (!allFit)
            continue;

        std::vector<Room> turned;
        for (Room const* half : column)
        {
            turned.push_back(*half);
            turned.back().Orientation = candidate;
        }

        std::vector<Room const*> layout;
        for (Room const* r : rooms)
        {
            Room const* replacement = r;
            for (Room& turnedRoom : turned)
                if (turnedRoom.Guid == r->Guid)
                    replacement = &turnedRoom;
            layout.push_back(replacement);
        }

        bool keepsEveryDoor = true;
        for (size_t i = 0; i < column.size() && keepsEveryDoor; ++i)
            if (!keepsAll(attachedBefore[i], attachedRooms(turned[i], layout)))
                keepsEveryDoor = false;
        if (!keepsEveryDoor)
            continue;

        orientation = candidate;
        placed = true;
    }

    if (!placed)
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    for (Room const* half : column)
        SetRoomPlacement(_rooms[half->Guid], gridX, gridY, orientation);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

void Housing::SetRoomPlacement(Room& room, int32 gridX, int32 gridY, uint32 orientation, int32 floorIndex /*= INT32_MIN*/)
{
    constexpr float QUARTER_TURN = 1.57079632679f;
    constexpr float FLOOR_HEIGHT = 12.0f;
    int32 const oldX = room.GridX;
    int32 const oldY = room.GridY;
    int32 const oldFloor = room.FloorIndex;
    if (floorIndex == INT32_MIN)
        floorIndex = room.FloorIndex;
    float const turn = float(int32(orientation) - int32(room.Orientation)) * QUARTER_TURN;
    float const floorShift = float(floorIndex - oldFloor) * FLOOR_HEIGHT;

    room.GridX = gridX;
    room.GridY = gridY;
    room.FloorIndex = floorIndex;
    room.Orientation = orientation;
    PersistRoomToDB(room.Guid, room);

    // Placed decor is stored in interior world space; it rides along with its room.
    NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID);
    if (!interior)
        return;

    float const cosT = std::cos(turn);
    float const sinT = std::sin(turn);
    float const cz = std::cos(turn / 2.0f);
    float const sz = std::sin(turn / 2.0f);
    float const fromX = interior->Origin[0] + float(oldX);
    float const fromY = interior->Origin[1] + float(oldY);
    float const toX = interior->Origin[0] + float(gridX);
    float const toY = interior->Origin[1] + float(gridY);

    CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
    for (auto& [decorGuid, decor] : _placedDecor)
    {
        if (decor.RoomGuid != room.Guid)
            continue;

        float const dx = decor.PosX - fromX;
        float const dy = decor.PosY - fromY;
        decor.PosX = toX + dx * cosT - dy * sinT;
        decor.PosY = toY + dx * sinT + dy * cosT;
        decor.PosZ += floorShift;

        // q' = rotZ(turn) * q
        float const qx = decor.RotationX, qy = decor.RotationY, qz = decor.RotationZ, qw = decor.RotationW;
        decor.RotationX = cz * qx - sz * qy;
        decor.RotationY = cz * qy + sz * qx;
        decor.RotationZ = cz * qz + sz * qw;
        decor.RotationW = cz * qw - sz * qz;

        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION);
        stmt->setFloat(0, decor.PosX);
        stmt->setFloat(1, decor.PosY);
        stmt->setFloat(2, decor.PosZ);
        stmt->setFloat(3, decor.RotationX);
        stmt->setFloat(4, decor.RotationY);
        stmt->setFloat(5, decor.RotationZ);
        stmt->setFloat(6, decor.RotationW);
        stmt->setFloat(7, decor.Scale);
        stmt->setUInt64(8, GetStorageKey());
        stmt->setUInt64(9, GetDecorDbId(decorGuid));
        trans->Append(stmt);
    }
    CharacterDatabase.CommitTransaction(trans);
}

void Housing::RotateRoomOffset(float x, float y, uint32 orientation, float& outX, float& outY)
{
    // Exact quarter turns, counter-clockwise (same sense as the room entity's yaw).
    switch (orientation % 4)
    {
        case 0: outX = x;  outY = y;  break;
        case 1: outX = -y; outY = x;  break;
        case 2: outX = -x; outY = -y; break;
        default: outX = y; outY = -x; break;
    }
}

std::vector<Housing::RoomDoor> Housing::GetRoomDoors(uint32 roomEntryId, float gridX, float gridY, uint32 orientation)
{
    std::vector<RoomDoor> doors;
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(roomEntryId);
    std::vector<RoomComponentData> const* components = roomData ? sHousingMgr.GetRoomComponents(roomData->RoomWmoDataID) : nullptr;
    if (!components)
        return doors;

    for (RoomComponentData const& comp : *components)
    {
        if (comp.ConnectionType == 0)
            continue;

        // Connectable walls with exactly one horizontal offset axis; a stairwell also lists its connectable floor and ceiling.
        bool const alongX = std::abs(comp.OffsetPos[0]) > 0.5f;
        bool const alongY = std::abs(comp.OffsetPos[1]) > 0.5f;
        int32 dirZ = 0;
        if (comp.Type == HOUSING_ROOM_COMPONENT_WALL)
        {
            if (alongX == alongY)
                continue;
        }
        else if (roomData->HasStairs() && (comp.Type == HOUSING_ROOM_COMPONENT_FLOOR || comp.Type == HOUSING_ROOM_COMPONENT_CEILING))
            dirZ = comp.Type == HOUSING_ROOM_COMPONENT_CEILING ? 1 : -1;
        else
            continue;

        RoomDoor& door = doors.emplace_back();
        door.ComponentId = comp.ID;
        door.ComponentType = comp.Type;
        door.Local.Relocate(comp.OffsetPos[0], comp.OffsetPos[1], comp.OffsetPos[2]);

        float offsetX, offsetY;
        RotateRoomOffset(comp.OffsetPos[0], comp.OffsetPos[1], orientation, offsetX, offsetY);
        door.X = gridX + offsetX;
        door.Y = gridY + offsetY;

        if (dirZ)
        {
            door.DirZ = dirZ;
            continue;
        }

        float dirX, dirY;
        RotateRoomOffset(alongX ? (comp.OffsetPos[0] > 0.0f ? 1.0f : -1.0f) : 0.0f,
            alongY ? (comp.OffsetPos[1] > 0.0f ? 1.0f : -1.0f) : 0.0f, orientation, dirX, dirY);
        door.DirX = int32(dirX);
        door.DirY = int32(dirY);
    }

    std::sort(doors.begin(), doors.end(), [](RoomDoor const& a, RoomDoor const& b) { return a.ComponentId < b.ComponentId; });
    return doors;
}

Housing::Room const* Housing::FindRoomAtDoor(std::vector<Room const*> const& rooms, Room const& room, RoomDoor const& door, uint32* outComponentId /*= nullptr*/)
{
    constexpr float TOLERANCE = 0.6f;
    for (Room const* other : rooms)
    {
        if (!other || other->Guid == room.Guid)
            continue;

        // Walls meet on one floor; a stairwell's ceiling meets the floor of the half stacked right above it.
        if (door.IsVertical())
        {
            if (other->FloorIndex != room.FloorIndex + door.DirZ || other->GridX != room.GridX || other->GridY != room.GridY)
                continue;
        }
        else if (other->FloorIndex != room.FloorIndex)
            continue;

        for (RoomDoor const& otherDoor : GetRoomDoors(*other))
        {
            if (otherDoor.DirX != -door.DirX || otherDoor.DirY != -door.DirY || otherDoor.DirZ != -door.DirZ)
                continue;

            if (std::abs(otherDoor.X - door.X) > TOLERANCE || std::abs(otherDoor.Y - door.Y) > TOLERANCE)
                continue;

            if (outComponentId)
                *outComponentId = otherDoor.ComponentId;
            return other;
        }
    }

    return nullptr;
}

bool Housing::OwnsDoorway(Room const& room, Room const& other)
{
    // The room placed earlier (lower slot) carries the doorway piece, the entry hall included.
    return room.SlotIndex < other.SlotIndex;
}

uint8 Housing::GetDoorwayVariant(Room const& room, uint32 componentId, Room const& other, uint32 otherComponentId)
{
    // SET_DOOR_TYPE writes both sides of a connection; older rows may carry it on one side only.
    auto itr = room.DoorTypes.find(componentId);
    if (itr != room.DoorTypes.end() && itr->second != 0)
        return itr->second;
    itr = other.DoorTypes.find(otherComponentId);
    if (itr != other.DoorTypes.end() && itr->second != 0)
        return itr->second;
    return 2;
}

std::string Housing::SerializeDoorTypes(Room const& room)
{
    std::string result;
    for (auto const& [componentId, variant] : room.DoorTypes)
    {
        if (!result.empty())
            result += ',';
        result += Trinity::StringFormat("{}:{}", componentId, uint32(variant));
    }
    return result;
}

void Housing::LoadDoorTypes(Room& room, std::string const& doorTypes)
{
    room.DoorTypes.clear();
    for (std::string_view entry : Trinity::Tokenize(doorTypes, ',', false))
    {
        std::vector<std::string_view> parts = Trinity::Tokenize(entry, ':', false);
        if (parts.size() != 2)
            continue;

        Optional<uint32> componentId = Trinity::StringTo<uint32>(parts[0]);
        Optional<uint32> variant = Trinity::StringTo<uint32>(parts[1]);
        if (componentId && variant && *variant)
            room.DoorTypes[*componentId] = uint8(*variant);
    }

    // Rows written before per-door styles carry a single (component, variant) pair.
    if (room.DoorTypeId && room.DoorSlot && !room.DoorTypes.contains(room.DoorTypeId))
        room.DoorTypes[room.DoorTypeId] = room.DoorSlot;
}

ObjectGuid Housing::MakeHouseGuid(uint32 neighborhoodMapId, uint32 bnetAccountId)
{
    return ObjectGuid::Create<HighGuid::Housing>(/*subType*/ 3, /*arg1*/ neighborhoodMapId, /*arg2*/ 7, uint64(bnetAccountId));
}

std::string Housing::SerializeComponentStyles(Room const& room)
{
    // "componentId:themeId:textureId,..." - 0 where the slot keeps the surface default
    std::map<uint32, std::pair<uint32, uint32>> styles;
    for (auto const& [componentId, themeId] : room.ComponentThemes)
        styles[componentId].first = themeId;
    for (auto const& [componentId, textureId] : room.ComponentTextures)
        styles[componentId].second = textureId;

    std::string result;
    for (auto const& [componentId, style] : styles)
    {
        if (!result.empty())
            result += ',';
        result += Trinity::StringFormat("{}:{}:{}", componentId, style.first, style.second);
    }
    return result;
}

void Housing::LoadComponentStyles(Room& room, std::string const& componentStyles)
{
    room.ComponentThemes.clear();
    room.ComponentTextures.clear();
    for (std::string_view entry : Trinity::Tokenize(componentStyles, ',', false))
    {
        std::vector<std::string_view> parts = Trinity::Tokenize(entry, ':', false);
        if (parts.size() != 3)
            continue;

        Optional<uint32> componentId = Trinity::StringTo<uint32>(parts[0]);
        Optional<uint32> themeId = Trinity::StringTo<uint32>(parts[1]);
        Optional<uint32> textureId = Trinity::StringTo<uint32>(parts[2]);
        if (!componentId)
            continue;
        if (themeId && *themeId)
            room.ComponentThemes[*componentId] = *themeId;
        if (textureId && *textureId)
            room.ComponentTextures[*componentId] = *textureId;
    }
}

bool Housing::RoomFits(std::vector<Room const*> const& rooms, uint32 roomEntryId, int32 gridX, int32 gridY, int32 floorIndex,
    uint32 orientation, ObjectGuid ignoreRoom /*= ObjectGuid::Empty*/)
{
    struct Box { float MinX, MinY, MaxX, MaxY; };

    // Floor footprint from RoomGridLine.db2; the WMO bounding box pokes past a round room's doors, so only rooms without grid lines use it.
    auto getBoxes = [](uint32 entryId, int32 x, int32 y, uint32 turn)
    {
        std::vector<Box> boxes;
        HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(entryId);
        if (!roomData || !roomData->RoomWmoDataID)
            return boxes;

        for (RoomGridLineEntry const* line : sRoomGridLineStore)
        {
            if (line->RoomWmoDataID != uint32(roomData->RoomWmoDataID))
                continue;

            float centerX, centerY, halfX, halfY;
            RotateRoomOffset(line->Offset.X, line->Offset.Y, turn, centerX, centerY);
            RotateRoomOffset(line->SizeX / 2.0f, line->SizeY / 2.0f, turn, halfX, halfY);
            halfX = std::abs(halfX);
            halfY = std::abs(halfY);
            boxes.push_back({ x + centerX - halfX, y + centerY - halfY, x + centerX + halfX, y + centerY + halfY });
        }

        if (boxes.empty())
        {
            if (RoomWmoDataEntry const* bounds = sRoomWmoDataStore.LookupEntry(roomData->RoomWmoDataID))
            {
                float ax, ay, bx, by;
                RotateRoomOffset(bounds->BoundingBoxMinX, bounds->BoundingBoxMinY, turn, ax, ay);
                RotateRoomOffset(bounds->BoundingBoxMaxX, bounds->BoundingBoxMaxY, turn, bx, by);
                boxes.push_back({ x + std::min(ax, bx), y + std::min(ay, by), x + std::max(ax, bx), y + std::max(ay, by) });
            }
        }
        return boxes;
    };

    std::vector<Box> const boxes = getBoxes(roomEntryId, gridX, gridY, orientation);
    if (boxes.empty())
        return true;

    // RoomGridLine rects include wall thickness: legitimate door-adjacent placements overlap by a few yards, real overlaps by ~11yd.
    constexpr float TOLERANCE = 5.0f;
    for (Room const* other : rooms)
    {
        if (!other || other->Guid == ignoreRoom || other->FloorIndex != floorIndex)
            continue;

        for (Box const& otherBox : getBoxes(other->RoomEntryId, other->GridX, other->GridY, other->Orientation))
            for (Box const& box : boxes)
                if (box.MinX < otherBox.MaxX - TOLERANCE && box.MaxX > otherBox.MinX + TOLERANCE
                    && box.MinY < otherBox.MaxY - TOLERANCE && box.MaxY > otherBox.MinY + TOLERANCE)
                    return false;
    }

    return true;
}

bool Housing::FitRoomToDoor(std::vector<Room const*> const& rooms, uint32 roomEntryId, int32 floorIndex, RoomDoor const& target,
    uint32 orientation, ObjectGuid ignoreRoom, int32& gridX, int32& gridY)
{
    if (target.IsVertical())
        return false;

    for (RoomDoor const& door : GetRoomDoors(roomEntryId, 0.0f, 0.0f, orientation))
    {
        if (door.IsVertical() || door.DirX != -target.DirX || door.DirY != -target.DirY)
            continue;

        int32 const x = int32(std::lround(target.X - door.X));
        int32 const y = int32(std::lround(target.Y - door.Y));
        if (!RoomFits(rooms, roomEntryId, x, y, floorIndex, orientation, ignoreRoom))
            continue;

        gridX = x;
        gridY = y;
        return true;
    }

    return false;
}

uint32 Housing::GetRoomWeightCost(uint32 roomEntryId, int32 gridX, int32 gridY, int32 floorIndex, ObjectGuid self) const
{
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(roomEntryId);
    if (roomData && roomData->HasStairs())
    {
        for (auto const& [guid, other] : _rooms)
        {
            if (guid == self || other.GridX != gridX || other.GridY != gridY || other.FloorIndex != floorIndex - 1)
                continue;

            HouseRoomData const* otherData = sHousingMgr.GetHouseRoomData(other.RoomEntryId);
            if (otherData && otherData->HasStairs())
                return 0;
        }
    }

    return sHousingMgr.GetRoomWeightCost(roomEntryId);
}

Housing::Room const* Housing::FindStairwellPartner(Room const& room) const
{
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
    if (!roomData || !roomData->HasStairs())
        return nullptr;

    for (auto const& [guid, other] : _rooms)
    {
        if (guid == room.Guid || other.GridX != room.GridX || other.GridY != room.GridY || std::abs(other.FloorIndex - room.FloorIndex) != 1)
            continue;

        HouseRoomData const* otherData = sHousingMgr.GetHouseRoomData(other.RoomEntryId);
        if (otherData && otherData->HasStairs())
            return &other;
    }

    return nullptr;
}

std::vector<Housing::Room const*> Housing::GetStairwellColumn(Room const& room) const
{
    std::vector<Room const*> column;
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
    if (!roomData || !roomData->HasStairs())
        return column;

    auto halfAtFloor = [&](int32 floorIndex) -> Room const*
    {
        for (auto const& [guid, other] : _rooms)
        {
            if (other.GridX != room.GridX || other.GridY != room.GridY || other.FloorIndex != floorIndex)
                continue;
            HouseRoomData const* otherData = sHousingMgr.GetHouseRoomData(other.RoomEntryId);
            if (otherData && otherData->HasStairs())
                return &other;
        }
        return nullptr;
    };

    column.push_back(&room);
    while (Room const* above = halfAtFloor(column.back()->FloorIndex + 1))
        column.push_back(above);
    while (Room const* below = halfAtFloor(column.front()->FloorIndex - 1))
        column.insert(column.begin(), below);

    return column;
}

HousingResult Housing::MoveRoom(ObjectGuid roomGuid, ObjectGuid targetRoomGuid, uint32 sourceDoorComponentId,
    uint32 targetDoorComponentId)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    auto targetItr = _rooms.find(targetRoomGuid);
    if (targetItr == _rooms.end() || targetItr == itr)
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    Room& room = itr->second;
    Room const& target = targetItr->second;
    // Retail moves the base room too (dump 18-21-27: HouseRoomID 46 moved onto an adjacent room's
    // door, Success) - only rotation is base-restricted. The orphan check below keeps the rest of
    // the layout intact: rooms hanging off the base must survive its move, otherwise the drop is
    // rejected like any non-leaf move.
    HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
    if (!roomData)
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    // Re-hang the room on a free door of the target, the drop the editor made; keep the heading it
    // had, then try the rest. FitRoomToDoor ignores the moved room's own current cells; when the
    // client named the door it dropped the room by, only that door may dock.
    // Retail's "leaf rooms" rule: the move must orphan nothing - the mover's own parent link is
    // allowed to re-hang, but every other room has to stay reachable from the base room. A
    // stairwell moves as its whole column, so the entire column is excluded from the check and
    // from the fit-search layout.
    std::vector<Room const*> column = GetStairwellColumn(room);
    if (column.empty())
        column.push_back(&room);
    if (NativeMutationBlocked() || HomeGuard::BlocksColumn(*this, column))
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;
    std::unordered_set<ObjectGuid> columnGuids{ roomGuid };
    for (Room const* half : column)
        columnGuids.insert(half->Guid);
    if (!IsRoomGraphConnectedWithout(columnGuids))
        return HOUSING_RESULT_INVALID_ROOM_LAYOUT;

    std::vector<Room const*> fitRooms;
    for (Room const* r : GetRooms())
        if (!columnGuids.count(r->Guid))
            fitRooms.push_back(r);

    // Every half's landing cell must be free at the destination, not just the mover's.
    auto columnFits = [&](int32 gridX, int32 gridY, int32 floorIndex, uint32 orientation)
    {
        int32 const floorDelta = floorIndex - room.FloorIndex;
        for (Room const* half : column)
            if (!RoomFits(fitRooms, half->RoomEntryId, gridX, gridY, half->FloorIndex + floorDelta, orientation, half->Guid))
                return false;
        return true;
    };

    // Commit the re-hang: every stairwell half of the column travels along on the same floor delta.
    auto place = [&](int32 gridX, int32 gridY, int32 floorIndex, uint32 orientation) -> HousingResult
    {
        int32 const floorDelta = floorIndex - room.FloorIndex;
        for (Room const* half : column)
            SetRoomPlacement(_rooms[half->Guid], gridX, gridY, orientation, half->FloorIndex + floorDelta);
        return HOUSING_RESULT_SUCCESS;
    };

    // Wall doors first, keeping the heading the room had, then trying the rest. The client names
    // both sides of the docking in the move packet - the moved room's door and the target's door -
    // so the named target door is tried first (passes 0-1) before any door is considered (passes
    // 2-3); the source door is honoured on even passes. FitRoomToDoor ignores the mover's own cells.
    std::vector<RoomDoor> const targetDoors = GetRoomDoors(target);

    // A drop onto the target's stairwell opening names a vertical door: skip the wall-door search
    // and dock straight there.
    bool namedIsVertical = false;
    for (RoomDoor const& door : targetDoors)
        if (targetDoorComponentId && door.ComponentId == targetDoorComponentId && door.IsVertical())
            namedIsVertical = true;

    if (!namedIsVertical)
    {
        for (int pass = 0; pass < 4; ++pass)
        {
            bool const honourDoor = pass % 2 == 0;
            bool const namedDoorOnly = pass < 2;
            for (uint32 leading = 0; leading < 4; ++leading)
            {
                uint32 const orientation = (room.Orientation + leading) % 4;
                for (RoomDoor const& door : targetDoors)
                {
                    if (door.IsVertical())
                        continue;
                    if (namedDoorOnly && targetDoorComponentId && door.ComponentId != targetDoorComponentId)
                        continue;

                    int32 gridX = 0, gridY = 0;
                    if (!FitRoomToDoor(fitRooms, room.RoomEntryId, target.FloorIndex, door, orientation, roomGuid, gridX, gridY))
                        continue;

                    if (honourDoor && sourceDoorComponentId)
                    {
                        bool doorDocks = false;
                        for (RoomDoor const& placed : GetRoomDoors(room.RoomEntryId, float(gridX), float(gridY), orientation))
                            if (placed.ComponentId == sourceDoorComponentId && !placed.IsVertical()
                                && int32(std::lround(placed.X)) == int32(std::lround(door.X))
                                && int32(std::lround(placed.Y)) == int32(std::lround(door.Y)))
                            {
                                doorDocks = true;
                                break;
                            }
                        if (!doorDocks)
                            continue;
                    }

                    if (gridX == room.GridX && gridY == room.GridY && target.FloorIndex == room.FloorIndex
                        && orientation == room.Orientation)
                        return HOUSING_RESULT_SUCCESS;

                    if (!columnFits(gridX, gridY, target.FloorIndex, orientation))
                        continue;

                    return place(gridX, gridY, target.FloorIndex, orientation);
                }
            }
        }
    }

    // Stairwell openings come last (unless the client named one): a room docking there goes
    // straight above/below the target, in its heading.
    for (RoomDoor const& door : targetDoors)
    {
        if (!door.IsVertical())
            continue;
        if (targetDoorComponentId && door.ComponentId != targetDoorComponentId && namedIsVertical)
            continue;

        int32 const floorIndex = target.FloorIndex + door.DirZ;
        if (!RoomFits(fitRooms, room.RoomEntryId, target.GridX, target.GridY, floorIndex, target.Orientation, roomGuid))
            continue;

        if (target.GridX == room.GridX && target.GridY == room.GridY && floorIndex == room.FloorIndex
            && target.Orientation == room.Orientation)
            return HOUSING_RESULT_SUCCESS;

        if (!columnFits(target.GridX, target.GridY, floorIndex, target.Orientation))
            continue;

        return place(target.GridX, target.GridY, floorIndex, target.Orientation);
    }

    return HOUSING_RESULT_ROOM_PLACEMENT_OUT_OF_BOUNDS;
}

ObjectGuid Housing::FindBaseRoomGuid() const
{
    for (auto const& [guid, room] : _rooms)
    {
        HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
        if (roomData && roomData->IsBaseRoom())
            return guid;
    }

    return ObjectGuid::Empty;
}

ObjectGuid Housing::GetEntryHallRoomGuid() const
{
    uint32 const entryHallEntry = sHousingMgr.GetEntryHallRoomEntryId();
    for (auto const& [guid, room] : _rooms)
        if (room.RoomEntryId == entryHallEntry)
            return guid;

    return ObjectGuid::Empty;
}

bool Housing::IsRoomGraphConnectedWithout(ObjectGuid excludeRoomGuid) const
{
    // A stairwell half is excluded together with its partner (a pair rises and falls as one).
    std::unordered_set<ObjectGuid> excluded{ excludeRoomGuid };
    if (Room const* excludedRoom = GetRoom(excludeRoomGuid))
        if (Room const* partner = FindStairwellPartner(*excludedRoom))
            excluded.insert(partner->Guid);

    return IsRoomGraphConnectedWithout(excluded);
}

bool Housing::IsRoomGraphConnectedWithout(std::unordered_set<ObjectGuid> const& excludeRoomGuids) const
{
    // If at most one room would remain (or nothing), the graph is trivially connected
    if (_rooms.size() <= excludeRoomGuids.size() + 1)
        return true;

    // Find the BFS start: the base room, or - when the base room itself is excluded
    // (retail allows moving it) - any remaining room; a single connected component is the criterion.
    ObjectGuid baseRoomGuid = FindBaseRoomGuid();
    if (baseRoomGuid.IsEmpty())
        return false;
    if (excludeRoomGuids.count(baseRoomGuid))
    {
        for (auto const& [guid, room] : _rooms)
            if (!excludeRoomGuids.count(guid))
            {
                baseRoomGuid = guid;
                break;
            }
        if (excludeRoomGuids.count(baseRoomGuid))
            return false; // nothing remains
    }

    // Remaining rooms (the excluded set goes away as one unit)
    std::vector<Room const*> remaining;
    for (auto const& [guid, room] : _rooms)
        if (!excludeRoomGuids.count(guid))
            remaining.push_back(&room);

    // BFS from the base room through rooms whose doors meet, plus the halves of each stairwell
    std::unordered_set<ObjectGuid> visited;
    std::queue<Room const*> queue;

    visited.insert(baseRoomGuid);
    queue.push(GetRoom(baseRoomGuid));

    while (!queue.empty())
    {
        Room const* current = queue.front();
        queue.pop();
        if (!current)
            continue;

        std::vector<Room const*> neighbours;
        for (RoomDoor const& door : GetRoomDoors(*current))
            if (Room const* other = FindRoomAtDoor(remaining, *current, door))
                neighbours.push_back(other);
        if (Room const* partner = FindStairwellPartner(*current))
            neighbours.push_back(partner);

        for (Room const* neighbour : neighbours)
            if (std::find(remaining.begin(), remaining.end(), neighbour) != remaining.end() && visited.insert(neighbour->Guid).second)
                queue.push(neighbour);
    }

    // All remaining rooms must be reachable from the base room
    return visited.size() == remaining.size();
}

HousingResult Housing::ApplyRoomTheme(ObjectGuid roomGuid, uint32 themeSetId, std::vector<uint32> const& optionIds)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // Only the named slots change (a ceiling restyle recreates just that ceiling piece).
    for (uint32 componentId : optionIds)
        itr->second.ComponentThemes[componentId] = themeSetId;

    PersistRoomToDB(roomGuid, itr->second);

    // Account-level notification: theme collection update
    if (_owner->GetSession())
    {
        WorldPackets::Housing::AccountRoomThemeCollectionUpdate notif;
        notif.AddSingle(themeSetId);
        _owner->GetSession()->SendPacket(notif.Write());
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::ApplyRoomMaterial(ObjectGuid roomGuid, uint32 textureId, int32 colorOverride, std::vector<uint32> const& optionIds)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // The client names RoomComponent DB2 IDs (not RoomComponentOption IDs); only those slots change.
    for (uint32 componentId : optionIds)
        itr->second.ComponentTextures[componentId] = textureId;

    itr->second.ColorOverride = colorOverride;

    PersistRoomToDB(roomGuid, itr->second);

    // Account-level notification: material collection update
    if (_owner->GetSession())
    {
        WorldPackets::Housing::AccountRoomMaterialCollectionUpdate notif;
        notif.AddSingle(textureId);
        _owner->GetSession()->SendPacket(notif.Write());
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::SetDoorType(ObjectGuid roomGuid, uint32 doorTypeId, uint8 doorSlot)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    // doorTypeId is the door's RoomComponent ID, doorSlot the doorway variant. One doorway is shared by the two
    // rooms it joins, so the style goes to both sides.
    auto setSide = [this](Room& room, uint32 componentId, uint8 variant)
    {
        room.DoorTypeId = componentId;
        room.DoorSlot = variant;
        room.DoorTypes[componentId] = variant;
        PersistRoomToDB(room.Guid, room);
    };

    Room& room = itr->second;
    setSide(room, doorTypeId, doorSlot);

    std::vector<Room const*> rooms = GetRooms();
    for (RoomDoor const& door : GetRoomDoors(room))
    {
        if (door.ComponentId != doorTypeId || door.IsVertical())
            continue;

        uint32 otherComponentId = 0;
        if (Room const* other = FindRoomAtDoor(rooms, room, door, &otherComponentId))
            setSide(_rooms[other->Guid], otherComponentId, doorSlot);
        break;
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::SetCeilingType(ObjectGuid roomGuid, uint32 ceilingTypeId, uint8 ceilingSlot)
{
    if (IsCustomPropertyInterior())
        return HOUSING_RESULT_ROOM_UPDATE_FAILED;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return HOUSING_RESULT_ROOM_NOT_FOUND;

    itr->second.CeilingTypeId = ceilingTypeId;
    itr->second.CeilingSlot = ceilingSlot;

    PersistRoomToDB(roomGuid, itr->second);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

std::vector<Housing::Room const*> Housing::GetRooms() const
{
    std::vector<Room const*> result;
    result.reserve(_rooms.size());
    for (auto const& [guid, room] : _rooms)
        result.push_back(&room);
    return result;
}

void Housing::MoveHookFixtures(uint32 oldCompId, uint32 newCompId)
{
    auto const* oldHooks = sHousingMgr.GetHooksOnComponent(oldCompId);
    auto const* newHooks = sHousingMgr.GetHooksOnComponent(newCompId);
    if (!oldHooks || !newHooks)
        return;

    // A fixture goes to the free hook of the same fixture type closest to where it hung before (hook order differs between base styles).
    std::vector<std::pair<uint32, uint32>> moves; // old hook -> new hook
    std::unordered_set<uint32> taken;
    for (ExteriorComponentHookEntry const* oldHook : *oldHooks)
    {
        if (!oldHook || !_fixtures.contains(oldHook->ID))
            continue;

        ExteriorComponentHookEntry const* best = nullptr;
        float bestDist = std::numeric_limits<float>::max();
        for (ExteriorComponentHookEntry const* newHook : *newHooks)
        {
            if (!newHook || newHook->ExteriorComponentTypeID != oldHook->ExteriorComponentTypeID || taken.contains(newHook->ID))
                continue;
            if (newHook->ID != oldHook->ID && _fixtures.contains(newHook->ID))
                continue;

            float const dx = newHook->Position[0] - oldHook->Position[0];
            float const dy = newHook->Position[1] - oldHook->Position[1];
            float const dz = newHook->Position[2] - oldHook->Position[2];
            float const dist = dx * dx + dy * dy + dz * dz;
            if (dist < bestDist)
            {
                bestDist = dist;
                best = newHook;
            }
        }

        if (!best)
            continue;
        taken.insert(best->ID);
        if (best->ID != oldHook->ID)
            moves.emplace_back(oldHook->ID, best->ID);
    }

    uint64 const ownerGuid = GetStorageKey();
    for (auto const& [oldHookId, newHookId] : moves)
    {
        uint32 const optionId = _fixtures[oldHookId].OptionId;
        _fixtures.erase(oldHookId);
        Fixture& moved = _fixtures[newHookId];
        moved.FixturePointId = newHookId;
        moved.OptionId = optionId;

        CharacterDatabasePreparedStatement* del = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
        del->setUInt64(0, ownerGuid);
        del->setUInt32(1, oldHookId);
        CharacterDatabase.Execute(del);

        CharacterDatabasePreparedStatement* ins = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
        ins->setUInt64(0, ownerGuid);
        ins->setUInt32(1, newHookId);
        ins->setUInt32(2, optionId);
        CharacterDatabase.Execute(ins);
    }
}

void Housing::RemapFixturesForHouseSize(uint8 newSize)
{
    if (_houseGuid.IsEmpty())
        return;

    // Size lives on each ExteriorComponent, so a size change invalidates every stored root fixture.
    std::vector<std::pair<uint32, uint32>> rootMoves; // old componentID -> new componentID
    LocaleConstant const locale = sWorld->GetDefaultDbcLocale();

    for (auto const& [pointId, fixture] : _fixtures)
    {
        if (fixture.OptionId != 0)
            continue;

        ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(pointId);
        if (!comp || comp->Size == newSize)
            continue;
        if (comp->Type != HOUSING_FIXTURE_TYPE_BASE && comp->Type != HOUSING_FIXTURE_TYPE_ROOF)
            continue;
        if (_houseType != 0 && comp->HouseExteriorWmoDataID != static_cast<uint32>(_houseType))
            continue;

        uint32 newCompId = 0;
        if (comp->ParentComponentID == 0)
        {
            // Plain structural root: the same style's default at the requested size.
            newCompId = sHousingMgr.GetDefaultFixtureForType(comp->Type, comp->HouseExteriorWmoDataID, newSize);
        }
        else
        {
            // Style/color variant: keep the player's pick by matching the variant name among the new-size candidates.
            char const* oldName = comp->Name[locale];
            if (oldName)
            {
                for (ExteriorComponentEntry const* candidate : sExteriorComponentStore)
                {
                    if (!candidate || candidate->Size != newSize || candidate->Type != comp->Type
                        || uint32(candidate->HouseExteriorWmoDataID) != comp->HouseExteriorWmoDataID)
                        continue;
                    if (char const* candidateName = candidate->Name[locale];
                        candidateName && strcmp(candidateName, oldName) == 0)
                    {
                        newCompId = candidate->ID;
                        break;
                    }
                }
            }

            if (!newCompId)
                newCompId = sHousingMgr.GetDefaultFixtureForType(comp->Type, comp->HouseExteriorWmoDataID, newSize);
        }

        if (newCompId && newCompId != pointId)
            rootMoves.emplace_back(pointId, newCompId);
    }

    uint64 const ownerGuid = GetStorageKey();
    for (auto const& [oldCompId, newCompId] : rootMoves)
    {
        // Hook fixtures hang on the old root's hooks; re-key them before the root row itself moves.
        MoveHookFixtures(oldCompId, newCompId);

        // The new-size root may already be stored (kept from an earlier visit at that size): only drop the old one
        bool const targetStored = _fixtures.contains(newCompId);
        uint32 const optionId = _fixtures[oldCompId].OptionId;
        _fixtures.erase(oldCompId);

        CharacterDatabasePreparedStatement* del = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
        del->setUInt64(0, ownerGuid);
        del->setUInt32(1, oldCompId);
        CharacterDatabase.Execute(del);

        if (targetStored)
            continue;

        Fixture& moved = _fixtures[newCompId];
        moved.FixturePointId = newCompId;
        moved.OptionId = optionId;

        CharacterDatabasePreparedStatement* ins = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
        ins->setUInt64(0, ownerGuid);
        ins->setUInt32(1, newCompId);
        ins->setUInt32(2, optionId);
        CharacterDatabase.Execute(ins);
    }
}

HousingResult Housing::SelectFixtureOption(uint32 fixturePointId, uint32 optionId, std::vector<uint32>* removedHookIDs /*= nullptr*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    // Root fixture selections (optionId == 0) use componentID as fixturePointId - skip hook validation
    if (optionId != 0)
    {
        ExteriorComponentHookEntry const* hookEntry = sExteriorComponentHookStore.LookupEntry(fixturePointId);
        if (!hookEntry)
        {
            return HOUSING_RESULT_FIXTURE_NOT_FOUND;
        }

        ExteriorComponentEntry const* compEntry = sExteriorComponentStore.LookupEntry(optionId);
        if (!compEntry)
        {
            return HOUSING_RESULT_FIXTURE_NOT_FOUND;
        }

        // The hook must belong to the current house type (hooks are unique per root, so this also bounds the count).
        if (!IsCurrentTypeComponent(sExteriorComponentStore.LookupEntry(hookEntry->ExteriorComponentID)))
        {
            return HOUSING_RESULT_FIXTURE_NOT_FOUND;
        }

        if (compEntry->Type != hookEntry->ExteriorComponentTypeID)
        {
            return HOUSING_RESULT_GENERIC_FAILURE;
        }

        // Enforce one door per house; also remove any existing fixture at the target hook.
        std::vector<uint32> conflictHooks;

        if (compEntry->Type == HOUSING_FIXTURE_TYPE_DOOR)
        {
            // Doors of other house types stay: they belong to those types' stored roots.
            uint32 const hookWmo = GetHookOwnerWmo(fixturePointId);
            for (auto const& [pointId, fixture] : _fixtures)
            {
                if (pointId == fixturePointId || fixture.OptionId == 0 || GetHookOwnerWmo(pointId) != hookWmo)
                    continue;
                ExteriorComponentEntry const* existingComp = sExteriorComponentStore.LookupEntry(fixture.OptionId);
                if (existingComp && existingComp->Type == HOUSING_FIXTURE_TYPE_DOOR)
                {
                    conflictHooks.push_back(pointId);
                }
            }
        }

        // If the target hook already has a different fixture, remove it
        auto existingAtHook = _fixtures.find(fixturePointId);
        if (existingAtHook != _fixtures.end() && existingAtHook->second.OptionId != 0
            && existingAtHook->second.OptionId != optionId)
        {
            conflictHooks.push_back(fixturePointId);
        }

        for (uint32 conflictHookId : conflictHooks)
        {
            _fixtures.erase(conflictHookId);
            CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
            stmt->setUInt64(0, GetStorageKey());
            stmt->setUInt32(1, conflictHookId);
            CharacterDatabase.Execute(stmt);
            if (_fixtureWeightUsed > 0)
                --_fixtureWeightUsed;

            // Signal the removed hookID to the caller for mesh despawning
            if (removedHookIDs)
                removedHookIDs->push_back(conflictHookId);
        }
    }
    else
    {
        // Root fixture (optionId == 0): remove any existing root of the same type and house type.
        ExteriorComponentEntry const* newComp = sExteriorComponentStore.LookupEntry(fixturePointId);
        if (newComp)
        {
            uint8 newType = newComp->Type;
            std::vector<uint32> toRemove;
            for (auto const& [pointId, fixture] : _fixtures)
            {
                if (fixture.OptionId != 0 || pointId == fixturePointId)
                    continue;
                ExteriorComponentEntry const* oldComp = sExteriorComponentStore.LookupEntry(fixture.FixturePointId);
                // Roots of other house types stay stored: switching back to that type restores them.
                if (oldComp && oldComp->Type == newType && oldComp->HouseExteriorWmoDataID == newComp->HouseExteriorWmoDataID)
                {
                    toRemove.push_back(pointId);
                }
            }
            for (uint32 oldKey : toRemove)
            {
                _fixtures.erase(oldKey);
                CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
                stmt->setUInt64(0, GetStorageKey());
                stmt->setUInt32(1, oldKey);
                CharacterDatabase.Execute(stmt);
                if (_fixtureWeightUsed > 0)
                    --_fixtureWeightUsed;

                // Fixtures hang on the old root's hooks; move each to the new root's hook of the same type and rank.
                MoveHookFixtures(oldKey, fixturePointId);
            }
        }
    }

    bool isNew = _fixtures.find(fixturePointId) == _fixtures.end();

    // Enforce fixture budget for new fixtures
    uint32 const fixtureWeightCost = 1;
    if (isNew)
    {
        if (_fixtureWeightUsed + fixtureWeightCost > GetMaxFixtureBudget())
            return HOUSING_RESULT_GENERIC_FAILURE;
        _fixtureWeightUsed += fixtureWeightCost;
    }

    Fixture& fixture = _fixtures[fixturePointId];
    fixture.FixturePointId = fixturePointId;
    fixture.OptionId = optionId;

    // Immediate persist
    if (!isNew)
        PersistFixtureToDB(fixturePointId, optionId);
    else
    {
        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
        uint8 index = 0;
        stmt->setUInt64(index++, GetStorageKey());
        stmt->setUInt32(index++, fixturePointId);
        stmt->setUInt32(index++, optionId);
        CharacterDatabase.Execute(stmt);
    }

    // Account-level notification: fixture collection update
    if (isNew && _owner->GetSession())
    {
        WorldPackets::Housing::AccountExteriorFixtureCollectionUpdate notif;
        notif.AddSingle(optionId);
        _owner->GetSession()->SendPacket(notif.Write());
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::RemoveFixture(uint32 componentID, uint32* outHookID /*= nullptr*/)
{
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    // Try direct key lookup first (covers core fixtures where key == componentID)
    auto itr = _fixtures.find(componentID);

    // If not found by key, search by OptionId (for hook-based fixtures, key=hookID, OptionId=componentID)
    if (itr == _fixtures.end())
    {
        for (auto it = _fixtures.begin(); it != _fixtures.end(); ++it)
        {
            if (it->second.OptionId == componentID)
            {
                itr = it;
                break;
            }
        }
    }

    if (itr == _fixtures.end())
        return HOUSING_RESULT_FIXTURE_NOT_FOUND;

    uint32 hookID = itr->first; // the key is either hookID or componentID for core fixtures
    if (outHookID)
        *outHookID = hookID;

    _fixtures.erase(itr);

    // Immediate persist - delete single fixture from DB
    {
        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_FIXTURE_SINGLE);
        stmt->setUInt64(0, GetStorageKey());
        stmt->setUInt32(1, hookID);
        CharacterDatabase.Execute(stmt);
    }

    // Refund fixture budget
    uint32 const fixtureWeightCost = 1;
    if (_fixtureWeightUsed >= fixtureWeightCost)
        _fixtureWeightUsed -= fixtureWeightCost;

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

std::vector<Housing::Fixture const*> Housing::GetFixtures() const
{
    std::vector<Fixture const*> result;
    result.reserve(_fixtures.size());
    for (auto const& [pointId, fixture] : _fixtures)
        result.push_back(&fixture);
    return result;
}

std::unordered_map<uint32, uint32> Housing::GetFixtureOverrideMap() const
{
    // Hook-based fixture selections; root overrides come from GetRootComponentOverrides().
    std::unordered_map<uint32, uint32> result;

    for (auto const& [pointId, fixture] : _fixtures)
    {
        if (fixture.OptionId != 0)
            result[fixture.FixturePointId] = fixture.OptionId;
    }
    return result;
}

std::unordered_map<uint8, uint32> Housing::GetRootComponentOverrides() const
{
    // Player-selected structural roots (Base/Roof, OptionId == 0), only for the current house type.
    std::unordered_map<uint8, uint32> result;

    for (auto const& [pointId, fixture] : _fixtures)
    {
        if (fixture.OptionId != 0)
            continue;

        ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fixture.FixturePointId);
        if (!comp)
            continue;

        if (comp->Type != HOUSING_FIXTURE_TYPE_BASE && comp->Type != HOUSING_FIXTURE_TYPE_ROOF)
            continue;
        if (_houseType != 0 && comp->HouseExteriorWmoDataID != static_cast<uint32>(_houseType))
            continue;

        result[comp->Type] = fixture.FixturePointId;
    }

    return result;
}

uint32 Housing::GetCoreExteriorComponentID() const
{
    // The core fixture is the primary root selected via SetCoreFixture (OptionId == 0).
    for (auto const& [pointId, fixture] : _fixtures)
    {
        if (fixture.OptionId == 0)
        {
            ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fixture.FixturePointId);
            // Only a fixture of the current house type counts; a previous type's must not override the new default.
            if (comp && comp->ParentComponentID == 0 && (_houseType == 0 || comp->HouseExteriorWmoDataID == _houseType))
                return fixture.FixturePointId;
        }
    }
    // No explicit core fixture set - find first default root component for this house's WMO data ID.
    if (_houseType > 0)
    {
        auto const* roots = sHousingMgr.GetRootComponentsForWmoData(static_cast<uint32>(_houseType));
        if (roots)
        {
            uint32 fallbackComp = 0;
            for (uint32 compID : *roots)
            {
                ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(compID);
                if (!comp)
                    continue;
                if (!fallbackComp)
                    fallbackComp = compID;
                if (comp->Flags & 0x1) // IsDefault
                    return compID;
            }
            if (fallbackComp)
                return fallbackComp;
        }
        TC_LOG_ERROR("housing", "Housing::GetCoreExteriorComponentID: No root component found for houseType={}", _houseType);
    }
    else
    {
        TC_LOG_ERROR("housing", "Housing::GetCoreExteriorComponentID: No fixtures and houseType=0 - cannot determine base component");
    }
    return 0;
}

bool Housing::NativeStockReady() const
{
    return _nativeStockLoaded && NativeDyes::Usable();
}

bool Housing::TracksNativeDyes() const
{
    // Keep existing variants usable after disabling new purchases.
    return NativeDyes::Enabled() || _nativeDyeHistory || !_nativeStock.Empty();
}

bool Housing::NativeMutationBlocked() const
{
    return (!_propertyId && sHousingMgr.IsOwnerChanging(_ownerGuid)) || !NativeStockReady()
        || NativeDyes::Pending(*this) || NativeDyes::Saving(*this, _nativeBatch);
}

Housing::NativeBatch::NativeBatch(Housing& house)
{
    if (house.TracksNativeDyes() && !house._nativeBatch)
    {
        _house = &house;
        house._nativeBatch = CharacterDatabase.BeginTransaction();
        NativeDyes::TrackSave(house, house._nativeBatch);
    }
}

Housing::NativeBatch::~NativeBatch()
{
    if (!_house)
        return;
    auto trans = std::move(_house->_nativeBatch);
    for (uint32 entry : _house->_nativeEntries)
        NativeDyes::Save(trans, { bool(_house->_propertyId), _house->GetStorageKey() }, _house->_nativeStock, entry);
    _house->_nativeEntries.clear();
    if (trans->GetSize())
        CharacterDatabase.CommitTransaction(trans);
}

ObjectGuid Housing::NativeGuid(uint32 entry, uint32 slot) const
{
    static_assert(STORAGE_GUID_ENTRY_SCALE == NativeDyes::Stock::SlotLimit);
    static_assert(STORAGE_GUID_OWNER_SCALE / STORAGE_GUID_ENTRY_SCALE == NativeDyes::Stock::EntryLimit);
    uint64 const id = GetCatalogGuidBase() + uint64(entry) * STORAGE_GUID_ENTRY_SCALE + slot;
    return ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, entry, id);
}

std::optional<uint32> Housing::NativeSlot(ObjectGuid guid, uint32 entry, bool placed) const
{
    if (!entry || entry >= NativeDyes::Stock::EntryLimit)
        return std::nullopt;
    uint64 const start = GetCatalogGuidBase() + uint64(entry) * STORAGE_GUID_ENTRY_SCALE;
    uint64 const id = guid.GetRawValue(0);
    if (id >= start && id - start < STORAGE_GUID_ENTRY_SCALE && guid == NativeGuid(entry, uint32(id - start)))
        return uint32(id - start);

    // Character houses historically persist only the low 40 bits. Reserve
    // those slots after reload too, but never accept a truncated client GUID.
    if (placed && !_propertyId && id == guid.GetCounter())
    {
        uint64 const slot = (id - start) & 0xFFFFFFFFFFULL;
        if (slot < STORAGE_GUID_ENTRY_SCALE && guid.GetRawValue(1) == NativeGuid(entry, uint32(slot)).GetRawValue(1))
            return uint32(slot);
    }
    return std::nullopt;
}

std::set<uint32> Housing::NativePlacedSlots(uint32 entry) const
{
    std::set<uint32> result;
    for (auto const& [guid, decor] : _placedDecor)
        if (decor.DecorEntryId == entry)
            if (auto slot = NativeSlot(guid, entry, true))
                result.insert(*slot);
    return result;
}

bool Housing::ValidateNativeStock() const
{
    for (auto const& [entry, slots] : _nativeStock.All())
        if (!_catalog.contains(entry))
            return false;
    for (auto const& [entry, stock] : _catalog)
        if (!_nativeStock.Valid(entry, stock.Count, NativePlacedSlots(entry)))
            return false;
    return true;
}

NativeDyes::Copy Housing::NativeCopy(CatalogEntry const& entry, uint32 slot) const
{
    auto const& copies = _nativeStock.Get(entry.DecorEntryId);
    if (auto it = copies.find(slot); it != copies.end())
        return it->second;
    return { entry.SourceType, entry.SourceValue, {} };
}

HousingResult Housing::TakeNativeCopy(ObjectGuid guid, CatalogEntry const& entry, NativeDyes::Copy& copy)
{
    copy = { entry.SourceType, entry.SourceValue, {} };
    if (!TracksNativeDyes())
        return HOUSING_RESULT_SUCCESS;
    auto const slot = NativeSlot(guid, entry.DecorEntryId);
    uint64 const dbId = GetDecorDbId(guid);
    if (!slot || !dbId || std::ranges::any_of(_placedDecor,
        [&](auto const& pair) { return GetDecorDbId(pair.first) == dbId; }))
        return HOUSING_RESULT_INVALID_DECOR_ITEM;
    auto const free = _nativeStock.Free(entry.DecorEntryId, entry.Count, NativePlacedSlots(entry.DecorEntryId));
    if (!std::ranges::binary_search(free, *slot))
        return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
    if (auto stored = _nativeStock.Take(entry.DecorEntryId, *slot))
    {
        copy = std::move(*stored);
        _nativeDyeHistory = true;
    }
    return HOUSING_RESULT_SUCCESS;
}

void Housing::PublishNativeStock(CatalogEntry const& entry)
{
    Battlenet::Account& account = _owner->GetSession()->GetBattlenetAccount();
    uint32 const id = entry.DecorEntryId;
    for (uint32 slot : _nativeStock.Free(id, entry.Count, NativePlacedSlots(id)))
    {
        ObjectGuid const guid = NativeGuid(id, slot);
        auto const copy = NativeCopy(entry, slot);
        account.SetHousingDecorStorageEntry(guid, ObjectGuid::Empty, copy.SourceType, copy.SourceValue);
        account.SetHousingDecorDyeSlots(guid, copy.Dyes);
    }
}

void Housing::PublishNativeDyes(ObjectGuid guid, std::array<uint32, MAX_HOUSING_DYE_SLOTS> const& dyes)
{
    auto it = _placedDecor.find(guid);
    if (it == _placedDecor.end() || HomeGuard::Managed(*this, guid))
        return;
    it->second.DyeSlots = dyes;
    _nativeDyeHistory = true;
    if (_owner && _owner->IsInWorld() && _owner->GetSession() && _owner->GetHousing() == this)
    {
        _owner->GetSession()->GetBattlenetAccount().SetHousingDecorDyeSlots(guid, dyes);
        SyncUpdateFields();
    }
}

ObjectGuid Housing::MintStorageDecorVariant(uint32 entry, HousingResult& result, std::array<uint32, MAX_HOUSING_DYE_SLOTS> const& dyes)
{
    result = HOUSING_RESULT_INVALID_INTERACTION;
    if (!NativeStockReady() || !TracksNativeDyes())
        return ObjectGuid::Empty;
    result = HOUSING_RESULT_HOUSE_NOT_FOUND;
    if (_houseGuid.IsEmpty())
        return ObjectGuid::Empty;
    result = HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
    auto it = _catalog.find(entry);
    if (it == _catalog.end())
        return ObjectGuid::Empty;

    // A blueprint can fall back to an unpainted copy. Never spend a different
    // palette for a requested variant, or any palette for a deferred reward.
    ObjectGuid base;
    for (uint32 slot : _nativeStock.Free(entry, it->second.Count, NativePlacedSlots(entry)))
    {
        auto const copy = NativeCopy(it->second, slot);
        if (copy.Dyes == dyes)
        {
            result = HOUSING_RESULT_SUCCESS;
            return NativeGuid(entry, slot);
        }
        if (base.IsEmpty() && copy.Dyes == std::array<uint32, MAX_HOUSING_DYE_SLOTS>{})
            base = NativeGuid(entry, slot);
    }
    if (!base.IsEmpty())
        result = HOUSING_RESULT_SUCCESS;
    return base;
}

HousingResult Housing::AddToCatalog(uint32 decorEntryId, uint8 sourceType, std::string sourceValue)
{
    if (!NativeStockReady() || (!_propertyId && sHousingMgr.IsOwnerChanging(_ownerGuid)))
        return HOUSING_RESULT_DB_ERROR;
    if (_propertyId && sourceValue == RpsCollection::HomeScene::Source)
        return HOUSING_RESULT_INVALID_DECOR_ITEM;

    if (IsCustomPropertyInterior() && IsStarterDoorDecor(decorEntryId))
        return HOUSING_RESULT_INVALID_DECOR_ITEM;

    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    // "First time" is exactly "no row existed before this add" (CriteriaType::CollectUniqueDecor 272).
    bool const firstTimeAcquired = !_catalog.contains(decorEntryId);
    bool const track = TracksNativeDyes();
    if (track && !_nativeBatch)
        return NativeDyes::QueueGrant(*this, decorEntryId, sourceType, std::move(sourceValue));
    if (track)
    {
        auto const& placed = NativePlacedSlots(decorEntryId);
        uint32 const count = firstTimeAcquired ? 0 : _catalog.at(decorEntryId).Count;
        if (count >= NativeDyes::Stock::SlotLimit || !_nativeStock.Valid(decorEntryId, count + 1, placed)
            || sourceValue == RpsCollection::HomeScene::Source)
            return HOUSING_RESULT_INVALID_DECOR_ITEM;
        // Stock without an override inherits the aggregate's source. Do not
        // change it under existing copies when a new source is acquired.
        if (!firstTimeAcquired && (sourceType != _catalog.at(decorEntryId).SourceType
            || sourceValue != _catalog.at(decorEntryId).SourceValue))
        {
            auto const free = _nativeStock.Free(decorEntryId, count, placed);
            uint32 slot = 0;
            while (placed.contains(slot) || std::ranges::binary_search(free, slot))
                ++slot;
            if (!_nativeStock.Put(decorEntryId, slot, { sourceType, sourceValue, {} }))
                return HOUSING_RESULT_INVALID_DECOR_ITEM;
        }
    }

    CatalogEntry& entry = _catalog[decorEntryId];
    entry.DecorEntryId = decorEntryId;
    entry.Count++;
    if ((!track || firstTimeAcquired) && (sourceType != DECOR_SOURCE_STANDARD || !sourceValue.empty()))
    {
        entry.SourceType = sourceType;
        entry.SourceValue = std::move(sourceValue);
    }

    // Persist to DB immediately (crash safety); REPLACE INTO handles both first-add and count-increment.
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_REP_CHARACTER_HOUSING_CATALOG);
    stmt->setUInt64(0, GetStorageKey());
    stmt->setUInt32(1, decorEntryId);
    stmt->setUInt32(2, entry.Count);
    stmt->setUInt8(3, entry.SourceType);
    stmt->setString(4, entry.SourceValue);
    if (_nativeBatch)
    {
        _nativeBatch->Append(stmt);
        _nativeEntries.insert(decorEntryId);
    }
    else
        CharacterDatabase.Execute(stmt);
    if (_nativeDraft)
        return HOUSING_RESULT_SUCCESS;

    // CriteriaType::CollectUniqueDecor (272) - counted once per distinct HouseDecor entry ever acquired.
    if (firstTimeAcquired)
        _owner->UpdateCriteria(CriteriaType::CollectUniqueDecor, decorEntryId);

    // Storage truth travels ONLY through the FHousingStorage_C fragment; a DECOR_ADD_TO_HOUSE_CHEST
    // response here would double-count every acquisition.

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

HousingResult Housing::RemoveFromCatalog(uint32 decorEntryId)
{
    if (NativeMutationBlocked())
        return HOUSING_RESULT_INVALID_INTERACTION;
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _catalog.find(decorEntryId);
    if (itr == _catalog.end() || itr->second.Count == 0)
        return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;

    // This API has no GUID and must never implicitly discard a saved variant.
    if (itr->second.Count <= _nativeStock.Get(decorEntryId).size())
        return HOUSING_RESULT_INVALID_INTERACTION;
    itr->second.Count--;
    if (itr->second.Count == 0)
        _catalog.erase(itr);

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

void Housing::ReturnStorageEntryToAccount(uint32 decorEntryId, uint8 sourceType, std::string const& sourceValue)
{
    if (!_owner || !_owner->GetSession() || (_propertyId && sourceValue == RpsCollection::HomeScene::Source))
        return;

    // The catalog copy already exists (the refund incremented it); only its storage
    // representation is minted here, inside the owner's synthetic GUID band.
    HousingResult mintResult = HOUSING_RESULT_SUCCESS;
    ObjectGuid stockGuid = MintStorageDecorInstance(decorEntryId, mintResult);
    if (mintResult != HOUSING_RESULT_SUCCESS)
        return;

    _owner->GetSession()->GetBattlenetAccount().SetHousingDecorStorageEntry(stockGuid, ObjectGuid::Empty, sourceType, sourceValue);
}

ObjectGuid Housing::MintStorageDecorInstance(uint32 decorEntryId, HousingResult& result)
{
    if (!NativeStockReady() || TracksNativeDyes())
    {
        ObjectGuid const base = MintStorageDecorVariant(decorEntryId, result, {});
        if (result != HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE)
            return base;
        if (auto const& copies = _nativeStock.Get(decorEntryId); !copies.empty())
        {
            result = HOUSING_RESULT_SUCCESS;
            return NativeGuid(decorEntryId, copies.begin()->first);
        }
        return ObjectGuid::Empty;
    }
    result = HOUSING_RESULT_SUCCESS;

    if (_houseGuid.IsEmpty())
    {
        result = HOUSING_RESULT_HOUSE_NOT_FOUND;
        return ObjectGuid::Empty;
    }

    uint32 placedOfType = 0;
    for (auto const& [guid, decor] : _placedDecor)
        if (decor.DecorEntryId == decorEntryId)
            ++placedOfType;

    auto itr = _catalog.find(decorEntryId);
    if (itr == _catalog.end() || !itr->second.Count || (!_propertyId && itr->second.Count <= placedOfType))
    {
        result = HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
        return ObjectGuid::Empty;
    }

    // Must reuse the synthetic band PopulateOwnStorageEntries emits, or the client's Decor map accumulates it forever.
    uint64 const catalogGuidBase = GetCatalogGuidBase();
    for (uint32 i = 0; i < itr->second.Count + (_propertyId ? placedOfType : 0); ++i)
    {
        ObjectGuid candidate = ObjectGuid::Create<HighGuid::Housing>(
            /*subType*/ 1,
            /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
            /*arg2*/ decorEntryId,
            catalogGuidBase + uint64(decorEntryId) * STORAGE_GUID_ENTRY_SCALE + i);
        if (!_placedDecor.contains(candidate))
        {
            TC_LOG_ERROR("housing", "[StorageFlow] mint: housing {} owner {} entry {} -> guid {} (Count={} placed={})",
                (void*)this, _ownerGuid.ToString(), decorEntryId, candidate.ToString(), itr->second.Count, placedOfType);
            return candidate;
        }
    }

    // Unreachable when Count > placedOfType, kept as a safe fallback.
    result = HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
    return ObjectGuid::Empty;
}

HousingResult Housing::DestroyAllCopies(uint32 decorEntryId)
{
    if (NativeMutationBlocked() || !_nativeStock.Get(decorEntryId).empty())
        return HOUSING_RESULT_INVALID_INTERACTION;
    if (_houseGuid.IsEmpty())
        return HOUSING_RESULT_HOUSE_NOT_FOUND;

    auto itr = _catalog.find(decorEntryId);
    if (itr == _catalog.end())
        return HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;

    if (HomeGuard::Pending(*this))
        return HOUSING_RESULT_TOO_MANY_REQUESTS;
    if (_propertyId)
        for (auto const& [guid, decor] : _placedDecor)
            if (decor.DecorEntryId == decorEntryId && HomeGuard::Managed(*this, guid))
                return HOUSING_RESULT_INVALID_INTERACTION;

    _catalog.erase(itr);

    // Also remove all placed decor of this entry
    std::vector<ObjectGuid> removedGuids;
    for (auto it = _placedDecor.begin(); it != _placedDecor.end(); )
    {
        if (it->second.DecorEntryId == decorEntryId)
        {
            removedGuids.push_back(it->first);
            it = _placedDecor.erase(it);
        }
        else
            ++it;
    }

    // Remove from account decor storage UpdateField (only if storage is populated)
    if (_storagePopulated && _owner->GetSession() && !removedGuids.empty())
    {
        Battlenet::Account& account = _owner->GetSession()->GetBattlenetAccount();
        for (ObjectGuid const& guid : removedGuids)
            account.RemoveHousingDecorStorageEntry(guid);
    }

    SyncUpdateFields();
    return HOUSING_RESULT_SUCCESS;
}

std::vector<Housing::CatalogEntry const*> Housing::GetCatalogEntries() const
{
    std::vector<CatalogEntry const*> result;
    result.reserve(_catalog.size());
    for (auto const& [entryId, entry] : _catalog)
        result.push_back(&entry);
    return result;
}

void Housing::SetLevel(uint32 level)
{
    level = std::clamp(level, 1u, MAX_HOUSE_LEVEL);
    if (level == _level)
        return;

    _level = level;

    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_LEVEL_FAVOR);
    stmt->setUInt32(0, _level);
    stmt->setUInt32(1, _favor);
    stmt->setUInt64(2, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
    SendLevelFavorUpdate(int32(_level), -1);
}

void Housing::AddLevel(uint32 amount)
{
    uint32 newLevel = std::min(_level + amount, MAX_HOUSE_LEVEL);
    if (newLevel == _level)
        return;

    uint32 const oldLevel = _level;
    _level = newLevel;

    // Persist level/favor to DB immediately
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_LEVEL_FAVOR);
    stmt->setUInt32(0, _level);
    stmt->setUInt32(1, _favor);
    stmt->setUInt64(2, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    RecalculateBudgets();
    SyncUpdateFields();

    GrantLevelAwards(oldLevel + 1, _level);

    _owner->UpdateHousingLevelFavor(_houseGuid, _level, _favor);
    SendLevelFavorUpdate(int32(_level), -1);
}

void Housing::AddFavor(uint64 amount, HousingFavorUpdateSource /*source*/ /*= HOUSING_FAVOR_SOURCE_UNKNOWN*/, bool emitUpdate /*= true*/)
{
    _favor64 += amount;
    _favor = static_cast<uint32>(std::min<uint64>(_favor64, std::numeric_limits<uint32>::max()));

    // Persist level/favor to DB immediately
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_LEVEL_FAVOR);
    stmt->setUInt32(0, _level);
    stmt->setUInt32(1, _favor);
    stmt->setUInt64(2, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
    _owner->UpdateHousingLevelFavor(_houseGuid, _level, _favor);

    if (emitUpdate)
        SendLevelFavorUpdate(-1, int32(_favor));
}

void Housing::GrantLevelAwards(uint32 fromLevel, uint32 toLevel, bool force /*= false*/)
{
    // HouseLevelData.QuestID is a hidden award quest whose RewardSpell grants the room/decor for the level.
    for (uint32 level = std::max<uint32>(fromLevel, 2); level <= toLevel; ++level)
    {
        uint32 const questId = sHousingMgr.GetQuestForLevel(level);
        if (!questId)
            continue;

        // force re-grants past the one-per-account marker
        if (!force && _owner->IsQuestRewarded(questId))
            continue;

        Quest const* quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
            continue;

        if (quest->GetRewSpell())
            _owner->CastSpell(_owner, quest->GetRewSpell(), true);
        _owner->SetRewardedQuest(questId);
    }
}

void Housing::SendLevelFavorUpdate(int32 level, int32 favor) const
{
    if (!_owner || !_owner->GetSession())
        return;

    // Header Result 0 / 0xFFFFFFFF / 0xFFFFFFFF; per house HouseLevel and FavorValue, -1 = unchanged.
    WorldPackets::Housing::HousingSvcsUpdateHousesLevelFavor update;
    update.Result = 0;
    update.ChangeAmount = 0xFFFFFFFF;
    update.Reason = 0xFFFFFFFF;
    auto& house = update.Houses.emplace_back();
    house.HouseGUID = _houseGuid;
    house.HouseLevel = level;
    house.FavorValue = favor;
    _owner->SendDirectMessage(update.Write());
}

uint32 Housing::GetMaxInteriorDecorBudget() const
{
    return sHousingMgr.GetInteriorDecorBudgetForLevel(_level);
}

uint32 Housing::GetMaxExteriorDecorBudget() const
{
    return sHousingMgr.GetExteriorDecorBudgetForLevel(_level);
}

uint32 Housing::GetMaxRoomBudget() const
{
    return sHousingMgr.GetRoomBudgetForLevel(_level);
}

uint32 Housing::GetMaxFixtureBudget() const
{
    return sHousingMgr.GetFixtureBudgetForLevel(_level);
}

Position Housing::GetDecorPlacementAnchor(ObjectGuid roomGuid) const
{
    if (IsCustomPropertyInterior())
        return _propertyEntry;

    if (!IsExteriorDecorPlacement(roomGuid))
    {
        if (NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID))
            return Position(interior->Origin[0], interior->Origin[1], interior->Origin[2]);
        return Position();
    }

    return _owner ? _owner->GetPosition() : Position();
}

HousingResult Housing::CheckInteriorDecorBounds(ObjectGuid roomGuid, float x, float y, float z) const
{
    if (_propertyId && (IsExteriorDecorPlacement(roomGuid) || !_rooms.contains(roomGuid)))
        return HOUSING_RESULT_ROOM_NOT_FOUND;
    if (IsCustomPropertyInterior())
        return IsInsidePropertyInterior(Position(x, y, z)) ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

    if (IsExteriorDecorPlacement(roomGuid) || _rooms.empty())
        return HOUSING_RESULT_SUCCESS;

    NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID);
    if (!interior)
        return HOUSING_RESULT_SUCCESS;

    // Room placement as in HouseInteriorMap::SpawnRoomMeshObjects; the tolerance covers wall decor on the wall plane.
    constexpr float FLOOR_HEIGHT = 12.0f;
    constexpr float TOLERANCE = 0.5f;
    constexpr float QUARTER_TURN = 1.57079632679f;
    Position const decorPos(x, y, z);
    bool anyBounds = false;
    for (auto const& [guid, room] : _rooms)
    {
        HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
        RoomWmoDataEntry const* bounds = roomData && roomData->RoomWmoDataID
            ? sRoomWmoDataStore.LookupEntry(roomData->RoomWmoDataID) : nullptr;
        if (!bounds)
            continue;

        anyBounds = true;
        Position const roomPos(interior->Origin[0] + float(room.GridX), interior->Origin[1] + float(room.GridY),
            interior->Origin[2] + float(room.FloorIndex) * FLOOR_HEIGHT, float(room.Orientation) * QUARTER_TURN);
        Position const local = HousingWorldToRoomLocal(roomPos, decorPos);
        if (local.GetPositionX() >= bounds->BoundingBoxMinX - TOLERANCE && local.GetPositionX() <= bounds->BoundingBoxMaxX + TOLERANCE
            && local.GetPositionY() >= bounds->BoundingBoxMinY - TOLERANCE && local.GetPositionY() <= bounds->BoundingBoxMaxY + TOLERANCE
            && local.GetPositionZ() >= bounds->BoundingBoxMinZ - TOLERANCE && local.GetPositionZ() <= bounds->BoundingBoxMaxZ + TOLERANCE)
            return HOUSING_RESULT_SUCCESS;
    }

    return anyBounds ? HOUSING_RESULT_BOUNDS_FAILURE_ROOM : HOUSING_RESULT_SUCCESS;
}


ObjectGuid Housing::FindRoomGuidAtPosition(float x, float y, float z) const
{
    if (IsCustomPropertyInterior())
        return IsInsidePropertyInterior(Position(x, y, z)) ? GetEntryHallRoomGuid() : ObjectGuid::Empty;

    NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID);
    if (!interior)
        return ObjectGuid::Empty;

    constexpr float TOLERANCE = 1.0f;
    for (auto const& [guid, room] : _rooms)
    {
        HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
        RoomWmoDataEntry const* bounds = roomData && roomData->RoomWmoDataID
            ? sRoomWmoDataStore.LookupEntry(roomData->RoomWmoDataID) : nullptr;
        if (!bounds)
            continue;

        constexpr float QUARTER_TURN = 1.57079632679f;
        Position const roomPos(interior->Origin[0] + float(room.GridX), interior->Origin[1] + float(room.GridY),
            interior->Origin[2] + float(room.FloorIndex) * 12.0f, float(room.Orientation) * QUARTER_TURN);
        Position const local = HousingWorldToRoomLocal(roomPos, Position(x, y, z));
        if (local.GetPositionX() >= bounds->BoundingBoxMinX - TOLERANCE && local.GetPositionX() <= bounds->BoundingBoxMaxX + TOLERANCE
            && local.GetPositionY() >= bounds->BoundingBoxMinY - TOLERANCE && local.GetPositionY() <= bounds->BoundingBoxMaxY + TOLERANCE
            && local.GetPositionZ() >= bounds->BoundingBoxMinZ - TOLERANCE && local.GetPositionZ() <= bounds->BoundingBoxMaxZ + TOLERANCE)
            return guid;
    }

    return ObjectGuid::Empty;
}

bool Housing::IsExteriorDecorPlacement(ObjectGuid roomGuid)
{
    // No room -> yard/exterior placement.
    if (roomGuid.IsEmpty())
        return true;

    // The plot's base room identity: retail always sends this RoomGuid for exterior decor.
    return roomGuid.GetHigh() == HighGuid::Housing
        && uint32((roomGuid.GetRawValue(1) >> 53) & 0x1F) == 2
        && uint32(roomGuid.GetRawValue(1) & 0xFFFFFFFFULL) == sHousingMgr.GetBaseRoomEntryId();
}

HousingResult Housing::CheckLightOverlap(uint32 decorEntryId, float x, float y, float z,
    bool isExterior, ObjectGuid excludeGuid /*= ObjectGuid::Empty*/) const
{
    // Only exterior Lighting-category decor participates; non-lights and interior placements pass through.
    if (!isExterior || !sHousingMgr.IsLightingDecor(decorEntryId))
        return HOUSING_RESULT_SUCCESS;

    float const radiusSq = HOUSING_LIGHT_OVERLAP_RADIUS * HOUSING_LIGHT_OVERLAP_RADIUS;
    for (auto const& [guid, decor] : _placedDecor)
    {
        if (guid == excludeGuid)
            continue;
        // Compare only against other EXTERIOR lights.
        if (!IsExteriorDecorPlacement(decor.RoomGuid))
            continue;
        if (!sHousingMgr.IsLightingDecor(decor.DecorEntryId))
            continue;

        float const dx = decor.PosX - x;
        float const dy = decor.PosY - y;
        float const dz = decor.PosZ - z;
        if ((dx * dx + dy * dy + dz * dz) < radiusSq)
            return HOUSING_RESULT_INVALID_LIGHT_OVERLAP;
    }
    return HOUSING_RESULT_SUCCESS;
}

void Housing::RecalculateBudgets()
{
    _interiorDecorWeightUsed = 0;
    _exteriorDecorWeightUsed = 0;
    _roomWeightUsed = 0;
    _fixtureWeightUsed = 0;

    // Sum WeightCost of all placed decor, routing to interior or exterior budget
    for (auto const& [guid, decor] : _placedDecor)
    {
        uint32 weightCost = sHousingMgr.GetDecorWeightCost(decor.DecorEntryId);
        if (IsExteriorDecorPlacement(decor.RoomGuid))
            _exteriorDecorWeightUsed += weightCost;
        else
            _interiorDecorWeightUsed += weightCost;
    }

    // Sum WeightCost of all placed rooms
    for (auto const& [guid, room] : _rooms)
    {
        uint32 weightCost = GetRoomWeightCost(room.RoomEntryId, room.GridX, room.GridY, room.FloorIndex, guid);
        _roomWeightUsed += weightCost;
    }
}

void Housing::SyncUpdateFields()
{
    if (_propertyId && (!_owner || _owner->GetHousing() != this))
        return;

    if (!_owner || !_owner->GetSession())
        return;

    // The world editor temporarily owns the session's single Housing/3
    // entity. Native rewards remain persisted and are projected on exit.
    if (_owner->m_playerHouseInfoComponentData.has_value()
        && RpsWorldDecor::Plot::IsSynthetic(*_owner->m_playerHouseInfoComponentData->CurrentHouse))
        return;

    // FHousingPlayerHouse_C belongs on the Housing/3 entity, NOT the BNetAccount entity.
    HousingPlayerHouseEntity& houseEntity = _owner->GetSession()->GetHousingPlayerHouseEntity();
    // The session's house entity is this character's house (retail: the Horde character gets its Horde house GUID)
    if (houseEntity.GetGUID() != _houseGuid)
        houseEntity.SetGuid(_houseGuid);
    houseEntity.SetBnetAccount(_owner->GetSession()->GetBattlenetAccountGUID());
    houseEntity.SetCosmeticOwner(_ownerGuid);
    houseEntity.SetEntityGUID(_houseGuid);
    // HouseType and HouseSize are NOT part of this fragment (IDA-verified).
    houseEntity.SetPlotIndex(static_cast<int32>(_plotIndex));
    houseEntity.SetLevel(_level);
    houseEntity.SetFavor(_favor64);
    // Send MAX budgets - the client computes remaining locally by summing placed decor weight.
    houseEntity.SetBudgets(
        GetMaxInteriorDecorBudget(),
        GetMaxExteriorDecorBudget(),
        GetMaxRoomBudget(),
        GetMaxFixtureBudget()
    );
}

Housing::PlacedDecor const* Housing::EnsureStarterDoorPlaced()
{
    if (IsCustomPropertyInterior())
        return nullptr;

    for (auto const& [decorGuid, decor] : _placedDecor)
        if (IsStarterDoorDecor(decor.DecorEntryId))
            return nullptr;

    uint32 const doorDecorId = GetNeighborhoodFaction() == NEIGHBORHOOD_FACTION_HORDE
        ? STARTER_DOOR_DECOR_ID_HORDE : STARTER_DOOR_DECOR_ID_ALLIANCE;

    Room const* entryRoom = nullptr;
    for (auto const& [guid, room] : _rooms)
        if (room.SlotIndex == 0)
        {
            entryRoom = &room;
            break;
        }

    NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID);
    if (!entryRoom || !interior)
    {
        TC_LOG_ERROR("housing", "StarterDoor: entry hall or interior data missing for house {} (entryRoom={})",
            _houseGuid.ToString(), entryRoom ? "yes" : "no");
        return nullptr;
    }

    // Default spot: the entry hall's door wall, in the room's current frame.
    constexpr float QUARTER_TURN = 1.57079632679f;
    Position const roomPos(interior->Origin[0] + float(entryRoom->GridX), interior->Origin[1] + float(entryRoom->GridY),
        interior->Origin[2] + float(entryRoom->FloorIndex) * HOUSE_INTERIOR_FLOOR_HEIGHT,
        float(entryRoom->Orientation) * QUARTER_TURN);
    float const cosY = std::cos(roomPos.GetOrientation());
    float const sinY = std::sin(roomPos.GetOrientation());
    float const wx = roomPos.GetPositionX() + cosY * -2.52f - sinY * 0.006f;
    float const wy = roomPos.GetPositionY() + sinY * -2.52f + cosY * 0.006f;
    float const wz = roomPos.GetPositionZ() + 0.02f;

    // The loader's starter catalog fixup seeds the door into storage before the first interior
    // entry; the placement consumes that copy instead of letting it sit there. A grant happens
    // only when storage holds none, and is rolled back when the placement fails.
    bool const grantedCopy = !_catalog.contains(doorDecorId);
    if (grantedCopy)
    {
        CatalogEntry& grant = _catalog[doorDecorId];
        grant.DecorEntryId = doorDecorId;
        grant.Count = 1;
        grant.SourceType = DECOR_SOURCE_DEFERRED; // mirrors the loader's starter catalog fixup
    }

    // Mint reuses the synthetic GUID the catalog entry was emitted under; a freshly generated
    // GUID would strand the storage entry in the client's Decor map as a ghost copy forever.
    HousingResult placementResult = HOUSING_RESULT_SUCCESS;
    ObjectGuid doorInstanceGuid = MintStorageDecorInstance(doorDecorId, placementResult);
    if (placementResult == HOUSING_RESULT_SUCCESS)
        placementResult = PlaceDecorWithGuid(doorInstanceGuid, doorDecorId, wx, wy, wz, 0.0f, 0.0f, 0.0f, 1.0f,
            entryRoom->Guid, GetDecorInitialScale(doorDecorId));

    if (placementResult != HOUSING_RESULT_SUCCESS)
    {
        if (grantedCopy)
            _catalog.erase(doorDecorId);
        TC_LOG_ERROR("housing", "StarterDoor: failed to place decor {} for house {} (result={})",
            doorDecorId, _houseGuid.ToString(), placementResult);
        return nullptr;
    }

    for (auto const& [decorGuid, decor] : _placedDecor)
        if (decor.DecorEntryId == doorDecorId)
            return &decor;

    return nullptr;
}

Position Housing::ComputeInteriorEntryPosition(PlacedDecor const& decor, std::vector<Room const*> const& rooms)
{
    // Arrive inside the room the door hangs on, facing away from it: a turned door
    // owns a yaw that would spawn arrivals behind its wall.
    constexpr float ENTRY_STEP_INTO_ROOM = 3.0f;
    constexpr float WALL_TOLERANCE = 3.0f;
    if (NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID))
    {
        Room const* best = nullptr;
        float bestDist = 0.0f;
        for (Room const* room : rooms)
        {
            HouseRoomData const* roomData = sHousingMgr.GetHouseRoomData(room->RoomEntryId);
            RoomWmoDataEntry const* bounds = roomData && roomData->RoomWmoDataID
                ? sRoomWmoDataStore.LookupEntry(roomData->RoomWmoDataID) : nullptr;
            if (!bounds)
                continue;

            float const dist = std::hypot(decor.PosX - (interior->Origin[0] + float(room->GridX)),
                decor.PosY - (interior->Origin[1] + float(room->GridY)));
            float const reach = std::max({ std::abs(bounds->BoundingBoxMinX), bounds->BoundingBoxMaxX,
                std::abs(bounds->BoundingBoxMinY), bounds->BoundingBoxMaxY }) + WALL_TOLERANCE;
            if (dist <= reach && (!best || dist < bestDist))
            {
                best = room;
                bestDist = dist;
            }
        }

        if (best && bestDist > 0.1f)
        {
            float const dirX = (interior->Origin[0] + float(best->GridX) - decor.PosX) / bestDist;
            float const dirY = (interior->Origin[1] + float(best->GridY) - decor.PosY) / bestDist;
            return Position(decor.PosX + ENTRY_STEP_INTO_ROOM * dirX,
                decor.PosY + ENTRY_STEP_INTO_ROOM * dirY, decor.PosZ,
                std::atan2(dirY, dirX));
        }
    }

    // Without a room to lean on, the door's own yaw decides.
    QuaternionData const rot(decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW);
    float const arrivalYaw = Position::NormalizeOrientation(2.0f * std::atan2(rot.z, rot.w) + float(M_PI));
    return Position(decor.PosX - ENTRY_STEP_INTO_ROOM * std::cos(arrivalYaw),
        decor.PosY - ENTRY_STEP_INTO_ROOM * std::sin(arrivalYaw), decor.PosZ, arrivalYaw);
}

Position Housing::GetInteriorEntryPosition() const
{
    if (IsCustomPropertyInterior())
        return _propertyEntry;

    // Arrivals anchor to the placed front door: wherever the owner moved it, entering players
    // appear by it. Without one (never placed or withdrawn) the entry hall origin stands in.
    std::vector<Room const*> rooms;
    rooms.reserve(_rooms.size());
    for (auto const& [guid, room] : _rooms)
        rooms.push_back(&room);

    for (auto const& [decorGuid, decor] : _placedDecor)
        if (IsStarterDoorDecor(decor.DecorEntryId))
            return ComputeInteriorEntryPosition(decor, rooms);

    if (NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID))
        return Position(interior->Origin[0], interior->Origin[1], interior->Origin[2], 0.0f);

    return Position();
}

void Housing::PopulateCatalogStorageEntries()
{
    if (!_owner)
        return;

    Battlenet::Account* account = _owner->GetSession() ? &_owner->GetSession()->GetBattlenetAccount() : nullptr;
    if (!account)
        return;

    // A delayed refresh from another scene must not replace the active catalog.
    bool const collection = RpsCollection::HousingCatalogEnabled();
    if (collection && (_owner->GetActivePropertyId() != _propertyId || (_propertyId && _owner->GetHousing() != this)))
        return;

    // Rebuild native stock. Only the active property's offer registry can
    // reconcile its free GUIDs. A placed copy keeps its GUID and gains a house.
    bool const editing = collection && _propertyId
        && (_editorMode == HOUSING_EDITOR_MODE_BASIC_DECOR || _editorMode == HOUSING_EDITOR_MODE_EXPERT_DECOR);
    for (auto const& [decorGuid, houseGuid] : account->GetHousingDecorStorageEntries())
    {
        bool const offer = collection && RpsCollection::Catalog::IsStorageEntry(*account, decorGuid);
        if (offer && editing && houseGuid.IsEmpty())
            continue;
        bool const stalePlacement = offer && (!_propertyId || !_placedDecor.contains(decorGuid));
        if (houseGuid.IsEmpty() || (_propertyId && houseGuid != _houseGuid) || stalePlacement)
            account->RemoveHousingDecorStorageEntry(decorGuid);
    }

    for (Housing const* accountHousing : _owner->GetAllHousings())
        const_cast<Housing*>(accountHousing)->ResetStoragePopulated();

    // Properties are kept outside the character's native house collection.
    if (_propertyId)
        ResetStoragePopulated();
    PopulateOwnStorageEntries();
    if (_propertyId && collection)
        RpsCollection::Catalog::Populate(*_owner, *this);

    // SetMap and interior preload run before SendInitSelf recreates the account.
    // Its old client GUID is still known, so a direct send would emit VALUES too early.
    // In world, flush now before another ClearUpdateMask can drop the changes.
    if (_owner->IsInWorld() && account->IsInWorld())
        account->SendUpdateToPlayer(_owner);
}

void Housing::PopulateOwnStorageEntries()
{
    if (!_owner || !_owner->GetSession())
        return;

    if (_storagePopulated)
        return;

    Battlenet::Account& account = _owner->GetSession()->GetBattlenetAccount();

    // 1. Placed decor -> HouseGUID=_houseGuid, SourceType from decor instance
    for (auto const& [decorGuid, decor] : _placedDecor)
    {
        account.SetHousingDecorStorageEntry(decorGuid, _houseGuid, decor.SourceType, decor.SourceValue,
            IsExteriorDecorPlacement(decor.RoomGuid) ? std::optional<uint8>(HOUSING_DECOR_PLACED_PLOT) : std::nullopt);
        account.SetHousingDecorDyeSlots(decorGuid, decor.DyeSlots);
    }

    // 2. Catalog (unplaced) entries -> HouseGUID=Empty. Catalog Count IS the free stock; emit exactly Count
    // entries, skipping synthetic GUIDs currently occupied by placed instances of this entry.
    if (!NativeStockReady())
        return;
    std::unordered_map<uint32, uint32> placedCountByEntry;
    for (auto const& [decorGuid, decor] : _placedDecor)
        ++placedCountByEntry[decor.DecorEntryId];

    uint64 catalogGuidBase = GetCatalogGuidBase();
    for (auto const& [entryId, entry] : _catalog)
    {
        if (_propertyId && entry.SourceValue == RpsCollection::HomeScene::Source)
            continue;
        if (TracksNativeDyes())
        {
            PublishNativeStock(entry);
            continue;
        }
        auto const placedItr = placedCountByEntry.find(entryId);
        uint32 const placedOfType = placedItr != placedCountByEntry.end() ? placedItr->second : 0;

        uint32 emitted = 0;
        for (uint32 i = 0; emitted < entry.Count && i < entry.Count + placedOfType; ++i)
        {
            uint64 uniqueId = catalogGuidBase + uint64(entryId) * STORAGE_GUID_ENTRY_SCALE + i;
            ObjectGuid catalogDecorGuid = ObjectGuid::Create<HighGuid::Housing>(
                /*subType*/ 1,
                /*arg1*/ sRealmList->GetCurrentRealmId().Realm,
                /*arg2*/ entryId,
                uniqueId);
            if (_placedDecor.contains(catalogDecorGuid))
                continue;
            account.SetHousingDecorStorageEntry(catalogDecorGuid, ObjectGuid::Empty, entry.SourceType, entry.SourceValue);
            ++emitted;
        }
    }

    _storagePopulated = true;
}

void Housing::SaveSettings(uint32 settingsFlags)
{
    _settingsFlags = settingsFlags;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_SETTINGS);
    stmt->setUInt32(0, _settingsFlags);
    stmt->setUInt64(1, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    // Mirror onto the in-memory neighborhood plot so visitor checks work while the owner is offline.
    if (Neighborhood* nbh = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
        nbh->UpdatePlotSettingsFlags(_ownerGuid, _settingsFlags);

    SyncUpdateFields();
}

void Housing::SetHouseNameDescription(std::string const& name, std::string const& desc)
{
    _houseName = name.substr(0, HOUSING_MAX_NAME_LENGTH);
    _houseDescription = desc.substr(0, 256);

    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_NAME_DESC);
    stmt->setString(0, _houseName);
    stmt->setString(1, _houseDescription);
    stmt->setUInt64(2, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
}

void Housing::SetExteriorLocked(bool locked)
{
    _exteriorLocked = locked;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_EXTERIOR_LOCKED);
    stmt->setUInt8(0, locked ? 1 : 0);
    stmt->setUInt64(1, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    SyncUpdateFields();
}

HousingResult Housing::ChangeOwner(ObjectGuid newOwnerGuid, std::function<void(Player&, Housing&, HousingResult)> done)
{
    if (_propertyId || !_owner || !_owner->GetSession() || newOwnerGuid.IsEmpty() || newOwnerGuid == _ownerGuid)
        return HOUSING_RESULT_INVALID_HOUSE;
    if (NativeMutationBlocked() || !done)
        return HOUSING_RESULT_TRANSACTION_FAILURE;

    HousingMgr::OwnerChange const change{ _ownerGuid, newOwnerGuid, _owner->GetSession()->GetAccountId(),
        _neighborhoodGuid.GetCounter(), _plotIndex };
    auto trans = CharacterDatabase.BeginTransaction();
    if (!sHousingMgr.PrepareOwnerChange(change, trans))
        return HOUSING_RESULT_TRANSACTION_FAILURE;
    sHousingMgr.CommitOwnerChange(change, trans, [change, actor = _owner->GetGUID(), ref = _owner->GetWeakPtr(),
        house = _houseGuid, done = std::move(done)](bool applied)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(actor);
        if (!player || ref.lock().get() != player || !player->GetSession() || player->GetSession()->PlayerLogout())
            return;
        Housing* current = player->GetHousingByOwner(change.Owner);
        if (!current || current->GetHouseGuid() != house)
            return;
        if (applied)
        {
            current->_ownerGuid = change.Heir;
            current->_storagePopulated = false;
            current->SyncUpdateFields();
        }
        done(*player, *current, applied ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_TRANSACTION_FAILURE);
    });
    return HOUSING_RESULT_SUCCESS; // accepted; the callback sends the result
}

void Housing::SetHouseSize(uint8 size)
{
    bool const changed = _houseSize != size;
    _houseSize = size;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_HOUSE_SIZE);
    stmt->setUInt8(0, size);
    stmt->setUInt64(1, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    // Stored root fixtures reference old-size components; re-resolve them to the same style at the new size.
    if (changed)
        RemapFixturesForHouseSize(size);

    SyncUpdateFields();
}

int32 Housing::GetNeighborhoodFaction() const
{
    if (Neighborhood const* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
        if (neighborhood->GetFactionRestriction() != NEIGHBORHOOD_FACTION_NONE)
            return neighborhood->GetFactionRestriction();

    return _owner && _owner->GetTeamId() == TEAM_HORDE ? NEIGHBORHOOD_FACTION_HORDE : NEIGHBORHOOD_FACTION_ALLIANCE;
}

void Housing::SetHouseType(uint32 typeId)
{
    bool const changed = _houseType != typeId;
    _houseType = typeId;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_HOUSE_TYPE);
    stmt->setUInt32(0, typeId);
    stmt->setUInt64(1, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    // Keep the neighborhood's mirror in step: it builds this house at map load when the owner is offline.
    if (Neighborhood* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
        neighborhood->UpdatePlotHouseType(_ownerGuid, typeId);

    // Without starter fixtures for the new type the rebuilt house had no roof selection and no entrance.
    if (changed)
    {
        if (_houseSize >= HOUSING_FIXTURE_SIZE_SMALL)
            RemapFixturesForHouseSize(_houseSize);
        PopulateStarterFixtures();
    }

    SyncUpdateFields();
}

void Housing::SetHousePosition(float x, float y, float z, float facing)
{
    _housePosX = x;
    _housePosY = y;
    _housePosZ = z;
    _houseFacing = facing;
    _hasCustomPosition = true;

    // Immediate persist for crash safety
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_POSITION);
    stmt->setFloat(0, x);
    stmt->setFloat(1, y);
    stmt->setFloat(2, z);
    stmt->setFloat(3, facing);
    stmt->setUInt64(4, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    // Keep the neighborhood's mirror in step: it builds this house at map load when the owner is offline.
    if (Neighborhood* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
        neighborhood->UpdatePlotHousePosition(_ownerGuid, Position(x, y, z, facing));
}

void Housing::ResetHousePosition()
{
    _hasCustomPosition = false;
    _housePosX = _housePosY = _housePosZ = _houseFacing = 0.0f;

    // All-zero coordinates load back as "no custom position" (Housing::LoadFromDB).
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_POSITION);
    stmt->setFloat(0, 0.0f);
    stmt->setFloat(1, 0.0f);
    stmt->setFloat(2, 0.0f);
    stmt->setFloat(3, 0.0f);
    stmt->setUInt64(4, GetStorageKey());
    CharacterDatabase.Execute(stmt);

    if (Neighborhood* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
        neighborhood->UpdatePlotHousePosition(_ownerGuid, {});
}

void Housing::RelocateToPlot(PlotMove const& move, CharacterDatabaseTransaction const& trans)
{
    Position const pos = move.HousePosition.value_or(Position{});
    if (trans)
    {
        trans->PAppend("UPDATE character_housing SET plotIndex={} WHERE guid={}", uint32(move.Target), GetStorageKey());
        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_POSITION);
        stmt->setFloat(0, pos.GetPositionX());
        stmt->setFloat(1, pos.GetPositionY());
        stmt->setFloat(2, pos.GetPositionZ());
        stmt->setFloat(3, pos.GetOrientation());
        stmt->setUInt64(4, GetStorageKey());
        trans->Append(stmt);
    }
    else
    {
        _plotIndex = move.Target;
        _hasCustomPosition = move.HousePosition.has_value();
        _housePosX = pos.GetPositionX();
        _housePosY = pos.GetPositionY();
        _housePosZ = pos.GetPositionZ();
        _houseFacing = pos.GetOrientation();
        if (Neighborhood* neighborhood = sNeighborhoodMgr.GetNeighborhood(_neighborhoodGuid))
            neighborhood->UpdatePlotHousePosition(_ownerGuid, move.HousePosition);
    }

    Position const& fromFrame = move.FromFrame;
    Position const& toFrame = move.ToFrame;
    float const turn = toFrame.GetOrientation() - fromFrame.GetOrientation();
    float const cz = std::cos(turn / 2.0f);
    float const sz = std::sin(turn / 2.0f);
    float const cosTo = std::cos(toFrame.GetOrientation());
    float const sinTo = std::sin(toFrame.GetOrientation());

    for (auto& [decorGuid, placed] : _placedDecor)
    {
        if (!placed.RoomGuid.IsEmpty())
            continue; // interior

        // Compute the same transform for the transaction and for publication.
        // Leave the live placement untouched until the commit is confirmed.
        PlacedDecor decor = placed;

        Position const local = HousingWorldToRoomLocal(fromFrame, Position(decor.PosX, decor.PosY, decor.PosZ));
        decor.PosX = toFrame.GetPositionX() + local.GetPositionX() * cosTo - local.GetPositionY() * sinTo;
        decor.PosY = toFrame.GetPositionY() + local.GetPositionX() * sinTo + local.GetPositionY() * cosTo;
        decor.PosZ = toFrame.GetPositionZ() + local.GetPositionZ();

        // Turn the piece with the plot: q' = rotZ(turn) * q
        float const qx = decor.RotationX, qy = decor.RotationY, qz = decor.RotationZ, qw = decor.RotationW;
        decor.RotationX = cz * qx - sz * qy;
        decor.RotationY = cz * qy + sz * qx;
        decor.RotationZ = cz * qz + sz * qw;
        decor.RotationW = cz * qw - sz * qz;

        if (!trans)
        {
            placed = std::move(decor);
            continue;
        }

        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_DECOR_POSITION);
        stmt->setFloat(0, decor.PosX);
        stmt->setFloat(1, decor.PosY);
        stmt->setFloat(2, decor.PosZ);
        stmt->setFloat(3, decor.RotationX);
        stmt->setFloat(4, decor.RotationY);
        stmt->setFloat(5, decor.RotationZ);
        stmt->setFloat(6, decor.RotationW);
        stmt->setFloat(7, decor.Scale);
        stmt->setUInt64(8, GetStorageKey());
        stmt->setUInt64(9, GetDecorDbId(decorGuid));
        trans->Append(stmt);
    }
}

uint64 Housing::GenerateDecorDbId()
{
    return s_nextDecorDbId.fetch_add(1);
}

uint64 Housing::GenerateRoomDbId()
{
    return s_nextRoomDbId.fetch_add(1);
}

void Housing::PersistRoomToDB(ObjectGuid roomGuid, Room const& room)
{
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_ROOM);
    uint8 index = 0;
    stmt->setUInt32(index++, room.SlotIndex);
    stmt->setInt32(index++, room.GridX);
    stmt->setInt32(index++, room.GridY);
    stmt->setInt32(index++, room.FloorIndex);
    stmt->setUInt32(index++, room.Orientation);
    stmt->setUInt8(index++, room.Mirrored ? 1 : 0);
    stmt->setUInt32(index++, room.ThemeId);
    stmt->setUInt32(index++, room.WallTextureId);
    stmt->setUInt32(index++, room.FloorTextureId);
    stmt->setUInt32(index++, room.CeilingTextureId);
    stmt->setInt32(index++, room.ColorOverride);
    stmt->setUInt32(index++, room.DoorTypeId);
    stmt->setUInt8(index++, room.DoorSlot);
    stmt->setUInt32(index++, room.CeilingTypeId);
    stmt->setUInt8(index++, room.CeilingSlot);
    stmt->setUInt32(index++, room.WallThemeId);
    stmt->setUInt32(index++, room.FloorThemeId);
    stmt->setUInt32(index++, room.CeilingThemeId);
    stmt->setString(index++, SerializeDoorTypes(room));
    stmt->setString(index++, SerializeComponentStyles(room));
    stmt->setUInt64(index++, GetStorageKey());
    stmt->setUInt64(index++, roomGuid.GetCounter());
    CharacterDatabase.Execute(stmt);
}

void Housing::PersistFixtureToDB(uint32 fixturePointId, uint32 optionId)
{
    CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_UPD_CHARACTER_HOUSING_FIXTURE);
    stmt->setUInt32(0, optionId);
    stmt->setUInt64(1, GetStorageKey());
    stmt->setUInt32(2, fixturePointId);
    CharacterDatabase.Execute(stmt);
}

bool Housing::IsCurrentTypeComponent(ExteriorComponentEntry const* comp) const
{
    return comp && (_houseType == 0 || comp->HouseExteriorWmoDataID == 0
        || comp->HouseExteriorWmoDataID == static_cast<uint32>(_houseType));
}

bool Housing::HasCurrentTypeDoor() const
{
    for (auto const& [pointId, fix] : _fixtures)
    {
        if (fix.OptionId == 0)
            continue;
        ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fix.OptionId);
        if (!comp || comp->Type != HOUSING_FIXTURE_TYPE_DOOR || !IsCurrentTypeComponent(comp))
            continue;

        // The door only exists if its hook is on the current house.
        ExteriorComponentHookEntry const* hook = sExteriorComponentHookStore.LookupEntry(pointId);
        ExteriorComponentEntry const* owner = hook ? sExteriorComponentStore.LookupEntry(hook->ExteriorComponentID) : nullptr;
        if (!owner || !IsCurrentTypeComponent(owner))
            continue;
        if (owner->Type == HOUSING_FIXTURE_TYPE_BASE || owner->Type == HOUSING_FIXTURE_TYPE_ROOF)
        {
            bool const rootStored = std::any_of(_fixtures.begin(), _fixtures.end(), [owner](auto const& entry)
            {
                if (entry.second.OptionId != 0)
                    return false;
                if (entry.first == owner->ID)
                    return true;
                ExteriorComponentEntry const* root = sExteriorComponentStore.LookupEntry(entry.first);
                return root && static_cast<uint32>(root->ParentComponentID) == owner->ID;
            });
            if (!rootStored)
                continue;
        }
        return true;
    }
    return false;
}

void Housing::PopulateStarterFixtures()
{
    // Starter house = Base + Roof roots ({ FixturePointId = componentID, OptionId = 0 }); only missing types are added.
    static constexpr uint8 starterTypes[] = { HOUSING_FIXTURE_TYPE_BASE, HOUSING_FIXTURE_TYPE_ROOF };

    std::unordered_set<uint8> existingRootTypes;
    for (auto const& [pointId, fix] : _fixtures)
    {
        if (fix.OptionId != 0)
            continue;
        ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fix.FixturePointId);
        if (!comp)
            continue;
        if (_houseType != 0 && comp->HouseExteriorWmoDataID != static_cast<uint32>(_houseType))
            continue;
        existingRootTypes.insert(comp->Type);
    }

    uint64 ownerGuid = GetStorageKey();

    for (uint8 fixtureType : starterTypes)
    {
        if (existingRootTypes.contains(fixtureType))
            continue;

        uint32 compID = sHousingMgr.GetDefaultFixtureForType(fixtureType, _houseType, _houseSize);
        if (!compID)
        {
            TC_LOG_ERROR("housing", "Housing::PopulateStarterFixtures: No default component for type={} wmo={} size={} - skipping",
                fixtureType, _houseType, _houseSize);
            continue;
        }

        Fixture& fixture = _fixtures[compID];
        fixture.FixturePointId = compID;
        fixture.OptionId = 0;

        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
        uint8 index = 0;
        stmt->setUInt64(index++, ownerGuid);
        stmt->setUInt32(index++, compID);
        stmt->setUInt32(index++, 0); // OptionId = 0 (default)
        CharacterDatabase.Execute(stmt);
    }

    // Every new house starts with a door at the first door hook on the base component; only this type's fixtures count.
    if (!HasCurrentTypeDoor())
    {
        uint32 baseCompID = 0;
        for (auto const& [pointId, fix] : _fixtures)
        {
            if (fix.OptionId != 0)
                continue;
            ExteriorComponentEntry const* comp = sExteriorComponentStore.LookupEntry(fix.FixturePointId);
            if (comp && comp->Type == HOUSING_FIXTURE_TYPE_BASE && IsCurrentTypeComponent(comp))
            {
                baseCompID = fix.FixturePointId;
                break;
            }
        }

        if (baseCompID)
        {
            auto const* hooks = sHousingMgr.GetHooksOnComponent(baseCompID);
            if (hooks)
            {
                uint32 doorHookID = 0;
                for (ExteriorComponentHookEntry const* hook : *hooks)
                {
                    if (hook && hook->ExteriorComponentTypeID == HOUSING_FIXTURE_TYPE_DOOR)
                    {
                        doorHookID = hook->ID;
                        break;
                    }
                }

                if (doorHookID)
                {
                    uint32 doorCompID = sHousingMgr.GetDefaultFixtureForType(HOUSING_FIXTURE_TYPE_DOOR, _houseType, _houseSize);
                    if (doorCompID)
                    {
                        Fixture& doorFixture = _fixtures[doorHookID];
                        doorFixture.FixturePointId = doorHookID;
                        doorFixture.OptionId = doorCompID;

                        CharacterDatabasePreparedStatement* stmt = PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_FIXTURES);
                        uint8 index = 0;
                        stmt->setUInt64(index++, ownerGuid);
                        stmt->setUInt32(index++, doorHookID);
                        stmt->setUInt32(index++, doorCompID);
                        CharacterDatabase.Execute(stmt);
                    }
                    else
                    {
                        TC_LOG_ERROR("housing", "Housing::PopulateStarterFixtures: No default door component for wmo={} size={}", _houseType, _houseSize);
                    }
                }
                else
                {
                    TC_LOG_ERROR("housing", "Housing::PopulateStarterFixtures: No door hooks found on base component {}", baseCompID);
                }
            }
        }
    }
}

void Housing::PopulateStarterDecor()
{
    if (IsCustomPropertyInterior() || NativeMutationBlocked())
        return;

    if (STARTER_DECOR_SET.empty())
        return;
    NativeBatch batch(*this);

    // Starter decor hangs on the entry hall - the anchor room of every starter layout.
    Room const* entryRoom = GetRoom(GetEntryHallRoomGuid());
    NeighborhoodMapData const* interior = sHousingMgr.GetNeighborhoodMapDataForWorldMap(HOUSE_INTERIOR_MAP_ID);
    if (!entryRoom || !interior)
    {
        TC_LOG_ERROR("housing", "Housing::PopulateStarterDecor: entry hall or interior map data missing for house {} - skipping",
            _houseGuid.ToString());
        return;
    }

    // Same room positioning as HouseInteriorMap::GetRoomWorldPosition.
    float const roomX = interior->Origin[0] + float(entryRoom->GridX);
    float const roomY = interior->Origin[1] + float(entryRoom->GridY);
    float const roomZ = interior->Origin[2] + float(entryRoom->FloorIndex) * HOUSE_INTERIOR_FLOOR_HEIGHT;
    float const roomYaw = float(entryRoom->Orientation) * float(M_PI / 2.0);
    float const cosY = std::cos(roomYaw);
    float const sinY = std::sin(roomYaw);

    int32 const faction = GetNeighborhoodFaction();

    // The purchase flow already put the StartingQuantity stock into the catalog (NeighborhoodHandler
    // buy, DECOR_SOURCE_DEFERRED); this only auto-places the entry-hall subset from it, leftovers
    // stay in the chest, redeemable. Entries with no StartingQuantity (crates/boxes 1994/2549) are
    // granted one copy on placement miss, so they join the collection like the rest of the set.
    uint32 placed = 0;
    for (StarterDecorPlacement const& starter : STARTER_DECOR_SET)
    {
        if (starter.Faction != NEIGHBORHOOD_FACTION_NONE && starter.Faction != faction)
            continue;

        if (!sHousingMgr.GetHouseDecorData(starter.DecorEntry))
        {
            TC_LOG_ERROR("housing", "Housing::PopulateStarterDecor: unknown starter decor entry {} for house {}",
                starter.DecorEntry, _houseGuid.ToString());
            continue;
        }

        float const worldX = roomX + starter.OffsetX * cosY - starter.OffsetY * sinY;
        float const worldY = roomY + starter.OffsetX * sinY + starter.OffsetY * cosY;
        float const worldZ = roomZ + starter.OffsetZ;

        // Yaw-only quaternion: z = sin(yaw/2), w = cos(yaw/2).
        float const cz = std::cos(starter.Yaw / 2.0f);
        float const sz = std::sin(starter.Yaw / 2.0f);

        HousingResult result = PlaceDecor(starter.DecorEntry, worldX, worldY, worldZ, 0.0f, 0.0f, sz, cz, entryRoom->Guid);
        if (result == HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE)
        {
            // Not part of the StartingQuantity grant: add one copy to the collection, then place it.
            if (AddToCatalog(starter.DecorEntry, DECOR_SOURCE_DEFERRED) == HOUSING_RESULT_SUCCESS)
                result = PlaceDecor(starter.DecorEntry, worldX, worldY, worldZ, 0.0f, 0.0f, sz, cz, entryRoom->Guid);
        }

        if (result == HOUSING_RESULT_SUCCESS)
            ++placed;
        else
            TC_LOG_ERROR("housing", "Housing::PopulateStarterDecor: PlaceDecor FAILED for entry {} in house {} - result={} (piece stays in storage)",
                starter.DecorEntry, _houseGuid.ToString(), result);
    }

    TC_LOG_DEBUG("housing", "Housing::PopulateStarterDecor: placed {} of {} starter pieces for house {}",
        placed, uint32(STARTER_DECOR_SET.size()), _houseGuid.ToString());
}

Housing::Room const* Housing::GetRoom(ObjectGuid roomGuid) const
{
    auto itr = _rooms.find(roomGuid);
    return itr != _rooms.end() ? &itr->second : nullptr;
}

uint32 Housing::GetNextRoomSlotIndex() const
{
    uint32 nextSlot = 0;
    for (auto const& [guid, room] : _rooms)
        nextSlot = std::max(nextSlot, room.SlotIndex + 1);
    return nextSlot;
}

void Housing::RemoveAllRoomsExceptEntryHall()
{
    if (IsCustomPropertyInterior() || NativeMutationBlocked() || HomeGuard::Pending(*this))
        return;

    uint32 const entryHallEntry = sHousingMgr.GetEntryHallRoomEntryId();
    if (_propertyId)
        for (auto const& [guid, decor] : _placedDecor)
            if (Room const* room = GetRoom(decor.RoomGuid); room && room->RoomEntryId != entryHallEntry && HomeGuard::Managed(*this, guid))
                return;
    for (auto itr = _rooms.begin(); itr != _rooms.end();)
    {
        if (itr->second.RoomEntryId == entryHallEntry)
            ++itr;
        else
            itr = _rooms.erase(itr);
    }

    RecalculateBudgets();
    SyncUpdateFields();
}

void Housing::SetRoomAppearance(ObjectGuid roomGuid, Room const& appearance)
{
    if (IsCustomPropertyInterior())
        return;

    auto itr = _rooms.find(roomGuid);
    if (itr == _rooms.end())
        return;

    Room& room = itr->second;
    room.ThemeId = appearance.ThemeId;
    room.WallThemeId = appearance.WallThemeId;
    room.FloorThemeId = appearance.FloorThemeId;
    room.CeilingThemeId = appearance.CeilingThemeId;
    room.WallTextureId = appearance.WallTextureId;
    room.FloorTextureId = appearance.FloorTextureId;
    room.CeilingTextureId = appearance.CeilingTextureId;
    room.ColorOverride = appearance.ColorOverride;
    room.DoorTypeId = appearance.DoorTypeId;
    room.DoorSlot = appearance.DoorSlot;
    room.DoorTypes = appearance.DoorTypes;
    if (appearance.DoorTypeId && appearance.DoorSlot)
        room.DoorTypes[appearance.DoorTypeId] = appearance.DoorSlot;
    room.CeilingTypeId = appearance.CeilingTypeId;
    room.CeilingSlot = appearance.CeilingSlot;
    room.ComponentThemes = appearance.ComponentThemes;
    room.ComponentTextures = appearance.ComponentTextures;
    PersistRoomToDB(roomGuid, room);
}

void Housing::ReplaceFixtures(std::vector<Fixture> const& fixtures)
{
    _fixtures.clear();
    for (Fixture const& fixture : fixtures)
        _fixtures[fixture.FixturePointId] = fixture;

    SyncUpdateFields();
}
