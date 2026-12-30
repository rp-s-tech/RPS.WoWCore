#ifndef RPS_COLLECTION_BLUEPRINT_STOCK_H
#define RPS_COLLECTION_BLUEPRINT_STOCK_H

#include "RoleplayWorldDecorStore.h"
#include <algorithm>
#include <compare>
#include <map>
#include <vector>

namespace RpsCollection::BlueprintStock
{
    struct Need
    {
        uint32 Entry = 0;
        RpsWorldDecor::Dyes::Slots Colors{};
        auto operator<=>(Need const&) const = default;
    };

    struct Shortage
    {
        Need Model;
        uint32 Required;
        uint32 Available;
    };

    struct Plan
    {
        // One key per blueprint member in input order. A zero key is reserved
        // for a service placement. Never expose a partial selection.
        std::vector<uint64> Keys;
        std::vector<Shortage> Missing;
        explicit operator bool() const { return !Keys.empty() && Missing.empty(); }
    };

    // Use only the server's AccountStock snapshot. Selection consumes nothing.
    // Offer and Stage must still validate ownership, revision and pending writes.
    inline Plan Select(std::vector<Need> const& needs,
        std::vector<RpsWorldDecor::Store::StoredItem> const& stock, bool service)
    {
        if (needs.empty() || needs.size() > 128)
            return {};

        struct Bucket
        {
            std::vector<std::size_t> Members;
            uint32 Available = 0;
        };
        std::map<Need, Bucket> buckets;
        for (std::size_t i = 0; i < needs.size(); ++i)
        {
            Need const& need = needs[i];
            if (!need.Entry)
                return {};
            if (!service)
                buckets[need].Members.push_back(i);
        }

        Plan result;
        result.Keys.resize(needs.size());
        if (service)
            return result;

        // AccountStock is normally sorted by key. Reproduce the same assignment
        // for arbitrary input order without reordering the inventory itself.
        using Copy = RpsWorldDecor::Store::StoredItem;
        std::vector<Copy const*> ordered;
        ordered.reserve(stock.size());
        for (auto const& copy : stock)
            ordered.push_back(&copy);
        auto byId = [](Copy const* a, Copy const* b) { return a->Id < b->Id; };
        if (!std::is_sorted(ordered.begin(), ordered.end(), byId))
            std::sort(ordered.begin(), ordered.end(), byId);

        Copy const* previous = nullptr;
        for (Copy const* copy : ordered)
        {
            if (!copy->Id || !copy->Entry)
                return {};
            if (previous && previous->Id == copy->Id)
            {
                if (previous->Entry != copy->Entry || previous->Colors != copy->Colors)
                    return {};
                continue;
            }
            previous = copy;
            auto it = buckets.find({ copy->Entry, copy->Colors });
            if (it == buckets.end())
                continue;
            Bucket& bucket = it->second;
            if (bucket.Available < bucket.Members.size())
                result.Keys[bucket.Members[bucket.Available++]] = copy->Id;
        }
        for (auto const& [model, bucket] : buckets)
            if (bucket.Available < bucket.Members.size())
                result.Missing.push_back({ model, uint32(bucket.Members.size()), bucket.Available });
        if (!result.Missing.empty())
            result.Keys.clear();
        return result;
    }
}

#endif
