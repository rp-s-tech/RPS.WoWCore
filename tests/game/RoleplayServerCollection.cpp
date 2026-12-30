#include "RoleplayServerCollection.h"
#include "catch2/catch_test_macros.hpp"
#include <limits>

namespace
{
    namespace C = RpsCollection;

    C::Actor Player(C::Id id = 1, C::Entry account = 10)
    {
        C::Actor actor;
        actor.Character = id;
        actor.Account = account;
        actor.CanBuild = true;
        actor.CanDecorateHouse = true;
        return actor;
    }

    C::Actor Master()
    {
        C::Actor actor = Player(3, 30);
        actor.Security = 2;
        actor.GmOn = true;
        actor.Library = true;
        return actor;
    }

    C::Item Chair()
    {
        C::Item item;
        item.Key = 73;
        item.Revision = 8;
        item.Author = 77;
        item.Account = 10;
        item.Decor = 494;
        item.Colors = { 5, 0, 7 };
        return item;
    }

    C::Request At(C::Item const& item, C::Action action)
    {
        C::Request r;
        r.ExpectedRevision = item.Revision;
        r.ScopeAllowed = true;
        if (item.Placed)
            r.Location = item.Placed->Location;
        r.Op = action;
        r.Now = 100;
        r.AuditId = 93;
        r.NewObject = 123;
        r.Destination = { -4.5f, 19.0f, 1.0f };
        r.Capacity = true;
        r.Mapping = { 2, 536082, 494, 6372825, 6372825, 6372825, true, true, true, true, true };
        return r;
    }

    C::Item Place(bool house = false)
    {
        auto item = Chair();
        auto r = At(item, C::Action::Place);
        if (house)
            r.Location = { C::Area::House, 42, 5001, 7, 0, 1, 13 };
        auto result = C::Plan(Player(), item, r);
        REQUIRE(result);
        return result.Next;
    }
}

TEST_CASE("Shared shelf grants no control of a sibling character's placement", "[RpsCollection]")
{
    auto alt = Player(2);
    CHECK(C::CanWithdraw(alt, Chair()));
    CHECK_FALSE(C::CanWithdraw(Player(4, 20), Chair()));
    CHECK_FALSE(C::CanWithdraw(Master(), Chair()));
    auto item = Place();
    auto r = At(item, C::Action::Move);
    r.ExistingGrant = C::Grant{ item.Key, 2, r.Location, 999 };
    for (auto op : { C::Action::Move, C::Action::Return, C::Action::Convert })
    {
        r.Op = op;
        CHECK_FALSE(C::Plan(alt, item, r));
        CHECK(C::Plan(Player(), item, r));
    }
    auto returned = C::Plan(Player(), item, At(item, C::Action::Return));
    REQUIRE(returned);
    CHECK_FALSE(returned.Next.Placed);
    CHECK(returned.ClearGrants);
    CHECK(C::CanWithdraw(alt, returned.Next));
    auto placed = C::Plan(alt, returned.Next, At(returned.Next, C::Action::Place));
    REQUIRE(placed);
    CHECK(placed.Next.Placed->Placer == alt.Character);
    CHECK(placed.Next.Author == item.Author);
    CHECK(placed.Next.Colors == item.Colors);
    CHECK(C::Plan(alt, placed.Next, r).Result == C::Error::Stale);
}

TEST_CASE("World correction requires an audited GM2 right and returns only to the owner's account", "[RpsCollection]")
{
    auto item = Place();
    auto gm = Master();
    auto r = At(item, C::Action::Return);
    for (int level : {1, 2, 3})
        for (bool on : {false, true})
            for (bool correct : {false, true})
            {
                gm.Security = level;
                gm.GmOn = on;
                gm.CorrectDecor = correct;
                auto result = C::Plan(gm, item, r);
                CHECK(bool(result) == (level >= 2 && on && correct));
                if (result)
                {
                    CHECK(result.Next.Account == item.Account);
                    CHECK(result.Next.Status == C::State::Stored);
                    CHECK_FALSE(C::CanWithdraw(gm, result.Next));
                }
            }
    CHECK_FALSE(C::Plan(gm, item, At(item, C::Action::DeleteObject)));
    CHECK_FALSE(C::Plan(gm, item, At(item, C::Action::Convert)));
    r.AuditId = 0;
    CHECK_FALSE(C::Plan(gm, item, r));
    gm.GmOn = false;
    auto personal = Chair();
    personal.Account = gm.Account;
    CHECK(C::CanWithdraw(gm, personal));
}

