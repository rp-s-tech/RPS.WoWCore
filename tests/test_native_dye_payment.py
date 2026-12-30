"""Compile the native dye handler against queued acknowledgements, with no server or database."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "src/server/game"
RP = GAME / "RolePlay"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")

PROBE = r"""
#define FMT_HEADER_ONLY
#include <fmt/format.h>
#include "AsyncCallbackProcessor.h"
#include "RoleplayNativeDyePayment.h"
#include "RoleplayDecorDyePayment.h"
#include "RoleplayPropertyGuestPolicy.h"
#include "RoleplayServerCollection.h"
#include "RoleplayNativeDecorStock.cpp"
#include <set>
#include <cassert>
#include <deque>
#include <vector>
#include <utility>

namespace Trinity {
    template<typename... Args> std::string StringFormat(fmt::format_string<Args...> sql, Args&&... args) {
        return fmt::format(sql,std::forward<Args>(args)...);
    }
    namespace Impl {
        std::string ByteArrayToHexStr(uint8 const* value, size_t count) {
            std::string result;
            while (count--) result += fmt::format("{:02X}", *value++);
            return result;
        }
    }
}
#define TC_LOG_ERROR(...) ((void)0)
uint32 rand32() { static uint32 n = 0; return ++n; }
struct Recorder {
    std::string sql;
    bool pinned = false;
    void RequireSession() { pinned = true; }
    template<typename... Args> void PAppend(fmt::format_string<Args...> s, Args&&... args) {
        sql += fmt::format(s,std::forward<Args>(args)...) + "\n";
    }
};
struct Field { uint64 value; uint64 GetUInt64() const { return value; } };
struct Row { Field fields[2]; Field* Fetch() { return fields; } };
using QueryResult = std::shared_ptr<Row>;
std::deque<bool> acks;
std::deque<QueryResult> reads;
struct TransactionCallback {
    std::function<void(bool)> done;
    void AfterComplete(std::function<void(bool)> f) { done = std::move(f); }
    friend bool InvokeAsyncCallbackIfReady(TransactionCallback& cb) {
        if (acks.empty()) return false;
        bool value = acks.front(); acks.pop_front(); cb.done(value); return true;
    }
};
struct QueryCallback {
    std::function<void(QueryResult)> done;
    QueryCallback&& WithCallback(std::function<void(QueryResult)> f) { done = std::move(f); return std::move(*this); }
    friend bool InvokeAsyncCallbackIfReady(QueryCallback& cb) {
        if (reads.empty()) return false;
        QueryResult value = reads.front(); reads.pop_front(); cb.done(value); return true;
    }
};
using QueryCallbackProcessor = AsyncCallbackProcessor<QueryCallback>;
enum { CHAR_UPD_CHARACTER_HOUSING_DECOR_LOCKED };
struct CharacterDatabasePreparedStatement {
    uint8 locked=0;
    void setUInt8(uint8, uint8 value) { locked=value; }
    void setUInt64(uint8, uint64) {}
};
struct {
    std::vector<std::string> writes, queries;
    std::vector<std::string> lockUpdates;
    void Execute(char const* sql) { lockUpdates.emplace_back(sql); }
    void Execute(CharacterDatabasePreparedStatement* stmt) { lockUpdates.push_back(std::to_string(stmt->locked)); }
    auto BeginTransaction() { return std::make_shared<Recorder>(); }
    TransactionCallback AsyncCommitTransaction(CharacterDatabaseTransaction const& tx) {
        assert(tx->pinned); writes.push_back(tx->sql); return {};
    }
    QueryCallback AsyncQuery(char const* sql) { queries.emplace_back(sql); return {}; }
} CharacterDatabase;

