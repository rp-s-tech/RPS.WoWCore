/*
 * NobleNext — spatial GameObject soft groups manager.
 */

#include "noble_next_gobgroup_mgr.h"
#include "noble_next_gobgroup_batch.h"

#include "DB2Stores.h"
#include "GameEventMgr.h"
#include "GameObject.h"
#include "GameObjectCollectionMgr.h"
#include "GameObjectData.h"
#include "GridDefines.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCommandPhaseGuard.h"
#include "RoleplayPhaseMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Util.h"
#include "WorldSession.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace RoleplayCore::NobleNext
{
namespace
{
    Position const& SpawnPosition(GameObjectData const& data)
    {
        return data.spawnPoint;
    }
}

GobGroupMgr& GobGroupMgr::Instance()
{
    static GobGroupMgr instance;
    return instance;
}

GobGroupMgr::GroupRecord* GobGroupMgr::FindGroup(ObjectGuid::LowType rootGuid)
{
    auto it = _groups.find(rootGuid);
    return it != _groups.end() ? &it->second : nullptr;
}

GobGroupMgr::GroupRecord const* GobGroupMgr::FindGroup(ObjectGuid::LowType rootGuid) const
{
    auto it = _groups.find(rootGuid);
    return it != _groups.end() ? &it->second : nullptr;
}

void GobGroupMgr::IndexGroup(GroupRecord const& group)
{
    for (ObjectGuid::LowType member : group.Members)
        _memberToRoot[member] = group.RootGuid;
}

void GobGroupMgr::UnindexGroup(GroupRecord const& group)
{
    for (ObjectGuid::LowType member : group.Members)
        _memberToRoot.erase(member);
}

bool GobGroupMgr::IsEventManaged(ObjectGuid::LowType spawnId)
{
    for (auto const& guidList : sGameEventMgr->mGameEventGameobjectGuids)
        for (ObjectGuid::LowType guid : guidList)
            if (guid == spawnId)
                return true;
    return false;
}

bool GobGroupMgr::IsUnsupportedGo(GameObjectData const* data, std::string& reason)
{
    if (!data)
    {
        reason = "spawn missing in ObjectMgr";
        return true;
    }

    GameObjectTemplate const* proto = sObjectMgr->GetGameObjectTemplate(data->id);
    if (!proto)
    {
        reason = Trinity::StringFormat("missing gameobject_template {}", data->id);
        return true;
    }

    if (proto->type == GAMEOBJECT_TYPE_TRANSPORT || proto->type == GAMEOBJECT_TYPE_MAP_OBJ_TRANSPORT)
    {
        reason = "transport / MOTransport not allowed";
        return true;
    }
    if (sObjectMgr->IsTransportMap(data->mapId))
    {
        reason = "spawn is on a transport map";
        return true;
    }

    if (data->poolId)
    {
        reason = Trinity::StringFormat("pooled GO (pool {})", data->poolId);
        return true;
    }

    if (IsEventManaged(data->spawnId))
    {
        reason = "game_event managed GO";
        return true;
    }

    return false;
}

uint64 GobGroupMgr::GetLogicalPhaseId(ObjectGuid::LowType spawnId)
{
    GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
    return sRoleplayPhaseMgr.GetSpawnPhaseId(RoleplayPhaseSpawnType::GameObject, spawnId, data ? data->mapId : 0);
}

uint64 GobGroupMgr::GetViewerPhaseId(Player const* viewer)
{
    return viewer ? RoleplayCommandPhaseGuard::GetViewerPhaseId(viewer) : 0;
}

bool GobGroupMgr::IsVisibleInLogicalContext(Player const* viewer, ObjectGuid::LowType spawnId)
{
    if (!viewer)
        return true;

    return RoleplayCommandPhaseGuard::AllowsViewerSpawnContext(
        RoleplayCommandPhaseGuard::Resolve(viewer, RoleplayPhaseSpawnType::GameObject, spawnId), false);
}

bool GobGroupMgr::ValidateSpawnForGroup(ObjectGuid::LowType spawnId, ObjectGuid::LowType expectedMapRoot,
    bool asRoot, std::string& error) const
{
    if (RpsCollection::Spawn::Bound(spawnId))
    {
        error = Trinity::StringFormat("GO {} связан с декором. Перемещайте его отдельно или верните в декор через .gdecor fromgo {}.", spawnId, spawnId);
        return false;
    }

    if (RpsCollection::GoLock::Busy(spawnId))
    {
        error = Trinity::StringFormat("Объект {} открыт в редакторе участка.", spawnId);
        return false;
    }

    if (_nearWrites.contains(spawnId))
    {
        error = Trinity::StringFormat("GO {} уже участвует в сохранении группы.", spawnId);
        return false;
    }
    GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
    std::string reason;
    if (IsUnsupportedGo(data, reason))
    {
        error = Trinity::StringFormat("GO {} unsupported: {}", spawnId, reason);
        return false;
    }

    if (asRoot)
    {
        if (_memberToRoot.contains(spawnId))
        {
            error = Trinity::StringFormat("GO {} is already a member of group {}", spawnId, _memberToRoot.at(spawnId));
            return false;
        }
        if (_groups.contains(spawnId))
        {
            error = Trinity::StringFormat("GO {} is already a group root", spawnId);
            return false;
        }
    }
    else
    {
        if (_groups.contains(spawnId))
        {
            error = Trinity::StringFormat("GO {} is a group root and cannot be a member", spawnId);
            return false;
        }
        if (_memberToRoot.contains(spawnId))
        {
            error = Trinity::StringFormat("GO {} already belongs to group {}", spawnId, _memberToRoot.at(spawnId));
            return false;
        }

        GameObjectData const* rootData = sObjectMgr->GetGameObjectData(expectedMapRoot);
        if (!rootData || rootData->mapId != data->mapId)
        {
            error = Trinity::StringFormat("GO {} is not on the same map as root {}", spawnId, expectedMapRoot);
            return false;
        }
    }

    return true;
}

bool GobGroupMgr::ValidateGroupIntegrity(GroupRecord const& group, std::string& error) const
{
    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(group.RootGuid);
    std::string reason;
    if (IsUnsupportedGo(rootData, reason))
    {
        error = Trinity::StringFormat("root {}: {}", group.RootGuid, reason);
        return false;
    }

    if (group.Members.size() > GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("root {}: too many members ({})", group.RootGuid, group.Members.size());
        return false;
    }

    for (ObjectGuid::LowType member : group.Members)
    {
        if (member == group.RootGuid)
        {
            error = Trinity::StringFormat("root {}: root listed as member", group.RootGuid);
            return false;
        }

        GameObjectData const* memberData = sObjectMgr->GetGameObjectData(member);
        if (IsUnsupportedGo(memberData, reason))
        {
            error = Trinity::StringFormat("member {}: {}", member, reason);
            return false;
        }

        if (memberData->mapId != rootData->mapId)
        {
            error = Trinity::StringFormat("member {} map {} != root map {}", member, memberData->mapId, rootData->mapId);
            return false;
        }
        if (GetLogicalPhaseId(member) != GetLogicalPhaseId(group.RootGuid))
        {
            error = Trinity::StringFormat("member {} logical RP phase {} != root {} phase {}",
                member, GetLogicalPhaseId(member), group.RootGuid, GetLogicalPhaseId(group.RootGuid));
            return false;
        }

        auto relIt = group.Relatives.find(member);
        if (relIt == group.Relatives.end()
            || !GobGroupTransform::IsFinite(Position(relIt->second.OffsetX, relIt->second.OffsetY, relIt->second.OffsetZ, relIt->second.OffsetO))
            || !GobGroupTransform::IsFinite(relIt->second.RelativeRotation))
        {
            error = Trinity::StringFormat("member {}: invalid relative transform", member);
            return false;
        }
    }

    return true;
}

bool GobGroupMgr::CheckRelativeConsistency(GroupRecord const& group, std::string& error) const
{
    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(group.RootGuid);
    if (!rootData)
    {
        error = "root spawn missing";
        return false;
    }

    Position const rootPos = SpawnPosition(*rootData);
    QuaternionData const rootRot = rootData->rotation;
    for (ObjectGuid::LowType member : group.Members)
    {
        GameObjectData const* memberData = sObjectMgr->GetGameObjectData(member);
        if (!memberData)
        {
            error = Trinity::StringFormat("member {} missing", member);
            return false;
        }

        auto relIt = group.Relatives.find(member);
        if (relIt == group.Relatives.end())
        {
            error = Trinity::StringFormat("member {} has no relative row", member);
            return false;
        }

        Position const expected = GobGroupTransform::ApplyLocalOffsetDouble(rootPos, rootRot, relIt->second);
        Position const actual = SpawnPosition(*memberData);
        if (!GobGroupTransform::PosNearlyEqual(expected, actual))
        {
            error = Trinity::StringFormat("member {} world pose drifts from saved relative transform", member);
            return false;
        }

        QuaternionData const expectedRot = GobGroupTransform::ApplyRelativeRotation(relIt->second.RelativeRotation, rootRot);
        if (!GobGroupTransform::QuatNearlyEqual(expectedRot, memberData->rotation))
        {
            error = Trinity::StringFormat("member {} rotation drifts from saved relative quaternion", member);
            return false;
        }
    }

    return true;
}

void GobGroupMgr::MarkDirty(GroupRecord& group, std::string const& reason)
{
    group.Dirty = true;
    group.DirtyReason = reason;
    group.LastError = reason;
    TC_LOG_ERROR("scripts.noblenext.gobgroup", "Group {} marked dirty: {}", group.RootGuid, reason);
}

void GobGroupMgr::ClearDirty(GroupRecord& group)
{
    group.Dirty = false;
    group.DirtyReason.clear();
}

namespace
{
    // One statement gives a consistent snapshot. The sentinel distinguishes an
    // empty set of groups from a failed read, even on a fresh installation.
    constexpr char GroupSnapshotSql[] =
        "SELECT r.root_guid,r.name,r.created_by,g.guid AS root_spawn,m.member_guid,b.guid AS member_spawn,"
        "m.offset_x,m.offset_y,m.offset_z,m.offset_o,m.rotation0,m.rotation1,m.rotation2,m.rotation3 "
        "FROM (SELECT 1) s LEFT JOIN gameobject_group_root r ON 1=1 "
        "LEFT JOIN gameobject g ON g.guid=r.root_guid "
        "LEFT JOIN gameobject_group m ON m.root_guid=r.root_guid "
        "LEFT JOIN gameobject b ON b.guid=m.member_guid";
}

void GobGroupMgr::LoadAndValidate()
{
    // Startup only. In-game commands always schedule asynchronous reads.
    QueryResult result = WorldDatabase.Query(GroupSnapshotSql);
    std::scoped_lock lock(_mutex);
    std::string error;
    if (!InstallSnapshot(result, true, error))
        TC_LOG_ERROR("scripts.noblenext.gobgroup", "Initial GobGroup load failed: {}", error);
}

bool GobGroupMgr::InstallSnapshot(QueryResult const& result, bool startup, std::string& error)
{
    // Keep the old groups on a failed reload, but do not use that stale cache
    // as proof that a world spawn is independent.
    _snapshotReady = false;
    using namespace GobGroupTransform;
    Version const version = CurrentVersion();
    if (!result)
    {
        error = "Не удалось прочитать группы из БД. Кэш сохранён.";
        return false;
    }

    decltype(_groups) pending;
    decltype(_memberToRoot) members;
    std::unordered_set<ObjectGuid::LowType> invalid;
    do
    {
        Field* f = result->Fetch();
        if (f[0].IsNull())
            continue;

        auto const root = f[0].GetUInt64();
        auto [it, inserted] = pending.try_emplace(root);
        GroupRecord& group = it->second;
        if (inserted)
        {
            group.RootGuid = root;
            group.Name = f[1].GetString();
            group.CreatedBy = f[2].GetUInt32();
        }
        if (f[3].IsNull())
            invalid.insert(root);
        if (f[4].IsNull())
            continue;

        auto const member = f[4].GetUInt64();
        auto [index, unique] = members.emplace(member, root);
        if (!unique || f[5].IsNull())
        {
            invalid.insert(root);
            invalid.insert(index->second);
            continue;
        }
        MemberRelativeTransform rel;
        rel.OffsetX = f[6].GetFloat();
        rel.OffsetY = f[7].GetFloat();
        rel.OffsetZ = f[8].GetFloat();
        rel.OffsetO = f[9].GetFloat();
        QuaternionData const rotation(f[10].GetFloat(), f[11].GetFloat(), f[12].GetFloat(), f[13].GetFloat());
        if (!rotation.isUnit())
        {
            invalid.insert(root);
            continue;
        }
        rel.RelativeRotation = Unitize(rotation);
        group.Members.push_back(member);
        group.Relatives.emplace(member, rel);
    } while (result->NextRow());

    for (auto const& [member, root] : members)
        if (pending.contains(member))
        {
            invalid.insert(root);
            invalid.insert(member);
        }

    for (auto& [root, group] : pending)
    {
        std::sort(group.Members.begin(), group.Members.end());
        std::string reason;
        if (invalid.contains(root) || !ValidateGroupIntegrity(group, reason))
        {
            TC_LOG_ERROR("scripts.noblenext.gobgroup", "Rejected group {}: {}", root,
                reason.empty() ? "missing spawn, invalid quaternion or conflicting membership" : reason);
            invalid.insert(root);
            continue;
        }

        // World DB rows stay legacy even when rigid transforms are enabled.
        // Rebase from the world pose only for matching legacy rows. A drift
        // must remain visible to check/sync instead of being silently captured.
        if (version == Version::Rigid)
        {
            GameObjectData const& base = *sObjectMgr->GetGameObjectData(root);
            for (auto& [id, rel] : group.Relatives)
            {
                GameObjectData const& data = *sObjectMgr->GetGameObjectData(id);
                auto const legacy = ApplyRelativeRotation(rel.RelativeRotation, base.rotation, Version::Legacy);
                if (QuatNearlyEqual(legacy, data.rotation)
                    && PosNearlyEqual(ApplyLocalOffsetDouble(base.spawnPoint, base.rotation, rel), data.spawnPoint))
                    rel.RelativeRotation = ComputeRelativeRotation(data.rotation, base.rotation, version);
                else
                    rel = ConvertRelative(rel, base.rotation, Version::Legacy, version);
            }
        }
        if (!CheckRelativeConsistency(group, reason))
        {
            MarkDirty(group, reason);
            if (!startup)
            {
                error = Trinity::StringFormat("Группа {} расходится с позами объектов. Кэш сохранён.", root);
                return false;
            }
        }
    }

    if (!startup && !invalid.empty())
    {
        error = Trinity::StringFormat("Отклонено групп: {}. Проверьте журнал. Кэш сохранён.", invalid.size());
        return false;
    }
    // A rejected group is not proof that its spawns are free for independent edits.
    _rejectedSpawns = invalid;
    for (auto const& [member, root] : members)
        if (invalid.contains(root))
            _rejectedSpawns.insert(member);
    for (auto root : invalid)
        pending.erase(root);
    std::erase_if(members, [&](auto const& row) { return !pending.contains(row.second); });
    _groups.swap(pending);
    _memberToRoot.swap(members);
    _snapshotReady = true;
    std::erase_if(_activeRootByAccount, [&](auto const& row) { return !_groups.contains(row.second); });
    std::erase_if(_jobs, [&](auto const& job) { return !_groups.contains(job.first); });
    TC_LOG_INFO("scripts.noblenext.gobgroup", "Loaded {} gameobject groups ({} rejected, {} members, transform v{})",
        _groups.size(), invalid.size(), _memberToRoot.size(), uint32(version));
    return true;
}

ObjectGuid::LowType GobGroupMgr::FindRootGuidUnlocked(ObjectGuid::LowType anyGuid) const
{
    if (!anyGuid)
        return 0;
    if (_groups.contains(anyGuid))
        return anyGuid;
    auto it = _memberToRoot.find(anyGuid);
    return it != _memberToRoot.end() ? it->second : 0;
}

bool GobGroupMgr::TryResolveGroupUnlocked(ObjectGuid::LowType anyGuid, ResolvedGroup& out) const
{
    out = ResolvedGroup{};
    out.InputGuid = anyGuid;
    if (!anyGuid)
        return false;

    if (_groups.contains(anyGuid))
    {
        out.RootGuid = anyGuid;
        out.IsRoot = true;
        return true;
    }

    auto it = _memberToRoot.find(anyGuid);
    if (it == _memberToRoot.end() || !_groups.contains(it->second))
        return false;

    out.RootGuid = it->second;
    out.IsRoot = false;
    return true;
}

bool GobGroupMgr::RequireGroupUnlocked(ObjectGuid::LowType anyGuid, ResolvedGroup& out, std::string& error,
    GroupAccess access) const
{
    if (!TryResolveGroupUnlocked(anyGuid, out))
    {
        error = Trinity::StringFormat("GO {} is not part of any group", anyGuid);
        return false;
    }
    if (access == GroupAccess::Inspect)
        return true;

    // A linked group can change its pose as a unit. Membership and blueprint
    // capture remain locked, including groups with only a partial binding.
    auto const& members = _groups.at(out.RootGuid).Members;
    bool const bound = RpsCollection::Spawn::Bound(out.RootGuid);
    if ((bound && access == GroupAccess::Composition)
        || std::any_of(members.begin(), members.end(), [bound](uint64 id) { return RpsCollection::Spawn::Bound(id) != bound; }))
    {
        error = "В группе есть GO из коллекции декора. Перед изменением состава верните всю группу в декор.";
        return false;
    }
    if (_collectionWrites.contains(out.RootGuid) || RpsCollection::GoLock::Busy(out.RootGuid)
        || std::any_of(members.begin(), members.end(), RpsCollection::GoLock::Busy))
    {
        error = "Дождитесь завершения правки или обмена объектов группы.";
        return false;
    }
    return true;
}

ObjectGuid::LowType GobGroupMgr::FindRootGuid(ObjectGuid::LowType anyGuid) const
{
    std::scoped_lock lock(_mutex);
    return FindRootGuidUnlocked(anyGuid);
}

bool GobGroupMgr::IsRoot(ObjectGuid::LowType guid) const
{
    std::scoped_lock lock(_mutex);
    return _groups.contains(guid);
}

bool GobGroupMgr::IsMember(ObjectGuid::LowType guid) const
{
    std::scoped_lock lock(_mutex);
    return _memberToRoot.contains(guid);
}

bool GobGroupMgr::IsStandalone(ObjectGuid::LowType spawnId) const
{
    std::scoped_lock lock(_mutex);
    return IsGroupedUnlocked(spawnId) == false;
}

Optional<bool> GobGroupMgr::TryIsGrouped(ObjectGuid::LowType spawnId) const
{
    std::unique_lock lock(_mutex, std::try_to_lock);
    if (!lock)
        return {};
    return IsGroupedUnlocked(spawnId);
}

Optional<bool> GobGroupMgr::IsGroupedUnlocked(ObjectGuid::LowType spawnId) const
{
    // A dissolve publishes its cache change before the metadata commit returns.
    if (!spawnId || !_snapshotReady || _maintenancePending || _pendingDetach.contains(spawnId)
        || _nearWrites.contains(spawnId) || _rejectedSpawns.contains(spawnId))
        return {};
    return FindRootGuidUnlocked(spawnId) != 0;
}

bool GobGroupMgr::IsBusyUnlocked(ObjectGuid::LowType rootGuid) const
{
    if (_maintenancePending || _nearWrites.contains(rootGuid) || _collectionWrites.contains(rootGuid))
        return true;
    auto it = _jobs.find(rootGuid);
    if (it == _jobs.end() || !it->second)
        return false;
    JobPhase const phase = it->second->Phase;
    return phase == JobPhase::Queued || phase == JobPhase::Calculated
        || phase == JobPhase::DbPending || phase == JobPhase::RuntimePending;
}

bool GobGroupMgr::HasBusyJobsUnlocked() const
{
    return !_collectionWrites.empty() || std::any_of(_jobs.begin(), _jobs.end(), [this](auto const& entry)
    {
        return IsBusyUnlocked(entry.first);
    });
}

bool GobGroupMgr::IsBusy(ObjectGuid::LowType anyGuid) const
{
    std::scoped_lock lock(_mutex);
    if (_nearWrites.contains(anyGuid) || RpsCollection::GoLock::Busy(anyGuid))
        return true;
    ObjectGuid::LowType const rootGuid = FindRootGuidUnlocked(anyGuid);
    return rootGuid && IsBusyUnlocked(rootGuid);
}

bool GobGroupMgr::TryGetGroupSpawnIds(ObjectGuid::LowType anyGuid, std::vector<uint64>& outSpawnIds) const
{
    outSpawnIds.clear();
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!TryResolveGroupUnlocked(anyGuid, resolved))
        return false;

    GroupRecord const* group = FindGroup(resolved.RootGuid);
    if (!group)
        return false;

    outSpawnIds.reserve(group->Members.size() + 1);
    outSpawnIds.push_back(group->RootGuid);
    for (ObjectGuid::LowType member : group->Members)
        outSpawnIds.push_back(member);
    return true;
}