TEST_CASE("Guest can change position only in one house before expiry", "[RpsCollection]")
{
    auto item = Place(true);
    auto owner = Player();
    owner.CanGrantHouseMove = true;
    auto visitor = Player(2, 20);
    visitor.CanBuild = visitor.CanDecorateHouse = false;
    auto r = At(item, C::Action::GrantMove);
    r.Recipient = visitor.Character;
    r.GrantUntil = 150;
    r.ValidRecipient = true;
    auto grant = C::Plan(owner, item, r);
    REQUIRE(grant);
    REQUIRE(grant.AllowMove);
    auto placed = grant.Next;
    auto request = At(placed, C::Action::Move);
    request.Destination.X += 1;
    CHECK_FALSE(C::Plan(visitor, placed, request));
    request.ExistingGrant = grant.AllowMove;
    auto moved = C::Plan(visitor, placed, request);
    REQUIRE(moved);
    CHECK(moved.Next.Placed->Position == request.Destination);
    CHECK(moved.Next.Placed->Rotation == placed.Placed->Rotation);
    CHECK(moved.Next.Placed->Placer == owner.Character);
    CHECK(moved.Next.Account == owner.Account);
    for (auto op : { C::Action::Return, C::Action::Convert, C::Action::GrantMove, C::Action::RevokeMove,
                     C::Action::DeleteObject, C::Action::ReassignObject, C::Action::Place })
    {
        auto bad = request;
        bad.Op = op;
        bad.ValidRecipient = true;
        bad.Recipient = 9;
        CHECK_FALSE(C::Plan(visitor, placed, bad));
    }
    auto invalid = request;
    invalid.ExistingGrant->Location.UnitId++;
    CHECK_FALSE(C::Plan(visitor, placed, invalid));
    invalid = request;
    invalid.Location.Generation++;
    CHECK_FALSE(C::Plan(visitor, placed, invalid));
    invalid = request;
    invalid.Now = 150;
    CHECK_FALSE(C::Plan(visitor, placed, invalid));
    invalid = request;
    invalid.Attached = true;
    CHECK_FALSE(C::Plan(visitor, placed, invalid));
    invalid = request;
    invalid.ExistingGrant->Actions = 0;
    CHECK_FALSE(C::Plan(visitor, placed, invalid));
    r.Op = C::Action::RevokeMove;
    r.ExpectedRevision = placed.Revision;
    auto revoked = C::Plan(owner, placed, r);
    REQUIRE(revoked);
    CHECK(revoked.Revoke == visitor.Character);
    CHECK(C::Plan(visitor, revoked.Next, request).Result == C::Error::Stale);
}

