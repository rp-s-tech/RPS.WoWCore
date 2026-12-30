#include "RoleplayPhaseMgr.h"

#include "AsyncCallbackProcessor.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "CombatManager.h"
#include "Creature.h"
#include "DB2Stores.h"
#include "DatabaseEnv.h"
#include "Field.h"
#include "GameObject.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QueryResult.h"
#include "RBAC.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayDatabase.h"
#include "RoleplayPlayerTransitionEffects.h"
#include "SharedDefines.h"
#include "Timer.h"
#include "WorldSession.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <fmt/format.h>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using namespace std::string_view_literals;

namespace
{
using LayerKind = RoleplayLayer::Kind;
using LayerContext = RoleplayLayer::Context;

struct LayerKey
{
    uint64 Phase;
    LayerKind Kind;
    uint64 Id;

    bool operator==(LayerKey const&) const = default;
};

struct LayerKeyHash
{
    size_t operator()(LayerKey const& key) const
    {
        return std::hash<uint64>{}(key.Id) ^ (std::hash<uint64>{}(key.Phase) * 2654435761u) ^ (size_t(key.Kind) << 6);
    }
};

LayerKind SpawnKind(RoleplayPhaseSpawnType type)
{
    return type == RoleplayPhaseSpawnType::Creature ? LayerKind::Creature : LayerKind::GameObject;
}

// Completions survive the initiator logging out. Only WORLD submits and polls.
AsyncCallbackProcessor<TransactionCallback> LayerCommits;
// Guarded by _mutationMutex. A spawn deletion can race an outstanding commit.
enum class LayerWrite { Pending, Deleted };
std::unordered_map<LayerKey, LayerWrite, LayerKeyHash> PendingLayers;

void RefreshLayer(LayerKey key, bool lostLayers)
{
    if (key.Kind == LayerKind::Player)
    {
        Player* player = ObjectAccessor::FindPlayerByLowGUID(key.Id);
        if (player && !player->GetActivePropertyId() && sRoleplayPhaseMgr.GetPlayerPhaseId(key.Id, player->GetMapId()) == key.Phase)
        {
            if (lostLayers)
                RoleplayPlayerTransitionEffects::Cleanup(player);
            RoleplayPlayerTransitionEffects::RefreshVisibility(player);
        }
        return;
    }

    bool const creature = key.Kind == LayerKind::Creature;
    auto const type = creature ? RoleplayPhaseSpawnType::Creature : RoleplayPhaseSpawnType::GameObject;
    SpawnData const* data = sObjectMgr->GetSpawnData(creature ? SPAWN_TYPE_CREATURE : SPAWN_TYPE_GAMEOBJECT, key.Id);
    if (!data || sRoleplayPhaseMgr.GetSpawnPhaseId(type, key.Id, data->mapId) != key.Phase)
        return;

    // Collect GUIDs first. Combat and visibility notifications may run AI and change the spawn store.
    std::vector<std::pair<Map*, ObjectGuid>> targets;
    sMapMgr->DoForAllMapsWithMapId(data->mapId, [&](Map* map)
    {
        if (MapManager::GetMapPropertyId(map))
            return;

        auto collect = [&](auto const& store)
        {
            auto [it, end] = store.equal_range(key.Id);
            for (; it != end; ++it)
                if (it->second->IsInWorld())
                    targets.emplace_back(map, it->second->GetGUID());
        };
        if (creature)
            collect(map->GetCreatureBySpawnIdStore());
        else
            collect(map->GetGameObjectBySpawnIdStore());
    });
    for (auto const& [map, guid] : targets)
    {
        if (creature && lostLayers)
            if (Creature* npc = map->GetCreature(guid))
                npc->GetCombatManager().RevalidateCombat();
        WorldObject* object = creature ? static_cast<WorldObject*>(map->GetCreature(guid)) : map->GetGameObject(guid);
        if (object && object->IsInWorld())
            object->UpdateObjectVisibility(true);
    }
}

RoleplayPhaseRole ParseRole(std::string const& value)
{
    if (value == "viewer")
        return RoleplayPhaseRole::Viewer;
    if (value == "editor" || value == "builder") // builder is accepted for legacy rows only.
        return RoleplayPhaseRole::Editor;
    if (value == "manager")
        return RoleplayPhaseRole::Manager;
    return RoleplayPhaseRole::None;
}

std::string EscapeJsonString(std::string_view value)
{
    std::string escaped;
    escaped.reserve(value.size());
    for (unsigned char ch : value)
    {
        switch (ch)
        {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\b': escaped += "\\b"; break;
            case '\f': escaped += "\\f"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:
                if (ch < 0x20)
                    escaped += fmt::format("\\u{:04x}", ch);
                else
                    escaped.push_back(char(ch));
                break;
        }
    }
    return escaped;
}

RoleplayPhaseSpawnType ParseSpawnType(std::string const& value, bool& valid)
{
    valid = true;
    if (value == "creature")
        return RoleplayPhaseSpawnType::Creature;
    if (value == "gameobject")
        return RoleplayPhaseSpawnType::GameObject;

    valid = false;
    return RoleplayPhaseSpawnType::Creature;
}

static_assert(RoleplayPhaseMgr::SharesExclusiveContext(0, 0));
static_assert(RoleplayPhaseMgr::SharesExclusiveContext(42, 42));
static_assert(!RoleplayPhaseMgr::SharesExclusiveContext(0, 42));
static_assert(!RoleplayPhaseMgr::SharesExclusiveContext(42, 43));
}

struct RoleplayPhaseMgr::Snapshot
{
    struct Phase
    {
        uint64 Id = 0;
        std::string Name;
        std::string Description;
        uint32 OwnerAccountId = 0;
        Optional<uint32> MapId;
        bool Enabled = false;
        bool IsPublic = false;
        Optional<uint32> SpawnMap;
        Optional<float> SpawnX;
        Optional<float> SpawnY;
        Optional<float> SpawnZ;
        Optional<float> SpawnO;
        bool EnterSpawn = false;
        bool Archived = false;
        bool Valid = false;
    };

    struct SpawnKey
    {
        RoleplayPhaseSpawnType Type = RoleplayPhaseSpawnType::Creature;
        uint64 SpawnId = 0;

        bool operator==(SpawnKey const& right) const
        {
            return Type == right.Type && SpawnId == right.SpawnId;
        }
    };

    struct SpawnKeyHash
    {
        size_t operator()(SpawnKey const& key) const
        {
            return std::hash<uint64>{}(key.SpawnId) ^ (size_t(key.Type) << 1);
        }
    };

    struct AddonKey
    {
        uint64 PhaseId = 0;
        std::string Key;

        bool operator==(AddonKey const& right) const
        {
            return PhaseId == right.PhaseId && Key == right.Key;
        }
    };

    struct AddonKeyHash
    {
        size_t operator()(AddonKey const& key) const
        {
            return std::hash<uint64>{}(key.PhaseId) ^ (std::hash<std::string>{}(key.Key) << 1);
        }
    };

    std::unordered_map<uint64, Phase> Phases;
    std::unordered_map<uint64, std::unordered_map<uint64, RoleplayPhaseRole>> MembersByPhase;
    std::unordered_map<uint64, uint64> ActivePhaseByCharacter;
    std::unordered_map<uint64, uint64> InvalidActivePhaseByCharacter;
    struct SpawnBinding
    {
        uint64 PhaseId = 0;
        uint32 MapId = 0;
    };

    std::unordered_map<SpawnKey, SpawnBinding, SpawnKeyHash> PhaseBySpawn;
    bool LayersEnabled = false;
    std::unordered_map<LayerKey, uint32, LayerKeyHash> Layers;

    LayerContext ContextFor(LayerKey key) const
    {
        if (Layers.empty())
            return { key.Phase };
        auto it = Layers.find(key);
        return { key.Phase, it == Layers.end() ? 1u : it->second };
    }
    std::unordered_map<AddonKey, uint64, AddonKeyHash> AddonRevisions;
    std::unordered_map<AddonKey, RoleplayPhaseAddonData, AddonKeyHash> AddonData;
};

struct RoleplayPhaseMgr::LoadSummary
{
    uint32 PhaseRows = 0;
    uint32 MemberRows = 0;
    uint32 ActiveRows = 0;
    uint32 SpawnRows = 0;
    uint32 AddonRows = 0;
    uint32 LoadedPhases = 0;
    uint32 LoadedMembers = 0;
    uint32 LoadedActive = 0;
    uint32 LoadedSpawns = 0;
    uint32 LoadedAddonRevisions = 0;
    uint32 InvalidPhase = 0;
    uint32 InvalidMap = 0;
    uint32 MissingPhase = 0;
    uint32 MissingMember = 0;
    uint32 InvalidMember = 0;
    uint32 DuplicateActive = 0;
    uint32 InvalidActive = 0;
    uint32 OrphanSpawn = 0;
    uint32 InvalidSpawn = 0;
    uint32 InvalidAddonData = 0;
    uint32 QueryFailures = 0;

    uint32 Quarantined() const
    {
        return InvalidPhase + InvalidMap + MissingPhase + MissingMember + InvalidMember + DuplicateActive + InvalidActive
            + OrphanSpawn + InvalidSpawn + InvalidAddonData;
    }
};

RoleplayPhaseMgr& RoleplayPhaseMgr::Instance()
{
    static RoleplayPhaseMgr instance;
    return instance;
}

std::shared_ptr<RoleplayPhaseMgr::Snapshot const> RoleplayPhaseMgr::GetSnapshot() const
{
    return std::atomic_load(&_snapshot);
}

bool RoleplayPhaseMgr::WriteActivePhase(uint64 characterGuid, uint32 accountId, uint64 phaseId) const
{
    RoleplayDatabasePreparedStatement* stmt = nullptr;
    if (phaseId)
    {
        if (!accountId)
            return false;

        stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_CHARACTER_RP_PHASE);
        stmt->setUInt64(0, characterGuid);
        stmt->setUInt32(1, accountId);
        stmt->setUInt64(2, phaseId);
    }
    else
    {
        stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_CHARACTER_RP_PHASE);
        stmt->setUInt64(0, characterGuid);
    }

    RoleplayDatabase.DirectExecute(stmt);
    return VerifyActivePhase(characterGuid, phaseId);
}

