"""Run native Housing placement, storage, paint and stack-return methods offline."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
GAME = SRC / "server/game"
HOUSING = GAME / "Housing"
OBJECT = GAME / "Entities/Object"
RP = GAME / "RolePlay"
COMPILER = shutil.which("g++") or shutil.which("cl.exe") or shutil.which("clang++")


def extract(text, signature, end="\n}"):
    start = text.index(signature)
    return text[start:text.index(end, start) + len(end)]


def housing_methods():
    header = (HOUSING / "Housing.h").read_text(encoding="utf-8")
    source = (HOUSING / "Housing.cpp").read_text(encoding="utf-8")
    scene = (RP / "RoleplayPropertyScene.cpp").read_text(encoding="utf-8")
    for record in ("PlacedDecor", "CatalogEntry", "RemovedDecor", "Room", "Fixture"):
        yield extract(header, "struct " + record, "\n    };")
    yield extract(header, "class NativeBatch", "\n    };")
    for name in ("STORAGE_GUID_ENTRY_SCALE", "STORAGE_GUID_OWNER_SCALE", "PROPERTY_STORAGE_BASE"):
        yield extract(header, "static constexpr uint64 " + name, ";")
    for name in (
        "GetCatalogGuidBase", "GetDecorDbId", "NativeStockReady", "NativeMutationBlocked", "TracksNativeDyes",
        "NativeGuid", "NativeSlot", "NativePlacedSlots", "ValidateNativeStock", "NativeCopy", "TakeNativeCopy",
        "PublishNativeStock", "PublishNativeDyes", "StageNativeReturns", "MintStorageDecorVariant",
        "PopulateOwnStorageEntries", "BindDecorInsert", "PersistNativePlacement", "PlaceDecorWithGuid", "SaveToDB",
        "PlaceDecor", "RemoveDecor", "AddToCatalog", "MintStorageDecorInstance", "StartPlacingNewDecor",
    ):
        code = scene if name in ("GetCatalogGuidBase", "GetDecorDbId") else source
        start = code.index(f"Housing::{name}(")
        text = code[code.rindex("\n", 0, start) + 1:code.index("\n}", start) + 2]
        yield text.replace("Housing::", "", 1).replace("uint32 entry, bool placed) const", "uint32 entry, bool placed = false) const")


PROBE = r"""
#include "RoleplayNativeDecorStock.h"
#include "ObjectGuid.h"
#include "HousingDefines.h"
#include "guid.inc"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <utility>
ObjectGuid const ObjectGuid::Empty{};
using Dyes = std::array<uint32, MAX_HOUSING_DYE_SLOTS>;
ObjectGuid guid(uint32 id, uint64 low) { return ObjectGuid::Create<HighGuid::Housing>(1, 3, id, low); }
struct Realm {
    struct Id { uint32 Realm = 3; };
    Id GetCurrentRealmId() const { return {}; }
} realms;
auto sRealmList = &realms;
#define TC_LOG_ERROR(...) ((void)0)

