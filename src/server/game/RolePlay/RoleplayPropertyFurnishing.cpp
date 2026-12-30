#include "RoleplayPropertyFurnishing.h"

#include "DatabaseEnv.h"
#include "Log.h"
#include "RoleplayPropertyMarket.h"
#include <map>

namespace RpsProperty::Furnishing
{
    namespace
    {
        // The SQL predicates below run at startup and in the trade transaction.
        static_assert(Market::Closed == 0 && Market::Public == 1 && Market::Listed == 2 && Market::Owned == 3);

        struct Offer
        {
            uint64 Source;
            uint64 Placed;
            uint64 Owner;
            uint32 Account;
        };

        bool Ready = false;
        std::map<uint64, Offer> Offers;

        bool ValidSchema()
        {
            // Both nullable keys need independent uniqueness. A composite
            // index would let two sellers offer the same address at once.
            QueryResult columns = CharacterDatabase.Query(
                "SELECT COUNT(*),COUNT(CASE WHEN data_type='bigint' AND column_type LIKE '%unsigned%' "
                "AND ((column_name IN ('propertyId','unitId') AND is_nullable='NO') OR "
                "(column_name IN ('activeUnitId','targetPropertyId') AND is_nullable='YES')) THEN 1 END) "
                "FROM information_schema.columns WHERE table_schema=DATABASE() AND table_name='rps_property_furnishing'");
            QueryResult keys = CharacterDatabase.Query(
                "SELECT COUNT(DISTINCT indexedColumn) FROM (SELECT index_name,MIN(column_name) AS indexedColumn "
                "FROM information_schema.statistics WHERE table_schema=DATABASE() AND table_name='rps_property_furnishing' "
                "AND non_unique=0 GROUP BY index_name HAVING COUNT(*)=1 AND COUNT(sub_part)=0) uniqueKeys "
                "WHERE (index_name='PRIMARY' AND indexedColumn='propertyId') OR indexedColumn IN ('activeUnitId','targetPropertyId')");
            // A disabled editor may still have outstanding offers. It skips
            // interior initialization, so check the archive before reading it.
            QueryResult dependencies = CharacterDatabase.Query(
                "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
                "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
                "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND ("
                "(c.table_name='rps_property_transfer' AND c.column_name IN ('propertyId','unitId','templateId','mapId',"
                "'archivedAt','ownerGuid','bnetAccountId','generation')) OR "
                "(c.table_name='rps_property_unit' AND c.column_name IN ('unitId','templateId','mapId','generation',"
                "'ownerGuid','propertyId','status')) OR "
                "(c.table_name='rps_property_archive_scene' AND c.column_name='propertyId') OR "
                "(c.table_name='rps_property_archive_decor' AND c.column_name IN ('propertyId','sourceType','sourceValue')) OR "
                "(c.table_name='rps_property_archive_fixtures' AND c.column_name='propertyId') OR "
                "(c.table_name='rps_property_interior' AND c.column_name IN ('propertyId','previousPropertyId')))");
            return dependencies && (*dependencies)[0].GetUInt64() == 22
                && columns && (*columns)[0].GetUInt64() == 4 && (*columns)[1].GetUInt64() == 4
                && keys && (*keys)[0].GetUInt64() == 3;
        }

