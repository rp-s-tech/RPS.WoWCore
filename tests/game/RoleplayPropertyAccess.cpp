#include "RoleplayPropertyAccessPolicy.h"
#include "catch2/catch_test_macros.hpp"

namespace Market = RpsProperty::Market;
namespace Policy = RpsProperty::Market::AccessPolicy;

TEST_CASE("A property key belongs to one character and cannot confer ownership", "[RpsProperty][access]")
{
    constexpr uint64 owner = (uint64(1) << 54) + 1;
    constexpr uint64 guest = owner + 1;
    Market::Unit home;
    home.Status = Market::Owned;
    home.Owner = owner;
    home.PaidUntil = 200;
    home.Keys[guest] = 150;
    CHECK(Policy::Reason(home, { owner }, 120) == "owner");
    CHECK(Policy::Reason(home, { guest }, 120) == "key");
    CHECK(Policy::Reason(home, { guest }, 150).empty());
    CHECK(Policy::Reason(home, { owner }, 200).empty());
    CHECK_FALSE(Policy::CanManage(home, guest, true));
    CHECK(Policy::CanManage(home, owner, false));
    home.Keys[guest] = 0;
    CHECK(Policy::Reason(home, { guest }, 199) == "key");
    CHECK(Policy::Reason(home, { guest }, 200).empty());
    home.PaidUntil += 100;
    CHECK(Policy::Reason(home, { guest }, 200) == "key");
    CHECK(Policy::Reason(home, { guest + 1 }, 200).empty());
}

TEST_CASE("A visitor loses entry only after the last valid grant is gone", "[RpsProperty][access]")
{
    Market::Unit home;
    home.Status = Market::Owned;
    home.Owner = 1;
    home.PaidUntil = 200;
    home.Keys[2] = 0;
    home.Access = Policy::Everyone | Policy::GroupOrRaid | Policy::GuildMembers;
    Policy::Viewer visitor{ 2, true, true };
    CHECK(Policy::Reason(home, visitor, 100) == "key");
    home.Keys.clear();
    CHECK(Policy::Reason(home, visitor, 100) == "public");
    home.Access &= ~Policy::Everyone;
    CHECK(Policy::Reason(home, visitor, 100) == "party");
    visitor.SameGroup = false;
    CHECK(Policy::Reason(home, visitor, 100) == "guild");
    visitor.SameGuild = false;
    CHECK(Policy::Reason(home, visitor, 100).empty());
    visitor.StaffVisit = true;
    CHECK(Policy::Reason(home, visitor, 100) == "staff");
    CHECK_FALSE(Policy::CanManage(home, visitor.Character, false));
}

TEST_CASE("A legacy lease requires a deadline and works without the new interiors", "[RpsProperty][access]")
{
    Market::Unit home;
    home.Id = home.TemplateId = 32;
    home.Status = Market::Owned;
    home.Owner = 1;
    CHECK_FALSE(Policy::Available(home, false, false));
    CHECK(Policy::Reason(home, { 1 }, 100).empty());
    home.PaidUntil = 101;
    CHECK(Policy::Available(home, false, false));
    CHECK(Policy::Reason(home, { 1 }, 100) == "owner");
    CHECK(Policy::Reason(home, { 1 }, 101).empty());
    CHECK_FALSE(Policy::Available(home, false, true));

    // A second address for the same template is part of the interiors extension.
    ++home.Id;
    CHECK_FALSE(Policy::Available(home, false, false));
    CHECK(Policy::Available(home, true, false));
}

TEST_CASE("Perpetual and starter homes require no deadline and respect closing", "[RpsProperty][access]")
{
    Market::Unit home;
    home.Id = home.TemplateId = 32;
    home.Owner = 1;
    home.Status = Market::Owned;
    home.Keys[2] = 100;
    for (uint8 contract : { uint8(1), uint8(2) })
    {
        home.Contract = contract;
        home.PaidUntil = 0;
        CHECK(Policy::Available(home, true, false));
        CHECK_FALSE(Policy::Available(home, false, false));
        CHECK_FALSE(Policy::Available(home, true, true));
        CHECK_FALSE(Policy::Expired(home, 100));
        CHECK(Policy::Reason(home, { 1 }, 100) == "owner");
        CHECK(Policy::Reason(home, { 2 }, 99) == "key");
        CHECK(Policy::Reason(home, { 2 }, 100).empty());
        home.PaidUntil = 150;
        CHECK_FALSE(Policy::Available(home, true, false));
        CHECK(Policy::Reason(home, { 1 }, 100).empty());
    }
    home.PaidUntil = 0;
    home.Contract = 3;
    CHECK_FALSE(Policy::Available(home, true, false));
}

TEST_CASE("A public property can be key-only and an unpublished one stays closed", "[RpsProperty][access]")
{
    Market::Unit home;
    home.Id = home.TemplateId = 32;
    home.Status = Market::Public;
    CHECK(Policy::Available(home, false, false));
    home.PaidUntil = 100;
    CHECK_FALSE(Policy::Available(home, true, false));
    home.PaidUntil = 0;
    CHECK(Policy::Reason(home, { 2 }, 100) == "public");
    CHECK_FALSE(Policy::CanManage(home, 2, false));
    CHECK(Policy::CanManage(home, 2, true));
    home.Access = Policy::ServerKeysOnly;
    CHECK(Policy::Reason(home, { 2 }, 100).empty());
    home.Keys[2] = 0;
    CHECK(Policy::Reason(home, { 2 }, 100) == "key");
    CHECK_FALSE(Policy::ValidMask(Market::Owned, Policy::ServerKeysOnly));
    CHECK_FALSE(Policy::ValidMask(Market::Public, Policy::GroupOrRaid));
    CHECK_FALSE(Policy::ValidMask(Market::Owned, 0x80000000));
    home.Access = Policy::Everyone;
    for (Market::State status : { Market::Closed, Market::Listed })
    {
        home.Status = status;
        CHECK(Policy::Reason(home, { 2, true, true, true }, 100).empty());
        CHECK_FALSE(Policy::CanManage(home, 2, true));
    }
}

TEST_CASE("A parked contract retains ownership without a visit or access rights", "[RpsProperty][access]")
{
    Market::Unit home;
    home.Id = home.TemplateId = 32;
    home.Owner = 1;
    home.Status = Market::Parked;
    home.Generation = 2;
    CHECK_FALSE(Policy::ValidContract(home));
    for (uint8 contract : { uint8(1), uint8(2) })
    {
        home.Contract = contract;
        CHECK(Policy::ValidContract(home));
        CHECK(Policy::Available(home, true, false));
        CHECK_FALSE(Policy::Available(home, false, false));
        CHECK_FALSE(Policy::ValidMask(home.Status, 0));
        CHECK_FALSE(Policy::CanManage(home, home.Owner, true));
        CHECK(Policy::Reason(home, { home.Owner }, 100).empty());
        CHECK(Policy::Reason(home, { 2, true, true, true }, 100).empty());
    }

    SECTION("Owned scene still attached") { home.PropertyId = 64; }
    SECTION("Missing owner") { home.Owner = 0; }
    SECTION("Lease deadline left over") { home.PaidUntil = 100; }
    SECTION("Guest keys left over") { home.Keys[2] = 0; }
    SECTION("Public access left over") { home.Access = Policy::Everyone; }
    SECTION("Unknown contract type") { home.Contract = 3; }
    CHECK_FALSE(Policy::ValidContract(home));
    CHECK(Policy::Reason(home, { 2 }, 100).empty());
}
