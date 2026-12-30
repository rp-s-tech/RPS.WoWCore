#include "RoleplayCollectionLoad.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayWorldModels.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "HousingMgr.h"
#include "Log.h"
#include <algorithm>
#include <initializer_list>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace RpsCollection::World
{
    namespace
    {
        bool CheckMetadata(QueryResult rows, std::initializer_list<std::string_view> required)
        {
            std::set<std::string_view> missing(required);
            if (rows)
            {
                do
                    missing.erase(rows->Fetch()[0].GetStringView());
                while (rows->NextRow());
            }
            if (missing.empty())
                return true;
            TC_LOG_ERROR("housing", "RPS collection missing or incompatible schema: {}", *missing.begin());
            return false;
        }

        // Missing tables or columns are fatal for a normal core query. Check
        // every participant of the writer transaction before reading any data.
        bool CheckSchema()
        {
            if (!CheckMetadata(CharacterDatabase.Query(
                "SELECT CONCAT(c.table_name,':',c.data_type,':',GROUP_CONCAT(c.column_name ORDER BY CAST(c.column_name AS BINARY))) "
                "FROM information_schema.columns c JOIN information_schema.tables t "
                "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
                "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' "
                "AND (c.table_name LIKE 'rps_collection_%' OR c.table_name LIKE 'rps_world_decor%') "
                "AND ((c.data_type IN ('bigint','int','tinyint') AND c.column_type LIKE '%unsigned') "
                "OR c.column_type IN ('float','double','blob','varbinary(191)')) "
                "AND ((c.column_name<>'worldObjectId' AND c.is_nullable='NO' AND c.extra NOT LIKE '%GENERATED%') "
                "OR (c.column_name='worldObjectId' AND c.extra LIKE '%STORED GENERATED%' AND c.is_nullable='YES' "
                "AND LOWER(REPLACE(REPLACE(REPLACE(REPLACE(c.generation_expression,' ',''),'(',''),')',''),'`',''))="
                "'casewhenscopetype=0thenobjectidelsenullend')) GROUP BY c.table_name,c.data_type"),
                {
                    "rps_collection_item:bigint:authorGuid,itemId,revision",
                    "rps_collection_item:int:bnetAccountId,decorEntry,dye0,dye1,dye2,goEntry,pairVersion",
                    "rps_collection_item:tinyint:form,origin,state",
                    "rps_collection_item:varbinary:sourceKey",
                    "rps_collection_placement:bigint:itemId,objectId,phaseId,placerGuid,scopeId,unitId,worldObjectId",
                    "rps_collection_placement:tinyint:objectType,scopeType",
                    "rps_collection_placement:int:generation,layerMask,mapId",
                    "rps_collection_placement:float:posX,posY,posZ,rotW,rotX,rotY,rotZ,scale",
                    "rps_collection_grant:bigint:characterGuid,expiresAt,itemId,revision,scopeId,unitId",
                    "rps_collection_grant:tinyint:scopeType",
                    "rps_collection_grant:int:actions,generation",
                    "rps_collection_receipt:bigint:actorGuid,createdAt,requestId",
                    "rps_collection_receipt:blob:payload,result",
                    "rps_collection_pair:int:decorEntry,fileDataId,goEntry,version",
                    "rps_collection_pair:tinyint:enabled",
                    "rps_world_decor:bigint:creatorGuid,id,nonce,ownerGuid,phaseId,revision",
                    "rps_world_decor:int:decorEntry,layerMask,mapId",
                    "rps_world_decor:float:posX,posY,posZ,rotW,rotX,rotY,rotZ,scale",
                    "rps_world_decor:tinyint:removed",
                    "rps_world_decor_link:bigint:childId,parentId",
                    "rps_world_decor_link:double:localX,localY,localZ,rotW,rotX,rotY,rotZ",
                    "rps_world_decor_guard:tinyint:id",
                    "rps_world_decor_dye:bigint:id",
                    "rps_world_decor_dye:int:dye0,dye1,dye2"
                }))
                return false;

            // Check the whole key in order, never just column_key or the
            // index name. A prefix index cannot establish source identity.
            if (!CheckMetadata(CharacterDatabase.Query(
                "SELECT CONCAT(table_name,':',IF(index_name='PRIMARY','PRIMARY',IF(non_unique=0,'UNIQUE','KEY')),':',"
                "GROUP_CONCAT(column_name ORDER BY seq_in_index)) FROM information_schema.statistics "
                "WHERE table_schema=DATABASE() AND (table_name LIKE 'rps_collection_%' OR table_name LIKE 'rps_world_decor%') "
                "GROUP BY table_name,index_name,non_unique HAVING COUNT(sub_part)=0 AND COUNT(column_name)=COUNT(*)"),
                {
                    "rps_collection_item:PRIMARY:itemId",
                    "rps_collection_item:UNIQUE:sourceKey",
                    "rps_collection_item:KEY:bnetAccountId,state,form,goEntry,itemId",
                    "rps_collection_item:KEY:bnetAccountId,state,form,decorEntry,itemId",
                    "rps_collection_placement:PRIMARY:itemId",
                    "rps_collection_placement:UNIQUE:objectType,worldObjectId",
                    "rps_collection_placement:UNIQUE:scopeType,scopeId,unitId,objectType,objectId",
                    "rps_collection_placement:UNIQUE:itemId,scopeType,scopeId,unitId,generation",
                    "rps_collection_grant:PRIMARY:itemId,characterGuid",
                    "rps_collection_grant:KEY:characterGuid,expiresAt",
                    "rps_collection_grant:KEY:itemId,scopeType,scopeId,unitId,generation",
                    "rps_collection_receipt:PRIMARY:actorGuid,requestId",
                    "rps_collection_pair:PRIMARY:version,goEntry",
                    "rps_collection_pair:UNIQUE:version,decorEntry",
                    "rps_world_decor:PRIMARY:id",
                    "rps_world_decor_link:PRIMARY:childId",
                    "rps_world_decor_guard:PRIMARY:id",
                    "rps_world_decor_dye:PRIMARY:id"
                }))
                return false;

            return CheckMetadata(CharacterDatabase.Query(
                "SELECT CONCAT(k.table_name,':',GROUP_CONCAT(k.column_name ORDER BY k.ordinal_position),':',"
                "k.referenced_table_name,':',GROUP_CONCAT(k.referenced_column_name ORDER BY k.ordinal_position),':',"
                "IF(r.delete_rule='CASCADE','cascade','restrict')) FROM information_schema.key_column_usage k "
                "JOIN information_schema.referential_constraints r ON r.constraint_schema=k.constraint_schema "
                "AND r.table_name=k.table_name AND r.constraint_name=k.constraint_name "
                "WHERE k.table_schema=DATABASE() AND k.referenced_table_schema=DATABASE() "
                "AND k.table_name IN ('rps_collection_grant','rps_collection_placement') "
                "GROUP BY k.table_name,k.constraint_name,k.referenced_table_name,r.delete_rule"),
                {
                    "rps_collection_placement:itemId:rps_collection_item:itemId:restrict",
                    "rps_collection_grant:itemId,scopeType,scopeId,unitId,generation:"
                    "rps_collection_placement:itemId,scopeType,scopeId,unitId,generation:cascade"
                });
        }

        // Property tables are optional when Homes is off. Check their columns
        // before issuing a normal query, including nullable vacant unit IDs.
        // MariaDB reports signed room coordinates as int(11), MySQL as int.
        // DATA_TYPE omits the display width on both engines.
        bool CheckHomeSchema()
        {
            QueryResult schema = CharacterDatabase.Query(
                "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
                "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
                "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND c.extra NOT LIKE '%GENERATED%' "
                "AND (c.is_nullable='NO' OR (c.table_name='rps_property_unit' AND c.column_name='propertyId')) "
                "AND (c.column_type LIKE '%unsigned' OR c.column_type IN ('float','varchar(128)') "
                "OR (c.table_name='rps_property_rooms' AND c.data_type='int')) "
                "AND ((c.table_name='rps_property' AND ("
                "(c.data_type='bigint' AND c.column_name IN ('propertyId','ownerGuid')) OR "
                "(c.data_type='int' AND c.column_name IN ('bnetAccountId','mapId','generation')))) OR "
                "(c.table_name='rps_property_unit' AND ("
                "(c.data_type='bigint' AND c.column_name IN ('unitId','templateId','propertyId','ownerGuid','paidUntil')) OR "
                "(c.data_type='int' AND c.column_name IN ('mapId','generation')) OR "
                "(c.data_type='tinyint' AND c.column_name IN ('status','contract')))) OR "
                "(c.table_name='rps_property_rooms' AND ("
                "(c.data_type='bigint' AND c.column_name IN ('propertyId','id')) OR "
                "(c.data_type='int' AND c.column_name IN ('gridX','gridY','floorIndex') AND c.column_type NOT LIKE '%unsigned') OR "
                "(c.data_type='int' AND c.column_name='orientation' AND c.column_type LIKE '%unsigned'))) OR "
                "(c.table_name='rps_property_decor' AND ("
                "(c.data_type='bigint' AND c.column_name IN ('propertyId','id','roomGuid','placementTime','petGuid','parentDecorGuid')) OR "
                "(c.data_type='int' AND c.column_name IN ('houseDecorId','dyeSlot0','dyeSlot1','dyeSlot2')) OR "
                "(c.data_type='float' AND c.column_name IN ('posX','posY','posZ','rotX','rotY','rotZ','rotW','scale')) OR "
                "(c.data_type='tinyint' AND c.column_name IN ('locked','sourceType','petFlag')) OR "
                "(c.data_type='varchar' AND c.column_name='sourceValue'))))");
            if (!schema || schema->Fetch()[0].GetUInt64() != 5 + 9 + 6 + 22)
            {
                TC_LOG_ERROR("housing", "RPS collection missing or incompatible property schema");
                return false;
            }
            return true;
        }

        bool ValidStaff(Item const& item)
        {
            if (item.Account || item.Status != State::Placed || !item.Placed || item.Placed->Location.Type != Area::World)
                return false;
            // Converting back to decor releases the pin, including for a
            // synthetic model. It must not turn into a permanent GO binding.
            if (item.Kind == Form::Decor)
                return !item.Go && !item.PairVersion;

            constexpr Id staffBase = Id(1) << 63;
            if (item.Kind != Form::GameObject || !item.Go || !item.PairVersion || item.Author != item.Placed->Placer
                || item.Placed->Object >= staffBase || item.Key != staffBase + item.Placed->Object
                || !(item.Placed->Scale >= 0.1f && item.Placed->Scale <= 3.f))
                return false;
            Pair const pair = FindStaffPair(item.Decor, item.Go, item.PairVersion);
            return pair.Enabled && pair.Decor == item.Decor && pair.Go == item.Go && pair.Version == item.PairVersion
                && pair.Version == StaffPairVersion(pair.File);
        }

        bool ValidDecor(Item const& item)
        {
            bool const staff = item.Source == Origin::Staff;
            if (staff && !ValidStaff(item))
                return false;
            if (RpsWorldDecor::Models::IsReserved(item.Decor))
                return staff && item.Colors == decltype(item.Colors){}
                    && !sHouseDecorStore.HasRecord(item.Decor) && RpsWorldDecor::Models::IsModel(item.Decor);
            if (!sHouseDecorStore.HasRecord(item.Decor)
                || (item.Kind == Form::GameObject && !staff
                    && (!item.Go || !item.PairVersion || !item.Placed || item.Source != Origin::Personal)))
                return false;
            if (item.Colors == decltype(item.Colors){})
                return true;

            // Channel numbers may be sparse. Slot order is not a channel ID.
            auto const slots = sHousingMgr.GetDyeSlotsForDecor(item.Decor);
            for (std::size_t channel = 0; channel < item.Colors.size(); ++channel)
            {
                if (!item.Colors[channel])
                    continue;
                auto const* color = sDyeColorStore.LookupEntry(item.Colors[channel]);
                if (!color || color->ItemID <= 0 || !std::ranges::any_of(slots, [channel](auto slot)
                    { return slot && slot->Channel == int32(channel); }))
                    return false;
            }
            return true;
        }

        Item ReadItem(Field const* f)
        {
            Item item;
            item.Key = f[0].GetUInt64();
            item.Revision = f[1].GetUInt64();
            item.Author = f[2].GetUInt64();
            item.Account = f[3].GetUInt32();
            item.Source = Origin(f[4].GetUInt8());
            item.Kind = Form(f[5].GetUInt8());
            item.Status = State(f[6].GetUInt8());
            item.Go = f[7].GetUInt32();
            item.Decor = f[8].GetUInt32();
            item.PairVersion = f[9].GetUInt32();
            item.Colors = { f[10].GetUInt32(), f[11].GetUInt32(), f[12].GetUInt32() };
            if (!f[14].IsNull())
            {
                Placement& p = item.Placed.emplace();
                p.Object = f[14].GetUInt64();
                p.Placer = f[15].GetUInt64();
                p.Location = { Area(f[16].GetUInt8()), f[17].GetUInt64(), f[18].GetUInt32(), f[19].GetUInt32(),
                    f[20].GetUInt64(), f[21].GetUInt32(), f[22].GetUInt64() };
                p.Position = { float(f[23].GetDouble()), float(f[24].GetDouble()), float(f[25].GetDouble()) };
                p.Rotation = { float(f[26].GetDouble()), float(f[27].GetDouble()), float(f[28].GetDouble()), float(f[29].GetDouble()) };
                p.Scale = float(f[30].GetDouble());
            }
            return item;
        }

        // Keep the empty-snapshot sentinel. A missing placement, invalid state
        // or pending operation must reach validation, never become free stock.
        // Widen FLOAT like WorldDecorStore to preserve exact poses on the wire.
        QueryResult ReadWorldSnapshot()
        {
            QueryResult rows = CharacterDatabase.Query(
                "SELECT i.itemId,i.revision,i.authorGuid,i.bnetAccountId,i.origin,i.form,i.state,i.goEntry,i.decorEntry,"
                "i.pairVersion,i.dye0,i.dye1,i.dye2,i.sourceKey,p.objectId,p.placerGuid,p.scopeType,p.scopeId,p.mapId,"
                "p.generation,p.phaseId,p.layerMask,p.unitId,CAST(p.posX AS DOUBLE) AS posX,CAST(p.posY AS DOUBLE) AS posY,"
                "CAST(p.posZ AS DOUBLE) AS posZ,CAST(p.rotX AS DOUBLE) AS rotX,CAST(p.rotY AS DOUBLE) AS rotY,"
                "CAST(p.rotZ AS DOUBLE) AS rotZ,CAST(p.rotW AS DOUBLE) AS rotW,CAST(p.scale AS DOUBLE) AS scale "
                "FROM (SELECT 1) s LEFT JOIN (rps_collection_item i LEFT JOIN rps_collection_placement p ON p.itemId=i.itemId) "
                "ON i.state=0 OR i.state>=4 OR (i.state=1 AND (p.itemId IS NULL OR p.scopeType=0)) "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_placement a LEFT JOIN rps_collection_item b ON b.itemId=a.itemId "
                "WHERE b.itemId IS NULL OR b.state<>1 OR b.form<>a.objectType OR a.objectType>1 OR a.scopeType>1 "
                "OR a.objectId=0 OR a.placerGuid=0 OR (a.scopeType=0 AND (a.worldObjectId IS NULL OR a.worldObjectId<>a.objectId "
                "OR a.generation<>0))) "
                "ORDER BY i.itemId");
            return rows;
        }

        // Read shelf, world and homes in one statement. A concurrent transfer
        // must never appear in two snapshots or disappear between two reads.
        // Address generation is independent of the test home's registry generation.
        QueryResult ReadSnapshotWithHomes()
        {
            QueryResult homes = CharacterDatabase.Query(
                "SELECT i.itemId,i.revision,i.authorGuid,i.bnetAccountId,i.origin,i.form,i.state,i.goEntry,i.decorEntry,"
                "i.pairVersion,i.dye0,i.dye1,i.dye2,i.sourceKey,p.objectId,p.placerGuid,p.scopeType,p.scopeId,p.mapId,"
                "p.generation,p.phaseId,p.layerMask,p.unitId,CAST(p.posX AS DOUBLE) AS posX,CAST(p.posY AS DOUBLE) AS posY,"
                "CAST(p.posZ AS DOUBLE) AS posZ,CAST(p.rotX AS DOUBLE) AS rotX,CAST(p.rotY AS DOUBLE) AS rotY,"
                "CAST(p.rotZ AS DOUBLE) AS rotZ,CAST(p.rotW AS DOUBLE) AS rotW,CAST(p.scale AS DOUBLE) AS scale "
                "FROM (SELECT 1) s LEFT JOIN (rps_collection_item i LEFT JOIN rps_collection_placement p ON p.itemId=i.itemId) "
                "ON i.state IN (0,1) OR i.state>=4 "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_placement a LEFT JOIN rps_collection_item b ON b.itemId=a.itemId "
                "WHERE b.itemId IS NULL OR b.state<>1 OR b.form<>a.objectType OR a.objectType>1 OR a.scopeType>1 "
                "OR a.objectId=0 OR a.placerGuid=0 OR (a.scopeType=0 AND (a.worldObjectId IS NULL OR a.worldObjectId<>a.objectId "
                "OR a.generation<>0))) "
                "AND NOT EXISTS (SELECT 1 FROM rps_collection_placement a JOIN rps_collection_item b ON b.itemId=a.itemId "
                "LEFT JOIN rps_property h ON h.propertyId=a.scopeId "
                "LEFT JOIN rps_property_unit u ON u.propertyId=a.scopeId "
                "LEFT JOIN rps_property_decor d ON d.propertyId=a.scopeId AND d.id=a.objectId "
                "LEFT JOIN rps_property_rooms room ON room.propertyId=d.propertyId AND room.id=d.roomGuid "
                "WHERE a.scopeType=1 AND (a.objectType<>1 OR a.phaseId<>0 OR a.layerMask<>1 OR a.worldObjectId IS NOT NULL "
                "OR h.propertyId IS NULL OR h.ownerGuid<>a.placerGuid OR h.mapId<>a.mapId OR a.mapId NOT IN (2783,5001) "
                "OR b.origin NOT IN (0,2) OR b.bnetAccountId=0 OR h.bnetAccountId<>b.bnetAccountId "
                "OR EXISTS (SELECT 1 FROM rps_property_unit t WHERE t.templateId=a.scopeId) "
                "OR (a.unitId=0 AND (u.unitId IS NOT NULL OR a.generation<>0 OR h.generation<>1)) "
                "OR (a.unitId<>0 AND (u.unitId IS NULL OR u.unitId<>a.unitId OR u.status<>3 OR u.ownerGuid<>h.ownerGuid "
                "OR u.mapId<>h.mapId OR a.generation=0 OR u.generation<>a.generation OR h.generation<>a.generation)) "
                "OR d.id IS NULL OR d.houseDecorId<>b.decorEntry OR d.sourceType<>0 OR CAST(d.sourceValue AS BINARY)<>'RPS_COLLECTION' "
                "OR d.locked<>0 OR d.roomGuid=0 OR room.id IS NULL OR d.petGuid<>0 OR d.petFlag<>0 OR d.parentDecorGuid<>0 "
                "OR EXISTS (SELECT 1 FROM rps_property_decor c WHERE c.propertyId=d.propertyId AND c.parentDecorGuid=d.id) "
                "OR d.dyeSlot0<>b.dye0 OR d.dyeSlot1<>b.dye1 OR d.dyeSlot2<>b.dye2 "
                "OR d.posX<>a.posX OR d.posY<>a.posY OR d.posZ<>a.posZ OR d.scale<>a.scale "
                "OR d.rotX<>a.rotX OR d.rotY<>a.rotY OR d.rotZ<>a.rotZ OR d.rotW<>a.rotW)) "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_decor d LEFT JOIN rps_collection_placement a "
                "ON a.scopeType=1 AND a.scopeId=d.propertyId AND a.objectType=1 AND a.objectId=d.id "
                "WHERE CAST(d.sourceValue AS BINARY)='RPS_COLLECTION' AND a.itemId IS NULL) "
                "ORDER BY i.itemId");
            return homes;
        }
    }

    bool LoadWorldItems(std::vector<Item>& result)
    {
        bool const homesEnabled = HomesEnabled();
        if (!CheckSchema() || (homesEnabled && !CheckHomeSchema()))
            return false;

        QueryResult rows = homesEnabled ? ReadSnapshotWithHomes() : ReadWorldSnapshot();
        if (!rows)
        {
            TC_LOG_ERROR("housing", "RPS collection could not read a consistent placement snapshot");
            return false;
        }

        std::vector<Item> loaded;
        // World projections share the global ID space. Native decor IDs are
        // local to one property and may equal another property's or a world ID.
        std::unordered_map<Id, std::unordered_set<Id>> objects;
        do
        {
            Field const* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            Item const item = ReadItem(f);
            bool const home = item.Placed && item.Placed->Location.Type == Area::House;
            if (!IsValidItem(item) || !ValidDecor(item) || f[13].GetBinaryView().empty()
                || (!loaded.empty() && loaded.back().Key == item.Key)
                || (home && (!homesEnabled || item.Kind != Form::Decor))
                || (item.Placed && !objects[home ? item.Placed->Location.Scene : 0].insert(item.Placed->Object).second))
            {
                TC_LOG_ERROR("housing", "RPS collection invalid item or duplicate placement for item {}", item.Key);
                return false;
            }
            loaded.push_back(item);
        } while (rows->NextRow());

        // A retired item still owns its primary key. Include offered copies
        // and disabled home scenes in the trade limit without making them available.
        constexpr uint64 staffBase = uint64(1) << 63;
        QueryResult stock = CharacterDatabase.PQuery(
            "SELECT m.lastId,c.bnetAccountId,c.copies FROM "
            "(SELECT MAX(itemId) AS lastId FROM rps_collection_item WHERE itemId < {}) m "
            "LEFT JOIN (SELECT i.bnetAccountId,COUNT(*) AS copies FROM rps_collection_item i "
            "WHERE i.origin IN (0,2) AND (i.state=2 OR ({}=0 AND i.state=1 AND EXISTS "
            "(SELECT 1 FROM rps_collection_placement p WHERE p.itemId=i.itemId AND p.scopeType=1))) "
            "GROUP BY i.bnetAccountId) c ON 1=1", staffBase, uint32(homesEnabled));
        if (!stock)
        {
            InitializeTradeStock(staffBase);
            TC_LOG_ERROR("housing", "RPS collection could not verify ownership counts. Incoming trades disabled");
        }
        else
        {
            Field const& last = stock->Fetch()[0];
            uint64 const maximum = last.IsNull() ? 0 : last.GetUInt64();
            std::unordered_map<uint32, uint64> unloaded;
            do
            {
                Field const* f = stock->Fetch();
                if (!f[1].IsNull())
                    unloaded.emplace(f[1].GetUInt32(), f[2].GetUInt64());
            } while (stock->NextRow());
            InitializeTradeStock(maximum, std::move(unloaded));
        }
        result.swap(loaded);
        return true;
    }
}
