#ifndef RPS_ROLEPLAY_PROPERTY_GUEST_POLICY_H
#define RPS_ROLEPLAY_PROPERTY_GUEST_POLICY_H

#include <cstdint>

namespace RpsProperty
{
    // The persistent scene ID is already the map's lookup key. These additional
    // fields distinguish addresses sharing a template and private preview copies.
    template <class Guid>
    struct InstanceKey
    {
        std::uint64_t UnitId = 0;
        std::uint32_t Generation = 0;
        Guid Previewer{};

        bool operator==(InstanceKey const&) const = default;

        constexpr bool Valid() const
        {
            // Only an unpublished owner visit can omit both unit and generation.
            return UnitId ? Generation != 0 : !Generation && Previewer == Guid{};
        }

        constexpr bool Admits(InstanceKey const& requested, Guid visitor, Guid owner, bool guest, bool snapshot) const
        {
            if (!Valid() || *this != requested || visitor == Guid{} || owner == Guid{}
                || guest != snapshot || (guest && !UnitId))
                return false;
            if (Previewer != Guid{})
                return guest && Previewer == visitor;
            return guest || visitor == owner;
        }
    };

    // A linked player between SetMap and AddPlayerToMap (or RemoveFromWorld
    // and ResetMap) must neither keep an empty instance alive nor block a rebuild.
    template <class Players>
    constexpr bool HasInteriorOccupant(Players const& players)
    {
        for (auto const& ref : players)
            if (ref.GetSource()->IsInWorld())
                return true;
        return false;
    }
}

#endif