TEST_CASE("Conversion keeps a single identity, pose, owner, pair and all colors", "[RpsCollection]")
{
    auto item = Place();
    auto r = At(item, C::Action::Convert);
    auto actor = Player();
    r.NewObject = 600;
    auto go = C::Plan(actor, item, r);
    REQUIRE(go);
    CHECK(go.Next.Kind == C::Form::GameObject);
    CHECK(go.Next.Placed->Object == 600);
    CHECK(go.ClearGrants);
    auto reverse = At(go.Next, C::Action::Convert);
    auto restored = C::Plan(actor, go.Next, reverse);
    REQUIRE(restored);
    CHECK(restored.Next.Kind == C::Form::Decor);
    CHECK(restored.Next.Go == r.Mapping.Go);
    CHECK(restored.Next.PairVersion == r.Mapping.Version);
    CHECK(restored.Next.Colors == item.Colors);
    CHECK(restored.Next.Key == item.Key);
    CHECK(restored.Next.Account == item.Account);
    CHECK(restored.Next.Author == item.Author);
    CHECK(restored.Next.Placed->Position == item.Placed->Position);
    CHECK(restored.Next.Placed->Rotation == item.Placed->Rotation);
    CHECK(restored.Next.Placed->Scale == item.Placed->Scale);
    ++reverse.Mapping.Version;
    CHECK_FALSE(C::Plan(actor, go.Next, reverse));
    actor.CanBuild = false;
    CHECK_FALSE(C::Plan(actor, item, r));
    actor.CanBuild = true;
    for (int i = 0; i < 9; ++i)
    {
        auto bad = r;
        auto invalid = item;
        switch (i)
        {
            case 0: bad.Mapping.Enabled = false; break;
            case 1: bad.Mapping.GoFile++; break;
            case 2: bad.Capacity = false; break;
            case 3: bad.Mapping.StaticModel = false; break;
            case 4: bad.Mapping.Inert = false; break;
            case 5: bad.Mapping.CompatiblePivot = false; break;
            case 6: invalid.Placed->Scale = 4; break;
            case 7: invalid.Source = C::Origin::Legacy; break;
            case 8: invalid.Status = C::State::Offered; break;
        }
        CHECK_FALSE(C::Plan(actor, invalid, bad));
    }
    auto stored = Chair();
    CHECK(C::Plan(actor, stored, At(stored, C::Action::Convert)).Result == C::Error::Denied);
}

TEST_CASE("Collection always places decor and a later GO conversion returns as the original decor", "[RpsCollection]")
{
    auto stored = Chair();
    auto request = At(stored, C::Action::Place);
    // A previous client asking for a direct GO placement must fail closed.
    CHECK(C::Plan(Player(), stored, At(stored, static_cast<C::Action>(8))).Result == C::Error::Invalid);
    CHECK_FALSE(C::Plan(Master(), stored, request));
    CHECK_FALSE(C::Plan(Player(4, 20), stored, request));
    auto first = C::Plan(Player(), stored, request);
    REQUIRE(first);
    REQUIRE(first.Next.Placed);
    CHECK(first.Next.Kind == C::Form::Decor);
    CHECK(first.Next.Decor == stored.Decor);
    CHECK(first.Next.Colors == stored.Colors);
    CHECK(first.Next.Revision == stored.Revision + 1);
    auto convert = At(first.Next, C::Action::Convert);
    convert.NewObject = 456;
    auto go = C::Plan(Player(), first.Next, convert);
    REQUIRE(go);
    REQUIRE(go.Next.Placed);
    CHECK(go.Next.Status == C::State::Placed);
    CHECK(go.Next.Kind == C::Form::GameObject);
    CHECK(go.Next.Go == request.Mapping.Go);
    CHECK(go.Next.Revision == first.Next.Revision + 1);
    CHECK_FALSE(C::CanWithdraw(Player(), go.Next));

    auto invalid = go.Next;
    invalid.Status = C::State::Stored;
    invalid.Placed.reset();
    CHECK_FALSE(C::CanWithdraw(Player(), invalid));
    for (auto op : { C::Action::Place, C::Action::Convert })
        CHECK(C::Plan(Player(), invalid, At(invalid, op)).Result == C::Error::Invalid);

    auto returned = At(go.Next, C::Action::Return);
    returned.NewObject = 0; // No temporary world decor or extra scene space is needed.
    auto gm = Master();
    gm.CorrectDecor = true;
    for (auto actor : { Player(), gm })
    {
        auto result = C::Plan(actor, go.Next, returned);
        REQUIRE(result);
        CHECK(result.ClearGrants);
        CHECK_FALSE(result.Next.Placed);
        CHECK(result.Next.Status == C::State::Stored);
        CHECK(result.Next.Kind == C::Form::Decor);
        CHECK(result.Next.Key == stored.Key);
        CHECK(result.Next.Colors == stored.Colors);
        CHECK(result.Next.Account == stored.Account);
        CHECK(result.Next.Author == stored.Author);
        CHECK(result.Next.Decor == stored.Decor);
        CHECK(result.Next.PairVersion == request.Mapping.Version);
        CHECK(result.Next.Revision == go.Next.Revision + 1);
        CHECK(C::Plan(actor, result.Next, returned).Result == C::Error::Stale);
        auto again = At(result.Next, C::Action::Place);
        auto withPair = C::Plan(Player(2), result.Next, again);
        REQUIRE(withPair);
        CHECK(withPair.Next.Kind == C::Form::Decor);
        CHECK(withPair.Next.Key == stored.Key);
        again.Mapping = {}; // Original decor does not depend on continued availability of GO conversion.
        auto placed = C::Plan(Player(2), result.Next, again);
        REQUIRE(placed);
        CHECK(placed.Next.Kind == C::Form::Decor);
        CHECK(placed.Next.Colors == stored.Colors);
        auto storeDecor = At(placed.Next, C::Action::Return);
        storeDecor.Mapping = {};
        CHECK(C::Plan(Player(2), placed.Next, storeDecor));
    }
}

