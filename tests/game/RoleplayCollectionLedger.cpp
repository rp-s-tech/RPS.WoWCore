#include "RoleplayCollectionLedger.h"
#include "catch2/catch_test_macros.hpp"

namespace
{
    namespace C = RpsCollection;

    C::Item Copy(C::Id key, C::Entry account = 10)
    {
        C::Item item;
        item.Key = key;
        item.Revision = 8;
        item.Account = account;
        item.Author = 77;
        item.Decor = 494;
        item.Colors = { 5, 0, 7 };
        return item;
    }

    C::Actor Builder(C::Id character, C::Entry account = 10)
    {
        C::Actor actor;
        actor.Character = character;
        actor.Account = account;
        actor.CanBuild = true;
        return actor;
    }

    C::Request RequestFor(C::Action action, C::Id revision, C::Id object = 0)
    {
        C::Request request;
        request.Op = action;
        request.ExpectedRevision = revision;
        request.NewObject = object;
        request.ScopeAllowed = true;
        request.Capacity = true;
        request.AuditId = 3;
        return request;
    }

    C::Item Place(C::Item const& item, C::Id object, C::Id character = 101)
    {
        auto change = C::Plan(Builder(character, item.Account), item, RequestFor(C::Action::Place, item.Revision, object));
        REQUIRE(change);
        return change.Next;
    }

    C::Item Furnish(C::Item const& item, C::Id property, C::Id object)
    {
        auto actor = Builder(101, item.Account);
        actor.CanDecorateHouse = true;
        auto request = RequestFor(C::Action::Place, item.Revision, object);
        request.Location = { C::Area::House, property, 5001, 7, 0, 1, 13 };
        auto change = C::Plan(actor, item, request);
        REQUIRE(change);
        return change.Next;
    }

    C::Item Mapped(C::Item const& item, C::Action action = C::Action::Convert)
    {
        auto request = RequestFor(action, item.Revision, item.Placed->Object);
        request.Mapping = { 2, 500, 494, 6372825, 6372825, 6372825, true, true, true, true, true };
        auto change = C::Plan(Builder(item.Placed->Placer, item.Account), item, request);
        REQUIRE(change);
        return change.Next;
    }
}

TEST_CASE("Ledger loads a consistent world snapshot or keeps the previous one", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    C::Item legacy = Copy(12);
    legacy.Source = C::Origin::Legacy;
    legacy.Go = 500;
    legacy.PairVersion = 2;
    C::Item placed = Place(Copy(11), 900);
    REQUIRE(ledger.Load({ legacy, placed, Copy(9), Copy(7, 20) }));
    CHECK(ledger.Available(10) == std::vector<C::Id>{ 9, 12 });
    CHECK(ledger.Available(20) == std::vector<C::Id>{ 7 });
    CHECK(ledger.Available(30).empty());

    CHECK_FALSE(ledger.Load({ Copy(1), Copy(1, 20) }));
    CHECK_FALSE(ledger.Load({ placed, Place(Copy(2), 900) }));
    CHECK_FALSE(ledger.Load({ placed, Mapped(Place(Copy(2), 900)) }));
    CHECK_FALSE(ledger.Load({ Copy(0) }));
    C::Item invalid = placed;
    invalid.Placed->Scale = 0;
    CHECK_FALSE(ledger.Load({ invalid }));
    C::Item go = placed;
    go.Kind = C::Form::GameObject;
    go.Go = 500;
    CHECK_FALSE(ledger.Load({ go }));
    C::Item house = placed;
    house.Placed->Location = { C::Area::House, 0, 5001 };
    CHECK_FALSE(ledger.Load({ house }));
    CHECK_FALSE(ledger.Find(1));
    REQUIRE(ledger.AtObject(900));
    CHECK(ledger.AtObject(900)->Key == 11);
    CHECK(ledger.Available(10) == std::vector<C::Id>{ 9, 12 });
    REQUIRE(ledger.Load({}));
    CHECK_FALSE(ledger.AtObject(900));
    CHECK(ledger.Available(10).empty());
}