bool GobGroupMgr::TryGetRelativeSnapshot(ObjectGuid::LowType anyGuid, GobGroupRelativeSnapshot& out, std::string& error) const
{
    out = {};
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(anyGuid, resolved, error))
        return false;

    GroupRecord const* group = FindGroup(resolved.RootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", resolved.RootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(group->RootGuid);
    if (!rootData)
    {
        error = Trinity::StringFormat("Root spawn {} missing GameObjectData", group->RootGuid);
        return false;
    }

    out.RootGuid = group->RootGuid;
    out.Name = group->Name;
    out.Members.reserve(group->Members.size() + 1);

    GobGroupRelativeMember rootMember;
    rootMember.SpawnId = group->RootGuid;
    rootMember.Entry = rootData->id;
    rootMember.Relative.RelativeRotation = QuaternionData(0.f, 0.f, 0.f, 1.f);
    out.Members.push_back(rootMember);

    for (ObjectGuid::LowType memberGuid : group->Members)
    {
        GameObjectData const* memberData = sObjectMgr->GetGameObjectData(memberGuid);
        if (!memberData)
        {
            error = Trinity::StringFormat("Member spawn {} missing GameObjectData", memberGuid);
            return false;
        }
        auto relIt = group->Relatives.find(memberGuid);
        if (relIt == group->Relatives.end())
        {
            error = Trinity::StringFormat("Member {} missing relative transform", memberGuid);
            return false;
        }

        GobGroupRelativeMember row;
        row.SpawnId = memberGuid;
        row.Entry = memberData->id;
        row.Relative = relIt->second;
        out.Members.push_back(row);
    }
    return true;
}

void GobGroupMgr::SetActiveRoot(uint32 accountId, ObjectGuid::LowType anyGuid)
{
    std::scoped_lock lock(_mutex);
    if (!anyGuid)
    {
        _activeRootByAccount.erase(accountId);
        return;
    }

    ObjectGuid::LowType const rootGuid = FindRootGuidUnlocked(anyGuid);
    if (!rootGuid || !_groups.contains(rootGuid))
        _activeRootByAccount.erase(accountId);
    else
        _activeRootByAccount[accountId] = rootGuid;
}

ObjectGuid::LowType GobGroupMgr::GetActiveRoot(uint32 accountId) const
{
    std::scoped_lock lock(_mutex);
    auto it = _activeRootByAccount.find(accountId);
    if (it == _activeRootByAccount.end())
        return 0;
    return _groups.contains(it->second) ? it->second : 0;
}

bool GobGroupMgr::ComputeRelativeForMember(ObjectGuid::LowType rootGuid, ObjectGuid::LowType memberGuid,
    MemberRelativeTransform& out, std::string& error) const
{
    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    GameObjectData const* memberData = sObjectMgr->GetGameObjectData(memberGuid);
    if (!rootData || !memberData)
    {
        error = "Root or member spawn data missing";
        return false;
    }

    out = GobGroupTransform::ComputeRelative(SpawnPosition(*rootData), rootData->rotation,
        SpawnPosition(*memberData), memberData->rotation);
    if (!GobGroupTransform::IsFinite(Position(out.OffsetX, out.OffsetY, out.OffsetZ, out.OffsetO))
        || !GobGroupTransform::IsFinite(out.RelativeRotation))
    {
        error = "Computed relative transform is not finite";
        return false;
    }
    return true;
}

bool GobGroupMgr::PersistRelativeRows(ObjectGuid::LowType rootGuid,
    std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> const& rows, std::string& error)
{
    if (rows.empty())
        return true;

    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    using namespace GobGroupTransform;
    if (CurrentVersion() == Version::Rigid)
    {
        GameObjectData const* root = sObjectMgr->GetGameObjectData(rootGuid);
        if (!root)
        {
            error = "Root spawn missing";
            return false;
        }
        auto legacy = rows;
        for (auto& row : legacy)
            row.second = ConvertRelative(row.second, root->rotation, Version::Rigid, Version::Legacy);
        AppendRelativeUpsertChunks(trans, rootGuid, legacy);
    }
    else
        AppendRelativeUpsertChunks(trans, rootGuid, rows);
    CommitMetadata(trans);
    return true;
}

