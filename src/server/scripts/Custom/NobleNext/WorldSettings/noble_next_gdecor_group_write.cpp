#include "noble_next_gdecor_group_write.h"
#include "DatabaseEnv.h"
#include "RoleplayWorldDecorLinks.h"
#include "StringFormat.h"
#include "Util.h"
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace RoleplayCore::NobleNext::DecorGroup
{
    namespace
    {
        bool Reject(CharacterDatabaseTransaction const& tx)
        {
            // The caller may have already appended scene and spawn writes.
            if (tx)
                tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return false;
        }

        bool ValidIds(std::string const& world, std::vector<uint64> const& ids)
        {
            if (world.empty() || world.size() > 64 || ids.size() < 2 || ids.size() > GOBGROUP_MAX_MEMBERS + 1
                || world.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
                return false;
            std::unordered_set<uint64> const distinct(ids.begin(), ids.end());
            return distinct.size() == ids.size() && !distinct.contains(0);
        }

        std::string IdList(std::vector<uint64> const& ids, size_t start)
        {
            std::string list;
            for (size_t i = start; i < ids.size(); ++i)
            {
                if (i != start)
                    list += ',';
                list += std::to_string(ids[i]);
            }
            return list;
        }
    }

    bool AppendGroupCreate(CharacterDatabaseTransaction const& tx, std::string const& world, uint32 accountId,
        std::string const& name, std::vector<uint64> const& ids,
        std::unordered_map<uint64, MemberRelativeTransform> const& relatives)
    {
        if (!tx || !accountId || !ValidIds(world, ids) || relatives.size() != ids.size() - 1
            || name.size() > 400 || name.find('\0') != std::string::npos)
            return Reject(tx);
        std::string checked = name;
        if (utf8length(checked) > 100 || checked != name)
            return Reject(tx);

        for (size_t i = 1; i < ids.size(); ++i)
        {
            auto it = relatives.find(ids[i]);
            if (it == relatives.end())
                return Reject(tx);
            MemberRelativeTransform const& r = it->second;
            if (!std::isfinite(r.OffsetX) || !std::isfinite(r.OffsetY) || !std::isfinite(r.OffsetZ)
                || !std::isfinite(r.OffsetO) || !r.RelativeRotation.isUnit())
                return Reject(tx);
        }

        // AppendExport has already locked every spawn and excluded existing
        // groups. Check the entire exported set before publishing the root.
        tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE (SELECT COUNT(*) FROM `{}`.gameobject o JOIN rps_collection_spawn b "
            "ON b.spawnId=o.guid AND b.goEntry=o.id WHERE o.guid IN ({}) FOR UPDATE)<>{}",
            world, IdList(ids, 0), ids.size());
        // A hex literal is independent of the SQL connection's escape mode.
        tx->PAppend("INSERT INTO `{}`.gameobject_group_root (root_guid,name,created_by) VALUES ({},X'{}',{})",
            world, ids.front(), Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(name.data()), name.size()), accountId);
        for (size_t start = 1; start < ids.size(); start += GOBGROUP_SQL_CHUNK_SIZE)
        {
            size_t const end = std::min(start + GOBGROUP_SQL_CHUNK_SIZE, ids.size());
            std::string values;
            for (size_t i = start; i < end; ++i)
            {
                auto const& r = relatives.at(ids[i]);
                auto const& q = r.RelativeRotation;
                if (i != start)
                    values += ',';
                values += Trinity::StringFormat("({},{},{},{},{},{},{},{},{},{})", ids[i], ids.front(),
                    double(r.OffsetX), double(r.OffsetY), double(r.OffsetZ), double(r.OffsetO),
                    double(q.x), double(q.y), double(q.z), double(q.w));
            }
            tx->PAppend("INSERT INTO `{}`.gameobject_group (member_guid,root_guid,offset_x,offset_y,offset_z,offset_o,"
                "rotation0,rotation1,rotation2,rotation3) VALUES {}", world, values);
        }
        return true;
    }

    bool AppendGroupRemove(CharacterDatabaseTransaction const& tx, std::string const& world, std::vector<uint64> const& ids)
    {
        if (!tx || !ValidIds(world, ids))
            return Reject(tx);

        // Lock the root and reject extra members, nested roots and orphan
        // edges. The affected row count below also rejects any missing member.
        std::string const members = IdList(ids, 1);
        tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE NOT EXISTS (SELECT 1 FROM `{0}`.gameobject_group_root WHERE root_guid={1} FOR UPDATE) "
            "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_group_root WHERE root_guid IN ({2}) FOR UPDATE) "
            "OR EXISTS (SELECT 1 FROM `{0}`.gameobject_group WHERE root_guid IN ({2}) OR member_guid={1} "
            "OR (root_guid={1} AND member_guid NOT IN ({2})) FOR UPDATE)", world, ids.front(), members);
        tx->PAppend("DELETE FROM `{}`.gameobject_group WHERE root_guid={} AND member_guid IN ({})",
            world, ids.front(), members);
        RpsWorldDecor::Links::Guard(tx, uint32(ids.size() - 1));
        tx->PAppend("DELETE FROM `{}`.gameobject_group_root WHERE root_guid={}", world, ids.front());
        RpsWorldDecor::Links::Guard(tx);
        return true;
    }
}
