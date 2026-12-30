"""Exercise the real WORLD coordinator, ledger and planner with stub sessions and a model pair."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


CORE = Path(__file__).resolve().parents[1]
RP = CORE / "src/server/game/RolePlay"

# Substitute only process boundaries. No game server, saved accounts, DB or DBC.
CONTEXT = r"""
#include "RoleplayCollectionWorld.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayCollectionWrite.h"
#include "RoleplayWorldModels.h"
#include <cassert>
#include <map>
#include <string>

#define TC_LOG_ERROR(...) ((void)0)

struct WorldSession {
    uint32 Account;
    uint32 GameAccount = 21;
    uint32 GetSecurity() const { return 2; }
    uint32 GetAccountId() const { return GameAccount; }
    uint32 GetBattlenetAccountId() const { return Account; }
};
enum class HighGuid { Player };
struct ObjectGuid {
    uint64 Id;
    uint64 GetCounter() const { return Id; }
    template<HighGuid> static ObjectGuid Create(uint64 id) { return {id}; }
};
struct Player {
    ObjectGuid Id;
    WorldSession Client;
    uint64 Serial;
    RpsCollection::WorldMode Mode = RpsCollection::WorldMode::Personal;
    bool InspectAll = false;
    uint32 FilteredEntry = 0;
    bool CanInspectWorldObjects() const { return InspectAll; }
    WorldSession const* GetSession() const { return &Client; }
    ObjectGuid GetGUID() const { return Id; }
};
namespace GameObjectSettingsAdapter {
    bool AcceptDecor(Player const& p, uint32 entry) { return entry != p.FilteredEntry; }
}
struct Position { float X, Y, Z; };
namespace ObjectAccessor {
    Player* Current;
    Player* FindConnectedPlayer(ObjectGuid id) { return Current->Id.Id == id.Id ? Current : nullptr; }
}
namespace RpsWorldDecor {
    uint64 SessionId(Player const& p) { return p.Serial; }
    bool CanEdit(Player const& p, Position pos) { return p.Serial && pos.X < 500; }
    struct View { uint64 Serial; };
    View ViewForPlacement(uint64, uint32 m, uint64 phase, uint32 layers, Position) {
        return { uint64(!m && phase == 12 && layers == 3) };
    }
    namespace Models {
        constexpr uint32 Entry = FileBase + 1013304;
        bool Offers = true, Known = true;
        bool IsModel(uint32 entry) { return Known && entry == Entry; }
        bool Enabled() { return Offers; }
    }
    namespace Plot {
        bool Available = true;
        // A catalog collision must not make an unknown reserved model valid.
        bool InCatalog(uint32 entry) { return Available && (entry == 70 || entry == Models::Entry + 1); }
    }
    namespace Store {
        std::map<uint64, Record> Scene;
        Record const* Lookup(uint64 id) { return Scene.contains(id) ? &Scene.at(id) : nullptr; }
        bool AutoDetach = false, DissolveRoot = false;
        bool AutoDetachEnabled() { return AutoDetach; }
        bool DissolveRootEnabled() { return DissolveRoot; }
        std::vector<uint64> Links;
        std::vector<uint64> Children(uint64 id) {
            std::vector<uint64> result = Links;
            for (auto const& [child, row] : Scene)
                if (row.ParentId == id)
                    result.push_back(child);
            return result;
        }
        uint64 Reserve(uint64) { static uint64 id = 100; return ++id; }
        bool CanWrite = true;
        bool Writable() { return CanWrite; }
    }
}
namespace RpsCollection {
    bool CollectionOn = true;
    bool Enabled() { return CollectionOn; }
    bool IsWorldThread() { return true; }
    bool ConversionOn = true, ConversionRight = true;
    bool ConversionEnabled() { return ConversionOn; }
    bool CanConvert(Player const& player) {
        return ConversionRight && (player.Mode == WorldMode::Personal ||
            (player.Mode == WorldMode::Service && ConversionOn && RpsWorldDecor::Models::Enabled()));
    }
    WorldMode ResolveWorldMode(Player const& player) { return player.Mode; }
    namespace Trade {
        bool Ready = true;
        bool CanStart(Player const&) { return Ready; }
    }
    namespace World {
        std::vector<Item> Source;
        Item Written;
        bool PairAvailable = true, SafeProjection = true;
        bool LoadPairs() { return true; }
        bool CanProject(uint32 decor, uint32 go, uint32 version) {
            return SafeProjection && decor == 70 && go == 40 && version == 3;
        }
        Pair FindPair(uint32 decor, uint32 go, uint32 version) {
            if (!PairAvailable || !SafeProjection || (!decor && !go) || (decor && decor != 70) || (go && go != 40)
                || (version && !CanProject(decor,go,version)))
                return {};
            return {3,40,70,800,800,800,true,true,true,true,true};
        }
        uint32 StaffGo = 9000012;
        uint32 StaffFile = 1013304;
        Pair FindStaffPair(uint32 decor, uint32 go, uint32 version) {
            uint32 const pin = 0x80000000u | StaffFile;
            if (!StaffGo || !StaffFile || (go && go != StaffGo) || (version && version != pin)
                || (decor != 70 && decor != RpsWorldDecor::Models::FileBase + StaffFile))
                return {};
            return {pin,StaffGo,decor,StaffFile,StaffFile,StaffFile,true,true,true,true,true};
        }
        bool LoadWorldItems(std::vector<Item>& result) { result = Source; return true; }
        void AppendCollectionWrite(CharacterDatabaseTransaction const&, Row const& row, Item const& next,
                                   uint64 old, uint64 nonce, bool root, Item const* previous, uint32 pairFile,
                                   bool spawnGroup) {
            assert(row.Entry == next.Decor && row.Dyes == next.Colors && old + 1 == next.Revision && nonce);
            auto const* oldRow = RpsWorldDecor::Store::Lookup(row.Id);
            bool const detached = oldRow && oldRow->ParentId && !row.ParentId && previous && next.Placed
                && previous->Key == next.Key && next.Kind == Form::Decor && next.Status == State::Placed;
            assert((spawnGroup ? root == !row.ParentId : (root || row.ParentId || detached))
                && row.GameObjectEntry == (next.Kind == Form::GameObject ? next.Go : 0));
            assert(row.GameObjectPairVersion == (next.Kind == Form::GameObject ? next.PairVersion : 0));
            if (next.Source == Origin::Staff && (next.Go || (previous && previous->Go))) {
                assert(previous && previous->Revision == old && pairFile == StaffFile && row.Service);
                assert(!next.Account && next.Colors == previous->Colors);
                assert(!RpsWorldDecor::Models::IsReserved(row.Entry) || next.Colors == decltype(next.Colors){});
                assert(next.Go ? next.PairVersion == (0x80000000u | pairFile) : !next.PairVersion);
            } else if (row.Revision && next.PairVersion) {
                assert(previous && previous->Key == next.Key && previous->Revision == old);
                assert(previous->Placed && previous->Placed->Object == row.Id);
                if (previous->Kind != next.Kind)
                    assert(pairFile == 800 && next.PairVersion == 3 && previous->Colors == next.Colors);
            }
            Written = next;
        }
    }
}
#include "RoleplayCollectionWorld.cpp"
"""

TEST = r"""
namespace RpsWorldDecor {
    #include "selectable.inc"
}
using RpsWorldDecor::Selectable;