bool GobGroupMgr::PersistSingleRelative(ObjectGuid::LowType rootGuid, ObjectGuid::LowType memberGuid,
    MemberRelativeTransform const& rel, std::string& error)
{
    std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> rows{ { memberGuid, rel } };
    return PersistRelativeRows(rootGuid, rows, error);
}

bool GobGroupMgr::Create(Player* player, ObjectGuid::LowType rootGuid, std::string const& name, std::string& error)
{
    if (!player)
    {
        error = "Player required";
        return false;
    }

    std::scoped_lock lock(_mutex);
    if (_maintenancePending)
    {
        error = "Дождитесь завершения обслуживания групп.";
        return false;
    }
    if (!ValidateSpawnForGroup(rootGuid, rootGuid, true, error))
        return false;

    std::string groupName = name;
    utf8truncate(groupName, 100);

    std::string escaped = groupName;
    WorldDatabase.EscapeString(escaped);

    auto tx = WorldDatabase.BeginTransaction();
    tx->PAppend(
        "INSERT INTO gameobject_group_root (root_guid, name, created_by) VALUES ({}, '{}', {})",
        rootGuid, escaped, player->GetSession()->GetAccountId());
    CommitMetadata(tx);

    GroupRecord group;
    group.RootGuid = rootGuid;
    group.Name = groupName;
    group.CreatedBy = player->GetSession()->GetAccountId();
    _groups.emplace(rootGuid, std::move(group));
    _activeRootByAccount[player->GetSession()->GetAccountId()] = rootGuid;
    return true;
}

bool GobGroupMgr::PublishSpawnedGroup(uint32 accountId, ObjectGuid::LowType rootGuid, std::string const& name,
    std::vector<ObjectGuid::LowType> const& membersOrdered,
    std::unordered_map<ObjectGuid::LowType, MemberRelativeTransform> const& relatives,
    std::string& error)
{
    if (!rootGuid || membersOrdered.empty() || membersOrdered.front() != rootGuid)
    {
        error = "PublishSpawnedGroup requires membersOrdered with root first";
        return false;
    }
    std::scoped_lock lock(_mutex);
    return PublishGroupUnlocked(accountId, name, membersOrdered, relatives, false, error);
}

bool GobGroupMgr::ReserveCollectionGroup(std::vector<uint64> const& ids, bool exporting, std::string& error,
    std::string* name)
{
    std::scoped_lock lock(_mutex);
    if (ids.size() < 2 || ids.size() > 1 + GOBGROUP_MAX_MEMBERS || !ids.front())
    {
        error = "Выберите корень и всю группу до 128 участников помимо корня.";
        return false;
    }

    uint64 const root = ids.front();
    if (!_snapshotReady || IsBusyUnlocked(root) || (!exporting && !_metadataWrites.Empty()))
    {
        error = "Дождитесь загрузки и сохранения групп, затем повторите обмен.";
        return false;
    }
    GroupRecord const* group = FindGroup(root);
    if (!exporting && (!group || group->Dirty || group->Members.size() + 1 != ids.size()))
    {
        error = "Состав группы изменился или позиции расходятся. Выполните .gobject group check.";
        return false;
    }

    bool const linked = RpsCollection::Spawn::Bound(root);
    std::unordered_set<uint64> unique;
    for (uint64 id : ids)
    {
        if (!id || !unique.insert(id).second || !RpsCollection::GoLock::Busy(id)
            || _pendingDetach.contains(id) || _nearWrites.contains(id) || _rejectedSpawns.contains(id)
            || FindRootGuidUnlocked(id) != (exporting ? 0 : root)
            || RpsCollection::Spawn::Bound(id) != (!exporting && linked)
            || (exporting && sObjectMgr->GetGameObjectData(id)))
        {
            error = Trinity::StringFormat("GO {} не соответствует составу группы или ещё сохраняется.", id);
            return false;
        }
    }
    if (!exporting)
    {
        if (!ValidateGroupIntegrity(*group, error) || !CheckRelativeConsistency(*group, error))
            return false;
        if (name)
            *name = group->Name;
    }
    _collectionWrites.emplace(root, CollectionWrite{ ids, exporting });
    return true;
}

void GobGroupMgr::ReleaseCollectionGroup(std::vector<uint64> const& ids)
{
    std::scoped_lock lock(_mutex);
    auto it = ids.empty() ? _collectionWrites.end() : _collectionWrites.find(ids.front());
    if (it != _collectionWrites.end() && it->second.Ids == ids)
        _collectionWrites.erase(it);
}

bool GobGroupMgr::PublishCollectionGroup(uint32 accountId, std::string const& name, std::vector<uint64> const& ids,
    std::unordered_map<uint64, MemberRelativeTransform> const& relatives, std::string& error)
{
    std::scoped_lock lock(_mutex);
    auto it = ids.empty() ? _collectionWrites.end() : _collectionWrites.find(ids.front());
    if (it == _collectionWrites.end() || !it->second.Exporting || it->second.Ids != ids)
    {
        error = "Состав группы при публикации отличается от зарезервированного.";
        return false;
    }

    if (PublishGroupUnlocked(accountId, name, ids, relatives, true, error))
        return true;
    // The transaction has already committed. Do not expose a failed publication
    // as loose spawns before a verified reload reconciles their membership.
    _rejectedSpawns.insert(ids.begin(), ids.end());
    return false;
}

void GobGroupMgr::WithdrawCollectionGroup(std::vector<uint64> const& ids)
{
    std::scoped_lock lock(_mutex);
    auto it = ids.empty() ? _collectionWrites.end() : _collectionWrites.find(ids.front());
    if (it == _collectionWrites.end() || it->second.Exporting || it->second.Ids != ids)
    {
        TC_LOG_ERROR("scripts.noblenext.gobgroup", "Cannot withdraw converted group without its reservation");
        return;
    }
    uint64 const root = ids.front();
    if (auto* group = FindGroup(root))
    {
        UnindexGroup(*group);
        _jobs.erase(root);
        _groups.erase(root);
        std::erase_if(_activeRootByAccount, [root](auto const& entry) { return entry.second == root; });
        std::erase_if(_nearPreviews, [root](auto const& entry) { return entry.second.Scan.RootGuid == root; });
    }
}

bool GobGroupMgr::PublishGroupUnlocked(uint32 accountId, std::string const& name,
    std::vector<uint64> const& membersOrdered, std::unordered_map<uint64, MemberRelativeTransform> const& relatives,
    bool collection, std::string& error)
{
    if (!accountId)
    {
        error = "Account required";
        return false;
    }
    if (membersOrdered.size() > 1 + GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Group exceeds max members ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    uint64 const rootGuid = membersOrdered.front();
    if (_groups.find(rootGuid) != _groups.end())
    {
        error = Trinity::StringFormat("Group root {} already published", rootGuid);
        return false;
    }
    for (ObjectGuid::LowType guid : membersOrdered)
    {
        if (RpsCollection::Spawn::Bound(guid) != collection || RpsCollection::GoLock::Busy(guid) != collection)
        {
            error = Trinity::StringFormat("GO {} не соответствует операции публикации группы.", guid);
            return false;
        }
        if (_memberToRoot.find(guid) != _memberToRoot.end() || _groups.find(guid) != _groups.end())
        {
            error = Trinity::StringFormat("Spawn {} already belongs to a published group", guid);
            return false;
        }
        if (!sObjectMgr->GetGameObjectData(guid))
        {
            error = Trinity::StringFormat("Spawn {} missing GameObjectData", guid);
            return false;
        }
    }

    std::string groupName = name;
    utf8truncate(groupName, 100);

    GroupRecord group;
    group.RootGuid = rootGuid;
    group.Name = groupName;
    group.CreatedBy = accountId;
    group.Members.reserve(membersOrdered.size() > 1 ? membersOrdered.size() - 1 : 0);
    for (size_t i = 1; i < membersOrdered.size(); ++i)
    {
        ObjectGuid::LowType const memberGuid = membersOrdered[i];
        auto relIt = relatives.find(memberGuid);
        if (relIt == relatives.end())
        {
            error = Trinity::StringFormat("Missing relative transform for member {}", memberGuid);
            return false;
        }
        group.Members.push_back(memberGuid);
        group.Relatives[memberGuid] = relIt->second;
    }
    std::sort(group.Members.begin(), group.Members.end());

    if (collection && (!ValidateGroupIntegrity(group, error) || !CheckRelativeConsistency(group, error)))
        return false;
    _groups.emplace(rootGuid, std::move(group));
    IndexGroup(_groups[rootGuid]);
    _activeRootByAccount[accountId] = rootGuid;
    return true;
}

bool GobGroupMgr::AddMember(ObjectGuid::LowType groupGuid, ObjectGuid::LowType memberGuid, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (IsBusyUnlocked(rootGuid))
    {
        error = "Group is busy with a transform job";
        return false;
    }

    if (group->Members.size() >= GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Group {} already has max {} members", rootGuid, GOBGROUP_MAX_MEMBERS);
        return false;
    }

    if (!ValidateSpawnForGroup(memberGuid, rootGuid, false, error))
        return false;

    MemberRelativeTransform rel;
    if (!ComputeRelativeForMember(rootGuid, memberGuid, rel, error))
        return false;

    uint64 const rootPhaseId = GetLogicalPhaseId(rootGuid);
    uint64 const memberPhaseId = GetLogicalPhaseId(memberGuid);
    if (memberPhaseId && memberPhaseId != rootPhaseId)
    {
        error = Trinity::StringFormat("GO {} is assigned to logical RP phase {}; root {} uses phase {}",
            memberGuid, memberPhaseId, rootGuid, rootPhaseId);
        return false;
    }

    if (!PersistSingleRelative(rootGuid, memberGuid, rel, error))
        return false;

    if (rootPhaseId && !sRoleplayPhaseMgr.AssignPersistentSpawn(RoleplayPhaseSpawnType::GameObject, memberGuid,
        sObjectMgr->GetGameObjectData(memberGuid)->mapId, rootPhaseId))
    {
        auto rollback = WorldDatabase.BeginTransaction();
        rollback->PAppend("DELETE FROM gameobject_group WHERE member_guid = {} AND root_guid = {}", memberGuid, rootGuid);
        CommitMetadata(rollback, { memberGuid });
        error = Trinity::StringFormat("Could not assign GO {} to root {} logical RP phase {}", memberGuid, rootGuid, rootPhaseId);
        return false;
    }

    group->Members.push_back(memberGuid);
    std::sort(group->Members.begin(), group->Members.end());
    group->Relatives[memberGuid] = rel;
    _memberToRoot[memberGuid] = rootGuid;
    return true;
}

bool GobGroupMgr::RemoveMember(ObjectGuid::LowType groupGuid, ObjectGuid::LowType memberGuid, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (IsBusyUnlocked(rootGuid))
    {
        error = "Group is busy with a transform job";
        return false;
    }

    if (memberGuid == rootGuid)
    {
        error = Trinity::StringFormat("GO {} is the group root; use dissolve to remove the group", memberGuid);
        return false;
    }

    auto it = std::find(group->Members.begin(), group->Members.end(), memberGuid);
    if (it == group->Members.end())
    {
        error = Trinity::StringFormat("GO {} is not a member of group {}", memberGuid, rootGuid);
        return false;
    }

    auto tx = WorldDatabase.BeginTransaction();
    tx->PAppend("DELETE FROM gameobject_group WHERE member_guid = {}", memberGuid);
    CommitMetadata(tx, { memberGuid });
    group->Members.erase(it);
    group->Relatives.erase(memberGuid);
    _memberToRoot.erase(memberGuid);
    return true;
}

bool GobGroupMgr::Dissolve(ObjectGuid::LowType groupGuid, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (IsBusyUnlocked(rootGuid))
    {
        error = "Group is busy with a transform job";
        return false;
    }

    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->PAppend("DELETE FROM gameobject_group WHERE root_guid = {}", rootGuid);
    trans->PAppend("DELETE FROM gameobject_group_root WHERE root_guid = {}", rootGuid);
    auto detached = group->Members;
    detached.push_back(rootGuid);
    CommitMetadata(trans, std::move(detached));

    UnindexGroup(*group);
    _jobs.erase(rootGuid);
    _groups.erase(rootGuid);

    for (auto it = _activeRootByAccount.begin(); it != _activeRootByAccount.end();)
    {
        if (it->second == rootGuid)
            it = _activeRootByAccount.erase(it);
        else
            ++it;
    }
    return true;
}

bool GobGroupMgr::DeleteFull(ObjectGuid::LowType groupGuid, bool fullForce, std::string& report)
{
    if (!fullForce)
    {
        report = "Full group deletion requires the exact full-force confirmation";
        return false;
    }

    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, report))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        report = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (IsBusyUnlocked(rootGuid))
    {
        report = "Group is busy with a transform job";
        return false;
    }

    // Delete members first and the root last. DeleteFromDB also despawns every
    // live instance and removes respawn/spawn-group/event/linked-respawn data.
    std::vector<ObjectGuid::LowType> spawnIds = group->Members;
    spawnIds.push_back(rootGuid);

    // RPS: a protected member or root must stop the entire deletion.
    for (ObjectGuid::LowType spawnId : spawnIds)
    {
        if (sGameObjectCollectionMgr.IsProtectedSpawn(spawnId))
        {
            report = Trinity::StringFormat("Удаление группы отменено. Объект {} нельзя удалить до сверки склада коллекции.", spawnId);
            return false;
        }
    }

    uint32 deleted = 0;
    std::vector<ObjectGuid::LowType> alreadyMissing;
    for (ObjectGuid::LowType spawnId : spawnIds)
    {
        if (GameObject::DeleteFromDB(spawnId))
            ++deleted;
        else
            alreadyMissing.push_back(spawnId);
    }

    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->PAppend("DELETE FROM gameobject_group WHERE root_guid = {}", rootGuid);
    trans->PAppend("DELETE FROM gameobject_group_root WHERE root_guid = {}", rootGuid);
    CommitMetadata(trans);

    UnindexGroup(*group);
    _jobs.erase(rootGuid);
    _groups.erase(rootGuid);

    for (auto it = _activeRootByAccount.begin(); it != _activeRootByAccount.end();)
    {
        if (it->second == rootGuid)
            it = _activeRootByAccount.erase(it);
        else
            ++it;
    }

    std::ostringstream oss;
    oss << "Group root " << rootGuid << " deleted full-force: "
        << deleted << '/' << spawnIds.size() << " GO removed from world and database";
    if (!alreadyMissing.empty())
    {
        oss << "; already missing:";
        for (ObjectGuid::LowType spawnId : alreadyMissing)
            oss << ' ' << spawnId;
    }
    report = oss.str();
    TC_LOG_INFO("scripts.noblenext.gobgroup", "{}", report);
    return true;
}

