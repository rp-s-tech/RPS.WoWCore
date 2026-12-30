/*
 * NobleNext — GobBlueprint (AccountID templates + public/private + virtual center).
 *
 * Template-only mutations never touch world instances.
 * Spawn is DB-first: World → Roleplay → runtime publish; compensate World on RP failure.
 */

#include "noble_next_gobblueprint_mgr.h"
#include "../GobGroup/noble_next_gobgroup_protocol.h"

#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "Config.h"
#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectData.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayPhaseMgr.h"
#include "StringFormat.h"
#include "Timer.h"
#include "Util.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <unordered_set>

namespace RoleplayCore::NobleNext
{
namespace
{
    std::string EscapeSql(std::string value)
    {
        RoleplayDatabase.EscapeString(value);
        return value;
    }

    std::string DifficultyCsv(Difficulty difficulty)
    {
        return Trinity::StringFormat("{}", int32(difficulty));
    }

    void AppendGameObjectInsert(WorldDatabaseTransaction& trans, GameObjectData const& data, Difficulty difficulty)
    {
        Position const& pos = data.spawnPoint;
        QuaternionData const& rot = data.rotation;
        WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_INS_GAMEOBJECT);
        uint8 index = 0;
        stmt->setUInt64(index++, data.spawnId);
        stmt->setUInt32(index++, data.id);
        stmt->setUInt16(index++, uint16(data.mapId));
        stmt->setString(index++, DifficultyCsv(difficulty));
        stmt->setUInt8(index++, 0);          // phaseUseFlags
        stmt->setUInt32(index++, 0);         // PhaseId (legacy)
        stmt->setUInt32(index++, 0);         // PhaseGroup
        stmt->setInt32(index++, -1);         // terrainSwapMap
        stmt->setFloat(index++, pos.GetPositionX());
        stmt->setFloat(index++, pos.GetPositionY());
        stmt->setFloat(index++, pos.GetPositionZ());
        stmt->setFloat(index++, pos.GetOrientation());
        stmt->setFloat(index++, rot.x);
        stmt->setFloat(index++, rot.y);
        stmt->setFloat(index++, rot.z);
        stmt->setFloat(index++, rot.w);
        stmt->setInt32(index++, 300);        // spawntimesecs
        stmt->setUInt8(index++, 255);        // animprogress
        stmt->setUInt8(index++, uint8(GO_STATE_READY));
        stmt->setString(index++, std::string()); // ScriptName
        stmt->setNull(index++);              // StringId
        trans->Append(stmt);

        stmt = WorldDatabase.GetPreparedStatement(WORLD_REP_GAMEOBJECT_EXTRA_DATA);
        stmt->setUInt64(0, data.spawnId);
        stmt->setFloat(1, data.size);
        stmt->setFloat(2, data.visibility);
        trans->Append(stmt);
    }

    GameObjectData const& FillStagedGameObjectData(ObjectGuid::LowType spawnId, uint32 entry, uint32 mapId,
        Difficulty difficulty, Position const& pos, QuaternionData const& rot, float size)
    {
        GameObjectData& data = sObjectMgr->NewOrExistGameObjectData(spawnId);
        data.spawnId = spawnId;
        data.id = entry;
        data.mapId = mapId;
        data.spawnPoint.Relocate(pos);
        data.rotation = rot;
        data.spawntimesecs = 300;
        data.animprogress = 255;
        data.goState = GO_STATE_READY;
        data.spawnDifficulties = { difficulty };
        data.artKit = 0;
        data.size = size;
        if (!data.spawnGroupData)
            data.spawnGroupData = sObjectMgr->GetDefaultSpawnGroup();
        return data;
    }

    char const* PartTypeToSql(GobBlueprintPartType type)
    {
        switch (type)
        {
            case GobBlueprintPartType::Object: return "object";
            case GobBlueprintPartType::Group:  return "group";
            case GobBlueprintPartType::Base:
            default:                           return "base";
        }
    }

    GobBlueprintPartType PartTypeFromSql(std::string const& value)
    {
        if (value == "object")
            return GobBlueprintPartType::Object;
        if (value == "group")
            return GobBlueprintPartType::Group;
        return GobBlueprintPartType::Base;
    }

    QuaternionData IdentityQuat()
    {
        return QuaternionData(0.f, 0.f, 0.f, 1.f);
    }

    MemberRelativeTransform IdentityRelative()
    {
        MemberRelativeTransform rel;
        rel.RelativeRotation = IdentityQuat();
        return rel;
    }

    bool IsAllDigits(std::string const& text)
    {
        if (text.empty())
            return false;
        return std::all_of(text.begin(), text.end(), [](unsigned char ch) { return std::isdigit(ch) != 0; });
    }

    bool ValidateEntry(uint32 entry, std::string& error)
    {
        if (!entry)
        {
            error = "entry=0 допустим только для виртуального центра";
            return false;
        }
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
        if (!info)
        {
            error = Trinity::StringFormat("Нет gameobject_template для entry {}", entry);
            return false;
        }
        if (info->displayId && !sGameObjectDisplayInfoStore.LookupEntry(info->displayId))
        {
            error = Trinity::StringFormat("У entry {} некорректный displayId", entry);
            return false;
        }
        return true;
    }

    Position MemberWorldPos(Position const& centerPos, QuaternionData const& centerRot,
        MemberRelativeTransform const& rel)
    {
        Position world = GobGroupTransform::ApplyLocalOffset(centerPos, centerRot, rel);
        world.SetOrientation(Position::NormalizeOrientation(rel.OffsetO + centerPos.GetOrientation()));
        return world;
    }

    QuaternionData MemberWorldRot(QuaternionData const& centerRot, MemberRelativeTransform const& rel,
        GobGroupTransform::Version version)
    {
        return GobGroupTransform::ApplyRelativeRotation(rel.RelativeRotation, centerRot, version);
    }

    struct SynthPose
    {
        Position Pos;
        QuaternionData Rot;
        uint32 Entry = 0;
        uint32 MemberId = 0;
        uint32 PartId = 0;
        bool IsRoot = false;
    };

    std::vector<SynthPose> SynthesizeWorldPoses(std::vector<GobBlueprintMember> const& members,
        GobGroupTransform::Version version)
    {
        std::vector<SynthPose> poses;
        poses.reserve(members.size());
        if (members.empty())
            return poses;

        GobBlueprintMember const* root = nullptr;
        for (GobBlueprintMember const& m : members)
        {
            if (m.IsRoot)
            {
                root = &m;
                break;
            }
        }
        if (!root)
            root = &members.front();

        QuaternionData const centerRot = GobGroupTransform::ApplyRelativeRotation(
            root->Relative.RelativeRotation, GobGroupTransform::YawQuat(0.f), version);
        Position const centerPos(0.f, 0.f, 0.f, 0.f);

        for (GobBlueprintMember const& m : members)
        {
            SynthPose pose;
            pose.Entry = m.Entry;
            pose.MemberId = m.Id;
            pose.PartId = m.PartId;
            pose.IsRoot = m.IsRoot;
            if (m.IsRoot)
            {
                pose.Pos = centerPos;
                pose.Rot = centerRot;
            }
            else
            {
                pose.Pos = MemberWorldPos(centerPos, centerRot, m.Relative);
                pose.Rot = MemberWorldRot(centerRot, m.Relative, version);
            }
            poses.push_back(pose);
        }
        return poses;
    }

    // A single edit per owner keeps account and staff operations ordered until readback.
    AsyncCallbackProcessor<TransactionCallback> TemplateCommits;
    QueryCallbackProcessor TemplateChecks;
    std::unordered_set<uint32> WritingOwners;
    bool TemplateSchemaReady = false;

    GobGroupTransform::Version CaptureVersion()
    {
        return GobBlueprintMgr::HierarchyEnabled() ? GobGroupTransform::Version::Rigid : GobGroupTransform::Version::Legacy;
    }

    bool ValidSize(float value)
    {
        return std::isfinite(value) && (value == -1.f || value > 0.f);
    }

    // Optional columns permit a v1 server configuration on both pre- and post-migration databases.
    bool HasColumn(QueryResult const& result, std::string_view column)
    {
        for (uint32 i = 0; i < result->GetFieldCount(); ++i)
            if (column == result->GetFieldMetadata(i).Alias)
                return true;
        return false;
    }

    RoleplayDatabaseTransaction BeginEdit(GobBlueprintRecord const& bp)
    {
        RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
        trans->RequireSession();
        if (GobBlueprintMgr::HierarchyEnabled())
        {
            // The positive revision constraint aborts stale edits before any members change.
            trans->PAppend("UPDATE gameobject_blueprint SET revision = IF(revision = {} AND deleted = 0, "
                "revision + 1, 0) WHERE id = {}", bp.Revision, bp.Id);
        }
        trans->PAppend("SET @nn_bp_id = {}", bp.Id);
        return trans;
    }

    void AppendMemberInsertChunks(RoleplayDatabaseTransaction& trans, std::vector<GobBlueprintMember> const& members)
    {
        bool const extended = GobBlueprintMgr::HierarchyEnabled();
        for (size_t offset = 0; offset < members.size(); offset += GOBGROUP_SQL_CHUNK_SIZE)
        {
            size_t const end = std::min(offset + GOBGROUP_SQL_CHUNK_SIZE, members.size());
            std::ostringstream oss;
            oss << "INSERT INTO gameobject_blueprint_member "
                "(blueprint_id, part_id, sort_order, is_root, entry, offset_x, offset_y, offset_z, offset_o, "
                "rotation0, rotation1, rotation2, rotation3" << (extended ? ", size_override" : "") << ") VALUES ";
            for (size_t i = offset; i < end; ++i)
            {
                GobBlueprintMember const& m = members[i];
                if (i != offset)
                    oss << ',';
                oss << "(@nn_bp_id,@nn_bp_part," << m.SortOrder << ','
                    << (m.IsRoot ? 1 : 0) << ',' << m.Entry << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.OffsetX) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.OffsetY) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.OffsetZ) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.OffsetO) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.x) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.y) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.z) << ','
                    << GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.w);
                if (extended)
                    oss << ',' << GobGroupTransform::FormatSqlFloat(m.Size);
                oss << ')';
            }
            trans->Append(oss.str().c_str());
        }
    }

    void AppendPart(RoleplayDatabaseTransaction& trans, GobBlueprintPartType type,
        ObjectGuid::LowType source, std::vector<GobBlueprintMember> const& members)
    {
        trans->PAppend("INSERT INTO gameobject_blueprint_part (blueprint_id, part_type, label, source_root_guid) "
            "VALUES (@nn_bp_id, '{}', '', {})", PartTypeToSql(type), uint64(source));
        // Each multi-row insert changes LAST_INSERT_ID. Pin both parent IDs on this connection.
        trans->Append("SET @nn_bp_part = LAST_INSERT_ID()");
        AppendMemberInsertChunks(trans, members);
    }

    std::vector<GobBlueprintMember> SnapshotToMembers(GobGroupRelativeSnapshot const& snap, QuaternionData const& rootTilt)
    {
        std::vector<GobBlueprintMember> members;
        members.reserve(snap.Members.size());
        for (size_t i = 0; i < snap.Members.size(); ++i)
        {
            GobBlueprintMember row;
            row.SortOrder = uint32(i);
            row.IsRoot = (i == 0);
            row.Entry = snap.Members[i].Entry;
            if (GameObjectData const* data = sObjectMgr->GetGameObjectData(snap.Members[i].SpawnId))
                row.Size = data->size > 0.f ? data->size : -1.f;
            row.Relative = snap.Members[i].Relative;
            if (i == 0)
            {
                row.Relative.OffsetX = row.Relative.OffsetY = row.Relative.OffsetZ = 0.f;
                row.Relative.OffsetO = 0.f;
                row.Relative.RelativeRotation = rootTilt;
            }
            members.push_back(row);
        }
        return members;
    }

    GobBlueprintMember ReadMember(QueryResult const& result, bool extended)
    {
        auto const& row = *result;
        GobBlueprintMember m;
        m.Id = row["id"].GetUInt32();
        m.PartId = row["part_id"].GetUInt32();
        m.SortOrder = row["sort_order"].GetUInt32();
        m.IsRoot = row["is_root"].GetUInt8() != 0;
        m.Entry = row["entry"].GetUInt32();
        m.Size = extended ? row["size_override"].GetFloat() : -1.f;
        m.Relative.OffsetX = row["offset_x"].GetFloat();
        m.Relative.OffsetY = row["offset_y"].GetFloat();
        m.Relative.OffsetZ = row["offset_z"].GetFloat();
        m.Relative.OffsetO = row["offset_o"].GetFloat();
        m.Relative.RelativeRotation = QuaternionData(row["rotation0"].GetFloat(), row["rotation1"].GetFloat(),
            row["rotation2"].GetFloat(), row["rotation3"].GetFloat());
        return m;
    }
}