enum Statement {
    CHAR_INS_CHARACTER_HOUSING_DECOR, CHAR_UPD_CHARACTER_HOUSING_CATALOG_COUNT,
    CHAR_REP_CHARACTER_HOUSING_CATALOG, CHAR_DEL_CHARACTER_HOUSING_DECOR_SINGLE,
    CHAR_DEL_CHARACTER_HOUSING_DECOR, CHAR_DEL_CHARACTER_HOUSING_ROOMS, CHAR_DEL_CHARACTER_HOUSING_FIXTURES,
    CHAR_DEL_CHARACTER_HOUSING_CATALOG, CHAR_DEL_CHARACTER_HOUSING, CHAR_INS_CHARACTER_HOUSING,
    CHAR_INS_CHARACTER_HOUSING_ROOMS, CHAR_INS_CHARACTER_HOUSING_FIXTURES, CHAR_INS_CHARACTER_HOUSING_CATALOG,
};
using CharacterDatabaseStatements = Statement;
Statement GetPropertyStatement(Statement s) { return s; }
struct CharacterDatabasePreparedStatement {
    Statement kind;
    uint64 data[32]{};
    std::string source;
    int lastString = -1;
    explicit CharacterDatabasePreparedStatement(Statement cmd) : kind(cmd) {}
    void setUInt64(int k, uint64 v) { data[k] = v; }
    void setUInt32(int k, uint32 v) { data[k] = v; }
    void setUInt8(int k, uint8 v) { data[k] = v; }
    void setInt32(int, int32) {}
    void setBool(int, bool) {}
    void setFloat(int, float) {}
    void setString(int k, std::string v) { lastString = k; source = std::move(v); }
};
CharacterDatabasePreparedStatement* PrepareHousingStatement(Statement s) {
    return new CharacterDatabasePreparedStatement(s);
}
struct Tx {
    bool tracked = false;
    std::vector<CharacterDatabasePreparedStatement> writes;
    std::map<uint32, RpsCollection::NativeDyes::Slots> variants;
    void Append(CharacterDatabasePreparedStatement* s) { writes.push_back(*s); delete s; }
    size_t GetSize() const { return writes.size(); }
    std::string selectiveDelete;
    uint64 excluded = 0;
    void PAppend(char const*, uint64) {}
    void PAppend(char const*, uint64, char const*) {}
    void PAppend(char const* sql, uint64, uint64 skip, char const* = nullptr) {
        selectiveDelete = sql;
        excluded = skip;
    }
};
using CharacterDatabaseTransaction = std::shared_ptr<Tx>;
struct {
    std::vector<Tx> commits;
    int legacy = 0;
    auto BeginTransaction() { return std::make_shared<Tx>(); }
    auto GetPreparedStatement(Statement s) { return PrepareHousingStatement(s); }
    void CommitTransaction(CharacterDatabaseTransaction const& tx) { commits.push_back(*tx); }
    void Execute(CharacterDatabasePreparedStatement* s) { ++legacy; delete s; }
    void ExecuteOrAppend(CharacterDatabaseTransaction const& t, CharacterDatabasePreparedStatement* s) {
        if (t) t->Append(s); else Execute(s);
    }
} CharacterDatabase;

