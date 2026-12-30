#ifndef RPS_WORLD_DECOR_PLAN_H
#define RPS_WORLD_DECOR_PLAN_H

#include "RoleplayWorldDecorGraph.h"
#include <cmath>
#include <limits>
#include <set>

namespace RpsWorldDecor::Graph
{
    struct Plan
    {
        Link Attachment;
        std::vector<Store::Record> Followers;
        std::unordered_map<uint64, Link> ResizedLinks;
        std::set<uint64> Locks;
    };

    // Work on a snapshot. Do not retain permissions, sessions or pointers to cache rows.
    // A split cuts only incident edges unless removing a root with dissolveRoot.
    // Moving an item carries its subtree.
    inline bool Prepare(std::unordered_map<uint64, Store::Record> const& rows,
        std::unordered_map<uint64, Link> const& edges, std::unordered_map<uint64, std::set<uint64>> const& children,
        Store::Record const& next, bool split, std::function<bool(uint64)> const& busy,
        std::function<bool(Store::Record const&)> const& allowed, Plan& out, bool dissolveRoot = false)
    {
        auto const old = rows.find(next.Id);
        if (!next.Id || busy(next.Id) || next.Revision == std::numeric_limits<uint64>::max()
            || (split && (next.ParentId || old == rows.end()))
            || (old != rows.end() && (old->second.Revision != next.Revision || !allowed(old->second)
                || (!split && !SameScope(old->second, next))))
            || (!split && !allowed(next)))
            return false;

        Plan result;
        result.Locks.insert(next.Id);
        // Reserve both paths to their roots. This serializes competing changes even
        // if two simultaneous reparent operations could create a cycle together.
        auto protectPath = [&](uint64 id)
        {
            std::set<uint64> path;
            while (id)
            {
                auto parent = rows.find(id);
                if (id == next.Id || parent == rows.end() || busy(id) || !path.insert(id).second)
                    return false;
                result.Locks.insert(id);
                id = parent->second.ParentId;
            }
            return true;
        };
        if (old != rows.end() && !protectPath(old->second.ParentId))
            return false;
        if (next.ParentId && (!protectPath(next.ParentId) || !allowed(rows.at(next.ParentId))
            || !Relative(rows.at(next.ParentId), next, result.Attachment)))
            return false;

        // Offsets are stored in yards. Only the resized support's own contact
        // points move radially. Its children keep their size and carry their
        // own descendants rigidly, even for a simultaneous rotation.
        double ratio = 1.0;
        if (!split && old != rows.end() && next.Scale != old->second.Scale)
        {
            if (!std::isfinite(old->second.Scale) || old->second.Scale <= 0 ||
                !std::isfinite(next.Scale) || next.Scale <= 0)
                return false;
            ratio = double(next.Scale) / double(old->second.Scale);
        }

        // A split has already cleared next.ParentId, even for an interior node.
        bool const dissolve = split && dissolveRoot && !old->second.ParentId;
        // Iterate breadth first. Copy the parent before growing Followers.
        for (std::size_t i = 0; i <= result.Followers.size(); ++i)
        {
            Store::Record const parent = i ? result.Followers[i - 1] : next;
            auto kids = children.find(parent.Id);
            if (kids == children.end())
                continue;
            for (uint64 id : kids->second)
            {
                auto row = rows.find(id);
                auto edge = edges.find(id);
                if (row == rows.end() || edge == edges.end() || row->second.ParentId != parent.Id
                    || edge->second.ParentId != parent.Id || !result.Locks.insert(id).second || busy(id)
                    || row->second.Revision == std::numeric_limits<uint64>::max() || !allowed(row->second))
                    return false;
                Store::Record child = row->second;
                if (split)
                {
                    if (!SameScope(old->second, child))
                        return false;
                    child.ParentId = 0;
                }
                else
                {
                    Link const* pose = &edge->second;
                    if (i == 0 && ratio != 1.0)
                    {
                        Link& adjusted = result.ResizedLinks.emplace(id, *pose).first->second;
                        adjusted.X *= ratio;
                        adjusted.Y *= ratio;
                        adjusted.Z *= ratio;
                        pose = &adjusted;
                    }
                    if (!Apply(parent, *pose, child) || !allowed(child))
                        return false;
                }
                result.Followers.push_back(child);
            }
            if (split && !dissolve)
                break;
        }
        out = std::move(result);
        return true;
    }
}

#endif