bool GobBlueprintMgr::HierarchyEnabled()
{
    static bool const enabled = sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.Hierarchy.Enable",
            sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.V2.Enable", false, true), true);
    return enabled;
}

GobBlueprintMgr& GobBlueprintMgr::Instance()
{
    static GobBlueprintMgr instance;
    return instance;
}

uint32 GobBlueprintMgr::GetAccountId(Player* player) const
{
    return player && player->GetSession() ? player->GetSession()->GetAccountId() : 0;
}

uint32 GobBlueprintMgr::GetBnetAccountId(Player* player) const
{
    return player && player->GetSession() ? player->GetSession()->GetBattlenetAccountId() : 0;
}

bool GobBlueprintMgr::HasStaffOverride(Player* player) const
{
    return player && player->GetSession()
        && player->GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_STAFF);
}

bool GobBlueprintMgr::NormalizeName(std::string& name, std::string& error) const
{
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t'))
        name.erase(name.begin());
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t'))
        name.pop_back();
    utf8truncate(name, 100);
    if (name.empty())
    {
        error = "Нужно указать имя шаблона";
        return false;
    }
    uint32 owner = 0, id = 0;
    if (HierarchyEnabled() && ParseKey(name, owner, id))
    {
        error = "Имя не должно совпадать с форматом ключа шаблона";
        return false;
    }
    return true;
}

