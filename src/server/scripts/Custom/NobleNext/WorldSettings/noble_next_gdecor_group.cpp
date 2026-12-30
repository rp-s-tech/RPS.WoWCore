#include "noble_next_gdecor_group.h"
#include "noble_next_gdecor_group_write.h"
#include "../GobGroup/noble_next_gobgroup_mgr.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayWorldDecorLinks.h"

namespace RoleplayCore::NobleNext::DecorGroup
{
    namespace
    {
        namespace Spawn = RpsCollection::Spawn;
        namespace Transform = GobGroupTransform;

        class Adapter final : public Spawn::GroupAdapter
        {
        public:
            bool Members(uint64 selected, std::vector<uint64>& ids) override
            {
                return GobGroupMgr::Instance().TryGetGroupSpawnIds(selected, ids);
            }

            bool Reserve(std::vector<uint64> const& ids, bool exporting, std::string& name, std::string& error) override
            {
                return GobGroupMgr::Instance().ReserveCollectionGroup(ids, exporting, error, exporting ? nullptr : &name);
            }

            void Release(std::vector<uint64> const& ids) override
            {
                GobGroupMgr::Instance().ReleaseCollectionGroup(ids);
            }

            bool Stage(CharacterDatabaseTransaction const& tx, std::string const& world, uint32 account,
                std::string const& name, std::vector<uint64> const& ids, std::vector<Spawn::GroupMember> const& members,
                bool exporting) override
            {
                if (!exporting)
                    return AppendGroupRemove(tx, world, ids);

                // GobGroup and GobBlueprint apply one root frame to every mesh.
                // Keep the decor tree separately, without chaining flat offsets.
                auto const& root = members.front();
                auto const& r = root.Row;
                Position const origin(r.X, r.Y, r.Z, root.Yaw);
                QuaternionData const rotation(r.RotX, r.RotY, r.RotZ, r.RotW);
                auto const version = Transform::CurrentVersion();
                std::unordered_map<uint64, MemberRelativeTransform> disk;
                for (size_t i = 1; i < members.size(); ++i)
                {
                    auto const& part = members[i];
                    auto const& m = part.Row;
                    auto relative = Transform::ComputeRelative(origin, rotation, Position(m.X, m.Y, m.Z, part.Yaw),
                        QuaternionData(m.RotX, m.RotY, m.RotZ, m.RotW), version);
                    _live.emplace(part.Guid, relative);
                    disk.emplace(part.Guid, Transform::ConvertRelative(relative, rotation, version, Transform::Version::Legacy));
                }
                return AppendGroupCreate(tx, world, account, name, ids, disk);
            }

            bool Commit(uint32 account, std::string const& name, std::vector<uint64> const& ids, bool exporting,
                std::string& error) override
            {
                if (exporting)
                    return GobGroupMgr::Instance().PublishCollectionGroup(account, name, ids, _live, error);
                GobGroupMgr::Instance().WithdrawCollectionGroup(ids);
                return true;
            }

        private:
            std::unordered_map<uint64, MemberRelativeTransform> _live;
        };
    }

    bool Enabled()
    {
        return Spawn::GroupsEnabled();
    }

    bool Export(Player& player, uint64 id, uint64 revision, std::string& error)
    {
        return Spawn::ExportGroup(player, id, revision, error, std::make_unique<Adapter>());
    }

    bool Import(Player& player, uint64 guid, std::string& error, uint64 expectedId, uint64 expectedRevision)
    {
        return Spawn::ImportGroup(player, guid, expectedId, expectedRevision, error, std::make_unique<Adapter>());
    }
}