bool GobGroupMgr::MaintenancePending() const
{
    std::scoped_lock lock(_mutex);
    return _maintenancePending;
}

void GobGroupMgr::CommitMetadata(WorldDatabaseTransaction const& tx, std::vector<ObjectGuid::LowType> detached)
{
    tx->RequireSession();
    _pendingDetach.insert(detached.begin(), detached.end());
    _metadataWrites.AddCallback(WorldDatabase.AsyncCommitTransaction(tx)).AfterComplete(
        [this, detached = std::move(detached)](bool success)
    {
        // Update processes callbacks under _mutex. A failed detach is unresolved
        // until a verified snapshot replaces the group cache.
        for (auto spawnId : detached)
        {
            _pendingDetach.extract(spawnId);
            if (!success)
                _rejectedSpawns.insert(spawnId);
        }
        if (!success)
            TC_LOG_ERROR("scripts.noblenext.gobgroup", "Group metadata commit failed. Check world DB before reloading.");
    });
}

void GobGroupMgr::QueueReload(Maintenance action, MaintenanceReply reply)
{
    _maintenanceReads.AddCallback(WorldDatabase.AsyncQuery(GroupSnapshotSql).WithCallback(
        [this, action, reply = std::move(reply)](QueryResult result)
    {
        std::string report;
        if (!_metadataWrites.Empty())
            report = "Пока загружались группы, состав изменился. Повторите .gobject group reload.";
        else
            InstallSnapshot(result, false, report);
        _maintenancePending = false;
        if (!report.empty() && action == Maintenance::Cleanup)
            report = "Очистка записана. " + report;
        reply(report, 0, 0);
    }));
}

bool GobGroupMgr::Maintain(Player const& actor, Maintenance action, MaintenanceReply reply, std::string& error)
{
    std::scoped_lock lock(_mutex);
    if (_maintenancePending || HasBusyJobsUnlocked() || !_metadataWrites.Empty())
    {
        error = "Дождитесь завершения работы с группами.";
        return false;
    }

    auto const now = std::chrono::steady_clock::now();
    std::erase_if(_cleanupPreviews, [now](auto const& entry) { return entry.second.Expires <= now; });
    ObjectGuid const guid = actor.GetGUID();
    uint32 const account = actor.GetSession()->GetAccountId();
    uint32 const login = actor.GetInGameTime();
    if (action == Maintenance::Reload)
        QueueReload(action, std::move(reply));
    else if (action == Maintenance::Preview)
    {
        _cleanupPreviews.erase(guid);
        // One sentinel row on an empty scan, NULL member identifies a root.
        _maintenanceReads.AddCallback(WorldDatabase.AsyncQuery(
            "SELECT missing.root_guid,missing.member_guid FROM (SELECT 1) s LEFT JOIN ("
            "SELECT r.root_guid,CAST(NULL AS UNSIGNED) AS member_guid FROM gameobject_group_root r "
            "LEFT JOIN gameobject g ON g.guid=r.root_guid WHERE g.guid IS NULL UNION ALL "
            "SELECT m.root_guid,m.member_guid FROM gameobject_group m LEFT JOIN gameobject g ON g.guid=m.root_guid "
            "LEFT JOIN gameobject b ON b.guid=m.member_guid WHERE g.guid IS NULL OR b.guid IS NULL"
            ") missing ON 1=1")
            .WithCallback([this, guid, login, account, reply = std::move(reply)](QueryResult result)
        {
            _maintenancePending = false;
            if (!result)
                return reply("Не удалось проверить связи групп.", 0, 0);
            Player const* current = ObjectAccessor::FindConnectedPlayer(guid);
            if (!current || !current->GetSession() || current->GetSession()->GetAccountId() != account
                || current->GetInGameTime() != login)
                return;

            CleanupPreview preview{ account, login, std::chrono::steady_clock::now() + std::chrono::seconds(60), {}, {} };
            do
            {
                Field* row = result->Fetch();
                if (row[0].IsNull())
                    continue;
                if (row[1].IsNull())
                    preview.Roots.push_back(row[0].GetUInt64());
                else
                    preview.Links.emplace_back(row[0].GetUInt64(), row[1].GetUInt64());
            } while (result->NextRow());

            auto const roots = preview.Roots.size();
            auto const members = preview.Links.size();
            if (roots || members)
                _cleanupPreviews.emplace(guid, std::move(preview));
            reply({}, roots, members);
        }));
    }
    else
    {
        // Consume once, including on an uncertain commit. Never widen a
        // confirmation to new orphans or a member reassigned to another root.
        auto snapshot = _cleanupPreviews.extract(guid);
        if (!snapshot || snapshot.mapped().AccountId != account || snapshot.mapped().Login != login)
        {
            error = "Сначала проверьте связи через .gobject group cleanup. Подтверждение действует 60 секунд.";
            return false;
        }
        auto const& roots = snapshot.mapped().Roots;
        auto const& links = snapshot.mapped().Links;
        auto tx = WorldDatabase.BeginTransaction();
        tx->RequireSession();
        for (size_t offset = 0; offset < links.size(); offset += GOBGROUP_SQL_CHUNK_SIZE)
        {
            std::string pairs;
            size_t const end = std::min(offset + GOBGROUP_SQL_CHUNK_SIZE, links.size());
            for (size_t i = offset; i < end; ++i)
            {
                if (i != offset)
                    pairs += ',';
                pairs += Trinity::StringFormat("({},{})", links[i].first, links[i].second);
            }
            tx->PAppend("DELETE m FROM gameobject_group m LEFT JOIN gameobject g ON g.guid=m.root_guid "
                "LEFT JOIN gameobject b ON b.guid=m.member_guid WHERE (m.root_guid,m.member_guid) IN ({}) "
                "AND (g.guid IS NULL OR b.guid IS NULL)", pairs);
        }
        // Keep a root if it acquired a link outside the confirmed snapshot.
        for (size_t offset = 0; offset < roots.size(); offset += GOBGROUP_SQL_CHUNK_SIZE)
        {
            std::string ids;
            size_t const end = std::min(offset + GOBGROUP_SQL_CHUNK_SIZE, roots.size());
            for (size_t i = offset; i < end; ++i)
            {
                if (i != offset)
                    ids += ',';
                ids += std::to_string(roots[i]);
            }
            tx->PAppend("DELETE r FROM gameobject_group_root r LEFT JOIN gameobject g ON g.guid=r.root_guid "
                "LEFT JOIN gameobject_group m ON m.root_guid=r.root_guid "
                "WHERE r.root_guid IN ({}) AND g.guid IS NULL AND m.member_guid IS NULL", ids);
        }
        _metadataWrites.AddCallback(WorldDatabase.AsyncCommitTransaction(tx)).AfterComplete(
            [this, reply = std::move(reply)](bool success)
        {
            if (success)
                return QueueReload(Maintenance::Cleanup, std::move(reply));
            _maintenancePending = false;
            reply("Очистка не подтверждена. Проверьте связи через .gobject group cleanup.", 0, 0);
        });
    }
    _maintenancePending = true;
    return true;
}

std::string GobGroupMgr::BuildInfo(Player const* viewer, ObjectGuid::LowType objectGuid) const
{
    std::scoped_lock lock(_mutex);

    GameObjectData const* objectData = sObjectMgr->GetGameObjectData(objectGuid);
    if (!objectData)
        return Trinity::StringFormat("GO {} not found in ObjectMgr", objectGuid);
    if (!IsVisibleInLogicalContext(viewer, objectGuid))
        return Trinity::StringFormat("GO {} is in another logical RP phase", objectGuid);

    GameObjectTemplate const* objectTemplate = sObjectMgr->GetGameObjectTemplate(objectData->id);
    std::ostringstream oss;
    oss << "Object guid=" << objectGuid
        << " entry=" << objectData->id
        << " name='" << (objectTemplate ? objectTemplate->name : "<missing template>") << "'"
        << " map=" << objectData->mapId
        << " " << RoleplayCommandPhaseGuard::FormatSpawnTag(RoleplayPhaseSpawnType::GameObject, objectGuid, objectData->mapId)
        << " pos=(" << objectData->spawnPoint.GetPositionX() << ','
        << objectData->spawnPoint.GetPositionY() << ','
        << objectData->spawnPoint.GetPositionZ() << ','
        << objectData->spawnPoint.GetOrientation() << ')';

    ResolvedGroup resolved;
    if (!TryResolveGroupUnlocked(objectGuid, resolved))
    {
        oss << "\nGroup: none (this GO is neither root nor member).";
        return oss.str();
    }

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord const* group = FindGroup(rootGuid);
    if (!group)
    {
        oss << "\nGroup: cache miss for canonical root " << rootGuid;
        return oss.str();
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    oss << "\nMembership: " << (resolved.IsRoot ? "root" : "member")
        << "; canonical root=" << rootGuid
        << "\nGroup root " << rootGuid
        << " name='" << group->Name << "'"
        << " members=" << group->Members.size() << " (дочерние)"
        << " total=" << (group->Members.size() + 1) << " (с корнем)"
        << " map=" << (rootData ? rootData->mapId : 0)
        << " dirty=" << (group->Dirty ? "yes" : "no")
        << " busy=" << (IsBusyUnlocked(rootGuid) ? "yes" : "no");
    if (group->Dirty && !group->DirtyReason.empty())
        oss << " (" << group->DirtyReason << ')';
    if (rootData)
    {
        GameObjectTemplate const* rootTemplate = sObjectMgr->GetGameObjectTemplate(rootData->id);
        oss << "\n  root guid=" << rootGuid
            << " entry=" << rootData->id
            << " name='" << (rootTemplate ? rootTemplate->name : "<missing template>") << "'"
            << " " << RoleplayCommandPhaseGuard::FormatSpawnTag(RoleplayPhaseSpawnType::GameObject, rootGuid, rootData->mapId)
            << " pos=(" << rootData->spawnPoint.GetPositionX() << ','
            << rootData->spawnPoint.GetPositionY() << ','
            << rootData->spawnPoint.GetPositionZ() << ','
            << rootData->spawnPoint.GetOrientation() << ')';
    }

    for (ObjectGuid::LowType member : group->Members)
    {
        GameObjectData const* memberData = sObjectMgr->GetGameObjectData(member);
        oss << "\n  member guid=" << member;
        if (!memberData)
        {
            oss << " <missing spawn>";
            continue;
        }

        GameObjectTemplate const* memberTemplate = sObjectMgr->GetGameObjectTemplate(memberData->id);
        oss << " entry=" << memberData->id
            << " name='" << (memberTemplate ? memberTemplate->name : "<missing template>") << "'"
            << " " << RoleplayCommandPhaseGuard::FormatSpawnTag(RoleplayPhaseSpawnType::GameObject, member, memberData->mapId)
            << " pos=(" << memberData->spawnPoint.GetPositionX() << ','
            << memberData->spawnPoint.GetPositionY() << ','
            << memberData->spawnPoint.GetPositionZ() << ','
            << memberData->spawnPoint.GetOrientation() << ')';

        if (auto relIt = group->Relatives.find(member); relIt != group->Relatives.end())
        {
            MemberRelativeTransform const& rel = relIt->second;
            oss << " offset=(" << rel.OffsetX << ',' << rel.OffsetY << ','
                << rel.OffsetZ << ',' << rel.OffsetO << ')';
        }
        else
            oss << " offset=<missing>";
    }
    return oss.str();
}

std::string GobGroupMgr::BuildCheck(ObjectGuid::LowType anyGuid) const
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    std::string error;
    if (!RequireGroupUnlocked(anyGuid, resolved, error, GroupAccess::Inspect))
        return error;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord const* group = FindGroup(rootGuid);
    if (!group)
        return "Group cache miss";

    if (!ValidateGroupIntegrity(*group, error))
        return Trinity::StringFormat("FAIL structural: {}", error);

    if (!CheckRelativeConsistency(*group, error))
        return Trinity::StringFormat("DIRTY drift: {} — run .gobject group recalc or sync", error);

    if (group->Dirty)
        return Trinity::StringFormat("DIRTY flagged: {}", group->DirtyReason.empty() ? "unknown" : group->DirtyReason);

    return Trinity::StringFormat("OK group {} (1 корень, дочерних={}, всего объектов={})", rootGuid, group->Members.size(), group->Members.size() + 1);
}

