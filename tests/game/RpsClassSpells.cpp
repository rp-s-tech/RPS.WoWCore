#include "RpsClassSpells.h"
#include "tc_catch2.h"

TEST_CASE("RP automatic spell filter targets class lines, not the entire class category", "[rps-class-spells]")
{
    for (uint32 skill : { 795, 796, 798, 800, 804, 829, 840, 849, 904, 921, 924, 1848, 2810 })
        CHECK(RpsClassSpells::IsClassSkill(skill));

    for (uint32 skill : { SKILL_MOUNTS, SKILL_COMPANIONS, SKILL_RIDING, SKILL_MINING, SKILL_RACIAL_WORGEN })
        CHECK_FALSE(RpsClassSpells::IsClassSkill(skill));
}

TEST_CASE("Automatic class spells exclude attacks and pet summons but keep the controls", "[rps-class-spells]")
{
    for (uint32 spell : { 686, 56641, 688, 697, 883, 83242, 83243, 83244, 83245 })
        CHECK_FALSE(RpsClassSpells::Preserve(spell));

    for (uint32 spell : { 93321, 93322, 93375, 93376, 2641 })
        CHECK(RpsClassSpells::Preserve(spell));
}

TEST_CASE("Automatic class filter preserves RP actions, appearance slots and form prerequisites", "[rps-class-spells]")
{
    for (uint32 spell = 1500001; spell <= 1500013; ++spell)
        CHECK(RpsClassSpells::Preserve(spell));
    for (uint32 spell : { 1500030, 1500031, 1500032, 68996, 406087, 351239, 360022, 384590, 403617 })
        CHECK(RpsClassSpells::Preserve(spell));
    for (uint32 spell : { 768, 5487, 783, 159456, 276012, 276029, 114282, 24858, 197625, 210053, 228545, 2645, 125883 })
        CHECK(RpsClassSpells::Preserve(spell));
}