bool RoleplayPhaseMgr::VerifyActivePhase(uint64 characterGuid, uint64 phaseId) const
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_CHARACTER_RP_PHASE_BY_CHARACTER);
    stmt->setUInt64(0, characterGuid);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
        return false;

    Field* fields = result->Fetch();
    return fields[0].GetUInt64() == (phaseId ? 1u : 0u) && fields[1].GetUInt64() == phaseId;
}

bool RoleplayPhaseMgr::BuildActivePhaseSnapshot(std::shared_ptr<Snapshot>& snapshot,
    std::shared_ptr<Snapshot const> const& current, uint64 characterGuid, uint64 phaseId)
{
    if (!current)
        return false;

    snapshot = std::make_shared<Snapshot>(*current);
    if (phaseId)
        snapshot->ActivePhaseByCharacter[characterGuid] = phaseId;
    else
        snapshot->ActivePhaseByCharacter.erase(characterGuid);

    return true;
}

void RoleplayPhaseMgr::WriteTransitionAudit(uint64 characterGuid, uint32 accountId, std::string_view action,
    uint64 phaseId, std::string_view detail) const
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_AUDIT);
    stmt->setUInt64(0, characterGuid);
    stmt->setUInt32(1, accountId);
    stmt->setString(2, action);
    if (phaseId)
        stmt->setUInt64(3, phaseId);
    else
        stmt->setNull(3);
    stmt->setString(4, detail);
    RoleplayDatabase.DirectExecute(stmt);
}

bool RoleplayPhaseMgr::IsUsablePhase(Snapshot const& snapshot, uint64 phaseId)
{
    auto phase = snapshot.Phases.find(phaseId);
    return phase != snapshot.Phases.end() && phase->second.Valid && phase->second.Enabled && !phase->second.Archived;
}

bool RoleplayPhaseMgr::MapScopeAllows(Snapshot const& snapshot, uint64 phaseId, uint32 mapId)
{
    auto phase = snapshot.Phases.find(phaseId);
    return phase != snapshot.Phases.end() && (!phase->second.MapId || *phase->second.MapId == mapId);
}

bool RoleplayPhaseMgr::HasPhaseSpawn(Snapshot const& snapshot, uint64 phaseId)
{
    auto phase = snapshot.Phases.find(phaseId);
    if (phase == snapshot.Phases.end())
        return false;

    Snapshot::Phase const& value = phase->second;
    return value.SpawnMap && value.SpawnX && value.SpawnY && value.SpawnZ && value.SpawnO;
}

bool RoleplayPhaseMgr::Load()
{
    return ReloadInternal(false);
}

bool RoleplayPhaseMgr::Reload()
{
    return ReloadInternal(true);
}

bool RoleplayPhaseMgr::ReloadInternal(bool validateSpawns)
{
    std::vector<ContextReconciliation> reconciliations;
    {
        std::lock_guard<std::mutex> lock(_mutationMutex);

        uint32 const started = getMSTime();
        std::shared_ptr<Snapshot const> const previous = GetSnapshot();
        std::shared_ptr<Snapshot> candidate;
        LoadSummary summary;
        if (!BuildSnapshot(candidate, summary, validateSpawns))
        {
            TC_LOG_ERROR("roleplay.phase",
                "Roleplay phase reload failed before publication ({} query failures); keeping the previous snapshot.",
                summary.QueryFailures);
            return false;
        }

        // Metadata changes also call Reload. Layer writes have their own async
        // commit path, so only read the layer table at initial startup.
        if (previous)
        {
            candidate->LayersEnabled = previous->LayersEnabled;
            candidate->Layers = previous->Layers;
        }
        else if (QueryResult schema = RoleplayDatabase.Query("SELECT COUNT(*) FROM information_schema.columns "
            "WHERE table_schema = DATABASE() AND table_name = 'rp_phase_layer' "
            "AND column_name IN ('phase_id','subject_type','subject_id','layer_mask')");
            schema && schema->Fetch()[0].GetUInt64() == 4)
        {
            QueryResult rows = RoleplayDatabase.Query("SELECT phase_id, subject_type, subject_id, layer_mask "
                "FROM rp_phase_layer UNION ALL SELECT NULL, NULL, NULL, NULL");
            if (!rows)
            {
                TC_LOG_ERROR("roleplay.phase", "Failed to load rp_phase_layer. Check the roleplay database migration.");
                return false;
            }
            do
            {
                Field* fields = rows->Fetch();
                if (fields[0].IsNull())
                    continue;
                uint64 const phase = fields[0].GetUInt64();
                uint8 const type = fields[1].GetUInt8();
                uint64 const id = fields[2].GetUInt64();
                uint32 const mask = fields[3].GetUInt32();
                if (type <= uint8(LayerKind::GameObject) && id && mask > 1)
                    candidate->Layers.emplace(LayerKey{phase, LayerKind(type), id}, mask);
            } while (rows->NextRow());
            candidate->LayersEnabled = true;
            TC_LOG_INFO("roleplay.phase", "Loaded {} custom layer masks.", candidate->Layers.size());
        }
        else
            TC_LOG_ERROR("roleplay.phase", "Layer commands disabled. Apply 2026_12_25_00_rp_phase_layer.sql and restart worldserver.");

        std::shared_ptr<Snapshot const> const published = candidate;
        std::atomic_store(&_snapshot, std::move(candidate));
        CollectContextReconciliations(previous, published, reconciliations);

        TC_LOG_INFO("roleplay.phase",
            "Loaded RP phase snapshot: {} phases, {} members, {} active contexts, {} spawn mappings, {} addon revisions in {} ms{}.",
            summary.LoadedPhases, summary.LoadedMembers, summary.LoadedActive, summary.LoadedSpawns,
            summary.LoadedAddonRevisions, GetMSTimeDiffToNow(started), validateSpawns ? "" : " (spawn validation deferred)");

        if (summary.Quarantined())
        {
            TC_LOG_WARN("roleplay.phase",
                "RP phase load quarantined {} rows: invalid phase={}, invalid map={}, missing phase={}, invalid member={}, "
                "missing member={}, duplicate active={}, invalid active={}, orphan spawn={}, invalid spawn={}, invalid addon data={}.",
                summary.Quarantined(), summary.InvalidPhase, summary.InvalidMap, summary.MissingPhase,
                summary.InvalidMember, summary.MissingMember, summary.DuplicateActive, summary.InvalidActive, summary.OrphanSpawn,
                summary.InvalidSpawn, summary.InvalidAddonData);
        }
    }

    ApplyContextReconciliations(reconciliations);
    return true;
}