TEST_CASE("Rejected GO returns leave the house object and permissions in place", "[RpsCollection]")
{
    auto decor = Place(true);
    auto converted = C::Plan(Player(), decor, At(decor, C::Action::Convert));
    REQUIRE(converted);
    auto gm = Master();
    gm.CorrectDecor = true;
    auto go = converted.Next;
    auto r = At(go, C::Action::Return);
    r.ExistingGrant = C::Grant{go.Key, 4, r.Location, 999};
    CHECK_FALSE(C::Plan(Player(4, 20), go, r));
    CHECK_FALSE(C::Plan(Player(2), go, r));
    for (auto actor : { Player(), gm })
    {
        for (int i = 0; i < 11; ++i)
        {
            auto bad = r;
            auto item = go;
            switch (i)
            {
                case 0: bad.Mapping = {}; break;
                case 1: bad.Mapping.Enabled = false; break;
                case 2: ++bad.Mapping.Go; break;
                case 3: ++bad.Mapping.Decor; break;
                case 4: ++bad.Mapping.Version; break;
                case 5: ++bad.Mapping.DecorFile; break;
                case 6: bad.Mapping.StaticModel = false; break;
                case 7: bad.Mapping.CompatiblePivot = false; break;
                case 8: bad.Mapping.Inert = false; break;
                case 9: item.Placed->Scale = 4; break;
                case 10: bad.Mapping.Unambiguous = false; break;
            }
            auto result = C::Plan(actor, item, bad);
            CHECK(result.Result == C::Error::BadPair);
            CHECK_FALSE(result.ClearGrants);
            CHECK(result.Next.Key == 0);
        }
        auto blocked = r;
        blocked.Attached = true;
        CHECK(C::Plan(actor, go, blocked).Result == C::Error::Attached);
        blocked = r;
        blocked.Capacity = false;
        CHECK(C::Plan(actor, go, blocked).Result == C::Error::AtCapacity);
    }
    r.Op = C::Action::Move;
    CHECK(C::Plan(Player(4, 20), go, r));
}

TEST_CASE("A reconciled legacy placement can return only as non-tradable decor", "[RpsCollection]")
{
    auto legacy = Place();
    legacy.Kind = C::Form::GameObject;
    legacy.Go = 536082;
    legacy.Decor = 0;
    legacy.Source = C::Origin::Legacy;
    auto r = At(legacy, C::Action::Return);
    r.Mapping.Enabled = false;
    CHECK(C::Plan(Player(), legacy, r).Result == C::Error::BadPair);
    r.Mapping.Enabled = true;
    auto change = C::Plan(Player(), legacy, r);
    REQUIRE(change);
    CHECK(change.Next.Kind == C::Form::Decor);
    CHECK(change.Next.Decor == r.Mapping.Decor);
    CHECK(change.Next.Source == C::Origin::Legacy);
    CHECK(C::CanWithdraw(Player(), change.Next));
    auto placed = C::Plan(Player(), change.Next, At(change.Next, C::Action::Place));
    REQUIRE(placed);
    CHECK(placed.Next.Kind == C::Form::Decor);
    CHECK_FALSE(C::Plan(Player(), placed.Next, At(placed.Next, C::Action::Convert)));
}

