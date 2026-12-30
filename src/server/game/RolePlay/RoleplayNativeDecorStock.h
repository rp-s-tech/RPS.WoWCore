#pragma once

#include "Define.h"
#include <array>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace RpsCollection::NativeDyes
{
    // Character stock and a property with the same numeric ID are unrelated.
    struct Scope
    {
        bool Property;
        uint64 Id;
    };

    struct Copy
    {
        uint8 SourceType = 0;
        std::string SourceValue;
        std::array<uint32, 3> Dyes{};
        bool operator==(Copy const&) const = default;
    };

    // An override names one of the catalog's free units. Never add Slots.size()
    // to the catalog quantity. A slot is relative to that entry's GUID band.
    using Slots = std::map<uint32, Copy>;
    class Stock
    {
    public:
        static constexpr uint32 SlotLimit = 100000;
        static constexpr uint32 EntryLimit = 1000000;
        auto const& All() const { return _slots; }
        bool Empty() const { return _slots.empty(); }
        Slots const& Get(uint32 entry) const;
        bool Put(uint32 entry, uint32 slot, Copy copy);
        std::optional<Copy> Take(uint32 entry, uint32 slot);
        bool Valid(uint32 entry, uint32 quantity, std::set<uint32> const& placed) const;
        std::vector<uint32> Free(uint32 entry, uint32 quantity, std::set<uint32> const& placed) const;

    private:
        std::map<uint32, Slots> _slots;
    };
}