bool RoleplayPhaseMgr::BuildSnapshot(std::shared_ptr<Snapshot>& snapshot, LoadSummary& summary, bool validateSpawns) const
{
    snapshot = std::make_shared<Snapshot>();

    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASES);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
        {
            ++summary.QueryFailures;
            return false;
        }

        do
        {
            Field* fields = result->Fetch();
            if (fields[0].IsNull())
                continue;

            ++summary.PhaseRows;
            Snapshot::Phase phase;
            phase.Id = fields[0].GetUInt64();
            phase.Name = fields[1].GetString();
            phase.Description = fields[2].GetString();
            phase.OwnerAccountId = fields[3].GetUInt32();
            if (!fields[4].IsNull())
                phase.MapId = fields[4].GetUInt32();

            std::string const visibilityMode = fields[5].GetString();
            phase.Enabled = fields[6].GetBool();
            phase.IsPublic = fields[7].GetBool();
            if (!fields[8].IsNull())
                phase.SpawnMap = fields[8].GetUInt32();
            if (!fields[9].IsNull())
                phase.SpawnX = fields[9].GetFloat();
            if (!fields[10].IsNull())
                phase.SpawnY = fields[10].GetFloat();
            if (!fields[11].IsNull())
                phase.SpawnZ = fields[11].GetFloat();
            if (!fields[12].IsNull())
                phase.SpawnO = fields[12].GetFloat();
            phase.EnterSpawn = fields[13].GetBool();
            phase.Archived = !fields[15].IsNull();
            phase.Valid = phase.Id != 0 && visibilityMode == "exclusive";

            if (!phase.Valid)
                ++summary.InvalidPhase;

            if (phase.MapId && !sMapStore.LookupEntry(*phase.MapId))
            {
                phase.Valid = false;
                ++summary.InvalidMap;
            }
            if (phase.SpawnMap && (!sMapStore.LookupEntry(*phase.SpawnMap)
                || (phase.MapId && *phase.MapId != *phase.SpawnMap)))
            {
                phase.Valid = false;
                ++summary.InvalidMap;
            }

            if (!phase.Id)
                continue;

            auto [it, inserted] = snapshot->Phases.emplace(phase.Id, std::move(phase));
            if (!inserted)
            {
                ++summary.InvalidPhase;
                it->second.Valid = false;
            }
        } while (result->NextRow());
    }

    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_MEMBERS);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
        {
            ++summary.QueryFailures;
            return false;
        }

        do
        {
            Field* fields = result->Fetch();
            if (fields[0].IsNull())
                continue;

            ++summary.MemberRows;
            uint64 const phaseId = fields[0].GetUInt64();
            uint64 const characterGuid = fields[1].GetUInt64();
            RoleplayPhaseRole const role = ParseRole(fields[2].GetString());
            auto phase = snapshot->Phases.find(phaseId);
            if (phase == snapshot->Phases.end() || !phase->second.Valid)
            {
                ++summary.MissingPhase;
                continue;
            }

            if (!characterGuid || role == RoleplayPhaseRole::None)
            {
                ++summary.InvalidMember;
                continue;
            }

            auto [it, inserted] = snapshot->MembersByPhase[phaseId].emplace(characterGuid, role);
            if (!inserted)
            {
                ++summary.InvalidMember;
                continue;
            }

            ++summary.LoadedMembers;
        } while (result->NextRow());
    }

    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_CHARACTER_RP_PHASES);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
        {
            ++summary.QueryFailures;
            return false;
        }

        do
        {
            Field* fields = result->Fetch();
            if (fields[0].IsNull())
                continue;

            ++summary.ActiveRows;
            uint64 const characterGuid = fields[0].GetUInt64();
            uint32 accountId = fields[1].GetUInt32();
            uint64 const phaseId = fields[2].GetUInt64();
            if (!characterGuid)
            {
                ++summary.InvalidActive;
                continue;
            }

            if (!accountId)
                accountId = sCharacterCache->GetCharacterAccountIdByGuid(
                    ObjectGuid::Create<HighGuid::Player>(characterGuid));

            if (!IsUsablePhase(*snapshot, phaseId))
            {
                ++summary.MissingPhase;
                snapshot->InvalidActivePhaseByCharacter[characterGuid] = phaseId;
                continue;
            }

            Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
            auto memberIt = snapshot->MembersByPhase.find(phaseId);
            bool const hasMembership = memberIt != snapshot->MembersByPhase.end()
                && memberIt->second.contains(characterGuid);
            bool const isOwnerAccount = accountId && accountId == phase.OwnerAccountId;
            if (!phase.IsPublic && !hasMembership && !isOwnerAccount)
            {
                ++summary.MissingMember;
                if (accountId)
                    snapshot->InvalidActivePhaseByCharacter[characterGuid] = phaseId;
                continue;
            }

            auto [it, inserted] = snapshot->ActivePhaseByCharacter.emplace(characterGuid, phaseId);
            if (!inserted)
            {
                ++summary.DuplicateActive;
                continue;
            }

            ++summary.LoadedActive;
        } while (result->NextRow());
    }

    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_SPAWNS);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
        {
            ++summary.QueryFailures;
            return false;
        }

        do
        {
            Field* fields = result->Fetch();
            if (fields[0].IsNull())
                continue;

            ++summary.SpawnRows;
            uint64 const phaseId = fields[0].GetUInt64();
            bool validType = false;
            RoleplayPhaseSpawnType const type = ParseSpawnType(fields[1].GetString(), validType);
            uint64 const spawnId = fields[2].GetUInt64();
            uint32 const mapId = fields[3].GetUInt32();
            if (!validType || !spawnId || !IsUsablePhase(*snapshot, phaseId) || !sMapStore.LookupEntry(mapId))
            {
                ++summary.InvalidSpawn;
                continue;
            }

            if (!MapScopeAllows(*snapshot, phaseId, mapId))
            {
                ++summary.InvalidMap;
                continue;
            }

            // ObjectMgr has not loaded permanent spawns during Roleplay::LoadAllTables.
            // Do not publish unvalidated mappings: common is the fail-closed early state.
            if (!validateSpawns)
                continue;

            bool const existsOnExpectedMap = type == RoleplayPhaseSpawnType::Creature
                ? sObjectMgr->GetCreatureData(static_cast<ObjectGuid::LowType>(spawnId))
                    && sObjectMgr->GetCreatureData(static_cast<ObjectGuid::LowType>(spawnId))->mapId == mapId
                : sObjectMgr->GetGameObjectData(static_cast<ObjectGuid::LowType>(spawnId))
                    && sObjectMgr->GetGameObjectData(static_cast<ObjectGuid::LowType>(spawnId))->mapId == mapId;
            if (!existsOnExpectedMap)
            {
                ++summary.OrphanSpawn;
                continue;
            }

            Snapshot::SpawnKey const key{ type, spawnId };
            auto [it, inserted] = snapshot->PhaseBySpawn.emplace(key, Snapshot::SpawnBinding{ phaseId, mapId });
            if (!inserted)
            {
                ++summary.InvalidSpawn;
                continue;
            }

            ++summary.LoadedSpawns;
        } while (result->NextRow());
    }

    {
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_ADDON_DATA);
        PreparedQueryResult result = RoleplayDatabase.Query(stmt);
        if (!result)
        {
            ++summary.QueryFailures;
            return false;
        }

        do
        {
            Field* fields = result->Fetch();
            if (fields[0].IsNull())
                continue;

            ++summary.AddonRows;
            uint64 const phaseId = fields[0].GetUInt64();
            std::string const key = fields[1].GetString();
            std::string const value = fields[2].GetString();
            uint64 const revision = fields[3].GetUInt64();
            uint64 const updatedBy = fields[4].GetUInt64();
            if (!IsUsablePhase(*snapshot, phaseId) || key.empty() || !revision)
            {
                ++summary.InvalidAddonData;
                continue;
            }

            Snapshot::AddonKey addonKey{ phaseId, key };
            bool const revisionInserted = snapshot->AddonRevisions.emplace(addonKey, revision).second;
            bool const dataInserted = snapshot->AddonData.emplace(std::move(addonKey),
                RoleplayPhaseAddonData{ key, value, revision, updatedBy }).second;
            if (!revisionInserted || !dataInserted)
            {
                ++summary.InvalidAddonData;
                continue;
            }

            ++summary.LoadedAddonRevisions;
        } while (result->NextRow());
    }

    for (auto const& [phaseId, phase] : snapshot->Phases)
        if (phase.Valid && phase.Enabled && !phase.Archived)
            ++summary.LoadedPhases;

    return true;
}

uint64 RoleplayPhaseMgr::GetPlayerPhaseId(uint64 characterGuid) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return 0;

    auto active = snapshot->ActivePhaseByCharacter.find(characterGuid);
    return active != snapshot->ActivePhaseByCharacter.end() && IsUsablePhase(*snapshot, active->second) ? active->second : 0;
}

uint64 RoleplayPhaseMgr::GetPlayerPhaseId(uint64 characterGuid, uint32 mapId) const
{
    return GetPlayerContext(characterGuid, mapId).PhaseId;
}

LayerContext RoleplayPhaseMgr::GetPlayerContext(uint64 characterGuid, uint32 mapId) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return {};

    auto active = snapshot->ActivePhaseByCharacter.find(characterGuid);
    uint64 const phase = active != snapshot->ActivePhaseByCharacter.end() && IsUsablePhase(*snapshot, active->second)
        && MapScopeAllows(*snapshot, active->second, mapId) ? active->second : 0;
    return snapshot->ContextFor({ phase, LayerKind::Player, characterGuid });
}

uint64 RoleplayPhaseMgr::GetSpawnPhaseId(RoleplayPhaseSpawnType type, uint64 spawnId) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return 0;

    Snapshot::SpawnKey const key{ type, spawnId };
    auto binding = snapshot->PhaseBySpawn.find(key);
    return binding != snapshot->PhaseBySpawn.end() && IsUsablePhase(*snapshot, binding->second.PhaseId)
        ? binding->second.PhaseId : 0;
}

uint64 RoleplayPhaseMgr::GetSpawnPhaseId(RoleplayPhaseSpawnType type, uint64 spawnId, uint32 mapId) const
{
    return GetSpawnContext(type, spawnId, mapId).PhaseId;
}

LayerContext RoleplayPhaseMgr::GetSpawnContext(RoleplayPhaseSpawnType type, uint64 spawnId, uint32 mapId) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return {};

    Snapshot::SpawnKey const key{ type, spawnId };
    auto binding = snapshot->PhaseBySpawn.find(key);
    uint64 const phase = binding != snapshot->PhaseBySpawn.end() && binding->second.MapId == mapId
        && IsUsablePhase(*snapshot, binding->second.PhaseId) ? binding->second.PhaseId : 0;
    return snapshot->ContextFor({ phase, SpawnKind(type), spawnId });
}

void RoleplayPhaseMgr::ProcessLayerChanges()
{
    LayerCommits.ProcessReadyCallbacks();
}

bool RoleplayPhaseMgr::HasPendingGameObjectLayer(uint64 spawnId) const
{
    std::lock_guard lock(_mutationMutex);
    return std::ranges::any_of(PendingLayers, [spawnId](auto const& entry)
    {
        return entry.first.Kind == LayerKind::GameObject && entry.first.Id == spawnId;
    });
}

bool RoleplayPhaseMgr::ApplyCommittedGameObject(uint64 spawnId, uint32 mapId, LayerContext const* context)
{
    return ApplyCommittedGameObjects({ &spawnId, 1 }, mapId, context);
}

bool RoleplayPhaseMgr::ApplyCommittedGameObjects(std::span<uint64 const> spawnIds, uint32 mapId, LayerContext const* context)
{
    if (spawnIds.empty())
        return false;
    std::unordered_set<uint64> ids;
    ids.reserve(spawnIds.size());
    for (uint64 id : spawnIds)
        if (!RpsCollection::GoLock::Busy(id) || !ids.insert(id).second)
            return false;

    std::lock_guard lock(_mutationMutex);
    auto current = GetSnapshot();
    if (!current || (context && (!context->LayerMask || (context->LayerMask > 1 && !current->LayersEnabled)
        || (context->PhaseId && (!IsUsablePhase(*current, context->PhaseId)
            || !MapScopeAllows(*current, context->PhaseId, mapId))))))
        return false;

    auto matches = [&ids](auto const& entry)
    {
        return entry.first.Kind == LayerKind::GameObject && ids.contains(entry.first.Id);
    };
    if (std::ranges::any_of(PendingLayers, matches))
        return false;
    // Common world, default layer: typically no snapshot mutation is needed.
    if ((!context || (!context->PhaseId && context->LayerMask == 1))
        && std::ranges::none_of(spawnIds, [&](uint64 id)
            { return current->PhaseBySpawn.contains({ RoleplayPhaseSpawnType::GameObject, id }); })
        && std::ranges::none_of(current->Layers, matches))
        return true;

    // Readers see one complete group even when several layers are replaced.
    auto next = std::make_shared<Snapshot>(*current);
    std::erase_if(next->Layers, matches);
    for (uint64 id : spawnIds)
    {
        Snapshot::SpawnKey const key{ RoleplayPhaseSpawnType::GameObject, id };
        if (context && context->PhaseId)
            next->PhaseBySpawn[key] = { context->PhaseId, mapId };
        else
            next->PhaseBySpawn.erase(key);
        if (context && context->LayerMask > 1)
            next->Layers[{ context->PhaseId, LayerKind::GameObject, id }] = context->LayerMask;
    }
    std::atomic_store(&_snapshot, std::move(next));
    return true;
}