char const* GobGroupMgr::PhaseName(JobPhase phase) const
{
    switch (phase)
    {
        case JobPhase::Queued: return "Queued";
        case JobPhase::Calculated: return "Calculated";
        case JobPhase::DbPending: return "DbPending";
        case JobPhase::RuntimePending: return "RuntimePending";
        case JobPhase::Completed: return "Completed";
        case JobPhase::Failed: return "Failed";
        default: return "None";
    }
}

std::string GobGroupMgr::BuildStatus(ObjectGuid::LowType anyGuid) const
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    std::string error;
    if (!RequireGroupUnlocked(anyGuid, resolved, error, GroupAccess::Inspect))
        return error;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord const* group = FindGroup(rootGuid);
    if (!group)
        return "Group cache miss";

    std::ostringstream oss;
    oss << "Group " << rootGuid << " members=" << group->Members.size() << " (дочерние)"
        << " total=" << (group->Members.size() + 1) << " (с корнем)"
        << " dirty=" << (group->Dirty ? "yes" : "no");

    auto jobIt = _jobs.find(rootGuid);
    if (jobIt == _jobs.end() || !jobIt->second)
    {
        oss << " job=none";
        if (!group->LastError.empty())
            oss << " lastError=" << group->LastError;
        return oss.str();
    }

    GroupJob const& job = *jobIt->second;
    oss << " job=" << PhaseName(job.Phase)
        << " go=" << job.Plan.Rows.size()
        << " sqlChunks=" << job.SqlChunks
        << " runtimeChunks=" << job.RuntimeChunks
        << " dbMs=" << job.DbElapsedMs
        << " runtimeMs=" << job.RuntimeElapsedMs
        << " queueMs=" << job.QueueWaitMs
        << " goPerSec=" << job.Telemetry.EffectiveGoPerSec;
    if (!job.Error.empty())
        oss << " error=" << job.Error;
    return oss.str();
}

std::string GobGroupMgr::BuildList(Player const* viewer, Optional<uint32> mapId) const
{
    std::scoped_lock lock(_mutex);
    std::ostringstream oss;
    uint32 count = 0;
    for (auto const& [rootGuid, group] : _groups)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(rootGuid);
        if (mapId && (!data || data->mapId != *mapId))
            continue;
        if (!IsVisibleInLogicalContext(viewer, rootGuid))
            continue;
        oss << rootGuid << " '" << group.Name << "' members=" << group.Members.size()
            << " map=" << (data ? data->mapId : 0)
            << (group.Dirty ? " DIRTY" : "") << '\n';
        ++count;
    }
    if (!count)
        return "No groups";
    return oss.str();
}

namespace
{
    GobGroupObjectSnapshot MakeObjectSnapshot(ObjectGuid::LowType guid, bool inGroup, bool isRoot)
    {
        GobGroupObjectSnapshot snap;
        snap.Guid = guid;
        snap.InGroup = inGroup;
        snap.IsRoot = isRoot;
        if (GameObjectData const* data = sObjectMgr->GetGameObjectData(guid))
        {
            snap.Entry = data->id;
            snap.MapId = data->mapId;
            snap.LogicalPhaseId = sRoleplayPhaseMgr.GetSpawnPhaseId(RoleplayPhaseSpawnType::GameObject, guid, data->mapId);
            snap.X = data->spawnPoint.GetPositionX();
            snap.Y = data->spawnPoint.GetPositionY();
            snap.Z = data->spawnPoint.GetPositionZ();
            snap.O = data->spawnPoint.GetOrientation();
        }
        return snap;
    }
}

bool GobGroupMgr::TryGetInfoSnapshot(Player const* viewer, ObjectGuid::LowType objectGuid, GobGroupInfoSnapshot& out, std::string& error) const
{
    std::scoped_lock lock(_mutex);
    out = {};
    out.ObjectGuid = objectGuid;

    GameObjectData const* objectData = sObjectMgr->GetGameObjectData(objectGuid);
    if (!objectData)
    {
        error = Trinity::StringFormat("GO {} not found in ObjectMgr", objectGuid);
        return false;
    }
    if (!IsVisibleInLogicalContext(viewer, objectGuid))
    {
        error = Trinity::StringFormat("GO {} is in another logical RP phase", objectGuid);
        return false;
    }

    ResolvedGroup resolved;
    bool const inGroup = TryResolveGroupUnlocked(objectGuid, resolved);
    out.Object = MakeObjectSnapshot(objectGuid, inGroup, inGroup && resolved.IsRoot);

    if (!inGroup)
        return true;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord const* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group cache miss for canonical root {}", rootGuid);
        return false;
    }

    out.GroupRoot = rootGuid;
    out.Name = group->Name;
    out.MemberCount = uint32(group->Members.size());
    out.Dirty = group->Dirty;
    out.Busy = IsBusyUnlocked(rootGuid);
    out.Members.reserve(group->Members.size());
    for (ObjectGuid::LowType member : group->Members)
        out.Members.push_back(MakeObjectSnapshot(member, true, false));
    return true;
}

void GobGroupMgr::GetListSnapshot(Player const* viewer, Optional<uint32> mapId, GobGroupListSnapshot& out) const
{
    std::scoped_lock lock(_mutex);
    out = {};
    out.MapFilter = mapId;
    out.Items.reserve(_groups.size());
    for (auto const& [rootGuid, group] : _groups)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(rootGuid);
        if (mapId && (!data || data->mapId != *mapId))
            continue;
        if (!IsVisibleInLogicalContext(viewer, rootGuid))
            continue;

        GobGroupListItemSnapshot item;
        item.RootGuid = rootGuid;
        item.Name = group.Name;
        item.MemberCount = uint32(group.Members.size());
        item.MapId = data ? data->mapId : 0;
        item.LogicalPhaseId = GetLogicalPhaseId(rootGuid);
        out.Items.push_back(std::move(item));
    }
}

void GobGroupMgr::GetNearSnapshot(Player const* player, float radius, GobGroupNearSnapshot& out) const
{
    out = {};
    if (!player)
        return;

    out.MapId = player->GetMapId();
    out.Radius = radius;
    if (!std::isfinite(radius) || radius <= 0.f)
        return;

    float const px = player->GetPositionX();
    float const py = player->GetPositionY();
    float const pz = player->GetPositionZ();
    float const radiusSq = radius * radius;

    std::scoped_lock lock(_mutex);
    out.Items.reserve(_groups.size());
    for (auto const& [rootGuid, group] : _groups)
    {
        // Use ObjectMgr spawn metadata rather than live Map objects. This intentionally
        // includes roots that are unloaded, inactive, or hidden by the player's phase.
        GameObjectData const* data = sObjectMgr->GetGameObjectData(rootGuid);
        if (!data || data->mapId != out.MapId)
            continue;
        if (!IsVisibleInLogicalContext(player, rootGuid))
            continue;

        float const dx = data->spawnPoint.GetPositionX() - px;
        float const dy = data->spawnPoint.GetPositionY() - py;
        float const dz = data->spawnPoint.GetPositionZ() - pz;
        float const distanceSq = dx * dx + dy * dy + dz * dz;
        if (distanceSq > radiusSq)
            continue;

        GobGroupNearItemSnapshot item;
        item.RootGuid = rootGuid;
        item.Name = group.Name;
        item.MemberCount = uint32(group.Members.size());
        item.MapId = data->mapId;
        item.LogicalPhaseId = GetLogicalPhaseId(rootGuid);
        item.Distance = std::sqrt(distanceSq);
        item.X = data->spawnPoint.GetPositionX();
        item.Y = data->spawnPoint.GetPositionY();
        item.Z = data->spawnPoint.GetPositionZ();
        out.Items.push_back(std::move(item));
    }

    std::sort(out.Items.begin(), out.Items.end(), [](GobGroupNearItemSnapshot const& left,
        GobGroupNearItemSnapshot const& right)
    {
        if (left.Distance != right.Distance)
            return left.Distance < right.Distance;
        return left.RootGuid < right.RootGuid;
    });
}

bool GobGroupMgr::TryGetStatusSnapshot(ObjectGuid::LowType anyGuid, GobGroupStatusSnapshot& out, std::string& error) const
{
    std::scoped_lock lock(_mutex);
    out = {};
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(anyGuid, resolved, error, GroupAccess::Inspect))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord const* group = FindGroup(rootGuid);
    if (!group)
    {
        error = "Group cache miss";
        return false;
    }

    out.GroupGuid = rootGuid;
    out.Dirty = group->Dirty;
    out.Busy = IsBusyUnlocked(rootGuid);

    auto jobIt = _jobs.find(rootGuid);
    if (jobIt == _jobs.end() || !jobIt->second)
        out.JobState = "None";
    else
        out.JobState = PhaseName(jobIt->second->Phase);
    return true;
}

void GobGroupMgr::DiscardNearScan(uint32 accountId)
{
    std::scoped_lock lock(_mutex);
    _nearPreviews.erase(accountId);
}

bool GobGroupMgr::BuildNearScanUnlocked(Player* player, ObjectGuid::LowType groupGuid, float radius,
    NearScan& scan, std::string& report) const
{
    if (!player->IsInWorld() || !player->FindMap() || player->GetActivePropertyId())
    {
        report = "Для поиска объектов выйдите из дома и дождитесь загрузки карты.";
        return false;
    }

    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, report))
        return false;

    GroupRecord const* group = FindGroup(resolved.RootGuid);
    if (!group || IsBusyUnlocked(resolved.RootGuid))
    {
        report = "Группа недоступна или занята. Повторите поиск позже.";
        return false;
    }
    if (!ValidateGroupIntegrity(*group, report))
        return false;

    scan.Character = player->GetGUID().GetCounter();
    scan.Login = player->GetInGameTime();
    scan.MapId = player->GetMapId();
    scan.InstanceId = player->GetInstanceId();
    scan.InputGuid = groupGuid;
    scan.RootGuid = resolved.RootGuid;
    scan.Radius = radius;
    auto const viewer = sRoleplayPhaseMgr.GetPlayerContext(scan.Character, scan.MapId);
    scan.PhaseId = viewer.PhaseId;
    scan.ViewerLayers = viewer.LayerMask;
    auto const layersFor = [&](ObjectGuid::LowType spawnId) -> uint32
    {
        auto const context = sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, spawnId, scan.MapId);
        return viewer.Shares(context) ? context.LayerMask : 0;
    };

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(scan.RootGuid);
    uint32 const rootLayers = layersFor(scan.RootGuid);
    if (!rootData || rootData->mapId != scan.MapId || !rootLayers)
    {
        report = "Корень должен находиться на вашей карте, в вашей фазе и доступном слое.";
        return false;
    }
    scan.Group.emplace_back(scan.RootGuid, rootLayers);
    for (ObjectGuid::LowType member : group->Members)
    {
        uint32 const layers = layersFor(member);
        if (!layers)
        {
            report = "Часть группы недоступна в ваших слоях. Проверьте состав группы.";
            return false;
        }
        scan.Group.emplace_back(member, layers);
    }

    GameObject* rootObject = nullptr;
    auto bounds = player->GetMap()->GetGameObjectBySpawnIdStore().equal_range(scan.RootGuid);
    for (auto itr = bounds.first; itr != bounds.second; ++itr)
    {
        if (itr->second && player->CanSeeInPhaseContexts(itr->second))
        {
            rootObject = itr->second;
            break;
        }
    }
    if (!rootObject)
    {
        report = "Подойдите к корню группы и повторите поиск.";
        return false;
    }

    std::vector<GameObject*> nearby;
    rootObject->GetGameObjectListWithOptionsInGrid(nearby, radius, {});
    for (GameObject* go : nearby)
    {
        if (!go || !go->GetSpawnId() || go->GetSpawnId() == scan.RootGuid || !player->CanSeeInPhaseContexts(go))
            continue;

        ObjectGuid::LowType const spawnId = go->GetSpawnId();
        uint32 const layers = layersFor(spawnId);
        std::string reason;
        if (layers && ValidateSpawnForGroup(spawnId, scan.RootGuid, false, reason))
            scan.Candidates.emplace_back(spawnId, layers);
    }
    auto& candidates = scan.Candidates;
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

    size_t const available = GOBGROUP_MAX_MEMBERS - group->Members.size();
    if (candidates.size() > available)
    {
        report = Trinity::StringFormat("Найдено {} GO, в группе свободно {}. Уменьшите радиус и повторите поиск.",
            candidates.size(), available);
        return false;
    }
    return true;
}

