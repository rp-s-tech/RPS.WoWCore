"""Drive the personal Housing catalog with real copy reservations and a fake account fragment."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
RP = GAME / "RolePlay"
OBJECT = GAME / "Entities/Object"

COMPILER = shutil.which("g++") or shutil.which("cl.exe") or shutil.which("clang++")


PROBE = r"""
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionWorld.h"
#include "ObjectGuid.h"
#include "housing_guid.inc"
#include <cassert>
#include <map>
#include <memory>
#include <string>

ObjectGuid const ObjectGuid::Empty{};
ObjectGuid character(uint64 id) {
    ObjectGuid guid;
    guid.SetRawValue(uint64(HighGuid::Player) << 58, id);
    return guid;
}
struct RealmList {
    struct Id { uint32 Realm = 3; };
    Id GetCurrentRealmId() const { return {}; }
} realms;
auto* sRealmList = &realms;
#define TC_LOG_ERROR(...) ((void)0)
#define TC_LOG_DEBUG(...) debugLog(__VA_ARGS__)
template<class... Args> void debugLog(Args const&...) {}
constexpr int LOG_LEVEL_DEBUG = 1;
struct Log { bool ShouldLog(char const*, int) const { return true; } } logger;
auto* sLog = &logger;
struct Config {
    bool sync = false;
    bool GetBoolDefault(std::string const& key, bool fallback, bool) const {
        assert(key == "Roleplay.ServerCollection.StockSync" && !fallback);
        return sync;
    }
} config;
auto* sConfigMgr = &config;
struct {
    std::vector<std::pair<uint32, int32>> starters;
    auto GetStarterDecorWithQuantities(uint32) const { return starters; }
} sHousingMgr;
struct Field {
    bool IsNull() const { return false; }
    uint64 GetUInt64() const { return (uint64(1) << 63) + 99; }
};
struct Rows { Field max; Field* Fetch() { return &max; } } rows;
using QueryResult = Rows*;
struct {
    QueryResult PQuery(char const*, uint64 first, uint64 end) {
        assert(first < rows.max.GetUInt64() && rows.max.GetUInt64() < end);
        return &rows;
    }
} CharacterDatabase;