RoleplayLayer::Result RoleplayPhaseMgr::QueueLayerChange(Player* actor, LayerKind kind, uint64 id, LayerContext expected, uint32 mask)
{
    using RoleplayLayer::Result;
    if (!actor || !actor->GetSession() || actor->GetActivePropertyId() || !id || !mask)
        return Result::Unavailable;
    if (kind == LayerKind::GameObject && (RpsCollection::GoLock::Busy(id) || RpsCollection::Spawn::Bound(id)))
        return Result::Busy;

    LayerKey const key{ expected.PhaseId, kind, id };
    ObjectGuid const actorGuid = actor->GetGUID();
    uint32 const account = actor->GetSession()->GetAccountId();
    {
        std::lock_guard lock(_mutationMutex);
        auto current = GetSnapshot();
        if (!current || !current->LayersEnabled)
            return Result::Unavailable;
        uint32 const mapId = actor->GetMapId();
        uint64 const targetPhase = kind == LayerKind::Player ? GetPlayerPhaseId(id, mapId)
            : GetSpawnPhaseId(kind == LayerKind::Creature ? RoleplayPhaseSpawnType::Creature : RoleplayPhaseSpawnType::GameObject, id, mapId);
        if (targetPhase != key.Phase || GetPlayerPhaseId(actorGuid.GetCounter(), mapId) != key.Phase
            || current->ContextFor(key).LayerMask != expected.LayerMask || PendingLayers.contains(key))
            return Result::Busy;
        if (mask == expected.LayerMask)
            return Result::Unchanged;
        PendingLayers.emplace(key, LayerWrite::Pending);
    }

    // All interpolated fields are integers. No command text reaches SQL.
    auto transaction = RoleplayDatabase.BeginTransaction();
    if (mask == 1)
        transaction->PAppend("DELETE FROM rp_phase_layer WHERE phase_id = {} AND subject_type = {} AND subject_id = {}",
            key.Phase, uint32(kind), id);
    else
        transaction->PAppend("INSERT INTO rp_phase_layer (phase_id, subject_type, subject_id, layer_mask) "
            "VALUES ({}, {}, {}, {}) ON DUPLICATE KEY UPDATE layer_mask = VALUES(layer_mask)", key.Phase, uint32(kind), id, mask);

    auto* audit = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_AUDIT);
    audit->setUInt64(0, actorGuid.GetCounter());
    audit->setUInt32(1, account);
    audit->setString(2, "layer_change"sv);
    if (key.Phase)
        audit->setUInt64(3, key.Phase);
    else
        audit->setNull(3);
    audit->setString(4, fmt::format(R"({{"type":{},"id":{},"before":{},"after":{}}})", uint32(kind), id, expected.LayerMask, mask));
    transaction->Append(audit);

    auto commit = RoleplayDatabase.AsyncCommitTransaction(transaction);
    commit.AfterComplete([this, key, mask, actorGuid, account, lostLayers = (expected.LayerMask & ~mask) != 0](bool success)
    {
        {
            std::lock_guard lock(_mutationMutex);
            auto pending = PendingLayers.extract(key);
            if (pending.mapped() == LayerWrite::Deleted)
            {
                if (success)
                    RoleplayDatabase.PExecute("DELETE FROM rp_phase_layer WHERE phase_id = {} AND subject_type = {} AND subject_id = {}",
                        key.Phase, uint32(key.Kind), key.Id);
                success = false;
            }
            if (success)
            {
                // Merge into the latest snapshot, preserving intervening phase changes.
                auto next = std::make_shared<Snapshot>(*GetSnapshot());
                if (mask == 1)
                    next->Layers.erase(key);
                else
                    next->Layers[key] = mask;
                std::atomic_store(&_snapshot, std::move(next));
            }
        }
        if (success)
            RefreshLayer(key, lostLayers);
        if (Player* sender = ObjectAccessor::FindPlayer(actorGuid); sender && sender->GetSession()->GetAccountId() == account)
            ChatHandler(sender->GetSession()).SendSysMessage(fmt::format("RP {} / {} {}: {}", key.Phase,
                key.Kind == LayerKind::Player ? "player" : key.Kind == LayerKind::Creature ? "creature" : "gameobject",
                key.Id, success ? "слои " + RoleplayLayer::Format(mask) : "изменение слоёв не сохранено"));
    });
    LayerCommits.AddCallback(std::move(commit));
    return Result::Queued;
}

bool RoleplayPhaseMgr::AssignPersistentSpawn(RoleplayPhaseSpawnType type, uint64 spawnId, uint32 mapId, uint64 phaseId)
{
    if (!spawnId)
        return false;

    SpawnData const* data = sObjectMgr->GetSpawnData(
        type == RoleplayPhaseSpawnType::Creature ? SPAWN_TYPE_CREATURE : SPAWN_TYPE_GAMEOBJECT, spawnId);
    return data && data->mapId == mapId && AssignPersistentSpawns(type, { spawnId }, phaseId);
}

bool RoleplayPhaseMgr::ClearPersistentSpawn(RoleplayPhaseSpawnType type, uint64 spawnId)
{
    return spawnId && ClearPersistentSpawns(type, { spawnId }, true);
}

bool RoleplayPhaseMgr::InitializePersistentSpawn(RoleplayPhaseSpawnType type, uint64 spawnId, LayerContext creator)
{
    if (!spawnId || !creator.LayerMask)
        return false;
    if (!creator.PhaseId && creator.LayerMask == 1)
        return true;
    return StoreSpawnContexts(type, { spawnId }, creator.PhaseId, creator.LayerMask);
}

void RoleplayPhaseMgr::InitializeStagedSpawns(RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds,
    LayerContext creator, std::function<void(bool)> done, RoleplayDatabaseTransaction transaction)
{
    if (!creator.LayerMask || spawnIds.empty() || std::find(spawnIds.begin(), spawnIds.end(), 0) != spawnIds.end())
        done(false);
    else if (!transaction && !creator.PhaseId && creator.LayerMask == 1)
        done(true);
    else if (!StoreSpawnContexts(type, spawnIds, creator.PhaseId, creator.LayerMask, done, std::move(transaction)))
        done(false);
}

bool RoleplayPhaseMgr::AssignPersistentSpawns(RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds, uint64 phaseId)
{
    // Reassigning existing spawns preserves their per-phase layers.
    return phaseId && StoreSpawnContexts(type, spawnIds, phaseId, 0);
}

bool RoleplayPhaseMgr::StoreSpawnContexts(RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds,
    uint64 phaseId, uint32 initialMask, std::function<void(bool)> done, RoleplayDatabaseTransaction transaction)
{
    if (spawnIds.empty())
        return false;

    std::vector<std::pair<uint64, uint32>> mappings;
    mappings.reserve(spawnIds.size());
    for (uint64 spawnId : spawnIds)
    {
        if (type == RoleplayPhaseSpawnType::GameObject
            && (RpsCollection::GoLock::Busy(spawnId) || RpsCollection::Spawn::Bound(spawnId)))
            return false;
        SpawnData const* data = sObjectMgr->GetSpawnData(
            type == RoleplayPhaseSpawnType::Creature ? SPAWN_TYPE_CREATURE : SPAWN_TYPE_GAMEOBJECT, spawnId);
        if (!spawnId || !data || !sMapStore.LookupEntry(data->mapId))
            return false;
        mappings.emplace_back(spawnId, data->mapId);
    }

    std::sort(mappings.begin(), mappings.end());
    mappings.erase(std::unique(mappings.begin(), mappings.end()), mappings.end());

    std::lock_guard<std::mutex> lock(_mutationMutex);
    std::shared_ptr<Snapshot const> const current = GetSnapshot();
    if (!current || (phaseId && !IsUsablePhase(*current, phaseId)) || (initialMask > 1 && !current->LayersEnabled))
        return false;
    for (auto const& [spawnId, mapId] : mappings)
        if (phaseId && !MapScopeAllows(*current, phaseId, mapId))
            return false;

    auto withBindings = [type, phaseId, initialMask, mappings](Snapshot const& base)
    {
        auto next = std::make_shared<Snapshot>(base);
        for (auto const& [spawnId, mapId] : mappings)
        {
            if (phaseId)
                next->PhaseBySpawn[{ type, spawnId }] = Snapshot::SpawnBinding{ phaseId, mapId };
            if (initialMask > 1)
                next->Layers[{ phaseId, SpawnKind(type), spawnId }] = initialMask;
        }
        return next;
    };

    if (!transaction)
        transaction = RoleplayDatabase.BeginTransaction();
    for (auto const& [spawnId, mapId] : mappings)
    {
        if (initialMask > 1)
            transaction->PAppend("INSERT INTO rp_phase_layer (phase_id, subject_type, subject_id, layer_mask) "
                "VALUES ({}, {}, {}, {})", phaseId, uint32(SpawnKind(type)), spawnId, initialMask);
        if (!phaseId)
            continue;
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_SPAWN);
        stmt->setUInt64(0, phaseId);
        stmt->setString(1, type == RoleplayPhaseSpawnType::Creature ? "creature"sv : "gameobject"sv);
        stmt->setUInt64(2, spawnId);
        stmt->setUInt32(3, mapId);
        transaction->Append(stmt);
    }
    if (done)
    {
        auto commit = RoleplayDatabase.AsyncCommitTransaction(transaction);
        commit.AfterComplete([this, phaseId, initialMask, withBindings = std::move(withBindings), done = std::move(done)](bool success)
        {
            if (success && (phaseId || initialMask > 1))
            {
                std::lock_guard guard(_mutationMutex);
                auto latest = GetSnapshot();
                success = latest && (!phaseId || IsUsablePhase(*latest, phaseId));
                if (success)
                    std::atomic_store(&_snapshot, withBindings(*latest));
            }
            done(success);
        });
        LayerCommits.AddCallback(std::move(commit));
        return true;
    }

    auto candidate = withBindings(*current);
    RoleplayDatabase.DirectCommitTransaction(transaction);
    for (auto const& [spawnId, mapId] : mappings)
    {
        if (initialMask > 1)
        {
            QueryResult layer = RoleplayDatabase.PQuery("SELECT layer_mask FROM rp_phase_layer "
                "WHERE phase_id = {} AND subject_type = {} AND subject_id = {}", phaseId, uint32(SpawnKind(type)), spawnId);
            if (!layer || layer->Fetch()[0].GetUInt32() != initialMask)
            {
                TC_LOG_ERROR("roleplay.phase", "Failed to verify initial layers for spawn {} in phase {}.", spawnId, phaseId);
                return false;
            }
        }
        if (phaseId && !VerifyPersistentSpawnMapping(type, spawnId, phaseId, mapId))
        {
            TC_LOG_ERROR("roleplay.phase",
                "Refusing to publish RP spawn mappings for phase {}: DB commit verification failed for spawn {}.",
                phaseId, spawnId);
            return false;
        }
    }
    std::atomic_store(&_snapshot, std::move(candidate));
    return true;
}