TEST_CASE("Staff projections require the same audited placer and the same approved file in both directions", "[RpsCollection]")
{
    static_assert(C::StaffPairVersion(0) == 0);
    static_assert(C::StaffPairVersion(1) == 0x80000001u);
    static_assert(C::StaffPairVersion(0x3fffffffu) == 0xbfffffffu);
    static_assert(C::StaffPairVersion(0x40000000u) == 0);
    static_assert(C::StaffPairVersion(0xffffffffu) == 0);

    auto gm = Master();
    auto create = At(Chair(), C::Action::Place);
    create.ExpectedRevision = 0;
    auto placed = C::PlaceStaff(gm, 17, 494, create);
    REQUIRE(placed);
    auto const decor = placed.Next;
    auto request = At(decor, C::Action::Convert);
    request.Mapping.Version = C::StaffPairVersion(request.Mapping.File);
    auto converted = C::Plan(gm, decor, request);
    REQUIRE(converted);
    auto const go = converted.Next;
    CHECK(go.Go == request.Mapping.Go);
    CHECK(go.PairVersion == request.Mapping.Version);
    CHECK(go.Kind == C::Form::GameObject);
    CHECK(go.Source == C::Origin::Staff);
    CHECK(go.Account == 0);
    CHECK(go.Placed->Object == decor.Placed->Object);
    CHECK(go.Placed->Position == decor.Placed->Position);
    CHECK(converted.ClearGrants);

    for (auto const& item : { decor, go })
    {
        request.ExpectedRevision = item.Revision;
        auto denied = [&](auto modify)
        {
            auto actor = gm;
            auto copy = item;
            auto attempt = request;
            modify(actor, copy, attempt);
            CHECK_FALSE(C::Plan(actor, copy, attempt));
        };
        denied([](auto& actor, auto&, auto&) { actor.GmOn = false; });
        denied([](auto& actor, auto&, auto&) { actor.Security = 1; });
        denied([](auto& actor, auto&, auto&) { actor.Library = false; });
        denied([](auto& actor, auto&, auto&) { actor.CanBuild = false; });
        denied([](auto& actor, auto&, auto&) { ++actor.Character; actor.CorrectDecor = actor.ManageObjects = true; });
        denied([](auto&, auto& copy, auto&) { ++copy.Placed->Placer; });
        denied([](auto&, auto& copy, auto&) { copy.Account = 30; });
        auto painted = item;
        painted.Colors[2] = 9;
        auto const changed = C::Plan(gm, painted, request);
        REQUIRE(changed);
        CHECK(changed.Next.Colors == painted.Colors);
        CHECK(changed.Next.Source == C::Origin::Staff);
        CHECK_FALSE(C::CanWithdraw(gm, changed.Next));
        denied([](auto&, auto& copy, auto& r) { copy.Placed->Location = r.Location = { C::Area::House, 42, 5001 }; });
        denied([](auto&, auto&, auto& r) { r.AuditId = 0; });
        denied([](auto&, auto&, auto& r) { r.Attached = true; });
        denied([](auto&, auto&, auto& r) { ++r.NewObject; });
        denied([](auto&, auto&, auto& r) { r.Capacity = false; });
        denied([](auto&, auto&, auto& r) { r.Mapping.Enabled = false; });
        denied([](auto&, auto&, auto& r) { r.Mapping.Version = 2; });
        denied([](auto&, auto&, auto& r)
        {
            r.Mapping.File = r.Mapping.GoFile = r.Mapping.DecorFile = 0x40000000u;
            r.Mapping.Version = C::StaffPairVersion(r.Mapping.File);
        });
        denied([](auto&, auto&, auto& r) { ++r.Mapping.Version; });
        denied([](auto&, auto&, auto& r) { ++r.Mapping.GoFile; });
        denied([](auto&, auto&, auto& r) { ++r.Mapping.DecorFile; });
        denied([](auto&, auto&, auto& r) { ++r.Mapping.Decor; });
        denied([](auto&, auto&, auto& r) { r.Op = C::Action::Return; });
        for (auto invalid : { 0u, 0x40000000u, 0x80000001u })
            denied([invalid](auto&, auto&, auto& r)
            {
                r.Mapping.File = r.Mapping.GoFile = r.Mapping.DecorFile = invalid;
                r.Mapping.Version = 0x80000000u | invalid;
            });
    }

    auto spawn = go;
    spawn.Decor = spawn.PairVersion = 0;
    CHECK(C::IsValidItem(spawn));
    CHECK_FALSE(C::Plan(gm, spawn, request));
    auto wrong = request;
    ++wrong.Mapping.Go;
    CHECK_FALSE(C::Plan(gm, go, wrong));
    auto restored = C::Plan(gm, go, request);
    REQUIRE(restored);
    CHECK(restored.Next.Kind == C::Form::Decor);
    CHECK(restored.Next.Go == 0);
    CHECK(restored.Next.PairVersion == 0);
    CHECK(restored.Next.Decor == decor.Decor);
    CHECK(restored.Next.Source == decor.Source);
    CHECK(restored.Next.Key == decor.Key);
    CHECK(restored.Next.Author == decor.Author);
    CHECK(restored.Next.Account == 0);
    CHECK(restored.Next.Placed->Placer == decor.Placed->Placer);
    CHECK_FALSE(C::CanWithdraw(gm, restored.Next));
}