using Colors = std::array<uint32,3>;
namespace UF { enum class MapUpdateFieldState { Changed, Deleted }; }
constexpr uint8 HOUSING_DECOR_PLACED_PLOT = 2;
constexpr uint8 DECOR_SOURCE_DEFERRED = 3;
constexpr uint32 HOUSE_INTERIOR_MAP_ID = 2783;
enum HousingEditorMode { HOUSING_EDITOR_MODE_NONE, HOUSING_EDITOR_MODE_BASIC_DECOR, HOUSING_EDITOR_MODE_EXPERT_DECOR };
enum HousingResult {};
class Player;
class WorldSession;
extern Player owner;
unsigned notices = 0;
struct ChatHandler {
    explicit ChatHandler(WorldSession*) {}
    void SendSysMessage(char const*) { ++notices; }
};
namespace Battlenet {
    struct Account {
        struct Entry {
            std::optional<ObjectGuid> HouseGUID;
            std::optional<std::string> SourceValue;
            Colors dyes{};
            std::optional<uint8> SourceType = 0;
        };
        struct Field { Entry value; UF::MapUpdateFieldState state = UF::MapUpdateFieldState::Changed; };
        struct Entries : std::map<ObjectGuid,Field> {
            Entry const* Get(ObjectGuid guid) const { return contains(guid) ? &at(guid).value : nullptr; }
        } Decor;
        std::optional<uint32> DecorMaxOwnedCount = 5000;
        Account const* m_housingStorageData = this;
        bool live = true;
        unsigned updates = 0;
        std::vector<std::size_t> published;
        bool IsInWorld() const { return live; }
        bool deferDeletes = false;
        std::set<ObjectGuid> lastDeleted;
        void SetHousingDecorStorageEntry(ObjectGuid guid, ObjectGuid house, uint8 type, std::string source = {},
                                         std::optional<uint8> = {}) {
            Decor[guid] = {{house,source,{},type}};
        }
        void SetHousingDecorDyeSlots(ObjectGuid guid, Colors dyes) { Decor.at(guid).value.dyes = dyes; }
        void RemoveHousingDecorStorageEntry(ObjectGuid guid) {
            if (deferDeletes && Decor.contains(guid))
                Decor.at(guid).state = UF::MapUpdateFieldState::Deleted;
            else
                Decor.erase(guid);
        }
        auto GetHousingDecorStorageEntries() const {
            std::vector<std::pair<ObjectGuid,ObjectGuid>> result;
            for (auto const& [guid,entry] : Decor) result.emplace_back(guid,*entry.value.HouseGUID);
            return result;
        }
        void ClearUpdateMask(bool) {
            lastDeleted.clear();
            for (auto const& [guid,row] : Decor)
                if (row.state == UF::MapUpdateFieldState::Deleted) lastDeleted.insert(guid);
            std::erase_if(Decor, [](auto const& row) { return row.second.state == UF::MapUpdateFieldState::Deleted; });
        }
        bool known = true;
        std::size_t createSize = 0;
        std::vector<std::set<ObjectGuid>> deleted;
        ObjectGuid track{};
        std::optional<Entry> returned;
        void recordUpdate() {
            if (Decor.contains(track) && Decor.at(track).state != UF::MapUpdateFieldState::Deleted
                && Decor.at(track).value.HouseGUID->IsEmpty())
                returned = Decor.at(track).value;
            if (!known) createSize = Decor.size();
            ClearUpdateMask(true);
            ++updates;
            published.push_back(Decor.size());
            deleted.push_back(lastDeleted);
        }
        void SendUpdateToPlayer(Player*) { recordUpdate(); }
    };
}
struct Housing {
    struct PlacedDecor {
        ObjectGuid Guid;
        uint32 DecorEntryId = 70;
        uint8 SourceType = 0;
        std::string SourceValue;
        Colors DyeSlots{};
        ObjectGuid RoomGuid;
    };
    struct Stock { uint32 Count = 1; uint8 SourceType = 0; std::string SourceValue = "native"; };
    std::map<uint32,Stock> _catalog{{70,{}}};
    bool _storagePopulated = false;
    static bool IsExteriorDecorPlacement(ObjectGuid) { return false; }
    static constexpr uint32 CUSTOM_INTERIOR_MAP_ID = 5001;
    static constexpr uint64 STORAGE_GUID_OWNER_SCALE = 100000000000ULL;
    static constexpr uint64 STORAGE_GUID_ENTRY_SCALE = 100000;
    Player* _owner = &owner;
    uint64 _propertyId = 81;
    HousingEditorMode _editorMode = HOUSING_EDITOR_MODE_BASIC_DECOR;
    std::map<ObjectGuid,PlacedDecor> _placedDecor;
    std::set<ObjectGuid> _pendingPlacements;
    ObjectGuid _houseGuid = ObjectGuid::Create<HighGuid::Housing>(2,3,42,_propertyId);
    uint64 GetPropertyId() const { return _propertyId; }
    uint32 GetPropertyMapId() const { return 5001; }
    Player* GetOwner() const { return &owner; }
    HousingEditorMode GetEditorMode() const { return _editorMode; }
    ObjectGuid GetHouseGuid() const { return _houseGuid; }
    ObjectGuid GetOwnerGuid() const { return character(101); }
    auto* GetPlacedDecor(ObjectGuid guid) const { return _placedDecor.contains(guid) ? &*_placedDecor.find(guid) : nullptr; }
    uint64 GetCatalogGuidBase() const { return 100; }
    bool NativeStockReady() const { return true; }
    bool TracksNativeDyes() const { return false; }
    void PublishNativeStock(Stock const&) { assert(false); }
    void ResetStoragePopulated() { _storagePopulated = false; }
    void PopulateOwnStorageEntries();
    void PopulateCatalogStorageEntries();
    void ClearPropertyStorage();
} house;
struct WorldSession {
    uint32 account = 42;
    Battlenet::Account fragment;
    uint32 GetBattlenetAccountId() const { return account; }
    Battlenet::Account& GetBattlenetAccount() { return fragment; }
    bool PlayerLogout() const { return false; }
    Player* GetPlayer() const { return &owner; }
};
struct Player {
    WorldSession session;
    std::shared_ptr<Player> login{this, [](Player*) {}};
    std::weak_ptr<Player> GetWeakPtr() const { return login; }
    bool live = true, active = true;
    bool IsInWorld() const { return live; }
    bool HaveAtClient(Battlenet::Account const* account) const { return account->known; }
    uint32 GetInstanceId() const { return 93; }
    uint64 GetActivePropertyId() const { return active ? 81 : 0; }
    ObjectGuid GetGUID() const { return character(101); }
    WorldSession* GetSession() { return &session; }
    Housing* GetHousing() { return &house; }
    Housing* GetHousingByPropertyId(uint64 id) { return id == house.GetPropertyId() ? &house : nullptr; }
    std::vector<Housing*> GetAllHousings() const { return {}; }
} owner;
bool world = true;
namespace ObjectAccessor {
    Player* FindConnectedPlayer(ObjectGuid id) { assert(world); return id == owner.GetGUID() ? &owner : nullptr; }
}
namespace RpsCollection {
    namespace NativeDyes {
        bool active = false;
        bool Enabled() { return active; }
    }
    bool enabled = true, admitted = true;
    bool HousingCatalogEnabled() { return enabled; }
    bool IsWorldThread() { return world; }
    Scope scope{Area::House,81,5001,6,0,1,17};
    namespace HomeAccess {
        bool Resolve(Player&, Scope& out, std::string&) { out = scope; return admitted; }
    }
    namespace World {
        Ledger ledger;
        uint64 version = 1;
        Ledger const& Inventory() { assert(world); return ledger; }
        uint64 Version(uint32) { assert(world); return version; }
    }
}
namespace RpsWorldDecor::Store { bool Writable() { return true; } }
namespace RpsWorldDecor::Plot { uint32 HomeDecor(uint32 id) { return id == 23870 ? 56638 : id; } }

#include "RoleplayCollectionCatalogKeys.cpp"
#include "RoleplayCollectionCatalog.cpp"
#include "storage.inc"

// Exercise the GUID reconstruction on both account-backed and property loads.
Housing::PlacedDecor loadCopy(uint64 _propertyId, uint64 low, uint32 entry, char const* source) {
    struct Column {
        uint64 number = 0;
        std::string source;
        uint64 GetUInt64() const { return number; }
        uint32 GetUInt32() const { return uint32(number); }
        std::string GetString() const { return source; }
    } fields[18];
    fields[0].number = low;
    fields[1].number = entry;
    fields[17].source = source;
    using PlacedDecor = Housing::PlacedDecor;
    std::map<ObjectGuid,PlacedDecor> _placedDecor;
    #include "load_alias.inc"
    return placed;
}

// Execute the account publication tail after a durable scene edit. The
// caller supplies the updated physical scene, as Access::Apply would do.
namespace RpsCollection {
    #include "retire.inc"
}
bool publishChange(Player& player, Housing& house, Housing::PlacedDecor const& decor, bool removed) {
    using namespace RpsCollection;
    enum class Operation { Place, Remove, Move, Dye };
    struct Change { Operation Op; } change{removed ? Operation::Remove : Operation::Place};
    #include "publish.inc"
}