TEST_CASE("A world and two houses can reserve and load the same local object number", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto world = Place(Copy(1), 900);
    auto first = Furnish(Copy(2), 42, 900);
    auto second = Furnish(Copy(3), 43, 900);
    auto duplicate = Furnish(Copy(4), 42, 900);
    REQUIRE(ledger.Load({ world, Copy(2), Copy(3), Copy(4) }));
    REQUIRE(ledger.Begin(first, 8));
    CHECK_FALSE(ledger.Begin(duplicate, 8));
    CHECK_FALSE(ledger.Begin(Place(Copy(2), 901), 8));
    REQUIRE(ledger.Begin(second, 8));
    CHECK(ledger.Busy(10));
    CHECK(ledger.Pending(2));
    CHECK(ledger.Available(10) == std::vector<C::Id>{ 4 });
    CHECK_FALSE(ledger.AtHouse(0, 900));
    CHECK_FALSE(ledger.AtHouse(42, 900));
    ledger.Finish(3, true);
    ledger.Finish(2, false);
    CHECK_FALSE(ledger.Busy(10));
    CHECK_FALSE(ledger.AtHouse(42, 900));
    CHECK(ledger.AtHouse(43, 900)->Key == 3);
    CHECK(ledger.AtObject(900)->Key == 1);
    REQUIRE(ledger.Begin(duplicate, 8));
    ledger.Finish(4, true);
    CHECK_FALSE(ledger.Load({ first, duplicate }));
    CHECK(ledger.AtHouse(42, 900)->Key == 4);
    REQUIRE(ledger.Load({ world, first, second }));
    CHECK(ledger.AtObject(900)->Key == 1);
    CHECK(ledger.AtHouse(42, 900)->Key == 2);
    CHECK(ledger.AtHouse(43, 900)->Key == 3);
    CHECK(ledger.Available(10).empty());
}

TEST_CASE("Home edits and returns keep the original author, source and dyes", "[RpsCollection][CollectionLedger]")
{
    for (auto source : { C::Origin::Personal, C::Origin::Legacy })
    {
        C::Ledger ledger;
        auto stock = Copy(1);
        stock.Source = source;
        REQUIRE(ledger.Load({ stock }));
        auto home = Furnish(stock, 42, 900);
        REQUIRE(ledger.Begin(home, stock.Revision));
        ledger.Finish(1, true);
        CHECK_FALSE(ledger.AtObject(900));
        auto edit = home;
        ++edit.Revision;
        edit.Placed->Position.X = 12;
        edit.Colors = { 1, 2, 3 };
        auto bad = edit;
        ++bad.Placed->Location.Scene;
        CHECK_FALSE(ledger.Begin(bad, home.Revision));
        bad = edit;
        ++bad.Placed->Location.Generation;
        CHECK_FALSE(ledger.Begin(bad, home.Revision));
        REQUIRE(ledger.Begin(edit, home.Revision));
        ledger.Finish(1, false);
        CHECK(ledger.AtHouse(42, 900)->Colors == stock.Colors);
        REQUIRE(ledger.Begin(edit, home.Revision));
        ledger.Finish(1, true);
        CHECK(ledger.AtHouse(42, 900)->Placed->Position.X == 12);

        auto request = RequestFor(C::Action::Return, edit.Revision);
        request.Location = edit.Placed->Location;
        auto back = C::Plan(Builder(101), edit, request);
        REQUIRE(back);
        REQUIRE(ledger.Begin(back.Next, edit.Revision));
        ledger.Finish(1, false);
        CHECK(ledger.AtHouse(42, 900)->Colors == edit.Colors);
        CHECK(ledger.Available(10).empty());
        REQUIRE(ledger.Begin(back.Next, edit.Revision));
        ledger.Finish(1, true);
        CHECK_FALSE(ledger.AtHouse(42, 900));
        CHECK(ledger.Available(10) == std::vector<C::Id>{ 1 });
        CHECK(ledger.Find(1)->Author == stock.Author);
        CHECK(ledger.Find(1)->Colors == edit.Colors);
        CHECK(ledger.Find(1)->Source == source);
        REQUIRE(ledger.Begin(Place(*ledger.Find(1), 900), back.Next.Revision));
        ledger.Finish(1, true);
        CHECK(ledger.AtObject(900)->Colors == edit.Colors);
    }
}