namespace RpsCollection {
    bool HomesEnabled() { return true; }
    bool HousingCatalogEnabled() { return false; }
    namespace Catalog { bool IsOffer(ObjectGuid) { return false; } }
    namespace HomeScene { constexpr char Source[] = "RPS_COLLECTION"; }
    namespace NativeDyes {
        bool enabled = true, usable = true, pending = false;
        uint64 pendingId = 0;
        bool Enabled() { return enabled; }
        bool Usable() { return usable; }
        bool Ready() { return usable; }
        bool Pending(auto const&) { return pending; }
        std::weak_ptr<Tx> active;
        std::map<uint32, std::vector<std::pair<uint8,std::string>>> grants;
        HousingResult QueueGrant(auto const&, uint32 entry, uint8 type, std::string source) {
            grants[entry].emplace_back(type, std::move(source));
            return HOUSING_RESULT_SUCCESS;
        }
        bool Saving(auto const&, CharacterDatabaseTransaction const& except) {
            return !active.expired() && active.lock() != except;
        }
        bool writing = false;
        uint64 TrackSave(auto const&, CharacterDatabaseTransaction const& t, bool* skipStock = nullptr) {
            if (skipStock) *skipStock = writing;
            t->tracked = true;
            if (active.expired()) active = t;
            return pendingId;
        }
        void Save(CharacterDatabaseTransaction const& t, Scope scope, Stock const& stock, uint32 entry = 0) {
            assert(t && (t->tracked || t->writes.at(0).kind == CHAR_REP_CHARACTER_HOUSING_CATALOG));
            assert(scope.Id == (scope.Property ? 23u : 41u));
            if (entry) assert(t->variants.emplace(entry, stock.Get(entry)).second);
            else t->variants = stock.All();
        }
    }
}
namespace NativeDyes = RpsCollection::NativeDyes;
namespace RpsWorldDecor::Links { void Guard(CharacterDatabaseTransaction const& tx) { assert(tx); } }
namespace HomeGuard {
    bool Pending(auto const&) { return false; }
    bool Managed(auto const&, ObjectGuid) { return false; }
    bool BlocksStack(auto const&, ObjectGuid) { return false; }
}
namespace Battlenet {
    struct Account {
        struct Item { ObjectGuid house; uint8 source; std::string value; Dyes dyes; };
        std::map<ObjectGuid, Item> items;
        void SetHousingDecorStorageEntry(ObjectGuid g, ObjectGuid h, uint8 s, std::string v, std::optional<uint8> = {}) {
            items[g] = { h, s, v, {} };
        }
        void SetHousingDecorDyeSlots(ObjectGuid g, Dyes dyes) { items.at(g).dyes = dyes; }
        void RemoveHousingDecorStorageEntry(ObjectGuid g) { items.erase(g); }
    } account;
}
struct Housing;
enum class CriteriaType { PlaceDecor, RemoveDecor, CollectUniqueDecor };
struct Player {
    Housing* house = nullptr;
    auto GetSession() { return this; }
    auto& GetBattlenetAccount() { return Battlenet::account; }
    bool IsInWorld() { return true; }
    auto GetHousing() { return house; }
    void UpdateCriteria(CriteriaType, uint32) {}
} player;
struct Scripts {
    void OnPlayerHousingDecorAdd(Player*, uint32) {}
    void OnPlayerHousingDecorRemove(Player*, uint32) {}
} scripts;
auto sScriptMgr = &scripts;
struct { uint32 GetDecorWeightCost(uint32) { return 1; } bool IsOwnerChanging(ObjectGuid) { return false; } } sHousingMgr;
namespace GameTime { uint64 GetGameTime() { return 1; } }
constexpr float MIN_DECOR_SCALE = .01f, MAX_DECOR_SCALE = 5.f;
float GetDecorInitialScale(uint32) { return 1; }
void NormalizeDecorRotation(float&, float&, float&, float&) {}
HousingResult ValidateDecorPosition(auto const&, uint32, ObjectGuid, float, float, float) { return HOUSING_RESULT_SUCCESS; }
HousingResult CheckLightOverlap(uint32, float, float, float, bool) { return HOUSING_RESULT_SUCCESS; }
bool IsCustomPropertyInterior() { return false; }
bool OwnsPropertyDecorGuid(ObjectGuid, uint32) { return false; }
bool CanAttachPropertyDecor(ObjectGuid, ObjectGuid, ObjectGuid) { return true; }
uint32 GetMaxExteriorDecorBudget() { return 100; }
uint32 GetMaxInteriorDecorBudget() { return 100; }
uint64 GenerateDecorDbId() { return 4242; }
ObjectGuid GenerateDecorGuid(uint32 entry) { return guid(entry, GenerateDecorDbId()); }
std::atomic<uint64> s_nextDecorDbId{1};
#include "delete.inc"

struct Housing {
    static bool IsExteriorDecorPlacement(ObjectGuid) { return true; }
    #include "housing.inc"
    bool _storagePopulated = false, _nativeStockLoaded = true, _nativeDyeHistory = false, _nativeDraft = false;
    uint32 _interiorDecorWeightUsed = 0, _exteriorDecorWeightUsed = 0;
    ObjectGuid _ownerGuid = guid(9, 41), _houseGuid = guid(7, 3);
    Player* _owner = &player;
    uint64 _propertyId = 23;
    NativeDyes::Stock _nativeStock;
    CharacterDatabaseTransaction _nativeBatch;
    std::set<uint32> _nativeEntries;
    std::map<uint32, CatalogEntry> _catalog;
    std::map<ObjectGuid, PlacedDecor> _placedDecor;
    std::map<ObjectGuid, uint32> _pendingPlacements;
    std::map<ObjectGuid, Room> _rooms;
    std::map<uint32, Fixture> _fixtures;
    std::string SerializeDoorTypes(Room const&) { return {}; }
    std::string SerializeComponentStyles(Room const&) { return {}; }
    ObjectGuid _neighborhoodGuid;
    uint32 _propertySnapshotAccount = 0, _level = 1, _favor = 0, _settingsFlags = 0, _houseType = 1;
    uint32 _createTime = 1798527978;
    uint8 _plotIndex = 0, _houseSize = 1;
    bool _exteriorLocked = false;
    float _housePosX = 0, _housePosY = 0, _housePosZ = 0, _houseFacing = 0;
    std::string _houseName, _houseDescription;
    uint64 GetStorageKey() const { return _propertyId ? _propertyId : _ownerGuid.GetCounter(); }
    void SyncUpdateFields() { assert(!_nativeDraft); }
    void loadHistory() {
        #include "history.inc"
    }
    HousingResult place(ObjectGuid g, ObjectGuid parent = {}) {
        return PlaceDecorWithGuid(g, 77, 1, 1, 1, 0, 0, 0, 1, {}, 1, parent);
    }
    void publish() {
        Battlenet::account.items.clear();
        _storagePopulated = false;
        PopulateOwnStorageEntries();
    }
};