bool GobBlueprintMgr::ParseKey(std::string const& text, uint32& ownerAccountId, uint32& blueprintId) const
{
    size_t const dash = text.find('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= text.size())
        return false;
    if (text.find('-', dash + 1) != std::string::npos)
        return false;

    std::string const left = text.substr(0, dash);
    std::string const right = text.substr(dash + 1);
    if (!IsAllDigits(left) || !IsAllDigits(right))
        return false;

    try
    {
        unsigned long long const owner = std::stoull(left);
        unsigned long long const id = std::stoull(right);
        if (!owner || !id || owner > UINT32_MAX || id > UINT32_MAX)
            return false;
        ownerAccountId = uint32(owner);
        blueprintId = uint32(id);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

std::string GobBlueprintMgr::FormatKey(uint32 ownerAccountId, uint32 blueprintId) const
{
    return Trinity::StringFormat("{}-{}", ownerAccountId, blueprintId);
}

bool GobBlueprintMgr::CanDiscover(Player* player, GobBlueprintRecord const& bp) const
{
    if (!player)
        return false;
    uint32 const accountId = GetAccountId(player);
    if (bp.OwnerAccountId == accountId)
        return true;
    if (bp.IsPublic)
        return true;
    return HasStaffOverride(player);
}

bool GobBlueprintMgr::CanSpawn(Player* player, GobBlueprintRecord const& bp) const
{
    return CanDiscover(player, bp);
}

bool GobBlueprintMgr::CanMutate(Player* player, GobBlueprintRecord const& bp) const
{
    if (!player)
        return false;
    if (bp.OwnerAccountId == GetAccountId(player))
        return true;
    return HasStaffOverride(player);
}

bool GobBlueprintMgr::CanSetPublic(Player* player, GobBlueprintRecord const& bp) const
{
    if (!CanMutate(player, bp))
        return false;
    return player->GetSession()
        && player->GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_BLUEPRINT_SET_PUBLIC);
}

void GobBlueprintMgr::FillCapabilities(Player* player, GobBlueprintRecord& bp) const
{
    bp.CanMutate = CanMutate(player, bp);
    bp.CanSetPublic = CanSetPublic(player, bp);
}

void GobBlueprintMgr::FillCapabilities(Player* player, GobBlueprintListItem& item) const
{
    GobBlueprintRecord tmp;
    tmp.Id = item.Id;
    tmp.OwnerAccountId = item.OwnerAccountId;
    tmp.IsPublic = item.IsPublic;
    item.CanMutate = CanMutate(player, tmp);
}

bool GobBlueprintMgr::LoadMembersAndParts(GobBlueprintRecord& out, std::string& error) const
{
    out.Parts.clear();
    out.Members.clear();

    if (QueryResult parts = RoleplayDatabase.PQuery(
        "SELECT id, part_type, label, source_root_guid FROM gameobject_blueprint_part "
        "WHERE blueprint_id = {} ORDER BY id ASC", out.Id))
    {
        do
        {
            Field* f = parts->Fetch();
            GobBlueprintPart part;
            part.Id = f[0].GetUInt32();
            part.Type = PartTypeFromSql(f[1].GetString());
            part.Label = f[2].GetString();
            part.SourceRootGuid = f[3].GetUInt64();
            out.Parts.push_back(std::move(part));
        } while (parts->NextRow());
    }

    if (QueryResult members = RoleplayDatabase.PQuery(
        "SELECT * FROM gameobject_blueprint_member WHERE blueprint_id = {} "
        "ORDER BY is_root DESC, sort_order ASC, id ASC", out.Id))
    {
        bool const extended = HasColumn(members, "size_override");
        if (HierarchyEnabled() && !extended)
        {
            error = "Не установлена схема связей объектов в шаблонах";
            return false;
        }
        do
        {
            GobBlueprintMember row = ReadMember(members, extended);
            if (!row.IsRoot && !row.Entry)
            {
                error = "Виртуальным может быть только центр шаблона";
                return false;
            }
            if (!ValidSize(row.Size) || (!HierarchyEnabled() && row.Size > 0.f))
            {
                error = "Проверьте масштаб объектов и настройку Roleplay.GobBlueprint.Hierarchy.Enable";
                return false;
            }
            out.Members.push_back(row);
        } while (members->NextRow());
    }

    uint32 rootCount = 0;
    for (GobBlueprintMember const& m : out.Members)
        if (m.IsRoot)
            ++rootCount;
    if (out.PhysicalMemberCount() > GOBGROUP_MAX_MEMBERS)
    {
        error = "Шаблон превышает лимит объектов";
        return false;
    }
    if (rootCount != 1)
    {
        error = Trinity::StringFormat("Шаблон {} повреждён: ожидался ровно один root, найдено {}", out.Id, rootCount);
        return false;
    }
    return true;
}

bool GobBlueprintMgr::LoadBlueprintById(uint32 blueprintId, GobBlueprintRecord& out, std::string& error) const
{
    out = {};
    QueryResult result = RoleplayDatabase.PQuery(
        "SELECT * FROM gameobject_blueprint WHERE id = {} LIMIT 1", blueprintId);
    if (!result)
    {
        error = Trinity::StringFormat("Шаблон id={} не найден", blueprintId);
        return false;
    }

    auto const& row = *result;
    out.Id = row["id"].GetUInt32();
    out.OwnerAccountId = row["owner_account_id"].GetUInt32();
    out.Name = row["name"].GetString();
    out.Description = row["description"].GetString();
    out.IsPublic = row["is_public"].GetUInt8() != 0;
    out.Deleted = row["deleted"].GetUInt8() != 0;
    if (HasColumn(result, "transform_version"))
        out.TransformVersion = GobGroupTransform::Version(row["transform_version"].GetUInt8());
    if (HasColumn(result, "revision"))
        out.Revision = row["revision"].GetUInt64();
    if ((HierarchyEnabled() && !out.Revision) || (out.TransformVersion != GobGroupTransform::Version::Legacy
        && (!HierarchyEnabled() || out.TransformVersion != GobGroupTransform::Version::Rigid)))
    {
        error = "Версия шаблона или схема БД несовместима с текущим режимом";
        return false;
    }
    if (out.Deleted)
    {
        error = Trinity::StringFormat("Шаблон «{}» удалён", out.Name);
        return false;
    }
    return LoadMembersAndParts(out, error);
}

bool GobBlueprintMgr::ResolveBlueprint(Player* player, std::string const& keyOrName, bool forMutate, bool requirePhysical,
    GobBlueprintRecord& out, std::string& error) const
{
    out = {};
    if (!player)
    {
        error = "Нужен игрок";
        return false;
    }
    if (HierarchyEnabled() && !TemplateSchemaReady)
    {
        error = "Недоступна схема шаблонов. Проверьте миграции roleplay и world.";
        return false;
    }

    uint32 keyOwner = 0;
    uint32 keyId = 0;
    if (ParseKey(keyOrName, keyOwner, keyId))
    {
        if (!LoadBlueprintById(keyId, out, error))
            return false;
        if (out.OwnerAccountId != keyOwner)
        {
            error = Trinity::StringFormat("Ключ «{}» не совпадает с владельцем шаблона", keyOrName);
            return false;
        }
    }
    else
    {
        std::string name = keyOrName;
        if (!NormalizeName(name, error))
            return false;

        uint32 const accountId = GetAccountId(player);
        std::string const escaped = EscapeSql(name);
        QueryResult result = RoleplayDatabase.PQuery(
            "SELECT id FROM gameobject_blueprint WHERE owner_account_id = {} AND name = '{}' AND deleted = 0 LIMIT 1",
            accountId, escaped);
        if (!result)
        {
            error = Trinity::StringFormat("Шаблон «{}» не найден среди ваших", name);
            return false;
        }
        if (!LoadBlueprintById(result->Fetch()[0].GetUInt32(), out, error))
            return false;
    }

    if (!CanDiscover(player, out))
    {
        error = "Нет доступа к этому шаблону";
        return false;
    }
    if (HierarchyEnabled() && WritingOwners.contains(out.OwnerAccountId))
    {
        error = "Дождитесь сохранения предыдущего шаблона владельца";
        return false;
    }
    if (forMutate && !CanMutate(player, out))
    {
        error = "Изменять шаблон может только владелец или staff";
        return false;
    }
    if (requirePhysical && out.PhysicalMemberCount() < 1)
    {
        error = Trinity::StringFormat(
            "Шаблон «{}» без физических GO (только виртуальный центр). Добавьте объекты или перезапишите из группы.",
            out.Name);
        return false;
    }

    FillCapabilities(player, out);

    if (forMutate && HasStaffOverride(player) && out.OwnerAccountId != GetAccountId(player))
    {
        sRoleplayPhaseMgr.WriteAudit(player->GetGUID().GetCounter(), GetAccountId(player),
            "gobject_blueprint_staff_mutate", 0,
            Trinity::StringFormat(R"({{"key":"{}","name":"{}"}})", out.Key(), out.Name));
    }
    return true;
}

bool GobBlueprintMgr::CaptureActiveGroup(Player* player, GobGroupRelativeSnapshot& snap, QuaternionData& rootTilt,
    std::string& error) const
{
    snap = {};
    rootTilt = IdentityQuat();

    if (!player || !player->GetSession())
    {
        error = "Нужен игрок";
        return false;
    }

    ObjectGuid::LowType const active = sGobGroupMgr.GetActiveRoot(player->GetSession()->GetAccountId());
    if (!active)
    {
        error = "Нет активной группы — сначала .gobject group use <guid> или вкладка GobGroup";
        return false;
    }
    if (sGobGroupMgr.IsBusy(active))
    {
        error = "У активной группы идёт transform — дождитесь завершения";
        return false;
    }
    if (!sGobGroupMgr.TryGetRelativeSnapshot(active, snap, error))
        return false;

    GameObjectData const* rootData = sObjectMgr->GetGameObjectData(snap.RootGuid);
    if (!rootData)
    {
        error = Trinity::StringFormat("У root {} нет GameObjectData", snap.RootGuid);
        return false;
    }

    for (GobGroupRelativeMember& member : snap.Members)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(member.SpawnId);
        if (!data || !std::isfinite(data->size) || data->id != member.Entry)
        {
            error = "Данные объекта изменились или масштаб некорректен";
            return false;
        }
        member.Relative = GobGroupTransform::ConvertRelative(member.Relative, rootData->rotation,
            GobGroupTransform::CurrentVersion(), CaptureVersion());
        auto const& rel = member.Relative;
        if (!GobGroupTransform::IsFinite(Position(rel.OffsetX, rel.OffsetY, rel.OffsetZ, rel.OffsetO))
            || !GobGroupTransform::IsFinite(rel.RelativeRotation))
        {
            error = "Некорректное положение объекта в группе";
            return false;
        }
    }

    float const rootO = rootData->spawnPoint.GetOrientation();
    rootTilt = GobGroupTransform::ComputeRelativeRotation(rootData->rotation, GobGroupTransform::YawQuat(rootO), CaptureVersion());
    if (!GobGroupTransform::IsFinite(rootTilt))
    {
        error = "Некорректный tilt корня активной группы";
        return false;
    }

    if (!snap.Members.empty())
    {
        snap.Members[0].Relative.OffsetX = 0.f;
        snap.Members[0].Relative.OffsetY = 0.f;
        snap.Members[0].Relative.OffsetZ = 0.f;
        snap.Members[0].Relative.OffsetO = 0.f;
        // Keep root tilt in RelativeRotation (do NOT force identity).
        snap.Members[0].Relative.RelativeRotation = rootTilt;
    }
    return true;
}

void GobBlueprintMgr::PollTemplateWrites()
{
    if (!HierarchyEnabled())
        return;

    // Unknown column errors are fatal in MySQLConnection. Probe once without referencing
    // any extended columns directly, including on an empty pre-migration installation.
    static bool checked = false;
    if (!checked)
    {
        checked = true;
        TemplateChecks.AddCallback(RoleplayDatabase.AsyncQuery(
            "SELECT column_name FROM information_schema.columns WHERE table_schema=DATABASE() AND "
            "((table_name='gameobject_blueprint' AND column_name IN ('revision','transform_version','active_name')) "
            "OR (table_name='gameobject_blueprint_member' AND column_name='size_override'))").WithCallback(
            [](QueryResult result)
            {
                TemplateSchemaReady = result && result->GetRowCount() == 4;
                if (!TemplateSchemaReady)
                    TC_LOG_ERROR("scripts", "GobBlueprint hierarchy writes disabled: check Roleplay migration 2026_12_26_20_gobblueprint_hierarchy.sql");
            }));
    }
    TemplateCommits.ProcessReadyCallbacks();
    TemplateChecks.ProcessReadyCallbacks();
}

bool GobBlueprintMgr::SubmitTemplateWrite(Player* player, GobBlueprintRecord const& bp, RoleplayDatabaseTransaction trans,
    std::string verb, bool silent, std::string& error)
{
    if (!HierarchyEnabled())
    {
        RoleplayDatabase.DirectCommitTransaction(trans);
        // DirectCommitTransaction returns void. A replacement must have a fresh base part even
        // when the old and new compositions have exactly the same number of rows.
        if (verb == "new" || verb == "update")
        {
            QueryResult result = RoleplayDatabase.PQuery(
                "SELECT p.id FROM gameobject_blueprint b JOIN gameobject_blueprint_part p ON p.blueprint_id=b.id "
                "WHERE b.owner_account_id={} AND b.name='{}' AND b.deleted=0 AND p.part_type='base' LIMIT 1",
                bp.OwnerAccountId, EscapeSql(bp.Name));
            if (!result || std::any_of(bp.Parts.begin(), bp.Parts.end(), [&](GobBlueprintPart const& part)
                { return part.Id == result->Fetch()[0].GetUInt32(); }))
            {
                error = "Не удалось подтвердить запись состава шаблона";
                return false;
            }
        }
        return true;
    }

    if (!TemplateSchemaReady)
    {
        error = "Недоступна схема шаблонов. Проверьте миграции roleplay и world.";
        return false;
    }
    uint32 const owner = bp.OwnerAccountId;
    if (!WritingOwners.insert(owner).second)
    {
        error = "Дождитесь сохранения предыдущего шаблона владельца";
        return false;
    }

    // Do not retain a player or session across either asynchronous boundary.
    ObjectGuid const guid = player->GetGUID();
    GobGroupProtocol::SendBlueprintResult(player, verb, "queued", bp.Id ? bp.Key() : bp.Name);
    auto finish = [this, guid, login = player->GetInGameTime(), owner, verb, silent, revision = bp.Revision + 1](QueryResult result)
    {
        WritingOwners.erase(owner);
        Player* actor = ObjectAccessor::FindPlayer(guid);
        if (!actor || !actor->GetSession() || actor->GetInGameTime() != login)
            return;
        auto reject = [&]()
        {
            std::string const message = "Запись не подтверждена. Обновите список шаблонов перед повтором.";
            if (!silent)
                ChatHandler(actor->GetSession()).SendSysMessage(message.c_str());
            GobGroupProtocol::SendBlueprintResult(actor, verb, "error", message);
        };
        if (!result || (*result)["revision"].GetUInt64() != revision
            || ((*result)["deleted"].GetUInt8() != 0) != (verb == "delete"))
            return reject();

        GobBlueprintRecord record;
        record.Id = (*result)["blueprint_id"].GetUInt32();
        record.OwnerAccountId = owner;
        record.Name = (*result)["name"].GetString();
        record.Description = (*result)["description"].GetString();
        record.IsPublic = (*result)["is_public"].GetUInt8() != 0;
        record.TransformVersion = GobGroupTransform::Version((*result)["transform_version"].GetUInt8());
        record.Revision = revision;
        if (!CanDiscover(actor, record))
            return reject();
        FillCapabilities(actor, record);
        std::unordered_set<uint32> seenParts;
        do
        {
            GobBlueprintMember const member = ReadMember(result, true);
            record.Members.push_back(member);
            if (seenParts.insert(member.PartId).second)
                record.Parts.push_back({ member.PartId, PartTypeFromSql((*result)["part_type"].GetString()),
                    (*result)["label"].GetString(), (*result)["source_root_guid"].GetUInt64() });
        } while (result->NextRow());

        std::string detail = record.Key();
        if (verb == "new" || verb == "update")
            detail += ":" + std::to_string(record.PhysicalMemberCount());
        else if (verb == "set-public")
            detail += record.IsPublic ? ":1" : ":0";
        else if (verb == "rename")
            detail += "->" + record.Name;
        if (!silent)
            ChatHandler(actor->GetSession()).PSendSysMessage("Шаблон %s: изменения сохранены.", record.Key().c_str());
        GobGroupProtocol::SendBlueprintResult(actor, verb, "ok", detail);
        if (verb != "delete")
            GobGroupProtocol::SendBlueprintInfo(actor, record);
    };

    std::string const predicate = bp.Id ? Trinity::StringFormat("b.id={}", bp.Id)
        : Trinity::StringFormat("b.name='{}' AND b.deleted=0", EscapeSql(bp.Name));
    std::string const query = Trinity::StringFormat(
        "SELECT m.*, b.name, b.description, b.is_public, b.deleted, b.revision, b.transform_version, "
        "p.part_type, p.label, p.source_root_guid FROM gameobject_blueprint b "
        "JOIN gameobject_blueprint_member m ON m.blueprint_id=b.id "
        "JOIN gameobject_blueprint_part p ON p.id=m.part_id AND p.blueprint_id=b.id "
        "WHERE b.owner_account_id={} AND {} ORDER BY m.is_root DESC,m.sort_order,m.id", owner, predicate);
    TemplateCommits.AddCallback(RoleplayDatabase.AsyncCommitTransaction(trans)).AfterComplete(
        [finish, query](bool ok)
        {
            if (!ok)
                return finish(nullptr);
            TemplateChecks.AddCallback(RoleplayDatabase.AsyncQuery(query.c_str()).WithCallback(finish));
        });
    return true;
}

bool GobBlueprintMgr::HasBusySpawn(uint32 accountId) const
{
    auto it = _spawnJobs.find(accountId);
    if (it == _spawnJobs.end() || !it->second)
        return false;
    SpawnPhase const phase = it->second->Phase;
    return phase == SpawnPhase::WorldPending
        || phase == SpawnPhase::RoleplayPending
        || phase == SpawnPhase::RoleplayWriting
        || phase == SpawnPhase::RuntimePending
        || phase == SpawnPhase::Compensating
        || phase == SpawnPhase::Reconcile;
}

bool GobBlueprintMgr::List(Player* player, GobBlueprintListScope scope, std::string const& filter,
    std::vector<GobBlueprintListItem>& out, std::string& error)
{
    out.clear();
    if (!player)
    {
        error = "Нужен игрок";
        return false;
    }

    uint32 const accountId = GetAccountId(player);
    bool const staff = HasStaffOverride(player);
    std::string like = filter;
    utf8truncate(like, 100);
    std::string const escaped = EscapeSql(like);

    std::string where;
    switch (scope)
    {
        case GobBlueprintListScope::Mine:
            where = Trinity::StringFormat("b.owner_account_id = {} AND b.deleted = 0", accountId);
            break;
        case GobBlueprintListScope::Public:
            where = "b.is_public = 1 AND b.deleted = 0";
            break;
        case GobBlueprintListScope::All:
            if (staff)
                where = "b.deleted = 0";
            else
                where = Trinity::StringFormat(
                    "b.deleted = 0 AND (b.owner_account_id = {} OR b.is_public = 1)", accountId);
            break;
    }

    if (!like.empty())
        where += Trinity::StringFormat(" AND b.name LIKE '%{}%'", escaped);

    QueryResult result = RoleplayDatabase.PQuery(
        "SELECT b.id, b.owner_account_id, b.name, b.description, b.is_public, "
        "COALESCE(SUM(CASE WHEN m.entry <> 0 THEN 1 ELSE 0 END), 0) "
        "FROM gameobject_blueprint b "
        "LEFT JOIN gameobject_blueprint_member m ON m.blueprint_id = b.id "
        "WHERE {} "
        "GROUP BY b.id, b.owner_account_id, b.name, b.description, b.is_public "
        "ORDER BY b.name ASC",
        where);

    if (!result)
        return true;

    do
    {
        Field* f = result->Fetch();
        GobBlueprintListItem item;
        item.Id = f[0].GetUInt32();
        item.OwnerAccountId = f[1].GetUInt32();
        item.Name = f[2].GetString();
        item.Description = f[3].GetString();
        item.IsPublic = f[4].GetUInt8() != 0;
        item.MemberCount = f[5].GetUInt32();

        GobBlueprintRecord acl;
        acl.Id = item.Id;
        acl.OwnerAccountId = item.OwnerAccountId;
        acl.IsPublic = item.IsPublic;
        if (!CanDiscover(player, acl))
            continue;

        FillCapabilities(player, item);
        out.push_back(std::move(item));
    } while (result->NextRow());
    return true;
}

bool GobBlueprintMgr::Info(Player* player, std::string const& keyOrName, GobBlueprintRecord& out, std::string& error)
{
    return ResolveBlueprint(player, keyOrName, false, false, out, error);
}

bool GobBlueprintMgr::NewFromActiveGroup(Player* player, std::string const& name, std::string& error, bool silent)
{
    if (!player)
    {
        error = "Нужен игрок";
        return false;
    }

    std::string normalized = name;
    if (!NormalizeName(normalized, error))
        return false;

    GobGroupRelativeSnapshot snap;
    QuaternionData rootTilt;
    if (!CaptureActiveGroup(player, snap, rootTilt, error))
        return false;
    if (snap.Members.empty())
    {
        error = "Активная группа пуста — нечего сохранять в шаблон";
        return false;
    }
    if (snap.Members.size() > GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Активная группа превышает лимит шаблона ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    uint32 const owner = GetAccountId(player);
    std::string const escaped = EscapeSql(normalized);
    if (!HierarchyEnabled() && RoleplayDatabase.PQuery(
        "SELECT id FROM gameobject_blueprint WHERE owner_account_id = {} AND name = '{}' AND deleted = 0 LIMIT 1",
        owner, escaped))
    {
        error = Trinity::StringFormat("Шаблон «{}» уже существует", normalized);
        return false;
    }

    std::vector<GobBlueprintMember> const members = SnapshotToMembers(snap, rootTilt);

    GobBlueprintRecord bp;
    bp.OwnerAccountId = owner;
    bp.Name = normalized;
    RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
    trans->RequireSession();
    trans->PAppend("INSERT INTO gameobject_blueprint (owner_account_id, name, description, is_public, deleted{}) "
        "VALUES ({}, '{}', '', 0, 0{})", HierarchyEnabled() ? ", transform_version" : "", owner, escaped,
        HierarchyEnabled() ? ", 2" : "");
    trans->Append("SET @nn_bp_id = LAST_INSERT_ID()");
    AppendPart(trans, GobBlueprintPartType::Base, snap.RootGuid, members);
    return SubmitTemplateWrite(player, bp, trans, "new", silent, error);
}

bool GobBlueprintMgr::UpdateFromActiveGroup(Player* player, std::string const& keyOrName, std::string& error, bool silent)
{
    if (!player)
    {
        error = "Нужен игрок";
        return false;
    }

    GobBlueprintRecord existing;
    if (!ResolveBlueprint(player, keyOrName, true, false, existing, error))
        return false;

    GobGroupRelativeSnapshot snap;
    QuaternionData rootTilt;
    if (!CaptureActiveGroup(player, snap, rootTilt, error))
        return false;
    if (snap.Members.empty())
    {
        error = "Активная группа пуста — нечего записывать в шаблон";
        return false;
    }
    if (snap.Members.size() > GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Активная группа превышает лимит шаблона ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    std::vector<GobBlueprintMember> const members = SnapshotToMembers(snap, rootTilt);
    RoleplayDatabaseTransaction trans = BeginEdit(existing);
    trans->PAppend("DELETE FROM gameobject_blueprint_member WHERE blueprint_id = {}", existing.Id);
    trans->PAppend("DELETE FROM gameobject_blueprint_part WHERE blueprint_id = {}", existing.Id);
    AppendPart(trans, GobBlueprintPartType::Base, snap.RootGuid, members);
    trans->PAppend("UPDATE gameobject_blueprint SET updated_at = CURRENT_TIMESTAMP{} WHERE id = {}",
        HierarchyEnabled() ? ", transform_version = 2" : "", existing.Id);
    return SubmitTemplateWrite(player, existing, trans, "update", silent, error);
}

bool GobBlueprintMgr::Delete(Player* player, std::string const& keyOrName, std::string& error, bool silent)
{
    GobBlueprintRecord existing;
    if (!ResolveBlueprint(player, keyOrName, true, false, existing, error))
        return false;

    auto trans = BeginEdit(existing);
    trans->PAppend("UPDATE gameobject_blueprint SET deleted = 1 WHERE id = {}", existing.Id);
    return SubmitTemplateWrite(player, existing, trans, "delete", silent, error);
}

bool GobBlueprintMgr::Rename(Player* player, std::string const& keyOrName, std::string const& newName, std::string& error, bool silent)
{
    GobBlueprintRecord existing;
    if (!ResolveBlueprint(player, keyOrName, true, false, existing, error))
        return false;

    std::string normalized = newName;
    if (!NormalizeName(normalized, error))
        return false;
    if (normalized == existing.Name)
    {
        error = "У шаблона уже это имя";
        return false;
    }

    std::string const escapedNew = EscapeSql(normalized);
    if (RoleplayDatabase.PQuery(
        "SELECT id FROM gameobject_blueprint WHERE owner_account_id = {} AND name = '{}' AND deleted = 0 AND id <> {} LIMIT 1",
        existing.OwnerAccountId, escapedNew, existing.Id))
    {
        error = Trinity::StringFormat("Шаблон «{}» уже существует у этого владельца", normalized);
        return false;
    }

    auto trans = BeginEdit(existing);
    trans->PAppend(
        "UPDATE gameobject_blueprint SET name = '{}' WHERE id = {}",
        escapedNew, existing.Id);
    return SubmitTemplateWrite(player, existing, trans, "rename", silent, error);
}

bool GobBlueprintMgr::SetPublic(Player* player, std::string const& keyOrName, bool isPublic, std::string& error, bool silent)
{
    GobBlueprintRecord existing;
    if (!ResolveBlueprint(player, keyOrName, true, false, existing, error))
        return false;
    if (!CanSetPublic(player, existing))
    {
        error = "Недостаточно прав для смены публичности шаблона";
        return false;
    }

    auto trans = BeginEdit(existing);
    trans->PAppend(
        "UPDATE gameobject_blueprint SET is_public = {} WHERE id = {}",
        isPublic ? 1 : 0, existing.Id);
    return SubmitTemplateWrite(player, existing, trans, "set-public", silent, error);
}

bool GobBlueprintMgr::MemberAddObject(Player* player, std::string const& keyOrName,
    ObjectGuid::LowType anchorGroupGuid, ObjectGuid::LowType objectGuid, std::string& error, bool silent)
{
    if (RpsCollection::Spawn::Bound(objectGuid))
    {
        error = "GO из коллекции декора нельзя добавить в шаблон.";
        return false;
    }

    if (RpsCollection::GoLock::Busy(objectGuid))
    {
        error = "Объект открыт в редакторе участка.";
        return false;
    }

    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;
    if (bp.PhysicalMemberCount() >= GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Достигнут лимит физических GO ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    ObjectGuid::LowType const anchorRoot = sGobGroupMgr.FindRootGuid(anchorGroupGuid);
    if (!anchorRoot)
    {
        error = Trinity::StringFormat("Опорная группа {} не найдена", anchorGroupGuid);
        return false;
    }
    if (sGobGroupMgr.IsBusy(anchorRoot))
    {
        error = "Опорная группа занята transform";
        return false;
    }

    GameObjectData const* anchorData = sObjectMgr->GetGameObjectData(anchorRoot);
    GameObjectData const* objectData = sObjectMgr->GetGameObjectData(objectGuid);
    if (!anchorData || !objectData)
    {
        error = "Нет GameObjectData для опоры или объекта";
        return false;
    }
    if (anchorData->mapId != objectData->mapId)
    {
        error = "Объект и опорная группа должны быть на одной карте";
        return false;
    }
    if (!ValidateEntry(objectData->id, error))
        return false;

    uint64 const anchorPhase = sRoleplayPhaseMgr.GetSpawnPhaseId(
        RoleplayPhaseSpawnType::GameObject, anchorRoot, anchorData->mapId);
    uint64 const objectPhase = sRoleplayPhaseMgr.GetSpawnPhaseId(
        RoleplayPhaseSpawnType::GameObject, objectGuid, objectData->mapId);
    if (anchorPhase != objectPhase)
    {
        error = "Объект и опорная группа должны быть в одной RP-фазе";
        return false;
    }

    MemberRelativeTransform rel = GobGroupTransform::ComputeRelative(
        anchorData->spawnPoint, anchorData->rotation, objectData->spawnPoint, objectData->rotation, bp.TransformVersion);
    if (!GobGroupTransform::IsFinite(Position(rel.OffsetX, rel.OffsetY, rel.OffsetZ, rel.OffsetO))
        || !GobGroupTransform::IsFinite(rel.RelativeRotation))
    {
        error = "Не удалось вычислить relative для объекта";
        return false;
    }

    uint32 sortOrder = 0;
    for (GobBlueprintMember const& m : bp.Members)
        sortOrder = std::max(sortOrder, m.SortOrder + 1);

    if (!std::isfinite(objectData->size))
    {
        error = "Некорректный масштаб объекта";
        return false;
    }
    GobBlueprintMember row;
    row.SortOrder = sortOrder;
    row.Entry = objectData->id;
    row.Size = objectData->size > 0.f ? objectData->size : -1.f;
    row.Relative = rel;
    auto trans = BeginEdit(bp);
    AppendPart(trans, GobBlueprintPartType::Object, objectGuid, { row });
    return SubmitTemplateWrite(player, bp, trans, "member-add", silent, error);
}

bool GobBlueprintMgr::MemberAddGroup(Player* player, std::string const& keyOrName,
    ObjectGuid::LowType anchorGroupGuid, ObjectGuid::LowType groupGuid, std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;

    ObjectGuid::LowType const anchorRoot = sGobGroupMgr.FindRootGuid(anchorGroupGuid);
    ObjectGuid::LowType const addRoot = sGobGroupMgr.FindRootGuid(groupGuid);
    if (!anchorRoot || !addRoot)
    {
        error = "Опорная или добавляемая группа не найдена";
        return false;
    }
    if (anchorRoot == addRoot)
    {
        error = "Нельзя добавить опорную группу саму в себя";
        return false;
    }
    if (sGobGroupMgr.IsBusy(anchorRoot) || sGobGroupMgr.IsBusy(addRoot))
    {
        error = "Группа занята transform";
        return false;
    }

    GobGroupRelativeSnapshot addSnap;
    if (!sGobGroupMgr.TryGetRelativeSnapshot(addRoot, addSnap, error))
        return false;

    GameObjectData const* anchorData = sObjectMgr->GetGameObjectData(anchorRoot);
    if (!anchorData)
    {
        error = "Нет GameObjectData у опорного root";
        return false;
    }

    uint32 const incoming = uint32(addSnap.Members.size());
    if (bp.PhysicalMemberCount() + incoming > GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Добавление группы превысит лимит физических GO ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    uint64 const anchorPhase = sRoleplayPhaseMgr.GetSpawnPhaseId(
        RoleplayPhaseSpawnType::GameObject, anchorRoot, anchorData->mapId);

    std::vector<GobBlueprintMember> toInsert;
    toInsert.reserve(addSnap.Members.size());
    uint32 sortOrder = 0;
    for (GobBlueprintMember const& m : bp.Members)
        sortOrder = std::max(sortOrder, m.SortOrder + 1);

    for (GobGroupRelativeMember const& src : addSnap.Members)
    {
        GameObjectData const* data = sObjectMgr->GetGameObjectData(src.SpawnId);
        if (!data)
        {
            error = Trinity::StringFormat("Нет GameObjectData у member {}", src.SpawnId);
            return false;
        }
        if (data->mapId != anchorData->mapId)
        {
            error = "Члены добавляемой группы должны быть на карте опоры";
            return false;
        }
        uint64 const memberPhase = sRoleplayPhaseMgr.GetSpawnPhaseId(
            RoleplayPhaseSpawnType::GameObject, src.SpawnId, data->mapId);
        if (memberPhase != anchorPhase)
        {
            error = "Члены добавляемой группы должны быть в той же RP-фазе";
            return false;
        }
        if (!ValidateEntry(data->id, error))
            return false;

        GobBlueprintMember row;
        row.SortOrder = sortOrder++;
        row.IsRoot = false;
        row.Entry = data->id;
        if (!std::isfinite(data->size))
        {
            error = "Некорректный масштаб объекта группы";
            return false;
        }
        row.Size = data->size > 0.f ? data->size : -1.f;
        row.Relative = GobGroupTransform::ComputeRelative(
            anchorData->spawnPoint, anchorData->rotation, data->spawnPoint, data->rotation, bp.TransformVersion);
        if (!GobGroupTransform::IsFinite(Position(row.Relative.OffsetX, row.Relative.OffsetY, row.Relative.OffsetZ, row.Relative.OffsetO))
            || !GobGroupTransform::IsFinite(row.Relative.RelativeRotation))
        {
            error = "Не удалось вычислить relative для member группы";
            return false;
        }
        toInsert.push_back(row);
    }

    auto trans = BeginEdit(bp);
    AppendPart(trans, GobBlueprintPartType::Group, addRoot, toInsert);
    return SubmitTemplateWrite(player, bp, trans, "member-add", silent, error);
}

bool GobBlueprintMgr::MemberRemoveObject(Player* player, std::string const& keyOrName, uint32 memberId, std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;

    GobBlueprintMember const* target = nullptr;
    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.Id == memberId)
        {
            target = &m;
            break;
        }
    }
    if (!target)
    {
        error = Trinity::StringFormat("Member id={} не найден в шаблоне", memberId);
        return false;
    }

    if (target->IsRoot && target->Entry == 0)
    {
        error = "Нельзя удалить виртуальный центр шаблона";
        return false;
    }

    auto trans = BeginEdit(bp);
    if (target->IsRoot)
    {
        trans->PAppend("UPDATE gameobject_blueprint_member SET entry = 0{} WHERE id = {} AND blueprint_id = {}",
            HierarchyEnabled() ? ", size_override = -1" : "", memberId, bp.Id);
    }
    else
    {
        trans->PAppend("DELETE FROM gameobject_blueprint_member WHERE id = {} AND blueprint_id = {}", memberId, bp.Id);
        trans->PAppend("DELETE FROM gameobject_blueprint_part WHERE id = {} AND blueprint_id = {} AND part_type <> 'base' "
            "AND NOT EXISTS (SELECT 1 FROM gameobject_blueprint_member WHERE part_id = {})", target->PartId, bp.Id, target->PartId);
    }
    return SubmitTemplateWrite(player, bp, trans, "member-remove", silent, error);
}

bool GobBlueprintMgr::MemberRemoveGroup(Player* player, std::string const& keyOrName, uint32 partId, std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;

    GobBlueprintPart const* part = nullptr;
    for (GobBlueprintPart const& p : bp.Parts)
    {
        if (p.Id == partId)
        {
            part = &p;
            break;
        }
    }
    if (!part)
    {
        error = Trinity::StringFormat("Part id={} не найден", partId);
        return false;
    }
    if (part->Type != GobBlueprintPartType::Group)
    {
        error = "Удалять можно только part типа group";
        return false;
    }

    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.PartId == partId && m.IsRoot)
        {
            error = "Нельзя удалить part, содержащий root шаблона";
            return false;
        }
    }

    auto trans = BeginEdit(bp);
    trans->PAppend(
        "DELETE FROM gameobject_blueprint_member WHERE blueprint_id = {} AND part_id = {}",
        bp.Id, partId);
    trans->PAppend(
        "DELETE FROM gameobject_blueprint_part WHERE blueprint_id = {} AND id = {}",
        bp.Id, partId);
    return SubmitTemplateWrite(player, bp, trans, "member-remove", silent, error);
}

bool GobBlueprintMgr::MemberReplace(Player* player, std::string const& keyOrName, uint32 memberId, uint32 newEntry,
    std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;
    if (!ValidateEntry(newEntry, error))
        return false;

    GobBlueprintMember const* target = nullptr;
    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.Id == memberId)
        {
            target = &m;
            break;
        }
    }
    if (!target)
    {
        error = Trinity::StringFormat("Member id={} не найден", memberId);
        return false;
    }
    if (target->Entry == 0)
    {
        error = "Нельзя заменить entry у виртуального центра — используйте setroot/setcenter";
        return false;
    }

    auto trans = BeginEdit(bp);
    trans->PAppend(
        "UPDATE gameobject_blueprint_member SET entry = {} WHERE id = {} AND blueprint_id = {}",
        newEntry, memberId, bp.Id);
    return SubmitTemplateWrite(player, bp, trans, "member-replace", silent, error);
}