void accountAndStaff() {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;

    Item red;
    red.Key = (Id(1) << 55) + 1;
    red.Revision = 8; red.Author = 101; red.Account = 42; red.Decor = 70;
    red.Colors = {31,0,45};
    Item blue = red; blue.Key++; blue.Colors = {12,0,49};
    Item other = red; other.Key += 2; other.Account = 49;
    Source = {red, blue, other};
    std::vector<Row> rows(1);
    rows.front().Id = 99;
    assert(Load(rows) && rows.front().Unmanaged);

    Player a{{101},{42},1}, b{{102},{42},2}, c{{103},{49},3};
    ObjectAccessor::Current = &a;
    assert(Store::AccountStock(a).size() == 2 && Store::AccountStock(c).size() == 1);
    assert(!Store::Offer(c,70,red.Key) && !Store::Offer(a,71,red.Key) && !Store::Offer(a,70,0));
    Row r;
    r.Owner = a.Id.Id; r.Entry = 70; r.BnetAccountId = 42; r.GameAccountId = 21;
    r.Phase = 12; r.Layers = 3;
    r.Id = Store::Offer(a,70,red.Key);
    Row duplicate = r; duplicate.Id = Store::Offer(b,70,red.Key); duplicate.Owner = b.Id.Id;
    assert(ResolveOffer(r) && r.Dyes == red.Colors && !r.Service);
    Batch batch;
    ++a.Serial;
    assert(!Stage(nullptr,r,false,5,batch));
    Forget(r.Owner,r.Id);
    r.Id = Store::Offer(a,70,red.Key);
    r.X = 501; assert(!Stage(nullptr,r,false,5,batch));
    r.X = 0; r.Layers = 1; assert(!Stage(nullptr,r,false,5,batch));
    r.Layers = 3;
    assert(Stage(nullptr,r,false,5,batch) && Busy(42) && !Busy(49));
    assert(!ResolveOffer(duplicate) && Store::AccountStock(b).size() == 1);
    assert(Store::AccountStock(b)[0].Colors == blue.Colors);
    Finish(batch,false); batch.clear();
    assert(!Busy(42) && ResolveOffer(duplicate) && Store::AccountStock(b).size() == 2);
    assert(Stage(nullptr,r,false,6,batch));
    Finish(batch,true); batch.clear(); Forget(r.Owner,r.Id);
    ++r.Revision; Store::Scene[r.Id] = r;
    assert(Store::CanUsePlacement(a,r) && !Store::CanUsePlacement(b,r));
    assert(Selectable(a,r) && !Selectable(b,r));
    r.Dyes[2] = 9;
    assert(!Stage(nullptr,r,false,7,batch));
    Row moved = r; moved.Scale = 2;
    assert(!Stage(nullptr,moved,false,7,batch,BatchKind::Dye));
    assert(Stage(nullptr,r,false,7,batch,BatchKind::Dye));
    Finish(batch,true); batch.clear();
    ++r.Revision; Store::Scene[r.Id] = r;
    assert(Stage(nullptr,r,true,8,batch));
    Finish(batch,true); batch.clear();
    assert(!Store::CanUsePlacement(a,r) && !ResolveOffer(duplicate));
    assert(Store::AccountStock(b)[0].Id == red.Key && Store::AccountStock(b)[0].Colors == r.Dyes);
    a.Mode = WorldMode::Service;
    assert(Store::AccountStock(a).empty() && !Store::Offer(a,70,blue.Key));
    r.Id = Store::Offer(a,70,0); r.Revision = 0;
    assert(ResolveOffer(r) && r.Service && r.Dyes == RpsWorldDecor::Dyes::Slots{});
    a.Mode = WorldMode::Personal; assert(!Stage(nullptr,r,false,9,batch));
    a.Mode = WorldMode::Service; assert(Stage(nullptr,r,false,10,batch));
    Finish(batch,true); batch.clear();
    ++r.Revision; Store::Scene[r.Id] = r;
    assert(Store::CanUsePlacement(a,r));
    // Staff access without general inspection applies only to the placing character.
    b.Mode = WorldMode::Service;
    assert(Selectable(a,r) && !Selectable(b,r));
    a.FilteredEntry = r.Entry;
    assert(!Selectable(a,r));
    a.FilteredEntry = 0;
    a.Mode = WorldMode::Denied;
    assert(!Selectable(a,r));
    a.Mode = WorldMode::Personal;
    assert(!Store::CanUsePlacement(a,r) && !Selectable(a,r));
    b.Mode = WorldMode::Denied;
    b.InspectAll = true;
    assert(Selectable(b,r) && !Store::CanUsePlacement(b,r));
    b.Mode = WorldMode::Personal;
    assert(Selectable(b,r) && !Store::CanUsePlacement(b,r));
    b.FilteredEntry = r.Entry;
    assert(!Selectable(b,r));
    b.FilteredEntry = 0;
    b.InspectAll = false;
    CollectionOn = false;
    a.Mode = WorldMode::Legacy;
    assert(Store::CanUsePlacement(a,r) && !Selectable(a,r));
    Row legacy = r; legacy.Service = false;
    assert(Selectable(a,legacy) && !Selectable(b,legacy));
    CollectionOn = true;
    a.Mode = WorldMode::Service; assert(Stage(nullptr,r,true,11,batch));
    Finish(batch,true);
    assert(!Store::CanUsePlacement(a,r) && !Selectable(a,r) && Store::AccountStock(b).size() == 2);
}