        bool LoadOffers()
        {
            // An unoccupied address may have been closed and re-listed several
            // times since the sale. Never bind its offer to another occupancy.
            QueryResult rows = CharacterDatabase.Query(
                "SELECT f.activeUnitId,f.propertyId,u.unitId,s.propertyId AS archivedSceneId,"
                "i.propertyId AS linkedSceneId,newer.propertyId AS successorId,"
                "(SELECT COUNT(*) FROM rps_property_archive_decor d WHERE d.propertyId=f.propertyId) AS placedCount,"
                "t.ownerGuid,t.bnetAccountId "
                "FROM (SELECT 1) sentinel LEFT JOIN rps_property_furnishing f ON f.activeUnitId IS NOT NULL "
                "LEFT JOIN rps_property_transfer t ON t.propertyId=f.propertyId AND t.unitId=f.unitId "
                "AND t.archivedAt IS NOT NULL AND t.ownerGuid<>0 AND t.bnetAccountId<>0 "
                "LEFT JOIN rps_property_unit u ON u.unitId=f.activeUnitId AND u.unitId=t.unitId "
                "AND u.templateId=t.templateId AND u.mapId=t.mapId AND u.generation>t.generation "
                "AND u.ownerGuid=0 AND u.propertyId IS NULL AND u.status IN (0,1,2) AND f.targetPropertyId IS NULL "
                "LEFT JOIN rps_property_archive_scene s ON s.propertyId=t.propertyId "
                "LEFT JOIN rps_property_interior i ON i.propertyId=t.propertyId "
                "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=t.propertyId");
            if (!rows)
                return false;
            do
            {
                Field* row = rows->Fetch();
                if (row[0].IsNull())
                    break;
                uint64 const address = row[0].GetUInt64();
                uint64 const source = row[1].GetUInt64();
                if (!address || !source || row[2].IsNull() || row[3].IsNull() || row[4].IsNull() || !row[5].IsNull()
                    || !Offers.emplace(address, Offer{ source, row[6].GetUInt64(), row[7].GetUInt64(), row[8].GetUInt32() }).second)
                    return false;
            } while (rows->NextRow());
            return true;
        }

        void RequireOne(CharacterDatabaseTransaction const& tx)
        {
            tx->Append("SET @rps_furnishing_rows = ROW_COUNT()");
            tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE @rps_furnishing_rows<>1");
        }

        bool CanAppend(CharacterDatabaseTransaction const& tx, uint64 unitId, uint64 propertyId)
        {
            if (Ready && unitId && propertyId)
                return true;
            // An invalid call must fail the whole payment, even on a server
            // that has not installed the optional furnishing table yet.
            tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 UNION ALL SELECT 1");
            return false;
        }
    }

    bool Initialize()
    {
        Ready = false;
        Offers.clear();
        QueryResult table = CharacterDatabase.Query(
            "SELECT COUNT(*),COUNT(CASE WHEN engine='InnoDB' THEN 1 END) FROM information_schema.tables "
            "WHERE table_schema=DATABASE() AND table_name='rps_property_furnishing'");
        if (!table)
            return false;
        if (!(*table)[0].GetUInt64())
            return true;
        if ((*table)[1].GetUInt64() != 1 || !ValidSchema() || !LoadOffers())
        {
            Offers.clear();
            TC_LOG_ERROR("housing", "RPS property market: invalid furnishing schema or pending offer");
            return false;
        }
        Ready = true;
        return true;
    }

    bool Installed() { return Ready; }

    uint64 Pending(uint64 unitId)
    {
        auto itr = Offers.find(unitId);
        return itr == Offers.end() ? 0 : itr->second.Source;
    }

    uint64 Count(uint64 unitId)
    {
        auto itr = Offers.find(unitId);
        return itr == Offers.end() ? 0 : itr->second.Placed;
    }

    bool CanRecall(uint64 unitId, uint64 propertyId, uint64 owner, uint32 account)
    {
        if (!Ready || !unitId || !propertyId || !owner || !account)
            return false;
        auto itr = Offers.find(unitId);
        return itr != Offers.end() && itr->second.Source == propertyId
            && itr->second.Owner == owner && itr->second.Account == account;
    }

    void Publish(uint64 unitId, uint64 sourceId, uint64 placed, uint64 owner, uint32 account)
    {
        if (sourceId)
            Offers.insert_or_assign(unitId, Offer{ sourceId, placed, owner, account });
        else
            Offers.erase(unitId);
    }