bool GobBlueprintMgr::MemberSetRoot(Player* player, std::string const& keyOrName, uint32 memberId, std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;

    size_t newRootIdx = bp.Members.size();
    for (size_t i = 0; i < bp.Members.size(); ++i)
    {
        if (bp.Members[i].Id == memberId)
        {
            newRootIdx = i;
            break;
        }
    }
    if (newRootIdx >= bp.Members.size())
    {
        error = Trinity::StringFormat("Member id={} не найден", memberId);
        return false;
    }
    if (bp.Members[newRootIdx].Entry == 0)
    {
        error = "Корнем может стать только физический member";
        return false;
    }
    if (bp.Members[newRootIdx].IsRoot)
    {
        error = "Объект уже выбран корнем";
        return false;
    }

    std::vector<SynthPose> poses = SynthesizeWorldPoses(bp.Members, bp.TransformVersion);
    if (poses.size() != bp.Members.size())
    {
        error = "Не удалось синтезировать world-pose состава";
        return false;
    }

    SynthPose const& newCenter = poses[newRootIdx];
    QuaternionData const newTilt = GobGroupTransform::ComputeRelativeRotation(
        newCenter.Rot, GobGroupTransform::YawQuat(newCenter.Pos.GetOrientation()), bp.TransformVersion);

    std::vector<GobBlueprintMember> rebuilt;
    rebuilt.reserve(bp.Members.size());
    uint32 sort = 1;
    for (size_t i = 0; i < bp.Members.size(); ++i)
    {
        GobBlueprintMember const& src = bp.Members[i];
        // Drop previous virtual center — new physical root becomes the sole root.
        if (src.IsRoot && src.Entry == 0)
            continue;

        GobBlueprintMember row = src;
        if (i == newRootIdx)
        {
            row.IsRoot = true;
            row.SortOrder = 0;
            row.Relative = IdentityRelative();
            row.Relative.RelativeRotation = newTilt;
        }
        else
        {
            row.IsRoot = false;
            row.SortOrder = sort++;
            row.Relative = GobGroupTransform::ComputeRelative(
                newCenter.Pos, newCenter.Rot, poses[i].Pos, poses[i].Rot, bp.TransformVersion);
        }
        rebuilt.push_back(row);
    }

    auto trans = BeginEdit(bp);
    trans->PAppend(
        "UPDATE gameobject_blueprint_member SET sort_order = sort_order + 100000 WHERE blueprint_id = {}",
        bp.Id);
    for (GobBlueprintMember const& m : rebuilt)
    {
        trans->PAppend(
            "UPDATE gameobject_blueprint_member SET sort_order = {}, is_root = {}, "
            "offset_x = {}, offset_y = {}, offset_z = {}, offset_o = {}, "
            "rotation0 = {}, rotation1 = {}, rotation2 = {}, rotation3 = {} "
            "WHERE id = {} AND blueprint_id = {}",
            m.SortOrder, m.IsRoot ? 1 : 0,
            GobGroupTransform::FormatSqlFloat(m.Relative.OffsetX),
            GobGroupTransform::FormatSqlFloat(m.Relative.OffsetY),
            GobGroupTransform::FormatSqlFloat(m.Relative.OffsetZ),
            GobGroupTransform::FormatSqlFloat(m.Relative.OffsetO),
            GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.x),
            GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.y),
            GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.z),
            GobGroupTransform::FormatSqlFloat(m.Relative.RelativeRotation.w),
            m.Id, bp.Id);
    }
    // Remove old virtual center if it was skipped from rebuilt.
    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.IsRoot && m.Entry == 0)
            trans->PAppend("DELETE FROM gameobject_blueprint_member WHERE id = {} AND blueprint_id = {}", m.Id, bp.Id);
    }
    return SubmitTemplateWrite(player, bp, trans, "member-setroot", silent, error);
}