void serviceModels() {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;
    namespace Models = RpsWorldDecor::Models;
    Player gm{{101},{42},1,WorldMode::Service}, sibling{{102},{42},2,WorldMode::Service};
    ObjectAccessor::Current = &gm;
    std::vector<Row> rows;
    assert(Load(rows));
    Row r;
    r.Owner = gm.Id.Id; r.Entry = Models::Entry; r.BnetAccountId = 42; r.GameAccountId = 21;
    r.Phase = 12; r.Layers = 3;
    assert(!Store::Offer(gm, r.Entry + 1, 0));
    Models::Offers = false;
    assert(!Store::Offer(gm, r.Entry, 0));
    Models::Offers = true;
    gm.Mode = WorldMode::Personal;
    assert(!Store::Offer(gm, r.Entry, 0) && !Store::Offer(gm, r.Entry, 7));
    gm.Mode = WorldMode::Service;
    r.Id = Store::Offer(gm, r.Entry, 0);
    assert(r.Id && ResolveOffer(r) && r.Service);
    Batch batch;
    Row bad = r; bad.Owner = sibling.Id.Id;
    ObjectAccessor::Current = &sibling;
    assert(!ResolveOffer(bad) && !Stage(nullptr,bad,false,1,batch));
    ObjectAccessor::Current = &gm;
    ++gm.Serial;
    assert(!Stage(nullptr,r,false,2,batch));
    Forget(r.Owner,r.Id);
    r.Id = Store::Offer(gm, r.Entry, 0);
    assert(ResolveOffer(r));
    Models::Offers = false;
    assert(!ResolveOffer(r) && !Stage(nullptr,r,false,3,batch));
    Models::Offers = true;
    bad = r; bad.Dyes[1] = 45;
    assert(!Stage(nullptr,bad,false,4,batch));
    assert(Stage(nullptr,r,false,5,batch));
    assert(Written.Source == Origin::Staff && !Written.Account && !Written.PairVersion && !Written.Go);
    Finish(batch,true); batch.clear(); Forget(r.Owner,r.Id);
    ++r.Revision; Store::Scene[r.Id] = r;

    // Disabling new offers keeps the confirmed object editable by its staff owner.
    Models::Offers = false;
    Source = {Written};
    rows = {r}; rows.front().Service = false;
    assert(Load(rows) && rows.front().Service);
    assert(Store::CanUsePlacement(gm,r) && !Store::CanUsePlacement(sibling,r));
    assert(Selectable(gm,r) && !Selectable(sibling,r));
    assert(!PrepareConversion(r,true) && !Store::Offer(gm,r.Entry,0));
    CollectionOn = false;
    assert(!Store::CanUsePlacement(gm,r));
    CollectionOn = true;
    gm.Mode = WorldMode::Personal;
    assert(!Store::CanUsePlacement(gm,r) && Store::AccountStock(gm).empty());
    gm.Mode = WorldMode::Service;
    r.X = 3;
    assert(Stage(nullptr,r,false,6,batch));
    Finish(batch,true); batch.clear(); ++r.Revision; Store::Scene[r.Id] = r;
    assert(Stage(nullptr,r,true,7,batch) && Written.Status == State::Retired && !Written.Placed);
    Finish(batch,true);
    assert(!Inventory().AtObject(r.Id));
    // Startup excludes removed scene rows and their retired copies.
    Source.clear();
    assert(!Load(rows)); // an active world model without its copy is invalid
    rows.clear();
    assert(Load(rows));
    for (auto source : { Origin::Personal, Origin::Legacy }) {
        Item stock;
        stock.Key = 123; stock.Author = 101; stock.Account = 42; stock.Revision = 1;
        stock.Source = source; stock.Decor = Models::Entry;
        Source = {stock};
        assert(!Load(rows));
    }
}

void staffConversion(uint32 entry) {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;
    namespace Models = RpsWorldDecor::Models;
    Player gm{{101},{42},1,WorldMode::Service}, other{{102},{42},2,WorldMode::Service};
    ObjectAccessor::Current = &gm;
    std::vector<Row> rows;
    assert(Load(rows));
    Row decor;
    decor.Owner = 101; decor.Entry = entry; decor.BnetAccountId = 42; decor.GameAccountId = 21;
    decor.Phase = 12; decor.Layers = 3; decor.X = 7; decor.Scale = 1.5f;
    decor.Id = Store::Offer(gm, entry, 0);
    Batch batch;
    assert(decor.Id && ResolveOffer(decor) && Stage(nullptr,decor,false,40,batch));
    auto publish = [&](Row& row) {
        Finish(batch,true); batch.clear(); ++row.Revision; Store::Scene[row.Id] = row;
    };
    publish(decor); Forget(decor.Owner,decor.Id);
    auto const key = Written.Key;
    auto const version = 0x80000000u | StaffFile;
    assert(key == (Id(1) << 63) + decor.Id && InspectPair(decor).Status == PairStatus::Ready);
    // An ordinary move cannot smuggle a free recolour. A failed dye write
    // preserves the same staff copy and cannot credit a personal account.
    Row painted = decor;
    painted.Dyes = {31,0,45};
    assert(!Stage(nullptr,painted,false,41,batch));
    auto dye = [&] { return Stage(nullptr,painted,false,41,batch,BatchKind::Dye); };
    if (Models::IsReserved(entry))
        assert(!dye());
    else {
        gm.Mode = WorldMode::Personal; assert(!dye()); gm.Mode = WorldMode::Service;
        ObjectAccessor::Current = &other; assert(!dye()); ObjectAccessor::Current = &gm;
        assert(dye() && Written.Colors == painted.Dyes && Written.Key == key && !Written.Account);
        Finish(batch,false); batch.clear();
        assert(Inventory().Find(key)->Colors == decor.Dyes && Store::AccountStock(other).empty());
        assert(dye()); publish(painted); decor = painted;
        assert(Inventory().Find(key)->Colors == painted.Dyes);
    }
    Row go = decor;
    assert(PrepareConversion(go,true) && go.GameObjectEntry == StaffGo && go.GameObjectPairVersion == version);
    auto reject = [&](Row const& row) { assert(!Stage(nullptr,row,false,41,batch) && batch.empty()); };
    ObjectAccessor::Current = &other; reject(go);
    ObjectAccessor::Current = &gm;
    gm.Mode = WorldMode::Personal; reject(go); gm.Mode = WorldMode::Service;
    ConversionRight = false; reject(go); ConversionRight = true;
    ConversionOn = false; reject(go); ConversionOn = true;
    Models::Offers = false; reject(go); Models::Offers = true;
    Store::Links = {999}; reject(go); Store::Links.clear();
    Row bad = go; bad.ParentId = 888; reject(bad);
    bad = go; bad.Dyes[1] = 45; reject(bad);
    bad = go; ++bad.Scale; reject(bad);
    bad = go; ++bad.GameObjectPairVersion; reject(bad);
    bad = go; ++bad.GameObjectEntry; reject(bad);
    ++StaffGo; reject(go); --StaffGo;
    assert(Stage(nullptr,go,false,42,batch) && Written.Kind == Form::GameObject);
    assert(Written.Go == StaffGo && Written.PairVersion == version && Written.Key == key);
    assert(Written.Placed->Object == decor.Id && Written.Placed->Position.X == decor.X && Written.Placed->Scale == decor.Scale);
    Finish(batch,false); batch.clear();
    assert(Inventory().Find(key)->Kind == Form::Decor && Store::CanUsePlacement(gm,decor));
    assert(Stage(nullptr,go,false,43,batch)); publish(go);

    // The scene does not persist the GO columns. Both pins must survive
    // reload, even while the two switches block new conversions.
    Source = {Written}; rows = {decor}; rows[0].Revision = go.Revision; rows[0].Service = false;
    ++StaffGo; assert(!Load(rows)); --StaffGo;
    ++StaffFile; assert(!Load(rows)); --StaffFile;
    if (Models::IsReserved(entry)) {
        Models::Known = false; assert(!Load(rows)); Models::Known = true;
        ++Source[0].Author; assert(!Load(rows)); --Source[0].Author;
    }
    assert(!rows[0].GameObjectEntry && !rows[0].Service);
    Models::Offers = ConversionOn = false;
    assert(Load(rows) && rows[0].Service && rows[0].GameObjectEntry == StaffGo && rows[0].GameObjectPairVersion == version);
    go = rows[0]; Store::Scene[go.Id] = go;
    assert(Store::CanUsePlacement(gm,go) && !Store::CanUsePlacement(other,go));
    assert(!PrepareConversion(go,false));
    ++go.X;
    ++StaffGo; reject(go); --StaffGo;
    assert(Stage(nullptr,go,false,44,batch) && Written.Placed->Position.X == go.X);
    publish(go);
    Models::Offers = ConversionOn = true;
    decor = go;
    assert(PrepareConversion(decor,false) && !decor.GameObjectEntry && !decor.GameObjectPairVersion);
    assert(!Stage(nullptr,decor,true,45,batch));
    ConversionOn = false; reject(decor); ConversionOn = true;
    Models::Offers = false; reject(decor); Models::Offers = true;
    ++StaffGo; reject(decor); --StaffGo;
    assert(Stage(nullptr,decor,false,46,batch));
    assert(Written.Kind == Form::Decor && Written.Key == key && !Written.Go && !Written.PairVersion);
    assert(Written.Decor == entry && Written.Placed->Position.X == go.X && Written.Source == Origin::Staff);
    publish(decor);
    assert(Stage(nullptr,decor,true,47,batch) && Written.Status == State::Retired);
    Finish(batch,true);
    assert(!Inventory().AtObject(decor.Id) && Store::AccountStock(gm).empty());
}