#include "batch.inc"

Dyes const red{101,0,103}, blue{0,52,0}, blank{};
void roundtrip(bool property) {
    Housing h;
    h._propertyId = property ? 23 : 0;
    player.house = &h;
    h._catalog[77] = {77, 3, DECOR_SOURCE_DEFERRED, ""};
    assert(h._nativeStock.Put(77, 8, {DECOR_SOURCE_ITEM, "item:88", red}));
    assert(h._nativeStock.Put(77, 12, {DECOR_SOURCE_SPELL, "332", blue}));
    ObjectGuid a = h.NativeGuid(77, 8), b = h.NativeGuid(77, 12), c = h.NativeGuid(77, 0);
    h.publish();
    auto& items = Battlenet::account.items;
    assert(items.size() == 3 && items.at(a).dyes == red && items.at(b).dyes == blue && items.at(c).dyes == blank);
    HousingResult result;
    assert(h.MintStorageDecorVariant(77, result, {}) == c && result == HOUSING_RESULT_SUCCESS);
    assert(h.MintStorageDecorVariant(77, result, blue) == b);
    assert(h.MintStorageDecorVariant(77, result, {9,9,9}) == c);
    assert(h.StartPlacingNewDecor(77, result) == c && h._catalog.at(77).Count == 3);
    assert(h.place(c) == HOUSING_RESULT_SUCCESS);
    assert(h.MintStorageDecorVariant(77, result, {}) == ObjectGuid::Empty);
    assert(result == HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE);
    assert(h.place(b) == HOUSING_RESULT_SUCCESS && h.place(a, b) == HOUSING_RESULT_SUCCESS);
    assert(items.at(b).dyes == blue && items.at(a).dyes == red && h._nativeStock.Empty());
    assert(h._placedDecor.at(a).SourceValue == "item:88" && h._placedDecor.at(b).SourceType == DECOR_SOURCE_SPELL);
    auto& db = CharacterDatabase.commits;
    assert(db.size() == 3 && !CharacterDatabase.legacy);
    auto const& insert = db.back().writes.at(0);
    assert(insert.kind == CHAR_INS_CHARACTER_HOUSING_DECOR && insert.data[11] == red[0] && insert.data[13] == red[2]);
    assert(insert.source == "item:88" && insert.data[21] == h.GetDecorDbId(b));
    assert(db.back().variants.at(77).empty() && db.back().writes.at(1).data[0] == 0);
    h.PublishNativeDyes(b, {99,23,1});
    assert(items.at(b).dyes == Dyes({99,23,1}));
    player.house = nullptr;
    h.PublishNativeDyes(b, blue);
    assert(items.at(b).dyes != blue && h._placedDecor.at(b).DyeSlots == blue);
    std::vector<Housing::RemovedDecor> children;
    assert(h.RemoveDecor(b, &children) == HOUSING_RESULT_SUCCESS);
    assert(db.size() == 4 && db.back().writes.size() == 4 && db.back().variants.at(77).size() == 2);
    assert(db.back().writes.back().data[2] == 2 && db.back().variants.at(77).at(8).Dyes == red);
    assert(children.size() == 1 && children[0].Guid == a && h._placedDecor.size() == 1);
    assert(h._exteriorDecorWeightUsed == 1 && h._catalog.at(77).Count == 2);
    // Reconstruct from the catalog and stock captured from the same commit.
    Housing restored;
    restored._propertyId = h._propertyId;
    restored._catalog = h._catalog;
    restored._placedDecor = h._placedDecor;
    for (auto const& [slot, copy] : db.back().variants.at(77))
        assert(restored._nativeStock.Put(77, slot, copy));
    NativeDyes::enabled = false;
    assert(restored.ValidateNativeStock() && restored.TracksNativeDyes());
    restored.publish();
    assert(items.at(a).dyes == red && items.at(b).dyes == blue && items.at(c).house == h._houseGuid);
    assert(restored.place(a) == HOUSING_RESULT_SUCCESS && restored._placedDecor.at(a).DyeSlots == red);
    assert(restored.PlaceDecor(77,1,1,1,0,0,0,1,{}) == HOUSING_RESULT_SUCCESS);
    assert(restored._placedDecor.at(b).DyeSlots == blue && restored.TracksNativeDyes());
    assert(restored.RemoveDecor(a, nullptr) == HOUSING_RESULT_SUCCESS && restored._nativeStock.Get(77).at(8).Dyes == red);
}

