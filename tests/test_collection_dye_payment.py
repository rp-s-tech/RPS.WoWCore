"""Compile the shared dye payment and home SQL builder against a recording inventory."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
RP = ROOT / "src/server/game/RolePlay"


PROBE = r"""
#include "RoleplayHousingResult.h"
#include "RoleplayDecorDyePayment.h"
#include "RoleplayDecorDyeRecovery.h"
#include "AsyncCallbackProcessor.h"
#include <algorithm>
#include <cassert>
#include <format>
#include <functional>
#include <iostream>
#include <string>
#include <utility>

namespace Trinity {
    template<typename... Args> std::string StringFormat(std::format_string<Args...> sql, Args&&... args) {
        return std::format(sql, std::forward<Args>(args)...);
    }
}
struct Recorder {
    std::vector<std::string> statements;
    bool pinned = false;
    void RequireSession() { pinned = true; }
    void Append(char const* sql) { statements.emplace_back(sql); }
    template<typename... Args> void PAppend(std::format_string<Args...> sql, Args&&... args) {
        statements.emplace_back(std::format(sql,std::forward<Args>(args)...));
    }
    bool has(std::string_view text) const {
        return std::ranges::any_of(statements, [&](auto const& line) { return line.find(text) != std::string::npos; });
    }
};
struct Slot { int32 Channel; };
struct {
    std::vector<Slot const*> GetDyeSlotsForDecor(uint32 entry) {
        static Slot wood{0}, metal{1}, general{2};
        if (entry == 23870) return {&wood,&general};
        if (entry == 26711 || entry == 26708) return {&wood,&metal,&general};
        return {};
    }
} sHousingMgr;
struct Color { int32 ItemID; };
struct {
    Color const* LookupEntry(uint32 id) {
        static Color brown{274469}, steel{274468}, red{274473}, invalid{0};
        if (id == 11 || id == 23) return &red;
        if (id == 3) return &brown;
        if (id == 13) return &steel;
        if (id == 41) return &invalid;
        return nullptr;
    }
} sDyeColorStore;
enum class HighGuid { Player, Item };
struct Guid {
    uint64 id;
    uint64 GetCounter() const { return id; }
    template<HighGuid> static Guid Create(uint64 guid) { return {guid}; }
};
using ObjectGuid = Guid;
enum ItemUpdateState { ITEM_NEW, ITEM_CHANGED, ITEM_UNCHANGED };
enum ItemSearchLocation { Inventory = 1, ReagentBank = 2, Bank = 4 };
enum class ItemSearchCallbackResult { Continue, Stop };
enum class ItemContext { NONE };
struct Item {
    uint32 entry, count;
    uint64 guid;
    ItemSearchLocation location = Inventory;
    bool trade = false;
    ItemUpdateState state = ITEM_UNCHANGED;
    uint32 GetEntry() const { return entry; }
    uint32 GetCount() const { return count; }
    bool IsInTrade() const { return trade; }
    ItemUpdateState GetState() const { return state; }
    void SetState(ItemUpdateState s,Player*) { state = s; }
    Guid GetGUID() const { return {guid}; }
    static Item* CreateItem(uint32 entry,uint32 count,ItemContext) { return new Item{entry,count,0}; }
    void SaveToDB(Recorder* tx) { tx->PAppend("attach {} {}",entry,count); }
    static void DeleteFromInventoryDB(Recorder* tx, uint64 id) { tx->PAppend("inventory-delete {}",id); }
    static void DeleteFromDB(Recorder* tx, uint64 id) { tx->PAppend("item-delete {}",id); }
};
using ItemPosCountVec = std::vector<uint32>;
constexpr int NULL_BAG = 0, NULL_SLOT = 0, EQUIP_ERR_OK = 0;
struct TradeData {
    uint64 offered;
    bool HasItem(ObjectGuid guid) const { return offered == guid.GetCounter(); }
};
struct Player {
    std::vector<Item> items;
    bool space = true, throttle = true;
    uint32 login = 7;
    std::map<uint32,uint32> receipts,mail;
    Recorder* nestedSave = nullptr;
    TradeData* tradeData = nullptr;
    TradeData* GetTradeData() const { return tradeData; }
    Guid GetGUID() const { return {101}; }
    uint32 GetInGameTime() const { return login; }
    Player* GetSession() { return this; }
    bool CheckHousingDecorThrottle() const { return throttle; }
    bool PlayerLogout() const { return false; }
    Item const* GetItemByGuid(Guid id) const {
        for (auto const& item : items) if (item.guid == id.id) return &item;
        return nullptr;
    }
    void ForEachItem(int mask, auto cb) {
        for (auto& i : items)
            if ((mask & i.location) && cb(&i) == ItemSearchCallbackResult::Stop) break;
    }
    void DestroyItemCount(Item* stack, uint32& count, bool) {
        assert(stack->count >= count && !stack->trade);
        stack->count -= count; count = 0;
        stack->state = ITEM_CHANGED;
    }
    void SaveInventoryAndGoldToDB(Recorder* tx) {
        RpsWorldDecor::Dyes::Recovery::RecordSave(*this,tx);
        for (auto& i : items) i.state = ITEM_UNCHANGED;
        tx->Append("save inventory");
    }
    int CanStoreNewItem(int,int,ItemPosCountVec&,uint32,uint32) const { return space ? EQUIP_ERR_OK : 1; }
    bool AddItem(uint32 id,uint32 n) {
        receipts[id] += n;
        if (nestedSave) SaveInventoryAndGoldToDB(nestedSave);
        return true;
    }
    void SendItemRetrievalMail(uint32 id,uint32 n,ItemContext) { mail[id] += n; }
};
namespace ObjectAccessor {
    Player* current = nullptr;
    Player* FindConnectedPlayer(Guid) { return current; }
}
struct ChatHandler {
    explicit ChatHandler(Player*) {}
    void SendSysMessage(char const*) {}
};
unsigned errors = 0;
void recordError(auto const&...) { ++errors; }
#define TC_LOG_ERROR(...) recordError(__VA_ARGS__)
#include "RoleplayDecorDyePayment.cpp"
struct MailReceiver { uint64 id; };
constexpr int MAIL_CREATURE = 3;
struct MailSender { int type; int from; };
struct MailDraft {
    MailDraft(char const*,char const*) {}
    std::vector<Item*> items;
    void AddItem(Item* item) { items.push_back(item); }
    void SendMailTo(Recorder* tx, MailReceiver receiver, MailSender sender) {
        assert(sender.from == 34337 && receiver.id == 101);
        for (auto item : items) delete item;
        tx->Append("send");
    }
};
struct Field {
    uint64 value;
    uint64 GetUInt64() const { return value; }
    uint32 GetUInt32() const { return uint32(value); }
};
struct Row {
    std::vector<std::array<Field,5>> rows;
    size_t index = 0;
    Field* Fetch() { return rows.at(index).data(); }
    bool NextRow() { return ++index < rows.size(); }
    void add(uint64 nonce, uint32 a, uint32 b, uint32 c) {
        rows.push_back({Field{101},Field{nonce},Field{a},Field{b},Field{c}});
    }
};
using QueryResult = Row*;
Row result;
struct TransactionCallback {
    std::function<void(bool)> done;
    void AfterComplete(auto fn) { done = fn; }
};
struct QueryCallback {
    std::function<void(QueryResult)> done;
    QueryCallback&& WithCallback(auto fn) { done = fn; return std::move(*this); }
};
bool acknowledged = true;
bool InvokeAsyncCallbackIfReady(TransactionCallback& cb) { cb.done(acknowledged); return true; }
bool InvokeAsyncCallbackIfReady(QueryCallback& cb) {
    result.index = 0;
    cb.done(result.rows.empty() ? nullptr : &result);
    return true;
}
using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;
struct {
    unsigned commits = 0;
    Recorder out;
    std::string verification;
    bool installed = true;
    Row* Query(char const* sql) {
        verification = sql;
        static Row ready;
        ready.rows.resize(1); ready.rows[0][0].value = 7;
        return installed ? &ready : nullptr;
    }
    Recorder* BeginTransaction() { out = {}; return &out; }
    TransactionCallback AsyncCommitTransaction(Recorder* tx) {
        assert(tx->pinned); ++commits; return {};
    }
    QueryCallback AsyncQuery(char const* sql) { verification = sql; return {}; }
} CharacterDatabase;
#include "RoleplayDecorDyeJournal.cpp"
#include "RoleplayDecorDyeRecovery.cpp"
#include "RoleplayServerCollection.cpp"
#include "RoleplayCollectionHomeWrite.cpp"
namespace RpsWorldDecor::Links {
    // Loaded from the production SQL guard in setUpClass.
    GUARD_FUNCTION
}