bool GobGroupMgr::ScanNear(Player* player, ObjectGuid::LowType groupGuid, float radius, uint32& count, std::string& report)
{
    if (!player || !player->GetSession())
        return false;

    std::scoped_lock lock(_mutex);
    auto const now = std::chrono::steady_clock::now();
    std::erase_if(_nearPreviews, [now](auto const& item) { return item.second.Expires <= now; });
    uint32 const account = player->GetSession()->GetAccountId();
    _nearPreviews.erase(account);
    NearScan scan{};
    if (!BuildNearScanUnlocked(player, groupGuid, radius, scan, report))
        return false;

    count = uint32(scan.Candidates.size());
    if (!count)
    {
        report = "В этом радиусе нет доступных GO для добавления.";
        return true;
    }

    report = Trinity::StringFormat("Корень {}. В радиусе {} доступно {} GO. GUID объектов", scan.RootGuid, radius, count);
    // Each line fits even when all ten spawn IDs use 20 decimal digits.
    for (size_t i = 0; i < scan.Candidates.size(); ++i)
    {
        report += (i % 10 == 0 ? "\n" : ", ");
        report += std::to_string(scan.Candidates[i].first);
    }
    report += Trinity::StringFormat("\nПодтвердите за 60 секунд — .gobject group addnear {} {} confirm", groupGuid, radius);
    _nearPreviews.emplace(account, NearPreview{ std::move(scan), now + std::chrono::seconds(60) });
    return true;
}

bool GobGroupMgr::AddNear(Player* player, ObjectGuid::LowType groupGuid, float radius, bool bypass, std::string& report,
    std::function<void(bool, uint32)> reply)
{
    if (!player || !player->GetSession())
        return false;

    std::scoped_lock lock(_mutex);
    // Consume on every attempt. Never silently replace a preview with a fresh search.
    auto preview = _nearPreviews.extract(player->GetSession()->GetAccountId());
    if (preview.empty() || preview.mapped().Expires <= std::chrono::steady_clock::now())
    {
        report = "Нет действующего поиска. Выполните .gobject group scan с тем же GUID и радиусом.";
        return false;
    }

    NearScan current{};
    if (!BuildNearScanUnlocked(player, groupGuid, radius, current, report))
        return false;
    if (current != preview.mapped().Scan)
    {
        report = "Изменился состав, радиус или контекст поиска. Повторите .gobject group scan.";
        return false;
    }

    std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> rows;
    rows.reserve(current.Candidates.size());
    for (auto const& candidate : current.Candidates)
    {
        ObjectGuid::LowType const spawnId = candidate.first;
        if (!RoleplayCommandPhaseGuard::AllowsViewerSpawnMutation(player, nullptr,
            RoleplayPhaseSpawnType::GameObject, spawnId, bypass, "gobgroup_addnear_member", true))
        {
            report = "Недостаточно прав для добавления всего набора. Повторите поиск.";
            return false;
        }
        MemberRelativeTransform relative;
        if (!ComputeRelativeForMember(current.RootGuid, spawnId, relative, report))
            return false;
        rows.emplace_back(spawnId, relative);
    }

    // Every candidate already belongs to the root's phase. Grouping must not
    // rewrite phase bindings or layers in a second database.
    auto const root = current.RootGuid;
    auto const* base = sObjectMgr->GetGameObjectData(root);
    if (!base || rows.empty())
    {
        report = "Проверьте корень и повторите поиск.";
        return false;
    }
    auto tx = WorldDatabase.BeginTransaction();
    tx->RequireSession();
    auto stored = rows;
    using namespace GobGroupTransform;
    if (CurrentVersion() == Version::Rigid)
        for (auto& row : stored)
            row.second = ConvertRelative(row.second, base->rotation, Version::Rigid, Version::Legacy);
    // A concurrent membership must abort the complete insert instead of changing
    // another group's root through ON DUPLICATE KEY UPDATE.
    AppendRelativeUpsertChunks(tx, root, stored, false);
    _nearWrites.insert(root);
    for (auto const& row : rows)
        _nearWrites.insert(row.first);
    _metadataWrites.AddCallback(WorldDatabase.AsyncCommitTransaction(tx)).AfterComplete(
        [this, root, rows = std::move(rows), reply = std::move(reply)](bool saved)
    {
        // Runs in Update with _mutex held. Publish all confirmed members together.
        _nearWrites.erase(root);
        for (auto const& row : rows)
            _nearWrites.erase(row.first);
        GroupRecord* group = FindGroup(root);
        if (!saved || !group || !sObjectMgr->GetGameObjectData(root)
            || std::any_of(rows.begin(), rows.end(), [&](auto const& row)
                { return !sObjectMgr->GetGameObjectData(row.first) || _memberToRoot.contains(row.first) || _groups.contains(row.first); }))
        {
            if (group)
                MarkDirty(*group, "Не подтверждено добавление рядом. Проверьте группу и выполните .gobject group reload.");
            return reply(false, 0);
        }
        for (auto const& [memberGuid, relative] : rows)
        {
            group->Members.push_back(memberGuid);
            group->Relatives[memberGuid] = relative;
            _memberToRoot[memberGuid] = root;
        }
        std::sort(group->Members.begin(), group->Members.end());
        reply(true, uint32(rows.size()));
    });
    return true;
}

bool GobGroupMgr::Capture(ObjectGuid::LowType anyGuid, bool silent, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(anyGuid, resolved, error, GroupAccess::Pose))
    {
        if (silent)
            error.clear();
        return false;
    }

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    bool const isRoot = resolved.IsRoot;

    if (IsBusyUnlocked(rootGuid))
    {
        error = "Group is busy with a transform job";
        return false;
    }

    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = "Group cache miss";
        return false;
    }
    if (!ValidateGroupIntegrity(*group, error))
    {
        MarkDirty(*group, error);
        return false;
    }

    if (isRoot)
    {
        std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> rows;
        rows.reserve(group->Members.size());
        for (ObjectGuid::LowType member : group->Members)
        {
            MemberRelativeTransform rel;
            if (!ComputeRelativeForMember(rootGuid, member, rel, error))
            {
                MarkDirty(*group, error);
                return false;
            }
            rows.emplace_back(member, rel);
        }

        if (!PersistRelativeRows(rootGuid, rows, error))
        {
            MarkDirty(*group, error);
            return false;
        }

        for (auto const& [member, rel] : rows)
            group->Relatives[member] = rel;
        ClearDirty(*group);
        return true;
    }

    MemberRelativeTransform rel;
    if (!ComputeRelativeForMember(rootGuid, anyGuid, rel, error))
    {
        MarkDirty(*group, error);
        return false;
    }
    if (!PersistSingleRelative(rootGuid, anyGuid, rel, error))
    {
        MarkDirty(*group, error);
        return false;
    }
    group->Relatives[anyGuid] = rel;
    std::string drift;
    if (CheckRelativeConsistency(*group, drift))
        ClearDirty(*group);
    else
        MarkDirty(*group, drift);
    return true;
}

bool GobGroupMgr::Recalc(ObjectGuid::LowType rootGuid, std::string& error)
{
    return Capture(rootGuid, false, error);
}

bool GobGroupMgr::CollectSnapshot(GroupRecord const& group,
    std::unordered_map<ObjectGuid::LowType, Position>& positions,
    std::unordered_map<ObjectGuid::LowType, QuaternionData>& rotations,
    uint32& mapId, std::string& error) const
{
    positions.clear();
    rotations.clear();

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(group.RootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    mapId = rootData->mapId;
    positions[group.RootGuid] = SpawnPosition(*rootData);
    rotations[group.RootGuid] = rootData->rotation;

    for (ObjectGuid::LowType member : group.Members)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(member);
        if (!data)
        {
            error = Trinity::StringFormat("Member {} spawn missing", member);
            return false;
        }
        if (data->mapId != mapId)
        {
            error = Trinity::StringFormat("Member {} map mismatch", member);
            return false;
        }
        positions[member] = SpawnPosition(*data);
        rotations[member] = data->rotation;
    }
    return true;
}

bool GobGroupMgr::EnqueueTransform(ObjectGuid::LowType rootGuid, Position const& newRootPos,
    QuaternionData const& newRootRotation, uint32 targetMapId, bool updateMap,
    bool requireRelativeConsistency, std::string& error)
{
    if (_maintenancePending)
    {
        error = "Дождитесь завершения обслуживания групп.";
        return false;
    }
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (requireRelativeConsistency)
    {
        if (group->Dirty)
        {
            error = Trinity::StringFormat("Group is dirty ({}); run recalc/sync first",
                group->DirtyReason.empty() ? "unknown" : group->DirtyReason);
            return false;
        }

        std::string drift;
        if (!CheckRelativeConsistency(*group, drift))
        {
            MarkDirty(*group, drift);
            error = Trinity::StringFormat("Group drift detected: {}; run recalc/sync first", drift);
            return false;
        }
    }

    auto jobIt = _jobs.find(rootGuid);
    if (jobIt != _jobs.end() && jobIt->second)
    {
        GroupJob const& active = *jobIt->second;
        if (active.Phase == JobPhase::DbPending || active.Phase == JobPhase::RuntimePending
            || (active.Phase == JobPhase::Calculated && !active.PendingSizes.empty()))
        {
            error = "Group transform already in progress";
            return false;
        }
        // Only position/rotation plans can be replaced: a scale also owns pending sizes and offsets.
    }

    std::unordered_map<ObjectGuid::LowType, Position> positions;
    std::unordered_map<ObjectGuid::LowType, QuaternionData> rotations;
    uint32 sourceMapId = 0;
    if (!CollectSnapshot(*group, positions, rotations, sourceMapId, error))
        return false;

    auto job = std::make_unique<GroupJob>();
    job->RootGuid = rootGuid;
    job->Phase = JobPhase::Queued;
    job->UpdateMap = updateMap;

    if (!GobGroupTransform::BuildPlan(rootGuid, sourceMapId, targetMapId, newRootPos, newRootRotation,
        group->Members, group->Relatives, positions, rotations, job->Plan, error))
    {
        return false;
    }

    job->Phase = JobPhase::Calculated;
    job->QueuedAtMs = getMSTime();
    job->SqlChunks = uint32((job->Plan.Rows.size() + GOBGROUP_SQL_CHUNK_SIZE - 1) / GOBGROUP_SQL_CHUNK_SIZE);
    _jobs[rootGuid] = std::move(job);

    // Start from Update() so multiple commands received in the same world tick
    // can replace the calculated plan before the DB transaction is submitted.
    return true;
}