bool GobBlueprintMgr::MemberSetCenter(Player* player, std::string const& keyOrName, bool fromPlayerPose, std::string& error, bool silent)
{
    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, true, false, bp, error))
        return false;
    if (bp.Members.empty())
    {
        error = "Шаблон пуст";
        return false;
    }

    GobBlueprintMember* root = nullptr;
    for (GobBlueprintMember& m : bp.Members)
    {
        if (m.IsRoot)
        {
            root = &m;
            break;
        }
    }
    if (!root)
    {
        error = "В шаблоне нет root";
        return false;
    }

    if (!fromPlayerPose)
    {
        if (!HierarchyEnabled() || !root->Entry)
        {
            error = "Выберите корневой объект и включите поддержку иерархии шаблонов";
            return false;
        }

        // Keep the original root, including its part, ID and size. Only the pivot is new.
        uint32 next = 0;
        for (auto const& member : bp.Members)
            next = std::max(next, member.SortOrder + 1);
        auto trans = BeginEdit(bp);
        trans->PAppend("UPDATE gameobject_blueprint_member SET is_root=0, sort_order={}, "
            "offset_x=0,offset_y=0,offset_z=0,offset_o=0,rotation0=0,rotation1=0,rotation2=0,rotation3=1 "
            "WHERE blueprint_id={} AND id={}", next, bp.Id, root->Id);
        GobBlueprintMember center;
        center.IsRoot = true;
        center.Relative = root->Relative;
        trans->PAppend("SET @nn_bp_part = {}", root->PartId);
        AppendMemberInsertChunks(trans, { center });
        return SubmitTemplateWrite(player, bp, trans, "member-setcenter", silent, error);
    }

    if (!player)
    {
        error = "Нужен игрок";
        return false;
    }

    GobGroupRelativeSnapshot snap;
    QuaternionData activeTilt;
    if (!CaptureActiveGroup(player, snap, activeTilt, error))
        return false;

    GameObjectData const* activeRootData = sObjectMgr->GetGameObjectData(snap.RootGuid);
    if (!activeRootData)
    {
        error = "Нет GameObjectData у активной группы";
        return false;
    }

    // Current blueprint center world pose = active group root (anchor of the template in world).
    Position const oldCenterPos = activeRootData->spawnPoint;
    QuaternionData const oldCenterRot = activeRootData->rotation;

    // New virtual center at player with identity tilt.
    Position const newCenterPos = *player;
    QuaternionData const newCenterRot = GobGroupTransform::YawQuat(player->GetOrientation());

    uint32 const oldRootEntry = root->Entry;
    uint32 const oldRootPartId = root->PartId;
    MemberRelativeTransform demotedRel;
    bool const demotePhysicalRoot = oldRootEntry != 0;
    if (demotePhysicalRoot)
        demotedRel = GobGroupTransform::ComputeRelative(newCenterPos, newCenterRot, oldCenterPos, oldCenterRot, bp.TransformVersion);

    auto trans = BeginEdit(bp);
    trans->PAppend(
        "UPDATE gameobject_blueprint_member SET sort_order = sort_order + 100000 WHERE blueprint_id = {}",
        bp.Id);

    // Existing root row becomes virtual center at player (identity tilt).
    trans->PAppend(
        "UPDATE gameobject_blueprint_member SET entry = 0, sort_order = 0, is_root = 1{}, "
        "offset_x = 0, offset_y = 0, offset_z = 0, offset_o = 0, "
        "rotation0 = 0, rotation1 = 0, rotation2 = 0, rotation3 = 1 "
        "WHERE id = {} AND blueprint_id = {}",
        HierarchyEnabled() ? ", size_override = -1" : "", root->Id, bp.Id);

    uint32 sort = 1;
    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.IsRoot || m.Entry == 0)
            continue;

        Position const memberPos = MemberWorldPos(oldCenterPos, oldCenterRot, m.Relative);
        QuaternionData const memberRot = MemberWorldRot(oldCenterRot, m.Relative, bp.TransformVersion);
        MemberRelativeTransform const rel = GobGroupTransform::ComputeRelative(
            newCenterPos, newCenterRot, memberPos, memberRot, bp.TransformVersion);

        trans->PAppend(
            "UPDATE gameobject_blueprint_member SET sort_order = {}, is_root = 0, "
            "offset_x = {}, offset_y = {}, offset_z = {}, offset_o = {}, "
            "rotation0 = {}, rotation1 = {}, rotation2 = {}, rotation3 = {} "
            "WHERE id = {} AND blueprint_id = {}",
            sort++,
            GobGroupTransform::FormatSqlFloat(rel.OffsetX),
            GobGroupTransform::FormatSqlFloat(rel.OffsetY),
            GobGroupTransform::FormatSqlFloat(rel.OffsetZ),
            GobGroupTransform::FormatSqlFloat(rel.OffsetO),
            GobGroupTransform::FormatSqlFloat(rel.RelativeRotation.x),
            GobGroupTransform::FormatSqlFloat(rel.RelativeRotation.y),
            GobGroupTransform::FormatSqlFloat(rel.RelativeRotation.z),
            GobGroupTransform::FormatSqlFloat(rel.RelativeRotation.w),
            m.Id, bp.Id);
    }

    if (demotePhysicalRoot)
    {
        GobBlueprintMember former;
        former.Entry = oldRootEntry;
        former.Size = root->Size;
        former.SortOrder = sort;
        former.Relative = demotedRel;
        trans->PAppend("SET @nn_bp_part = {}", oldRootPartId);
        AppendMemberInsertChunks(trans, { former });
    }
    return SubmitTemplateWrite(player, bp, trans, "member-setcenter", silent, error);
}