TEST_CASE("Home storage accepts only account-owned decor", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto home = Furnish(Copy(1), 42, 900);
    REQUIRE(ledger.Load({ home }));
    auto go = home;
    ++go.Revision;
    go.Kind = C::Form::GameObject;
    go.Go = 500;
    go.PairVersion = 2;
    CHECK_FALSE(ledger.Load({ go }));
    CHECK_FALSE(ledger.Begin(go, home.Revision));
    auto service = home;
    service.Key = 2;
    service.Revision = 1;
    service.Author = service.Placed->Placer;
    service.Account = 0;
    service.Placed->Object = 901;
    for (auto source : { C::Origin::Staff, C::Origin::Bound })
    {
        service.Source = source;
        CHECK_FALSE(ledger.Load({ service }));
        CHECK_FALSE(ledger.Begin(service, 0));
    }
    CHECK(ledger.AtHouse(42, 900)->Key == 1);
}

TEST_CASE("Only one character can reserve the last copy, including during a failed write", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto stock = Copy(0x100000001ULL);
    auto first = Place(stock, 900, 101);
    auto second = Place(stock, 901, 102);
    REQUIRE(ledger.Load({ stock, Copy(2, 20) }));
    CHECK_FALSE(C::Plan(Builder(103, 20), stock, RequestFor(C::Action::Place, stock.Revision, 902)));
    REQUIRE(ledger.Begin(first, stock.Revision));
    CHECK(ledger.Busy(10));
    CHECK_FALSE(ledger.Busy(20));
    CHECK(ledger.Pending(stock.Key));
    CHECK(ledger.Available(10).empty());
    CHECK_FALSE(ledger.AtObject(900));
    CHECK(ledger.Find(stock.Key)->Status == C::State::Stored);
    CHECK_FALSE(ledger.Begin(first, stock.Revision));
    CHECK_FALSE(ledger.Begin(second, stock.Revision));
    CHECK_FALSE(ledger.Begin(Place(Copy(2, 20), 900), 8));
    CHECK_FALSE(ledger.Load({}));
    CHECK(ledger.Available(20) == std::vector<C::Id>{ 2 });
    ledger.Finish(stock.Key, false);
    CHECK_FALSE(ledger.Busy(10));
    CHECK(ledger.Available(10) == std::vector<C::Id>{ stock.Key });
    REQUIRE(ledger.Begin(Place(Copy(2, 20), 900), 8));
    REQUIRE(ledger.Begin(second, stock.Revision));
    ledger.Finish(stock.Key, true);
    ledger.Finish(stock.Key, false);
    CHECK(ledger.Busy(20));
    ledger.Finish(2, true);
    REQUIRE(ledger.AtObject(901));
    CHECK(ledger.AtObject(901)->Placed->Placer == 102);
    CHECK_FALSE(ledger.Begin(first, stock.Revision));
    CHECK(ledger.Available(10).empty());
}

