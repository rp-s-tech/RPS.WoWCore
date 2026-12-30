"""Use the production ledger and WORLD coordinator with the existing isolated session fixture."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

if __package__:
    from .test_server_collection_world import CONTEXT, RP
else:
    from test_server_collection_world import CONTEXT, RP


TRADE = r"""
using namespace RpsCollection;
using namespace RpsCollection::World;
namespace Store = RpsWorldDecor::Store;

Item copy(Id key, Entry account) {
    Item item;
    item.Key = key;
    item.Account = account;
    item.Author = 101;
    item.Decor = 70;
    item.Revision = 1;
    return item;
}

void stockAccess() {
    Player owner{{101},{42},1};
    Item personal = copy((Id(1) << 55) + 1,42);
    personal.Colors = {7,8,9};
    Item legacy = personal;
    ++legacy.Key;
    legacy.Source = Origin::Legacy;
    Item boundary = personal;
    boundary.Key = (Id(1) << 63);
    assert(!Trade::CanOffer(boundary,42,boundary.Revision));
    --boundary.Key;
    boundary.Revision = std::numeric_limits<Id>::max() - 2;
    assert(!Trade::CanOffer(boundary,42,boundary.Revision));
    --boundary.Revision;
    assert(Trade::CanOffer(boundary,42,boundary.Revision));
    Source = {legacy, personal, copy(10,49)};
    std::vector<Row> rows;
    assert(Load(rows));
    InitializeTradeStock(legacy.Key);
    auto check = [&](bool allowed) {
        auto stock = Store::AccountStock(owner);
        assert(stock.size() == 2 && stock[0].Id == personal.Key && stock[1].Id == legacy.Key);
        assert(stock[0].Colors == stock[1].Colors && stock[0].CanTrade == allowed && !stock[1].CanTrade);
    };
    check(true);
    Trade::Ready = false;
    check(false);
    Trade::Ready = true;
    Store::CanWrite = false;
    assert(Store::AccountStock(owner).empty());
    Store::CanWrite = true;
    for (auto mode : {WorldMode::Legacy, WorldMode::Denied, WorldMode::Service}) {
        owner.Mode = mode;
        assert(Store::AccountStock(owner).empty());
    }
    owner.Mode = WorldMode::Personal;
    Item next = personal;
    ++next.Revision;
    next.Account = 49;
    assert(ReserveTrade(next,personal.Revision,42));
    auto stock = Store::AccountStock(owner);
    assert(stock.size() == 1 && stock.front().Id == legacy.Key && !stock.front().CanTrade);
    Finish({personal.Key},false);
    check(true);
}

void transfer() {
    Item old = copy((Id(1) << 55) + 2,42);
    old.Revision = 5;
    old.Colors = {31,0,45};
    old.Go = 40;
    old.PairVersion = 3;
    Source = {copy(old.Key+1,49), old, copy(old.Key-1,49)};
    std::vector<Row> rows;
    assert(Load(rows));
    InitializeTradeStock(old.Key+1);
    auto const& ledger = Inventory();
    Player a{{101},{42},1}, b{{102},{42},2}, c{{103},{49},3};
    Row preview;
    preview.Owner = b.Id.Id;
    preview.BnetAccountId = old.Account;
    preview.Entry = old.Decor;
    preview.Id = Store::Offer(b,70,old.Key);
    assert(ResolveOffer(preview) && preview.Dyes == old.Colors);
    Item next = old;
    next.Revision++;
    next.Account = 49;
    for (bool success : {false,true}) {
        auto seller = Version(42), buyer = Version(49);
        assert(ReserveTrade(next,old.Revision,42));
        assert(Version(42) > seller && Version(49) > buyer && Version(99) == 0);
        assert(Busy(42) && Busy(49) && !Busy(99));
        assert(ledger.Pending(old.Key) && ledger.Find(old.Key)->Account == 42);
        assert(!ResolveOffer(preview) && !Store::Offer(a,70,old.Key) && !Store::Offer(c,70,old.Key));
        assert(Store::AccountStock(b).empty() && Store::AccountStock(c).size() == 2);
        assert(!ReserveTrade(next,old.Revision,42));
        Item placed = old;
        placed.Revision++;
        placed.Status = State::Placed;
        placed.Placed = Placement{};
        placed.Placed->Object = 3;
        placed.Placed->Placer = old.Author;
        placed.Placed->Location = {Area::House,81,5001,6,0,1,17};
        assert(IsValidItem(placed) && !ReserveHome(placed,old.Revision));
        seller = Version(42);
        buyer = Version(49);
        Finish({old.Key},success);
        assert(!Busy(42) && !Busy(49) && !ledger.Pending(old.Key));
        assert(Version(42) > seller && Version(49) > buyer);
        assert(ResolveOffer(preview) == !success);
        if (!success) {
            assert(ledger.Find(old.Key)->Revision == 5 && ledger.Find(old.Key)->Account == 42);
            assert(Store::AccountStock(a).size() == 1 && Store::AccountStock(c).size() == 2);
            assert(ReserveHome(placed,old.Revision) && !ReserveTrade(next,old.Revision,42));
            Finish({old.Key},false);
        }
    }
    auto const* saved = ledger.Find(old.Key);
    assert(saved && saved->Account == 49 && saved->Author == 101 && saved->Revision == 6);
    assert(saved->Colors == old.Colors && saved->Go == 40 && saved->PairVersion == 3);
    assert(ledger.Available(42).empty() && Store::Offer(c,70,old.Key));
    assert(ledger.Available(49) == std::vector<Id>({old.Key-1,old.Key,old.Key+1}));
    auto version = Version(49);
    Finish({old.Key},true);
    assert(version == Version(49) && !ReserveTrade(next,old.Revision,42));
    next.Account = 42;
    next.Revision++;
    assert(ReserveTrade(next,6,49));
    Finish({old.Key},true);
    assert(!ResolveOffer(preview)); // Back at the original owner, but a different revision.
    assert(ledger.Available(42) == std::vector<Id>{old.Key} && ledger.Available(49).size() == 2);
}

