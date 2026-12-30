#ifndef RPS_COLLECTION_SPAWN_REGISTRY_H
#define RPS_COLLECTION_SPAWN_REGISTRY_H

#include "Define.h"
#include <string>
#include <vector>

namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::Spawn
{
    // Startup, before publishing decor. Existing bindings remain protected
    // even when new conversions or the collection itself are disabled.
    bool LoadBindings(std::vector<RpsWorldDecor::Store::Record>& rows);
    void EnsureBindingsProtected();
    TC_GAME_API bool Enabled();
    TC_GAME_API bool GroupsEnabled();
    std::string const& WorldSchema();
    std::string const& RoleplaySchema();

    // WORLD and MAP may read. Only WORLD mutates after a verified commit.
    TC_GAME_API uint64 PlacementId(uint64 spawn);
    TC_GAME_API bool Bound(uint64 spawn);
    // Provenance only. Callers must still validate the character and account.
    TC_GAME_API bool IsPersonal(uint64 spawn);
    void Bind(uint64 spawn, RpsWorldDecor::Store::Record const& row);
    void Unbind(uint64 spawn);
}

#endif
