#include "RpsAppearance.h"
#include "UpdateFields.h"
#include "tc_catch2.h"

TEST_CASE("RP appearance slots toggle independently of the permanent appearance", "[rps-appearance]")
{
    CHECK(RpsAppearance::SelectSlot(0, 1, 0) == 0);
    CHECK(RpsAppearance::SelectSlot(0, 1, 100) == 1);
    CHECK(RpsAppearance::SelectSlot(1, 2, 0) == 1);
    CHECK(RpsAppearance::SelectSlot(1, 2, 200) == 2);
    CHECK(RpsAppearance::SelectSlot(2, 3, 0) == 2);
    CHECK(RpsAppearance::SelectSlot(0, RpsAppearance::SlotForSpell(1500032), 213) == 3);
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

TEST_CASE("A nearby observer receives the entire NPC pose", "[rps-appearance]")
{
    UF::UnitData unit{};
    unit.MarkChanged(&UF::UnitData::StandState);
    unit.MarkChanged(&UF::UnitData::EmoteState);
    unit.MarkChanged(&UF::UnitData::SheatheState);
    auto mask = unit.GetChangesMask();
    UF::UnitData::FilterDisallowedFieldsMaskForFlag(mask, UF::UpdateFieldFlag::None);
    for (uint32 block = 0; block < decltype(mask)::BlockCount; ++block)
        CHECK(mask.GetBlock(block) == unit.GetChangesMask().GetBlock(block));
}

TEST_CASE("The model and druid form reach both existing observers and the owner", "[rps-appearance]")
{
    UF::UnitData unit{};
    unit.MarkChanged(&UF::UnitData::DisplayID);
    unit.MarkChanged(&UF::UnitData::ShapeshiftForm);
    unit.MarkChanged(&UF::UnitData::CreatureType);
    unit.MarkChanged(&UF::UnitData::NativeDisplayID);
    unit.MarkChanged(&UF::UnitData::DisplayScale);
    unit.MarkChanged(&UF::UnitData::MountDisplayID);
    unit.MarkChanged(&UF::UnitData::Flags);  // mounted
    unit.MarkChanged(&UF::UnitData::Flags2); // mirror image / outfit
    auto model = unit.GetChangesMask();
    unit.MarkChanged(&UF::UnitData::Critter); // owner only

    for (auto flags : { UF::UpdateFieldFlag::None, UF::UpdateFieldFlag::PartyMember,
                        UF::UpdateFieldFlag::UnitAll, UF::UpdateFieldFlag::Empath, UF::UpdateFieldFlag::Owner })
    {
        auto mask = unit.GetChangesMask();
        UF::UnitData::FilterDisallowedFieldsMaskForFlag(mask, flags);
        auto const& expected = flags == UF::UpdateFieldFlag::Owner ? unit.GetChangesMask() : model;
        for (uint32 block = 0; block < decltype(mask)::BlockCount; ++block)
            CHECK(mask.GetBlock(block) == expected.GetBlock(block));
    }
}