void permanentSpawn(bool staff, bool stopExports = false) {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;

    Player owner{{101},{42},1,staff ? WorldMode::Service : WorldMode::Personal};
    ObjectAccessor::Current = &owner;
    Row decor;
    decor.Id = 18938; decor.Owner = 101; decor.Entry = 70; decor.Revision = 4;
    decor.BnetAccountId = 42; decor.GameAccountId = 21; decor.Phase = 12; decor.Layers = 3;
    decor.X = 2; decor.Y = 3; decor.Z = 4; decor.Service = staff;
    decor.Dyes = {31,0,45};
    Item copy;
    copy.Key = staff ? (Id(1) << 63) + decor.Id : 900;
    copy.Source = staff ? Origin::Staff : Origin::Personal;
    copy.Revision = staff ? decor.Revision : 8;
    copy.Author = decor.Owner; copy.Account = staff ? 0 : decor.BnetAccountId;
    copy.Decor = decor.Entry; copy.Colors = decor.Dyes; copy.Status = State::Placed;
    copy.Placed = Placement{{Area::World,0,0,0,12,3,0},decor.Id,decor.Owner,{2,3,4}};
    Source = {copy};
    std::vector<Row> rows{decor};
    assert(Load(rows));
    Store::Scene[decor.Id] = decor;
    Batch batch;
    auto publish = [&](Row& row) {
        Finish(batch,true); batch.clear(); ++row.Revision; Store::Scene[row.Id] = row;
    };
    auto reject = [&](Row const& row, bool remove = false) {
        assert(!Stage(nullptr,row,remove,47,batch) && batch.empty());
    };
    Row go = decor;
    assert(PrepareConversion(go,true));
    go.SpawnGuid = 50004903;
    auto bad = go; ++bad.X; reject(bad);
    assert(Stage(nullptr,go,false,43,batch)); publish(go);
    assert(Written.Key == copy.Key && Written.Placed->Object == decor.Id && Written.Kind == Form::GameObject);

    // On startup the ledger is reconciled before the registry annotates the scene record.
    ConversionOn = !stopExports;
    Source = {Written}; rows = {decor}; rows[0].Revision = go.Revision;
    assert(Load(rows)); go = rows.front(); go.SpawnGuid = 50004903; Store::Scene[go.Id] = go;
    reject(go); reject(go,true);
    bad = go; bad.SpawnGuid = 0; ++bad.X; reject(bad);
    decor = go;
    assert(PrepareConversion(decor,false));
    reject(decor); // Caller must explicitly release the real GUID.
    decor.SpawnGuid = 0;
    decor.X = -98; decor.Y = 17; decor.Z = 6;
    decor.RotX = 0.5f; decor.RotY = -0.5f; decor.RotZ = 0.5f; decor.RotW = 0.5f; decor.Scale = 2;
    reject(decor,true);
    bad = decor; bad.ParentId = 100; reject(bad);
    bad = decor; ++bad.Dyes[1]; reject(bad);
    bad = decor; ++bad.Phase; reject(bad);
    bad = decor; ++bad.Revision; reject(bad);
    bad = decor; bad.Scale = 3.01f; reject(bad);
    bad = decor; bad.RotX = 9; reject(bad);
    ConversionRight = false; reject(decor); ConversionRight = true;
    Store::Links = {999}; reject(decor); Store::Links.clear();
    if (staff) {
        ConversionOn = false; reject(decor); ConversionOn = true;
    }
    assert(Stage(nullptr,decor,false,48,batch));
    Finish(batch,false); batch.clear();
    assert(Inventory().AtObject(go.Id)->Kind == Form::GameObject);
    assert(Inventory().AtObject(go.Id)->Placed->Position.X == go.X);
    assert(Stage(nullptr,decor,false,49,batch)); publish(decor);
    assert(Written.Key == copy.Key && Written.Colors == copy.Colors && Written.Kind == Form::Decor);
    assert(Written.Placed->Object == decor.Id && Written.Placed->Placer == decor.Owner);
    assert((Written.Placed->Position == Point{-98,17,6}));
    assert((Written.Placed->Rotation == std::array{0.5f,-0.5f,0.5f,0.5f}) && Written.Placed->Scale == 2);
    assert(staff ? (!Written.Go && !Written.PairVersion) : (Written.Go == 40 && Written.PairVersion == 3));
    assert(Store::AccountStock(owner).empty());
    reject(go);
    Source = {Written}; rows = {decor}; assert(Load(rows));
}