void reject() {
    Housing h;
    h._catalog[77] = {77, 1, 0, ""};
    assert(h._nativeStock.Put(77, 8, {6, "test", red}));
    ObjectGuid g = h.NativeGuid(77, 8);
    ObjectGuid wrongRealm = ObjectGuid::Create<HighGuid::Housing>(1, 4, 77, g.GetRawValue(0));
    for (auto fake : {h.NativeGuid(77,0), h.NativeGuid(77,9), guid(78, g.GetRawValue(0)), wrongRealm, guid(77, g.GetCounter())})
        assert(h.place(fake) != HOUSING_RESULT_SUCCESS);
    NativeDyes::pending = true;
    assert(h.place(g) != HOUSING_RESULT_SUCCESS);
    NativeDyes::pending = false;
    h._nativeStockLoaded = false;
    h.publish();
    assert(Battlenet::account.items.empty() && h.place(g) != HOUSING_RESULT_SUCCESS);
    h._nativeStockLoaded = true;
    assert(h._nativeStock.Get(77).at(8).Dyes == red && h._catalog.at(77).Count == 1 && CharacterDatabase.commits.empty());
    assert(h.place(g) == HOUSING_RESULT_SUCCESS);
    assert(h.place(g) != HOUSING_RESULT_SUCCESS);
    ObjectGuid older = guid(99, 12);
    auto& child = h._placedDecor[older];
    child.Guid = older;
    child.DecorEntryId = 99;
    child.ParentDecorGuid = g;
    child.SourceValue = "RPS_COLLECTION";
    assert(h.RemoveDecor(g, nullptr) != HOUSING_RESULT_SUCCESS);
    assert(h._placedDecor.size() == 2 && h._catalog.empty() && h._nativeStock.Empty() && CharacterDatabase.commits.size() == 1);
    child.SourceValue.clear();
    child.DyeSlots = blue;
    h._catalog[99] = {99, 1, 0, ""};
    NativeDyes::pending = true;
    assert(h.RemoveDecor(g, nullptr) != HOUSING_RESULT_SUCCESS);
    NativeDyes::pending = false;
    assert(h.RemoveDecor(g, nullptr) == HOUSING_RESULT_SUCCESS);
    assert(h._nativeStock.Get(99).at(1).Dyes == blue && h._nativeStock.Get(77).at(8).Dyes == red);
    assert(CharacterDatabase.commits.back().variants.size() == 2);
    h._catalog.erase(99);
    assert(!h.ValidateNativeStock());
}

void historical() {
    Housing h;
    h._propertyId = 0;
    auto full = h.NativeGuid(77, 6);
    auto truncated = guid(77, full.GetCounter());
    assert(full != truncated && !h.NativeSlot(truncated, 77) && h.NativeSlot(truncated, 77, true) == 6);
    auto& d = h._placedDecor[truncated];
    d.Guid = truncated;
    d.DecorEntryId = 77;
    d.DyeSlots = red;
    h._catalog[77] = {77, 7, 0, ""};
    h.publish();
    assert(!Battlenet::account.items.contains(full));
    assert(h.RemoveDecor(truncated, nullptr) == HOUSING_RESULT_SUCCESS);
    h.publish();
    assert(Battlenet::account.items.at(full).dyes == red);
    assert(h.place(truncated) != HOUSING_RESULT_SUCCESS && h.place(full) == HOUSING_RESULT_SUCCESS);
    {
        Housing::NativeBatch batch(h);
        assert(h.AddToCatalog(77, DECOR_SOURCE_SPELL, "23") == HOUSING_RESULT_SUCCESS);
    }
    h.publish();
    assert(Battlenet::account.items.at(h.NativeGuid(77, 0)).value.empty());
    assert(Battlenet::account.items.at(h.NativeGuid(77, 8)).value == "23");
}