bool RoleplayPhaseMgr::ClearPersistentSpawns(RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds, bool deleting)
{
    if (spawnIds.empty())
        return false;
    if (type == RoleplayPhaseSpawnType::GameObject && std::ranges::any_of(spawnIds, [](uint64 id)
        { return RpsCollection::Spawn::Bound(id) || RpsCollection::GoLock::Busy(id); }))
        return false;

    std::vector<uint64> uniqueSpawnIds = spawnIds;
    std::sort(uniqueSpawnIds.begin(), uniqueSpawnIds.end());
    uniqueSpawnIds.erase(std::remove(uniqueSpawnIds.begin(), uniqueSpawnIds.end(), 0), uniqueSpawnIds.end());
    uniqueSpawnIds.erase(std::unique(uniqueSpawnIds.begin(), uniqueSpawnIds.end()), uniqueSpawnIds.end());
    if (uniqueSpawnIds.empty())
        return false;

    std::lock_guard<std::mutex> lock(_mutationMutex);
    std::shared_ptr<Snapshot const> const current = GetSnapshot();
    if (!current)
        return false;

    std::shared_ptr<Snapshot> candidate;
    try
    {
        candidate = std::make_shared<Snapshot>(*current);
        for (uint64 spawnId : uniqueSpawnIds)
            candidate->PhaseBySpawn.erase({ type, spawnId });
    }
    catch (std::exception const& exception)
    {
        TC_LOG_ERROR("roleplay.phase", "Failed to prepare removal of {} persistent spawn mappings: {}.",
            uniqueSpawnIds.size(), exception.what());
        return false;
    }

    RoleplayDatabaseTransaction transaction = RoleplayDatabase.BeginTransaction();
    for (uint64 spawnId : uniqueSpawnIds)
    {
        // Unassigning a phase preserves its layers. Deleting a spawn retires its id in every phase.
        if (deleting && candidate->LayersEnabled)
        {
            auto matches = [=](auto const& entry) { return entry.first.Kind == SpawnKind(type) && entry.first.Id == spawnId; };
            std::erase_if(candidate->Layers, matches);
            for (auto& pending : PendingLayers)
                if (matches(pending))
                    pending.second = LayerWrite::Deleted;
            transaction->PAppend("DELETE FROM rp_phase_layer WHERE subject_type = {} AND subject_id = {}", uint32(SpawnKind(type)), spawnId);
        }
        RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_RP_PHASE_SPAWN);
        stmt->setString(0, type == RoleplayPhaseSpawnType::Creature ? "creature"sv : "gameobject"sv);
        stmt->setUInt64(1, spawnId);
        transaction->Append(stmt);
    }
    RoleplayDatabase.DirectCommitTransaction(transaction);
    for (uint64 spawnId : uniqueSpawnIds)
    {
        if (!VerifyPersistentSpawnCleared(type, spawnId))
        {
            TC_LOG_ERROR("roleplay.phase",
                "Refusing to publish RP spawn clears: DB commit verification failed for spawn {}.", spawnId);
            return false;
        }
    }
    std::atomic_store(&_snapshot, std::move(candidate));
    return true;
}

bool RoleplayPhaseMgr::IsEnabled(uint64 phaseId) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    return snapshot && IsUsablePhase(*snapshot, phaseId);
}

bool RoleplayPhaseMgr::HasRole(uint64 phaseId, uint64 characterGuid, uint32 accountId, RoleplayPhaseRole required) const
{
    if (required == RoleplayPhaseRole::None)
        return true;

    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !IsUsablePhase(*snapshot, phaseId))
        return false;

    return GetMemberRole(phaseId, characterGuid, accountId) >= required;
}

RoleplayPhaseRole RoleplayPhaseMgr::GetMemberRole(uint64 phaseId, uint64 characterGuid, uint32 accountId) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId)
        return RoleplayPhaseRole::None;

    auto phase = snapshot->Phases.find(phaseId);
    if (phase == snapshot->Phases.end())
        return RoleplayPhaseRole::None;

    if (accountId && accountId == phase->second.OwnerAccountId)
        return RoleplayPhaseRole::Owner;

    auto members = snapshot->MembersByPhase.find(phaseId);
    if (members == snapshot->MembersByPhase.end())
        return RoleplayPhaseRole::None;

    auto member = members->second.find(characterGuid);
    return member != members->second.end() ? member->second : RoleplayPhaseRole::None;
}

bool RoleplayPhaseMgr::CanDiscover(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId || !snapshot->Phases.count(phaseId))
        return false;

    if (staffAccess)
        return true;

    // Owner/member always discover their phases (including archived soft-deleted ones).
    if (GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Viewer)
        return true;

    Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
    return CanDiscoverUsablePhase(phase.IsPublic, IsUsablePhase(*snapshot, phaseId), false);
}

bool RoleplayPhaseMgr::CanView(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess) const
{
    return CanDiscover(phaseId, characterGuid, accountId, staffAccess);
}

bool RoleplayPhaseMgr::CanEnter(uint64 phaseId, uint64 characterGuid, uint32 accountId, uint32 mapId,
    bool staffAccess) const
{
    if (!phaseId)
        return true;

    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !IsUsablePhase(*snapshot, phaseId) || !MapScopeAllows(*snapshot, phaseId, mapId))
        return false;

    if (staffAccess)
        return true;

    Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
    if (phase.IsPublic)
        return true;

    // Account owner may enter without a membership row (create/set-owner write manager ACL only).
    if (accountId && accountId == phase.OwnerAccountId)
        return true;

    auto members = snapshot->MembersByPhase.find(phaseId);
    if (members == snapshot->MembersByPhase.end())
        return false;

    auto member = members->second.find(characterGuid);
    return member != members->second.end() && member->second >= RoleplayPhaseRole::Viewer;
}

bool RoleplayPhaseMgr::CanEdit(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess,
    bool serverStaff) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId || !IsUsablePhase(*snapshot, phaseId))
        return false;

    Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
    if (phase.OwnerAccountId == 0)
        return serverStaff;

    return staffAccess || GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Editor;
}

bool RoleplayPhaseMgr::CanManage(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess,
    bool serverStaff) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId || !IsUsablePhase(*snapshot, phaseId))
        return false;

    Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
    if (phase.OwnerAccountId == 0)
        return serverStaff;

    return staffAccess || GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Manager;
}

bool RoleplayPhaseMgr::CanOwnPhase(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess,
    bool serverStaff) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId || !IsUsablePhase(*snapshot, phaseId))
        return false;

    Snapshot::Phase const& phase = snapshot->Phases.at(phaseId);
    if (phase.OwnerAccountId == 0)
        return serverStaff;

    return staffAccess || GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Owner;
}

bool RoleplayPhaseMgr::CanArchive(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess,
    bool serverStaff) const
{
    return CanOwnPhase(phaseId, characterGuid, accountId, staffAccess, serverStaff);
}

bool RoleplayPhaseMgr::CanUnarchive(uint64 phaseId, uint64 characterGuid, uint32 accountId, bool staffAccess,
    bool serverStaff) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !phaseId)
        return false;

    auto phase = snapshot->Phases.find(phaseId);
    if (phase == snapshot->Phases.end() || !phase->second.Valid || !phase->second.Archived)
        return false;

    if (phase->second.OwnerAccountId == 0)
        return serverStaff;

    return staffAccess || GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Owner;
}

bool RoleplayPhaseMgr::IsOwnedOrMember(uint64 phaseId, uint64 characterGuid, uint32 accountId) const
{
    return GetMemberRole(phaseId, characterGuid, accountId) >= RoleplayPhaseRole::Viewer;
}

bool RoleplayPhaseMgr::IsOwnerAccount(uint64 phaseId, uint32 accountId) const
{
    if (!phaseId || !accountId)
        return false;

    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return false;

    auto phase = snapshot->Phases.find(phaseId);
    return phase != snapshot->Phases.end() && phase->second.OwnerAccountId == accountId;
}

bool RoleplayPhaseMgr::CanMutateCommonWorld(uint32 securityLevel)
{
    return securityLevel >= SEC_GAMEMASTER;
}

uint64 RoleplayPhaseMgr::GetAddonDataRevision(uint64 phaseId, std::string_view key) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !IsUsablePhase(*snapshot, phaseId))
        return 0;

    Snapshot::AddonKey const addonKey{ phaseId, std::string(key) };
    auto revision = snapshot->AddonRevisions.find(addonKey);
    return revision != snapshot->AddonRevisions.end() ? revision->second : 0;
}

