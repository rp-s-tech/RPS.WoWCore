#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionGroupMeta.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameObjectCollectionMgr.h"
#include "GameObjectData.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "MySQLConnection.h"
#include "ObjectMgr.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecorStore.h"
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace RpsCollection::Spawn
{
    namespace
    {
        using Row = RpsWorldDecor::Store::Record;
        std::shared_mutex Mutex;
        struct Binding
        {
            uint64 Decor;
            bool Personal = false;
        };
        std::unordered_map<uint64, Binding> Placements;

        bool PersonalCopy(Row const& row)
        {
            return RpsCollection::Enabled() && !row.Service && !row.Unmanaged && row.Id && row.Owner
                && row.BnetAccountId && row.GameObjectEntry && row.GameObjectPairVersion;
        }
        bool Read = false;
        bool Ready = false;
        std::string WorldName;
        std::string RoleplayName;

        bool Identifier(std::string const& name)
        {
            return !name.empty() && name.size() <= 64 &&
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
        }

        // All statements are executed by a single Characters connection. Never
        // fall back to separate commits on differently configured database hosts.
        bool CheckWriter()
        {
            auto const* characters = CharacterDatabase.GetConnectionInfo();
            auto const* world = WorldDatabase.GetConnectionInfo();
            auto const* rp = RoleplayDatabase.GetConnectionInfo();
            if (!characters || !world || !rp || !Identifier(characters->database)
                || !Identifier(world->database) || !Identifier(rp->database)
                || world->host != characters->host || rp->host != characters->host
                || world->port_or_socket != characters->port_or_socket || rp->port_or_socket != characters->port_or_socket)
                return false;

            // Probe through the actual writer, including tables used by the
            // dependency checks. A missing table in a regular core query is fatal.
            QueryResult schema = CharacterDatabase.PQuery(
                "SELECT COUNT(*) FROM information_schema.tables WHERE engine='InnoDB' AND ("
                "(table_schema=DATABASE() AND table_name IN ('respawn','rps_world_decor_guard')) OR "
                "(table_schema='{}' AND table_name IN ('gameobject','gameobject_extra_data','gameobject_addon',"
                "'gameobject_overrides','game_event_gameobject','linked_respawn','spawn_group','pool_members',"
                "'gameobject_teleport','gameobject_group','gameobject_group_root','gameobject_blueprint_spawn')) OR "
                "(table_schema='{}' AND table_name IN ('gameobject_extra','rp_phase_spawn','rp_phase_layer',"
                "'gameobject_collection_spawn','gameobject_note')))", world->database, rp->database);
            if (!schema || schema->Fetch()[0].GetUInt64() != 19)
                return false;

            WorldName = world->database;
            RoleplayName = rp->database;
            return true;
        }

        // Optional migration. The old schema has no bindings. A partially
        // installed table is different: do not publish both forms on a bad read.
        bool ReadBindings(std::vector<Row>* rows)
        {
            Read = true;
            QueryResult schema = CharacterDatabase.Query(
                "SELECT COUNT(*) AS foundTables, "
                "(SELECT COUNT(*) FROM information_schema.columns c WHERE c.table_schema=DATABASE() "
                "AND c.table_name='rps_collection_spawn' AND c.is_nullable='NO' AND c.column_type LIKE '%unsigned' "
                "AND ((c.column_name IN ('decorId','spawnId') AND c.data_type='bigint') "
                "OR (c.column_name='goEntry' AND c.data_type='int'))) AS foundColumns, "
                "(SELECT COUNT(DISTINCT k.col) FROM (SELECT MAX(column_name) AS col FROM information_schema.statistics "
                "WHERE table_schema=DATABASE() AND table_name='rps_collection_spawn' AND non_unique=0 "
                "GROUP BY index_name HAVING COUNT(*)=1) k WHERE k.col IN ('decorId','spawnId')) AS uniqueKeys, "
                "MAX(engine) AS storageEngine FROM information_schema.tables "
                "WHERE table_schema=DATABASE() AND table_name='rps_collection_spawn'");
            if (!schema)
                return false;
            bool const requested = sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.SpawnBridge", false, true);
            Field* meta = schema->Fetch();
            if (!meta[0].GetUInt64())
            {
                if (requested)
                    TC_LOG_ERROR("housing", "RPS spawn bridge disabled: install the Characters rps_collection_spawn migration");
                return true;
            }
            if (meta[1].GetUInt64() != 3)
                return false;

            QueryResult bindings = CharacterDatabase.Query(
                "SELECT b.spawnId,b.decorId,b.goEntry FROM (SELECT 1) h LEFT JOIN rps_collection_spawn b ON 1=1");
            if (!bindings)
                return false;
            bool valid = meta[2].GetUInt64() == 2 && meta[3].GetStringView() == "InnoDB";
            std::unordered_map<uint64, Row*> byId;
            if (rows && !bindings->Fetch()[0].IsNull())
                for (Row& row : *rows)
                    byId.emplace(row.Id, &row);
            do
            {
                Field* fields = bindings->Fetch();
                if (fields[0].IsNull())
                    continue;
                uint64 const spawn = fields[0].GetUInt64();
                uint64 const decor = fields[1].GetUInt64();
                uint32 const entry = fields[2].GetUInt32();
                // Protect every known spawn, even if another record is corrupt
                // or the world editor was disabled before loading the scene.
                {
                    std::unique_lock lock(Mutex);
                    if (!Placements.emplace(spawn, Binding{ decor }).second)
                        valid = false;
                }
                if (!rows)
                    continue;
                auto it = byId.find(decor);
                Row* row = it != byId.end() ? it->second : nullptr;
                // With the collection switched off, the scene loader omits
                // service-only models. Keep their GO protected across rollback.
                if (!row && !RpsCollection::Enabled())
                    continue;
                auto const* data = sObjectMgr->GetGameObjectData(spawn);
                GameObjectAuthor const author = sGameObjectSettingsMgr.GetAuthor(spawn);
                auto const scope = sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, spawn, row ? row->Map : 0);
                // The permanent spawn is authoritative for the pose. A normal
                // .gobject move/turn/scale leaves the collection snapshot intact.
                if (!spawn || !decor || !entry || !row || row->SpawnGuid || row->Unmanaged
                    || (RpsCollection::Enabled() && (row->GameObjectEntry != entry || !row->GameObjectPairVersion))
                    || !data || !data->dbData || data->spawnId != spawn || data->id != entry || data->mapId != row->Map
                    || !author.PlayerGuid || author.PlayerGuid != row->Owner || !author.BnetAccountId
                    || author.BnetAccountId != row->BnetAccountId || scope.PhaseId != row->Phase || scope.LayerMask != row->Layers
                    || sGameObjectCollectionMgr.IsProtectedSpawn(spawn))
                {
                    TC_LOG_ERROR("housing", "RPS spawn bridge: inconsistent spawn {}, placement {}, entry {}", spawn, decor, entry);
                    valid = false;
                    continue;
                }
                row->SpawnGuid = spawn;
            } while (bindings->NextRow());

            // Only a fully reconciled scene can grant personal selection. A
            // partial load must still protect every spawn from direct deletion.
            if (valid && rows)
            {
                std::unique_lock lock(Mutex);
                for (auto& [spawn, binding] : Placements)
                    if (auto it = byId.find(binding.Decor); it != byId.end() && it->second->SpawnGuid == spawn)
                        binding.Personal = PersonalCopy(*it->second);
            }

            // A personal GO can outlive the export switch. Its import still
            // needs the verified writer and the original group metadata.
            if (valid && rows && requested && PermanentGoEnabled())
            {
                Ready = CheckWriter();
                if (Ready)
                    GroupMeta::Load();
                if (!Ready)
                    TC_LOG_ERROR("housing", "RPS spawn bridge disabled: check schema names, common endpoint and InnoDB tables accessible to Characters");
            }
            return valid;
        }
    }

    bool LoadBindings(std::vector<Row>& rows)
    {
        return ReadBindings(&rows);
    }

    void EnsureBindingsProtected()
    {
        if (!Read && !ReadBindings(nullptr))
            TC_LOG_ERROR("housing", "RPS spawn bridge: failed to load protected spawns");
    }

    bool Enabled() { return Ready; }
    bool GroupsEnabled() { return Ready && GroupMeta::Enabled() && RpsWorldDecor::Store::GroupingEnabled(); }
    std::string const& WorldSchema() { return WorldName; }
    std::string const& RoleplaySchema() { return RoleplayName; }

    uint64 PlacementId(uint64 spawn)
    {
        if (!spawn)
            return 0;
        std::shared_lock lock(Mutex);
        auto it = Placements.find(spawn);
        return it == Placements.end() ? 0 : it->second.Decor;
    }

    bool Bound(uint64 spawn) { return PlacementId(spawn) != 0; }

    bool IsPersonal(uint64 spawn)
    {
        std::shared_lock lock(Mutex);
        auto it = Placements.find(spawn);
        return it != Placements.end() && it->second.Personal;
    }

    void Bind(uint64 spawn, Row const& row)
    {
        std::unique_lock lock(Mutex);
        Placements.emplace(spawn, Binding{ row.Id, spawn && row.SpawnGuid == spawn && PersonalCopy(row) });
    }

    void Unbind(uint64 spawn)
    {
        std::unique_lock lock(Mutex);
        Placements.erase(spawn);
    }
}