void checkChannels() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    p.items = {{274473,2,1}};
    for (int32 last : {11,23}) {
        Payment cost;
        assert(cost.Prepare(p,23870,{},{11,0,last}) == HOUSING_RESULT_SUCCESS);
        assert(cost.Stacks() == 1);
        Recorder tx;
        assert(!cost.FlushDirty(p,[](bool){ assert(false); }));
        cost.Charge(p,&tx,11);
        assert(p.items[0].count == 0 && tx.has("inventory-delete 1") && tx.has("item-delete 1"));
        cost.Finish(&p,55,true);
        p.items[0].count = 2;
        p.items[0].state = ITEM_UNCHANGED;
    }
    for (int32 bad : {-1,41,98765})
        assert(Payment{}.Prepare(p,23870,{},{11,0,bad}) == HOUSING_RESULT_INVALID_INTERACTION);
    assert(Payment{}.Prepare(p,23870,{},{11,23,0}) == HOUSING_RESULT_INVALID_INTERACTION);
    assert(Payment{}.Prepare(p,0,{},{0,0,23},true) == HOUSING_RESULT_INVALID_INTERACTION);
    assert(p.items[0].count == 2);
    p.items.clear();
    assert(Payment{}.Prepare(p,26708,{11,0,23},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    assert(Payment{}.Prepare(p,26708,{11,0,23},{0,0,23}) == HOUSING_RESULT_SUCCESS);
    assert(Payment{}.Prepare(p,26708,{},{11,0,23}) == HOUSING_RESULT_MISSING_DYE);
    // The client reserves 71 for MessageTooLong.
    assert(RpsHousing::WireResult(HOUSING_RESULT_MAX_STORAGE_DECOR_REACHED) == 70);
    assert(RpsHousing::WireResult(HOUSING_RESULT_MISSING_CORE_FIXTURE) == 72);
    assert(RpsHousing::WireResult(HOUSING_RESULT_MISSING_DYE) == 73);
    assert(RpsHousing::WireResult(HOUSING_RESULT_TOO_MANY_REQUESTS) == 105);
    Payment service;
    assert(service.Prepare(p,26708,{},{11,0,23},true) == HOUSING_RESULT_SUCCESS);
    Recorder tx;
    service.Charge(p,&tx,31); service.Finish(&p,55,false);
    assert(tx.statements.empty() && p.receipts.empty() && p.mail.empty());
}

void checkTradeOffer() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    ObjectAccessor::current = &p;
    p.items = {{274469,1,1},{274468,1,2},{274473,1,3}};
    TradeData trade{3};
    p.tradeData = &trade;
    // The trade window has the stack, but neither trader has accepted.
    assert(!p.items[2].IsInTrade());
    assert(Payment{}.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_MISSING_DYE);
    assert(Payment{}.Prepare(p,26711,{},{3,13,23},true) == HOUSING_RESULT_SUCCESS);
    assert(std::ranges::all_of(p.items, [](Item const& item){ return item.count == 1; }));

    p.tradeData = nullptr;
    p.items[0].state = ITEM_CHANGED;
    Payment pending;
    assert(pending.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_SUCCESS);
    bool resumed = false;
    assert(pending.FlushDirty(p,[&](bool saved){ assert(saved && !pending.Recheck(p)); resumed = true; }));
    p.tradeData = &trade;
    Recovery::Update();
    assert(resumed && std::ranges::all_of(p.items, [](Item const& item){ return item.count == 1; }));

    // Another stack of the same dye is still spendable.
    p.items.push_back({274473,1,4});
    Payment paid;
    assert(paid.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_SUCCESS);
    Recorder tx;
    paid.Charge(p,&tx,42);
    assert(!p.items[0].count && !p.items[1].count && p.items[2].count == 1 && !p.items[3].count);
    assert(tx.has("item-delete 4") && !tx.has("item-delete 3"));
    paid.Finish(&p,55,true);
}