void convertAndReturn() {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;

    Player owner{{101},{42},1};
    ObjectAccessor::Current = &owner;
    Item copy;
    copy.Key = 900; copy.Revision = 8; copy.Author = 101; copy.Account = 42; copy.Decor = 70;
    copy.Colors = {31,0,45};
    copy.Status = State::Placed;
    copy.Placed = Placement{{Area::World,0,0,0,12,3,0},123,101,{2,3,4}};
    Source = {copy};
    Row decor;
    decor.Id = 123; decor.Owner = 101; decor.Entry = 70; decor.Revision = 2;
    decor.BnetAccountId = 42; decor.GameAccountId = 21; decor.Phase = 12; decor.Layers = 3;
    decor.X = 2; decor.Y = 3; decor.Z = 4; decor.Dyes = copy.Colors;
    std::vector<Row> rows{decor};
    Source.front().Source = Origin::Legacy;
    assert(Load(rows) && InspectPair(rows.front()).Status == PairStatus::Legacy);
    assert(!PrepareConversion(rows.front(), true));
    Source = {copy};
    assert(Load(rows));
    assert(InspectPair(rows.front()).Status == PairStatus::Ready);
    RpsWorldDecor::Plot::Available = false;
    Store::Scene = {{decor.Id,decor}};
    Batch unavailable;
    assert(!Stage(nullptr,decor,true,19,unavailable) && unavailable.empty());
    RpsWorldDecor::Plot::Available = true;
    Batch batch;
    Row go = decor;
    assert(PrepareConversion(go,true) && go.GameObjectEntry == 40 && go.GameObjectPairVersion == 3);
    ConversionRight = false; assert(!Stage(nullptr,go,false,20,batch));
    ConversionRight = true; ConversionOn = false; assert(!Stage(nullptr,go,false,21,batch));
    assert(!PrepareConversion(decor,true) && !decor.GameObjectEntry && !decor.GameObjectPairVersion);
    ConversionOn = true; PairAvailable = false; assert(!Stage(nullptr,go,false,22,batch));
    assert(InspectPair(decor).Status == PairStatus::NoPair);
    PairAvailable = true;
    Row altered = go; ++altered.GameObjectPairVersion;
    assert(!Stage(nullptr,altered,false,23,batch));
    altered = go; ++altered.X;
    assert(!Stage(nullptr,altered,false,23,batch));
    altered = go; ++altered.Dyes[0];
    assert(!Stage(nullptr,altered,false,23,batch) && batch.empty());

    // A failed conversion releases the reservation without changing the saved copy.
    assert(Stage(nullptr,go,false,24,batch) && Busy(42));
    assert(Written.Kind == Form::GameObject && Written.Go == 40 && Written.Colors == copy.Colors);
    assert(Written.Placed->Object == decor.Id && Written.Placed->Position == copy.Placed->Position);
    Finish(batch,false); batch.clear();
    assert(!Busy(42) && Store::CanUsePlacement(owner,decor) && Store::AccountStock(owner).empty());
    assert(Stage(nullptr,go,false,25,batch) && Written.Revision == copy.Revision + 1);
    Finish(batch,true); batch.clear();

    // The world row alone has no GO entry. Rebuild the projection only from a valid pinned pair.
    Source = {Written};
    ++rows.front().Revision;
    SafeProjection = false; assert(!Load(rows));
    SafeProjection = true;
    Item other = copy; ++other.Key; ++other.Placed->Object;
    Source.push_back(other);
    assert(!Load(rows) && !rows.front().GameObjectEntry && !rows.front().GameObjectPairVersion);
    Source.pop_back();
    // Disabling new conversions does not hide a safe, already placed GO.
    SafeProjection = true; PairAvailable = false;
    assert(Load(rows) && rows.front().GameObjectEntry == 40 && rows.front().GameObjectPairVersion == 3);
    go = rows.front(); Store::Scene[go.Id] = go;
    decor = go;
    assert(!PrepareConversion(decor,false) && decor.GameObjectEntry == 40);
    PairAvailable = true;
    altered = go; ++altered.Dyes[2];
    assert(!Stage(nullptr,altered,false,26,batch));
    ConversionOn = false; ConversionRight = false;
    assert(PrepareConversion(decor,false) && !decor.GameObjectEntry && !decor.GameObjectPairVersion);
    assert(!Stage(nullptr,decor,false,26,batch));
    ConversionRight = true;
    assert(Stage(nullptr,decor,false,27,batch) && Written.Kind == Form::Decor && Written.Placed);
    Finish(batch,true); batch.clear();
    ++decor.Revision; Store::Scene[decor.Id] = decor;
    go = decor; ConversionOn = true;
    assert(PrepareConversion(go,true) && go.GameObjectEntry == 40 && go.GameObjectPairVersion == 3);
    assert(Stage(nullptr,go,false,28,batch) && Written.Kind == Form::GameObject);
    Finish(batch,true); batch.clear();
    ++go.Revision; Store::Scene[go.Id] = go;

    // Direct return still requires the pair, even when explicit conversion is disabled.
    ConversionOn = false; ConversionRight = false;
    decor = go; decor.GameObjectEntry = 0; decor.GameObjectPairVersion = 0;
    Store::AutoDetach = Store::DissolveRoot = true;
    Store::Links = {999};
    assert(!Stage(nullptr,decor,true,29,batch,BatchKind::Detach)); // Linked GO cannot masquerade as decor.
    assert(!Stage(nullptr,decor,true,29,batch) && batch.empty());
    Store::Links.clear();
    Store::AutoDetach = Store::DissolveRoot = false;
    PairAvailable = false; assert(!Stage(nullptr,decor,true,29,batch));
    PairAvailable = true; assert(Stage(nullptr,decor,true,30,batch));
    assert(Written.Kind == Form::Decor && Written.Status == State::Stored && !Written.Placed);
    Finish(batch,false); batch.clear();
    assert(Store::CanUsePlacement(owner,go) && Store::AccountStock(owner).empty());
    assert(Stage(nullptr,decor,true,31,batch));
    Finish(batch,true); batch.clear();
    auto stock = Store::AccountStock(owner);
    assert(stock.size() == 1 && stock[0].Id == copy.Key && stock[0].Colors == copy.Colors);
    RpsWorldDecor::Plot::Available = false;
    assert(Store::AccountStock(owner).size() == 1 && !Store::Offer(owner,70,copy.Key));
    RpsWorldDecor::Plot::Available = true;
    assert(!Stage(nullptr,decor,true,32,batch) && !Store::CanUsePlacement(owner,go));

    // The pinned pair survives, but placing the returned copy always starts as decor.
    Store::Scene.erase(go.Id);
    decor.Id = Store::Offer(owner,70,copy.Key); decor.Revision = 0; decor.Dyes = {};
    assert(ResolveOffer(decor) && decor.Dyes == copy.Colors);
    assert(Stage(nullptr,decor,false,33,batch) && Written.Kind == Form::Decor);
    assert(Written.Go == 40 && Written.PairVersion == 3 && Written.Placed->Object == decor.Id);
    Finish(batch,true);
    assert(Store::AccountStock(owner).empty());
}

