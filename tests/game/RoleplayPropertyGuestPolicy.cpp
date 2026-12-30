#include "RoleplayPropertyGuestPolicy.h"

#include <array>

namespace
{
    using Instance = RpsProperty::InstanceKey<std::uint64_t>;
    constexpr std::uint64_t Owner = 42;
    constexpr std::uint64_t Visitor = (std::uint64_t(1) << 54) + 1;
    constexpr Instance Home{ 7, 3 };
    constexpr Instance Preview{ 7, 3, Visitor };

    // Doors and portals leading to the same unit share a scene. A new lease
    // or a different address using the same template must not reuse it.
    static_assert(Home.Admits(Home, Owner, Owner, false, false));
    static_assert(Home.Admits(Home, Visitor, Owner, true, true));
    static_assert(!Home.Admits({ 8, 3 }, Visitor, Owner, true, true));
    static_assert(!Home.Admits({ 7, 4 }, Visitor, Owner, true, true));
    static_assert(!Home.Admits(Home, Visitor, Owner, false, false));
    static_assert(!Home.Admits(Home, Visitor, Owner, true, false));
    static_assert(!Home.Admits(Home, Owner, Owner, false, true));
    static_assert(!Home.Admits(Preview, Visitor, Owner, true, true));
    static_assert(!Preview.Admits(Home, Visitor, Owner, true, true));
    static_assert(Preview.Admits(Preview, Visitor, Owner, true, true));
    static_assert(!Preview.Admits(Preview, Visitor + 1, Owner, true, true));
    static_assert(!Preview.Admits(Preview, Visitor, Visitor, false, false));

    // Two addresses can point at one persisted GM template. Returning to the
    // same public room admits a different guest, a preview never does.
    constexpr Instance OtherPublic{ 8, 3 };
    constexpr Instance OtherPreview{ 8, 3, Visitor };
    constexpr Instance Reopened{ 7, 4 };
    constexpr Instance Draft{};
    static_assert(Home.Admits(Home, Visitor + 1, Owner, true, true));
    static_assert(!OtherPublic.Admits(Home, Visitor, Owner, true, true));
    static_assert(!OtherPreview.Admits(Preview, Visitor, Owner, true, true));
    static_assert(!Preview.Admits(OtherPreview, Visitor, Owner, true, true));
    static_assert(!Preview.Admits(Preview, 1, Owner, true, true));
    static_assert(!Reopened.Admits(Home, Visitor, Owner, true, true));
    static_assert(Reopened.Admits(Reopened, Visitor, Owner, true, true));
    static_assert(!Home.Admits(Home, 0, Owner, true, true));
    static_assert(!Home.Admits(Home, Visitor, 0, true, true));
    static_assert(Draft.Admits(Draft, Owner, Owner, false, false));
    static_assert(!Draft.Admits(Draft, Visitor, Owner, true, true));
    static_assert(!Instance{ 7, 0 }.Valid());
    static_assert(!Instance{ 0, 3 }.Valid());
    static_assert(!Instance{ 0, 0, Visitor }.Valid());

    struct Reference
    {
        bool InWorld;
        constexpr Reference const* GetSource() const { return this; }
        constexpr bool IsInWorld() const { return InWorld; }
    };

    // An owner logging out must not evict guests. Only the last real occupant
    // leaving should start the unload timer, including failed transfers.
    constexpr Reference Entering{ false }, Inside{ true }, Leaving{ false };
    static_assert(!RpsProperty::HasInteriorOccupant(std::array<Reference, 0>{}));
    static_assert(!RpsProperty::HasInteriorOccupant(std::array{ Entering }));
    static_assert(RpsProperty::HasInteriorOccupant(std::array{ Leaving, Inside }));
    static_assert(RpsProperty::HasInteriorOccupant(std::array{ Inside, Entering }));
    static_assert(!RpsProperty::HasInteriorOccupant(std::array{ Leaving, Leaving }));
}