void batch() {
    Housing h;
    {
        Housing::NativeBatch outer(h);
        for (int i = 0; i < 10; ++i)
            assert(h.AddToCatalog(77, DECOR_SOURCE_DEFERRED, {}) == HOUSING_RESULT_SUCCESS);
        for (int i = 0; i < 5; ++i)
            assert(h.place(h.NativeGuid(77, i)) == HOUSING_RESULT_SUCCESS);
        for (int i = 0; i < 5; ++i)
            assert(h.RemoveDecor(h.NativeGuid(77, i), nullptr) == HOUSING_RESULT_SUCCESS);
        assert(CharacterDatabase.commits.empty() && h._catalog.at(77).Count == 10);
    }
    auto& db = CharacterDatabase.commits;
    assert(db.size() == 1 && db.back().writes.size() == 30 && db.back().variants.at(77).size() == 5);
    auto old = CharacterDatabase.BeginTransaction();
    NativeDyes::TrackSave(h, old);
    HousingResult result;
    auto const g = h.MintStorageDecorVariant(77, result, {});
    assert(!g.IsEmpty() && result == HOUSING_RESULT_SUCCESS);
    {
        Housing::NativeBatch outer(h);
        assert(h.place(g) != HOUSING_RESULT_SUCCESS && h._catalog.at(77).Count == 10);
    }
    assert(db.size() == 1);
    old.reset();
    assert(h.place(g) == HOUSING_RESULT_SUCCESS && db.size() == 2);
}

void grants() {
    Housing h;
    h._catalog[77] = {77, 1, DECOR_SOURCE_DEFERRED, ""};
    assert(h._nativeStock.Put(77, 8, {6, "paid", red}));
    auto old = CharacterDatabase.BeginTransaction();
    NativeDyes::TrackSave(h, old);
    for (int i = 0; i < 3; ++i)
        assert(h.AddToCatalog(77, DECOR_SOURCE_SPELL, "333") == HOUSING_RESULT_SUCCESS);
    assert(CharacterDatabase.commits.empty() && h._catalog.at(77).Count == 1);
    assert(NativeDyes::grants.size() == 1);
    auto draft=h; draft._nativeDraft=true;
    draft._nativeBatch=CharacterDatabase.BeginTransaction();
    for (auto const& [type,value] : NativeDyes::grants.at(77))
        assert(draft.AddToCatalog(77,type,value)==HOUSING_RESULT_SUCCESS);
    assert(draft._catalog.at(77).Count==4 && h._catalog.at(77).Count==1);
    assert(draft._nativeBatch->writes.back().data[2]==4);
    auto const& slots = draft._nativeStock.Get(77);
    assert(slots.size() == 4 && slots.at(8).Dyes == red);
    for (uint32 i = 0; i < 3; ++i)
        assert(slots.at(i).Dyes == blank && slots.at(i).SourceValue == "333");
}

void draft() {
    Housing h;
    h._propertyId=0;
    h._catalog[77]={77,1,DECOR_SOURCE_ITEM,"paid"};
    auto key=h.NativeGuid(77,8);
    assert(h._nativeStock.Put(77,8,{DECOR_SOURCE_ITEM,"paid",red}));
    h.publish();
    Housing copy=h;
    copy._nativeDraft=true;
    copy._nativeBatch=CharacterDatabase.BeginTransaction();
    copy._owner=nullptr;
    assert(copy.place(key)==HOUSING_RESULT_SUCCESS);
    assert(copy._catalog.empty() && copy._placedDecor.at(key).DyeSlots==red);
    assert(h._catalog.at(77).Count==1 && h._placedDecor.empty() && CharacterDatabase.commits.empty());
    assert(Battlenet::account.items.at(key).house.IsEmpty() && Battlenet::account.items.at(key).dyes==red);
    assert(copy.RemoveDecor(key,nullptr)==HOUSING_RESULT_SUCCESS);
    assert(copy._catalog.at(77).Count==1 && copy._nativeStock.Get(77).at(8).Dyes==red);
    assert(Battlenet::account.items.at(key).dyes==red && CharacterDatabase.commits.empty());
}