TEST_CASE("World edits and returns publish only after confirmation and preserve the dyed copy", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto placed = Place(Copy(1), 900);
    REQUIRE(ledger.Load({ placed, Copy(2, 20) }));
    auto edit = placed;
    ++edit.Revision;
    edit.Colors = { 1, 2, 3 };
    edit.Placed->Position.X = 12;
    REQUIRE(ledger.Begin(edit, placed.Revision));
    CHECK(ledger.AtObject(900)->Colors == placed.Colors);
    ledger.Finish(1, false);
    CHECK(ledger.AtObject(900)->Placed->Position.X == 0);
    REQUIRE(ledger.Begin(edit, placed.Revision));
    ledger.Finish(1, true);
    CHECK(ledger.AtObject(900)->Colors == edit.Colors);
    CHECK(ledger.AtObject(900)->Placed->Position.X == 12);

    auto back = C::Plan(Builder(101), edit, RequestFor(C::Action::Return, edit.Revision));
    REQUIRE(back);
    REQUIRE(ledger.Begin(back.Next, edit.Revision));
    CHECK(ledger.Available(10).empty());
    CHECK_FALSE(ledger.Begin(Place(Copy(2, 20), 900), 8));
    ledger.Finish(1, false);
    REQUIRE(ledger.AtObject(900));
    CHECK(ledger.AtObject(900)->Revision == edit.Revision);
    REQUIRE(ledger.Begin(back.Next, edit.Revision));
    ledger.Finish(1, true);
    CHECK_FALSE(ledger.AtObject(900));
    CHECK_FALSE(ledger.Begin(back.Next, edit.Revision));
    CHECK(ledger.Available(10) == std::vector<C::Id>{ 1 });
    CHECK(ledger.Find(1)->Colors == edit.Colors);
    CHECK(ledger.Find(1)->Author == placed.Author);
}

TEST_CASE("Ledger rejects invalid revisions, scope changes and copy substitutions", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto stock = Copy(1);
    auto placed = Place(Copy(2), 900);
    REQUIRE(ledger.Load({ stock, placed }));
    CHECK_FALSE(ledger.Begin(Place(stock, 900), stock.Revision));
    auto next = Place(stock, 901);
    CHECK_FALSE(ledger.Begin(next, 0));
    CHECK_FALSE(ledger.Begin(next, stock.Revision - 1));
    ++next.Revision;
    CHECK_FALSE(ledger.Begin(next, stock.Revision));
    ++stock.Revision;
    CHECK_FALSE(ledger.Begin(stock, stock.Revision - 1));

    ++placed.Revision;
    auto reject = [&](C::Item item) { CHECK_FALSE(ledger.Begin(item, placed.Revision - 1)); };
    auto bad = placed;
    ++bad.Account;
    reject(bad);
    bad = placed;
    ++bad.Decor;
    reject(bad);
    bad = placed;
    ++bad.Placed->Placer;
    reject(bad);
    bad = placed;
    ++bad.Placed->Object;
    reject(bad);
    bad = placed;
    ++bad.Placed->Location.Phase;
    reject(bad);
    bad = placed;
    bad.Placed.reset();
    bad.Status = C::State::Retired;
    reject(bad);
    bad.Status = C::State::Stored;
    bad.Colors = {};
    reject(bad);
    CHECK_FALSE(ledger.Busy(10));
}

TEST_CASE("Staff creation and retirement never credit a personal account", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto master = Builder(200, 30);
    master.Security = 2;
    master.Library = true;
    master.GmOn = true;
    auto create = C::PlaceStaff(master, 3, 494, RequestFor(C::Action::Place, 0, 900));
    REQUIRE(create);
    auto bad = create.Next;
    bad.Account = 30;
    CHECK_FALSE(ledger.Begin(bad, 0));
    REQUIRE(ledger.Begin(create.Next, 0));
    CHECK_FALSE(ledger.Find(3));
    CHECK_FALSE(ledger.AtObject(900));
    CHECK_FALSE(ledger.Begin(create.Next, 0));
    ledger.Finish(3, false);
    REQUIRE(ledger.Begin(create.Next, 0));
    ledger.Finish(3, true);
    REQUIRE(ledger.AtObject(900));
    CHECK_FALSE(ledger.Begin(create.Next, 0));
    auto go = create.Next;
    go.Kind = C::Form::GameObject;
    go.Go = 500;
    go.PairVersion = 2;
    ++go.Revision;
    CHECK_FALSE(ledger.Begin(go, 1));
    CHECK_FALSE(ledger.Load({ go }));
    auto remove = C::Plan(master, create.Next, RequestFor(C::Action::DeleteObject, 1));
    REQUIRE(remove);
    REQUIRE(ledger.Begin(remove.Next, 1));
    ledger.Finish(3, false);
    REQUIRE(ledger.AtObject(900));
    REQUIRE(ledger.Begin(remove.Next, 1));
    ledger.Finish(3, true);
    CHECK_FALSE(ledger.Find(3));
    CHECK_FALSE(ledger.AtObject(900));
    CHECK(ledger.Available(0).empty());
    CHECK(ledger.Available(30).empty());
}

