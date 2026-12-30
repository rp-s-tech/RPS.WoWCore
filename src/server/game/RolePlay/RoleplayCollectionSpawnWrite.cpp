#include "RoleplayCollectionSpawnWrite.h"
#include "DatabaseEnv.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayWorldDecorStore.h"
#include <cmath>

namespace RpsCollection::Spawn
{
    namespace
    {
        using RpsWorldDecor::Links::Guard;
        using RpsWorldDecor::Store::Record;

        bool Identifier(std::string const& name)
        {
            return !name.empty() && name.size() <= 64
                && name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
        }

        bool Validate(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
            uint64 guid, uint32 goEntry, Record const& row, float yaw)
        {
            if (Identifier(world) && Identifier(roleplay) && guid && goEntry && row.Id && row.Entry
                && row.Owner && row.BnetAccountId && row.Layers && !row.ParentId && !row.Unmanaged
                && row.Scale >= 0.1f && row.Scale <= 3.f && std::isfinite(yaw)
                && std::isfinite(row.X) && std::isfinite(row.Y) && std::isfinite(row.Z)
                && std::isfinite(row.RotX) && std::isfinite(row.RotY) && std::isfinite(row.RotZ) && std::isfinite(row.RotW))
                return true;

            // The caller already staged the opposite form. Never commit it alone.
            tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return false;
        }

        // Lock and recheck the actual spawn, not the pose at the time of export.
        // GO commands can have moved or resized it since. Keep the FLOAT values
        // exact in SQL comparisons by widening both sides before formatting.
        void RequireSnapshot(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
            uint64 guid, uint32 goEntry, Record const& row, float yaw, float rawSize, bool bound)
        {
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) guardRows "
                "WHERE NOT EXISTS (SELECT 1 FROM `{}`.gameobject g "
                "JOIN `{}`.gameobject_extra a ON a.guid=g.guid "
                "LEFT JOIN `{}`.gameobject_extra_data e ON e.guid=g.guid "
                "WHERE g.guid={} AND g.id={} AND g.map={} AND a.id_creator_player={} AND a.id_creator_bnet={} "
                "AND g.spawnDifficulties='0' AND g.phaseUseFlags=0 AND g.PhaseId=0 AND g.PhaseGroup=0 AND g.terrainSwapMap=-1 "
                "AND g.state=1 AND g.spawntimesecs>=0 AND COALESCE(g.ScriptName,'')='' AND COALESCE(g.StringId,'')='' "
                "AND CAST(g.position_x AS DOUBLE)={} AND CAST(g.position_y AS DOUBLE)={} AND CAST(g.position_z AS DOUBLE)={} "
                "AND CAST(g.orientation AS DOUBLE)={} AND CAST(g.rotation0 AS DOUBLE)={} AND CAST(g.rotation1 AS DOUBLE)={} "
                "AND CAST(g.rotation2 AS DOUBLE)={} AND CAST(g.rotation3 AS DOUBLE)={} "
                "AND COALESCE(CAST(e.size AS DOUBLE),-1)={} FOR UPDATE)",
                world, roleplay, world, guid, goEntry, row.Map, row.Owner, row.BnetAccountId,
                double(row.X), double(row.Y), double(row.Z), double(yaw), double(row.RotX), double(row.RotY),
                double(row.RotZ), double(row.RotW), double(rawSize));

