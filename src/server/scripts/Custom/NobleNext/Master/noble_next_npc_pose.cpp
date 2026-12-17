/*
 * NobleNext — saved NPC pose (legacy saved_npc).
 */

#include "noble_next_npc_pose.h"

#include "Chat.h"
#include "Creature.h"
#include "DatabaseEnv.h"
#include "GridNotifiers.h"
#include "Map.h"
#include "MapManager.h"
#include "RolePlay.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "RoleplayCommandPhaseGuard.h"
#include "RoleplayPhaseMgr.h"
#include "Player.h"
#include "SharedDefines.h"
#include "Unit.h"

#include <fmt/format.h>

namespace RoleplayCore::NobleNext
{
    namespace
    {
        AsyncCallbackProcessor<TransactionCallback> Commits;
    }
    NpcPoseService& NpcPoseService::Instance()
    {
        static NpcPoseService instance;
        return instance;
    }

    void NpcPoseService::LoadFromDatabase()
    {
        _poses.clear();

        QueryResult result = WorldDatabase.Query(
            "SELECT `entry`, `guid`, `animation`, `size`, `mount`, `byte1`, `byte2` FROM `saved_npc`");
        if (!result)
            return;

        do
        {
            Field* fields = result->Fetch();
            SavedNpcPose pose;
            pose.Entry = fields[0].GetUInt32();
            pose.SpawnId = fields[1].GetUInt32();
            pose.Animation = fields[2].GetUInt16();
            pose.Size = fields[3].GetFloat();
            pose.Mount = fields[4].GetUInt32();
            pose.Byte1 = fields[5].GetUInt8();
            pose.Byte2 = fields[6].GetUInt8();
            _poses.emplace(pose.SpawnId, pose);
        } while (result->NextRow());
    }

    void NpcPoseService::ApplyPose(Creature* creature, SavedNpcPose const& pose)
    {
        if (!creature)
            return;

        creature->SetEmoteState(static_cast<Emote>(pose.Animation));
        // The spawn's scale is loaded separately. Replaying a pose must not undo .npc set scale.

        if (pose.Mount)
            creature->Mount(pose.Mount);
        else if (creature->IsMounted())
            creature->Dismount();

        creature->SetStandState(static_cast<UnitStandStateType>(pose.Byte1));
        creature->SetSheath(static_cast<SheathState>(pose.Byte2));
    }

    void NpcPoseService::Update(uint32 /*diff*/)
    {
        Commits.ProcessReadyCallbacks();
    }

    void NpcPoseService::ForgetMap(Map* map)
    {
        std::lock_guard lock(_mutex);
        _applied.erase(map->GetId());
        _timers.erase(map->GetId());
    }

    void NpcPoseService::UpdateMap(Map* map, uint32 diff)
    {
        std::lock_guard lock(_mutex);
        uint32& timer = _timers[map->GetId()];
        if (timer > diff) { timer -= diff; return; }
        timer = 1000;
        auto& applied = _applied[map->GetId()];
        for (auto const& [spawn, pose] : _poses)
        {
            CreatureData const* data = sObjectMgr->GetCreatureData(spawn);
            if (!data || data->mapId != map->GetId() || data->id != pose.Entry) continue;
            Creature* creature = map->GetCreatureBySpawnId(spawn);
            if (!creature || !creature->IsAlive()) { applied.erase(spawn); continue; }
            if (creature->GetEntry() != pose.Entry || creature->IsInCombat() || creature->IsCharmed() || _pending.contains(spawn)) continue;
            uint32 revision = creature->Variables.GetValue<uint32>("NNPoseRevision");
            auto identity = std::pair{creature->GetGUID(), revision};
            if (applied[spawn] == identity) continue;
            creature->Variables.Set("NNPoseRevision", revision);
            ApplyPose(creature, pose);
            applied[spawn] = identity;
        }
    }