void checkPayment() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    p.items = {{274473,1,1},{274473,1,2,Inventory,true},{274473,1,3,Bank}};
    assert(Payment{}.Prepare(p,23870,{},{11,0,23}) == HOUSING_RESULT_MISSING_DYE);
    assert(p.items[0].count == 1);
    p.items.push_back({274473,4,4,ReagentBank});
    Payment cost;
    assert(cost.Prepare(p,23870,{},{11,0,23}) == HOUSING_RESULT_SUCCESS && cost.Stacks() == 2);
    Recorder tx;
    cost.Charge(p,&tx,42);
    assert(tx.has("i.guid=1 AND i.owner_guid=101") && tx.has("item-delete 1") && tx.has("count=3 WHERE guid=4"));
    assert(!p.items[0].count && p.items[1].count == 1 && p.items[2].count == 1 && p.items[3].count == 3);
    assert(Payment{}.Prepare(p,26708,{},{11,0,23}) == HOUSING_RESULT_TOO_MANY_REQUESTS);
    Recorder nested;
    p.nestedSave = &nested;
    cost.Finish(&p,55,false);
    cost.Finish(&p,55,false);
    assert(p.receipts[274473] == 2 && p.mail.empty());
    assert(nested.has("save inventory") && !nested.has("rps_decor_dye_payment"));
    p.nestedSave = nullptr;
    p.items = {{274469,1,5,Inventory,false,ITEM_NEW},{274468,2,6,Inventory,false,ITEM_CHANGED}};
    assert(Payment{}.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_MISSING_DYE);
    assert(p.items[0].count == 1 && p.items[1].count == 2);
    p.items.push_back({274473,1,7});
    Payment full;
    assert(full.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_SUCCESS);
    Recorder confirm;
    bool resumed = false;
    assert(full.FlushDirty(p,[&](bool saved){ assert(saved && full.Recheck(p)); resumed = true; }));
    assert(!full.Stacks() && CharacterDatabase.out.statements.size() == 1 && p.items[0].count == 1);
    assert(Payment{}.Prepare(p,26711,{},{3,13,23}) == HOUSING_RESULT_TOO_MANY_REQUESTS);
    Recovery::Update();
    assert(resumed && full.Stacks() == 3);
    full.Charge(p,&confirm,43);
    assert(confirm.has("i.guid=5") && confirm.has("i.count=2 FOR UPDATE") && confirm.has("item-delete 7"));
    p.space = false;
    full.Finish(&p,55,false);
    assert(p.mail.empty() && CharacterDatabase.out.has("101,43,274468,274469,274473,0,"));
    assert(CharacterDatabase.out.statements.back() == "save inventory");
    result.add(43,274468,274469,274473);
    Recovery::Update();
    assert(CharacterDatabase.out.has("attach 274468 1") && CharacterDatabase.out.has("attach 274469 1"));
    assert(CharacterDatabase.out.has("attach 274473 1") && CharacterDatabase.out.has("send"));
    assert(!errors);
}

