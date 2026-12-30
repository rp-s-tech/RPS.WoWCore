#ifndef RPS_COLLECTION_GROUP_META_H
#define RPS_COLLECTION_GROUP_META_H

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include <string>

namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::GroupMeta
{
    // Load once at startup. The scene and its facing cache are owned by WORLD.
    TC_GAME_API void Load();
    TC_GAME_API bool Enabled();
    TC_GAME_API float Facing(RpsWorldDecor::Store::Record const& row);
    TC_GAME_API std::string Name(RpsWorldDecor::Store::Record const& root);

    // Append/Remove share the placement transaction. Publish/Forget must
    // only follow a verified commit, including after a lost commit reply.
    TC_GAME_API void Append(CharacterDatabaseTransaction const& tx, RpsWorldDecor::Store::Record const& row,
        float yaw, std::string const& name);
    TC_GAME_API void Publish(RpsWorldDecor::Store::Record const& row, float yaw, std::string const& name);
    TC_GAME_API void Remove(CharacterDatabaseTransaction const& tx, uint64 decorId);
    TC_GAME_API void Forget(uint64 decorId);
}

#endif
