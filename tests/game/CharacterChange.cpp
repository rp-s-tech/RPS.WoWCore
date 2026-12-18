#include "CharacterChange.h"
#include "tc_catch2.h"

TEST_CASE("Race update binds the selected gender and full GUID independently of extra flags", "[character-change]")
{
    PreparedStatementBase stmt(0, 4);
    constexpr uint64 guid = 0x10000002AULL;
    CharacterChange::BindRaceUpdate(stmt, RACE_DWARF, GENDER_FEMALE, guid);
    auto const& params = stmt.GetParameters();
    REQUIRE(params.size() == 4);
    CHECK(std::get<uint8>(params[0].data) == RACE_DWARF);
    CHECK(std::get<uint8>(params[1].data) == GENDER_FEMALE);
    CHECK(std::get<uint16>(params[2].data) == PLAYER_EXTRA_HAS_RACE_CHANGED);
    CHECK(std::get<uint64>(params[3].data) == guid);
}

TEST_CASE("Race and faction changes share eligibility at grant and redemption", "[character-change]")
{
    CHECK_FALSE(CharacterChange::IsEligible(9, CLASS_WARRIOR, 0, false));
    CHECK(CharacterChange::IsEligible(10, CLASS_WARRIOR, 0, false));
    CHECK_FALSE(CharacterChange::IsEligible(10, CLASS_WARRIOR, 0, true));
    CHECK_FALSE(CharacterChange::IsEligible(59, CLASS_DEATH_KNIGHT, 0, false));
    CHECK_FALSE(CharacterChange::IsEligible(60, CLASS_DEATH_KNIGHT, 609, false));
    CHECK(CharacterChange::IsEligible(60, CLASS_DEATH_KNIGHT, 0, false));
}

TEST_CASE("Only the service presented in the character list may be applied", "[character-change]")
{
    constexpr uint16 unrelated = AT_LOGIN_RESET_SPELLS | AT_LOGIN_RESURRECT;
    constexpr uint16 race = unrelated | AT_LOGIN_CHANGE_RACE;
    constexpr uint16 both = race | AT_LOGIN_CHANGE_FACTION;
    CHECK_FALSE(CharacterChange::CanApply(unrelated, AT_LOGIN_CHANGE_RACE));
    CHECK(CharacterChange::CanApply(race, AT_LOGIN_CHANGE_RACE));
    CHECK_FALSE(CharacterChange::CanApply(race, AT_LOGIN_CHANGE_FACTION));
    CHECK_FALSE(CharacterChange::CanApply(both, AT_LOGIN_CHANGE_RACE));
    CHECK(CharacterChange::CanApply(both, AT_LOGIN_CHANGE_FACTION));
    CHECK_FALSE(CharacterChange::CanApply(both | AT_LOGIN_CUSTOMIZE, AT_LOGIN_CHANGE_FACTION));
    CHECK_FALSE(CharacterChange::CanApply(both | AT_LOGIN_CUSTOMIZE, AT_LOGIN_CHANGE_RACE));
}