TEST_CASE("Only a placed staff decor may become a temporary world projection", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto gm = Builder(200, 30);
    gm.Security = 2;
    gm.GmOn = gm.Library = true;
    auto created = C::PlaceStaff(gm, 3, 494, RequestFor(C::Action::Place, 0, 900));
    REQUIRE(created);
    auto const decor = created.Next;
    auto request = RequestFor(C::Action::Convert, decor.Revision, decor.Placed->Object);
    request.Mapping = { C::StaffPairVersion(1), 500, 494, 1, 1, 1, true, true, true, true, true };
    auto converted = C::Plan(gm, decor, request);
    REQUIRE(converted);
    auto const go = converted.Next;
    auto bad = go;
    bad.Revision = 1;
    CHECK_FALSE(ledger.Begin(bad, 0));
    REQUIRE(ledger.Load({ decor }));
    for (auto version : { 0u, 2u, 0x80000000u, 0xc0000000u })
    {
        bad = go;
        bad.PairVersion = version;
        CHECK_FALSE(ledger.Load({ bad }));
        CHECK_FALSE(ledger.Begin(bad, decor.Revision));
    }
    bad = go;
    bad.Decor = bad.PairVersion = 0;
    CHECK_FALSE(ledger.Load({ bad }));
    // A painted staff GO can be reloaded, but a form change must preserve
    // the colours already recorded against the original placement.
    auto painted = go;
    painted.Colors[0] = 2;
    C::Ledger reloaded;
    REQUIRE(reloaded.Load({ painted }));
    REQUIRE(reloaded.AtObject(900));
    CHECK(reloaded.AtObject(900)->Colors == painted.Colors);
    CHECK(reloaded.Available(30).empty());
    CHECK_FALSE(ledger.Begin(painted, decor.Revision));
    bad = go;
    ++bad.Placed->Position.X;
    CHECK_FALSE(ledger.Begin(bad, decor.Revision));
    bad = go;
    bad.Placed.reset();
    bad.Status = C::State::Retired;
    CHECK_FALSE(ledger.Begin(bad, decor.Revision));
    REQUIRE(ledger.Begin(go, decor.Revision));
    ledger.Finish(go.Key, false);
    CHECK(ledger.AtObject(900)->Kind == C::Form::Decor);
    REQUIRE(ledger.Begin(go, decor.Revision));
    ledger.Finish(go.Key, true);
    CHECK(ledger.AtObject(900)->PairVersion == go.PairVersion);
    REQUIRE(ledger.Load({ go }));
    ++painted.Revision;
    CHECK_FALSE(ledger.Begin(painted, go.Revision));
    bad = go;
    ++bad.Revision;
    ++bad.PairVersion;
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    request.ExpectedRevision = go.Revision;
    auto restored = C::Plan(gm, go, request);
    REQUIRE(restored);
    bad = restored.Next;
    bad.Go = go.Go;
    bad.PairVersion = go.PairVersion;
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    bad = restored.Next;
    bad.Status = C::State::Stored;
    bad.Placed.reset();
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    REQUIRE(ledger.Begin(restored.Next, go.Revision));
    ledger.Finish(go.Key, true);
    CHECK(ledger.AtObject(900)->Key == decor.Key);
    CHECK(ledger.AtObject(900)->PairVersion == 0);
    CHECK(ledger.AtObject(900)->Go == 0);
    CHECK(ledger.Available(0).empty());
    CHECK(ledger.Available(gm.Account).empty());
}