struct ObjectGuid {
    uint64 id = 0;
    uint64 GetCounter() const { return id; }
    bool IsEmpty() const { return !id; }
    bool operator==(ObjectGuid const&) const = default;
    bool operator<(ObjectGuid const& other) const { return id < other.id; }
};
namespace WorldPackets::Housing {
    class HousingDecorSetDyeSlots {
    public:
        ObjectGuid DecorGuid{99};
        std::array<int32,3> DyeColorID{11,0,13};
    } packet;
    struct HousingDecorSystemSetDyeSlotsResponse {
        ObjectGuid DecorGuid;
        uint8 Result = 0;
        uint8 Write() { return Result; }
    };
    struct HousingDecorPlaceResponse : HousingDecorSystemSetDyeSlotsResponse { ObjectGuid PlayerGuid; uint32 Field_09; };
    using HousingDecorRemoveResponse = HousingDecorSystemSetDyeSlotsResponse;
}
using WorldPackets::Housing::packet;
using Colors = RpsWorldDecor::Dyes::Slots;
bool enabled=true, ready=true, allow=true, guest=false, dirty=false, sufficient=true, stock=true;
int charges=0, appliedCount=0, refunds=0, publishes=0, visuals=0;
std::function<void(bool)> flushed;
namespace RpsProperty {
    struct SceneWrite {};
    struct Visit { uint64 UnitId=30, Source=88; uint32 Generation=4; } visit;
    bool IsClosing(uint64) { return false; }
    std::shared_ptr<SceneWrite> TrackWrite(uint64) {
        static std::weak_ptr<SceneWrite> ticket;
        auto current = ticket.lock();
        if (!current) ticket = current = std::make_shared<SceneWrite>();
        return current;
    }
}
namespace RpsCollection {
    bool IsWorldThread() { return true; }
    namespace NativeDyes {
        void Save(CharacterDatabaseTransaction const& tx, Scope scope, Stock const& stock, uint32 entry) {
            tx->PAppend("Stock {} {} {}",scope.Id,entry,stock.Get(entry).size());
        }
        bool Requested() { return enabled; }
        bool Enabled() { return enabled && ready; }
        bool Ready() { return ready; }
    }
    namespace HomeScene { constexpr char Source[] = "RPS_COLLECTION"; }
    namespace HomeGuard {
        bool Managed(Housing const&, ObjectGuid) { return false; }
        bool Pending(Housing const&) { return false; }
    }
    namespace HomeWrite {
        void LockHome(CharacterDatabaseTransaction const& tx, Scope const& home, uint64 actor, uint32 bnet) {
            tx->PAppend("LockHome {} {} {} {} {}",home.Scene,home.Generation,home.UnitId,actor,bnet);
        }
    }
}
namespace RpsWorldDecor::Links {
    void Guard(CharacterDatabaseTransaction const& tx) { tx->PAppend("Guard 1"); }
}
struct Map { virtual ~Map() = default; };
struct HousingMap : Map {
    void UpdateDecorDyes(ObjectGuid,Colors const&) { ++visuals; }
    void SpawnDecorItem(uint8,auto const&,ObjectGuid) { ++visuals; }
    void DespawnDecorItem(uint8,ObjectGuid) { ++visuals; }
};
struct HouseInteriorMap : Map {
    struct Occupant {
        Occupant const* GetSource() const { return this; }
        bool IsInWorld() const { return true; }
    };
    RpsProperty::InstanceKey<ObjectGuid> admission{30,4,{}};
    auto GetPropertyKey() const { return admission; }
    uint64 GetPropertyId() const { return 42; }
    ObjectGuid GetOwnerGuid() const { return {42}; }
    auto GetPlayers() const { return std::array<Occupant,1>{}; }
    void UpdateDecorDyes(ObjectGuid,Colors const&) { ++visuals; }
    void SpawnSingleInteriorDecor(auto const&,ObjectGuid) { assert(!sessionRepliesEmpty()); ++visuals; }
    void DespawnDecorItem(ObjectGuid) { ++visuals; }
    static bool sessionRepliesEmpty();
} interior;
struct MapManager {
    Map* FindMap(uint32 map, uint32 instance) const { return map==5001 && instance==33 ? &interior : nullptr; }
} manager;
auto* sMapMgr = &manager;
Player* online = nullptr;
namespace ObjectAccessor { Player* FindConnectedPlayer(ObjectGuid) { return online; } }
struct Session {
    std::vector<uint8> replies;
    bool PlayerLogout() const { return false; }
    Player* GetPlayer() const { return online; }
    uint32 GetBattlenetAccountId() const { return 73; }
    uint32 GetAccountId() const { return 28; }
    void SendPacket(uint8 reply) { replies.push_back(reply); }
    Session& GetBattlenetAccount() { return *this; }
    void RemoveHousingDecorStorageEntry(ObjectGuid) {}
    void SendUpdateToPlayer(Player*) {}
} session;
bool HouseInteriorMap::sessionRepliesEmpty() { return session.replies.empty(); }
namespace RpsWorldDecor::Plot { bool IsSynthetic(ObjectGuid) { return false; } }
enum class CriteriaType { PlaceDecor, RemoveDecor, CollectUniqueDecor };
int criteria=0, syncs=0, populates=0;
struct Scripts {
    void OnPlayerHousingDecorAdd(Player*,uint32) {}
    void OnPlayerHousingDecorRemove(Player*,uint32) {}
} scripts;
auto* sScriptMgr=&scripts;
struct { bool IsOwnerChanging(ObjectGuid) const { return false; } } sHousingMgr;
namespace NativeDyes=RpsCollection::NativeDyes;
namespace HomeGuard=RpsCollection::HomeGuard;
class Housing {
public:
    #include "placed.inc"
    struct RemovedDecor { ObjectGuid Guid; };
    struct CatalogEntry { uint32 DecorEntryId=0, Count=0; uint8 SourceType=0; std::string SourceValue; };
    std::map<ObjectGuid,PlacedDecor> _placedDecor;
    std::map<uint32,CatalogEntry> _catalog;
    std::set<ObjectGuid> _pendingPlacements;
    std::set<uint32> _nativeEntries;
    RpsCollection::NativeDyes::Stock _nativeStock;
    CharacterDatabaseTransaction _nativeBatch;
    bool _nativeDyeHistory=false, _nativeDraft=false;
    uint32 _interiorDecorWeightUsed=1, _exteriorDecorWeightUsed=0;
    Player* _owner=nullptr;
    bool NativeMutationBlocked() const { return RpsCollection::NativeDyes::Pending(*this) || RpsCollection::NativeDyes::Saving(*this); }
    bool IsStoragePopulated() const { return true; }
    uint8 GetPlotIndex() const { return 1; }
    std::set<uint32> NativePlacedSlots(uint32) const { return {}; }
    void SyncUpdateFields() { ++syncs; }
    void PopulateCatalogStorageEntries() { ++populates; }
    HousingResult AddToCatalog(uint32 entry,uint8 source,std::string const& value) {
        assert(_nativeDraft && _nativeBatch && !_owner);
        auto& current=_catalog[entry]; current.DecorEntryId=entry; ++current.Count;
        current.SourceType=source; current.SourceValue=value;
        _nativeEntries.insert(entry);
        _nativeBatch->PAppend("Grant {} {}",entry,current.Count);
        return HOUSING_RESULT_SUCCESS;
    }
    HousingResult RemoveDecor(ObjectGuid guid,std::vector<RemovedDecor>* children) {
        assert(_nativeDraft && _nativeBatch && _owner);
        if (!_placedDecor.contains(guid)) return HOUSING_RESULT_DECOR_NOT_FOUND;
        for (auto const& [id,decor] : _placedDecor) {
            if (id!=guid) children->push_back({id});
            auto& current=_catalog[decor.DecorEntryId]; current.DecorEntryId=decor.DecorEntryId; ++current.Count;
            _nativeEntries.insert(decor.DecorEntryId);
            assert(_nativeStock.Put(decor.DecorEntryId,uint32(id.id),{0,"",decor.DyeSlots}));
        }
        _placedDecor.clear(); _interiorDecorWeightUsed=0;
        return HOUSING_RESULT_SUCCESS;
    }
    uint64 _propertyId = 0;
    ObjectGuid _ownerGuid{42}, _houseGuid{80};
    uint64 GetPropertyId() const { return _propertyId; }
    uint64 GetNativeStorageKey() const { return 42; }
    uint64 GetNativeDecorDbId(ObjectGuid guid) const { return guid.id; }
    uint64 GetStorageKey() const { return GetNativeStorageKey(); }
    uint64 GetDecorDbId(ObjectGuid guid) const { return GetNativeDecorDbId(guid); }
    CharacterDatabasePreparedStatement* PrepareHousingStatement(int) { static CharacterDatabasePreparedStatement stmt; return &stmt; }
    HousingResult SetDecorLocked(ObjectGuid, bool);
    ObjectGuid GetHouseGuid() const { return {80}; }
    ObjectGuid GetOwnerGuid() const { return {42}; }
    Player* GetOwner() const { return online; }
    bool GetPropertySnapshotAccount() const { return false; }
    HousingEditorMode GetEditorMode() const { return HOUSING_EDITOR_MODE_CUSTOMIZE; }
    bool NativeStockReady() const { return stock; }
    bool TracksNativeDyes() const { return ready; }
    static bool IsExteriorDecorPlacement(ObjectGuid) { return false; }
    static bool PaymentPending(ObjectGuid) { return false; }
    PlacedDecor const* GetPlacedDecor(ObjectGuid guid) const { return _placedDecor.contains(guid) ? &_placedDecor.at(guid) : nullptr; }
    void PublishNativeDyes(ObjectGuid guid, Colors const& colors) {
        assert(_placedDecor.at(guid).Guid == guid); _placedDecor.at(guid).DyeSlots=colors; ++publishes;
    }
} house;
#include "locked.inc"
class Player : public std::enable_shared_from_this<Player> {
public:
    struct Info { std::optional<ObjectGuid> CurrentHouse; };
    std::optional<Info> m_playerHouseInfoComponentData;
    void UpdateCriteria(CriteriaType,uint32) { ++criteria; }
    auto GetWeakPtr() { return weak_from_this(); }
    ObjectGuid GetGUID() const { return {42}; }
    uint32 GetMapId() const { return 5001; }
    uint32 GetInstanceId() const { return 33; }
    uint32 GetInGameTime() const { return 68; }
    Map* GetMap() const { return &interior; }
    Session* GetSession() const { return &session; }
    bool IsInWorld() const { return true; }
    bool IsBeingTeleported() const { return false; }
    bool IsPropertyGuest() const { return guest; }
    bool IsPropertyPreview() const { return false; }
    bool HasValidPropertyVisit() const { return true; }
    auto GetPropertyVisit() const { return &RpsProperty::visit; }
    Housing* GetHousing() const { return &house; }
    Housing* GetHousingByPropertyId(uint64 id) const { return id==house._propertyId ? &house : nullptr; }
    Housing* GetHousingByOwner(ObjectGuid guid) const { return guid.id==42 ? &house : nullptr; }
};
namespace RpsWorldDecor::Dyes {
    namespace Recovery { bool Ready() { return ready; } }
    HousingResult Payment::Prepare(Player&, uint32 entry, Slots const& before, std::array<int32,3> const& request, bool service) {
        assert(!service && (entry==26711 || entry==26708));
        for (size_t i=0; i<3; ++i) _colors[i]=uint32(request[i]);
        _cost = *Price(before,_colors,[](size_t,uint32 id){ return id; });
        if (!_cost.empty()) _debits.push_back({nullptr,1});
        return sufficient ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_MISSING_DYE;
    }
    bool Payment::FlushDirty(Player&,std::function<void(bool)> done) {
        if (dirty) flushed = std::move(done);
        return dirty;
    }
    bool Payment::Recheck(Player&) { return sufficient; }
    void Payment::Charge(Player&, CharacterDatabaseTransaction const& tx, uint64 nonce) {
        assert(nonce);
        if (!_cost.empty()) { ++charges; _owner=42; tx->PAppend("Debit {}",nonce); }
    }
    void Payment::Finish(Player*,uint64 id,bool applied,bool confirmed) {
        assert(id==packet.DecorGuid.id && confirmed);
        if (_owner) { if (applied) ++appliedCount; else ++refunds; _owner=0; }
    }
}
#include "RoleplayNativeDyePayment.cpp"