bool RoleplayPhaseMgr::GetAddonData(uint64 phaseId, std::string_view key, RoleplayPhaseAddonData& data) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !IsUsablePhase(*snapshot, phaseId))
        return false;

    Snapshot::AddonKey const addonKey{ phaseId, std::string(key) };
    auto value = snapshot->AddonData.find(addonKey);
    if (value == snapshot->AddonData.end())
        return false;

    data = value->second;
    return true;
}

void RoleplayPhaseMgr::GetAddonDataByNamespace(uint64 phaseId, std::string_view nameSpace,
    std::vector<RoleplayPhaseAddonData>& data) const
{
    data.clear();
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !IsUsablePhase(*snapshot, phaseId))
        return;

    std::string prefix;
    if (!nameSpace.empty())
    {
        prefix.assign(nameSpace);
        prefix.push_back(':');
    }

    for (auto const& [key, value] : snapshot->AddonData)
        if (key.PhaseId == phaseId && (prefix.empty() || value.Key.starts_with(prefix)))
            data.push_back(value);
}

void RoleplayPhaseMgr::RegisterAddonMessageHandler(RoleplayPhaseAddonMessageHandler handler)
{
    _addonMessageHandler = handler;
}

bool RoleplayPhaseMgr::HandleAddonMessage(Player* player, uint32 chatType, std::string_view prefix,
    std::string_view message, bool selfWhisper) const
{
    return _addonMessageHandler && _addonMessageHandler(player, chatType, prefix, message, selfWhisper);
}

void RoleplayPhaseMgr::RegisterTransitionHandler(RoleplayPhaseTransitionHandler handler)
{
    _transitionHandler = handler;
}

bool RoleplayPhaseMgr::GetPhaseInfo(uint64 phaseId, RoleplayPhaseInfo& info) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return false;

    auto phase = snapshot->Phases.find(phaseId);
    if (phase == snapshot->Phases.end())
        return false;

    info.Id = phase->second.Id;
    info.Name = phase->second.Name;
    info.Description = phase->second.Description;
    info.OwnerAccountId = phase->second.OwnerAccountId;
    info.MapId = phase->second.MapId;
    info.Enabled = phase->second.Enabled;
    info.IsPublic = phase->second.IsPublic;
    info.SpawnMap = phase->second.SpawnMap;
    info.SpawnX = phase->second.SpawnX;
    info.SpawnY = phase->second.SpawnY;
    info.SpawnZ = phase->second.SpawnZ;
    info.SpawnO = phase->second.SpawnO;
    info.EnterSpawn = phase->second.EnterSpawn;
    info.Archived = phase->second.Archived;
    info.Valid = phase->second.Valid;
    info.Members.clear();

    if (auto members = snapshot->MembersByPhase.find(phaseId); members != snapshot->MembersByPhase.end())
        for (auto const& [characterGuid, role] : members->second)
            info.Members.push_back({ characterGuid, role });

    return true;
}

void RoleplayPhaseMgr::GetPhaseList(std::vector<RoleplayPhaseInfo>& phases) const
{
    phases.clear();
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot)
        return;

    phases.reserve(snapshot->Phases.size());
    for (auto const& [phaseId, phase] : snapshot->Phases)
    {
        RoleplayPhaseInfo info;
        info.Id = phase.Id;
        info.Name = phase.Name;
        info.Description = phase.Description;
        info.OwnerAccountId = phase.OwnerAccountId;
        info.MapId = phase.MapId;
        info.Enabled = phase.Enabled;
        info.IsPublic = phase.IsPublic;
        info.SpawnMap = phase.SpawnMap;
        info.SpawnX = phase.SpawnX;
        info.SpawnY = phase.SpawnY;
        info.SpawnZ = phase.SpawnZ;
        info.SpawnO = phase.SpawnO;
        info.EnterSpawn = phase.EnterSpawn;
        info.Archived = phase.Archived;
        info.Valid = phase.Valid;

        if (auto members = snapshot->MembersByPhase.find(phaseId); members != snapshot->MembersByPhase.end())
            for (auto const& [characterGuid, role] : members->second)
                info.Members.push_back({ characterGuid, role });

        phases.push_back(std::move(info));
    }
}

bool RoleplayPhaseMgr::GetSpawnInfo(RoleplayPhaseSpawnType type, uint64 spawnId, RoleplayPhaseSpawnInfo& info) const
{
    std::shared_ptr<Snapshot const> snapshot = GetSnapshot();
    if (!snapshot || !spawnId)
        return false;

    Snapshot::SpawnKey const key{ type, spawnId };
    auto mapping = snapshot->PhaseBySpawn.find(key);
    if (mapping == snapshot->PhaseBySpawn.end() || !IsUsablePhase(*snapshot, mapping->second.PhaseId))
        return false;

    info.PhaseId = mapping->second.PhaseId;
    info.Type = type;
    info.SpawnId = spawnId;
    info.MapId = mapping->second.MapId;
    return info.MapId != 0;
}

bool RoleplayPhaseMgr::Create(std::string const& name, std::string const& description, uint32 ownerAccountId,
    uint64 ownerCharacterGuid, uint64& phaseId, Optional<uint32> mapId)
{
    if (name.empty() || name.size() > 96 || description.size() > 255 || !ownerAccountId
        || !ownerCharacterGuid || (mapId && !sMapStore.LookupEntry(*mapId)))
        return false;

    phaseId = 0;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE);
    stmt->setString(0, name);
    stmt->setString(1, description);
    stmt->setUInt32(2, ownerAccountId);
    if (mapId)
        stmt->setUInt32(3, *mapId);
    else
        stmt->setNull(3);
    stmt->setString(4, "exclusive"sv);
    stmt->setBool(5, true);
    RoleplayDatabase.DirectExecute(stmt);

    phaseId = QueryLatestPhaseIdByMeta(name, description, ownerAccountId, mapId);
    if (!phaseId)
    {
        TC_LOG_ERROR("roleplay.phase", "Create RP phase failed: inserted row for '{}' was not readable by meta query.", name);
        return false;
    }

    stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_MEMBER);
    stmt->setUInt64(0, phaseId);
    stmt->setUInt64(1, ownerCharacterGuid);
    stmt->setString(2, "manager"sv);
    RoleplayDatabase.DirectExecute(stmt);
    return Reload();
}

bool RoleplayPhaseMgr::Archive(uint64 phaseId, uint64 actorCharacterGuid, uint32 actorAccountId, bool staffBypass,
    bool serverStaff)
{
    if (!CanArchive(phaseId, actorCharacterGuid, actorAccountId, staffBypass, serverStaff))
        return false;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_ARCHIVE);
    stmt->setUInt64(0, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    return Reload();
}

bool RoleplayPhaseMgr::Unarchive(uint64 phaseId, uint64 actorCharacterGuid, uint32 actorAccountId, bool staffBypass,
    bool serverStaff)
{
    if (!CanUnarchive(phaseId, actorCharacterGuid, actorAccountId, staffBypass, serverStaff))
        return false;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_UNARCHIVE);
    stmt->setUInt64(0, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    return Reload();
}

bool RoleplayPhaseMgr::RemoveMember(uint64 phaseId, uint64 characterGuid, uint64 actorCharacterGuid, uint32 actorAccountId,
    bool staffAccess, bool serverStaff)
{
    if (!characterGuid || !CanManage(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_RP_PHASE_MEMBER);
    stmt->setUInt64(0, phaseId);
    stmt->setUInt64(1, characterGuid);
    RoleplayDatabase.DirectExecute(stmt);
    return Reload();
}

bool RoleplayPhaseMgr::AssignSpawn(uint64 phaseId, RoleplayPhaseSpawnType type, uint64 spawnId,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    return AssignSpawns(phaseId, type, { spawnId }, actorCharacterGuid, actorAccountId, staffAccess, serverStaff);
}

bool RoleplayPhaseMgr::AssignSpawns(uint64 phaseId, RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    return !spawnIds.empty()
        && CanEdit(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff)
        && AssignPersistentSpawns(type, spawnIds, phaseId);
}

bool RoleplayPhaseMgr::ClearSpawn(RoleplayPhaseSpawnType type, uint64 spawnId,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    return ClearSpawns(type, { spawnId }, actorCharacterGuid, actorAccountId, staffAccess, serverStaff);
}

bool RoleplayPhaseMgr::ClearSpawns(RoleplayPhaseSpawnType type, std::vector<uint64> const& spawnIds,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    if (spawnIds.empty())
        return false;

    Optional<uint64> phaseId;
    for (uint64 spawnId : spawnIds)
    {
        RoleplayPhaseSpawnInfo info;
        if (!spawnId || !GetSpawnInfo(type, spawnId, info))
            return false;
        if (!phaseId)
            phaseId = info.PhaseId;
        else if (*phaseId != info.PhaseId)
            return false;
    }

    return phaseId && CanEdit(*phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff)
        && ClearPersistentSpawns(type, spawnIds);
}

bool RoleplayPhaseMgr::TransitionCharacter(uint64 characterGuid, uint64 phaseId, uint32 accountId, uint32 mapId)
{
    if (!characterGuid)
        return false;

    std::lock_guard<std::mutex> lock(_mutationMutex);
    std::shared_ptr<Snapshot const> const current = GetSnapshot();
    if (!current || (phaseId && !CanEnter(phaseId, characterGuid, accountId, mapId)))
        return false;

    uint64 const previousPhaseId = GetPlayerPhaseId(characterGuid);
    if (!WriteActivePhase(characterGuid, accountId, phaseId))
    {
        TC_LOG_ERROR("roleplay.phase", "Failed to persist RP phase transition for character {} to phase {}.", characterGuid, phaseId);
        return false;
    }

    std::shared_ptr<Snapshot> candidate;
    try
    {
        if (!BuildActivePhaseSnapshot(candidate, current, characterGuid, phaseId))
            throw std::runtime_error("missing active RP phase snapshot");
    }
    catch (std::exception const& exception)
    {
        TC_LOG_ERROR("roleplay.phase", "Failed to prepare RP phase transition snapshot for character {}: {}.", characterGuid, exception.what());
        if (!WriteActivePhase(characterGuid, accountId, previousPhaseId))
            TC_LOG_FATAL("roleplay.phase", "Failed to roll back RP phase transition for character {} to phase {}.", characterGuid, previousPhaseId);
        return false;
    }

    std::atomic_store(&_snapshot, std::move(candidate));
    return true;
}

bool RoleplayPhaseMgr::TransitionPlayer(Player* player, uint64 targetPhaseId, Optional<uint32> validationMapId)
{
    if (!player || !player->GetSession() || player->GetActivePropertyId())
        return false;

    uint64 const characterGuid = player->GetGUID().GetCounter();
    if (!characterGuid)
        return false;

    uint32 const accountId = player->GetSession()->GetAccountId();
    uint64 previousPhaseId = 0;
    bool staffAccess = false;
    {
        std::lock_guard<std::mutex> lock(_mutationMutex);
        std::shared_ptr<Snapshot const> const current = GetSnapshot();
        uint32 const mapId = validationMapId.value_or(player->GetMapId());
        staffAccess = player->GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES);
        if (!current || (targetPhaseId && !CanEnter(targetPhaseId, characterGuid, accountId, mapId, staffAccess)))
            return false;

        previousPhaseId = GetPlayerPhaseId(characterGuid);
        if (!WriteActivePhase(characterGuid, accountId, targetPhaseId))
        {
            TC_LOG_ERROR("roleplay.phase", "Failed to persist RP phase transition for player {} to phase {}.", player->GetGUID().ToString(), targetPhaseId);
            return false;
        }

        std::shared_ptr<Snapshot> candidate;
        try
        {
            if (!BuildActivePhaseSnapshot(candidate, current, characterGuid, targetPhaseId))
                throw std::runtime_error("missing active RP phase snapshot");
        }
        catch (std::exception const& exception)
        {
            TC_LOG_ERROR("roleplay.phase", "Failed to prepare RP phase transition snapshot for player {}: {}.", player->GetGUID().ToString(), exception.what());
            if (!WriteActivePhase(characterGuid, accountId, previousPhaseId))
                TC_LOG_FATAL("roleplay.phase", "Failed to roll back RP phase transition for player {} to phase {}.", player->GetGUID().ToString(), previousPhaseId);
            return false;
        }

        std::atomic_store(&_snapshot, std::move(candidate));
    }

    // Protocol/visibility side effects run only after the snapshot mutex is released.
    RoleplayPlayerTransitionEffects::Apply(player, previousPhaseId, targetPhaseId, _transitionHandler);
    if (staffAccess && targetPhaseId && GetMemberRole(targetPhaseId, characterGuid, player->GetSession()->GetAccountId()) < RoleplayPhaseRole::Viewer)
        WriteAudit(characterGuid, player->GetSession()->GetAccountId(), "staff_enter", targetPhaseId,
            R"({"source":"transition","bypass":"all_phases"})");
    return true;
}