void merchant() {
    std::vector<Row> rows;
    assert(Load(rows));
    assert(!AllocateTradeItemId());
    InitializeTradeStock(1000); // Last persisted ID includes retired and unloaded copies.
    Item item = copy(AllocateTradeItemId(),42);
    assert(item.Key == 1001);
    assert(ReserveTrade(item,0,0) && Busy(42) && !Inventory().Find(item.Key));
    auto v = Version(42);
    Finish({item.Key},false);
    assert(!Busy(42) && !Inventory().Find(item.Key) && Version(42) > v);
    assert(!ReserveTrade(item,0,0));
    item.Key = AllocateTradeItemId();
    assert(item.Key == 1002 && ReserveTrade(item,0,0));
    Finish({item.Key},true);
    assert(Inventory().Available(42) == std::vector<Id>{item.Key});
    Item sale = item;
    sale.Revision++;
    sale.Status = State::Retired;
    for (bool success : {false,true}) {
        assert(ReserveTrade(sale,1,42) && Busy(42) && Inventory().Available(42).empty());
        assert(Inventory().Find(item.Key)->Status == State::Stored);
        auto before = Version(42);
        Finish({item.Key},success);
        assert(!Busy(42) && Version(42) > before);
        assert(bool(Inventory().Find(item.Key)) != success);
        assert(Inventory().Available(42).size() == (success ? 0u : 1u));
    }
    assert(!ReserveTrade(sale,1,42) && !ReserveTrade(item,0,0));
    InitializeTradeStock(2);
    assert(AllocateTradeItemId() == 1003);
    constexpr Id limit = Id(1) << 63;
    InitializeTradeStock(limit-2);
    assert(AllocateTradeItemId() == limit-1 && !AllocateTradeItemId());
}

void concurrent() {
    std::vector<Row> rows;
    assert(Load(rows));
    InitializeTradeStock(0);
    auto first = copy(AllocateTradeItemId(),42);
    assert(first.Key == 1 && ReserveTrade(first,0,0));
    auto second = copy(AllocateTradeItemId(),42);
    assert(second.Key == 2 && ReserveTrade(second,0,0));
    Finish({second.Key},true);
    assert(Busy(42) && Inventory().Available(42) == std::vector<Id>{2});
    Finish({first.Key},true);
    assert(!Busy(42) && Inventory().Available(42) == std::vector<Id>({1,2}));
    first.Revision++;
    second.Revision++;
    first.Account = 49;
    second.Account = 50;
    assert(ReserveTrade(first,1,42) && ReserveTrade(second,1,42));
    assert(Inventory().Available(42).empty() && Busy(42) && Busy(49) && Busy(50));
    Finish({first.Key},false);
    assert(Inventory().Available(42) == std::vector<Id>{1} && Busy(42) && !Busy(49) && Busy(50));
    Finish({second.Key},true);
    assert(!Busy(42) && !Busy(49) && !Busy(50));
    assert(Inventory().Available(42) == std::vector<Id>{1} && Inventory().Available(49).empty());
    assert(Inventory().Available(50) == std::vector<Id>{2});
}

