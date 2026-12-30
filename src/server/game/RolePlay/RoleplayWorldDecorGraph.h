#ifndef RPS_WORLD_DECOR_GRAPH_H
#define RPS_WORLD_DECOR_GRAPH_H

#include "RoleplayWorldDecorStore.h"
#include <unordered_map>
#include <unordered_set>

namespace RpsWorldDecor::Graph
{
    // Rigid transform in the parent's frame. Scale belongs to each mesh.
    struct Link
    {
        uint64 ParentId = 0;
        double X = 0, Y = 0, Z = 0;
        double RotX = 0, RotY = 0, RotZ = 0, RotW = 1;
    };

    TC_GAME_API bool SameScope(Store::Record const& a, Store::Record const& b);
    TC_GAME_API bool Relative(Store::Record const& parent, Store::Record const& child, Link& out);
    // Only the world position and rotation change. The caller owns attachment metadata.
    TC_GAME_API bool Apply(Store::Record const& parent, Link const& link, Store::Record& child);
    TC_GAME_API bool Matches(Store::Record const& parent, Store::Record const& child, Link const& link);

    // The grid has no traversal order. Publish the visible part of a validated
    // forest from supports to children, without recursing or loading other cells.
    template<class Visit>
    void VisitParentFirst(std::unordered_map<uint64, Store::Record const*> const& batch, Visit visit)
    {
        std::unordered_set<uint64> seen;
        seen.reserve(batch.size());
        std::vector<Store::Record const*> path;
        for (auto const& [id, row] : batch)
        {
            for (auto current = row; current && seen.insert(current->Id).second; )
            {
                path.push_back(current);
                auto parent = batch.find(current->ParentId);
                current = parent != batch.end() ? parent->second : nullptr;
            }
            while (!path.empty())
            {
                visit(*path.back());
                path.pop_back();
            }
        }
    }

    // Validate a complete ID -> record snapshot, including disconnected components.
    // Mark each visited node with the start of its walk. A different mark means
    // the remaining path has already been checked. No recursion on stored data.
    template<class Records>
    bool Forest(Records const& rows)
    {
        std::unordered_map<uint64, uint64> visited;
        visited.reserve(rows.size());
        for (auto const& [id, row] : rows)
        {
            if (!id || id != row.Id)
                return false;
            auto const* current = &row;
            while (current->ParentId)
            {
                auto [it, firstVisit] = visited.emplace(current->Id, id);
                if (!firstVisit)
                {
                    if (it->second == id)
                        return false;
                    break;
                }
                auto parent = rows.find(current->ParentId);
                if (parent == rows.end() || !SameScope(*current, parent->second))
                    return false;
                current = &parent->second;
            }
        }
        return true;
    }
}

#endif