bool RoleplayPhaseMgr::GotoPhase(Player* player, uint64 phaseId)
{
    if (!player || !player->GetSession() || !phaseId)
        return false;

    RoleplayPhaseInfo phase;
    if (!GetPhaseInfo(phaseId, phase) || !phase.HasSpawn())
        return false;

    uint64 const characterGuid = player->GetGUID().GetCounter();
    uint32 const accountId = player->GetSession()->GetAccountId();
    bool const staffAccess = player->GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES);
    if (!CanEnter(phaseId, characterGuid, accountId, *phase.SpawnMap, staffAccess))
        return false;

    uint64 const previousPhaseId = GetPlayerPhaseId(characterGuid);
    if (!TransitionPlayer(player, phaseId, *phase.SpawnMap))
        return false;

    if (player->TeleportTo(*phase.SpawnMap, *phase.SpawnX, *phase.SpawnY, *phase.SpawnZ, *phase.SpawnO))
    {
        WriteAudit(characterGuid, accountId, "goto_phase", phaseId,
            fmt::format(R"({{"map":{},"spawn":true}})", *phase.SpawnMap));
        return true;
    }

    bool const rolledBack = TransitionPlayer(player, previousPhaseId);
    WriteAudit(characterGuid, accountId, "goto_phase_teleport_failed", phaseId,
        fmt::format(R"({{"rollback":{},"previous_phase":{}}})", rolledBack ? "true" : "false", previousPhaseId));
    return false;
}

bool RoleplayPhaseMgr::RestorePlayerContext(Player* player)
{
    if (!player || !player->GetSession())
        return false;

    uint64 const characterGuid = player->GetGUID().GetCounter();
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_CHARACTER_RP_PHASE_BY_CHARACTER);
    stmt->setUInt64(0, characterGuid);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
    {
        TC_LOG_ERROR("roleplay.phase", "Unable to restore RP phase context for player {}: active context query failed.", player->GetGUID().ToString());
        return false;
    }

    Field* fields = result->Fetch();
    uint64 const persistedPhaseId = fields[1].GetUInt64();
    if (!fields[0].GetUInt64())
        return true;

    if (CanEnter(persistedPhaseId, characterGuid, player->GetSession()->GetAccountId(), player->GetMapId()))
        return TransitionPlayer(player, persistedPhaseId);

    if (!TransitionPlayer(player, 0))
        return false;

    WriteTransitionAudit(characterGuid, player->GetSession()->GetAccountId(), "login_restore_invalid_context"sv,
        persistedPhaseId, R"({"reason":"acl_archive_or_map_scope"})"sv);
    TC_LOG_WARN("roleplay.phase", "Cleared invalid persisted RP phase {} for player {} during login restore.",
        persistedPhaseId, player->GetGUID().ToString());
    return true;
}

bool RoleplayPhaseMgr::SetActive(uint64 characterGuid, uint64 phaseId, uint32 accountId, uint32 mapId)
{
    if (!characterGuid)
        return false;

    if (Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(characterGuid)))
        return TransitionPlayer(player, phaseId);

    return TransitionCharacter(characterGuid, phaseId, accountId, mapId);
}

bool RoleplayPhaseMgr::AddMember(uint64 phaseId, uint64 characterGuid, RoleplayPhaseRole role,
    uint64 actorCharacterGuid, uint32 actorAccountId)
{
    return SetMemberRole(phaseId, characterGuid, role, actorCharacterGuid, actorAccountId, false, false);
}

bool RoleplayPhaseMgr::VerifyPhaseMetadata(uint64 phaseId, RoleplayPhaseInfo const& expected) const
{
    RoleplayPhaseInfo actual;
    return GetPhaseInfo(phaseId, actual)
        && actual.OwnerAccountId == expected.OwnerAccountId
        && actual.IsPublic == expected.IsPublic
        && actual.SpawnMap == expected.SpawnMap
        && actual.SpawnX == expected.SpawnX
        && actual.SpawnY == expected.SpawnY
        && actual.SpawnZ == expected.SpawnZ
        && actual.SpawnO == expected.SpawnO
        && actual.EnterSpawn == expected.EnterSpawn;
}

bool RoleplayPhaseMgr::SetPublic(uint64 phaseId, bool isPublic, uint64 actorCharacterGuid, uint32 actorAccountId,
    bool staffAccess, bool serverStaff)
{
    if (!CanOwnPhase(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    RoleplayPhaseInfo expected;
    if (!GetPhaseInfo(phaseId, expected))
        return false;
    expected.IsPublic = isPublic;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_PUBLIC);
    stmt->setBool(0, isPublic);
    stmt->setUInt64(1, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    if (!Reload() || !VerifyPhaseMetadata(phaseId, expected))
        return false;

    bool const staffMutation = staffAccess || (serverStaff && expected.OwnerAccountId == 0);
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "set_public_staff" : "set_public", phaseId,
        isPublic ? R"({"public":true})" : R"({"public":false})");
    return true;
}

bool RoleplayPhaseMgr::Rename(uint64 phaseId, std::string const& name, uint64 actorCharacterGuid, uint32 actorAccountId,
    bool staffAccess, bool serverStaff)
{
    std::string trimmed = name;
    while (!trimmed.empty() && trimmed.front() == ' ')
        trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && trimmed.back() == ' ')
        trimmed.pop_back();
    if (trimmed.empty() || trimmed.size() > 96
        || !CanOwnPhase(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    RoleplayPhaseInfo expected;
    if (!GetPhaseInfo(phaseId, expected))
        return false;
    expected.Name = trimmed;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_NAME);
    stmt->setString(0, trimmed);
    stmt->setUInt64(1, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    if (!Reload())
        return false;

    RoleplayPhaseInfo actual;
    if (!GetPhaseInfo(phaseId, actual) || actual.Name != trimmed)
        return false;

    bool const staffMutation = staffAccess || (serverStaff && expected.OwnerAccountId == 0);
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "rename_staff" : "rename", phaseId,
        fmt::format(R"({{"name":"{}"}})", EscapeJsonString(trimmed)));
    return true;
}

bool RoleplayPhaseMgr::SetOwner(uint64 phaseId, uint32 newOwnerAccountId, uint64 managerCharacterGuid,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool force, bool staffAccess, bool serverStaff)
{
    // Both chat and SET_OWNER require explicit confirmation in addition to the ownership checks.
    if (!force || !CanOwnPhase(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff)
        || (newOwnerAccountId && !managerCharacterGuid) || (!newOwnerAccountId && !serverStaff))
        return false;

    RoleplayPhaseInfo expected;
    if (!GetPhaseInfo(phaseId, expected))
        return false;
    bool const serverOwnedBefore = expected.OwnerAccountId == 0;
    expected.OwnerAccountId = newOwnerAccountId;

    RoleplayDatabaseTransaction transaction = RoleplayDatabase.BeginTransaction();
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_OWNER);
    stmt->setUInt32(0, newOwnerAccountId);
    stmt->setUInt64(1, phaseId);
    transaction->Append(stmt);

    if (managerCharacterGuid)
    {
        stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_MEMBER);
        stmt->setUInt64(0, phaseId);
        stmt->setUInt64(1, managerCharacterGuid);
        stmt->setString(2, "manager"sv);
        transaction->Append(stmt);
    }
    RoleplayDatabase.DirectCommitTransaction(transaction);

    if (!Reload() || !VerifyPhaseMetadata(phaseId, expected)
        || (managerCharacterGuid && GetMemberRole(phaseId, managerCharacterGuid, 0) < RoleplayPhaseRole::Manager))
        return false;

    bool const staffMutation = staffAccess || (serverStaff && (serverOwnedBefore || !newOwnerAccountId));
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "set_owner_staff" : "set_owner", phaseId,
        fmt::format(R"({{"owner_account":{},"manager_character":{},"force":true}})", newOwnerAccountId, managerCharacterGuid));
    return true;
}