void capacity() {
    // At 4999 the same final slot can be claimed by an incoming gift or a
    // merchant purchase. Trigger both orders and release it on rollback.
    static_assert(TradeOwnershipLimit == 5000);
    for (Id i=1; i<TradeOwnershipLimit; ++i)
        Source.push_back(copy(i,42));
    Source.front().Source = Origin::Legacy;
    Item& home = Source[1];
    home.Status = State::Placed;
    home.Placed = Placement{};
    home.Placed->Object = 3;
    home.Placed->Placer = home.Author;
    home.Placed->Location = {Area::House,81,5001,6,0,1,17};
    Item returned = home;
    returned.Status = State::Stored;
    returned.Placed.reset();
    returned.Revision++;
    Source.push_back(copy(6000,49));
    std::vector<Row> rows;
    assert(Load(rows));
    InitializeTradeStock(6000);
    Item gift = Source.back();
    gift.Account = 42;
    gift.Revision++;
    assert(HasTradeCapacity(42) && ReserveHome(returned,1) && HasTradeCapacity(42));
    assert(ReserveTrade(gift,1,49) && !HasTradeCapacity(42));
    auto purchase = copy(AllocateTradeItemId(),42);
    assert(!ReserveTrade(purchase,0,0) && !Inventory().Pending(purchase.Key));
    Finish({gift.Key},false);
    assert(HasTradeCapacity(42));
    purchase.Key = AllocateTradeItemId();
    assert(ReserveTrade(purchase,0,0) && !HasTradeCapacity(42));
    assert(!ReserveTrade(gift,1,49) && !Busy(49));
    Finish({purchase.Key},true);
    Finish({returned.Key},false);
    assert(!HasTradeCapacity(42) && ReserveHome(returned,1));
    Finish({returned.Key},true);
    assert(Inventory().Available(42).size() == 5000 && !HasTradeCapacity(42));
    auto outgoing = *Inventory().Find(purchase.Key);
    outgoing.Account = 49;
    outgoing.Revision++;
    assert(ReserveTrade(outgoing,1,42) && !HasTradeCapacity(42));
    assert(!ReserveTrade(gift,1,49));
    Finish({outgoing.Key},true);
    assert(HasTradeCapacity(42));
    InitializeTradeStock(purchase.Key,{{42,1},{51,5001}});
    assert(!HasTradeCapacity(42) && !HasTradeCapacity(51) && HasTradeCapacity(49));
    assert(!ReserveTrade(gift,1,49));
    // Preserve existing excess stock. Returning a placement and reducing
    // ownership are always possible even before the excess has been cleared.
    Source.push_back(purchase);
    Source.push_back(copy(purchase.Key+1,42));
    assert(Load(rows));
    InitializeTradeStock(purchase.Key+1);
    assert(!HasTradeCapacity(42) && !ReserveTrade(gift,1,49) && ReserveHome(returned,1));
    Finish({returned.Key},true);
    assert(Inventory().Available(42).size() == 5001);
    auto sale = purchase;
    sale.Revision++;
    sale.Status = State::Retired;
    assert(ReserveTrade(sale,1,42));
    Finish({sale.Key},true);
    assert(Inventory().Available(42).size() == 5000 && !HasTradeCapacity(42));
    outgoing = copy(3,49);
    assert(!ReserveTrade(outgoing,1,42)); // stale revision
    outgoing.Revision = 2;
    assert(ReserveTrade(outgoing,1,42));
    Finish({outgoing.Key},true);
    assert(HasTradeCapacity(42));
    InitializeTradeStock(Id(1) << 63);
    assert(!HasTradeCapacity(42) && !AllocateTradeItemId() && !ReserveTrade(gift,1,49));
}

