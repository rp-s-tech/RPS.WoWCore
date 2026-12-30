#include "RoleplayCollectionVisit.h"
#include "catch2/catch_test_macros.hpp"

#include <initializer_list>
#include <type_traits>
#include <utility>

namespace
{
    namespace V = RpsCollection::Visit;
    constexpr std::uint64_t Character = (std::uint64_t(1) << 54) + 1;
    constexpr std::uint64_t Owner = Character + 1;
    constexpr std::uint64_t VisitId = Character + 2;
    constexpr V::Actor Staff{ Character, 33, 5, 2, true, true, true, true, true };
    constexpr V::Home Lease{ { 47, 21, Owner, 3, 5001, V::Kind::Lease }, Owner, 200, true };
    constexpr V::Grant Decorator()
    {
        return V::Grant::Issue(Staff, Lease, V::Mode::Decorate, VisitId, 100, 30);
    }

    static_assert(!std::is_copy_constructible_v<V::Grant> && !std::is_copy_assignable_v<V::Grant>);
}

TEST_CASE("Staff directory settings, admission and decoration require separate permissions", "[RpsCollection][visit]")
{
    V::Actor actor = Staff;
    CHECK(V::CanList(actor));
    CHECK(V::CanConfigure(actor));
    CHECK(V::CanEnter(actor, Lease, V::Mode::Decorate, 100));
    actor.Configure = false;
    CHECK(V::CanList(actor));
    CHECK_FALSE(V::CanConfigure(actor));
    actor.Decorate = false;
    CHECK(V::CanEnter(actor, Lease, V::Mode::Inspect, 100));
    CHECK_FALSE(V::CanEnter(actor, Lease, V::Mode::Decorate, 100));
    actor.Enter = false;
    actor.Configure = true;
    CHECK(V::CanConfigure(actor));
    CHECK_FALSE(V::CanEnter(actor, Lease, V::Mode::Inspect, 100));
    actor.List = false;
    actor.Enter = true;
    actor.Decorate = true;
    CHECK_FALSE(V::CanList(actor));
    CHECK_FALSE(V::CanConfigure(actor));
    CHECK_FALSE(V::CanEnter(actor, Lease, V::Mode::Inspect, 100));
    CHECK_FALSE(V::CanEnter(actor, Lease, V::Mode::Decorate, 100));
}

TEST_CASE("A resume or denied request cannot mint a grant usable after login", "[RpsCollection][visit]")
{
    V::Actor actor = Staff;
    auto mode = V::Mode::Decorate;
    SECTION("Restore the former staff visit") { actor.LoginResume = true; }
    SECTION("Unrecognised intent") { mode = static_cast<V::Mode>(255); }
    SECTION("No decoration permission") { actor.Decorate = false; }
    SECTION("No directory permission") { actor.List = false; }
    CHECK_FALSE(V::CanEnter(actor, Lease, mode, 100));
    auto visit = V::Grant::Issue(actor, Lease, mode, VisitId, 100, 30);
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 101));
}

TEST_CASE("No staff action is possible without an active GM session", "[RpsCollection][visit]")
{
    V::Actor actor = Staff;
    SECTION("No character") { actor.Character = 0; }
    SECTION("No session") { actor.Session = 0; }
    SECTION("No permission snapshot") { actor.RightsRevision = 0; }
    SECTION("Rank below GM2") { actor.Security = 1; }
    SECTION("GM mode off even for administrator") { actor.Security = 3; actor.GmOn = false; }
    CHECK_FALSE(V::CanList(actor));
    CHECK_FALSE(V::CanConfigure(actor));
    CHECK_FALSE(V::CanEnter(actor, Lease, V::Mode::Inspect, 100));
    auto visit = Decorator();
    CHECK_FALSE(visit.Allows(V::Action::Decorate, actor, Lease, VisitId, 100));
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 101));
}

