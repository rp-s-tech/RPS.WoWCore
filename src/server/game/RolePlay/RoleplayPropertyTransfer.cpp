#include "RoleplayPropertyTransfer.h"

#include "DatabaseEnv.h"
#include "Housing.h"
#include "HousingMgr.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayNativeDecorStorage.h"
#include "RoleplayNativeDecorTransfer.h"
#include "RoleplayPropertyFurnishing.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayPropertyWmo.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <string_view>

namespace
{
    constexpr uint64 RoomLimit = MAX_HOUSING_ROOMS_PER_HOUSE;
    constexpr uint64 DecorLimit = RoomLimit * MAX_HOUSING_DECOR_PER_ROOM;
}

// Use the very same counters as ordinary editor operations. A copied room,
// stacked decoration or storage entry must never retain a GUID from the tour.
uint64 Housing::ReservePropertyIds(bool decor)
{
    return decor ? s_nextDecorDbId.fetch_add(DecorLimit) : s_nextRoomDbId.fetch_add(RoomLimit);
}

namespace RpsProperty::Transfer
{
    namespace
    {
        bool HistoryAvailable = false;
        bool TransferReady = false;
        bool InteriorSchema = false;

        // A failed guard deliberately violates the primary key, rolling back
        // the transaction that also carries the wallet and ownership receipt.
        void RequireOne(CharacterDatabaseTransaction const& tx)
        {
            tx->Append("SET @rps_transfer_rows = ROW_COUNT()");
            tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE @rps_transfer_rows <> 1");
        }

        bool CheckActor(Player const* actor, Record const& target, Record const& source, bool automatic = false)
        {
            if (!Market::TradeEnabled() || !RpsCollection::NativeDyes::TransferAvailable()
                || !target.Id || !target.Owner || !target.Account || !source.Id
                || source.Id == target.Id || target.MapId != source.MapId || !target.Profile || target.Profile > 63)
                return false;
            if (automatic && !Market::InteriorsEnabled())
                return false;
            if (!actor)
                return automatic;
            return actor->GetGUID().GetCounter() == target.Owner && actor->GetSession()
                && actor->GetSession()->GetBattlenetAccountId() == target.Account && !actor->IsBeingTeleported()
                && (automatic ? actor->GetActivePropertyId() != target.Id : !actor->GetActivePropertyId());
        }

        void CopyLayout(CharacterDatabaseTransaction const& tx, uint64 from, uint64 to, uint64 rooms, uint64 decor)
        {
            // The order by the unique source id defines the same mapping in each
            // projection, including the parent and room references in the graph.
            tx->PAppend("INSERT INTO rps_property_rooms (propertyId,id,houseRoomId,slotIndex,gridX,gridY,floorIndex,"
                "orientation,mirrored,themeId,wallTextureId,floorTextureId,ceilingTextureId,colorOverride,doorTypeId,"
                "doorSlot,ceilingTypeId,ceilingSlot,wallThemeId,floorThemeId,ceilingThemeId,doorTypes,componentStyles) "
                "SELECT {}, {} + ROW_NUMBER() OVER (ORDER BY id) - 1,houseRoomId,slotIndex,gridX,gridY,floorIndex,"
                "orientation,mirrored,themeId,wallTextureId,floorTextureId,ceilingTextureId,colorOverride,doorTypeId,"
                "doorSlot,ceilingTypeId,ceilingSlot,wallThemeId,floorThemeId,ceilingThemeId,doorTypes,componentStyles "
                "FROM rps_property_rooms WHERE propertyId={}", to, rooms, from);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_rooms WHERE propertyId={}) NOT BETWEEN 1 AND {} "
                "OR (SELECT COUNT(*) FROM rps_property_rooms WHERE propertyId={} AND houseRoomId={})<>1",
                to, RoomLimit, to, sHousingMgr.GetEntryHallRoomEntryId());