TEST_CASE("Staff placements never become stock; managing an ordinary GO preserves its author", "[RpsCollection]")
{
    auto gm = Master();
    auto r = At(Chair(), C::Action::Place);
    r.ExpectedRevision = 0;
    auto free = C::PlaceStaff(gm, 17, 500, r);
    REQUIRE(free);
    CHECK(free.Next.Kind == C::Form::Decor);
    CHECK(free.Next.Decor == 500);
    CHECK(free.Next.Go == 0);

    // A pre-existing command spawn belongs to the staff, independently of the catalog.
    auto spawn = free.Next;
    spawn.Kind = C::Form::GameObject;
    spawn.Go = 500;
    spawn.Decor = 0;
    for (auto const& item : { free.Next, spawn })
    {
        CHECK(item.Account == 0);
        CHECK(item.Placed->Placer == gm.Character);
        CHECK_FALSE(C::Plan(gm, item, At(item, C::Action::Return)));
        CHECK_FALSE(C::Plan(gm, item, At(item, C::Action::Convert)));
        auto retired = C::Plan(gm, item, At(item, C::Action::DeleteObject));
        REQUIRE(retired);
        CHECK(retired.Next.Status == C::State::Retired);
        CHECK_FALSE(C::CanWithdraw(Player(3, 30), retired.Next));
        CHECK_FALSE(C::Plan(Player(3, 30), item, At(item, C::Action::Return)));
    }
    auto manager = Master();
    manager.Character = 4;
    auto give = At(spawn, C::Action::ReassignObject);
    give.ValidRecipient = true;
    give.Recipient = 5;
    CHECK_FALSE(C::Plan(manager, spawn, give));
    manager.ManageObjects = true;
    CHECK_FALSE(C::Plan(manager, spawn, give));
    give.RecipientStaff = true;
    auto reassigned = C::Plan(manager, spawn, give);
    REQUIRE(reassigned);
    CHECK(reassigned.Next.Author == gm.Character);
    CHECK(reassigned.Next.Placed->Placer == 5);
    CHECK(reassigned.Next.Account == 0);
    CHECK_FALSE(C::Plan(gm, reassigned.Next, At(reassigned.Next, C::Action::DeleteObject)));
    CHECK(C::Plan(manager, reassigned.Next, At(reassigned.Next, C::Action::DeleteObject)));
}

