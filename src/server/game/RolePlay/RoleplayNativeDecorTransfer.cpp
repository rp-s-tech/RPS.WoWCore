#include "RoleplayNativeDecorTransfer.h"

#include "DatabaseEnv.h"
#include "RoleplayNativeDecorStorage.h"

namespace RpsCollection::NativeDyes
{
    namespace
    {
        // A corrupt source must not silently lose a copy on an inner join, nor
        // inflate a starter delivery. The same guard protects archive restores.
        void CheckStock(CharacterDatabaseTransaction const& tx, uint64 property, bool archived)
        {
            tx->RequireSession();
            char const* prefix = archived ? "archive_" : "";
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT s.houseDecorId FROM rps_native_decor_{}stock s "
                "LEFT JOIN rps_property_{}catalog c ON c.propertyId=s.scopeId AND c.houseDecorId=s.houseDecorId "
                "WHERE s.scopeType=1 AND s.scopeId={} GROUP BY s.houseDecorId "
                "HAVING MAX(c.quantity) IS NULL OR COUNT(*)>MAX(c.quantity) OR MAX(c.quantity)>100000 "
                "OR s.houseDecorId NOT BETWEEN 1 AND 999999 "
                "OR MAX(s.slotIndex)>=100000 OR MAX(s.sourceType NOT IN (0,3,5,6) "
                "OR s.sourceValue='RPS_COLLECTION' OR LOCATE(CHAR(0),s.sourceValue)>0)>0)",
                prefix, prefix, property);
        }

        void RequireEmpty(CharacterDatabaseTransaction const& tx, uint64 property, bool archived)
        {
            tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_native_decor_{}stock WHERE scopeType=1 AND scopeId={})",
                archived ? "archive_" : "", property);
        }
    }

    bool TransferAvailable()
    {
        return Usable();
    }

    void Inherit(CharacterDatabaseTransaction const& tx, uint64 owner, uint64 heir)
    {
        if (!Ready() || owner == heir)
            return;

        // Mirror the replacement of the heir's old catalog. A property ID may
        // coincide with either character GUID and must never be rekeyed here.
        tx->RequireSession();
        tx->PAppend("DELETE FROM rps_native_decor_stock WHERE scopeType=0 AND scopeId={}", heir);
        tx->PAppend("UPDATE rps_native_decor_stock SET scopeId={} WHERE scopeType=0 AND scopeId={}", heir, owner);
    }

    void CopyStarterCatalog(CharacterDatabaseTransaction const& tx, uint64 from, uint64 to)
    {
        if (!Ready())
            return;

        CheckStock(tx, from, false);
        RequireEmpty(tx, to, false);
        // Explicit copies are already included in quantity. Only unspecified
        // copies inherit the aggregate source; test explicit origins separately.
        // A template grants fresh, unpainted starter stock. Personal dye
        // purchases stay with the template owner, even on free starter units.
        tx->PAppend("INSERT INTO rps_property_catalog (propertyId,houseDecorId,quantity,sourceType,sourceValue) "
            "SELECT {},c.houseDecorId,CASE WHEN c.sourceType=3 AND OCTET_LENGTH(c.sourceValue)=0 "
            "THEN c.quantity-COALESCE(p.tracked,0) ELSE 0 END+COALESCE(p.starter,0),3,'' "
            "FROM rps_property_catalog c LEFT JOIN (SELECT houseDecorId,COUNT(*) AS tracked,"
            "SUM(sourceType=3 AND OCTET_LENGTH(sourceValue)=0) AS starter FROM rps_native_decor_stock "
            "WHERE scopeType=1 AND scopeId={} GROUP BY houseDecorId) p ON p.houseDecorId=c.houseDecorId "
            "WHERE c.propertyId={} AND ((c.sourceType=3 AND OCTET_LENGTH(c.sourceValue)=0) OR p.starter>0)", to, from, from);
    }

    void ArchiveCatalog(CharacterDatabaseTransaction const& tx, uint64 property)
    {
        if (!Ready())
            return;

        CheckStock(tx, property, false);
        RequireEmpty(tx, property, true);
        tx->PAppend("INSERT INTO rps_native_decor_archive_stock "
            "(scopeType,scopeId,houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2) "
            "SELECT scopeType,scopeId,houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2 "
            "FROM rps_native_decor_stock WHERE scopeType=1 AND scopeId={}", property);
        tx->PAppend("DELETE FROM rps_native_decor_stock WHERE scopeType=1 AND scopeId={}", property);
    }

    void RestoreCatalog(CharacterDatabaseTransaction const& tx, uint64 from, uint64 to)
    {
        if (!Ready())
            return;

        CheckStock(tx, from, true);
        RequireEmpty(tx, to, false);
        // Retain sparse slot indices. Restored placements use the low ID band
        // while the new property's free stock uses its own synthetic high band.
        tx->PAppend("INSERT INTO rps_native_decor_stock "
            "(scopeType,scopeId,houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2) "
            "SELECT 1,{},houseDecorId,slotIndex,sourceType,sourceValue,dyeSlot0,dyeSlot1,dyeSlot2 "
            "FROM rps_native_decor_archive_stock WHERE scopeType=1 AND scopeId={}", to, from);
    }
}