bool RoleplayPhaseMgr::SetMemberRole(uint64 phaseId, uint64 characterGuid, RoleplayPhaseRole role,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    if (!characterGuid || role < RoleplayPhaseRole::Viewer || role > RoleplayPhaseRole::Manager
        || !CanManage(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    // Managers may grant only viewer/editor. Owner (and staff) may grant manager.
    if (role == RoleplayPhaseRole::Manager
        && !staffAccess
        && GetMemberRole(phaseId, actorCharacterGuid, actorAccountId) < RoleplayPhaseRole::Owner)
        return false;

    RoleplayPhaseInfo phase;
    if (!GetPhaseInfo(phaseId, phase))
        return false;
    char const* roleText = role == RoleplayPhaseRole::Viewer ? "viewer"
        : role == RoleplayPhaseRole::Editor ? "editor" : "manager";
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_RP_PHASE_MEMBER);
    stmt->setUInt64(0, phaseId);
    stmt->setUInt64(1, characterGuid);
    stmt->setString(2, std::string_view(roleText));
    RoleplayDatabase.DirectExecute(stmt);
    if (!Reload() || GetMemberRole(phaseId, characterGuid, 0) != role)
        return false;

    bool const staffMutation = staffAccess || (serverStaff && phase.OwnerAccountId == 0);
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "set_member_role_staff" : "set_member_role", phaseId,
        fmt::format(R"({{"character":{},"role":"{}"}})", characterGuid, roleText));
    return true;
}

bool RoleplayPhaseMgr::SetEnterSpawnPoint(uint64 phaseId, uint32 mapId, float x, float y, float z, float o,
    uint64 actorCharacterGuid, uint32 actorAccountId, bool staffAccess, bool serverStaff)
{
    if (!sMapStore.LookupEntry(mapId)
        || !CanManage(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    RoleplayPhaseInfo expected;
    if (!GetPhaseInfo(phaseId, expected) || (expected.MapId && *expected.MapId != mapId))
        return false;
    expected.SpawnMap = mapId;
    expected.SpawnX = x;
    expected.SpawnY = y;
    expected.SpawnZ = z;
    expected.SpawnO = o;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_ENTER_SPAWN);
    stmt->setUInt32(0, mapId);
    stmt->setFloat(1, x);
    stmt->setFloat(2, y);
    stmt->setFloat(3, z);
    stmt->setFloat(4, o);
    stmt->setBool(5, expected.EnterSpawn);
    stmt->setUInt64(6, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    if (!Reload() || !VerifyPhaseMetadata(phaseId, expected))
        return false;

    bool const staffMutation = staffAccess || (serverStaff && expected.OwnerAccountId == 0);
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "set_enter_spawn_staff" : "set_enter_spawn", phaseId,
        fmt::format(R"({{"map":{},"x":{},"y":{},"z":{},"o":{}}})", mapId, x, y, z, o));
    return true;
}

bool RoleplayPhaseMgr::SetEnterSpawnEnabled(uint64 phaseId, bool enabled, uint64 actorCharacterGuid, uint32 actorAccountId,
    bool staffAccess, bool serverStaff)
{
    if (!CanManage(phaseId, actorCharacterGuid, actorAccountId, staffAccess, serverStaff))
        return false;

    RoleplayPhaseInfo expected;
    if (!GetPhaseInfo(phaseId, expected) || (enabled && !expected.HasSpawn()))
        return false;
    expected.EnterSpawn = enabled;

    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_UPD_RP_PHASE_ENTER_SPAWN);
    if (expected.SpawnMap)
        stmt->setUInt32(0, *expected.SpawnMap);
    else
        stmt->setNull(0);
    if (expected.SpawnX) stmt->setFloat(1, *expected.SpawnX); else stmt->setNull(1);
    if (expected.SpawnY) stmt->setFloat(2, *expected.SpawnY); else stmt->setNull(2);
    if (expected.SpawnZ) stmt->setFloat(3, *expected.SpawnZ); else stmt->setNull(3);
    if (expected.SpawnO) stmt->setFloat(4, *expected.SpawnO); else stmt->setNull(4);
    stmt->setBool(5, enabled);
    stmt->setUInt64(6, phaseId);
    RoleplayDatabase.DirectExecute(stmt);
    if (!Reload() || !VerifyPhaseMetadata(phaseId, expected))
        return false;

    bool const staffMutation = staffAccess || (serverStaff && expected.OwnerAccountId == 0);
    WriteAudit(actorCharacterGuid, actorAccountId, staffMutation ? "set_enter_spawn_enabled_staff" : "set_enter_spawn_enabled",
        phaseId, enabled ? R"({"enter_spawn":true})" : R"({"enter_spawn":false})");
    return true;
}

void RoleplayPhaseMgr::WriteAudit(uint64 actorCharacterGuid, uint32 actorAccountId, std::string_view action,
    uint64 phaseId, std::string_view detail) const
{
    WriteTransitionAudit(actorCharacterGuid, actorAccountId, action, phaseId, detail);
}

void RoleplayPhaseMgr::CollectContextReconciliations(std::shared_ptr<Snapshot const> const& previous,
    std::shared_ptr<Snapshot const> const& current, std::vector<ContextReconciliation>& out) const
{
    out.clear();
    if (!current)
        return;

    for (auto const& [characterGuid, invalidPhaseId] : current->InvalidActivePhaseByCharacter)
    {
        ContextReconciliation item;
        item.CharacterGuid = characterGuid;
        item.PreviousPhaseId = invalidPhaseId;
        item.ClearPersisted = true;
        item.AuditAction = "reconcile_invalid_context";
        out.push_back(std::move(item));
    }

    if (!previous)
        return;

    for (auto const& [characterGuid, previousPhaseId] : previous->ActivePhaseByCharacter)
    {
        if (!characterGuid || !IsUsablePhase(*previous, previousPhaseId))
            continue;
        if (current->InvalidActivePhaseByCharacter.contains(characterGuid))
            continue;

        uint64 currentPhaseId = 0;
        auto active = current->ActivePhaseByCharacter.find(characterGuid);
        if (active != current->ActivePhaseByCharacter.end() && IsUsablePhase(*current, active->second))
            currentPhaseId = active->second;

        if (currentPhaseId == previousPhaseId)
            continue;

        ContextReconciliation item;
        item.CharacterGuid = characterGuid;
        item.PreviousPhaseId = previousPhaseId;
        item.CurrentPhaseId = currentPhaseId;
        item.ClearPersisted = currentPhaseId == 0;
        item.AuditAction = currentPhaseId == 0 ? "reconcile_invalid_context" : "reconcile_context_changed";
        out.push_back(std::move(item));
    }
}

void RoleplayPhaseMgr::ApplyContextReconciliations(std::vector<ContextReconciliation> const& reconciliations)
{
    for (ContextReconciliation const& item : reconciliations)
    {
        if (item.ClearPersisted && !WriteActivePhase(item.CharacterGuid, 0, 0))
        {
            TC_LOG_ERROR("roleplay.phase",
                "Failed to clear persisted invalid RP context for character {} (previous phase {}).",
                item.CharacterGuid, item.PreviousPhaseId);
        }

        if (!item.AuditAction.empty())
            WriteTransitionAudit(item.CharacterGuid, 0, item.AuditAction, item.PreviousPhaseId,
                R"({"source":"snapshot_reconcile"})");

        if (Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(item.CharacterGuid));
            player && !player->GetActivePropertyId())
            RoleplayPlayerTransitionEffects::Apply(player, item.PreviousPhaseId, item.CurrentPhaseId, _transitionHandler);
    }
}

bool RoleplayPhaseMgr::VerifyPersistentSpawnMapping(RoleplayPhaseSpawnType type, uint64 spawnId, uint64 expectedPhaseId,
    uint32 expectedMapId) const
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_SPAWN_BY_KEY);
    stmt->setString(0, type == RoleplayPhaseSpawnType::Creature ? "creature"sv : "gameobject"sv);
    stmt->setUInt64(1, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
        return false;

    Field* fields = result->Fetch();
    return fields[0].GetUInt64() == expectedPhaseId && fields[1].GetUInt32() == expectedMapId;
}

bool RoleplayPhaseMgr::VerifyPersistentSpawnCleared(RoleplayPhaseSpawnType type, uint64 spawnId) const
{
    RoleplayDatabasePreparedStatement* stmt =
        RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_SPAWN_COUNT_BY_KEY);
    stmt->setString(0, type == RoleplayPhaseSpawnType::Creature ? "creature"sv : "gameobject"sv);
    stmt->setUInt64(1, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    return result && result->Fetch()[0].GetUInt64() == 0;
}

uint64 RoleplayPhaseMgr::QueryLatestPhaseIdByMeta(std::string const& name, std::string const& description,
    uint32 ownerAccountId, Optional<uint32> mapId) const
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_RP_PHASE_LATEST_BY_META);
    stmt->setString(0, name);
    stmt->setString(1, description);
    stmt->setUInt32(2, ownerAccountId);
    uint32 const mapKey = mapId.value_or(0);
    stmt->setUInt32(3, mapKey);
    stmt->setUInt32(4, mapKey);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
        return 0;

    return result->Fetch()[0].GetUInt64();
}
