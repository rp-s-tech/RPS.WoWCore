"""Compile the production group coordinator with an asynchronous fake store and map."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


RP = Path(__file__).resolve().parents[1] / "src/server/game/RolePlay"

PRELUDE = r"""
#include "RoleplayCollectionSpawnGroup.h"
#include <algorithm>
#include <cassert>
#include <map>
#include <set>
#include <unordered_set>
using ObjectGuid = uint64;
using namespace RpsWorldDecor;
using Row = Store::Record;
using namespace RpsCollection::Spawn;
#define TC_LOG_ERROR(...) do {} while(0)
#define TC_LOG_INFO(...) do {} while(0)
namespace rbac {
    enum {RBAC_PERM_COMMAND_GOBJECT_GROUP_CREATE=1, RBAC_PERM_COMMAND_GOBJECT_GROUP_ADD=2,
          RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE=4};
}
struct Player {
    uint32 rights = 7;
    bool HasPermission(uint32 flag) const { return (flag & rights) == flag; }
    Player* GetSession() {return this;}
    Player const* GetSession() const {return this;}
    Player const* GetRBACData() const {return this;}
    uint32 GetAccountId() {return 1;}
    ObjectGuid GetGUID() {return 81;}
    bool PlayerLogout() {return false;}
    bool IsInWorld() {return true;}
    bool IsBeingTeleported() {return false;}
    uint32 GetMapId() {return 0;}
};
namespace ObjectAccessor { Player* FindConnectedPlayer(ObjectGuid){return nullptr;} }
struct ChatHandler {
    ChatHandler(Player*) {}
    template<class... Ts> void PSendSysMessage(Ts...) {}
    void SendSysMessage(char const*) {}
};
std::map<uint64,Row> rows;
std::map<uint64,uint64> bindings;
std::vector<uint64> group;
std::set<uint64> busy, offers;
bool reserved=false, accept=true, failedStage=false;
uint64 failingId=0;
Store::Callback verify;
std::vector<Row> staged;
std::string logbook;
namespace RpsWorldDecor {
    bool Active(Player&){return false;}
    void RefreshStorage(Player&){}
    namespace Models {
        bool IsReserved(uint32){return false;}
        void Send(Player&,std::vector<uint32> const&){}
    }
    namespace Render { void RefreshBatch(std::vector<uint64> const&){} }
    namespace Store {
        Record const* Lookup(uint64 id) {return rows.contains(id)?&rows.at(id):nullptr;}
        std::vector<uint64> Children(uint64 id) {
            std::vector<uint64> kids;
            for (auto const& [k,r]: rows) if (r.ParentId==id) kids.push_back(k);
            return kids;
        }
        void Release(uint64,uint64 id) {assert(offers.erase(id));}
        bool ExchangeSpawnGroup(std::vector<Record> next,Payment payment,Callback callback) {
            if (!accept) return false;
            Transaction tx;
            payment(&tx);
            assert(!verify && reserved);
            for (auto& row:next) { ++row.Revision; offers.erase(row.Id); }
            staged=std::move(next);verify=std::move(callback);return true;
        }
    }
}
void finish(bool applied) {
    assert(verify && reserved && busy.size()==staged.size());
    if (applied) for (auto const& r:staged) rows[r.Id]=r;
    auto done=std::move(verify);verify={};
    done(applied,staged.front());
    assert(!reserved && busy.empty() && offers.empty());
    staged.clear();
}
namespace RpsCollection {
    bool IsWorldThread(){return true;}
    namespace GoLock {
        bool Acquire(uint64 id){return busy.insert(id).second;}
        void Release(uint64 id){assert(busy.erase(id));}
    }
    namespace GroupMeta {
        std::string Name(Row const&) {return "Tree";}
        void Append(Transaction*,Row const&,float,std::string const&) {}
        void Publish(Row const&,float,std::string const&) {}
    }
    namespace Spawn {
        bool GroupsEnabled(){return true;}
        bool CheckAction(Player&,bool,std::string&){return true;}
        uint64 PlacementId(uint64 id){return bindings.contains(id)?bindings.at(id):0;}
        bool Bound(uint64 id){return PlacementId(id)!=0;}
        void ShowWmoMenu(Player&,uint64,Row const&){assert(false && "actor logged out");}
        void Bind(uint64 id,Row const& row){assert(id==row.SpawnGuid && bindings.emplace(id,row.Id).second);}
        void Unbind(uint64 id){assert(bindings.erase(id));}
        std::string WorldSchema(){return "world";}
        std::string RoleplaySchema(){return "rp";}
        bool PrepareExport(Player&,uint64 id,uint64 rev,bool all,GroupMember& out,std::string&) {
            assert(all);
            auto const& row=rows.at(id);
            if (id==failingId || row.Revision!=rev || row.SpawnGuid || !GoLock::Acquire(id+100)) return false;
            out.Row=row;out.Guid=out.Row.SpawnGuid=id+100;return true;
        }
        bool PrepareImport(Player&,uint64 id,uint64 key,uint64 rev,bool all,GroupMember& out,std::string&) {
            assert(all && reserved && busy.contains(id));
            if (id==failingId || (key && (PlacementId(id)!=key || rows.at(key).Revision!=rev))) return false;
            out.Guid=id;
            if (Bound(id)) out.Row=rows.at(PlacementId(id));
            else {out.Row.Id=id+1000;offers.insert(out.Row.Id);}
            out.Row.SpawnGuid=0;out.Row.X=float(id);
            return true;
        }
        void AppendExport(Transaction*,std::string,std::string,uint64,uint32,Row const& r,float) {
            assert(!r.ParentId);logbook+='e';
        }
        void AppendImport(Transaction*,std::string,std::string,uint64,uint32,Row const& r,float,float,bool) {
            assert(!r.ParentId);logbook+='i';
        }
        bool PublishGroup(std::vector<GroupMember> const& m) {
            assert(bindings.size()==m.size());logbook+='P';return true;
        }
        bool WithdrawGroup(std::vector<GroupMember> const&) {
            assert(group.empty());logbook+='W';return true;
        }
    }
}
"""

PLOT = r"""
#include "RoleplayCollectionSpawnGroup.h"
#include <algorithm>
#include <cassert>
#include <optional>
#include <sstream>
namespace Trinity {
    template<class... T> std::string StringFormat(std::string format, T... args) {
        std::ostringstream result;
        auto append = [&](auto value) {
            auto at = format.find("{}");
            result << format.substr(0,at) << value;
            format.erase(0,at+2);
        };
        (append(args),...);
        return result.str()+format;
    }
}
enum {SEC_GAMEMASTER = 2};
namespace rbac {
    enum {RBAC_PERM_COMMAND_GOBJECT_GROUP_CREATE=1, RBAC_PERM_COMMAND_GOBJECT_GROUP_ADD=2,
          RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE=4, RBAC_PERM_COMMAND_GOBJECT_ADD=8,
          RBAC_PERM_COMMAND_GOBJECT_DELETE=16};
}
struct Permissions {
    int rank=2, flags=31;
    int GetSecurityLevel() const { return rank; }
    bool HasPermission(int flag) const { return flags & flag; }
} rights;
struct WorldSession {
    int rank=2;
    Permissions* cached=&rights;
    Permissions const* GetRBACData() const {return cached;}
    int GetSecurity() const {return rank;}
    uint32 GetBattlenetAccountId() const {return 1;}
    uint32 GetAccountId() const {return 2;}
} client;
struct Player { WorldSession* GetSession() const {return &client;} } actor;
struct Config { bool GetBoolDefault(char const*,bool,bool) {return true;} } config, *sConfigMgr=&config;
enum class WorldMode {Personal, Service, Legacy};
bool library=false, convert=true, groups=true, permanent=true, exports=true;
WorldMode mode=WorldMode::Personal;
namespace RpsWorldDecor {
    bool EnabledForWorld() {return true;}
    namespace Store {
        bool Writable() {return true;}
        bool GroupingEnabled() {return true;}
        uint32 Limit() {return 10;}
        uint32 ServiceCount(uint32,uint32) {return 2;}
        uint32 Count(uint32,uint32,uint32) {return 2;}
    }
}
namespace RpsCollection {
    bool IsWorldThread(){return true;}
    bool ConversionEnabled(){return exports;}
    bool PermanentGoEnabled(){return permanent;}
    bool CanConvert(Player const&){return convert && (mode==WorldMode::Personal || (mode==WorldMode::Service && exports));}
    bool CanEditPermanentGo(Player const&){return library;}
    WorldMode ResolveWorldMode(Player const&){return mode;}
    namespace Blueprint {bool Enabled(){return true;}}
    namespace Spawn {
        bool Enabled(){return true;}
        bool GroupsEnabled(){return groups;}
        namespace Decor = RpsWorldDecor;
        namespace Store = Decor::Store;
        // RIGHTS
    }
}
namespace RpsWorldDecor {
    bool WorldCatalog=false;
    struct Session {
        uint64 Serial=9007199254740993ULL;
        uint32 Map=7;
        WorldMode Source=mode;
        std::optional<uint32> SentCount;
        bool SentBusy=false, SentGrouping=false;
        RpsCollection::Spawn::ConversionAccess SentGroupAccess;
        struct {std::vector<int> Previews;} Inventory;
        std::vector<int> Shelf;
    } state;
    std::vector<std::string> messages;
    bool AcceptsMode(Session const&){return false;}
    std::string ModeCapability(Session const&){return "";}
    void SendPlotMessage(Player&,std::string const& msg){messages.push_back(msg);}
    namespace Collection {bool Busy(uint32){return false;}}
    namespace Plot {uint32 ClientMap(uint32 map){return map;}}
    // COUNT
}
int main(){
    using namespace RpsWorldDecor;
    auto sync=[](bool force=false){messages.clear();SendCount(actor,&state,force);};
    auto expect=[](char const* bits){
        std::string shelf=mode==WorldMode::Service?"service":"personal";
        std::string id="9007199254740993";
        std::string access="X|"+id+"|"+shelf+"|"+bits;
        if(messages.size()==1) {assert(messages.front()==access);return;}
        assert(messages.size()>=5 && messages.at(1)=="5|"+id+"|"+shelf+"|0|0");
        assert(messages.at(2)==access && messages.back()=="7|"+id+"|1");
        assert(std::count(messages.begin(),messages.end(),access)==1);
    };
    client.rank=0;sync(true);expect("0|0");
    sync();assert(messages.empty());
    client.rank=2;sync();expect("1|1");assert(messages.size()==1);
    rights.rank=1;sync();expect("0|0");rights.rank=2;
    for (rights.flags=0;rights.flags<32;++rights.flags) {
        sync(true);
        bool add=(rights.flags & 11)==11, remove=(rights.flags & 20)==20;
        expect(add ? (remove?"1|1":"1|0") : (remove?"0|1":"0|0"));
    }
    rights.flags=31;
    exports=false;sync(true);expect("0|1");
    rights.flags=27;sync();expect("0|0"); // missing group delete
    rights.flags=15;sync(true);expect("0|0"); // missing GO delete
    rights.flags=31;sync();expect("0|1");
    convert=false;sync();expect("0|0");convert=true;
    exports=true;
    client.cached=nullptr;sync(true);expect("0|0");client.cached=&rights;
    groups=false;sync(true);expect("0|0");groups=true;
    permanent=false;sync(true);expect("0|0");permanent=true;
    mode=state.Source=WorldMode::Service;sync(true);expect("0|0");
    library=true;sync();expect("1|1");
    sync();assert(messages.empty());
    exports=false;sync();expect("0|0");
    mode=state.Source=WorldMode::Legacy;sync(true);
    assert(messages.size()==2 && messages[0][0]=='1' && messages[1][0]=='2');
}
"""

CASES = r"""
struct Adapter final : GroupAdapter {
    bool Members(uint64,std::vector<uint64>& ids) override {ids=group;return !ids.empty();}
    bool Reserve(std::vector<uint64> const& ids,bool,std::string&,std::string&) override {
        assert(!reserved && busy.size()==ids.size());reserved=true;return true;
    }
    void Release(std::vector<uint64> const& ids) override {assert(reserved && busy.size()==ids.size());reserved=false;}
    bool Stage(Transaction* const&,std::string const&,uint32,std::string const&,std::vector<uint64> const&,
               std::vector<GroupMember> const&,bool exporting) override {
        logbook+=exporting?'g':'d';return !failedStage;
    }
    bool Commit(uint32,std::string const&,std::vector<uint64> const& ids,bool exporting,std::string&) override {
        if (exporting) group=ids;
        else group.clear();
        logbook+='C';return true;
    }
};
int main(){
    using namespace RpsCollection::Spawn;
    Player p;
    std::string err;
    auto go=[&](uint64 selected=2,uint64 rev=5){return ExportGroup(p,selected,rev,err,std::make_unique<Adapter>());};
    auto decor=[&](uint64 selected=102,uint64 key=0,uint64 rev=0){
        return ImportGroup(p,selected,key,rev,err,std::make_unique<Adapter>());
    };
    for(uint64 id:{1,2,3,4}) {rows[id].Id=id;rows[id].Revision=5;}
    rows[2].ParentId=1;rows[3].ParentId=2;rows[4].ParentId=1;
    p.rights=1;
    assert(!go());
    p.rights=7;
    rows[1].ParentId=3;assert(!go());rows[1].ParentId=0;
    assert(!go(2,4) && busy.empty());
    failingId=3;assert(!go() && busy.empty() && group.empty());failingId=0;
    accept=false;assert(!go() && !reserved && busy.empty());accept=true;
    assert(go() && !go() && bindings.empty() && group.empty());
    finish(false);assert(bindings.empty() && group.empty() && rows[2].Revision==5);
    logbook.clear();
    assert(go());finish(true);
    assert(logbook=="eeeegPC" && group.size()==4 && bindings.size()==4 && group.front()==101);
    group={101,103,104,102};
    p.rights=3;assert(!decor());p.rights=7;
    assert(!decor(102,2,5) && busy.empty() && !reserved);
    group.pop_back();assert(!decor(101));group.push_back(102);
    busy.insert(104);assert(!decor() && busy==std::set<uint64>{104});busy.clear();
    bindings.erase(103);assert(!decor() && busy.empty());bindings[103]=3;
    logbook.clear();
    assert(decor(103,3,6) && bindings.size()==4);
    finish(true);
    assert(logbook=="diiiiCW" && group.empty() && bindings.empty());
    assert(rows.at(3).ParentId==2 && rows.at(2).ParentId==1 && rows.at(3).X==103 && rows.at(3).Revision==7);

    // Independent GO groups have no subtrees. Each member attaches to the root.
    group={40,42,41};
    failingId=41;
    assert(!decor(42) && offers.empty() && busy.empty() && !reserved);
    failingId=0;
    assert(decor(42));finish(false);
    assert(!rows.contains(1040) && !group.empty());
    assert(decor(41));finish(true);
    assert(rows.at(1040).ParentId==0 && rows.at(1041).ParentId==1040 && rows.at(1042).ParentId==1040);
    group={11,12,12};assert(!decor(11));
    group.clear();for(uint64 i=1;i<=130;++i)group.push_back(i);
    assert(!decor(12));
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ and ASan/UBSan")
class GroupCoordinator(unittest.TestCase):
    def test_plot_conversion_rights_refresh_without_count_or_throttle(self):
        def part(name, start, end):
            source = (RP / (name + ".cpp")).read_text(encoding="utf-8")
            begin = source.index(start)
            return source[begin:source.index(end, begin)]

        rights = part("RoleplayCollectionSpawn", "bool BridgeEnabled(", "bool Check(")
        rights += part("RoleplayCollectionSpawnGroup", "ConversionAccess GroupPermissions(", "bool ExportGroup(")
        rights += part("RoleplayCollectionSpawn", "ConversionAccess GetGroupAccess(", "bool CheckAction(")
        count = part("RoleplayWorldDecor", "void SendGroupAccess(", "bool SyncStockEnabled(")
        self.run_probe(PLOT.replace("// RIGHTS", rights).replace("// COUNT", count))

    def test_partial_failures_member_order_and_logout(self):
        src = (RP / "RoleplayCollectionSpawnGroup.cpp").read_text(encoding="utf-8")
        src = src[src.index("namespace RpsCollection::Spawn"):]
        self.run_probe(PRELUDE + src + CASES)

    def run_probe(self, source):
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            (folder / "DatabaseEnvFwd.h").write_text(
                "#pragma once\nstruct Transaction {void Append(char const*){}};\n"
                "using CharacterDatabaseTransaction = Transaction*;\n")
            (folder / "main.cpp").write_text(source, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-no-pie", f"-I{folder}", f"-I{RP}", f"-I{RP.parents[2] / 'common'}",
                            "main.cpp", "-o", "exchange"], check=True, cwd=folder)
            subprocess.run([folder / "exchange"], check=True, cwd=folder)