bool GobGroupMgr::StartJobDb(GroupJob& job)
{
    using namespace GobGroupTransform;
    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->RequireSession();
    GobGroupTransform::AppendTransformUpdateChunks(trans, job.Plan, job.UpdateMap);
    auto const& base = job.Plan.Rows.front();
    if (CurrentVersion() == Version::Rigid && (base.NewRotation != base.OldRotation || !job.PendingRelatives.empty()))
    {
        // The legacy relative quaternion depends on the new root rotation.
        // Keep it in the same commit as the world poses for a reversible switch.
        // Preserve the local offsets instead of deriving them from rounded world coordinates.
        auto legacy = job.PendingRelatives;
        if (legacy.empty())
        {
            GroupRecord const* group = FindGroup(job.RootGuid);
            if (!group)
            {
                job.Error = "Group disappeared before saving the transform";
                return false;
            }
            for (auto id : group->Members)
                legacy.emplace_back(id, group->Relatives.at(id));
        }
        for (auto& row : legacy)
            row.second = ConvertRelative(row.second, base.NewRotation, Version::Rigid, Version::Legacy);
        AppendRelativeUpsertChunks(trans, job.RootGuid, legacy);
    }
    else if (!job.PendingRelatives.empty())
        GobGroupTransform::AppendRelativeUpsertChunks(trans, job.RootGuid, job.PendingRelatives);
    for (size_t offset = 0; offset < job.PendingSizes.size(); offset += GOBGROUP_SQL_CHUNK_SIZE)
    {
        size_t const end = std::min(offset + GOBGROUP_SQL_CHUNK_SIZE, job.PendingSizes.size());
        std::ostringstream sizeCase, inList;
        sizeCase << "CASE guid";
        for (size_t i = offset; i < end; ++i)
        {
            std::string const guid = Trinity::StringFormat("{}", job.PendingSizes[i].first);
            sizeCase << " WHEN " << guid << " THEN "
                << GobGroupTransform::FormatSqlFloat(job.PendingSizes[i].second);
            if (i != offset)
                inList << ',';
            inList << guid;
        }
        sizeCase << " END";
        // Only existing spawns get a size override. Preserve any per-spawn visibility.
        trans->Append(Trinity::StringFormat(
            "INSERT INTO gameobject_extra_data (guid, size) SELECT guid, {} FROM gameobject WHERE guid IN ({}) "
            "ON DUPLICATE KEY UPDATE size = VALUES(size)",
            sizeCase.str(), inList.str()).c_str());
    }
    job.SqlChunks = uint32(trans->GetSize());
    job.Phase = JobPhase::DbPending;
    job.DbStartMs = getMSTime();

    ObjectGuid::LowType rootGuid = job.RootGuid;
    TransactionCallback callback = WorldDatabase.AsyncCommitTransaction(trans);
    // AfterComplete runs from Update() while _mutex is already held — do not lock again.
    callback.AfterComplete([rootGuid](bool success)
    {
        GobGroupMgr& mgr = GobGroupMgr::Instance();
        auto it = mgr._jobs.find(rootGuid);
        if (it == mgr._jobs.end() || !it->second)
            return;

        GroupJob& active = *it->second;
        active.DbElapsedMs = GetMSTimeDiffToNow(active.DbStartMs);
        if (!success)
        {
            active.Phase = JobPhase::Failed;
            active.Error = "Async DB commit failed";
            GobGroupBatch::FinalizeTelemetry(active.Telemetry, uint32(active.Plan.Rows.size()),
                active.SqlChunks, active.DbElapsedMs, 0, 0, GobGroupBatchTelemetry::Result::Failed);
            if (GroupRecord* group = mgr.FindGroup(rootGuid))
                group->LastError = active.Error;
            return;
        }

        if (GroupRecord* group = mgr.FindGroup(rootGuid))
        {
            for (auto const& [member, relative] : active.PendingRelatives)
                group->Relatives[member] = relative;
            if (active.ClearDirtyOnSuccess)
                mgr.ClearDirty(*group);
        }
        for (auto const& [spawnId, newSize] : active.PendingSizes)
            if (GameObjectData* data = const_cast<GameObjectData*>(sObjectMgr->GetGameObjectData(spawnId)))
                data->size = newSize;

        active.Phase = JobPhase::RuntimePending;
        active.Stage = RuntimeStage::Hide;
        active.RuntimeIndex = 0;
        mgr.ScheduleRuntime(active);
    });

    job.DbCallback = std::move(callback);
    return true;
}

void GobGroupMgr::ScheduleRuntime(GroupJob& job)
{
    // Prefer target map for reveal on cross-map; hide/apply on source first.
    uint32 scheduleMapId = job.Plan.SourceMapId;
    if (job.Stage == RuntimeStage::Reveal)
        scheduleMapId = job.Plan.TargetMapId;

    Map* map = sMapMgr->FindMap(scheduleMapId, 0);
    if (!map)
    {
        // Unloaded continent: apply cache/grid only from world thread path.
        // Still safe: no live GO to hide/show. Whole plan in one pass (no chunks).
        if (job.Stage == RuntimeStage::Hide || job.Stage == RuntimeStage::Apply)
        {
            if (!job.RuntimeStartMs)
                job.RuntimeStartMs = getMSTime();
            GobGroupBatch::ApplyPlanToCache(job.Plan, job.Error);
            if (!job.Error.empty())
            {
                if (GroupRecord* group = FindGroup(job.RootGuid))
                    MarkDirty(*group, job.Error);
            }
            job.Stage = RuntimeStage::Reveal;
        }

        // No map to reveal on — treat as complete (will appear on grid load).
        job.Stage = RuntimeStage::Done;
        job.RuntimeElapsedMs = job.RuntimeStartMs ? GetMSTimeDiffToNow(job.RuntimeStartMs) : 0;
        job.Phase = job.Error.empty() ? JobPhase::Completed : JobPhase::Failed;
        GobGroupBatch::FinalizeTelemetry(job.Telemetry, uint32(job.Plan.Rows.size()), job.SqlChunks,
            job.DbElapsedMs, job.RuntimeElapsedMs, job.QueueWaitMs,
            job.Error.empty() ? GobGroupBatchTelemetry::Result::Completed : GobGroupBatchTelemetry::Result::Failed);
        if (GroupRecord* group = FindGroup(job.RootGuid))
        {
            if (job.Error.empty())
                group->LastError.clear();
            else
                group->LastError = job.Error;
        }
        return;
    }

    // One heavy runtime publish per map: queue whole groups, never split members.
    if (_mapRuntimeActive.find(scheduleMapId) != _mapRuntimeActive.end())
    {
        auto& q = _mapRuntimeQueue[scheduleMapId];
        if (std::find(q.begin(), q.end(), job.RootGuid) == q.end())
            q.push_back(job.RootGuid);
        return;
    }

    _mapRuntimeActive.insert(scheduleMapId);
    ObjectGuid::LowType rootGuid = job.RootGuid;
    map->AddFarSpellCallback([rootGuid](Map* mapCtx)
    {
        GobGroupMgr::Instance().ProcessRuntime(mapCtx, rootGuid);
    });
}

void GobGroupMgr::FinishMapRuntime(uint32 mapId, ObjectGuid::LowType finishedRoot)
{
    _mapRuntimeActive.erase(mapId);
    auto qIt = _mapRuntimeQueue.find(mapId);
    if (qIt == _mapRuntimeQueue.end() || qIt->second.empty())
        return;

    // Drop finished root if it was queued again somehow.
    auto& q = qIt->second;
    q.erase(std::remove(q.begin(), q.end(), finishedRoot), q.end());
    while (!q.empty())
    {
        ObjectGuid::LowType nextRoot = q.front();
        q.pop_front();
        auto jobIt = _jobs.find(nextRoot);
        if (jobIt == _jobs.end() || !jobIt->second || jobIt->second->Phase != JobPhase::RuntimePending)
            continue;
        ScheduleRuntime(*jobIt->second);
        return;
    }
}

void GobGroupMgr::ProcessRuntime(Map* map, ObjectGuid::LowType rootGuid)
{
    if (!map)
        return;

    std::scoped_lock lock(_mutex);
    auto it = _jobs.find(rootGuid);
    if (it == _jobs.end() || !it->second)
    {
        FinishMapRuntime(map->GetId(), rootGuid);
        return;
    }

    GroupJob& job = *it->second;
    if (job.Phase != JobPhase::RuntimePending)
    {
        FinishMapRuntime(map->GetId(), rootGuid);
        return;
    }

    if (!job.RuntimeStartMs)
    {
        job.RuntimeStartMs = getMSTime();
        if (job.QueuedAtMs)
            job.QueueWaitMs = getMSTimeDiff(job.QueuedAtMs, job.RuntimeStartMs);
    }
    ++job.RuntimeChunks;

    // Cross-map: stage 1 on source (Hide + ApplyAll), stage 2 on target (RevealAll).
    if (job.Plan.CrossMap && job.Stage != RuntimeStage::Reveal)
    {
        GobGroupBatch::HideLive(map, job.Plan);
        GobGroupBatch::ApplyPlanToCache(job.Plan, job.Error);
        if (!job.Error.empty())
        {
            if (GroupRecord* group = FindGroup(rootGuid))
                MarkDirty(*group, job.Error);
        }
        job.Stage = RuntimeStage::Reveal;
        FinishMapRuntime(map->GetId(), rootGuid);
        ScheduleRuntime(job);
        return;
    }

    if (job.Plan.CrossMap && job.Stage == RuntimeStage::Reveal && map->GetId() != job.Plan.TargetMapId)
    {
        FinishMapRuntime(map->GetId(), rootGuid);
        ScheduleRuntime(job);
        return;
    }

    // Same-map (or target-map reveal): whole group without yield.
    if (!job.Plan.CrossMap)
        GobGroupBatch::RelocateExisting(map, job.Plan, job.Error);
    else
        GobGroupBatch::RevealAll(map, job.Plan, job.Error);

    if (!job.Error.empty())
    {
        if (GroupRecord* group = FindGroup(rootGuid))
            MarkDirty(*group, job.Error);
    }

    job.Stage = RuntimeStage::Done;
    job.RuntimeElapsedMs = GetMSTimeDiffToNow(job.RuntimeStartMs);
    job.Phase = job.Error.empty() ? JobPhase::Completed : JobPhase::Failed;
    GobGroupBatch::FinalizeTelemetry(job.Telemetry, uint32(job.Plan.Rows.size()), job.SqlChunks,
        job.DbElapsedMs, job.RuntimeElapsedMs, job.QueueWaitMs,
        job.Error.empty() ? GobGroupBatchTelemetry::Result::Completed : GobGroupBatchTelemetry::Result::Failed);

    if (GroupRecord* group = FindGroup(rootGuid))
    {
        if (job.Error.empty())
            group->LastError.clear();
        else
            group->LastError = job.Error;
    }

    FinishMapRuntime(map->GetId(), rootGuid);
}

void GobGroupMgr::CompleteJob(ObjectGuid::LowType rootGuid, bool success, std::string const& error)
{
    auto it = _jobs.find(rootGuid);
    if (it != _jobs.end() && it->second)
    {
        it->second->Phase = success ? JobPhase::Completed : JobPhase::Failed;
        it->second->Error = error;
    }
    if (GroupRecord* group = FindGroup(rootGuid))
    {
        if (!success)
        {
            group->LastError = error;
            MarkDirty(*group, error);
        }
    }
}

void GobGroupMgr::Update(uint32 /*diff*/)
{
    std::scoped_lock lock(_mutex);
    _metadataWrites.ProcessReadyCallbacks();
    _maintenanceReads.ProcessReadyCallbacks();
    for (auto& [rootGuid, jobPtr] : _jobs)
    {
        if (!jobPtr || jobPtr->Phase != JobPhase::Calculated)
            continue;

        if (!StartJobDb(*jobPtr))
        {
            std::string const error = jobPtr->Error.empty() ? "Failed to start DB job" : jobPtr->Error;
            CompleteJob(rootGuid, false, error);
        }
    }

    for (auto& [rootGuid, jobPtr] : _jobs)
    {
        if (!jobPtr || !jobPtr->DbCallback)
            continue;
        if (jobPtr->Phase != JobPhase::DbPending)
            continue;

        // InvokeIfReady runs AfterComplete when future is ready.
        if (jobPtr->DbCallback->InvokeIfReady())
            jobPtr->DbCallback.reset();
    }

    // Terminal jobs remain available for `.gobject group status`
    // and are replaced atomically by the next calculated plan.
}

void GobGroupMgr::OnSingleObjectTransformSaved(ObjectGuid::LowType spawnId)
{
    std::string error;
    Capture(spawnId, true, error);
}