            if (bound)
                tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_spawn WHERE spawnId={} AND decorId={} AND goEntry={} FOR UPDATE)",
                    guid, row.Id, goEntry);
            else
                tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE EXISTS (SELECT 1 FROM rps_collection_spawn WHERE spawnId={} OR decorId={} FOR UPDATE)", guid, row.Id);

            // Common phase and layer one normally have no row. Refuse stale
            // bindings from any other phase instead of erasing them silently.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM `{0}`.rp_phase_spawn WHERE spawn_type='gameobject' AND spawn_id={1} "
                "AND (phase_id<>{2} OR map_id<>{3}) FOR UPDATE) "
                "OR ({2}<>0 AND NOT EXISTS (SELECT 1 FROM `{0}`.rp_phase_spawn WHERE spawn_type='gameobject' "
                "AND spawn_id={1} AND phase_id={2} AND map_id={3} FOR UPDATE)) "
                "OR EXISTS (SELECT 1 FROM `{0}`.rp_phase_layer WHERE subject_type=2 AND subject_id={1} "
                "AND (phase_id<>{2} OR layer_mask<>{4}) FOR UPDATE) "
                "OR ({4}<>1 AND NOT EXISTS (SELECT 1 FROM `{0}`.rp_phase_layer WHERE subject_type=2 "
                "AND subject_id={1} AND phase_id={2} AND layer_mask={4} FOR UPDATE))",
                roleplay, guid, row.Phase, row.Map, row.Layers);

            // A linked respawn uses separate namespaces for creature and GO
            // GUIDs. Reject a reference only on the GO side of that link.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM `{0}`.gameobject_addon WHERE guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_overrides WHERE spawnId={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.game_event_gameobject WHERE guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.linked_respawn WHERE (guid={2} AND linkType IN (2,3)) "
                "OR (linkedGuid={2} AND linkType IN (1,2)) FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.spawn_group WHERE spawnType=1 AND spawnId={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.pool_members WHERE type=1 AND spawnId={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_teleport WHERE guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_group WHERE root_guid={2} OR member_guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_group_root WHERE root_guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_blueprint_spawn WHERE state='pending' "
                "AND (root_guid={2} OR FIND_IN_SET('{2}',spawn_ids)) FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{1}`.gameobject_collection_spawn WHERE guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM `{1}`.gameobject_note WHERE guid={2} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM respawn WHERE type=1 AND spawnId={2} AND mapId={3} AND instanceId=0 FOR UPDATE)",
                world, roleplay, guid, row.Map);
        }
    }

    void AppendExport(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
        uint64 guid, uint32 goEntry, Record const& row, float yaw)
    {
        if (!Validate(tx, world, roleplay, guid, goEntry, row, yaw))
            return;

        // Plain INSERTs make a reused spawn ID or repeated request abort the
        // entire transaction. Never replace a spawn or its previous author.
        tx->PAppend("INSERT INTO `{}`.gameobject (guid,id,map,spawnDifficulties,phaseUseFlags,PhaseId,PhaseGroup,terrainSwapMap,"
            "position_x,position_y,position_z,orientation,rotation0,rotation1,rotation2,rotation3,spawntimesecs,animprogress,state,ScriptName,StringId) "
            "VALUES ({},{},{},'0',0,0,0,-1,{},{},{},{},{},{},{},{},300,255,1,'',NULL)",
            world, guid, goEntry, row.Map, double(row.X), double(row.Y), double(row.Z), double(yaw),
            double(row.RotX), double(row.RotY), double(row.RotZ), double(row.RotW));
        tx->PAppend("INSERT INTO `{}`.gameobject_extra_data (guid,size,visibility) VALUES ({},{},150)", world, guid, double(row.Scale));
        tx->PAppend("INSERT INTO `{}`.gameobject_extra (guid,id_creator_player,id_creator_bnet) VALUES ({},{},{})",
            roleplay, guid, row.Owner, row.BnetAccountId);
        if (row.Phase)
            tx->PAppend("INSERT INTO `{}`.rp_phase_spawn (phase_id,spawn_type,spawn_id,map_id) VALUES ({},'gameobject',{},{})",
                roleplay, row.Phase, guid, row.Map);
        if (row.Layers != 1)
            tx->PAppend("INSERT INTO `{}`.rp_phase_layer (phase_id,subject_type,subject_id,layer_mask) VALUES ({},2,{},{})",
                roleplay, row.Phase, guid, row.Layers);
        tx->PAppend("INSERT INTO rps_collection_spawn (decorId,spawnId,goEntry) VALUES ({},{},{})", row.Id, guid, goEntry);
        RequireSnapshot(tx, world, roleplay, guid, goEntry, row, yaw, row.Scale, true);
    }

    void AppendImport(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
        uint64 guid, uint32 goEntry, Record const& row, float yaw, float rawSize, bool bound)
    {
        if (!Validate(tx, world, roleplay, guid, goEntry, row, yaw))
            return;
        if (!std::isfinite(rawSize) || (rawSize > 0 ? rawSize : 1.f) != row.Scale)
        {
            tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return;
        }
        RequireSnapshot(tx, world, roleplay, guid, goEntry, row, yaw, rawSize, bound);
        if (bound)
        {
            tx->PAppend("DELETE FROM rps_collection_spawn WHERE spawnId={} AND decorId={} AND goEntry={}", guid, row.Id, goEntry);
            Guard(tx);
        }
        tx->PAppend("DELETE FROM `{}`.rp_phase_layer WHERE subject_type=2 AND subject_id={} AND phase_id={}", roleplay, guid, row.Phase);
        tx->PAppend("DELETE FROM `{}`.rp_phase_spawn WHERE spawn_type='gameobject' AND spawn_id={} AND phase_id={}", roleplay, guid, row.Phase);
        tx->PAppend("DELETE FROM `{}`.gameobject_extra WHERE guid={} AND id_creator_player={} AND id_creator_bnet={}",
            roleplay, guid, row.Owner, row.BnetAccountId);
        Guard(tx);
        tx->PAppend("DELETE FROM `{}`.gameobject_extra_data WHERE guid={}", world, guid);
        tx->PAppend("DELETE FROM `{}`.gameobject WHERE guid={} AND id={} AND map={}", world, guid, goEntry, row.Map);
        Guard(tx);
    }
}