TEST_CASE("A test scene, shared template and active contract have different ownership rules", "[RpsCollection][visit]")
{
    for (std::uint32_t map : { 2783u, 5001u })
    {
        V::Home home{ { 47, 0, Owner, 0, map, V::Kind::Test }, 0, 0, true };
        CHECK(V::CanEnter(Staff, home, V::Mode::Decorate, 100));
        auto testVisit = V::Grant::Issue(Staff, home, V::Mode::Decorate, VisitId, 100, 30);
        CHECK(testVisit.Allows(V::Action::Decorate, Staff, home, VisitId, 129));
        home.Key.UnitId = 21;
        home.Key.Generation = 3;
        CHECK_FALSE(V::Available(home, 100));
        home.Key.Type = V::Kind::Public;
        CHECK(V::CanEnter(Staff, home, V::Mode::Decorate, 100));
        auto publicVisit = V::Grant::Issue(Staff, home, V::Mode::Inspect, VisitId + 1, 100, 30);
        CHECK(publicVisit.Allows(V::Action::Inspect, Staff, home, VisitId + 1, 129));
        home.UnitOwner = Owner;
        CHECK_FALSE(V::Available(home, 100));
        for (auto type : { V::Kind::Perpetual, V::Kind::Starter })
        {
            home.Key.Type = type;
            CHECK(V::CanEnter(Staff, home, V::Mode::Inspect, 100));
        }
        home.PaidUntil = 200;
        CHECK_FALSE(V::Available(home, 100));
        home.Key.Type = V::Kind::Lease;
        CHECK(V::Available(home, 199));
        CHECK_FALSE(V::Available(home, 200));
        home.UnitOwner = Character;
        CHECK_FALSE(V::Available(home, 100));
    }
}

TEST_CASE("Invalid and closed addresses never issue a usable visit", "[RpsCollection][visit]")
{
    V::Home home = Lease;
    SECTION("No scene") { home.Key.PropertyId = 0; }
    SECTION("No owner") { home.Key.Owner = 0; home.UnitOwner = 0; }
    SECTION("No address") { home.Key.UnitId = 0; }
    SECTION("Missing generation") { home.Key.Generation = 0; }
    SECTION("Wrong map") { home.Key.MapId = 1; }
    SECTION("Closed, listed or parked") { home.Key.Type = V::Kind::Unavailable; }
    SECTION("Closing or in transfer") { home.Active = false; }
    SECTION("Expired lease") { home.PaidUntil = 100; }
    CHECK_FALSE(V::CanEnter(Staff, home, V::Mode::Inspect, 100));
    auto visit = V::Grant::Issue(Staff, home, V::Mode::Inspect, VisitId, 100, 30);
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 100));
}

TEST_CASE("Loss of current visit eligibility is permanent even when the previous state returns", "[RpsCollection][visit]")
{
    V::Actor actor = Staff;
    V::Home home = Lease;
    auto id = VisitId;
    auto visit = Decorator();
    REQUIRE(visit.Allows(V::Action::Decorate, actor, home, id, 100));
    SECTION("Character changed") { ++actor.Character; }
    SECTION("Same character logged in again") { ++actor.Session; }
    SECTION("Login resume attempted") { actor.LoginResume = true; }
    SECTION("Permissions reloaded") { ++actor.RightsRevision; }
    SECTION("GM mode off") { actor.GmOn = false; }
    SECTION("GM switched off then on between checks") { actor.RightsRevision += 2; }
    SECTION("Directory revoked") { actor.List = false; }
    SECTION("Entry revoked") { actor.Enter = false; }
    SECTION("Decoration revoked") { actor.Decorate = false; }
    SECTION("Scene changed") { ++home.Key.PropertyId; }
    SECTION("Same template at another address") { ++home.Key.UnitId; }
    SECTION("New contract") { ++home.Key.Generation; }
    SECTION("Different map") { home.Key.MapId = 2783; }
    SECTION("Different owner") { ++home.Key.Owner; ++home.UnitOwner; }
    SECTION("Lease expired early") { home.PaidUntil = 110; }
    SECTION("Lease shortened but still active") { home.PaidUntil = 199; }
    SECTION("Home closed") { home.Active = false; }
    SECTION("Left the map") { id = 0; }
    CHECK_FALSE(visit.Allows(V::Action::Decorate, actor, home, id, 110));
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 111));
    CHECK_FALSE(visit.Allows(V::Action::Decorate, Staff, Lease, VisitId, 112));
}