TEST_CASE("Staff furnishing needs one editor ticket and a live visit to this exact unit", "[RpsCollection]")
{
    namespace V = C::Visit;
    V::Actor visitor{ 3, 71, 5, 2, true, true, true, false, true };
    V::Home home{ { 42, 13, 1, 7, 5001, V::Kind::Lease }, 1, 180, true };
    auto visit = V::Grant::Issue(visitor, home, V::Mode::Decorate, 81, 100, 25);
    C::Session editor;
    C::Session::Context current;
    current.Login = visitor.Session;
    current.Character = visitor.Character;
    current.BnetAccountId = 30;
    current.Security = visitor.Security;
    current.RightsRevision = visitor.RightsRevision;
    current.WorldSettings = current.GameMaster = current.Library = true;
    current.Location = C::Session::Scope::Home;
    current.Address = home.Key.PropertyId;
    current.UnitId = home.Key.UnitId;
    current.Map = home.Key.MapId;
    current.Layers = 1;
    current.ScopeGeneration = home.Key.Generation;
    REQUIRE(editor.Open(current) == C::Session::Mode::Service);
    auto ticket = editor.Issue(current);
    auto request = At(Chair(), C::Action::Place);
    request.ExpectedRevision = 0;
    request.Location = { C::Area::House, 42, 5001, 7, 0, 1, 13 };
    auto place = [&] {
        return C::PlaceDuringVisit(editor, ticket, current, visit, 81, visitor, home, 210, 494, request);
    };
    SECTION("Inspecting the same home does not confer placement rights")
    {
        visit = V::Grant::Issue(visitor, home, V::Mode::Inspect, 81, 100, 25);
        CHECK_FALSE(place());
    }
    SECTION("Two addresses with one template")
    {
        ++request.Location.UnitId;
        CHECK(place().Result == C::Error::BadScope);
        --request.Location.UnitId;
        CHECK(place().Result == C::Error::Stale);
    }
    SECTION("An unrelated staff identity cannot supply editor privileges")
    {
        ++visitor.Character;
        CHECK_FALSE(place());
    }
    SECTION("Expiry during a placement")
    {
        request.Now = 125;
        CHECK_FALSE(place());
    }
    SECTION("GM off and on invalidates even a fresh selection on the old visit")
    {
        ++current.RightsRevision;
        ++visitor.RightsRevision;
        CHECK(place().Result == C::Error::Stale);
        REQUIRE(editor.Open(current) == C::Session::Mode::Service);
        ticket = editor.Issue(current);
        CHECK(place().Result == C::Error::Denied);
    }
    SECTION("A successful confirmation never grants personal stock")
    {
        auto result = place();
        REQUIRE(result);
        CHECK(result.Next.Account == 0);
        CHECK(result.Next.Kind == C::Form::Decor);
        CHECK(result.Next.Decor == 494);
        CHECK(result.Next.Author == visitor.Character);
        REQUIRE(result.Next.Placed);
        CHECK(result.Next.Placed->Location == request.Location);
        CHECK(place().Result == C::Error::Stale);
    }
}

TEST_CASE("Moves reject a stale scene, malformed coordinates and busy items", "[RpsCollection]")
{
    auto item = Place();
    auto r = At(item, C::Action::Move);
    r.Location.Layers++;
    CHECK_FALSE(C::Plan(Player(), item, r));
    r.Location = item.Placed->Location;
    r.Destination.X = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(C::Plan(Player(), item, r));
    for (auto state : { C::State::Pending, C::State::Offered, C::State::Retired })
    {
        item.Status = state;
        CHECK(C::Plan(Player(), item, r).Result == C::Error::Busy);
    }
}