void decorTree(bool staff) {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;
    Player owner{{101},{42},1,staff ? WorldMode::Service : WorldMode::Personal};
    ObjectAccessor::Current = &owner;
    if (!staff) {
        for (uint32 i = 0; i < 3; ++i) {
            Item item;
            item.Key = 101+i; item.Revision = 8; item.Account = 42; item.Author = 101;
            item.Decor = 70; item.Colors = {31,0,45+i};
            Source.push_back(item);
        }
    }
    std::vector<Row> tree;
    assert(Load(tree));
    auto offer = [&](uint32 i) {
        Row row;
        row.Owner = 101; row.Entry = 70; row.Phase = 12; row.Layers = 3;
        row.BnetAccountId = 42; row.GameAccountId = 21;
        RpsWorldDecor::Dyes::Slots const colors{31,0,45+i};
        if (!staff) assert(!Store::Offer(owner,row.Entry,101+i,colors));
        row.Id = staff ? Store::Offer(owner,row.Entry,0,colors) : Store::Offer(owner,row.Entry,101+i);
        assert(row.Id && ResolveOffer(row) && row.Service == staff);
        assert(row.Dyes == colors);
        return row;
    };
    Row existingPreview = offer(0);
    for (uint32 i = 0; i < 3; ++i) {
        auto row = offer(i);
        if (i) row.ParentId = tree.back().Id;
        assert(row.Id != row.ParentId && row.Id != existingPreview.Id);
        tree.push_back(row);
    }
    Batch batch;
    auto stage = [&](Row const& row, bool remove=false) {
        return Stage(nullptr,row,remove,47,batch,BatchKind::DecorGroup);
    };
    ConversionOn = ConversionRight = false; // no permanent GO rights required
    if (staff) assert(!Stage(nullptr,tree.front(),false,47,batch));
    assert(!stage(tree.back()) && stage(tree.front()));
    assert(!stage(tree.back()));
    if (!staff) {
        existingPreview.ParentId=tree.front().Id;
        assert(!stage(existingPreview)); // same physical copy, different preview
        assert(!ResolveOffer(existingPreview));
    }
    assert(stage(tree[1]));
    Row recolored = tree[2]; ++recolored.Dyes[2];
    assert(!stage(recolored));
    Finish(batch,false); batch.clear();
    assert(ResolveOffer(existingPreview) && Store::AccountStock(owner).size()==Source.size());
    for (auto const& row : tree) assert(stage(row));
    assert(Store::AccountStock(owner).empty());
    Finish(batch,true); batch.clear();
    for (auto& row : tree) {
        ++row.Revision;
        Store::Scene[row.Id] = row;
        assert(Inventory().AtObject(row.Id)->Colors == row.Dyes);
        Forget(row.Owner,row.Id);
    }
    assert(!Stage(nullptr,tree.front(),true,48,batch)); // no partial return
    assert(!stage(tree.back(),true));
    assert(stage(tree.front(),true) && stage(tree[1],true));
    Finish(batch,false); batch.clear();
    assert(Store::AccountStock(owner).empty());
    for (auto const& row : tree) {
        assert(Inventory().AtObject(row.Id) && stage(row,true));
        assert(Written.Status==(staff?State::Retired:State::Stored) && Written.Colors==row.Dyes);
    }
    Finish(batch,true); batch.clear();
    assert(!stage(tree.front(),true));
    auto stock=Store::AccountStock(owner);
    assert(stock.size()==Source.size());
    for (size_t i=0; i<stock.size(); ++i)
        assert(stock[i].Id==Source[i].Key && stock[i].Colors==Source[i].Colors);
    if (!staff) assert(!ResolveOffer(existingPreview)); // stale preview after return
}