void fullSave() {
    for (auto property : {true, false}) {
        Housing h;
        h._propertyId = property ? 23 : 0;
        h._catalog[77] = {77, 3, 0, ""};
        assert(h._nativeStock.Put(77, 8, {6, "paid", red}));
        auto a = h.NativeGuid(77, 0), b = h.NativeGuid(77, 1);
        assert(h.place(a) == HOUSING_RESULT_SUCCESS && h.place(b) == HOUSING_RESULT_SUCCESS);
        auto tx = CharacterDatabase.BeginTransaction();
        NativeDyes::pendingId = h.GetDecorDbId(a);
        h.SaveToDB(tx);
        assert(tx->tracked && tx->excluded == NativeDyes::pendingId);
        assert(tx->selectiveDelete.find("id<>{}") != std::string::npos);
        assert((tx->selectiveDelete.find("CAST(sourceValue AS BINARY)") != std::string::npos) == property);
        assert(tx->variants.at(77).at(8).Dyes == red);
        int rows = 0;
        for (auto const& stmt : tx->writes) {
            assert(stmt.kind != CHAR_DEL_CHARACTER_HOUSING_DECOR);
            if (stmt.kind == CHAR_INS_CHARACTER_HOUSING_DECOR) {
                assert(stmt.data[1] == h.GetDecorDbId(b));
                ++rows;
            }
        }
        assert(rows == 1);
        NativeDyes::pendingId = 0;
        NativeDyes::writing = true;
        tx = CharacterDatabase.BeginTransaction();
        h.SaveToDB(tx);
        assert(tx->tracked && tx->variants.empty() && tx->selectiveDelete.empty());
        bool main = false;
        for (auto const& stmt : tx->writes) {
            assert(stmt.kind != CHAR_DEL_CHARACTER_HOUSING_DECOR && stmt.kind != CHAR_INS_CHARACTER_HOUSING_DECOR);
            assert(stmt.kind != CHAR_DEL_CHARACTER_HOUSING_CATALOG && stmt.kind != CHAR_INS_CHARACTER_HOUSING_CATALOG);
            if (stmt.kind == CHAR_INS_CHARACTER_HOUSING) {
                assert(stmt.data[10] == (property ? h._createTime : 0));
                assert(stmt.lastString == (property ? 16 : 15));
                main = true;
            }
        }
        assert(main);
        NativeDyes::writing = false;
        tx = CharacterDatabase.BeginTransaction();
        h._nativeStockLoaded = false;
        h.SaveToDB(tx);
        assert(!tx->tracked && tx->writes.empty() && tx->variants.empty());
    }
}

void rollback() {
    NativeDyes::enabled = false;
    for (auto source : {DECOR_SOURCE_ITEM, DECOR_SOURCE_SPELL, DECOR_SOURCE_DEFERRED, DECOR_SOURCE_STANDARD}) {
        Housing h;
        auto a = h.NativeGuid(77, 0), b = h.NativeGuid(77, 1);
        for (auto g : {a,b}) {
            auto& d = h._placedDecor[g];
            d.Guid = g;
            d.DecorEntryId = 77;
            d.SourceType = (g == a ? DECOR_SOURCE_STANDARD : source);
            if (d.SourceType == DECOR_SOURCE_ITEM || d.SourceType == DECOR_SOURCE_SPELL)
                d.SourceValue = "1445";
        }
        h.loadHistory();
        if (source == DECOR_SOURCE_STANDARD) {
            assert(!h.TracksNativeDyes());
            continue;
        }
        assert(h.TracksNativeDyes());
        assert(h.RemoveDecor(a, nullptr) == HOUSING_RESULT_SUCCESS);
        assert(h.RemoveDecor(b, nullptr) == HOUSING_RESULT_SUCCESS);
        h.publish();
        assert(Battlenet::account.items.at(a).source == DECOR_SOURCE_STANDARD);
        assert(Battlenet::account.items.at(b).source == source);
    }
}

