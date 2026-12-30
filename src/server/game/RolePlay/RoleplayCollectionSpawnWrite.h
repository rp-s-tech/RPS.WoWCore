#ifndef RPS_COLLECTION_SPAWN_WRITE_H
#define RPS_COLLECTION_SPAWN_WRITE_H

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include <string>

namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::Spawn
{
    // Append after the guarded collection write. The caller owns the spawn
    // reservation until verification of the shared CharacterDatabase commit.
    void AppendExport(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
        uint64 guid, uint32 goEntry, RpsWorldDecor::Store::Record const& row, float yaw);
    void AppendImport(CharacterDatabaseTransaction const& tx, std::string const& world, std::string const& roleplay,
        uint64 guid, uint32 goEntry, RpsWorldDecor::Store::Record const& row, float yaw, float rawSize, bool bound);
}

#endif
