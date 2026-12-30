#pragma once

#include "../GobGroup/noble_next_gobgroup_transform.h"

namespace RoleplayCore::NobleNext::DecorGroup
{
    // ids[0] is the root. Supply N-1 transforms in the on-disk Legacy
    // convention, even when the live group uses Rigid rotations.
    bool AppendGroupCreate(CharacterDatabaseTransaction const& tx, std::string const& world, uint32 accountId,
        std::string const& name, std::vector<uint64> const& ids,
        std::unordered_map<uint64, MemberRelativeTransform> const& relatives);

    // Run before the individual spawn imports in the same Characters transaction.
    bool AppendGroupRemove(CharacterDatabaseTransaction const& tx, std::string const& world,
        std::vector<uint64> const& ids);
}
