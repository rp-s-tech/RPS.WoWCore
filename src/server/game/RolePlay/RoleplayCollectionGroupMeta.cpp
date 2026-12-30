#include "RoleplayCollectionGroupMeta.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "Position.h"
#include "QuaternionData.h"
#include "RoleplayWorldDecorStore.h"
#include "Util.h"
#include <cmath>
#include <unordered_map>

namespace RpsCollection::GroupMeta
{
    namespace
    {
        using Row = RpsWorldDecor::Store::Record;

        struct Source
        {
            uint64 Owner;
            uint32 Entry;
            float Facing;
            float ModelYaw;
            std::string Name;
        };

        bool Ready = false;
        std::unordered_map<uint64, Source> Sources;

        Source const* Find(Row const& row)
        {
            auto it = Sources.find(row.Id);
            return it != Sources.end() && it->second.Owner == row.Owner && it->second.Entry == row.Entry
                ? &it->second : nullptr;
        }

        float ModelYaw(Row const& row)
        {
            float yaw, pitch, roll;
            QuaternionData(row.RotX, row.RotY, row.RotZ, row.RotW).toEulerAnglesZYX(yaw, pitch, roll);
            return Position::NormalizeOrientation(yaw);
        }
    }

    void Load()
    {
        Ready = false;
        Sources.clear();
        if (!sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.SpawnGroups", false, true))
            return;

        // A missing table/column in a regular core query is fatal. Leave
        // single-object conversions available when this migration is absent.
        QueryResult schema = CharacterDatabase.Query(
            "SELECT COUNT(*) AS foundColumns,"
            "(SELECT COUNT(*) FROM information_schema.statistics s WHERE s.table_schema=DATABASE() "
            "AND s.table_name='rps_collection_group_meta' AND s.non_unique=0) AS uniqueColumns "
            "FROM information_schema.columns c JOIN information_schema.tables t "
            "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
            "WHERE c.table_schema=DATABASE() AND c.table_name='rps_collection_group_meta' AND t.engine='InnoDB' "
            "AND c.is_nullable='NO' AND ("
            "(c.column_name='decorId' AND c.data_type='bigint' AND c.column_key='PRI' AND c.column_type LIKE '%unsigned') OR "
            "(c.column_name='ownerGuid' AND c.data_type='bigint' AND c.column_type LIKE '%unsigned') OR "
            "(c.column_name='decorEntry' AND c.data_type='int' AND c.column_type LIKE '%unsigned') OR "
            "(c.column_name IN ('facing','modelYaw') AND c.data_type='float' AND c.column_type NOT LIKE '%unsigned') OR "
            "(c.column_name='groupName' AND c.data_type='varchar' AND c.character_set_name='utf8mb4' "
            "AND c.character_maximum_length=100))");
        if (!schema || schema->Fetch()[0].GetUInt64() != 6 || schema->Fetch()[1].GetUInt64() != 1)
        {
            TC_LOG_ERROR("housing", "RPS group exchange disabled: check characters/2026_12_27_00_rps_housing.sql");
            return;
        }

        // Cast before text-protocol serialization to recover the exact floats.
        QueryResult rows = CharacterDatabase.Query(
            "SELECT m.decorId,m.ownerGuid,m.decorEntry,CAST(m.facing AS DOUBLE) AS goFacing,"
            "CAST(m.modelYaw AS DOUBLE) AS decorYaw,m.groupName FROM (SELECT 1) h LEFT JOIN "
            "(rps_collection_group_meta m INNER JOIN rps_world_decor d ON d.id=m.decorId "
            "AND d.ownerGuid=m.ownerGuid AND d.decorEntry=m.decorEntry AND d.removed=0) ON 1=1");
        if (!rows)
        {
            TC_LOG_ERROR("housing", "RPS group exchange disabled: cannot read GO facing data");
            return;
        }
        do
        {
            Field* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            Sources.emplace(f[0].GetUInt64(), Source{ f[1].GetUInt64(), f[2].GetUInt32(),
                float(f[3].GetDouble()), float(f[4].GetDouble()), f[5].GetString() });
        } while (rows->NextRow());
        Ready = true;
    }

    bool Enabled() { return Ready; }

    float Facing(Row const& row)
    {
        float const current = ModelYaw(row);
        Source const* source = Find(row);
        if (!source)
            return current;
        // A translation or scale change must preserve the original float
        // exactly. Only a change of heading modifies the independent facing.
        if (current == source->ModelYaw)
            return source->Facing;
        return Position::NormalizeOrientation(source->Facing + (current - source->ModelYaw));
    }

    std::string Name(Row const& root)
    {
        Source const* source = Find(root);
        return source && !root.ParentId ? source->Name : std::string{};
    }

    void Append(CharacterDatabaseTransaction const& tx, Row const& row, float yaw, std::string const& name)
    {
        float const modelYaw = ModelYaw(row);
        if (!Ready || !row.Id || !row.Owner || !row.Entry || !std::isfinite(yaw) || !std::isfinite(modelYaw))
        {
            tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return;
        }
        std::string const hex = row.ParentId ? std::string{} :
            Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(name.data()), name.size());
        tx->PAppend("INSERT INTO rps_collection_group_meta(decorId,ownerGuid,decorEntry,facing,modelYaw,groupName) "
            "VALUES ({},{},{},{},{},CONVERT(X'{}' USING utf8mb4)) ON DUPLICATE KEY UPDATE "
            "ownerGuid=VALUES(ownerGuid),decorEntry=VALUES(decorEntry),facing=VALUES(facing),"
            "modelYaw=VALUES(modelYaw),groupName=VALUES(groupName)",
            row.Id, row.Owner, row.Entry, double(yaw), double(modelYaw), hex);
    }

    void Publish(Row const& row, float yaw, std::string const& name)
    {
        Sources.insert_or_assign(row.Id, Source{ row.Owner, row.Entry, yaw, ModelYaw(row), row.ParentId ? std::string{} : name });
    }

    void Remove(CharacterDatabaseTransaction const& tx, uint64 decorId)
    {
        if (Sources.contains(decorId))
            tx->PAppend("DELETE FROM rps_collection_group_meta WHERE decorId={}", decorId);
    }

    void Forget(uint64 decorId) { Sources.erase(decorId); }
}