bool GobBlueprintMgr::Spawn(Player* player, std::string const& keyOrName, std::string& error)
{
    if (!player || !player->GetSession() || !player->GetMap())
    {
        error = "Нужен игрок";
        return false;
    }

    if (sGobGroupMgr.MaintenancePending())
    {
        error = "Дождитесь завершения обслуживания групп объектов.";
        return false;
    }

    uint32 const accountId = player->GetSession()->GetAccountId();
    if (HierarchyEnabled())
    {
        error = GobBlueprintLedger::Blocked(accountId);
        if (!error.empty())
            return false;
    }
    {
        std::scoped_lock lock(_mutex);
        if (HasBusySpawn(accountId))
        {
            SpawnJob const& job = *_spawnJobs.at(accountId);
            error = job.Phase == SpawnPhase::Reconcile ? job.Error : "Для этого аккаунта уже идёт постановка шаблона";
            return false;
        }
    }

    GobBlueprintRecord bp;
    if (!ResolveBlueprint(player, keyOrName, false, true, bp, error))
        return false;
    if (!CanSpawn(player, bp))
    {
        error = "Нет прав на постановку этого шаблона";
        return false;
    }
    if (bp.PhysicalMemberCount() < 1)
    {
        error = "В шаблоне нет физических GO";
        return false;
    }
    if (bp.PhysicalMemberCount() > GOBGROUP_MAX_MEMBERS)
    {
        error = Trinity::StringFormat("Шаблон превышает лимит ({})", GOBGROUP_MAX_MEMBERS);
        return false;
    }

    if (player->GetActivePropertyId())
    {
        error = "В доме нельзя размещать шаблоны постоянных объектов мира.";
        return false;
    }

    auto const creator = sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());
    uint64 const phaseId = creator.PhaseId;
    if (!creator.LayerMask)
    {
        error = "Нельзя поставить шаблон без активного слоя.";
        return false;
    }
    bool const staffAccess = player->GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES);
    bool const serverStaff = sRoleplayPhaseMgr.CanMutateCommonWorld(player->GetSession()->GetSecurity());
    if (!phaseId && !serverStaff)
    {
        error = "Постоянные объекты в общем мире может ставить только GM1+";
        return false;
    }
    if (phaseId && !sRoleplayPhaseMgr.CanEdit(phaseId, player->GetGUID().GetCounter(),
        player->GetSession()->GetAccountId(), staffAccess, serverStaff))
    {
        error = "Для постановки в этой RP-фазе нужны права editor/manager/owner";
        return false;
    }

    for (GobBlueprintMember const& m : bp.Members)
    {
        // The group publisher requires the physical root to be first.
        if (m.IsRoot != (&m == &bp.Members.front()) || (!m.IsRoot && !m.Entry))
        {
            error = "Шаблон должен содержать один центр и только физические объекты после него.";
            return false;
        }
        if (m.Entry && !ValidateEntry(m.Entry, error))
            return false;
        if (!ValidSize(m.Size)
            || !GobGroupTransform::IsFinite(m.Relative.RelativeRotation) || !m.Relative.RelativeRotation.isUnit()
            || !GobGroupTransform::IsFinite(Position(m.Relative.OffsetX, m.Relative.OffsetY, m.Relative.OffsetZ, m.Relative.OffsetO)))
        {
            error = Trinity::StringFormat("У элемента {} неверный размер или положение.", m.Id);
            return false;
        }
    }

    QuaternionData const rootTilt = bp.Members.front().Relative.RelativeRotation;
    Position const playerPos = *player;
    QuaternionData const playerYaw = GobGroupTransform::YawQuat(player->GetOrientation());
    QuaternionData const centerRot = GobGroupTransform::ApplyRelativeRotation(rootTilt, playerYaw, bp.TransformVersion);
    Position centerPos = playerPos;
    centerPos.SetOrientation(player->GetOrientation());

    auto job = std::make_unique<SpawnJob>();
    job->Ticket = HierarchyEnabled() ? GobBlueprintLedger::NewTicket() : 0;
    job->BlueprintRevision = bp.Revision;
    job->AccountId = accountId;
    job->BnetAccountId = GetBnetAccountId(player);
    job->PlayerGuid = player->GetGUID();
    job->PlayerLogin = player->GetInGameTime();
    job->MapId = player->GetMapId();
    job->Difficulty = player->GetMap()->GetDifficultyID();
    job->PhaseId = phaseId;
    job->LayerMask = creator.LayerMask;
    job->BlueprintKey = bp.Key();
    job->BlueprintName = bp.Name;
    job->GroupName = bp.Name;
    job->QueuedAtMs = getMSTime();
    job->Staged.reserve(bp.PhysicalMemberCount());

    for (GobBlueprintMember const& m : bp.Members)
    {
        if (m.Entry == 0)
            continue;

        StagedSpawn staged;
        staged.Entry = m.Entry;
        staged.Size = m.Size;

        if (m.IsRoot)
        {
            staged.WorldPos = centerPos;
            staged.WorldRot = centerRot;
        }
        else
        {
            staged.WorldPos = MemberWorldPos(centerPos, centerRot, m.Relative);
            staged.WorldRot = MemberWorldRot(centerRot, m.Relative, bp.TransformVersion);
        }
        if (!MapManager::IsValidMapCoord(job->MapId, staged.WorldPos)
            || !GobGroupTransform::IsFinite(staged.WorldRot) || !staged.WorldRot.isUnit())
        {
            error = Trinity::StringFormat("Неверное положение элемента {} на карте {}.", m.Id, job->MapId);
            return false;
        }

        job->Staged.push_back(staged);
    }

    if (job->Staged.empty())
    {
        error = "Нечего ставить — нет физических members";
        return false;
    }

    // A virtual center has no spawn. In either case the first physical object
    // anchors the live group, whose rotation convention can differ from the template.
    StagedSpawn& groupRoot = job->Staged.front();
    groupRoot.IsRoot = true;
    groupRoot.RelativeToRoot = IdentityRelative();
    for (StagedSpawn& s : job->Staged)
    {
        s.SpawnId = sObjectMgr->GenerateGameObjectSpawnId();
        if (!s.IsRoot)
            s.RelativeToRoot = GobGroupTransform::ComputeRelative(groupRoot.WorldPos, groupRoot.WorldRot,
                s.WorldPos, s.WorldRot, GobGroupTransform::CurrentVersion());
    }
    job->RootGuid = groupRoot.SpawnId;

    job->SqlChunks = uint32((job->Staged.size() + GOBGROUP_SQL_CHUNK_SIZE - 1) / GOBGROUP_SQL_CHUNK_SIZE);
    if (!StartWorldTransaction(*job))
    {
        error = job->Error.empty() ? "Не удалось начать world-транзакцию спавна" : job->Error;
        for (StagedSpawn const& s : job->Staged)
            sObjectMgr->DeleteGameObjectData(s.SpawnId);
        return false;
    }

    std::scoped_lock lock(_mutex);
    _spawnJobs[accountId] = std::move(job);
    return true;
}