TEST_CASE("A conversion pins its pair without replacing the placement or publishing a failed edit", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto decor = Place(Copy(1), 900);
    auto go = Mapped(decor);
    REQUIRE(ledger.Load({ decor }));
    auto reject = [&](C::Item bad) { CHECK_FALSE(ledger.Begin(bad, decor.Revision)); };
    auto bad = go;
    ++bad.Placed->Object;
    reject(bad);
    bad = go;
    ++bad.Placed->Placer;
    reject(bad);
    bad = go;
    ++bad.Placed->Position.X;
    reject(bad);
    bad = go;
    bad.Placed->Rotation = { 0, 0, 1, 0 };
    reject(bad);
    bad = go;
    bad.Placed->Scale = 2;
    reject(bad);
    bad = go;
    ++bad.Colors[1];
    reject(bad);
    bad = go;
    bad.PairVersion = 0;
    reject(bad);
    REQUIRE(ledger.Begin(go, decor.Revision));
    CHECK(ledger.AtObject(900)->Kind == C::Form::Decor);
    ledger.Finish(1, false);
    CHECK(ledger.AtObject(900)->PairVersion == 0);
    REQUIRE(ledger.Begin(go, decor.Revision));
    ledger.Finish(1, true);
    CHECK(ledger.AtObject(900)->Kind == C::Form::GameObject);
    CHECK(ledger.Available(10).empty());

    auto restored = Mapped(go);
    bad = restored;
    ++bad.Go;
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    bad = restored;
    ++bad.PairVersion;
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    REQUIRE(ledger.Begin(restored, go.Revision));
    ledger.Finish(1, true);
    CHECK(ledger.AtObject(900)->Kind == C::Form::Decor);
    CHECK(ledger.AtObject(900)->PairVersion == 2);
    bad = Mapped(restored);
    ++bad.PairVersion;
    CHECK_FALSE(ledger.Begin(bad, restored.Revision));
}

TEST_CASE("A loaded personal GO returns directly to the shelf as the same decor", "[RpsCollection][CollectionLedger]")
{
    C::Ledger ledger;
    auto go = Mapped(Place(Copy(1), 900));
    REQUIRE(ledger.Load({ go }));
    auto back = Mapped(go, C::Action::Return);
    auto bad = back;
    bad.Kind = C::Form::GameObject;
    CHECK_FALSE(ledger.Load({ bad }));
    CHECK_FALSE(ledger.Begin(bad, go.Revision));
    REQUIRE(ledger.Begin(back, go.Revision));
    ledger.Finish(1, false);
    REQUIRE(ledger.AtObject(900));
    CHECK(ledger.AtObject(900)->Kind == C::Form::GameObject);
    CHECK(ledger.Available(10).empty());
    REQUIRE(ledger.Begin(back, go.Revision));
    ledger.Finish(1, true);
    CHECK_FALSE(ledger.AtObject(900));
    CHECK(ledger.Available(10) == std::vector<C::Id>{ 1 });
    CHECK(ledger.Find(1)->Kind == C::Form::Decor);
    CHECK(ledger.Find(1)->Colors == go.Colors);
    CHECK(ledger.Find(1)->PairVersion == go.PairVersion);
    auto placed = Place(back, 901);
    bad = placed;
    bad.Kind = C::Form::GameObject;
    CHECK_FALSE(ledger.Begin(bad, back.Revision));
    REQUIRE(ledger.Begin(placed, back.Revision));
    ledger.Finish(1, true);
    CHECK(ledger.AtObject(901)->Kind == C::Form::Decor);
}