void detachDecor(bool staff, bool root) {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;
    Player owner{{101},{42},1,staff ? WorldMode::Service : WorldMode::Personal};
    ObjectAccessor::Current = &owner;
    // A -> B -> C -> D and an independent E. Removing A dissolves every
    // link. Removing B leaves C -> D intact, even with root dissolution on.
    std::vector<Row> tree(5);
    for (uint32 i = 0; i < tree.size(); ++i) {
        Row& row = tree[i];
        row.Id = 200 + i; row.Owner = 101; row.Entry = 70; row.Revision = 3;
        row.BnetAccountId = 42; row.GameAccountId = 21; row.Phase = 12; row.Layers = 3;
        if (i && i < 4) row.ParentId = tree[i-1].Id;
        row.X = float(i); row.Y = 3; row.Z = 4; row.Scale = 1.5f;
        row.RotX = row.RotY = row.RotZ = row.RotW = 0.5f;
        if (!staff) row.Dyes = {31,0,45+i};
        Item item;
        item.Key = staff ? (Id(1) << 63) + row.Id : 900+i;
        item.Source = staff ? Origin::Staff : Origin::Personal;
        item.Revision = staff ? row.Revision : 8; item.Author = 101; item.Account = staff ? 0 : 42;
        item.Decor = row.Entry; item.Colors = row.Dyes; item.Status = State::Placed;
        item.Placed = Placement{{Area::World,0,0,0,12,3,0},row.Id,row.Owner,{row.X,3,4},
                                {0.5f,0.5f,0.5f,0.5f},row.Scale};
        Source.push_back(item);
    }
    assert(Load(tree));
    for (auto const& row : tree) Store::Scene[row.Id] = row;
    size_t const target = root ? 0 : 1;
    size_t const last = root ? 3 : 2;
    for (auto& row : tree) row.ParentId = 0; // Proposed rows only. Scene still holds the old links.
    Row const& removed = tree[target];
    Row const& child = tree[target+1];
    Batch batch;
    auto stage = [&](Row const& row, bool remove) {
        return Stage(nullptr,row,remove,90,batch,BatchKind::Detach);
    };
    assert(!stage(removed,true) && !Stage(nullptr,removed,true,90,batch));
    Store::DissolveRoot = true;
    assert(!stage(removed,true));
    Store::DissolveRoot = false;
    Store::AutoDetach = true;
    assert(!Stage(nullptr,removed,true,90,batch)); // A plain Branch cannot bypass link validation.
    assert(stage(tree[3],true) && batch.size() == 1); // A leaf has no followers.
    Finish(batch,false); batch.clear();
    if (root) {
        assert(!stage(removed,true)); // AutoDetach alone does not dissolve the root.
        Store::DissolveRoot = true;
    } else {
        auto& support = Store::Scene.at(tree[0].Id);
        ++support.Owner; assert(!stage(removed,true)); --support.Owner;
    }
    assert(!stage(child,false) && !stage(removed,false));
    // Neither a forged batch nor a pending parent move grants detach rights.
    batch.push_back(Source[target].Key);
    assert(!stage(child,false));
    batch.clear();
    assert(Stage(nullptr,Store::Scene.at(removed.Id),false,89,batch));
    assert(!stage(child,false));
    Finish(batch,false); batch.clear();
    auto rejectAltered = [&](Row row, bool remove) {
        Row bad = row; ++bad.Revision; assert(!stage(bad,remove));
        bad = row; ++bad.GameAccountId; assert(!stage(bad,remove));
        bad = row; ++bad.BnetAccountId; assert(!stage(bad,remove));
        bad = row; ++bad.Owner; assert(!stage(bad,remove));
        bad = row; bad.Service = !staff; assert(!stage(bad,remove));
        bad = row; ++bad.X; assert(!stage(bad,remove));
        bad = row; bad.RotX = -bad.RotX; assert(!stage(bad,remove));
        bad = row; ++bad.Scale; assert(!stage(bad,remove));
        bad = row; ++bad.Dyes[1]; assert(!stage(bad,remove));
        bad = row; bad.ParentId = tree.back().Id; assert(!stage(bad,remove));
        bad = row; bad.SpawnGuid = 456; assert(!stage(bad,remove));
        bad = row; assert(PrepareConversion(bad,true) && !stage(bad,remove));
    };
    rejectAltered(removed,true);
    assert(batch.empty() && stage(removed,true));
    assert(Written.Status == (staff ? State::Retired : State::Stored) && !Written.Placed);
    Batch competing;
    assert(!Stage(nullptr,removed,true,91,competing,BatchKind::Detach) && competing.empty());
    assert(!stage(child,true) && !stage(tree[target+2],false) && !stage(tree.back(),false));
    rejectAltered(child,false);
    assert(batch.size() == 1 && stage(child,false) && !stage(child,false));
    if (!root) {
        Store::DissolveRoot = true;
        assert(!stage(tree[3],false)); // Grandchildren stay on their direct support.
    } else {
        assert(stage(tree[2],false) && stage(tree[3],false));
    }
    assert(Store::AccountStock(owner).empty());
    Finish(batch,false); batch.clear();
    for (size_t i = 0; i < tree.size(); ++i) {
        auto item = Inventory().AtObject(tree[i].Id);
        assert(item && !Inventory().Pending(item->Key) && item->Revision == Source[i].Revision);
        assert(item->Key == Source[i].Key && item->Colors == tree[i].Dyes);
    }
    assert(Store::AccountStock(owner).empty());
    for (size_t i = target; i <= last; ++i)
        assert(stage(tree[i],i == target) && Written.Key == Source[i].Key);
    Finish(batch,true); batch.clear();
    assert(!Inventory().AtObject(removed.Id) && !stage(removed,true));
    auto stock = Store::AccountStock(owner);
    if (staff)
        assert(!Inventory().Find(Source[target].Key) && Inventory().Available(42).empty());
    else
        assert(stock.size() == 1 && stock.front().Id == Source[target].Key && stock.front().Colors == removed.Dyes);
    for (size_t i = 0; i < tree.size(); ++i) {
        if (i == target) continue;
        auto item = Inventory().AtObject(tree[i].Id);
        assert(item && item->Key == Source[i].Key && item->Colors == tree[i].Dyes);
        assert(item->Revision == Source[i].Revision + (i > target && i <= last));
        assert(item->Placed->Position == Source[i].Placed->Position && item->Placed->Scale == tree[i].Scale);
        assert(item->Placed->Rotation == Source[i].Placed->Rotation);
    }
}