int main(int argc, char** argv) {
    using namespace RpsCollection;
    using namespace Catalog;
    Item red;
    red.Key = 301; red.Account = 42; red.Author = 101; red.Decor = 70;
    red.Revision = 8; red.Colors = {31,0,45};
    Item blue = red; blue.Key = 302; blue.Colors = {0,29,39};
    Item other = red; other.Key = 303; other.Account = 99;
    bool const redeem = argc == 2 && std::string(argv[1]) == "redeem";
    if (redeem) {
        blue.Colors = {};
        other.Account = red.Account; other.Decor = 71; other.Colors = {0,0,23};
    }
    assert(World::ledger.Load({red,blue,other}));
    auto& entries = owner.session.fragment.Decor;
    auto native = ObjectGuid::Create<HighGuid::Housing>(1,3,70,house.GetCatalogGuidBase()+70*Housing::STORAGE_GUID_ENTRY_SCALE);
    owner.session.fragment.SetHousingDecorStorageEntry(native,ObjectGuid::Empty,0);
    InitializeKeys();
    if (argc == 2 && std::string(argv[1]) == "command-key") {
        red.Decor = blue.Decor = 23870;
        assert(World::ledger.Load({red,blue,other}));
        Refresh(owner);
        auto cursor = Next;
        auto one = PlacementKey(owner,house,red.Key,56638);
        auto two = PlacementKey(owner,house,blue.Key,56638);
        assert(Resolve(owner,house,one) == red.Key && Resolve(owner,house,two) == blue.Key);
        assert(one != two && Next == cursor);
        assert(PlacementKey(owner,house,red.Key,23870).IsEmpty());
        assert(PlacementKey(owner,house,other.Key,70).IsEmpty());
        auto changed = red;
        ++changed.Revision;
        changed.Status = State::Placed;
        auto& pending = changed.Placed.emplace();
        pending.Location = scope; pending.Placer = 101; pending.Object = one.GetRawValue(0);
        assert(World::ledger.Begin(changed,red.Revision));
        assert(PlacementKey(owner,house,red.Key,56638).IsEmpty());
        World::ledger.Finish(red.Key,false);
        Close(owner);
        house._editorMode = HOUSING_EDITOR_MODE_NONE;
        enabled = false;
        assert(PlacementKey(owner,house,red.Key,56638).IsEmpty());
        enabled = true;
        world = false;
        assert(PlacementKey(owner,house,red.Key,56638).IsEmpty());
        world = true;
        assert(Next == cursor);
        // Commands may place a hidden copy with a fresh high-band key.
        // Skip a pending account deletion and a physical scene collision.
        auto key = [](uint64 n) { return ObjectGuid::Create<HighGuid::Housing>(1,3,56638,n); };
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        account.SetHousingDecorStorageEntry(key(cursor),ObjectGuid::Empty,0);
        account.RemoveHousingDecorStorageEntry(key(cursor));
        house._placedDecor.try_emplace(key(cursor+1));
        auto fresh = PlacementKey(owner,house,red.Key,56638);
        assert(IsOffer(fresh) && fresh == key(cursor+2));
        assert(!Resolve(owner,house,fresh) && !entries.contains(fresh));
        assert(!World::ledger.Pending(red.Key) && World::ledger.Available(42).size() == 2);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]).starts_with("starter")) {
        config.sync = std::string(argv[1]) == "starter-split";
        // DEFERRED copies retire the client's DB2 StartingQuantity. Removing
        // the highest GUID (25102, SQ=1) would return a redeemable copy.
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        entries.clear();
        sHousingMgr.starters = {{25102,1}, {10952,2}, {9144,1}};
        house._editorMode = HOUSING_EDITOR_MODE_NONE;
        house._catalog.clear();
        auto stock = [](uint32 id, uint32 n) {
            auto& row = house._catalog[id];
            row.Count = n;
            row.SourceType = DECOR_SOURCE_DEFERRED;
            return ObjectGuid::Create<HighGuid::Housing>(1,3,id,
                house.GetCatalogGuidBase()+uint64(id)*Housing::STORAGE_GUID_ENTRY_SCALE);
        };
        auto scroll = stock(126,4949);
        auto starter = stock(25102,1);
        auto pair = stock(10952,1);
        auto place = [](uint32 entry, uint64 id, uint8 source) {
            auto guid = ObjectGuid::Create<HighGuid::Housing>(1,3,entry,id);
            auto& row = house._placedDecor[guid];
            row.Guid = guid;
            row.DecorEntryId = entry;
            row.SourceType = source;
            if (!source) row.SourceValue = HomeScene::Source;
            return row;
        };
        place(9144,1,DECOR_SOURCE_DEFERRED);
        place(10952,2,DECOR_SOURCE_DEFERRED);
        for (uint32 id = 3; id <= 48; ++id) place(126,id,DECOR_SOURCE_DEFERRED);
        auto first = place(26711,49,0);
        auto second = place(26711,50,0);
        auto check = [&](std::size_t live) {
            assert(entries.size() == live && entries.contains(starter) && entries.contains(pair));
            assert(entries.contains(scroll) && house._catalog.at(126).Count == 4949);
            for (auto const& [guid,row] : house._placedDecor)
                assert(entries.at(guid).value.HouseGUID == house.GetHouseGuid());
        };
        // SetMap, interior preload and the first CREATE.
        owner.live = account.live = world = false;
        house.PopulateCatalogStorageEntries();
        house.PopulateCatalogStorageEntries();
        check(5000);
        assert(account.updates == 0);
        owner.live = account.live = world = true;
        account.known = false;
        house.PopulateCatalogStorageEntries();
        assert(account.createSize == 5000);
        account.known = true;
        house._placedDecor.erase(second.Guid);
        auto before = account.updates;
        assert(publishChange(owner,house,second,true));
        check(5000);
        assert(account.deleted.at(before).contains(second.Guid));
        if (config.sync) assert(account.published.at(before) == 4999);
        house._placedDecor.erase(first.Guid);
        assert(publishChange(owner,house,first,true));
        check(4999);
        house._editorMode = HOUSING_EDITOR_MODE_BASIC_DECOR;
        Refresh(owner);
        check(5000);
        assert(Views.at(owner.GetGUID()).Offers.size() == 1 && notices == 1);
        account.known = false;
        Close(owner);
        assert(account.createSize == 4999);
        // An older property can lack a starter entirely. Reserve its
        // remainingRedeemable count when capping both stock and offers.
        account.known = true;
        house._catalog.erase(25102);
        house._catalog.at(126).Count += 2;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 4999 && !entries.contains(starter));
        assert(Views.at(owner.GetGUID()).Offers.empty());
        // The raw map is below 5000 because the missing starter takes a
        // slot. Removing an installed copy must still unhide native stock.
        auto extra = place(26711,51,0);
        assert(publishChange(owner,house,extra,false));
        assert(entries.size() == 4999 && entries.contains(extra.Guid));
        house._placedDecor.erase(extra.Guid);
        assert(publishChange(owner,house,extra,true));
        assert(entries.size() == 4999 && Views.at(owner.GetGUID()).Offers.empty());
        house._catalog.at(126).Count -= 2;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 4999 && Views.at(owner.GetGUID()).Offers.size() == 1);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "alias") {
        red.Decor = blue.Decor = 23870;
        blue.Colors = {};
        NativeDyes::active = true;
        assert(World::ledger.Load({red,blue}));
        Refresh(owner);
        auto raw = Redeem(owner,house,23870);
        auto alias = Redeem(owner,house,56638);
        assert(raw.IsEmpty() && uint32(alias.GetRawValue(1)) == 56638);
        assert(Resolve(owner,house,alias) == blue.Key);
        auto forged = ObjectGuid::Create<HighGuid::Housing>(1,3,23870,alias.GetRawValue(0));
        assert(!Resolve(owner,house,forged));
        auto loaded = loadCopy(81,alias.GetRawValue(0),23870,HomeScene::Source);
        assert(loaded.Guid == alias && loaded.DecorEntryId == 23870);
        assert(loadCopy(0,alias.GetRawValue(0),23870,HomeScene::Source).Guid == forged);
        assert(loadCopy(81,alias.GetRawValue(0),23870,"native").Guid == forged);
        assert(loadCopy(81,57,23870,HomeScene::Source).Guid == ObjectGuid::Create<HighGuid::Housing>(1,3,56638,57));
        assert(entries.size() == 3 && entries.contains(native));
        for (auto const& [guid,field] : entries) {
            if (guid == native) continue;
            auto const* item = World::ledger.Find(Resolve(owner,house,guid));
            assert(uint32(guid.GetRawValue(1)) == 56638 && item && item->Decor == 23870);
            assert(field.value.dyes == item->Colors);
        }
        Close(owner);
        assert(entries.size() == 1 && entries.contains(native) && !Resolve(owner,house,alias));
        return 0;
    }
    if (redeem) {
        Refresh(owner);
        auto colored = Redeem(owner,house,70), single = Redeem(owner,house,71);
        assert(Resolve(owner,house,colored) == red.Key && Resolve(owner,house,single) == other.Key);
        NativeDyes::active = true;
        auto before = Next;
        auto plain = Redeem(owner,house,70);
        assert(Resolve(owner,house,plain) == blue.Key && plain != colored);
        assert(Redeem(owner,house,71).IsEmpty() && Redeem(owner,house,71).IsEmpty());
        assert(Resolve(owner,house,single) == other.Key && Resolve(owner,house,colored) == red.Key);
        assert(Next == before && entries.size() == 4 && entries.at(single).value.dyes == other.Colors);
        assert(entries.at(colored).value.dyes == red.Colors && entries.at(plain).value.dyes == Colors{});
        assert(!World::ledger.Pending(other.Key) && World::ledger.Find(other.Key)->Revision == other.Revision);
        NativeDyes::active = false;
        assert(Redeem(owner,house,71) == single);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "collision") {
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        auto real = ObjectGuid::Create<HighGuid::Housing>(1,3,70,Next);
        auto& physical = house._placedDecor[real];
        physical.Guid = real;
        physical.SourceValue = "native";
        physical.DyeSlots = blue.Colors;
        house._catalog.at(70).Count = 4998;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 5000 && IsOffer(real) && !IsStorageEntry(account,real));
        assert(!Resolve(owner,house,real) && entries.at(real).value.dyes == blue.Colors);
        auto first = Redeem(owner,house,70);
        assert(first != real && Resolve(owner,house,first) == red.Key);
        // A command places the second, hidden item with a new physical GUID.
        auto extra = blue;
        extra.Status = State::Placed;
        ++extra.Revision;
        auto& pose = extra.Placed.emplace();
        pose.Location = scope; pose.Placer = 101; pose.Object = 55;
        assert(World::ledger.Begin(extra,blue.Revision));
        World::ledger.Finish(extra.Key,true);
        ++World::version;
        Housing::PlacedDecor decor;
        decor.Guid = ObjectGuid::Create<HighGuid::Housing>(1,3,70,pose.Object);
        decor.SourceValue = HomeScene::Source;
        decor.DyeSlots = blue.Colors;
        house._placedDecor.emplace(decor.Guid,decor);
        assert(publishChange(owner,house,decor,false));
        assert(entries.size() == 5000 && !entries.contains(first) && entries.contains(real));
        assert(entries.at(decor.Guid).value.HouseGUID == house.GetHouseGuid());
        assert(account.published.size() == 2 && account.published.back() == 5000);
        blue.Revision = extra.Revision + 1;
        assert(World::ledger.Begin(blue,extra.Revision));
        World::ledger.Finish(blue.Key,true);
        ++World::version;
        house._placedDecor.erase(decor.Guid);
        assert(publishChange(owner,house,decor,true));
        auto restored = Redeem(owner,house,70);
        assert(entries.size() == 5000 && entries.contains(real) && !entries.contains(decor.Guid));
        assert(restored != first && Resolve(owner,house,restored) == red.Key && !Resolve(owner,house,first));
        assert(account.published.size() == 3 && account.published.back() == 5000);
        assert(World::ledger.Available(42).size() == 2);
        return 0;
    }
    if (argc == 2 && std::string(argv[1]).starts_with("return-")) {
        config.sync = std::string(argv[1]) != "return-order";
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        std::vector<Item> dolls;
        for (uint32 key = 1; key <= 8; ++key) {
            auto& doll = dolls.emplace_back(red);
            doll.Key = key;
            doll.Decor = 26711;
            doll.Colors = key <= 3 ? Colors{} : Colors{0,13,key-4};
        }
        assert(World::ledger.Load(dolls));
        Refresh(owner);
        auto find = [&](Id key) {
            for (auto const& [guid,row] : entries)
                if (Resolve(owner,house,guid) == key) return guid;
            return ObjectGuid::Empty;
        };
        auto original = find(4);
        assert(!original.IsEmpty());
        auto placed = dolls[3];
        placed.Status = State::Placed;
        ++placed.Revision;
        auto& pose = placed.Placed.emplace();
        pose.Location = scope; pose.Placer = 101; pose.Object = original.GetRawValue(0);
        assert(World::ledger.Begin(placed,dolls[3].Revision));
        World::ledger.Finish(placed.Key,true);
        ++World::version;
        Housing::PlacedDecor decor;
        decor.Guid = original;
        decor.DecorEntryId = placed.Decor;
        decor.SourceValue = HomeScene::Source;
        decor.DyeSlots = placed.Colors;
        house._placedDecor.emplace(original,decor);
        assert(publishChange(owner,house,decor,false));
        auto stored = dolls[3];
        stored.Revision = placed.Revision+1;
        assert(World::ledger.Begin(stored,placed.Revision));
        ++World::version;
        Update();
        assert(!Resolve(owner,house,original) && find(4).IsEmpty());
        assert(entries.at(original).value.HouseGUID == house.GetHouseGuid());
        assert(World::ledger.Available(42).size() == 7);
        World::ledger.Finish(placed.Key,true);
        ++World::version;
        house._placedDecor.erase(original);
        if (std::string(argv[1]) == "return-missing")
            entries.erase(original); // Client still remembers the previous placed GUID.
        auto before = account.updates;
        account.track = original;
        assert(publishChange(owner,house,decor,true));
        auto fresh = find(4);
        assert(!fresh.IsEmpty() && fresh != original && !Resolve(owner,house,original));
        if (std::string(argv[1]) == "return-split") {
            // The old placed index must see a real storage transition. A
            // direct deletion alone left this key as a blank after /reload.
            assert(account.returned && account.returned->dyes == stored.Colors);
            assert(account.returned->SourceValue == HomeScene::Source);
            assert(account.published.at(before) == entries.size());
            assert(account.deleted.at(before).empty());
            ++before;
        } else assert(!account.returned);
        assert(!entries.contains(original) && account.deleted.at(before).contains(original));
        assert(account.updates == before + (config.sync ? 2 : 1));
        if (config.sync) {
            // The deletion VALUES can only retire the old GUID. An unordered
            // fragment containing both keys may publish the replacement first.
            assert(account.published.at(before) == entries.size()-1);
            assert(account.deleted.at(before).size() == 1 && account.lastDeleted.empty());
        }
        assert(entries.at(fresh).value.dyes == stored.Colors && World::ledger.Available(42).size() == 8);
        // Model the native REMOVE response putting the old key back as base.
        // The account delta and the chosen offer IDs above come from the server.
        auto displayed = [&](bool realmFirst) {
            std::map<ObjectGuid,Colors> ui;
            if (realmFirst) ui[original] = {};
            for (auto guid : account.deleted.at(before)) ui.erase(guid);
            for (auto const& [guid,row] : entries)
                if (*row.value.SourceValue == HomeScene::Source) ui[guid] = row.value.dyes;
            if (!realmFirst) ui[original] = {};
            return std::pair(ui.size(),std::ranges::count_if(ui,[](auto const& row) { return row.second == Colors{}; }));
        };
        auto [oldTotal,oldBase] = displayed(false);
        auto [total,base] = displayed(true);
        assert(oldTotal == 9 && oldBase == 4 && total == 8 && base == 3);
        NativeDyes::active = true;
        auto blank = Redeem(owner,house,26711);
        assert(!blank.IsEmpty() && Resolve(owner,house,blank) == 1 && entries.at(blank).value.dyes == Colors{});
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "native") {
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        // Native stock alone can exceed the limit. No collection copy is offered.
        assert(World::ledger.Load({}));
        for (uint32 count : {4999u,5000u,5001u}) {
            house._catalog.at(70).Count = count;
            house.PopulateCatalogStorageEntries();
            assert(entries.size() == std::min(count,5000u) && account.published.back() == entries.size());
            assert(house._catalog.at(70).Count == count && entries.contains(native));
        }
        account.DecorMaxOwnedCount = 4999;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 4999);
        // A command places a hidden copy using a real id outside the offer band.
        Housing::PlacedDecor decor;
        decor.Guid = ObjectGuid::Create<HighGuid::Housing>(1,3,70,55);
        decor.SourceValue = HomeScene::Source;
        decor.DyeSlots = red.Colors;
        house._placedDecor.emplace(decor.Guid,decor);
        auto sends = account.published.size();
        assert(publishChange(owner,house,decor,false));
        assert(account.published.size() == sends+1 && account.published.back() == 4999);
        assert(entries.at(decor.Guid).value.HouseGUID == house.GetHouseGuid());
        assert(entries.at(decor.Guid).value.dyes == red.Colors);
        house._placedDecor.erase(decor.Guid);
        assert(publishChange(owner,house,decor,true));
        assert(!entries.contains(decor.Guid) && entries.size() == 4999 && account.published.back() == 4999);
        assert(house._catalog.at(70).Count == 5001);
        enabled = false;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 5001); // The disabled integration leaves native storage alone.
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "map") {
        auto& account = owner.session.fragment;
        account.deferDeletes = true;
        house.PopulateCatalogStorageEntries();
        auto offer = Redeem(owner,house,70);
        assert(Resolve(owner,house,offer) == red.Key);
        auto sends = account.updates;
        auto next = Next;
        // An actual placed GUID and a free offer can both have bit 63 set.
        auto real = ObjectGuid::Create<HighGuid::Housing>(1,3,70,rows.max.GetUInt64());
        auto& physical = house._placedDecor[real];
        physical.Guid = real;
        physical.SourceValue = "native";
        physical.DyeSlots = blue.Colors;
        house._catalog.at(70).Count = 5001;
        owner.live = account.live = world = false;
        house.PopulateCatalogStorageEntries();
        SendPlacementUpdate(owner,house,false);
        // CREATE serializes the whole map, including a Deleted key until ClearUpdateMask.
        assert(account.updates == sends && entries.size() == 5000 && !entries.contains(offer));
        assert(entries.at(real).value.dyes == blue.Colors && entries.at(real).value.HouseGUID == house.GetHouseGuid());
        assert(!IsStorageEntry(account,real) && entries.contains(native));
        world = true;
        auto const& view = Views.at(owner.GetGUID());
        assert(Next == next && view.Offers.size() == 2 && view.Offers.at(offer).Key == red.Key);
        owner.live = account.live = true;
        house._catalog.at(70).Count = 4998;
        house.PopulateCatalogStorageEntries();
        assert(entries.size() == 5000 && Resolve(owner,house,offer) == red.Key && entries.contains(real));
        return 0;
    }
    if (argc == 3) {
        auto& account = owner.session.fragment;
        uint32 const initial = std::stoul(argv[1]);
        account.DecorMaxOwnedCount = std::stoul(argv[2]);
        uint32 const cap = std::min(*account.DecorMaxOwnedCount, 5000u);
        std::vector<Item> stock;
        // One slot belongs to the native record populated by Housing. Load
        // the eligible copies backwards so selection cannot depend on input order.
        for (uint32 key = initial - 1; key; --key) {
            stock.push_back(red);
            stock.back().Key = key;
        }
        assert(World::ledger.Load(stock));
        house.PopulateCatalogStorageEntries();
        assert(account.published == std::vector<std::size_t>{std::min(initial,cap)});
        auto check = [&](uint32 expected) {
            assert(entries.size() == expected && entries.contains(native) && !IsOffer(native));
            std::set<Id> keys;
            for (auto const& [guid,entry] : entries) {
                if (guid == native) continue;
                Id key = Resolve(owner,house,guid);
                assert(key && keys.insert(key).second && entry.value.dyes == red.Colors);
            }
            assert(keys.size() == expected - 1 && *keys.begin() == 1 && *keys.rbegin() == expected - 1);
        };
        check(std::min(initial,cap));
        auto first = Redeem(owner,house,70);
        assert(Resolve(owner,house,first) == 1);
        stock.push_back(red);
        stock.back().Key = initial;
        assert(World::ledger.Load(stock));
        ++World::version;
        Update();
        check(std::min(initial+1,cap));
        assert(account.published.back() == entries.size() && notices == unsigned(initial+1 > cap));
        // A newly placed native record takes priority over an existing free
        // offer. A refresh must retire that offer before sending the fragment.
        auto placed = ObjectGuid::Create<HighGuid::Housing>(1,3,71,200);
        house._placedDecor.try_emplace(placed);
        account.SetHousingDecorStorageEntry(placed,house.GetHouseGuid(),0);
        Refresh(owner);
        assert(entries.size() == cap && entries.at(placed).value.HouseGUID == house.GetHouseGuid());
        assert(entries.contains(native) && Resolve(owner,house,first) == 1);
        assert(notices == 1 && account.published.back() == cap);
        for (auto size : account.published) assert(size <= cap);
        assert(World::ledger.Available(42).size() == stock.size());
        Close(owner);
        assert(entries.size() == 2 && entries.contains(native) && entries.contains(placed));
        return 0;
    }
    if (argc > 1) {
        auto& account = owner.session.fragment;
        for (auto [ownerLive, accountLive] : {std::pair{false,false}, {true,false}, {false,true}}) {
            owner.live = ownerLive;
            account.live = accountLive;
            owner.active = true;
            house.PopulateCatalogStorageEntries(); // SetMap
            house.PopulateCatalogStorageEntries(); // Interior preload
            assert(entries.size() == 3 && entries.contains(native) && !Redeem(owner,house,70).IsEmpty());
            assert(account.updates == 0);
            owner.active = false;
            house._pendingPlacements.insert(native);
            house.ClearPropertyStorage(); // Retire both offers and the native entry.
            assert(entries.empty() && house._pendingPlacements.empty() && account.updates == 0);
        }
        owner.live = account.live = owner.active = true;
        house.PopulateCatalogStorageEntries();
        assert(account.updates == 1 && entries.size() == 3);
        Close(owner);
        assert(account.updates == 2 && entries.size() == 1);
        owner.active = false;
        house.ClearPropertyStorage();
        assert(account.updates == 3 && entries.empty());
        return 0;
    }
    enabled = false;
    Refresh(owner);
    assert(entries.size() == 1);
    enabled = true;
    Refresh(owner);
    assert(entries.size() == 3 && entries.contains(native) && !IsOffer(native));
    auto find = [&](Item const& item) {
        for (auto const& [guid,entry] : entries)
            if (IsOffer(guid) && entry.value.HouseGUID->IsEmpty() && entry.value.dyes == item.Colors) {
                assert(guid.GetRawValue(0) > rows.max.GetUInt64());
                assert(Resolve(owner,house,guid) == item.Key);
                return guid;
            }
        assert(false);
        return ObjectGuid::Empty;
    };
    auto first = find(red), second = find(blue);
    assert(Redeem(owner,house,70) == first && Redeem(owner,house,70) == first);
    assert(Redeem(owner,house,71).IsEmpty() && entries.size() == 3);
    assert(first != second && !Resolve(owner,house,native));
    assert(IsStorageEntry(owner.session.fragment,first) && !IsStorageEntry(owner.session.fragment,native));
    Refresh(owner);
    assert(find(red) == first && find(blue) == second && entries.size() == 3);
    entries.erase(first); // Native Housing rebuilds its fragment before Populate.
    assert(!Resolve(owner,house,first));
    Populate(owner,house);
    assert(find(red) == first && find(blue) == second);
    entries.at(first).value.SourceValue = "native";
    assert(!IsStorageEntry(owner.session.fragment,first) && !Resolve(owner,house,first));
    entries.at(first).value.SourceValue = HomeScene::Source;
    assert(!Resolve(owner,house,ObjectGuid::Create<HighGuid::Housing>(1,3,71,first.GetRawValue(0))));
    assert(!Resolve(owner,house,ObjectGuid::Create<HighGuid::Housing>(1,4,70,first.GetRawValue(0))));
    owner.session.account = 99;
    assert(!Resolve(owner,house,first));
    owner.session.account = 42;
    Refresh(owner);
    first = find(red);
    ++scope.Generation;
    assert(!Resolve(owner,house,first));
    Refresh(owner);
    assert(find(red) != first);
    second = find(blue);
    admitted = false;
    assert(Redeem(owner,house,70).IsEmpty());
    assert(!Resolve(owner,house,second));
    Update();
    assert(entries.size() == 1 && entries.contains(native));
    admitted = true;
    Refresh(owner);
    assert(find(red) != first && find(blue) != second && !Resolve(owner,house,first));
    first = find(red);
    Close(owner); Close(owner);
    assert(Redeem(owner,house,70).IsEmpty());
    assert(!Resolve(owner,house,first) && entries.size() == 1);
    // A detached account snapshot can restore an old offer beside a native
    // key in the same numeric range. Only the marked free entry may be dropped.
    auto collision = ObjectGuid::Create<HighGuid::Housing>(1,3,70,rows.max.GetUInt64());
    owner.session.fragment.SetHousingDecorStorageEntry(first,ObjectGuid::Empty,0,HomeScene::Source);
    owner.session.fragment.SetHousingDecorStorageEntry(collision,ObjectGuid::Empty,0,"native");
    auto& limit = owner.session.fragment.DecorMaxOwnedCount;
    limit = 0;
    Refresh(owner);
    assert(entries.size() == 2 && entries.contains(native) && entries.contains(collision));
    assert(!Resolve(owner,house,first) && !Resolve(owner,house,collision));
    entries.erase(collision);
    Close(owner);
    limit = 5000;
    notices = 0;
    auto stock = [](uint64 i) { return ObjectGuid::Create<HighGuid::Housing>(1,3,71,i); };
    for (uint64 i = 1; i <= 4998; ++i)
        owner.session.fragment.SetHousingDecorStorageEntry(stock(i),ObjectGuid::Empty,0);
    Refresh(owner); // 4999 native entries plus two eligible copies.
    assert(entries.size() == 5000 && notices == 1 && entries.contains(native));
    auto retained = find(red);
    Refresh(owner);
    assert(find(red) == retained && notices == 1);
    entries.erase(stock(1));
    Refresh(owner);
    assert(entries.size() == 5000 && find(red) == retained && find(blue) != retained);
    Close(owner);
    assert(entries.size() == 4998);
    for (uint64 i = 2; i <= 4998; ++i)
        assert(entries.erase(stock(i)) == 1);
    Refresh(owner);
    assert(find(red) != first && !Resolve(owner,house,first));
    first = find(red);
    ++red.Revision;
    red.Colors = {12,13,14};
    assert(World::ledger.Load({red,blue,other}));
    ++World::version;
    assert(!Resolve(owner,house,first));
    Update();
    assert(find(red) != first && !entries.contains(first));
    first = find(red);
    owner.login.reset(&owner, [](Player*) {}); // Same character and house, distinct login.
    assert(!Resolve(owner,house,first));
    Refresh(owner);
    assert(find(red) != first && !Resolve(owner,house,first));

    auto place = [&](ObjectGuid guid) {
        Item next = red;
        next.Status = State::Placed;
        auto& placement = next.Placed.emplace();
        placement.Location = scope;
        placement.Object = guid.GetRawValue(0);
        placement.Placer = 101;
        ++next.Revision;
        assert(World::ledger.Begin(next,red.Revision));
        ++World::version;
        Update();
        assert(!Resolve(owner,house,guid));
    };
    first = find(red);
    place(first);
    assert(Redeem(owner,house,70) == find(blue));
    World::ledger.Finish(red.Key,false);
    ++World::version;
    Update();
    assert(entries.size() == 3 && find(red) == first);
    assert(Redeem(owner,house,70) == first);
    place(first);
    World::ledger.Finish(red.Key,true);
    ++World::version;
    // PLACE keeps the offer GUID and changes its HouseGUID before catalog cleanup.
    house._placedDecor.try_emplace(first);
    owner.session.fragment.SetHousingDecorStorageEntry(first,house.GetHouseGuid(),0,HomeScene::Source);
    owner.session.fragment.SetHousingDecorDyeSlots(first,red.Colors);
    Update();
    assert(!Resolve(owner,house,first) && entries.size() == 3);
    find(blue);
    Close(owner);
    assert(entries.size() == 2 && entries.contains(native));
    assert(entries.at(first).value.HouseGUID == house.GetHouseGuid() && entries.at(first).value.dyes == red.Colors);
    assert(IsStorageEntry(owner.session.fragment,first));
}
"""


@unittest.skipUnless(COMPILER, "Requires a C++20 compiler")
class CollectionCatalogTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        for name in ("Account", "Chat", "Config", "DatabaseEnv", "Housing", "HousingDefines", "HousingMgr", "Log", "ObjectAccessor",
                     "Player", "RealmList", "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "DatabaseEnvFwd.h").write_text(
            "#pragma once\nusing CharacterDatabaseTransaction = int;\nusing PreparedQueryResult = int;\n")
        # Use the actual 128-bit factory, without linking the server packet parser.
        source = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
        start = source.index("ObjectGuid ObjectGuidFactory::CreateHousing(")
        (tmp / "housing_guid.inc").write_text(source[start:source.index("\n}", start) + 2], encoding="utf-8")
        with (tmp / "storage.inc").open("w", encoding="utf-8") as storage:
            for path, method in ((GAME / "Housing/Housing.cpp", "PopulateOwnStorageEntries"),
                                 (GAME / "Housing/Housing.cpp", "PopulateCatalogStorageEntries"),
                                 (RP / "RoleplayPropertyScene.cpp", "ClearPropertyStorage")):
                source = path.read_text(encoding="utf-8")
                start = source.index(f"void Housing::{method}()")
                storage.write(source[start:source.index("\n}", start) + 2] + "\n")
        housing = (GAME / "Housing/Housing.cpp").read_text(encoding="utf-8")
        start = housing.index("uint64 decorDbId = fields[0].GetUInt64()")
        (tmp / "load_alias.inc").write_text(housing[start:housing.index("placed.PosX =", start)], encoding="utf-8")
        scene = (RP / "RoleplayCollectionHomeScene.cpp").read_text(encoding="utf-8")
        start = scene.index("static void RetireStorage(")
        (tmp / "retire.inc").write_text(scene[start:scene.index("\n    }", start) + 6], encoding="utf-8")
        start = scene.index("auto& account = player.GetSession()->GetBattlenetAccount()", scene.index("bool Publish(Player&"))
        (tmp / "publish.inc").write_text(scene[start:scene.index("\n    }", start)], encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        includes = (tmp, RP, OBJECT, SRC / "common", SRC / "common/Utilities")
        cls.probe = tmp / "probe.exe"
        if Path(COMPILER).name.lower() == "cl.exe":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
        subprocess.run([COMPILER, *flags, "probe.cpp", RP / "RoleplayServerCollection.cpp"], cwd=tmp, check=True)

    def test_exact_copies_revoke_and_place(self):
        subprocess.run([self.probe], cwd=self.probe.parent, check=True)

    def test_hidden_offer_uses_client_entry_only_in_the_guid(self):
        subprocess.run([self.probe, "alias"], cwd=self.probe.parent, check=True)

    def test_command_key_reuses_exact_copy_or_reserves_a_fresh_unpublished_guid(self):
        subprocess.run([self.probe, "command-key"], cwd=self.probe.parent, check=True)

    def test_entry_only_redeem_uses_only_base_variant_without_changing_colored_guids(self):
        subprocess.run([self.probe, "redeem"], cwd=self.probe.parent, check=True)

    def test_transfer_reconciles_stock_without_sending_before_self_create(self):
        subprocess.run([self.probe, "transfer"], cwd=self.probe.parent, check=True)

    def test_publication_limits_first_send_addition_and_native_priority(self):
        for total, advertised in ((4999, 5000), (5000, 5000), (5001, 5000), (5001, 5100), (5000, 4999)):
            with self.subTest(initial=total, advertised=advertised):
                subprocess.run([self.probe, str(total), str(advertised)], cwd=self.probe.parent, check=True, timeout=30)

    def test_return_exact_deleted_key_and_new_dyed_offer(self):
        subprocess.run([self.probe, "return-order"], cwd=self.probe.parent, check=True)

    def test_synchronized_return_deletes_before_publishing_new_offer(self):
        for mode in ("return-split", "return-missing"):
            with self.subTest(mode=mode):
                subprocess.run([self.probe, mode], cwd=self.probe.parent, check=True)

    def test_native_overflow_command_place_and_return(self):
        subprocess.run([self.probe, "native"], cwd=self.probe.parent, check=True, timeout=30)

    def test_starter_credit_on_initial_create_overflow_and_return(self):
        for mode in ("starter", "starter-split"):
            with self.subTest(mode=mode):
                subprocess.run([self.probe, mode], cwd=self.probe.parent, check=True, timeout=30)

    def test_native_id_collision_and_hidden_copy_republish(self):
        subprocess.run([self.probe, "collision"], cwd=self.probe.parent, check=True, timeout=30)

    def test_map_preload_caps_create_without_world_access(self):
        subprocess.run([self.probe, "map"], cwd=self.probe.parent, check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