using namespace RpsCollection::NativeDyes;
bool send() { return Handle(*online,house,packet,[](Player*,Housing const*) { return allow; }); }
void ack(bool success) { acks.push_back(success); Update(); assert(acks.empty()); }
void flush(bool success) { std::exchange(flushed,{})(success); }
void lookup(uint64 changed, uint64 state) {
    reads.push_back(std::make_shared<Row>(Row{{{changed},{state}}})); Update(); assert(reads.empty());
}
void award(uint32 entry) {
    assert(QueueGrant(house,entry,5,"reward")==HOUSING_RESULT_SUCCESS);
}
void retryStock() {
    assert(StockRetries.size()==1);
    auto node=StockRetries.extract(StockRetries.begin()); node.key()=Clock::now(); StockRetries.insert(std::move(node)); Update();
}
void retry() {
    assert(Retries.size()==1);
    auto node=Retries.extract(Retries.begin()); node.key()=Clock::now(); Retries.insert(std::move(node)); Update();
}
int main(int argc, char** argv) {
    assert(argc==2);
    auto actor = std::make_shared<Player>();
    online=actor.get();
    auto& d=house._placedDecor[{99}];
    d.Guid={99}; d.DecorEntryId=26711; d.DyeSlots={3,0,13}; d.PlacementTime=17; d.SourceValue="x'"; d.Locked=true;
    d.ParentDecorGuid={77}; d.RoomGuid={56}; d.PosX=1.5f;
    auto& sql=CharacterDatabase.writes;
    std::string scenario=argv[1];
    if (scenario=="gates") {
        enabled=false; assert(!send()); enabled=true;
        ready=false; assert(send() && session.replies.back()==HOUSING_RESULT_DB_ERROR); ready=true;
        stock=false; assert(send() && session.replies.back()==HOUSING_RESULT_DB_ERROR); stock=true;
        guest=true; assert(send()); guest=false;
        allow=false; assert(send()); allow=true;
        d.SourceValue="RPS_COLLECTION"; assert(send()); d.SourceValue="";
        sufficient=false; assert(send() && session.replies.back()==73); sufficient=true;
        auto save=CharacterDatabase.BeginTransaction(); assert(!TrackSave(house,save)); assert(send());
        assert(sql.empty() && charges==0 && !Pending(house));
        house._propertyId=42;
        auto ticket=RpsProperty::TrackWrite(42); assert(send() && sql.empty()); ticket.reset();
        assert(send() && charges==1 && Pending(house));
        assert(sql.back().starts_with("LockHome 42 4 30 42 73\nUPDATE rps_property_decor "));
        assert(sql.back().find("propertyId=42 AND id=99")!=std::string::npos);
        assert(TrackSave(house,save)==99 && send() && charges==1);
        assert(publishes==0 && visuals==0 && d.DyeSlots[0]==3);
        ack(true);
        assert(!Pending(house) && publishes==1 && visuals==1 && d.DyeSlots[0]==11 && appliedCount==1);
        assert(send() && charges==1 && sql.size()==1);
    } else if (scenario=="busy_replies") {
        // A competing scene write must reject all three operations with the same client code.
        house._propertyId=42;
        auto ticket=RpsProperty::TrackWrite(42);
        assert(send());
        Place(*online,house,{100},[](Housing&) { return HOUSING_RESULT_INVALID_INTERACTION; });
        Remove(*online,house,{99});
        assert(session.replies==std::vector<uint8>({105,105,105}));
        assert(sql.empty() && charges==0 && !Pending(house));
    } else if (scenario=="saves") {
        enabled=false;
        auto first=CharacterDatabase.BeginTransaction(), second=CharacterDatabase.BeginTransaction();
        assert(!TrackSave(house,first) && !TrackSave(house,first));
        assert(Saving(house) && !Saving(house,first) && Gates.at(Storage(house)).Saves.size()==1);
        assert(!TrackSave(house,second) && Saving(house,first) && Saving(house,second));
        first.reset(); assert(Saving(house) && !Saving(house,second));
        house._propertyId=42; assert(!Saving(house)); house._propertyId=0;
        second.reset(); assert(!Saving(house)); Update(); assert(Gates.empty());
    } else if (scenario=="grants") {
        auto snapshot=CharacterDatabase.BeginTransaction(); TrackSave(house,snapshot);
        award(11); award(11); award(12); award(11); Update();
        assert(BusyCharacter(42) && !BusyCharacter(43) && Saving(house));
        assert(sql.empty() && house._catalog.empty() && !syncs && !criteria);
        snapshot.reset(); Update();
        assert(sql.size()==1 && house._catalog.empty() && !populates);
        assert(sql[0].find("Grant 11 3")!=std::string::npos && sql[0].find("Grant 12 1")!=std::string::npos);
        award(11); ack(true);
        assert(sql.size()==2 && house._catalog.at(11).Count==3 && criteria==2 && syncs==1);
        assert(sql[1].find("Grant 11 4")!=std::string::npos);
        ack(false); ack(true); lookup(1,0);
        assert(!BusyCharacter(42) && house._catalog.at(11).Count==4 && criteria==2 && syncs==2);
        house._propertyId=42; award(11); assert(Saving(house) && !BusyCharacter(42));
    } else if (scenario=="pending_grant") {
        assert(send() && Pending(house) && BusyCharacter(42));
        award(11); award(11); Update();
        assert(sql.size()==1 && Pending(house) && Saving(house));
        ack(false); ack(true); assert(sql.size()==2);
        lookup(1,1);
        assert(sql.size()==3 && sql.back().find("Grant 11 2")!=std::string::npos && !Pending(house));
        assert(BusyCharacter(42) && charges==1 && appliedCount==1 && !refunds && house._catalog.empty());
        ack(false); ack(true); lookup(0,1);
        assert(house._catalog.empty() && !criteria && BusyCharacter(42));
        retryStock(); assert(sql.back()==sql[2]); ack(true);
        assert(!BusyCharacter(42) && house._catalog.at(11).Count==2 && criteria==1);
    } else if (scenario=="unlock_payment") {
        ObjectGuid full{0x8000005DC10CCC80ULL}, alias{0x5DC10CCC80ULL};
        house._propertyId=42;
        auto& current=house._placedDecor[full]; current=d; current.Guid=full; current.DecorEntryId=26708;
        auto& unrelated=house._placedDecor[alias]; unrelated=current; unrelated.Guid=alias;
        auto& locks=CharacterDatabase.lockUpdates;
        packet.DecorGuid=full; packet.DyeColorID={11,0,23};
        assert(house.SetDecorLocked(full,true)==HOUSING_RESULT_SUCCESS);
        dirty=true; assert(send() && Pending(house) && !charges);
        assert(house.SetDecorLocked(full,true)==HOUSING_RESULT_INVALID_INTERACTION);
        assert(house.SetDecorLocked(alias,false)==HOUSING_RESULT_INVALID_INTERACTION);
        ++RpsProperty::visit.Source;
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_INVALID_INTERACTION);
        --RpsProperty::visit.Source;
        ++current.PlacementTime;
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_INVALID_INTERACTION);
        --current.PlacementTime;
        auto other=std::make_shared<Player>(); online=other.get();
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_INVALID_INTERACTION);
        online=actor.get(); guest=true;
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_INVALID_INTERACTION);
        guest=false;
        assert(locks.empty() && current.Locked && unrelated.Locked);
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_SUCCESS);
        assert(!current.Locked && unrelated.Locked && !syncs && !visuals && session.replies.empty());
        assert(locks.size()==1 && locks[0].starts_with("UPDATE rps_property_decor SET locked=0 WHERE locked=1 AND propertyId=42 AND id="+std::to_string(full.id)));
        assert(locks[0].find("houseDecorId=26708")!=std::string::npos && locks[0].find("dyeSlot")==std::string::npos);
        flush(true); assert(charges==1 && Pending(house) && session.replies.empty());
        ack(false); ack(true); assert(Pending(house) && current.DyeSlots[0]==3 && !current.Locked);
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_SUCCESS && session.replies.empty());
        lookup(1,1);
        assert(!current.Locked && unrelated.Locked && current.DyeSlots[0]==11 && current.DyeSlots[2]==23);
        assert(locks.size()==1 && !Pending(house) && appliedCount==1 && !refunds && session.replies.size()==1);
        assert(house.SetDecorLocked(full,true)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked(full,false)==HOUSING_RESULT_SUCCESS);
        assert(!current.Locked && locks.size()==1);
    } else if (scenario=="unlock_save") {
        d.Locked=false;
        auto& locks=CharacterDatabase.lockUpdates;
        auto& other=house._placedDecor[{100}]; other=d; other.Guid={100};
        assert(house.SetDecorLocked({99},true)==HOUSING_RESULT_SUCCESS && !d.Locked);
        auto tx=CharacterDatabase.BeginTransaction(); TrackSave(house,tx);
        assert(house.SetDecorLocked({100},false)==HOUSING_RESULT_INVALID_INTERACTION);
        assert(house.SetDecorLocked({99},false)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked({99},true)==HOUSING_RESULT_INVALID_INTERACTION);
        assert(!syncs && locks.empty() && Saving(house));
        tx.reset(); enabled=false; ready=false;
        assert(house.SetDecorLocked({99},true)==HOUSING_RESULT_SUCCESS && d.Locked);
        assert(house.SetDecorLocked({99},false)==HOUSING_RESULT_SUCCESS && !d.Locked);
        assert(locks.size()==2 && locks[0]=="1" && locks[1]=="0" && syncs==2);
    } else if (scenario=="remove") {
        house._placedDecor[{100}]=d; house._placedDecor.at({100}).Guid={100};
        Remove(*online,house,{99});
        assert(sql.size()==1 && !syncs && !criteria && !visuals && session.replies.empty());
        assert(house._placedDecor.size()==2 && house._catalog.empty() && BusyCharacter(42));
        assert(house.SetDecorLocked({100},false)==HOUSING_RESULT_INVALID_INTERACTION);
        assert(house.SetDecorLocked({99},false)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked({99},true)==HOUSING_RESULT_INVALID_INTERACTION);
        assert(!house._placedDecor.at({99}).Locked && house._placedDecor.at({100}).Locked);
        assert(session.replies.empty() && !syncs && !visuals);
        Remove(*online,house,{99});
        assert(sql.size()==1 && session.replies.back()==HOUSING_RESULT_INVALID_INTERACTION && !syncs && !visuals);
        auto save=CharacterDatabase.BeginTransaction(); bool skip=false;
        TrackSave(house,save,&skip); assert(skip); save.reset();
        ack(false); ack(true); lookup(0,1);
        assert(!BusyCharacter(42) && house._placedDecor.size()==2 && !populates && !visuals);
        assert(!house._placedDecor.at({99}).Locked);
        assert(session.replies.back()==HOUSING_RESULT_DB_ERROR);
        Remove(*online,house,{99}); ack(false); ack(false); retryStock(); ack(true);
        reads.push_back(nullptr); Update(); retryStock(); ack(true); lookup(0,0);
        assert(BusyCharacter(42) && house._catalog.empty() && !visuals && !syncs);
        retryStock(); ack(true);
        assert(CharacterDatabase.queries.back().find("slotIndex=100")!=std::string::npos);
        assert(CharacterDatabase.queries.back().find("ownerGuid=42 AND id=99")!=std::string::npos);
        lookup(1,0); assert(!BusyCharacter(42) && house._placedDecor.empty());
        assert(house._catalog.at(26711).Count==2 && house._nativeStock.Get(26711).size()==2);
        assert(syncs==1 && populates==1 && visuals==2 && criteria==2 && session.replies.back()==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked({100},false)==HOUSING_RESULT_DECOR_NOT_FOUND);
        assert(house.SetDecorLocked({99},false)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked({99},false)==HOUSING_RESULT_DECOR_NOT_FOUND);
        assert(house.SetDecorLocked({99},true)==HOUSING_RESULT_DECOR_NOT_FOUND);
        auto committed=sql.size();
        Remove(*online,house,{99});
        assert(sql.size()==committed && session.replies.back()==HOUSING_RESULT_DECOR_NOT_FOUND);
        assert(house._catalog.at(26711).Count==2 && visuals==2 && criteria==2);
    } else if (scenario=="place") {
        auto item=d; item.Locked=false; house._placedDecor.clear(); house._catalog[26711]={26711,1,0,""};
        house._pendingPlacements.insert(item.Guid);
        auto stage=[&](Housing& draft) {
            assert(draft._nativeDraft && draft._nativeBatch && &draft!=&house);
            if (draft._placedDecor.contains(item.Guid)) return HOUSING_RESULT_INVALID_DECOR_ITEM;
            draft._catalog.erase(26711); draft._nativeEntries.insert(26711); draft._placedDecor[item.Guid]=item;
            return HOUSING_RESULT_SUCCESS;
        };
        Place(*online,house,item.Guid,stage);
        assert(house._placedDecor.empty() && !visuals && !criteria && session.replies.empty() && BusyCharacter(42));
        assert(house.SetDecorLocked(item.Guid,false)==HOUSING_RESULT_SUCCESS);
        assert(house.SetDecorLocked(item.Guid,true)==HOUSING_RESULT_DECOR_NOT_FOUND);
        assert(house.SetDecorLocked({100},false)==HOUSING_RESULT_DECOR_NOT_FOUND);
        assert(house._placedDecor.empty() && session.replies.empty() && !syncs && CharacterDatabase.lockUpdates.empty());
        Place(*online,house,item.Guid,stage);
        assert(sql.size()==1 && session.replies.back()==HOUSING_RESULT_INVALID_INTERACTION && !syncs && !visuals);
        ack(false); ack(true); lookup(0,1);
        assert(!BusyCharacter(42) && house._placedDecor.empty() && house._catalog.at(26711).Count==1);
        assert(house.SetDecorLocked(item.Guid,false)==HOUSING_RESULT_DECOR_NOT_FOUND);
        session.replies.clear();
        Place(*online,house,item.Guid,stage);
        assert(house.SetDecorLocked(item.Guid,false)==HOUSING_RESULT_SUCCESS);
        ack(true);
        assert(!BusyCharacter(42) && house._placedDecor.at(item.Guid).DyeSlots==item.DyeSlots && house._catalog.empty());
        assert(!house._placedDecor.at(item.Guid).Locked && CharacterDatabase.lockUpdates.empty());
        assert(!house._pendingPlacements.contains(item.Guid) && criteria==1 && visuals==1 && syncs==1);
        auto committed=sql.size();
        Place(*online,house,item.Guid,stage);
        assert(sql.size()==committed && session.replies.back()==HOUSING_RESULT_INVALID_DECOR_ITEM);
        assert(criteria==1 && visuals==1 && syncs==1 && house._catalog.empty());
    } else if (scenario=="flush") {
        house._propertyId=42; dirty=true;
        assert(send()); ++d.PlacementTime; flush(true);
        assert(send()); ++RpsProperty::visit.Generation; flush(true);
        assert(send()); allow=false; flush(true); allow=true;
        assert(send()); d.DyeSlots[0]=23; flush(true);
        assert(send()); sufficient=false; flush(true); sufficient=true;
        assert(send()); flush(false);
        assert(!Pending(house) && charges==0 && sql.empty() && refunds==0);
        assert(send()); flush(true); assert(charges==1 && !publishes); ack(true); assert(publishes==1);
    } else if (scenario=="unknown") {
        assert(send() && charges==1 && Pending(house));
        assert(sql.front().find("h.guid=42 AND c.account=28 FOR UPDATE")!=std::string::npos);
        assert(sql.front().find("UPDATE character_housing_decor SET dyeSlot0=11,dyeSlot1=0,dyeSlot2=13 WHERE ownerGuid=42 AND id=99")!=std::string::npos);
        assert(sql.front().find("placementTime=17 AND sourceType=")!=std::string::npos);
        assert(sql.front().find("X'7827' AND roomGuid=56 AND parentDecorGuid=77")!=std::string::npos);
        assert(sql.front().find("CAST(1.5 AS FLOAT)")!=std::string::npos);
        assert(sql.front().find("AND (dyeSlot0,dyeSlot1,dyeSlot2)=(3,0,13)\nGuard 1\nDebit ")!=std::string::npos);
        ack(false); assert(sql.back()=="DO (SELECT id FROM character_housing_decor WHERE ownerGuid=42 AND id=99 FOR UPDATE)\n");
        ack(false); assert(CharacterDatabase.queries.empty()); retry(); ack(true);
        assert(CharacterDatabase.queries.back().find("WHERE actorGuid=42 AND nonce=")!=std::string::npos);
        reads.push_back(nullptr); Update(); retry(); ack(true); lookup(0,1);
        assert(Pending(house) && charges==1 && !publishes && !refunds && session.replies.empty());
        retry(); ack(true); lookup(1,3);
        assert(Pending(house) && charges==1 && !publishes && !refunds);
        retry(); ack(true); lookup(1,1);
        assert(!Pending(house) && charges==1 && appliedCount==1 && publishes==1 && !refunds);
    } else if (scenario=="rollback") {
        assert(send()); ack(false); ack(true); lookup(0,3);
        assert(!Pending(house) && refunds==1 && publishes==0 && session.replies.back()==HOUSING_RESULT_DB_ERROR);
        assert(send()); ack(false); ack(true); lookup(0,0);
        assert(refunds==2 && !publishes && d.DyeSlots[0]==3);
        packet.DyeColorID={0,0,0}; assert(send()); ack(false); ack(true); lookup(1,3);
        assert(charges==2 && refunds==2 && publishes==1 && d.DyeSlots==Colors{});
    } else if (scenario=="logout") {
        assert(send()); online=nullptr; ack(true);
        assert(!Pending(house) && !publishes && !refunds && appliedCount==1 && session.replies.empty());
    } else if (scenario=="visitors") {
        house._propertyId=42;
        assert(send()); online=nullptr; ack(true);
        assert(visuals==1 && !publishes && !refunds && appliedCount==1);
        online=actor.get(); assert(send()); online=nullptr;
        ++interior.admission.Generation; ack(true);
        assert(visuals==1 && !publishes && !refunds && appliedCount==2);
    } else return 1;
}
"""


@unittest.skipUnless(COMPILER, "Requires C++20")
class NativeDyePayment(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = cls.tmp = Path(work.name)
        for name in ("Account", "DatabaseEnv", "HouseInteriorMap", "Housing", "HousingMap", "HousingPackets", "Log",
                     "MapManager", "ObjectAccessor", "Player", "Random", "RoleplayCollectionHomeGuard", "RoleplayDecorDyeRecovery",
                     "RoleplayWorldPlotMirror", "ScriptMgr", "DBCEnums",
                     "RoleplayNativeDecorStorage", "RoleplayProperty", "RoleplayWorldDecorLinks", "StringFormat", "Util",
                     "WorldSession"):
            (tmp / (name + ".h")).touch()
        (tmp / "DatabaseEnvFwd.h").write_text(
            "#pragma once\n#include <memory>\nstruct Recorder; using CharacterDatabaseTransaction=std::shared_ptr<Recorder>;\n")
        housing = (GAME / "Housing/Housing.h").read_text(encoding="utf-8")
        implementations = (GAME / "Housing/Housing.cpp").read_text(encoding="utf-8")
        begin = implementations.index("HousingResult Housing::SetDecorLocked(")
        end = implementations.index("\n}", begin) + 2
        (tmp / "locked.inc").write_text(implementations[begin:end], encoding="utf-8")
        (tmp / "placed.inc").write_text(housing[housing.index("struct PlacedDecor"):housing.index("struct Room\n")],
                                        encoding="utf-8")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        shutil.copyfile(RP / "RoleplayNativeDyePayment.cpp", tmp / "RoleplayNativeDyePayment.cpp")
        includes = (tmp, RP, GAME / "Housing", ROOT / "src/common", ROOT / "src/common/Utilities", ROOT / "dep/fmt/include")
        if Path(COMPILER).name.lower() == "cl.exe":
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
        else:
            flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *(f"-I{p}" for p in includes), "-o", "probe.exe"]
        subprocess.run([COMPILER, *flags, "probe.cpp"], cwd=tmp, check=True)

    def run_case(self, name):
        subprocess.run([self.tmp / "probe.exe", name], cwd=self.tmp, check=True, timeout=15)

    def test_feature_gate_owner_scope_and_concurrent_save(self):
        self.run_case("gates")

    def test_busy_scene_result_for_dye_place_and_remove(self):
        self.run_case("busy_replies")

    def test_revalidate_after_inventory_checkpoint(self):
        self.run_case("flush")

    def test_batch_and_preexisting_dyes_after_disabling_feature(self):
        self.run_case("saves")

    def test_passive_rewards_coalesce_only_the_same_entry_and_block_deletion(self):
        self.run_case("grants")

    def test_passive_rewards_wait_for_unconfirmed_payment(self):
        self.run_case("pending_grant")

    def test_return_stack_requires_verified_placement_and_stock(self):
        self.run_case("remove")

    def test_place_rolls_back_without_premature_success_or_spawn(self):
        self.run_case("place")

    def test_exact_unlock_during_flush_payment_and_lost_ack(self):
        self.run_case("unlock_payment")

    def test_selection_during_save_and_unmodified_legacy_locks(self):
        self.run_case("unlock_save")

    def test_lost_ack_and_failed_verification_never_replay_or_refund(self):
        self.run_case("unknown")

    def test_cas_rollback_inventory_winner_and_free_reset(self):
        self.run_case("rollback")

    def test_logout_after_submission(self):
        self.run_case("logout")

    def test_guest_visibility_after_owner_exit_stays_in_original_instance(self):
        self.run_case("visitors")


if __name__ == "__main__":
    unittest.main()
