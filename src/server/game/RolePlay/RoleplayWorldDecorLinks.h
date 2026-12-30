#ifndef RPS_WORLD_DECOR_LINKS_H
#define RPS_WORLD_DECOR_LINKS_H

#include "DatabaseEnvFwd.h"
#include "RoleplayWorldDecorGraph.h"
#include <unordered_map>

namespace RpsWorldDecor::Links
{
    enum class State { Missing, Ready, Error };

    // Startup only. Missing means neither table exists. Never publish a partial graph.
    State Load(std::unordered_map<uint64, Graph::Link>& edges);

    // Append immediately after the statement whose affected row count is required.
    TC_GAME_API void Guard(CharacterDatabaseTransaction const& tx, uint32 expected = 1);
    void Append(CharacterDatabaseTransaction const& tx, uint64 childId, uint64 oldParentId, Graph::Link const& after);
}

#endif