bool GobBlueprintMgr::StartWorldTransaction(SpawnJob& job)
{
    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->RequireSession();
    if (job.Ticket)
    {
        std::string ids;
        for (auto const& spawn : job.Staged)
        {
            if (!ids.empty())
                ids += ',';
            ids += std::to_string(spawn.SpawnId);
        }
        // The key consists only of numeric owner and blueprint IDs.
        trans->PAppend("INSERT INTO gameobject_blueprint_spawn (ticket,root_guid,account_id,open_account,"
            "owner_guid,bnet_id,map_id,phase_id,layer_mask,blueprint_key,blueprint_revision,spawn_ids,state) "
            "VALUES ({},{},{},{},{},{},{},{},{},'{}',{},'{}','pending')",
            job.Ticket, job.RootGuid, job.AccountId, job.AccountId, job.PlayerGuid.GetCounter(), job.BnetAccountId,
            job.MapId, job.PhaseId, job.LayerMask, job.BlueprintKey, job.BlueprintRevision, ids);
    }

    for (size_t offset = 0; offset < job.Staged.size(); offset += GOBGROUP_SQL_CHUNK_SIZE)
    {
        size_t const end = std::min(offset + GOBGROUP_SQL_CHUNK_SIZE, job.Staged.size());
        for (size_t i = offset; i < end; ++i)
        {
            StagedSpawn const& s = job.Staged[i];
            GameObjectData const& data = FillStagedGameObjectData(s.SpawnId, s.Entry, job.MapId, job.Difficulty,
                s.WorldPos, s.WorldRot, s.Size);
            AppendGameObjectInsert(trans, data, job.Difficulty);
        }
    }

    std::string escapedName = job.GroupName;
    WorldDatabase.EscapeString(escapedName);
    trans->PAppend(
        "INSERT INTO gameobject_group_root (root_guid, name, created_by) VALUES ({}, '{}', {})",
        job.RootGuid, escapedName, job.AccountId);

    std::vector<std::pair<ObjectGuid::LowType, MemberRelativeTransform>> relativeRows;
    relativeRows.reserve(job.Staged.size() > 1 ? job.Staged.size() - 1 : 0);
    for (StagedSpawn const& s : job.Staged)
    {
        if (s.IsRoot)
            continue;
        // World rows retain the legacy convention for old binaries and reload.
        relativeRows.emplace_back(s.SpawnId, GobGroupTransform::ConvertRelative(s.RelativeToRoot,
            job.Staged.front().WorldRot, GobGroupTransform::CurrentVersion(), GobGroupTransform::Version::Legacy));
    }
    if (!relativeRows.empty())
        GobGroupTransform::AppendRelativeUpsertChunks(trans, job.RootGuid, relativeRows);

    job.Phase = SpawnPhase::WorldPending;
    job.DbStartMs = getMSTime();

    uint32 const accountId = job.AccountId;
    TransactionCallback callback = WorldDatabase.AsyncCommitTransaction(trans);
    // AfterComplete runs from Update() while _mutex is already held — do not lock again
    // and do not call DirectCommit / map callbacks here (would deadlock or stall world).
    callback.AfterComplete([accountId, root = job.RootGuid](bool success)
    {
        GobBlueprintMgr& mgr = GobBlueprintMgr::Instance();
        auto it = mgr._spawnJobs.find(accountId);
        if (it == mgr._spawnJobs.end() || !it->second || it->second->RootGuid != root)
            return;

        SpawnJob& active = *it->second;
        active.DbElapsedMs = GetMSTimeDiffToNow(active.DbStartMs);
        if (!success)
        {
            // A lost COMMIT reply is not proof of rollback. Check the reserved
            // IDs and root on the primary before allowing a second spawn.
            std::string ids;
            for (StagedSpawn const& spawn : active.Staged)
            {
                if (!ids.empty())
                    ids += ',';
                ids += std::to_string(spawn.SpawnId);
            }
            std::string sql = Trinity::StringFormat(
                "SELECT (SELECT COUNT(*) FROM gameobject WHERE guid IN ({})),"
                "(SELECT COUNT(*) FROM gameobject_group_root WHERE root_guid={} AND created_by={}),"
                "(SELECT COUNT(*) FROM gameobject_group WHERE root_guid={} AND member_guid IN ({})),"
                "(SELECT COUNT(*) FROM gameobject_extra_data WHERE guid IN ({}))",
                ids, root, accountId, root, ids, ids);
            if (active.Ticket)
                sql += Trinity::StringFormat(",(SELECT COUNT(*) FROM gameobject_blueprint_spawn "
                    "WHERE ticket={} AND root_guid={} AND open_account={} AND state='pending' AND spawn_ids='{}')",
                    active.Ticket, root, accountId, ids);
            active.WorldCheck = WorldDatabase.AsyncQuery(sql.c_str()).WithCallback([accountId, root](QueryResult result)
            {
                GobBlueprintMgr& owner = GobBlueprintMgr::Instance();
                SpawnJob& pending = *owner._spawnJobs.at(accountId);
                if (pending.RootGuid != root || pending.Phase != SpawnPhase::WorldPending)
                    return;
                bool absent = false;
                if (result)
                {
                    Field* row = result->Fetch();
                    uint64 const count = pending.Staged.size();
                    if (row[0].GetUInt64() == count && row[1].GetUInt64() == 1
                        && row[2].GetUInt64() == count - 1 && row[3].GetUInt64() == count
                        && (!pending.Ticket || row[4].GetUInt64() == 1))
                    {
                        pending.Phase = SpawnPhase::RoleplayPending;
                        return;
                    }
                    absent = !row[0].GetUInt64() && !row[1].GetUInt64() && !row[2].GetUInt64() && !row[3].GetUInt64()
                        && (!pending.Ticket || !row[4].GetUInt64());
                }
                pending.Phase = absent ? SpawnPhase::Failed : SpawnPhase::Reconcile;
                pending.Error = absent ? "Не удалось записать объекты в базу мира."
                    : Trinity::StringFormat("Проверьте запись группы {} в базе мира. Не повторяйте установку.", root);
                if (absent)
                    for (StagedSpawn const& spawn : pending.Staged)
                        sObjectMgr->DeleteGameObjectData(spawn.SpawnId);
                else
                    TC_LOG_ERROR("scripts", "GobBlueprint {} world commit unresolved for root {}", pending.BlueprintKey, root);
                GobGroupBatch::FinalizeTelemetry(pending.Telemetry, uint32(pending.Staged.size()),
                    pending.SqlChunks, pending.DbElapsedMs, 0, 0, GobGroupBatchTelemetry::Result::Failed);
                owner.NotifySpawnResult(pending, false);
            });
            return;
        }

        active.Phase = SpawnPhase::RoleplayPending;
    });
    job.WorldCallback = std::move(callback);
    return true;
}

void GobBlueprintMgr::ContinueSpawnAfterWorld(uint32 accountId)
{
    RoleplayDatabaseTransaction trans = RoleplayDatabase.BeginTransaction();
    trans->RequireSession();
    std::vector<uint64> ids;
    RoleplayLayer::Context creator;
    uint64 rootGuid;
    {
        std::scoped_lock lock(_mutex);
        auto it = _spawnJobs.find(accountId);
        if (it == _spawnJobs.end() || !it->second || it->second->Phase != SpawnPhase::RoleplayPending)
            return;
        SpawnJob& job = *it->second;
        job.Phase = SpawnPhase::RoleplayWriting;
        creator = { job.PhaseId, job.LayerMask };
        rootGuid = job.RootGuid;
        ids.reserve(job.Staged.size());
        for (StagedSpawn const& spawn : job.Staged)
        {
            ids.push_back(spawn.SpawnId);
            auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_GAMEOBJECTEXTRA);
            stmt->setUInt64(0, spawn.SpawnId);
            stmt->setUInt32(1, job.BnetAccountId);
            stmt->setUInt64(2, job.PlayerGuid.GetCounter());
            trans->Append(stmt);
        }
    }

    // A validation failure can invoke completion inline. Never submit while holding _mutex.
    sRoleplayPhaseMgr.InitializeStagedSpawns(RoleplayPhaseSpawnType::GameObject, ids, creator,
        [this, accountId, rootGuid](bool success) { FinishRoleplay(accountId, rootGuid, success); }, std::move(trans));
}

void GobBlueprintMgr::CloseSpawnLedger(SpawnJob& job, bool compensated)
{
    GobBlueprintLedger::Close(job.Ticket, job.RootGuid, job.AccountId, compensated,
        [this, account = job.AccountId, ticket = job.Ticket, root = job.RootGuid, compensated](bool confirmed)
    {
        {
            std::scoped_lock lock(_mutex);
            auto it = _spawnJobs.find(account);
            if (it == _spawnJobs.end() || !it->second || it->second->Ticket != ticket)
                return;
            SpawnJob& active = *it->second;
            if (!confirmed)
            {
                active.Phase = SpawnPhase::Reconcile;
                active.Error = Trinity::StringFormat("Проверьте журнал группы {} (операция {}). Не повторяйте установку.", root, ticket);
                TC_LOG_ERROR("scripts", "GobBlueprint Reconcile account={} root={} ticket={} compensated={}",
                    account, root, ticket, compensated);
                NotifySpawnResult(active, false);
                return;
            }
            if (compensated)
            {
                active.Phase = SpawnPhase::Compensated;
                NotifySpawnResult(active, false);
                return;
            }
        }
        FinishRoleplay(account, root, true, true);
    });
}

void GobBlueprintMgr::FinishRoleplay(uint32 accountId, uint64 rootGuid, bool success, bool verified)
{
    SpawnJob* job;
    {
        std::scoped_lock lock(_mutex);
        auto it = _spawnJobs.find(accountId);
        if (it == _spawnJobs.end() || !it->second || it->second->RootGuid != rootGuid
            || it->second->Phase != SpawnPhase::RoleplayWriting)
            return;
        job = it->second.get();
        if (success && job->Ticket && !verified)
        {
            CloseSpawnLedger(*job, false);
            return;
        }
        job->Phase = success ? SpawnPhase::RuntimePending : SpawnPhase::Compensating;
        job->DbElapsedMs = GetMSTimeDiffToNow(job->DbStartMs);
        if (!success)
        {
            CompensateWorld(*job);
            return;
        }
    }

    for (StagedSpawn const& spawn : job->Staged)
        sGameObjectSettingsMgr.OnAuthorSaved(spawn.SpawnId, { job->BnetAccountId, job->PlayerGuid.GetCounter() });

    sRoleplayPhaseMgr.WriteAudit(job->PlayerGuid.GetCounter(), job->AccountId,
        "gobject_blueprint_spawn", job->PhaseId,
        Trinity::StringFormat(R"({{"key":"{}","blueprint":"{}","root":{},"count":{},"layer_mask":{}}})",
            job->BlueprintKey, job->BlueprintName, job->RootGuid, job->Staged.size(), job->LayerMask));
    ScheduleRuntimePublish(*job);
}

