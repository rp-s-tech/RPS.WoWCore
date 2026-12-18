#include "RpsBarberShop.h"
#include "tc_catch2.h"

TEST_CASE("Barber command offers player, form and summon cosmetics only", "[rps-barber]")
{
    CHECK(RpsBarberShop::Features(0) == 67);
    CHECK(RpsBarberShop::Features(67) == 67);
    CHECK(RpsBarberShop::Features(1) == 65);
    CHECK(RpsBarberShop::Features(2) == 66);
    CHECK(RpsBarberShop::Features(4 | 16 | 32) == 64);
    CHECK(RpsBarberShop::Features(0xFFFFFFFFu) == 67);
}

TEST_CASE("Imp color requires a matching flame choice and model", "[rps-barber]")
{
    constexpr RpsBarberShop::SummonDisplay imp[] =
    {
        { 148, 3078, 32187, 8612, 54712, 113638 },
        { 148, 3078, 32187, 8612, 54711, 113645 }
    };
    uint32 flame = 54711;
    auto choices = [&flame](uint32 option) { return option == 3078 ? 32187u : option == 8612 ? flame : 0u; };
    CHECK(RpsBarberShop::ResolveSummonDisplay(imp, 148, choices) == 113645);
    CHECK(RpsBarberShop::ResolveSummonDisplay(imp, 176, choices) == 0);
    flame = 54712;
    CHECK(RpsBarberShop::ResolveSummonDisplay(imp, 0, choices) == 113638);
    flame = 0;
    CHECK(RpsBarberShop::ResolveSummonDisplay(imp, 0, choices) == 0);
}

TEST_CASE("Summon display requires an unambiguous saved selection", "[rps-barber]")
{
    constexpr RpsBarberShop::SummonDisplay felhunter[] = { { 176, 8475, 54412, 0, 0, 77398 } };
    auto choices = [](uint32 option) { return option == 8475 ? 54412u : 0u; };
    CHECK(RpsBarberShop::ResolveSummonDisplay(felhunter, 0, choices) == 77398);
    CHECK(RpsBarberShop::ResolveSummonDisplay(felhunter, 0, [](uint32) { return 0u; }) == 0);
    CHECK(RpsBarberShop::ResolveSummonDisplay({}, 0, choices) == 0);
    constexpr RpsBarberShop::SummonDisplay ambiguous[] = { felhunter[0], { 176, 8475, 54412, 0, 0, 113549 } };
    CHECK(RpsBarberShop::ResolveSummonDisplay(ambiguous, 0, choices) == 0);
}