void legacy() {
    NativeDyes::enabled = false;
    Housing h;
    h._propertyId = 0;
    assert(!h.TracksNativeDyes());
    assert(h.AddToCatalog(77, DECOR_SOURCE_DEFERRED, {}) == HOUSING_RESULT_SUCCESS);
    assert(h.place(guid(77, 99)) == HOUSING_RESULT_SUCCESS);
    assert(CharacterDatabase.commits.empty() && CharacterDatabase.legacy == 3);
    assert(h.RemoveDecor(guid(77,99), nullptr) == HOUSING_RESULT_SUCCESS);
    assert(CharacterDatabase.commits.empty() && CharacterDatabase.legacy == 5 && h._nativeStock.Empty());
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string test = argv[1];
    if (test == "property") roundtrip(true);
    else if (test == "character") roundtrip(false);
    else if (test == "reject") reject();
    else if (test == "historical") historical();
    else if (test == "batch") batch();
    else if (test == "grants") grants();
    else if (test == "draft") draft();
    else if (test == "save") fullSave();
    else if (test == "rollback") rollback();
    else if (test == "legacy") legacy();
    else return 1;
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class NativeDecorHousing(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        guid = (OBJECT / "ObjectGuid.cpp").read_text(encoding="utf-8")
        (tmp / "guid.inc").write_text(extract(guid, "ObjectGuid ObjectGuidFactory::CreateHousing("), encoding="utf-8")
        (tmp / "housing.inc").write_text("\n".join(housing_methods()), encoding="utf-8")
        src = (HOUSING / "Housing.cpp").read_text(encoding="utf-8")
        (tmp / "delete.inc").write_text(extract(src, "void DeleteHousingScene(", "\n    }"), encoding="utf-8")
        history = src[src.index("_nativeDyeHistory = !_nativeStock.Empty();"):src.index("if (TracksNativeDyes() && !ValidateNativeStock())")]
        (tmp / "history.inc").write_text(history, encoding="utf-8")
        (tmp / "batch.inc").write_text("\n".join(extract(src, "Housing::NativeBatch::" + name)
                                                for name in ("NativeBatch(", "~NativeBatch(")), encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        cls.probe = tmp / "probe.exe"
        includes = (tmp, RP, OBJECT, HOUSING, SRC / "common", SRC / "common/Utilities")
        if Path(COMPILER).name.lower() == "cl.exe":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
        subprocess.run([COMPILER, *flags, "probe.cpp", RP / "RoleplayNativeDecorStock.cpp"], cwd=tmp, check=True)

    def test_native_roundtrip(self):
        subprocess.run([self.probe, "character"], check=True, cwd=self.probe.parent)

    def test_property_roundtrip(self):
        subprocess.run([self.probe, "property"], check=True, cwd=self.probe.parent)

    def test_invalid_guid_unavailable_schema_payment_and_stack_preflight(self):
        subprocess.run([self.probe, "reject"], check=True, cwd=self.probe.parent)

    def test_legacy_character_counter_and_mixed_acquisition(self):
        subprocess.run([self.probe, "historical"], check=True, cwd=self.probe.parent)

    def test_disabled_feature_without_prior_overrides(self):
        subprocess.run([self.probe, "legacy"], check=True, cwd=self.probe.parent)

    def test_batch_keeps_one_transaction_and_rejects_an_earlier_external_write(self):
        subprocess.run([self.probe, "batch"], check=True, cwd=self.probe.parent)

    def test_passive_grants_during_a_save_preserve_every_new_copy_and_older_paint(self):
        subprocess.run([self.probe, "grants"], check=True, cwd=self.probe.parent)

    def test_draft_never_publishes_to_live_house_or_account(self):
        subprocess.run([self.probe, "draft"], check=True, cwd=self.probe.parent)

    def test_full_save_skips_dye_payment_and_preserves_catalog(self):
        subprocess.run([self.probe, "save"], check=True, cwd=self.probe.parent)

    def test_feature_rollback_after_clearing_dyes_preserves_distinct_sources(self):
        subprocess.run([self.probe, "rollback"], check=True, cwd=self.probe.parent)


if __name__ == "__main__":
    unittest.main()