            // A template may include a layout and starter furnishings only.
            // Personal acquisition records and linked pets cannot be cloned.
            tx->PAppend("INSERT INTO rps_property_decor (propertyId,id,houseDecorId,posX,posY,posZ,rotX,rotY,rotZ,rotW,"
                "scale,dyeSlot0,dyeSlot1,dyeSlot2,roomGuid,locked,placementTime,sourceType,sourceValue,petGuid,petFlag,parentDecorGuid) "
                "SELECT {},{}+d.seq-1,d.houseDecorId,d.posX,d.posY,d.posZ,d.rotX,d.rotY,d.rotZ,d.rotW,d.scale,"
                "d.dyeSlot0,d.dyeSlot1,d.dyeSlot2,{}+r.seq-1,d.locked,UNIX_TIMESTAMP(),3,'',0,0,"
                "IF(d.parentDecorGuid=0,0,{}+p.seq-1) "
                "FROM (SELECT *,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_decor WHERE propertyId={}) d "
                "JOIN (SELECT id,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_rooms WHERE propertyId={}) r ON r.id=d.roomGuid "
                "LEFT JOIN (SELECT id,roomGuid,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_decor WHERE propertyId={}) p "
                "ON p.id=d.parentDecorGuid AND p.roomGuid=d.roomGuid "
                "WHERE d.petGuid=0 AND d.petFlag=0 AND d.sourceValue='' AND d.sourceType IN (0,3) "
                "AND (d.parentDecorGuid=0 OR p.id IS NOT NULL)", to, decor, rooms, decor, from, from, from);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={}) > {} "
                "OR (SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={}) <> "
                "(SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={})", to, DecorLimit, from, to);
            if (RpsCollection::NativeDyes::Ready())
                RpsCollection::NativeDyes::CopyStarterCatalog(tx, from, to);
            else
                tx->PAppend("INSERT INTO rps_property_catalog (propertyId,houseDecorId,quantity,sourceType,sourceValue) "
                    "SELECT {},houseDecorId,quantity,sourceType,'' FROM rps_property_catalog "
                    "WHERE propertyId={} AND sourceType=3 AND sourceValue=''", to, from);

            tx->PAppend("INSERT INTO rps_property_delivery (propertyId,houseDecorId,quantity) "
                "SELECT {},houseDecorId,SUM(qty) FROM ("
                "SELECT houseDecorId,quantity AS qty FROM rps_property_catalog WHERE propertyId={} "
                "UNION ALL SELECT houseDecorId,1 FROM rps_property_decor WHERE propertyId={}) initialStock "
                "GROUP BY houseDecorId", to, to, to);
        }

        void RestoreLayout(CharacterDatabaseTransaction const& tx, uint64 from, Record const& target, uint64 rooms, uint64 decor,
            bool furnished = false)
        {
            // A stale archive must never materialize a second collection item.
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_property_archive_decor WHERE propertyId={} "
                "AND CAST(sourceValue AS BINARY)='RPS_COLLECTION')", from);

            // A furnished buyer already has a fresh scene from the template.
            // Only a private restore may copy the owner's name, level and settings.
            uint64 const to = target.Id;
            if (!furnished)
            {
                tx->PAppend("INSERT INTO rps_property_scene (propertyId,houseId,houseLevel,favor,settingsFlags,exteriorLocked,"
                    "houseSize,houseType,createTime,posX,posY,posZ,facing,houseName,houseDescription) "
                    "SELECT {},{},houseLevel,favor,settingsFlags,exteriorLocked,houseSize,houseType,createTime,posX,posY,posZ,"
                    "facing,houseName,houseDescription FROM rps_property_archive_scene WHERE propertyId={}",
                    to, target.Account, from);
                RequireOne(tx);
            }
            tx->PAppend("INSERT INTO rps_property_rooms(propertyId,id,houseRoomId,slotIndex,gridX,gridY,floorIndex,"
                "orientation,mirrored,themeId,wallTextureId,floorTextureId,ceilingTextureId,colorOverride,doorTypeId,"
                "doorSlot,ceilingTypeId,ceilingSlot,wallThemeId,floorThemeId,ceilingThemeId,doorTypes,componentStyles) "
                "SELECT {},{}+ROW_NUMBER() OVER (ORDER BY id)-1,houseRoomId,slotIndex,gridX,gridY,floorIndex,"
                "orientation,mirrored,themeId,wallTextureId,floorTextureId,ceilingTextureId,colorOverride,doorTypeId,"
                "doorSlot,ceilingTypeId,ceilingSlot,wallThemeId,floorThemeId,ceilingThemeId,doorTypes,componentStyles "
                "FROM rps_property_archive_rooms WHERE propertyId={}", to, rooms, from);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_archive_rooms WHERE propertyId={})>{} "
                "OR (SELECT COUNT(*) FROM rps_property_rooms WHERE propertyId={} AND houseRoomId={})<>1",
                from, RoomLimit, to, sHousingMgr.GetEntryHallRoomEntryId());

            // The archive keeps the original pet binding for history only.
            // Ownership is in BattlePetMgr and may have changed since archival.
            // Retain every decor item, clearing both binding fields on restore.
            tx->PAppend("INSERT INTO rps_property_decor(propertyId,id,houseDecorId,posX,posY,posZ,rotX,rotY,rotZ,rotW,"
                "scale,dyeSlot0,dyeSlot1,dyeSlot2,roomGuid,locked,placementTime,sourceType,sourceValue,petGuid,petFlag,parentDecorGuid) "
                "SELECT {},{}+d.seq-1,d.houseDecorId,d.posX,d.posY,d.posZ,d.rotX,d.rotY,d.rotZ,d.rotW,d.scale,"
                "d.dyeSlot0,d.dyeSlot1,d.dyeSlot2,{}+r.seq-1,d.locked,d.placementTime,d.sourceType,d.sourceValue,0,0,"
                "IF(d.parentDecorGuid=0,0,{}+p.seq-1) "
                "FROM (SELECT *,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_archive_decor WHERE propertyId={}) d "
                "JOIN (SELECT id,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_archive_rooms WHERE propertyId={}) r ON r.id=d.roomGuid "
                "LEFT JOIN (SELECT id,roomGuid,ROW_NUMBER() OVER (ORDER BY id) seq FROM rps_property_archive_decor WHERE propertyId={}) p "
                "ON p.id=d.parentDecorGuid AND p.roomGuid=d.roomGuid AND p.id<>d.id "
                "WHERE d.parentDecorGuid=0 OR p.id IS NOT NULL",
                to, decor, rooms, decor, from, from, from);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_archive_decor WHERE propertyId={})>{} "
                "OR (SELECT COUNT(*) FROM rps_property_archive_decor WHERE propertyId={})<>"
                "(SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={})", from, DecorLimit, from, to);
            if (furnished)
            {
                // This copy belongs to a new interior. Never attach the seller's
                // warehouse, fixtures, acquisition metadata or delivery history.
                tx->PAppend("UPDATE rps_property_decor SET sourceType=3,sourceValue='',placementTime=UNIX_TIMESTAMP() "
                    "WHERE propertyId={}", to);
                tx->PAppend("INSERT INTO `rps_property_delivery` (propertyId,houseDecorId,quantity) "
                    "SELECT {},houseDecorId,COUNT(*) FROM rps_property_decor WHERE propertyId={} GROUP BY houseDecorId", to, to);
                return;
            }
            tx->PAppend("INSERT INTO rps_property_catalog(propertyId,houseDecorId,quantity,sourceType,sourceValue) "
                "SELECT {},houseDecorId,quantity,sourceType,sourceValue FROM rps_property_archive_catalog WHERE propertyId={}", to, from);
            RpsCollection::NativeDyes::RestoreCatalog(tx, from, to);
            tx->PAppend("INSERT INTO rps_property_fixtures(propertyId,fixturePointId,fixtureOptionId) "
                "SELECT {},fixturePointId,fixtureOptionId FROM rps_property_archive_fixtures WHERE propertyId={}", to, from);
            tx->PAppend("INSERT INTO rps_property_delivery(propertyId,houseDecorId,quantity) "
                "SELECT {},houseDecorId,quantity FROM rps_property_delivery WHERE propertyId={}", to, from);
            if (Furnishing::Installed())
            {
                // Once accepted, the archived placement is evidence of delivery,
                // not a second set of items. A declined offer leaves both intact.
                tx->PAppend("DELETE FROM rps_property_decor WHERE propertyId={} AND EXISTS "
                    "(SELECT 1 FROM rps_property_furnishing WHERE propertyId={} AND targetPropertyId IS NOT NULL)", to, from);
                tx->PAppend("DELETE FROM rps_property_delivery WHERE propertyId={} AND EXISTS "
                    "(SELECT 1 FROM rps_property_furnishing WHERE propertyId={} AND targetPropertyId IS NOT NULL)", to, from);
            }
        }
    }

    std::string CanArchiveSql(uint64 propertyId)
    {
        if (Market::InteriorsEnabled())
            return Trinity::StringFormat(
                "EXISTS (SELECT 1 FROM rps_property_scene WHERE propertyId={}) "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_decor WHERE propertyId={} "
                "AND CAST(sourceValue AS BINARY)='RPS_COLLECTION')", propertyId, propertyId);
        // A per-entry source can be overwritten by withdrawing another copy.
        // Compare both identity metadata and the complete delivered quantities.
        // Until personal acquisitions are recoverable per copy, leave such a
        // house intact and reject the sale, even if a cached quote was valid.
        // Existing WMO properties can acquire one complimentary copy of each
        // front door after their original delivery receipt was written.
        std::string allowed = Trinity::StringFormat(
            "NOT EXISTS (SELECT houseDecorId FROM ("
            "SELECT houseDecorId,quantity AS presentQty,0 AS initialQty,"
            "(sourceType<>3 OR sourceValue<>'') AS personal FROM rps_property_catalog WHERE propertyId={} "
            "UNION ALL SELECT houseDecorId,1,0,(sourceType<>3 OR sourceValue<>'' OR petGuid<>0 OR petFlag<>0) "
            "FROM rps_property_decor WHERE propertyId={} "
            "UNION ALL SELECT houseDecorId,0,quantity,0 FROM rps_property_delivery WHERE propertyId={}"
            ") inventory GROUP BY houseDecorId HAVING MAX(personal)<>0 OR (SUM(presentQty)<>SUM(initialQty) "
            "AND NOT (houseDecorId IN ({},{}) AND SUM(initialQty)=0 AND SUM(presentQty)=1 "
            "AND EXISTS (SELECT 1 FROM rps_property WHERE propertyId={} AND mapId={}))))",
            propertyId, propertyId, propertyId, STARTER_DOOR_DECOR_ID_ALLIANCE, STARTER_DOOR_DECOR_ID_HORDE,
            propertyId, MapManager::PropertyWmoMapId);
        // Disabling portable interiors must not route an already linked
        // property through the legacy starter-only sale path.
        if (InteriorSchema)
            allowed += Trinity::StringFormat(" AND NOT EXISTS (SELECT 1 FROM rps_property_interior WHERE propertyId={})", propertyId);
        if (RpsCollection::NativeDyes::Ready())
            allowed += Trinity::StringFormat(" AND NOT EXISTS (SELECT 1 FROM rps_native_decor_stock WHERE scopeType=1 AND scopeId={} "
                "AND (sourceType<>3 OR OCTET_LENGTH(sourceValue)<>0))", propertyId);
        return allowed;
    }

    std::string AvailableArchiveSql(uint64 owner, uint32 account, uint64 templateId, uint32 mapId, uint64 interiorId)
    {
        if (!Market::InteriorsEnabled() || !interiorId)
            return "SELECT NULL";
        std::string available = Trinity::StringFormat(
            "SELECT t.propertyId FROM rps_property_transfer t "
            "JOIN rps_property_interior i ON i.propertyId=t.propertyId "
            "JOIN rps_property_archive_scene s ON s.propertyId=t.propertyId "
            "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=t.propertyId "
            "WHERE t.ownerGuid={} AND t.bnetAccountId={} AND t.templateId={} AND t.mapId={} AND i.interiorId={} "
            "AND t.archivedAt IS NOT NULL AND newer.propertyId IS NULL "
            "AND NOT EXISTS (SELECT 1 FROM rps_property_unit u WHERE u.unitId=t.unitId "
            "AND u.status={} AND u.generation=t.generation+1)",
            owner, account, templateId, mapId, interiorId, uint32(Market::Parked));
        if (Furnishing::Installed())
            available += " AND NOT EXISTS (SELECT 1 FROM rps_property_furnishing f WHERE f.propertyId=t.propertyId AND f.activeUnitId IS NOT NULL)";
        return available;
    }

    std::string ReservedArchiveSql(uint64 owner, uint32 account, uint64 unitId, uint64 templateId, uint32 mapId)
    {
        if (!Market::InteriorsEnabled() || !unitId)
            return "SELECT NULL";
        // The address and generation select exactly one previous occupancy.
        // Earlier portable archives with the same template remain independent.
        return Trinity::StringFormat(
            "SELECT held.propertyId FROM rps_property_transfer held "
            "JOIN rps_property_unit u ON u.unitId=held.unitId AND u.generation=held.generation+1 "
            "JOIN rps_property_interior i ON i.propertyId=held.propertyId "
            "JOIN rps_property_archive_scene s ON s.propertyId=held.propertyId "
            "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=held.propertyId "
            "WHERE held.ownerGuid={} AND held.bnetAccountId={} AND held.unitId={} AND held.templateId={} AND held.mapId={} "
            "AND u.status={} AND u.contract IN (1,2) AND u.ownerGuid=held.ownerGuid AND u.templateId=held.templateId "
            "AND u.mapId=held.mapId AND u.propertyId IS NULL AND u.paidUntil=0 "
            "AND held.archivedAt IS NOT NULL AND newer.propertyId IS NULL",
            owner, account, unitId, templateId, mapId, uint32(Market::Parked));
    }

    bool RestoreNextId()
    {
        // The original, non-commercial pilot can run without the transfer migration.
        QueryResult schema = CharacterDatabase.Query("SELECT COUNT(*),COUNT(c.column_name) FROM information_schema.tables t "
            "LEFT JOIN information_schema.columns c ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "AND c.column_name='propertyId' AND c.data_type='bigint' "
            "WHERE t.table_schema=DATABASE() AND t.table_name='rps_property_transfer'");
        if (!schema || (*schema)[0].GetUInt64() != (*schema)[1].GetUInt64())
        {
            TC_LOG_ERROR("housing", "RPS cannot determine whether property IDs have been retired.");
            return false;
        }
        HistoryAvailable = (*schema)[0].GetUInt64() != 0;
        if (!HistoryAvailable)
            return true;
        QueryResult result = CharacterDatabase.Query("SELECT CAST(COALESCE(MAX(propertyId),0) AS UNSIGNED) FROM rps_property_transfer");
        if (!result || (*result)[0].GetUInt64() > 92233719)
        {
            TC_LOG_ERROR("housing", "RPS cannot restore the property ID sequence from transfer history.");
            return false;
        }
        EnsureNextId((*result)[0].GetUInt64() + 1);
        return true;
    }

    bool Initialize()
    {
        if (TransferReady)
            return true;
        if (!HistoryAvailable)
        {
            TC_LOG_ERROR("housing", "RPS property trade disabled: missing transfer history migration.");
            return false;
        }
        QueryResult result = CharacterDatabase.Query("SELECT COUNT(*) FROM information_schema.tables "
            "WHERE table_schema=DATABASE() AND engine='InnoDB' AND table_name IN "
            "('rps_property_archive_scene','rps_property_archive_rooms','rps_property_archive_decor',"
            "'rps_property_archive_fixtures','rps_property_archive_catalog','rps_property_archive_wmo',"
            "'rps_property_transfer','rps_property_delivery')");
        if (!result || (*result)[0].GetUInt64() != 8)
        {
            TC_LOG_ERROR("housing", "RPS property trade disabled: incomplete InnoDB transfer archive.");
            return false;
        }
        // An INSERT ... SELECT * archive must have exactly the live column order
        // and types. Reject schema drift before offering a payment to the client.
        QueryResult shape = CharacterDatabase.Query("SELECT COUNT(*),COUNT(live.column_name),"
            "(SELECT COUNT(*) FROM information_schema.columns WHERE table_schema=DATABASE() AND table_name IN "
            "('rps_property_scene','rps_property_rooms','rps_property_decor','rps_property_fixtures',"
            "'rps_property_catalog','rps_property_wmo')) "
            "FROM information_schema.columns a LEFT JOIN information_schema.columns live "
            "ON live.table_schema=a.table_schema AND live.table_name=REPLACE(a.table_name,'_archive_','_') "
            "AND live.column_name=a.column_name AND live.ordinal_position=a.ordinal_position AND live.column_type=a.column_type "
            "WHERE a.table_schema=DATABASE() AND a.table_name IN "
            "('rps_property_archive_scene','rps_property_archive_rooms','rps_property_archive_decor',"
            "'rps_property_archive_fixtures','rps_property_archive_catalog','rps_property_archive_wmo')");
        QueryResult history = CharacterDatabase.Query("SELECT COUNT(*) FROM information_schema.columns "
            "WHERE table_schema=DATABASE() AND ((table_name='rps_property_transfer' AND column_name IN "
            "('propertyId','templateId','unitId','generation','ownerGuid','bnetAccountId','profileId','mapId','purchasedAt','archivedAt')) "
            "OR (table_name='rps_property_delivery' AND column_name IN ('propertyId','houseDecorId','quantity')))");
        if (!shape || (*shape)[0].GetUInt64() != (*shape)[1].GetUInt64() || (*shape)[0].GetUInt64() != (*shape)[2].GetUInt64()
            || !history || (*history)[0].GetUInt64() != 13)
        {
            TC_LOG_ERROR("housing", "RPS property trade disabled: archive columns differ from the live schema.");
            return false;
        }
        QueryResult links = CharacterDatabase.Query("SELECT COUNT(*),COUNT(c.column_name) FROM information_schema.tables t "
            "LEFT JOIN information_schema.columns c ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "AND c.column_name='propertyId' AND c.data_type='bigint' "
            "WHERE t.table_schema=DATABASE() AND t.table_name='rps_property_interior'");
        if (!links || (*links)[0].GetUInt64() != (*links)[1].GetUInt64())
            return false;
        InteriorSchema = (*links)[0].GetUInt64() != 0;
        TransferReady = true;
        return true;
    }

    bool InitializeInteriors()
    {
        // Reading archived interiors may be enabled even with payments off.
        if (!Initialize() || !InteriorSchema)
            return false;
        // A unique single-column predecessor is the inter-transaction lock.
        // An ordinary index (or a composite unique key) permits double use.
        QueryResult shape = CharacterDatabase.Query(
            "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
            "ON c.table_schema=t.table_schema AND c.table_name=t.table_name WHERE c.table_schema=DATABASE() "
            "AND c.table_name='rps_property_interior' AND t.engine='InnoDB' AND c.data_type='bigint' "
            "AND c.column_name IN ('propertyId','interiorId','previousPropertyId')");
        QueryResult keys = CharacterDatabase.Query(
            "SELECT COUNT(DISTINCT indexedColumn) FROM (SELECT MIN(column_name) AS indexedColumn "
            "FROM information_schema.statistics WHERE table_schema=DATABASE() AND table_name='rps_property_interior' "
            "AND non_unique=0 GROUP BY index_name HAVING COUNT(*)=1) uniqueKeys "
            "WHERE indexedColumn IN ('propertyId','previousPropertyId')");
        return shape && keys && (*shape)[0].GetUInt64() == 3 && (*keys)[0].GetUInt64() == 2;
    }

    bool AppendPurchase(CharacterDatabaseTransaction const& tx, Player& actor, Record const& target, Record const& source,
        uint64 unitId, uint64 interiorId, uint64 archiveId, bool resume, uint64 furnishedFrom)
    {
        if (!unitId || !CheckActor(&actor, target, source) || bool(interiorId) != bool(archiveId)
            || (resume && !archiveId)
            || (furnishedFrom && (archiveId || resume || !Market::HandoverEnabled() || !Market::InteriorsEnabled()
                || !Furnishing::Installed() || furnishedFrom == target.Id))
            || (!Market::InteriorsEnabled() && (interiorId || unitId != source.Id))
            || (source.MapId == MapManager::PropertyWmoMapId && !Wmo::HasShell(source.Id)))
            return false;

        uint64 const rooms = Housing::ReservePropertyIds(false);
        uint64 const decor = Housing::ReservePropertyIds(true);
        if (rooms + RoomLimit > (uint64(1) << 40) || decor + DecorLimit > (uint64(1) << 63))
            return false;

        tx->PAppend("INSERT INTO rps_property_transfer(propertyId,templateId,unitId,generation,ownerGuid,bnetAccountId,profileId,mapId,purchasedAt) "
            "SELECT u.propertyId,u.templateId,u.unitId,u.generation,u.ownerGuid,{},{},u.mapId,UNIX_TIMESTAMP() "
            "FROM rps_property_unit u JOIN rps_property t ON t.propertyId=u.templateId AND t.mapId=u.mapId "
            "WHERE u.unitId={} AND u.templateId={} AND u.propertyId={} AND u.ownerGuid={} AND u.mapId={} AND u.status={}",
            target.Account, target.Profile, unitId, source.Id, target.Id, target.Owner, target.MapId, uint32(Market::Owned));
        RequireOne(tx);
        tx->PAppend("INSERT INTO rps_property(propertyId,ownerGuid,bnetAccountId,profileId,mapId,generation) "
            "SELECT propertyId,ownerGuid,bnetAccountId,profileId,mapId,generation FROM rps_property_transfer "
            "WHERE propertyId={} AND archivedAt IS NULL", target.Id);
        RequireOne(tx);
        if (archiveId)
        {
            // A pending offer is still bound to the old address, even when
            // creation of new offers has been turned off since the quote.
            if (Furnishing::Installed())
                tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE EXISTS (SELECT 1 FROM rps_property_furnishing f WHERE f.propertyId={} AND f.activeUnitId IS NOT NULL)",
                    archiveId);

            // Store already advanced the locked address to Owned. Only the
            // snapshot immediately preceding the reservation can resume it.
            if (resume)
                tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM rps_property_transfer held JOIN rps_property_unit u "
                    "ON u.unitId=held.unitId AND u.generation=held.generation+2 "
                    "WHERE held.propertyId={} AND held.unitId={} AND u.propertyId={} AND u.status={} "
                    "AND u.contract IN (1,2) AND u.ownerGuid=held.ownerGuid AND u.templateId=held.templateId "
                    "AND u.mapId=held.mapId AND u.paidUntil=0 AND held.archivedAt IS NOT NULL)",
                    archiveId, unitId, target.Id, uint32(Market::Owned));

            // Pin the exact quoted generation. The pointer insert and the
            // charge, scene and receipt all commit or roll back together.
            tx->PAppend("INSERT INTO rps_property_interior(propertyId,interiorId,previousPropertyId) "
                "SELECT {},i.interiorId,i.propertyId FROM rps_property_interior i "
                "JOIN rps_property_transfer t ON t.propertyId=i.propertyId "
                "JOIN rps_property_transfer originRow ON originRow.propertyId=i.interiorId "
                "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=i.propertyId "
                "WHERE i.propertyId={} AND i.interiorId={} AND t.ownerGuid={} AND t.bnetAccountId={} "
                "AND t.templateId={} AND t.mapId={} AND t.archivedAt IS NOT NULL AND newer.propertyId IS NULL "
                "AND originRow.ownerGuid=t.ownerGuid AND originRow.bnetAccountId=t.bnetAccountId "
                "AND originRow.templateId=t.templateId AND originRow.mapId=t.mapId "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_unit u WHERE u.unitId=t.unitId "
                "AND u.status={} AND u.generation=t.generation+1)",
                target.Id, archiveId, interiorId, target.Owner, target.Account, source.Id, source.MapId, uint32(Market::Parked));
            RequireOne(tx);
            RestoreLayout(tx, archiveId, target, rooms, decor);
        }
        else
        {
            if (Market::InteriorsEnabled())
                tx->PAppend("INSERT INTO rps_property_interior(propertyId,interiorId,previousPropertyId) VALUES ({},{},NULL)",
                    target.Id, target.Id);
            tx->PAppend("INSERT INTO rps_property_scene(propertyId,houseId,houseLevel,houseSize,houseType,createTime) "
                "SELECT {},{},houseLevel,houseSize,houseType,UNIX_TIMESTAMP() FROM rps_property_scene WHERE propertyId={}",
                target.Id, target.Account, source.Id);
            RequireOne(tx);
            if (furnishedFrom)
            {
                // A furnishing decision authorizes this exact target, not a
                // general right to import another character's archive.
                tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM rps_property_furnishing f JOIN rps_property_transfer t "
                    "ON t.propertyId=f.propertyId AND t.unitId=f.unitId "
                    "JOIN rps_property_unit u ON u.unitId=f.unitId AND u.propertyId=f.targetPropertyId "
                    "AND u.templateId=t.templateId AND u.mapId=t.mapId AND u.generation>t.generation "
                    "WHERE f.propertyId={} AND f.targetPropertyId={} AND f.unitId={} AND f.activeUnitId IS NULL "
                    "AND t.templateId={} AND t.mapId={} AND t.archivedAt IS NOT NULL AND u.ownerGuid={} AND u.status={} "
                    "AND EXISTS (SELECT 1 FROM rps_property_archive_scene WHERE propertyId=t.propertyId) "
                    "AND NOT EXISTS (SELECT 1 FROM rps_property_archive_fixtures WHERE propertyId=t.propertyId) "
                    "AND NOT EXISTS (SELECT 1 FROM rps_property_archive_decor WHERE propertyId=t.propertyId "
                    "AND (sourceType NOT IN (0,3) OR LENGTH(sourceValue)<>0)))",
                    furnishedFrom, target.Id, unitId, source.Id, target.MapId, target.Owner, uint32(Market::Owned));
                RestoreLayout(tx, furnishedFrom, target, rooms, decor, true);
            }
            else
                CopyLayout(tx, source.Id, target.Id, rooms, decor);
        }
        if (target.MapId == MapManager::PropertyWmoMapId)
        {
            Position lower, upper;
            if (!Wmo::GetBounds(lower, upper))
                return false;
            tx->PAppend("INSERT INTO rps_property_wmo (propertyId,entry,posX,posY,posZ,orientation) "
                "SELECT {},entry,posX,posY,posZ,orientation FROM rps_property_wmo WHERE propertyId={}", target.Id, source.Id);
            RequireOne(tx);
            // A template can have changed while the market was offline. The
            // restored layout must still be anchored to the identical shell.
            if (archiveId || furnishedFrom)
                tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM rps_property_archive_wmo a JOIN rps_property_wmo w "
                    "ON a.entry=w.entry AND a.posX=w.posX AND a.posY=w.posY AND a.posZ=w.posZ "
                    "AND a.orientation=w.orientation WHERE a.propertyId={} AND w.propertyId={})",
                    archiveId ? archiveId : furnishedFrom, target.Id);

            // Validate both the starter kit and archived scenes before the
            // wallet commits. Use the same inclusive float bounds as Housing.
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM (SELECT posX,posY,posZ FROM rps_property_wmo WHERE propertyId={} "
                "UNION ALL SELECT posX,posY,posZ FROM rps_property_decor WHERE propertyId={}) placement "
                "WHERE placement.posX NOT BETWEEN {} AND {} "
                "OR placement.posY NOT BETWEEN {} AND {} OR placement.posZ NOT BETWEEN {} AND {})",
                target.Id, target.Id,
                double(lower.GetPositionX()), double(upper.GetPositionX()), double(lower.GetPositionY()),
                double(upper.GetPositionY()), double(lower.GetPositionZ()), double(upper.GetPositionZ()));
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(1) FROM rps_property_decor WHERE propertyId={} AND houseDecorId IN ({},{}))>1 "
                "OR EXISTS (SELECT houseDecorId FROM (SELECT houseDecorId,quantity AS qty FROM rps_property_catalog WHERE propertyId={} "
                "UNION ALL SELECT houseDecorId,1 FROM rps_property_decor WHERE propertyId={}) doors "
                "WHERE doors.houseDecorId IN ({},{}) GROUP BY houseDecorId HAVING SUM(qty)>1)",
                target.Id, STARTER_DOOR_DECOR_ID_ALLIANCE, STARTER_DOOR_DECOR_ID_HORDE,
                target.Id, target.Id, STARTER_DOOR_DECOR_ID_ALLIANCE, STARTER_DOOR_DECOR_ID_HORDE);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_rooms WHERE propertyId={})<>1 OR EXISTS "
                "(SELECT 1 FROM rps_property_rooms WHERE propertyId={} AND "
                "(slotIndex<>0 OR gridX<>0 OR gridY<>0 OR floorIndex<>0 OR orientation<>0 OR mirrored<>0))", target.Id, target.Id);
        }
        return true;
    }

    bool AppendSale(CharacterDatabaseTransaction const& tx, Player* actor, Record const& target, Record const& source,
        uint64 unitId, bool automatic, bool park, Record const* successor)
    {
        if (automatic && !actor)
            actor = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(target.Owner));
        if (!unitId || !CheckActor(actor, target, source, automatic) || (park && automatic)
            || (successor && (automatic || park || !Market::HandoverEnabled() || !Market::InteriorsEnabled()
                || !successor->Id || successor->Id == target.Id || successor->Id == source.Id
                || !successor->Owner || successor->Owner == target.Owner || !successor->Account
                || !successor->Profile || successor->Profile > 63 || successor->MapId != target.MapId))
            || (!Market::InteriorsEnabled() && (park || unitId != source.Id)))
            return false;
        if (park)
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_property_unit u WHERE u.unitId={} AND u.contract IN (1,2) "
                "AND u.mapId={} AND u.paidUntil=0 AND u.accessMask=0 "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_key k WHERE k.unitId=u.unitId))", unitId, target.MapId);

        // A sold scene must have been issued by the market. A GM's template,
        // a legacy property or a different owner's scene must never be retired.
        if (successor)
            tx->PAppend("UPDATE rps_property_transfer AS t JOIN rps_property p ON p.propertyId=t.propertyId AND p.generation=t.generation "
                "JOIN rps_property_unit u ON u.unitId=t.unitId AND u.templateId=t.templateId "
                "SET t.archivedAt=UNIX_TIMESTAMP() WHERE t.unitId={} AND t.propertyId={} AND t.templateId={} AND t.archivedAt IS NULL "
                "AND t.ownerGuid={} AND t.bnetAccountId={} AND t.profileId={} AND t.mapId={} "
                "AND p.ownerGuid=t.ownerGuid AND p.bnetAccountId=t.bnetAccountId AND p.profileId=t.profileId AND p.mapId=t.mapId "
                "AND u.status={} AND u.generation=t.generation+1 AND u.propertyId={} AND u.ownerGuid={} "
                "AND u.ownerGuid<>t.ownerGuid AND u.propertyId<>t.propertyId AND u.mapId=t.mapId "
                "AND u.contract=0 AND u.paidUntil>0 AND u.accessMask=0 "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_key k WHERE k.unitId=u.unitId)",
                unitId, target.Id, source.Id, target.Owner, target.Account, target.Profile, target.MapId,
                uint32(Market::Owned), successor->Id, successor->Owner);
        else
            tx->PAppend("UPDATE rps_property_transfer t JOIN rps_property p ON p.propertyId=t.propertyId AND p.generation=t.generation "
                "JOIN rps_property_unit u ON u.unitId=t.unitId AND u.templateId=t.templateId "
                "SET t.archivedAt=UNIX_TIMESTAMP() WHERE t.unitId={} AND t.propertyId={} AND t.templateId={} AND t.archivedAt IS NULL "
                "AND t.ownerGuid={} AND t.bnetAccountId={} AND t.profileId={} AND t.mapId={} "
                "AND p.ownerGuid=t.ownerGuid AND p.bnetAccountId=t.bnetAccountId AND p.profileId=t.profileId AND p.mapId=t.mapId "
                "AND u.status={} AND u.generation=t.generation+1 AND u.propertyId IS NULL AND u.ownerGuid={}",
                unitId, target.Id, source.Id, target.Owner, target.Account, target.Profile, target.MapId,
                uint32(park ? Market::Parked : Market::Closed), park ? target.Owner : 0);
        RequireOne(tx);
        if (Market::InteriorsEnabled())
        {
            // A legacy purchase made with the feature disabled has no link yet.
            // Keep an existing chain intact when retiring a restored scene.
            tx->PAppend("INSERT INTO rps_property_interior(propertyId,interiorId,previousPropertyId) "
                "SELECT t.propertyId,t.propertyId,NULL FROM rps_property_transfer t "
                "LEFT JOIN rps_property_interior i ON i.propertyId=t.propertyId "
                "WHERE t.propertyId={} AND i.propertyId IS NULL", target.Id);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_property_interior WHERE previousPropertyId={})", target.Id);
        }

        // LockForSale already prevented new visits and excluded this property
        // from the owner's background saves. Capture the latest in-memory edits
        // in this same transaction, before copying any part of the archive.
        if (Housing* scene = actor ? actor->GetHousingByPropertyId(target.Id) : nullptr)
        {
            if (scene->GetOwnerGuid() != actor->GetGUID() || scene->GetPropertyId() != target.Id || scene->NativeMutationBlocked())
                return false;
            // The editor does not load fixtures yet. Do not silently erase
            // them before checking whether a furnishing offer is safe.
            if (!automatic && !park && Market::HandoverEnabled())
                tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE EXISTS (SELECT 1 FROM rps_property_fixtures WHERE propertyId={})", target.Id);
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE NOT ({})",
                CanArchiveSql(target.Id));
            scene->SaveToDB(tx);
        }
        tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE NOT ({})",
            CanArchiveSql(target.Id));
        for (char const* table : { "scene", "rooms", "decor", "catalog", "fixtures", "wmo" })
        {
            tx->PAppend("INSERT INTO rps_property_archive_{} SELECT * FROM rps_property_{} WHERE propertyId={}",
                table, table, target.Id);
            if (std::string_view(table) == "scene")
                RequireOne(tx);
        }

        RpsCollection::NativeDyes::ArchiveCatalog(tx, target.Id);
        // The archive has independent keys. Only the live record is removed.
        // FK checks prevent late old-scene inserts from recreating its children.
        tx->PAppend("DELETE FROM rps_property WHERE propertyId={} AND ownerGuid={} AND bnetAccountId={} AND profileId={}",
            target.Id, target.Owner, target.Account, target.Profile);
        RequireOne(tx);
        return true;
    }

    void PublishPurchase(Record const& target, Record const& source)
    {
        if (target.MapId == MapManager::PropertyWmoMapId)
            Wmo::PublishCopy(source.Id, target.Id);
    }

    void PublishSale(Record const& sold)
    {
        if (sold.MapId == MapManager::PropertyWmoMapId)
            Wmo::Forget(sold.Id);
    }
}