void GobBlueprintMgr::CompensateWorld(SpawnJob& job)
{
    WorldDatabaseTransaction trans = WorldDatabase.BeginTransaction();
    trans->RequireSession();
    for (StagedSpawn const& s : job.Staged)
    {
        WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_DEL_GAMEOBJECT);
        stmt->setUInt64(0, s.SpawnId);
        trans->Append(stmt);
        stmt = WorldDatabase.GetPreparedStatement(WORLD_DEL_GAMEOBJECT_EXTRA_DATA);
        stmt->setUInt64(0, s.SpawnId);
        trans->Append(stmt);
    }
    trans->PAppend("DELETE FROM gameobject_group WHERE root_guid = {}", job.RootGuid);
    trans->PAppend("DELETE FROM gameobject_group_root WHERE root_guid = {}", job.RootGuid);
    auto rollback = WorldDatabase.AsyncCommitTransaction(trans);
    rollback.AfterComplete([this, accountId = job.AccountId, root = job.RootGuid](bool removed)
    {
        SpawnJob& pending = *_spawnJobs.at(accountId);
        if (pending.RootGuid != root || pending.Phase != SpawnPhase::Compensating)
            return;
        if (!removed)
        {
            pending.Phase = SpawnPhase::Reconcile;
            pending.Error = Trinity::StringFormat("Откат группы {} не подтверждён. Не повторяйте установку.", root);
            TC_LOG_ERROR("scripts", "GobBlueprint {} world rollback unresolved for root {}", pending.BlueprintKey, root);
            NotifySpawnResult(pending, false);
            return;
        }
        // InitializeStagedSpawns publishes no phase snapshot on failure. Its
        // transaction may still have committed, e.g. if the phase was closed.
        // Clean only the newly allocated IDs, after removing their world rows.
        auto cleanup = RoleplayDatabase.BeginTransaction();
        cleanup->RequireSession();
        for (StagedSpawn const& spawn : pending.Staged)
        {
            sObjectMgr->DeleteGameObjectData(spawn.SpawnId);
            auto* author = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_GAMEOBJECTEXTRA);
            author->setUInt64(0, spawn.SpawnId);
            cleanup->Append(author);
            if (pending.PhaseId)
                cleanup->PAppend("DELETE FROM rp_phase_spawn WHERE spawn_type='gameobject' AND spawn_id={} AND phase_id={}",
                    spawn.SpawnId, pending.PhaseId);
            if (pending.LayerMask > 1)
                cleanup->PAppend("DELETE FROM rp_phase_layer WHERE subject_type={} AND subject_id={} AND phase_id={}",
                    uint32(RoleplayLayer::Kind::GameObject), spawn.SpawnId, pending.PhaseId);
        }
        auto clear = RoleplayDatabase.AsyncCommitTransaction(cleanup);
        clear.AfterComplete([this, accountId, root](bool ok)
        {
            SpawnJob& finished = *_spawnJobs.at(accountId);
            if (finished.RootGuid != root || finished.Phase != SpawnPhase::Compensating)
                return;
            finished.Phase = ok ? SpawnPhase::Compensated : SpawnPhase::Reconcile;
            finished.Error = ok ? "Не удалось сохранить автора, фазу или слой. Установка отменена."
                : Trinity::StringFormat("Объекты группы {} удалены. Проверьте записи автора и фазы.", root);
            if (!ok)
                TC_LOG_ERROR("scripts", "GobBlueprint {} RP cleanup unresolved for root {}", finished.BlueprintKey, root);
            GobGroupBatch::FinalizeTelemetry(finished.Telemetry, uint32(finished.Staged.size()), finished.SqlChunks,
                GetMSTimeDiffToNow(finished.DbStartMs), 0, 0, ok ? GobGroupBatchTelemetry::Result::Compensated
                                                              : GobGroupBatchTelemetry::Result::Failed);
            if (ok && finished.Ticket)
            {
                finished.Phase = SpawnPhase::Compensating;
                CloseSpawnLedger(finished, true);
            }
            else
                NotifySpawnResult(finished, false);
        });
        pending.CleanupCallback = std::move(clear);
    });
    job.WorldCallback = std::move(rollback);
}

void GobBlueprintMgr::NotifySpawnResult(SpawnJob& job, bool ok)
{
    Player* player = ObjectAccessor::FindPlayer(job.PlayerGuid);
    if (!player || !player->GetSession() || player->GetSession()->GetAccountId() != job.AccountId
        || player->GetInGameTime() != job.PlayerLogin)
        return;

    if (ok)
    {
        if (player->GetMapId() == job.MapId)
            player->SetLastTargetedGO(job.RootGuid);
        ChatHandler(player->GetSession()).SendSysMessage(Trinity::StringFormat(
            "Поставлен шаблон «{0}» как группа {1} — |cffffffff|Hgameobject:{1}|h[{1}]|h|r. "
            "Возьмите группу: .gobject group use {1}", job.BlueprintName, job.RootGuid));
        GobGroupProtocol::SendBlueprintResult(player, "spawn", "ok",
            Trinity::StringFormat("{}:{}", job.BlueprintKey, job.RootGuid));
        GobGroupProtocol::SendBlueprintStatus(player,
            Trinity::StringFormat("Готово: группа {}", job.RootGuid));
    }
    else
    {
        std::string const msg = job.Error.empty() ? "Ошибка постановки шаблона" : job.Error;
        char const* result = job.Phase == SpawnPhase::SavedWithWarnings ? "saved"
            : job.Phase == SpawnPhase::Reconcile ? "check" : "error";
        ChatHandler(player->GetSession()).SendSysMessage(msg.c_str());
        GobGroupProtocol::SendBlueprintResult(player, "spawn", result, msg);
        GobGroupProtocol::SendBlueprintStatus(player, msg);
    }
}

void GobBlueprintMgr::ScheduleRuntimePublish(SpawnJob& job)
{
    Map* map = sMapMgr->FindMap(job.MapId, 0);
    if (!map)
    {
        // A map can unload between the commits and this callback.
        ProcessRuntimePublish(nullptr, job.AccountId);
        return;
    }

    // Map destruction discards queued callbacks without invoking them. The
    // ticket expires in that case, so WORLD can schedule the same job again.
    auto ticket = std::make_shared<uint32>(job.AccountId);
    job.RuntimeTicket = ticket;
    map->AddFarSpellCallback([ticket](Map* mapCtx)
    {
        GobBlueprintMgr::Instance().ProcessRuntimePublish(mapCtx, *ticket);
    });
}

void GobBlueprintMgr::ProcessRuntimePublish(Map* map, uint32 accountId)
{
    std::scoped_lock lock(_mutex);
    auto it = _spawnJobs.find(accountId);
    if (it == _spawnJobs.end() || !it->second)
        return;

    SpawnJob& job = *it->second;
    if (job.Phase != SpawnPhase::RuntimePending || job.RuntimeReady)
        return;

    uint32 const startMs = getMSTime();
    std::vector<ObjectGuid::LowType> ordered;
    std::unordered_map<ObjectGuid::LowType, MemberRelativeTransform> relatives;
    ordered.reserve(job.Staged.size());
    for (StagedSpawn const& s : job.Staged)
    {
        ordered.push_back(s.SpawnId);
        if (!s.IsRoot)
            relatives[s.SpawnId] = s.RelativeToRoot;
    }

    std::string runtimeError;
    // Both databases have committed. The player's presence only affects
    // notification, never indexing the group or making the spawns visible.
    if (!sGobGroupMgr.PublishSpawnedGroup(job.AccountId, job.RootGuid, job.GroupName, ordered, relatives, runtimeError))
    {
        if (runtimeError.empty())
            runtimeError = "Group registration failed";
    }
    else if (map)
        GobGroupBatch::SpawnNew(map, ordered, runtimeError);
    else
    {
        for (ObjectGuid::LowType spawnId : ordered)
        {
            if (GameObjectData const* data = sObjectMgr->GetGameObjectData(spawnId))
                sObjectMgr->AddGameobjectToGrid(const_cast<GameObjectData*>(data));
            else if (runtimeError.empty())
                runtimeError = Trinity::StringFormat("Missing spawn {} during grid registration", spawnId);
        }
    }

    job.RuntimeElapsedMs = GetMSTimeDiffToNow(startMs);
    uint32 const elapsed = getMSTimeDiff(job.QueuedAtMs, startMs);
    uint32 const queueWait = elapsed > job.DbElapsedMs ? elapsed - job.DbElapsedMs : 0;
    GobGroupBatch::FinalizeTelemetry(job.Telemetry, uint32(job.Staged.size()), job.SqlChunks,
        job.DbElapsedMs, job.RuntimeElapsedMs, queueWait,
        runtimeError.empty() ? GobGroupBatchTelemetry::Result::Completed : GobGroupBatchTelemetry::Result::Failed);

    if (!runtimeError.empty())
    {
        job.Error = Trinity::StringFormat("Группа {} сохранена. Проверьте её показ в мире. Не повторяйте установку.", job.RootGuid);
        TC_LOG_ERROR("scripts", "GobBlueprint {} saved root {} for account {}, publication issue: {}",
            job.BlueprintKey, job.RootGuid, accountId, runtimeError);
    }

    // Re-resolve the player and send the reply on WORLD, even after a map change.
    job.RuntimeReady = true;
}

bool GobBlueprintMgr::HasPendingSpawn() const
{
    std::scoped_lock lock(_mutex);
    for (auto const& [accountId, job] : _spawnJobs)
        if (job && job->Phase != SpawnPhase::Reconcile && HasBusySpawn(accountId))
            return true;
    return false;
}

void GobBlueprintMgr::Update(uint32 /*diff*/)
{
    if (HierarchyEnabled())
        GobBlueprintLedger::Poll();
    PollTemplateWrites();
    std::vector<uint32> roleplayReady;
    std::vector<SpawnJob*> reschedule;
    {
        std::scoped_lock lock(_mutex);
        for (auto& [accountId, jobPtr] : _spawnJobs)
        {
            if (!jobPtr)
                continue;

            if (jobPtr->WorldCallback && jobPtr->WorldCallback->InvokeIfReady())
                jobPtr->WorldCallback.reset();
            if (jobPtr->WorldCheck && jobPtr->WorldCheck->InvokeIfReady())
                jobPtr->WorldCheck.reset();
            if (jobPtr->CleanupCallback && jobPtr->CleanupCallback->InvokeIfReady())
                jobPtr->CleanupCallback.reset();
            if (jobPtr->Phase == SpawnPhase::RuntimePending && jobPtr->RuntimeReady)
            {
                bool const ok = jobPtr->Error.empty();
                jobPtr->Phase = ok ? SpawnPhase::Completed : SpawnPhase::SavedWithWarnings;
                NotifySpawnResult(*jobPtr, ok);
            }
            else if (jobPtr->Phase == SpawnPhase::RuntimePending && jobPtr->RuntimeTicket.expired())
                reschedule.push_back(jobPtr.get());

            if (jobPtr->Phase == SpawnPhase::RoleplayPending)
                roleplayReady.push_back(accountId);
        }
    }

    for (uint32 accountId : roleplayReady)
        ContinueSpawnAfterWorld(accountId);
    for (SpawnJob* job : reschedule)
        ScheduleRuntimePublish(*job);
}

std::string GobBlueprintMgr::BuildStatus(Player* player) const
{
    if (!player || !player->GetSession())
        return "Нет задачи";

    if (HierarchyEnabled())
        if (std::string status = GobBlueprintLedger::Blocked(player->GetSession()->GetAccountId()); !status.empty())
            return status;

    std::scoped_lock lock(_mutex);
    auto it = _spawnJobs.find(player->GetSession()->GetAccountId());
    if (it == _spawnJobs.end() || !it->second)
    {
        if (HierarchyEnabled() && HasStaffOverride(player))
            if (std::string status = GobBlueprintLedger::StaffStatus(); !status.empty())
                return status;
        return "Нет задачи";
    }

    SpawnJob const& job = *it->second;
    switch (job.Phase)
    {
        case SpawnPhase::WorldPending:
        case SpawnPhase::RoleplayPending:
        case SpawnPhase::RoleplayWriting:
            return "Создание шаблона…";
        case SpawnPhase::RuntimePending:
            return "Создание группы…";
        case SpawnPhase::Compensating:
            return "Отмена установки после ошибки записи…";
        case SpawnPhase::Reconcile:
        case SpawnPhase::SavedWithWarnings:
            return job.Error;
        case SpawnPhase::Completed:
            return Trinity::StringFormat("Готово: группа {}", job.RootGuid);
        case SpawnPhase::Failed:
        case SpawnPhase::Compensated:
            return Trinity::StringFormat("Ошибка: {}",
                job.Error.empty() ? "неизвестная ошибка" : job.Error);
        case SpawnPhase::None:
        default:
            return "Нет задачи";
    }
}
}
