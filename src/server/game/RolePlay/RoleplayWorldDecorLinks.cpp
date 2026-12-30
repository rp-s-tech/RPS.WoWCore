#include "RoleplayWorldDecorLinks.h"
#include "DatabaseEnv.h"

namespace RpsWorldDecor::Links
{
    State Load(std::unordered_map<uint64, Graph::Link>& edges)
    {
        // A missing table/column is fatal to the core. Distinguish an installation
        // without grouping from an interrupted migration before querying the links.
        QueryResult schema = CharacterDatabase.Query(
            "SELECT COUNT(DISTINCT t.table_name),COUNT(c.column_name),"
            "COUNT(CASE WHEN c.column_key='PRI' THEN 1 END),"
            "COUNT(CASE WHEN t.engine='InnoDB' AND c.is_nullable='NO' AND ("
            "(t.table_name='rps_world_decor_guard' AND c.column_name='id' AND c.column_key='PRI' "
            "AND c.data_type='tinyint' AND c.column_type LIKE '%unsigned%') OR "
            "(t.table_name='rps_world_decor_link' AND ("
            "(c.data_type='bigint' AND c.column_type LIKE '%unsigned%' "
            "AND ((c.column_name='childId' AND c.column_key='PRI') OR c.column_name='parentId')) OR "
            "(c.column_type='double' AND c.column_name IN ('localX','localY','localZ','rotX','rotY','rotZ','rotW'))"
            "))) THEN 1 END) "
            "FROM information_schema.tables t LEFT JOIN information_schema.columns c "
            "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "WHERE t.table_schema=DATABASE() AND t.table_name IN ('rps_world_decor_link','rps_world_decor_guard')");
        if (!schema)
            return State::Error;
        Field* columns = schema->Fetch();
        if (!columns[0].GetUInt64())
            return State::Missing;
        if (columns[0].GetUInt64() != 2 || columns[1].GetUInt64() != 10
            || columns[2].GetUInt64() != 2 || columns[3].GetUInt64() != 10)
            return State::Error;

        // The sentinel distinguishes an empty graph from a failed read.
        QueryResult result = CharacterDatabase.Query(
            "SELECT l.childId,l.parentId,l.localX,l.localY,l.localZ,l.rotX,l.rotY,l.rotZ,l.rotW "
            "FROM (SELECT 1) s LEFT JOIN rps_world_decor_link l ON 1=1");
        if (!result)
            return State::Error;
        std::unordered_map<uint64, Graph::Link> loaded;
        do
        {
            Field* row = result->Fetch();
            if (row[0].IsNull())
                continue;
            uint64 const child = row[0].GetUInt64();
            Graph::Link link{ row[1].GetUInt64(), row[2].GetDouble(), row[3].GetDouble(), row[4].GetDouble(),
                row[5].GetDouble(), row[6].GetDouble(), row[7].GetDouble(), row[8].GetDouble() };
            if (!child || !link.ParentId || child == link.ParentId || !loaded.emplace(child, link).second)
                return State::Error;
        } while (result->NextRow());
        edges.swap(loaded);
        return State::Ready;
    }

    void Guard(CharacterDatabaseTransaction const& tx, uint32 expected)
    {
        tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE ROW_COUNT()<>{}", expected);
    }

    void Append(CharacterDatabaseTransaction const& tx, uint64 childId, uint64 oldParentId, Graph::Link const& after)
    {
        // Match the old edge even on a same-parent move. An UPDATE to the
        // identical pose could otherwise report zero affected rows.
        if (oldParentId)
        {
            tx->PAppend("DELETE FROM rps_world_decor_link WHERE childId={} AND parentId={}", childId, oldParentId);
            Guard(tx);
        }
        if (after.ParentId)
            tx->PAppend("INSERT INTO rps_world_decor_link (childId,parentId,localX,localY,localZ,rotX,rotY,rotZ,rotW) "
                "VALUES ({},{},{},{},{},{},{},{},{})", childId, after.ParentId, after.X, after.Y, after.Z,
                after.RotX, after.RotY, after.RotZ, after.RotW);
    }
}