bool GobGroupMgr::CanEditGameObject(ObjectGuid::LowType spawnId, std::string& error) const
{
    if (RpsCollection::GoLock::Busy(spawnId))
    {
        error = Trinity::StringFormat("Объект {} открыт в редакторе участка.", spawnId);
        return false;
    }

    std::scoped_lock lock(_mutex);

    ResolvedGroup resolved;
    if (!TryResolveGroupUnlocked(spawnId, resolved))
        return true;

    if (!RequireGroupUnlocked(spawnId, resolved, error, GroupAccess::Pose))
        return false;

    if (IsBusyUnlocked(resolved.RootGuid))
    {
        error = Trinity::StringFormat(
            "GO {} входит в группу {}. Дождитесь окончания преобразования группы и повторите команду.",
            spawnId, resolved.RootGuid);
        return false;
    }

    return true;
}

void GobGroupMgr::OnGameObjectDeleted(ObjectGuid::LowType spawnId)
{
    std::scoped_lock lock(_mutex);

    if (GroupRecord* group = FindGroup(spawnId))
    {
        WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
        trans->PAppend("DELETE FROM gameobject_group WHERE root_guid = {}", spawnId);
        trans->PAppend("DELETE FROM gameobject_group_root WHERE root_guid = {}", spawnId);
        CommitMetadata(trans, group->Members);

        UnindexGroup(*group);
        _jobs.erase(spawnId);
        _groups.erase(spawnId);

        for (auto it = _activeRootByAccount.begin(); it != _activeRootByAccount.end();)
        {
            if (it->second == spawnId)
                it = _activeRootByAccount.erase(it);
            else
                ++it;
        }
        return;
    }

    auto memberIt = _memberToRoot.find(spawnId);
    if (memberIt == _memberToRoot.end())
        return;

    ObjectGuid::LowType const rootGuid = memberIt->second;
    auto tx = WorldDatabase.BeginTransaction();
    tx->PAppend("DELETE FROM gameobject_group WHERE member_guid = {}", spawnId);
    CommitMetadata(tx);

    if (GroupRecord* group = FindGroup(rootGuid))
    {
        std::erase(group->Members, spawnId);
        group->Relatives.erase(spawnId);
    }
    _memberToRoot.erase(memberIt);
}

bool GobGroupMgr::Sync(ObjectGuid::LowType groupGuid, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    std::unordered_map<ObjectGuid::LowType, Position> positions;
    std::unordered_map<ObjectGuid::LowType, QuaternionData> rotations;
    uint32 mapId = 0;
    if (!CollectSnapshot(*group, positions, rotations, mapId, error))
        return false;

    Position const rootPos = positions[rootGuid];
    QuaternionData const newRootRot = rotations[rootGuid];

    // Sync keeps root in place and rewrites members from saved relatives.
    if (!EnqueueTransform(rootGuid, rootPos, newRootRot, mapId, false, false, error))
        return false;
    _jobs.at(rootGuid)->ClearDirtyOnSuccess = true;
    return true;
}

bool GobGroupMgr::Move(ObjectGuid::LowType groupGuid, Position const& newRootPos, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    Position base = rootData->spawnPoint;
    QuaternionData baseRotation = rootData->rotation;
    if (auto jobIt = _jobs.find(rootGuid); jobIt != _jobs.end() && jobIt->second
        && jobIt->second->Phase == JobPhase::Calculated && !jobIt->second->Plan.Rows.empty())
    {
        base = jobIt->second->Plan.Rows.front().NewWorld;
        baseRotation = jobIt->second->Plan.Rows.front().NewRotation;
    }

    Position target = newRootPos;
    target.SetOrientation(base.GetOrientation());
    QuaternionData const newRootRot = GobGroupTransform::ApplyRootTilt(
        baseRotation, base.GetOrientation(), target.GetOrientation());

    return EnqueueTransform(rootGuid, target, newRootRot, rootData->mapId, false, true, error);
}

bool GobGroupMgr::Turn(ObjectGuid::LowType groupGuid, float newOrientation, std::string& error)
{
    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    Position target = SpawnPosition(*rootData);
    QuaternionData baseRotation = rootData->rotation;
    if (auto jobIt = _jobs.find(rootGuid); jobIt != _jobs.end() && jobIt->second
        && jobIt->second->Phase == JobPhase::Calculated && !jobIt->second->Plan.Rows.empty())
    {
        target = jobIt->second->Plan.Rows.front().NewWorld;
        baseRotation = jobIt->second->Plan.Rows.front().NewRotation;
    }

    float const oldO = target.GetOrientation();
    target.SetOrientation(Position::NormalizeOrientation(newOrientation));
    QuaternionData const newRootRot = GobGroupTransform::ApplyRootTilt(baseRotation, oldO, target.GetOrientation());

    return EnqueueTransform(rootGuid, target, newRootRot, rootData->mapId, false, true, error);
}

bool GobGroupMgr::Nudge(ObjectGuid::LowType groupGuid, float dx, float dy, float dz, std::string& error)
{
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz))
    {
        error = "Nudge delta is not finite";
        return false;
    }

    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    Position base = rootData->spawnPoint;
    QuaternionData baseRotation = rootData->rotation;
    if (auto jobIt = _jobs.find(rootGuid); jobIt != _jobs.end() && jobIt->second
        && jobIt->second->Phase == JobPhase::Calculated && !jobIt->second->Plan.Rows.empty())
    {
        base = jobIt->second->Plan.Rows.front().NewWorld;
        baseRotation = jobIt->second->Plan.Rows.front().NewRotation;
    }

    Position target = base;
    target.Relocate(base.GetPositionX() + dx, base.GetPositionY() + dy, base.GetPositionZ() + dz, base.GetOrientation());
    return EnqueueTransform(rootGuid, target, baseRotation, rootData->mapId, false, true, error);
}

bool GobGroupMgr::RotateDelta(ObjectGuid::LowType groupGuid, float dYawRad, float dPitchRad, float dRollRad,
    std::string& error)
{
    if (!std::isfinite(dYawRad) || !std::isfinite(dPitchRad) || !std::isfinite(dRollRad))
    {
        error = "Rotate delta is not finite";
        return false;
    }

    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    Position target = SpawnPosition(*rootData);
    QuaternionData baseRotation = rootData->rotation;
    if (auto jobIt = _jobs.find(rootGuid); jobIt != _jobs.end() && jobIt->second
        && jobIt->second->Phase == JobPhase::Calculated && !jobIt->second->Plan.Rows.empty())
    {
        target = jobIt->second->Plan.Rows.front().NewWorld;
        baseRotation = jobIt->second->Plan.Rows.front().NewRotation;
    }

    // Local composition: new = base * delta (delta applied in root local frame).
    QuaternionData const delta = QuaternionData::fromEulerAnglesZYX(dYawRad, dPitchRad, dRollRad);
    QuaternionData const composed = GobGroupTransform::ComposeLocalDelta(baseRotation, delta);

    float yaw = 0.f, pitch = 0.f, roll = 0.f;
    composed.toEulerAnglesZYX(yaw, pitch, roll);
    target.SetOrientation(Position::NormalizeOrientation(yaw));

    return EnqueueTransform(rootGuid, target, composed, rootData->mapId, false, true, error);
}

bool GobGroupMgr::ScaleUniform(ObjectGuid::LowType groupGuid, float factor, std::string& error)
{
    if (!std::isfinite(factor) || factor <= 0.f)
    {
        error = "Scale factor must be a finite positive number";
        return false;
    }

    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error, GroupAccess::Pose))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    if (IsBusyUnlocked(rootGuid))
    {
        error = "Group is busy with a transform job";
        return false;
    }

    // Scale replaces the offsets before EnqueueTransform can compare them.
    // Never use stale offsets to overwrite a linked group's current poses.
    bool const linked = RpsCollection::Spawn::Bound(rootGuid);
    if (linked && (group->Dirty || !CheckRelativeConsistency(*group, error)))
    {
        error = "Проверьте положение объектов через .gobject group check перед изменением размера.";
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    auto effectiveSize = [](GameObjectData const& data) -> float
    {
        if (data.size > 0.f)
            return data.size;
        if (GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(data.id))
            return info->size > 0.f ? info->size : 1.f;
        return 1.f;
    };

    std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> rows;
    rows.reserve(group->Members.size());
    for (ObjectGuid::LowType member : group->Members)
    {
        auto relIt = group->Relatives.find(member);
        if (relIt == group->Relatives.end())
        {
            error = Trinity::StringFormat("member {} has no relative row", member);
            return false;
        }

        MemberRelativeTransform scaled = relIt->second;
        scaled.OffsetX *= factor;
        scaled.OffsetY *= factor;
        scaled.OffsetZ *= factor;
        if (!GobGroupTransform::IsFinite(Position(scaled.OffsetX, scaled.OffsetY, scaled.OffsetZ, scaled.OffsetO))
            || !GobGroupTransform::IsFinite(scaled.RelativeRotation))
        {
            error = Trinity::StringFormat("Scaled relative transform for {} is not finite", member);
            return false;
        }
        rows.emplace_back(member, scaled);
    }

    std::vector<ObjectGuid::LowType> spawnIds;
    spawnIds.reserve(group->Members.size() + 1);
    spawnIds.push_back(rootGuid);
    spawnIds.insert(spawnIds.end(), group->Members.begin(), group->Members.end());

    std::vector<std::pair<ObjectGuid::LowType, float>> sizes;
    sizes.reserve(spawnIds.size());
    for (ObjectGuid::LowType spawnId : spawnIds)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId);
        if (!data)
        {
            error = Trinity::StringFormat("Spawn {} missing during scale", spawnId);
            return false;
        }

        float const newSize = effectiveSize(*data) * factor;
        if (!std::isfinite(newSize) || newSize <= 0.f)
        {
            error = Trinity::StringFormat("Non-finite scale for {}", spawnId);
            return false;
        }
        if (linked && (newSize < 0.1f || newSize > 3.f))
        {
            error = Trinity::StringFormat("После изменения размер GO {} выйдет за пределы декора от 0,1 до 3.", spawnId);
            return false;
        }
        sizes.emplace_back(spawnId, newSize);
    }

    Position base = rootData->spawnPoint;
    QuaternionData baseRotation = rootData->rotation;
    if (auto jobIt = _jobs.find(rootGuid); jobIt != _jobs.end() && jobIt->second
        && jobIt->second->Phase == JobPhase::Calculated && !jobIt->second->Plan.Rows.empty())
    {
        base = jobIt->second->Plan.Rows.front().NewWorld;
        baseRotation = jobIt->second->Plan.Rows.front().NewRotation;
    }

    auto previousRelatives = group->Relatives;
    for (auto const& [member, scaled] : rows)
        group->Relatives[member] = scaled;

    if (!EnqueueTransform(rootGuid, base, baseRotation, rootData->mapId, false, false, error))
    {
        group->Relatives = std::move(previousRelatives);
        return false;
    }

    group->Relatives = std::move(previousRelatives);
    auto jobIt = _jobs.find(rootGuid);
    if (jobIt == _jobs.end() || !jobIt->second)
    {
        error = "Scale transform job was not created";
        return false;
    }

    jobIt->second->PendingRelatives = std::move(rows);
    jobIt->second->PendingSizes = std::move(sizes);
    jobIt->second->ClearDirtyOnSuccess = true;
    return true;
}

bool GobGroupMgr::Relocate(ObjectGuid::LowType groupGuid, uint32 mapId, Position const& newRootPos,
    bool confirm, std::string& error)
{
    if (!confirm)
    {
        error = "Relocate requires confirm";
        return false;
    }

    std::scoped_lock lock(_mutex);
    ResolvedGroup resolved;
    if (!RequireGroupUnlocked(groupGuid, resolved, error))
        return false;

    ObjectGuid::LowType const rootGuid = resolved.RootGuid;
    GroupRecord* group = FindGroup(rootGuid);
    if (!group)
    {
        error = Trinity::StringFormat("Group root {} not found", rootGuid);
        return false;
    }

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(rootGuid);
    if (!rootData)
    {
        error = "Root spawn missing";
        return false;
    }

    MapEntry const* mapEntry = sMapStore.LookupEntry(mapId);
    if (!mapEntry)
    {
        error = Trinity::StringFormat("Invalid map {}", mapId);
        return false;
    }
    if (mapEntry->Instanceable())
    {
        error = "Instance/battleground/arena maps are not allowed";
        return false;
    }
    if (sObjectMgr->IsTransportMap(mapId))
    {
        error = "Transport maps are not allowed";
        return false;
    }
    if (!MapManager::IsValidMapCoord(mapId, newRootPos))
    {
        error = "Invalid target coordinates";
        return false;
    }

    QuaternionData const newRootRot = GobGroupTransform::ApplyRootTilt(
        rootData->rotation, rootData->spawnPoint.GetOrientation(), newRootPos.GetOrientation());

    return EnqueueTransform(rootGuid, newRootPos, newRootRot, mapId, true, true, error);
}

} // namespace RoleplayCore::NobleNext