    bool NpcPoseService::SetAnimation(Creature* creature, uint16 emote, ChatHandler* handler)
    {
        ObjectGuid::LowType spawn = creature->GetSpawnId();
        if (!spawn || creature->IsPet())
        {
            creature->SetEmoteState(Emote(emote));
            handler->SendSysMessage("Анимация применена временно. У НИП нет постоянного спавна.");
            return true;
        }

        Player* player = handler->GetPlayer();
        if (!RoleplayCommandPhaseGuard::AllowsViewerSpawnMutation(player, handler,
            RoleplayPhaseSpawnType::Creature, spawn, false, "npc_animation"))
            return false;

        uint32 entry = creature->GetEntry();
        CreatureData const* original = sObjectMgr->GetCreatureData(spawn);
        if (!original || original->id != entry)
        {
            handler->SendSysMessage("Нельзя сохранить анимацию для удалённого или временно заменённого НИП.");
            handler->SetSentErrorMessage(true);
            return false;
        }

        std::lock_guard lock(_mutex);
        if (!_pending.insert(spawn).second)
        {
            handler->SendSysMessage("Дождитесь завершения сохранения позы этого НИП.");
            handler->SetSentErrorMessage(true);
            return false;
        }

        uint32 mapId = creature->GetMapId();
        uint32 instance = creature->GetInstanceId();
        uint8 sheath = uint8(creature->GetSheath());
        auto transaction = WorldDatabase.BeginTransaction();
        // On first insert retain inherited fields. Subsequent edits change only the animation and weapon stance.
        transaction->PAppend(
            "INSERT INTO creature_addon (guid, PathId, mount, MountCreatureID, StandState, AnimTier, VisFlags, "
            "SheathState, PvPFlags, emote, aiAnimKit, movementAnimKit, meleeAnimKit, visibilityDistanceType, auras) "
            "SELECT c.guid, COALESCE(t.PathId,0), COALESCE(t.mount,0), COALESCE(t.MountCreatureID,0), "
            "COALESCE(t.StandState,0), COALESCE(t.AnimTier,0), COALESCE(t.VisFlags,0), {}, COALESCE(t.PvPFlags,0), {}, "
            "COALESCE(t.aiAnimKit,0), COALESCE(t.movementAnimKit,0), COALESCE(t.meleeAnimKit,0), COALESCE(t.visibilityDistanceType,0), t.auras "
            "FROM creature c LEFT JOIN creature_template_addon t ON t.entry = c.id WHERE c.guid = {} AND c.id = {} "
            "ON DUPLICATE KEY UPDATE emote = {}, SheathState = {}", sheath, emote, spawn, entry, emote, sheath);
        // The pose is replayed after the addon and must not undo the command.
        transaction->PAppend("UPDATE saved_npc SET animation = {}, byte2 = {} WHERE guid = {} AND entry = {}", emote, sheath, spawn, entry);
        auto callback = WorldDatabase.AsyncCommitTransaction(transaction);
        callback.AfterComplete([this, spawn, entry, mapId, instance, emote, sheath, author = player->GetGUID()](bool success)
        {
            CreatureData const* data = sObjectMgr->GetCreatureData(spawn);
            success = success && data && data->id == entry;
            {
                std::lock_guard callbackLock(_mutex);
                _pending.erase(spawn);
                if (success)
                {
                    sRoleplay->CacheCreatureAnimation(spawn, entry, emote, sheath);
                    if (auto itr = _poses.find(spawn); itr != _poses.end() && itr->second.Entry == entry)
                    {
                        itr->second.Animation = emote;
                        itr->second.Byte2 = sheath;
                    }
                }
            }
            if (success)
                if (Map* map = sMapMgr->FindMap(mapId, instance))
                    if (Creature* target = map->GetCreatureBySpawnId(spawn); target && target->GetEntry() == entry)
                    {
                        target->SetEmoteState(Emote(emote));
                        target->SetSheath(SheathState(sheath));
                    }

            if (Player* saver = ObjectAccessor::FindConnectedPlayer(author))
                ChatHandler(saver->GetSession()).SendSysMessage(success ? "Анимация НИП сохранена." : "Не удалось сохранить анимацию НИП.");
        });
        Commits.AddCallback(std::move(callback));
        handler->SendSysMessage("Анимация сохраняется. Дождитесь подтверждения.");
        return true;
    }

