#include "RpsAppearance.h"
#include "tc_catch2.h"

TEST_CASE("RP appearance slots toggle independently of the permanent appearance", "[rps-appearance]")
{
    CHECK(RpsAppearance::SelectSlot(0, 1, 0) == 0);
    CHECK(RpsAppearance::SelectSlot(0, 1, 100) == 1);
    CHECK(RpsAppearance::SelectSlot(1, 2, 0) == 1);
    CHECK(RpsAppearance::SelectSlot(1, 2, 200) == 2);
    CHECK(RpsAppearance::SelectSlot(2, 3, 300) == 3);
    CHECK(RpsAppearance::SelectSlot(3, 3, 300) == 0);
    // A saved choice can be turned off before its slot settings arrive from Lua.
    CHECK(RpsAppearance::SelectSlot(3, 3, 0) == 0);
}

TEST_CASE("RP appearance spell and aura IDs resolve to the same slot", "[rps-appearance]")
{
    CHECK(RpsAppearance::SlotForSpell(1500021) == 0);
    CHECK(RpsAppearance::SlotForSpell(1500030) == 1);
    CHECK(RpsAppearance::SlotForSpell(1500031) == 2);
    CHECK(RpsAppearance::SlotForSpell(1500032) == 3);
    CHECK(RpsAppearance::SlotForSpell(1500033) == 0);
}