void checkSQL() {
    using namespace RpsCollection;
    RpsCollection::Item old;
    old.Key = 301; old.Revision = 8; old.Account = 42; old.Author = 101;
    old.Decor = 26711; old.Colors = {3,13,23}; old.Status = State::Placed;
    old.Placed = Placement{{Area::House,81,5001,6,0,1,17},(uint64(1)<<63)+55,101,{1,2,3}};
    auto next = old; ++next.Revision; next.Colors = {11,0,11};
    Recorder tx;
    HomeWrite::AppendDye(&tx,old,next,101,44);
    assert(tx.has("SET state=1,revision=revision+1,dye0=11,dye1=0,dye2=11"));
    assert(tx.has("AND dye0=3 AND dye1=13 AND dye2=23"));
    assert(tx.has("d.dyeSlot0=3 AND d.dyeSlot1=13 AND d.dyeSlot2=23"));
    assert(tx.has("p.objectId=9223372036854775863"));
    assert(tx.has("ok:301:9:9223372036854775863") && tx.has(":fromDyes=3,13,23"));
    assert(!tx.has("UPDATE rps_collection_placement") && !tx.has("DELETE FROM"));
    auto deny = [&](auto invoke) {
        Recorder rejected;
        invoke(&rejected);
        assert(rejected.statements.size() == 1 && rejected.has("VALUES (1),(1)"));
    };
    deny([&](auto out) { HomeWrite::Append(out,old,next,101,44); });
    deny([&](auto out) { HomeWrite::AppendGuest(out,old,next,202,44,77); });
    deny([&](auto out) { HomeWrite::AppendDye(out,old,next,202,44); });
    ++next.Placed->Scale;
    deny([&](auto out) { HomeWrite::AppendDye(out,old,next,101,44); });
}
void checkLogout() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    p.items = {{274473,6,1}};
    Recorder charge, save, logout, unrelated;
    Recovery::RecordSave(p,&unrelated);
    assert(!unrelated.pinned && unrelated.statements.empty());
    Payment paid;
    assert(paid.Prepare(p,26708,{},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    paid.Charge(p,&charge,99);
    assert(charge.pinned && charge.statements.front().find("101,99,274473,274473,0,1,") != std::string::npos);
    assert(!charge.has("ON DUPLICATE"));
    ++p.login; Recovery::RecordSave(p,&unrelated); --p.login;
    assert(unrelated.statements.empty());
    Recovery::RecordSave(p,&save);
    p.items.front().state = ITEM_UNCHANGED;
    Recovery::RecordSave(p,&logout);
    assert(save.pinned && save.has("101,99,274473,274473,0,0,") && save.has("ON DUPLICATE KEY UPDATE nonce=nonce"));
    assert(logout.statements.empty());
    p.items.front().state = ITEM_CHANGED;
    Recovery::RecordSave(p,&logout);
    assert(logout.statements == save.statements); // second save is actually writing this stack
    ++p.login;
    paid.Finish(&p,55,false); paid.Finish(nullptr,55,false);
    assert(p.mail.empty() && p.receipts.empty());
    Recovery::Update(); Recovery::Update(); // No save receipt yet
    assert(!CharacterDatabase.commits);
    assert(CharacterDatabase.verification.find("state=0") != std::string::npos);

    // Reconstruct from the journal alone, even if the callback never ran.
    Recovery::Initialize();
    result.add(99,274473,274473,0);
    Recovery::Update(); Recovery::Update();
    assert(CharacterDatabase.commits == 1);
    auto const& sql = CharacterDatabase.out.statements;
    assert(sql.size() == 4 && sql[0].find("SET state=2") != std::string::npos);
    assert(sql[0].find("actorGuid=101 AND nonce=99") != std::string::npos && sql[0].find("AND state=0") != std::string::npos);
    assert(sql[1].find("ROW_COUNT()<>1") != std::string::npos && sql[2] == "attach 274473 2" && sql[3] == "send");
    acknowledged = false;
    Recovery::Update(); // Lost response: next scan no longer sees a 'mailed' row.
    result = {};
    Recovery::Initialize();
    Recovery::Update(); Recovery::Update();
    assert(CharacterDatabase.commits == 1 && errors == 1);
    Payment ok;
    assert(ok.Prepare(p,26708,{},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    ok.Charge(p,&charge,100);
    Recovery::RecordSave(p,&save);
    ok.Finish(nullptr,55,true);
    assert(p.mail.empty() && p.receipts.empty());
    Payment ambiguous;
    assert(ambiguous.Prepare(p,26708,{},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    ambiguous.Charge(p,&charge,101);
    Recovery::RecordSave(p,&save);
    ambiguous.Finish(&p,55,false,false);
    assert(p.mail.empty() && p.receipts.empty());
}

void checkPreflight() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    ObjectAccessor::current = &p;
    p.items = {{274473,3,9,Inventory,false,ITEM_NEW}};
    CharacterDatabase.installed = false;
    Recovery::Initialize();
    assert(Payment{}.Prepare(p,23870,{},{11,0,11}) == HOUSING_RESULT_DB_ERROR);
    assert(Payment{}.Prepare(p,23870,{},{11,0,11},true) == HOUSING_RESULT_SUCCESS);
    CharacterDatabase.installed = true;
    Recovery::Initialize();
    Payment paid;
    assert(paid.Prepare(p,23870,{},{11,0,11}) == HOUSING_RESULT_SUCCESS);
    acknowledged = false;
    bool stopped = false;
    assert(paid.FlushDirty(p,[&](bool saved) { stopped = !saved; }));
    Recovery::Update();
    assert(stopped && p.items.front().count == 3 && !paid.Stacks() && !Recovery::Saving(101));
    assert(p.items.front().state == ITEM_NEW);
    assert(!paid.Recheck(p));
    p.items.front().state = ITEM_CHANGED;
    assert(!paid.Recheck(p));
    p.items.front().state = ITEM_UNCHANGED;
    p.items.front().trade = true;
    assert(!paid.Recheck(p));
    p.items.front().trade = false;
    assert(paid.Recheck(p));
    Recorder charge, save;
    paid.Charge(p,&charge,102);
    Recovery::RecordSave(p,&save);
    paid.Finish(&p,55,false);
    assert(p.receipts.empty() && p.mail.empty() && p.items.front().count == 1);
}

void checkRestart() {
    using namespace RpsWorldDecor::Dyes;
    for (uint64 n=1; n<=Journal::BatchSize; ++n) result.add(n,274473,274473,0);
    Recovery::Update(); Recovery::Update();
    assert(CharacterDatabase.commits == Journal::BatchSize);
    result = {};
    Recovery::Update();
    assert(CharacterDatabase.verification.find("nonce>32") != std::string::npos);
    result.add(33,274473,0,274473); // malformed row stays pending
    result.add(34,274473,0,0);
    Recovery::Update();
    assert(CharacterDatabase.commits == Journal::BatchSize+1 && errors == 1);
    assert(CharacterDatabase.out.has("nonce=34"));
}

void checkRepair() {
    using namespace RpsWorldDecor::Dyes;
    Player p;
    p.items = {{274473,3,1}};
    ObjectAccessor::current = &p;
    Payment paid;
    Recorder charge, save;
    assert(paid.Prepare(p,23870,{},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    paid.Charge(p,&charge,99);
    p.SaveInventoryAndGoldToDB(&save);
    assert(save.has("101,99,274473,274473,0,0,"));
    paid.Finish(&p,55,false);
    assert(p.receipts.empty() && p.mail.empty());
    assert(Recovery::Pending(101));
    result.rows.resize(1); // COUNT(*) == 0: first inventory transaction rolled back
    Recovery::Update();
    assert(CharacterDatabase.commits == 1 && CharacterDatabase.out.has("101,99,274473,274473,0,0,"));
    assert(!CharacterDatabase.out.has("ON DUPLICATE"));
    assert(CharacterDatabase.out.has("i.count=3 FOR UPDATE") && CharacterDatabase.out.has("SET count=1"));
    result = {};
    result.add(99,274473,274473,0);
    Recovery::Update(); Recovery::Update();
    assert(CharacterDatabase.commits == 2 && CharacterDatabase.out.has("send"));
    assert(!Recovery::Pending(101));
    assert(!errors);
}

void emitSQL() {
    using namespace RpsWorldDecor::Dyes;
    std::cout << CharacterDatabase.verification << ";\n--next\n";
    Player p;
    p.items = {{274473,3,1}};
    Recorder charge, save;
    Payment paid;
    assert(paid.Prepare(p,23870,{},{11,0,23}) == HOUSING_RESULT_SUCCESS);
    paid.Charge(p,&charge,99);
    Recovery::RecordSave(p,&save);
    auto emit = [](Recorder const& tx) {
        for (auto const& line : tx.statements) std::cout << line << ";\n";
        std::cout << "--next\n";
    };
    emit(charge); emit(save);
    result.add(99,274473,274473,0);
    Recovery::Update(); Recovery::Update();
    std::cout << CharacterDatabase.verification << ";\n--next\n";
    emit(CharacterDatabase.out);
    Journal::Repair({{101,99},{274473,274473,0}},{{1,274473,3,2}},[](bool){});
    emit(CharacterDatabase.out);
}
int main(int argc,char** argv) {
    RpsWorldDecor::Dyes::Recovery::Initialize();
    assert(argc == 2);
    if (std::string_view(argv[1]) == "channels") checkChannels();
    else if (std::string_view(argv[1]) == "trade-offer") checkTradeOffer();
    else if (std::string_view(argv[1]) == "payment") checkPayment();
    else if (std::string_view(argv[1]) == "logout") checkLogout();
    else if (std::string_view(argv[1]) == "preflight") checkPreflight();
    else if (std::string_view(argv[1]) == "restart") checkRestart();
    else if (std::string_view(argv[1]) == "repair") checkRepair();
    else if (std::string_view(argv[1]) == "emit") emitSQL();
    else checkSQL();
}
"""


@unittest.skipUnless(shutil.which("cl") or shutil.which("g++"), "Requires MSVC or g++ with C++20")
class DyePayment(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("DatabaseEnv", "DB2Stores", "HousingMgr", "Log", "Item", "Player", "TradeData", "WorldSession",
                     "StringFormat", "Mail", "Random", "ObjectAccessor", "Chat"):
            (tmp / (name + ".h")).touch()
        (tmp / "Define.h").write_text(
            "#pragma once\n#include <cstdint>\n#define TC_GAME_API\nusing uint8=std::uint8_t;\n"
            "using uint32=std::uint32_t; using int32=std::int32_t; using uint64=std::uint64_t;\n")
        (tmp / "DatabaseEnvFwd.h").write_text(
            "#pragma once\nstruct Recorder; using CharacterDatabaseTransaction=Recorder*;\n")
        housing = (RP.parent / "Housing/HousingDefines.h").read_text(encoding="utf-8")
        start = housing.index("enum HousingResult :")
        (tmp / "HousingDefines.h").write_text(
            "#pragma once\n#include \"Define.h\"\nconstexpr int MAX_HOUSING_DYE_SLOTS = 3;\n"
            + housing[start:housing.index("};", start)+2], encoding="utf-8")
        links = (RP / "RoleplayWorldDecorLinks.cpp").read_text(encoding="utf-8")
        start = links.index("    void Guard(")
        guard = links[start:links.index("\n    }", start)+6]
        (tmp / "probe.cpp").write_text(PROBE.replace("GUARD_FUNCTION", guard), encoding="utf-8")
        if shutil.which("cl"):
            subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/I.", f"/I{RP}",
                            f"/I{ROOT / 'src/common/Utilities'}", "probe.cpp"], cwd=tmp, check=True)
        else:
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                            "-I", ROOT / "src/common/Utilities", "probe.cpp", "-o", "probe"], cwd=tmp, check=True)

    def test_sparse_channels_repeats_and_free_service(self):
        subprocess.run([self.tmp / "probe", "channels"], cwd=self.tmp, check=True)

    def test_stacks_rollback_inventory_and_mail(self):
        subprocess.run([self.tmp / "probe", "payment"], cwd=self.tmp, check=True)

    def test_open_trade_skips_exact_stack_before_and_after_save(self):
        subprocess.run([self.tmp / "probe", "trade-offer"], cwd=self.tmp, check=True)

    def test_home_dye_guards_both_identities_and_receipt(self):
        subprocess.run([self.tmp / "probe", "sql"], cwd=self.tmp, check=True)

    def test_logout_requires_a_verified_save_and_idempotent_mail(self):
        subprocess.run([self.tmp / "probe", "logout"], cwd=self.tmp, check=True)

    def test_preflight_guards_new_dirty_and_traded_stacks(self):
        subprocess.run([self.tmp / "probe", "preflight"], cwd=self.tmp, check=True)

    def test_restart_recovers_in_pages_and_quarantines_corrupt_rows(self):
        subprocess.run([self.tmp / "probe", "restart"], cwd=self.tmp, check=True)

    def test_failed_inventory_save_uses_the_original_guid_and_count(self):
        subprocess.run([self.tmp / "probe", "repair"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
