#include "RoleplayNativeDecorStock.h"
#include <algorithm>
#include <utility>

namespace RpsCollection::NativeDyes
{
    Slots const& Stock::Get(uint32 entry) const
    {
        static Slots const empty;
        auto it = _slots.find(entry);
        return it == _slots.end() ? empty : it->second;
    }

    bool Stock::Put(uint32 entry, uint32 slot, Copy copy)
    {
        // DECOR_SOURCE_STANDARD, DEFERRED, SPELL and ITEM. A ledger offer
        // must never become ordinary stock, even with no dye on any channel.
        if (!entry || entry >= EntryLimit || slot >= SlotLimit ||
            (copy.SourceType != 0 && copy.SourceType != 3 && copy.SourceType != 5 && copy.SourceType != 6) ||
            copy.SourceValue == "RPS_COLLECTION" || copy.SourceValue.size() > 512 ||
            copy.SourceValue.find('\0') != std::string::npos)
            return false;
        return _slots[entry].try_emplace(slot, std::move(copy)).second;
    }

    std::optional<Copy> Stock::Take(uint32 entry, uint32 slot)
    {
        auto it = _slots.find(entry);
        if (it == _slots.end())
            return std::nullopt;
        auto node = it->second.extract(slot);
        if (node.empty())
            return std::nullopt;
        if (it->second.empty())
            _slots.erase(it);
        return std::move(node.mapped());
    }

    bool Stock::Valid(uint32 entry, uint32 quantity, std::set<uint32> const& placed) const
    {
        auto const& copies = Get(entry);
        if (!entry || entry >= EntryLimit || copies.size() > quantity || quantity > SlotLimit ||
            placed.size() > SlotLimit - quantity || (!placed.empty() && *placed.rbegin() >= SlotLimit))
            return false;
        for (auto const& [slot, copy] : copies)
            if (placed.contains(slot))
                return false;
        return true;
    }

    std::vector<uint32> Stock::Free(uint32 entry, uint32 quantity, std::set<uint32> const& placed) const
    {
        std::vector<uint32> result;
        if (!Valid(entry, quantity, placed))
            return result;
        auto const& copies = Get(entry);
        result.reserve(quantity);
        uint32 ordinary = quantity - uint32(copies.size());
        for (uint32 slot = 0; ordinary; ++slot)
        {
            if (placed.contains(slot) || copies.contains(slot))
                continue;
            result.push_back(slot);
            --ordinary;
        }
        // Keep sparse identifiers stable across placement, removal and relog.
        for (auto const& [slot, copy] : copies)
            result.push_back(slot);
        if (!copies.empty())
            std::ranges::sort(result);
        return result;
    }
}
