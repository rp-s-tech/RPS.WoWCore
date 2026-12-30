#ifndef RPS_WORLD_DECOR_DYES_H
#define RPS_WORLD_DECOR_DYES_H

#include "Define.h"
#include <array>
#include <cstddef>
#include <map>
#include <optional>

namespace RpsWorldDecor::Dyes
{
    using Slots = std::array<uint32, 3>;
    using Cost = std::map<uint32, uint32>;

    // Resolve by DecorDyeSlot.Channel, which can be sparse and differ from UI order.
    // A zero item rejects the whole change before any dye is consumed.
    template<class Resolve>
    std::optional<Cost> Price(Slots const& before, Slots const& after, Resolve&& resolve)
    {
        Cost cost;
        for (std::size_t channel = 0; channel < after.size(); ++channel)
        {
            if (!after[channel] || after[channel] == before[channel])
                continue;

            uint32 itemId = resolve(channel, after[channel]);
            if (!itemId)
                return std::nullopt;
            ++cost[itemId];
        }
        return cost;
    }
}

#endif
