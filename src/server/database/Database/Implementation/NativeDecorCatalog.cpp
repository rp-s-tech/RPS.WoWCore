#include "NativeDecorCatalog.h"
#include "Field.h"
#include "MySQLConnection.h"
#include "QueryResult.h"
#include <atomic>
#include <memory>
#include <mutex>

namespace NativeDecorCatalog
{
    namespace
    {
        std::once_flag Probe;
        std::atomic<Schema> State{Schema::Unavailable};

        constexpr char Status[] =
            "SELECT (SELECT COUNT(*) FROM information_schema.tables WHERE table_schema=DATABASE() "
            "AND table_name IN ('rps_native_decor_stock','rps_native_decor_archive_stock')) AS stockTables, "
            "(SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t ON "
            "t.table_schema=c.table_schema AND t.table_name=c.table_name WHERE c.table_schema=DATABASE() "
            "AND c.table_name IN ('rps_native_decor_stock','rps_native_decor_archive_stock') AND t.engine='InnoDB' "
            "AND c.is_nullable='NO' AND ((c.column_name='sourceValue' AND c.data_type='varbinary' "
            "AND c.character_maximum_length=512) OR (c.column_type LIKE '%unsigned' AND "
            "((c.column_name IN ('scopeType','sourceType') AND c.data_type='tinyint') OR "
            "(c.column_name='scopeId' AND c.data_type='bigint') OR "
            "(c.column_name IN ('houseDecorId','slotIndex','dyeSlot0','dyeSlot1','dyeSlot2') AND c.data_type='int'))))) AS stockColumns, "
            "(SELECT COUNT(*) FROM (SELECT table_name FROM information_schema.statistics WHERE table_schema=DATABASE() "
            "AND table_name IN ('rps_native_decor_stock','rps_native_decor_archive_stock') AND index_name='PRIMARY' "
            "GROUP BY table_name HAVING GROUP_CONCAT(column_name ORDER BY seq_in_index)='scopeType,scopeId,houseDecorId,slotIndex') p) AS stockKeys";

        constexpr char CharacterCatalog[] =
            "WITH target AS (SELECT CAST(? AS UNSIGNED) AS id) "
            "SELECT houseDecorId,quantity,sourceType,sourceValue,NULL AS slotIndex,NULL AS dyeSlot0,NULL AS dyeSlot1,NULL AS dyeSlot2 "
            "FROM character_housing_catalog JOIN target ON ownerGuid=target.id "
            "UNION ALL SELECT houseDecorId,NULL,sourceType,sourceValue,slotIndex,dyeSlot0,dyeSlot1,dyeSlot2 "
            "FROM rps_native_decor_stock JOIN target ON scopeType=0 AND scopeId=target.id "
            "UNION ALL SELECT NULL,NULL,NULL,NULL,CAST(0 AS UNSIGNED),NULL,NULL,NULL";

        constexpr char PropertyCatalog[] =
            "WITH target AS (SELECT CAST(? AS UNSIGNED) AS id) "
            "SELECT houseDecorId,quantity,sourceType,sourceValue,NULL AS slotIndex,NULL AS dyeSlot0,NULL AS dyeSlot1,NULL AS dyeSlot2 "
            "FROM rps_property_catalog JOIN target ON propertyId=target.id "
            "UNION ALL SELECT houseDecorId,NULL,sourceType,sourceValue,slotIndex,dyeSlot0,dyeSlot1,dyeSlot2 "
            "FROM rps_native_decor_stock JOIN target ON scopeType=1 AND scopeId=target.id "
            "UNION ALL SELECT NULL,NULL,NULL,NULL,CAST(0 AS UNSIGNED),NULL,NULL,NULL";

        // Keep four parameters, just like the unextended catalog query.
        constexpr char PropertyCounts[] =
            "SELECT (SELECT COUNT(*) FROM rps_property_decor WHERE propertyId=?) AS decorCount, "
            "(SELECT COUNT(*) FROM rps_property_rooms WHERE propertyId=?) AS roomCount, "
            "(SELECT COUNT(*) FROM rps_property_fixtures WHERE propertyId=?) AS fixtureCount, "
            "1+(SELECT COUNT(*) FROM rps_property_catalog WHERE propertyId=target.id) "
            "+(SELECT COUNT(*) FROM rps_native_decor_stock WHERE scopeType=1 AND scopeId=target.id) AS catalogCount "
            "FROM (SELECT CAST(? AS UNSIGNED) AS id) target";
    }

    void Prepare(MySQLConnection& connection, bool reconnecting)
    {
        // Query() can call PrepareStatements() recursively after reconnecting.
        // Never re-enter call_once or switch the shape of only one connection.
        if (reconnecting)
            return;
        std::call_once(Probe, [&]
        {
            std::unique_ptr<ResultSet> result(connection.Query(Status));
            if (!result || !result->NextRow())
                return;
            Field const* row = result->Fetch();
            if (row[0].GetUInt64() == 0)
                State.store(Schema::Absent);
            else if (row[0].GetUInt64() == 2 && row[1].GetUInt64() == 18 && row[2].GetUInt64() == 2)
                State.store(Schema::Installed);
        });
    }

    Schema Current() { return State.load(); }
    char const* Character() { return CharacterCatalog; }
    char const* Property() { return PropertyCatalog; }
    char const* Counts() { return PropertyCounts; }
}