TEST_CASE("A late callback from the previous visit cannot close the replacement", "[RpsCollection][visit]")
{
    auto actor = Staff;
    ++actor.Session;
    ++actor.RightsRevision;
    auto live = Decorator();
    auto replacement = V::Grant::Issue(actor, Lease, V::Mode::Inspect, VisitId + 1, 190, 30);
    live = std::move(replacement);
    CHECK_FALSE(replacement.Allows(V::Action::Inspect, actor, Lease, VisitId + 1, 191));
    CHECK_FALSE(live.Allows(V::Action::Decorate, Staff, Lease, VisitId, 115));
    CHECK(live.Allows(V::Action::Inspect, actor, Lease, VisitId + 1, 192));
    auto moved = std::move(live);
    CHECK_FALSE(live.Allows(V::Action::Inspect, actor, Lease, VisitId + 1, 193));
    CHECK(moved.Allows(V::Action::Inspect, actor, Lease, VisitId + 1, 193));
}

TEST_CASE("Inspection cannot escalate and decoration never confers ownership", "[RpsCollection][visit]")
{
    auto inspect = V::Grant::Issue(Staff, Lease, V::Mode::Inspect, VisitId, 100, 30);
    auto visit = Decorator();
    REQUIRE(inspect.Allows(V::Action::Inspect, Staff, Lease, VisitId, 100));
    CHECK_FALSE(inspect.Allows(V::Action::Decorate, Staff, Lease, VisitId, 100));
    REQUIRE(visit.Allows(V::Action::Decorate, Staff, Lease, VisitId, 100));
    for (auto op : { V::Action::Storage, V::Action::Withdraw, V::Action::Remove, V::Action::Transfer,
                     V::Action::Resume, static_cast<V::Action>(255) })
    {
        CHECK_FALSE(inspect.Allows(op, Staff, Lease, VisitId, 100));
        CHECK_FALSE(visit.Allows(op, Staff, Lease, VisitId, 100));
    }
    CHECK(visit.Allows(V::Action::Decorate, Staff, Lease, VisitId, 101));
    CHECK(inspect.Allows(V::Action::Inspect, Staff, Lease, VisitId, 101));
}

TEST_CASE("Visit TTL is half-open and a closed grant cannot be reused", "[RpsCollection][visit]")
{
    auto visit = Decorator();
    CHECK_FALSE(Decorator().Allows(V::Action::Inspect, Staff, Lease, VisitId, 99));
    CHECK(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 129));
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 130));
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 129));
    visit = Decorator();
    visit.Close();
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, Lease, VisitId, 101));
    auto empty = V::Grant::Issue(Staff, Lease, V::Mode::Inspect, VisitId, 100, 0);
    CHECK_FALSE(empty.Allows(V::Action::Inspect, Staff, Lease, VisitId, 100));
    auto missing = V::Grant::Issue(Staff, Lease, V::Mode::Inspect, 0, 100, 30);
    CHECK_FALSE(missing.Allows(V::Action::Inspect, Staff, Lease, 0, 100));
    auto longVisit = V::Grant::Issue(Staff, Lease, V::Mode::Decorate, VisitId, 100, UINT64_MAX);
    CHECK(longVisit.Allows(V::Action::Decorate, Staff, Lease, VisitId, 199));
    CHECK_FALSE(longVisit.Allows(V::Action::Decorate, Staff, Lease, VisitId, 200));
}

TEST_CASE("A grant cannot outlive or be revived by a lease extension", "[RpsCollection][visit]")
{
    auto visit = V::Grant::Issue(Staff, Lease, V::Mode::Decorate, VisitId, 100, 300);
    auto renewed = Lease;
    renewed.PaidUntil = 500;
    SECTION("Renewal before the initial deadline")
    {
        CHECK(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 199));
        CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 200));
    }
    SECTION("No intervening requests during the lapse")
    {
        CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 201));
    }
    SECTION("Extension subsequently shortened")
    {
        CHECK(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 101));
        renewed.PaidUntil = 450;
        CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 102));
        renewed.PaidUntil = 500;
        CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 103));
    }
    CHECK_FALSE(visit.Allows(V::Action::Inspect, Staff, renewed, VisitId, 202));
    auto fresh = V::Grant::Issue(Staff, renewed, V::Mode::Inspect, VisitId + 1, 202, 30);
    CHECK(fresh.Allows(V::Action::Inspect, Staff, renewed, VisitId + 1, 202));
}