    void AppendOffer(CharacterDatabaseTransaction const& tx, uint64 unitId, uint64 propertyId, uint64 placed)
    {
        if (!CanAppend(tx, unitId, propertyId))
            return;

        // AppendSale has already archived the latest owner snapshot. The free
        // catalog never crosses accounts. A pet binding is cleared at import.
        // LENGTH also rejects whitespace that a padded SQL comparison ignores.
        tx->PAppend("INSERT INTO rps_property_furnishing(propertyId,unitId,activeUnitId,targetPropertyId) "
            "SELECT t.propertyId,t.unitId,t.unitId,NULL FROM rps_property_transfer t "
            "JOIN rps_property_unit u ON u.unitId=t.unitId AND u.templateId=t.templateId AND u.mapId=t.mapId "
            "JOIN rps_property_archive_scene s ON s.propertyId=t.propertyId "
            "JOIN rps_property_interior i ON i.propertyId=t.propertyId "
            "LEFT JOIN rps_property_interior newer ON newer.previousPropertyId=t.propertyId "
            "WHERE t.unitId={} AND t.propertyId={} AND t.archivedAt IS NOT NULL AND newer.propertyId IS NULL "
            "AND t.ownerGuid<>0 AND t.bnetAccountId<>0 AND u.generation=t.generation+1 "
            "AND ((u.status=0 AND u.ownerGuid=0 AND u.propertyId IS NULL) OR "
            "(u.status=3 AND u.ownerGuid<>0 AND u.ownerGuid<>t.ownerGuid AND u.propertyId<>t.propertyId)) "
            "AND (SELECT COUNT(*) FROM rps_property_archive_decor d WHERE d.propertyId=t.propertyId)={} "
            "AND NOT EXISTS (SELECT 1 FROM rps_property_archive_decor d WHERE d.propertyId=t.propertyId "
            "AND (d.sourceType NOT IN (0,3) OR LENGTH(d.sourceValue)<>0)) "
            "AND NOT EXISTS (SELECT 1 FROM rps_property_archive_fixtures x WHERE x.propertyId=t.propertyId)",
            unitId, propertyId, placed);
        RequireOne(tx);
    }

    void AppendDecision(CharacterDatabaseTransaction const& tx, uint64 unitId, uint64 propertyId, uint64 targetPropertyId)
    {
        if (!CanAppend(tx, unitId, propertyId))
            return;

        // A direct handover already checked the current count in AppendOffer.
        // For a deferred purchase require the quantity shown to this buyer.
        if (targetPropertyId && Pending(unitId) == propertyId)
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE (SELECT COUNT(*) FROM rps_property_archive_decor WHERE propertyId={})<>{}",
                propertyId, Count(unitId));

        // Store has reserved the new occupancy, but its transfer record is
        // inserted only after this decision. Refusal releases the full archive.
        tx->PAppend("UPDATE rps_property_furnishing SET activeUnitId=NULL,targetPropertyId=NULLIF({},0) "
            "WHERE unitId={} AND propertyId={} AND activeUnitId=unitId AND targetPropertyId IS NULL "
            "AND EXISTS (SELECT 1 FROM rps_property_transfer t JOIN rps_property_unit u "
            "ON u.unitId=t.unitId AND u.templateId=t.templateId AND u.mapId=t.mapId "
            "WHERE t.propertyId=rps_property_furnishing.propertyId AND t.unitId=rps_property_furnishing.unitId "
            "AND t.archivedAt IS NOT NULL AND u.generation>t.generation AND u.status=3 AND u.ownerGuid<>0 "
            "AND u.propertyId IS NOT NULL AND u.propertyId<>t.propertyId AND ({}=0 OR u.propertyId={}) "
            "AND NOT EXISTS (SELECT 1 FROM rps_property_interior newer WHERE newer.previousPropertyId=t.propertyId))",
            targetPropertyId, unitId, propertyId, targetPropertyId, targetPropertyId);
        RequireOne(tx);
    }
}
