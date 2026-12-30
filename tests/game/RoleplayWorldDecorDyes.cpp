#include "RoleplayWorldDecorDyes.h"
#include "catch2/catch_test_macros.hpp"

namespace
{
    namespace Dyes = RpsWorldDecor::Dyes;

    // HouseDecor 23870 has wood on channel 0 and general on channel 2 (UI order 1).
    // DyeColor 11 and 23 both consume red dye, whereas 3 consumes brown dye.
    uint32 SurfboardDye(std::size_t channel, uint32 dyeId)
    {
        if (channel != 0 && channel != 2)
            return 0;
        if (dyeId == 11 || dyeId == 23)
            return 274473;
        if (dyeId == 3)
            return 274469;
        return 0;
    }
}

TEST_CASE("World decor counts each changed channel even when two colors share an item", "[WorldDecor]")
{
    Dyes::Cost const redTwice{ { 274473, 2 } };
    Dyes::Cost const mixed{ { 274469, 1 }, { 274473, 1 } };
    REQUIRE(Dyes::Price({}, { 11, 0, 23 }, SurfboardDye) == redTwice);
    REQUIRE(Dyes::Price({}, { 11, 0, 11 }, SurfboardDye) == redTwice);
    REQUIRE(Dyes::Price({}, { 3, 0, 23 }, SurfboardDye) == mixed);
}

TEST_CASE("World decor charges only the replacement color", "[WorldDecor]")
{
    Dyes::Cost const brown{ { 274469, 1 } };
    REQUIRE(Dyes::Price({ 11, 0, 23 }, { 3, 0, 23 }, SurfboardDye) == brown);
}

TEST_CASE("World decor skips lookup for repeated and cleared colors", "[WorldDecor]")
{
    Dyes::Slots const current{ 11, 0, 23 };
    auto reject = [](std::size_t, uint32) -> uint32 { return 0; };
    REQUIRE(Dyes::Price(current, current, reject) == Dyes::Cost{});
    REQUIRE(Dyes::Price(current, {}, reject) == Dyes::Cost{});
    REQUIRE(Dyes::Price(current, { 11, 0, 0 }, reject) == Dyes::Cost{});
}

TEST_CASE("One invalid world decor channel rejects the entire dye change", "[WorldDecor]")
{
    REQUIRE_FALSE(Dyes::Price({}, { 11, 23, 0 }, SurfboardDye));
    REQUIRE_FALSE(Dyes::Price({}, { 11, 0, 99999 }, SurfboardDye));
}
