#ifndef RPS_COLLECTION_SPAWN_GROUP_H
#define RPS_COLLECTION_SPAWN_GROUP_H

#include "RoleplayWorldDecorStore.h"
#include <memory>
#include <string>

class Player;

namespace RpsCollection::Spawn
{
    // GobGroup lives in scripts. The core owns the transaction, model and
    // ownership checks, and lifetime of every reservation through verification.
    struct GroupMember
    {
        RpsWorldDecor::Store::Record Row;
        uint64 Guid = 0;
        uint32 Entry = 0;
        float Yaw = 0;
        float RawSize = 0;
    };

    class GroupAdapter
    {
    public:
        virtual ~GroupAdapter() = default;
        virtual bool Members(uint64 selected, std::vector<uint64>& ids) = 0;
        virtual bool Reserve(std::vector<uint64> const& ids, bool exporting, std::string& name, std::string& error) = 0;
        virtual void Release(std::vector<uint64> const& ids) = 0;
        virtual bool Stage(CharacterDatabaseTransaction const& tx, std::string const& world, uint32 account,
            std::string const& name, std::vector<uint64> const& ids, std::vector<GroupMember> const& members, bool exporting) = 0;
        virtual bool Commit(uint32 account, std::string const& name, std::vector<uint64> const& ids,
            bool exporting, std::string& error) = 0;
    };

    TC_GAME_API bool ExportGroup(Player& player, uint64 id, uint64 revision, std::string& error,
        std::unique_ptr<GroupAdapter> adapter);
    TC_GAME_API bool ImportGroup(Player& player, uint64 guid, uint64 expectedId, uint64 expectedRevision,
        std::string& error, std::unique_ptr<GroupAdapter> adapter);

    struct ConversionAccess
    {
        bool ToGo = false;
        bool FromGo = false;
        bool operator==(ConversionAccess const&) const = default;
    };

    // Plot hints only. The command still checks the live plot, throttle and every member.
    ConversionAccess GetGroupAccess(Player const& player);

    // Used by both the single and group coordinators. Import requires GoLock.
    ConversionAccess GroupPermissions(Player const& player);
    bool CheckAction(Player& player, bool toGo, std::string& error);
    bool PrepareExport(Player& player, uint64 id, uint64 revision, bool grouped, GroupMember& out, std::string& error);
    bool PrepareImport(Player& player, uint64 guid, uint64 expectedId, uint64 expectedRevision, bool grouped,
        GroupMember& out, std::string& error);
}
#endif