void spawnTree(bool staff, bool stopExports = false) {
    using namespace RpsCollection;
    using namespace RpsCollection::World;
    namespace Store = RpsWorldDecor::Store;

    Player owner{{101},{42},1,staff ? WorldMode::Service : WorldMode::Personal};
    ObjectAccessor::Current = &owner;
    std::vector<Row> tree(129); // GobGroup root and 128 followers
    for (size_t i = 0; i < tree.size(); ++i) {
        auto& row = tree[i];
        row.Owner = 101; row.Entry = staff ? RpsWorldDecor::Models::Entry : 70;
        row.BnetAccountId = 42; row.GameAccountId = 21; row.Phase = 12; row.Layers = 3;
        row.X = float(i); row.Y = 3; row.Z = 4;
        row.Id = staff ? Store::Offer(owner,row.Entry,0) : 18938+i;
        row.ParentId = i ? tree[(i-1)/2].Id : 0;
        if (staff) {
            assert(row.Id && ResolveOffer(row) && row.Service);
        } else {
            row.Revision = 4; row.Dyes = {31,0,uint32(100+i)};
            Item item;
            item.Key = 900+i; item.Revision = 11; item.Author = 101; item.Account = 42;
            item.Decor = 70; item.Colors = row.Dyes; item.Status = State::Placed;
            item.Placed = Placement{{Area::World,0,0,0,12,3,0},row.Id,row.Owner,{row.X,3,4}};
            Source.push_back(item);
        }
    }
    Batch batch;
    auto publish = [&] {
        assert(batch.size() == tree.size());
        Finish(batch,true); batch.clear();
        for (auto& row : tree) {
            ++row.Revision;
            Store::Scene[row.Id] = row;
        }
    };
    if (staff) {
        std::vector<Row> empty;
        assert(Load(empty));
        assert(!Stage(nullptr,tree.back(),false,80,batch,BatchKind::SpawnGroup)); // child before parent
        for (auto& row : tree)
            assert(Stage(nullptr,row,false,80,batch,BatchKind::SpawnGroup) && !Inventory().AtObject(row.Id));
        Finish(batch,false); batch.clear();
        for (auto& row : tree)
            assert(!Inventory().StagedObject(row.Id) && Stage(nullptr,row,false,81,batch,BatchKind::SpawnGroup));
        publish();
    } else {
        assert(Load(tree));
        for (auto& row : tree)
            Store::Scene[row.Id] = row;
    }
    for (auto& row : tree) {
        assert(PrepareConversion(row,true));
        row.SpawnGuid = row.Id + 50000000;
    }
    assert(!Stage(nullptr,tree.front(),false,82,batch)); // no partial conversion
    ConversionOn = false;
    assert(!Stage(nullptr,tree.front(),false,82,batch,BatchKind::SpawnGroup) && batch.empty());
    ConversionOn = true;
    for (size_t i = 0; i+1 < tree.size(); ++i)
        assert(Stage(nullptr,tree[i],false,83,batch,BatchKind::SpawnGroup));
    auto altered = tree.back(); altered.ParentId = tree.front().Id;
    assert(!Stage(nullptr,altered,false,83,batch,BatchKind::SpawnGroup));
    ConversionRight = false;
    assert(!Stage(nullptr,tree.back(),false,83,batch,BatchKind::SpawnGroup));
    ConversionRight = true;
    Finish(batch,false); batch.clear();
    for (auto& row : tree) {
        assert(Inventory().AtObject(row.Id)->Kind == Form::Decor);
        assert(Stage(nullptr,row,false,84,batch,BatchKind::SpawnGroup));
    }
    publish();
    Source.clear();
    for (auto& row : tree)
        Source.push_back(*Inventory().AtObject(row.Id));
    auto snapshot = tree;
    for (auto& row : snapshot) {
        row.SpawnGuid = 0; row.GameObjectEntry = row.GameObjectPairVersion = 0;
        row.Service = false; row.ParentId = 0;
    }
    ConversionOn = !stopExports;
    assert(Load(snapshot));
    for (auto& row : tree) {
        assert(PrepareConversion(row,false));
        row.SpawnGuid = 0;
        row.X += 17; row.Y -= 48; row.Z += 9;
        row.RotX = 0.5f; row.RotY = -0.5f; row.RotZ = 0.5f; row.RotW = 0.5f;
        row.Scale = 0.5f + row.X/100.f;
        assert(!Stage(nullptr,row,false,85,batch));
        if (!row.ParentId) {
            ConversionRight = false;
            assert(!Stage(nullptr,row,false,85,batch,BatchKind::SpawnGroup) && batch.empty());
            ConversionRight = true;
            if (staff) {
                ConversionOn = false;
                assert(!Stage(nullptr,row,false,85,batch,BatchKind::SpawnGroup) && batch.empty());
                ConversionOn = true;
            }
        }
        assert(Stage(nullptr,row,false,86,batch,BatchKind::SpawnGroup));
    }
    Finish(batch,false); batch.clear();
    for (auto& row : tree) {
        assert(Inventory().AtObject(row.Id)->Kind == Form::GameObject);
        assert(Stage(nullptr,row,false,87,batch,BatchKind::SpawnGroup));
    }
    publish();
    for (auto& row : tree) {
        auto item = Inventory().AtObject(row.Id);
        assert(item->Kind == Form::Decor && item->Colors == row.Dyes && item->Placed->Scale == row.Scale);
        assert((item->Placed->Rotation == std::array{0.5f,-0.5f,0.5f,0.5f}));
        assert((item->Placed->Position == Point{row.X,row.Y,row.Z}));
    }
    assert(Store::AccountStock(owner).empty());
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string scenario = argv[1];
    if (scenario == "account") accountAndStaff();
    else if (scenario == "convert") convertAndReturn();
    else if (scenario == "models") serviceModels();
    else if (scenario == "staff") staffConversion(70);
    else if (scenario == "staff-model") staffConversion(RpsWorldDecor::Models::Entry);
    else if (scenario == "spawn-personal") permanentSpawn(false);
    else if (scenario == "spawn-personal-no-exports") permanentSpawn(false,true);
    else if (scenario == "spawn-staff") permanentSpawn(true);
    else if (scenario == "tree-personal") spawnTree(false);
    else if (scenario == "tree-personal-no-exports") spawnTree(false,true);
    else if (scenario == "tree-staff") spawnTree(true);
    else if (scenario == "decor-personal") decorTree(false);
    else if (scenario == "decor-staff") decorTree(true);
    else if (scenario == "detach-personal-root") detachDecor(false,true);
    else if (scenario == "detach-personal-middle") detachDecor(false,false);
    else if (scenario == "detach-staff-root") detachDecor(true,true);
    else if (scenario == "detach-staff-middle") detachDecor(true,false);
    else return 1;
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class WorldSessionTest(unittest.TestCase):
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
        world = (RP / "RoleplayWorldDecor.cpp").read_text(encoding="utf-8")
        start = world.index("bool Selectable(")
        (tmp / "selectable.inc").write_text(world[start:world.index("void ResetPickList(", start)], encoding="utf-8")
        (tmp / "test.cpp").write_text(CONTEXT + TEST)
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I.", "-I", RP,
                        "test.cpp", RP / "RoleplayServerCollection.cpp", "-o", "test"], cwd=tmp, check=True)

    def test_account_race_repaint_return_and_staff(self):
        subprocess.run([self.tmp / "test", "account"], cwd=self.tmp, check=True)

    def test_conversion_reload_rollback_and_direct_return(self):
        subprocess.run([self.tmp / "test", "convert"], cwd=self.tmp, check=True)

    def test_service_model_offers_reload_and_retirement(self):
        subprocess.run([self.tmp / "test", "models"], cwd=self.tmp, check=True)

    def test_staff_projection_for_native_and_synthetic_models(self):
        for scenario in ("staff", "staff-model"):
            with self.subTest(scenario=scenario):
                subprocess.run([self.tmp / "test", scenario], cwd=self.tmp, check=True)

    def test_spawn_pose_import_with_reload_and_rollback(self):
        for scenario in ("spawn-personal", "spawn-personal-no-exports", "spawn-staff"):
            with self.subTest(scenario=scenario):
                subprocess.run([self.tmp / "test", scenario], cwd=self.tmp, check=True)

    def test_spawn_tree_reservations_export_reload_and_import(self):
        for scenario in ("tree-personal", "tree-personal-no-exports", "tree-staff"):
            with self.subTest(scenario=scenario):
                subprocess.run([self.tmp / "test", scenario], cwd=self.tmp, check=True)

    def test_decor_group_exact_colors_rollback_and_return(self):
        for scenario in ("decor-personal", "decor-staff"):
            with self.subTest(scenario=scenario):
                subprocess.run([self.tmp / "test", scenario], cwd=self.tmp, check=True)

    def test_detach_returns_only_target_and_preserves_survivors(self):
        for mode in ("personal", "staff"):
            for target in ("root", "middle"):
                with self.subTest(mode=mode, target=target):
                    subprocess.run([self.tmp / "test", f"detach-{mode}-{target}"], cwd=self.tmp, check=True)


if __name__ == "__main__":
    unittest.main()
