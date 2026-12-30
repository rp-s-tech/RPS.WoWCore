#ifndef RPS_WORLD_STOCK_H
#define RPS_WORLD_STOCK_H

#include "RoleplayWorldDecorDyes.h"
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace RpsWorldDecor::WorldStock
{
    struct Row
    {
        uint32 Original = 0;
        uint32 Client = 0;
        Dyes::Slots Colors{};
        bool Placed = false;
    };

    // Each input row is one copy. Only variant counts go to the addon.
    // A valid empty snapshot has one page, a rejected snapshot has none.
    inline std::vector<std::string> Pages(uint64 serial, uint64 generation, std::vector<Row> const& items)
    {
        if (!serial || !generation || items.size() > std::numeric_limits<uint32>::max())
            return {};

        struct Counts
        {
            uint32 Free = 0;
            uint32 Placed = 0;
        };
        using Variant = std::tuple<uint32, uint32, Dyes::Slots>;
        std::map<Variant, Counts> variants;
        for (Row const& item : items)
        {
            if (!item.Original || !item.Client)
                return {};
            auto& counts = variants[{ item.Original, item.Client, item.Colors }];
            if (item.Placed)
                ++counts.Placed;
            else
                ++counts.Free;
        }

        constexpr std::size_t MaxBytes = 235;
        constexpr std::size_t MaxParts = 4096;
        std::string const prefix = "S|" + std::to_string(serial) + "|" + std::to_string(generation) + "|";
        // Reserve both part numbers before the final number of pages is known.
        std::size_t const capacity = MaxBytes - prefix.size() - 2 * (std::to_string(MaxParts).size() + 1);
        std::vector<std::string> pages(1);
        for (auto const& [variant, counts] : variants)
        {
            auto const& [original, client, colors] = variant;
            std::string const row = std::to_string(original) + "," + std::to_string(client)
                + "," + std::to_string(colors[0]) + "," + std::to_string(colors[1]) + "," + std::to_string(colors[2])
                + "," + std::to_string(counts.Free) + "," + std::to_string(counts.Placed);
            if (pages.back().size() + 1 + row.size() > capacity)
            {
                if (pages.size() == MaxParts)
                    return {};
                pages.emplace_back();
            }
            if (!pages.back().empty())
                pages.back() += ';';
            pages.back() += row;
        }
        std::string const total = "|" + std::to_string(pages.size()) + "|";
        for (std::size_t i = 0; i < pages.size(); ++i)
            pages[i].insert(0, prefix + std::to_string(i + 1) + total);
        return pages;
    }
}

#endif