    bool NpcPoseService::SaveCreaturePose(Creature* creature, Player* saver, ChatHandler* handler)
    {
        CreatureData const* spawnData = creature && creature->GetSpawnId() ? sObjectMgr->GetCreatureData(creature->GetSpawnId()) : nullptr;
        if (!spawnData || !saver || creature->IsPet() || spawnData->id != creature->GetEntry()
            || !creature->GetMap()->IsWorldMap() || creature->GetInstanceId())
        {
            if (handler) handler->SendSysMessage("Выберите постоянного НИП на общей карте; временного сначала запеките.");
            return false;
        }
        if (!RoleplayCommandPhaseGuard::AllowsViewerSpawnMutation(saver, handler,
            RoleplayPhaseSpawnType::Creature, creature->GetSpawnId(), false, "npc_pose_save")) return false;
        std::lock_guard lock(_mutex);
        if (!_pending.insert(creature->GetSpawnId()).second)
        {
            if (handler) handler->SendSysMessage("Дождитесь завершения сохранения позы этого НИП.");
            return false;
        }

        SavedNpcPose pose;
        pose.Entry = creature->GetEntry();
        pose.SpawnId = creature->GetSpawnId();
        pose.Animation = creature->GetEmoteState();
        pose.Size = creature->GetObjectScale();
        pose.Mount = creature->IsMounted() ? creature->GetMountDisplayId() : 0;
        pose.Byte1 = static_cast<uint8>(creature->GetStandState());
        pose.Byte2 = static_cast<uint8>(creature->GetSheath());

        uint32 accountId = saver->GetSession()->GetAccountId();
        auto transaction = WorldDatabase.BeginTransaction();
        transaction->PAppend(
            "INSERT INTO creature_extra_data (guid, size) SELECT guid, {} FROM creature WHERE guid = {} AND id = {} "
            "ON DUPLICATE KEY UPDATE size = VALUES(size)",
            pose.Size, pose.SpawnId, pose.Entry);
        transaction->PAppend(
            "REPLACE INTO `saved_npc` (`entry`, `guid`, `animation`, `size`, `mount`, `byte1`, `byte2`, `auras`, `gm_account_id`) "
            "SELECT id, guid, {}, {}, {}, {}, {}, '0', {} FROM creature WHERE guid = {} AND id = {}",
            pose.Animation, pose.Size, pose.Mount, pose.Byte1, pose.Byte2, accountId, pose.SpawnId, pose.Entry);

        ObjectGuid author = saver->GetGUID();
        uint32 revision = creature->Variables.GetValue<uint32>("NNPoseRevision");
        creature->Variables.Set("NNPoseRevision", revision);
        auto liveIdentity = std::pair{creature->GetGUID(), revision};
        uint32 mapId = creature->GetMapId();
        float previousSize = spawnData->size;
        auto callback = WorldDatabase.AsyncCommitTransaction(transaction);
        callback.AfterComplete([this, pose, author, liveIdentity, mapId, previousSize](bool success)
        {
            CreatureData const* savedData = sObjectMgr->GetCreatureData(pose.SpawnId);
            success = success && savedData && savedData->id == pose.Entry;
            {
                std::lock_guard callbackLock(_mutex);
                _pending.erase(pose.SpawnId);
                if (success)
                {
                    _poses[pose.SpawnId] = pose;
                    _applied[mapId][pose.SpawnId] = liveIdentity;
                    if (CreatureData const* data = sObjectMgr->GetCreatureData(pose.SpawnId);
                        data && data->id == pose.Entry && data->size == previousSize)
                        const_cast<CreatureData*>(data)->size = pose.Size;
                }
            }
            if (Player* player = ObjectAccessor::FindConnectedPlayer(author))
                ChatHandler(player->GetSession()).SendSysMessage(success ? "Поза НИП сохранена." : "Ошибка БД: поза НИП не сохранена.");
        });
        Commits.AddCallback(std::move(callback));

        if (handler)
            handler->SendSysMessage("Поза сохраняется; дождитесь подтверждения.");

        return true;
    }
}