void rejected() {
    Item old = copy(10,42);
    old.Colors = {1,2,3};
    Item legacy = old;
    legacy.Key = 11;
    legacy.Source = Origin::Legacy;
    Item placed = old;
    placed.Key = 12;
    placed.Status = State::Placed;
    placed.Placed = Placement{};
    placed.Placed->Object = 22;
    placed.Placed->Placer = old.Author;
    Item staff = placed;
    staff.Key = (Id(1) << 63) + 23;
    staff.Account = 0;
    staff.Source = Origin::Staff;
    staff.Placed->Object = 23;
    Ledger ledger;
    assert(ledger.Load({old,legacy,placed,staff}));
    auto moved = old;
    moved.Account = 49;
    moved.Revision++;
    assert(!ledger.Begin(moved,1));
    assert(!ledger.BeginTrade(moved,1,49) && !ledger.BeginTrade(moved,1,0) && !ledger.BeginTrade(moved,2,42));
    auto deny = [&](Item const& item) { assert(!ledger.BeginTrade(item,1,42) && !ledger.Pending(item.Key)); };
    auto wrong = moved; wrong.Author++; deny(wrong);
    wrong = moved; wrong.Colors[2]++; deny(wrong);
    wrong = moved; wrong.Decor++; deny(wrong);
    wrong = moved; wrong.Go = 40; wrong.PairVersion = 3; deny(wrong);
    wrong = moved; wrong.Kind = Form::GameObject; deny(wrong);
    wrong = moved; wrong.Account = 0; deny(wrong);
    wrong = moved; wrong.Account = 42; deny(wrong);
    wrong = moved; wrong.Placed = placed.Placed; deny(wrong);
    wrong = moved; wrong.Status = State::Retired; deny(wrong);
    wrong = moved; wrong.Status = State::Offered; deny(wrong);
    wrong = moved; wrong.Source = Origin::Legacy; deny(wrong);
    wrong = moved; wrong.Key = legacy.Key; deny(wrong);
    wrong = moved; wrong.Key = placed.Key; deny(wrong);
    wrong = moved; wrong.Key = staff.Key; deny(wrong);
    auto purchase = copy(15,42);
    assert(!ledger.Begin(purchase,0) && !ledger.BeginTrade(purchase,0,42));
    wrong = purchase; wrong.Key = Id(1) << 63; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Colors[1]++; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Go = 40; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Source = Origin::Legacy; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Source = Origin::Staff; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Status = State::Retired; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Author = 0; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = purchase; wrong.Account = 0; assert(!ledger.BeginTrade(wrong,0,0));
    wrong = old; wrong.Status = State::Retired; wrong.Revision++;
    assert(!ledger.Begin(wrong,1) && ledger.BeginTrade(wrong,1,42));
    ledger.Finish(wrong.Key,false);
    assert(!ledger.Busy(42) && !ledger.Busy(49));
    assert(ledger.Available(42) == std::vector<Id>({old.Key,legacy.Key}));
    assert(ledger.AtObject(22) && ledger.AtObject(23));
    Source = {old};
    std::vector<Row> rows;
    assert(Load(rows));
    InitializeTradeStock(100);
    CollectionOn = false;
    assert(!ReserveTrade(moved,1,42) && !Busy(42));
    CollectionOn = true;
    purchase.Key = AllocateTradeItemId();
    purchase.Decor = RpsWorldDecor::Models::Entry+1;
    assert(!ReserveTrade(purchase,0,0));
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string scenario = argv[1];
    if (scenario == "stock") stockAccess();
    else if (scenario == "transfer") transfer();
    else if (scenario == "merchant") merchant();
    else if (scenario == "concurrent") concurrent();
    else if (scenario == "capacity") capacity();
    else if (scenario == "rejected") rejected();
    else return 1;
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class TradeLedgerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Log", "ObjectAccessor", "Player", "RoleplayWorldDecor", "RoleplayWorldPlotMap", "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using uint32=std::uint32_t;\nusing uint64=std::uint64_t;\nusing int32=std::int32_t;\n")
        (tmp / "DatabaseEnvFwd.h").write_text("#pragma once\nusing CharacterDatabaseTransaction=void*;\n")
        (tmp / "StringFormat.h").write_text(
            "namespace Trinity { template<class... T> std::string StringFormat(T...) { return {}; } }\n")
        shutil.copyfile(RP / "RoleplayCollectionWorld.cpp", tmp / "RoleplayCollectionWorld.cpp")
        (tmp / "test.cpp").write_text(CONTEXT + TRADE)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "test.cpp", RP / "RoleplayServerCollection.cpp", "-o", "test"], cwd=tmp, check=True)

    def test_stock_grants_trade_only_to_available_personal_copies(self):
        subprocess.run([self.tmp / "test", "stock"], cwd=self.tmp, check=True)

    def test_transfer_reservation_rejects_stale_world_and_home_offers(self):
        subprocess.run([self.tmp / "test", "transfer"], cwd=self.tmp, check=True)

    def test_merchant_issue_and_retirement_only_publish_after_commit(self):
        subprocess.run([self.tmp / "test", "merchant"], cwd=self.tmp, check=True)

    def test_out_of_order_commits_and_partial_cancellation_preserve_shelf_order_and_busy(self):
        subprocess.run([self.tmp / "test", "concurrent"], cwd=self.tmp, check=True)

    def test_incoming_limit_counts_occupied_and_pending_copies_but_allows_returns(self):
        subprocess.run([self.tmp / "test", "capacity"], cwd=self.tmp, check=True)

    def test_invalid_transitions_leave_existing_collection_untouched(self):
        subprocess.run([self.tmp / "test", "rejected"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
