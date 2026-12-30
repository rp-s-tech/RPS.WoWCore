"""Exercise the grouping, quota, staging and queue code with a fake commit boundary."""

from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import tempfile
import unittest


RP = Path(__file__).resolve().parents[1] / "src/server/game/RolePlay"
SOURCE = (RP / "RoleplayWorldDecorStore.cpp").read_text(encoding="utf-8")


def fragment(start, end):
    pos = SOURCE.index(start)
    return SOURCE[pos:SOURCE.index(end, pos)]


def sql(prefix):
    for literals in re.findall(r'(?:StringFormat|PAppend)\(\s*((?:"[^"\n]*"\s*)+)', SOURCE):
        query = "".join(re.findall(r'"([^"]*)"', literals))
        if query.startswith(prefix):
            return query
    raise AssertionError(prefix)


class GroupReceiptTest(unittest.TestCase):
    def setUp(self):
        self.db = sqlite3.connect(":memory:")
        self.addCleanup(self.db.close)
        self.db.executescript("""
            CREATE TABLE rps_world_decor(id INTEGER PRIMARY KEY, nonce, revision, ownerGuid, removed);
            INSERT INTO rps_world_decor VALUES(1,111,3,7,0),(2,111,5,7,0),(3,111,9,7,0);
            CREATE TABLE rps_world_decor_guard(id INTEGER PRIMARY KEY);
            CREATE TABLE rps_world_decor_link(childId INTEGER PRIMARY KEY, parentId);
            INSERT INTO rps_world_decor_link VALUES(2,1),(3,2);
        """)

    def test_receipt_requires_every_revision_owner_and_nonce(self):
        root = sql("SELECT d.nonce").format(1)
        receipt = sql("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f WHERE (f.id").format(
            "(2,5),(3,9)", 7, 0, 111, root)
        previous = sql("(f.id,f.revision) IN").format("(2,4),(3,8)", 7)
        check = sql("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f WHERE {}").format(previous, receipt)
        self.assertEqual(self.db.execute(check).fetchone(), (111, 3, 7, 0, 2, 0))
        for conflict in ("ownerGuid=8", "revision=8", "nonce=112", "removed=1"):
            self.db.execute("UPDATE rps_world_decor SET " + conflict + " WHERE id=3")
            self.assertEqual(self.db.execute(check).fetchone()[4], 1)
            self.db.rollback()
        self.db.execute("UPDATE rps_world_decor SET nonce=110,revision=revision-1")
        self.assertEqual(self.db.execute(check).fetchone(), (110, 2, 7, 0, 0, 2))
        self.db.execute("DELETE FROM rps_world_decor WHERE id=3")
        self.assertEqual(self.db.execute(check).fetchone()[-1], 1)

    def test_return_needs_removed_tombstones_for_every_linked_copy(self):
        root = sql("SELECT d.nonce").format(1)
        receipt = sql("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f WHERE (f.id").format(
            "(2,5),(3,9)", 7, 1, 111, root)
        self.db.execute("UPDATE rps_world_decor SET removed=1 WHERE id IN (1,2)")
        self.assertEqual(self.db.execute(receipt).fetchone()[-1], 1)
        self.db.execute("UPDATE rps_world_decor SET removed=1 WHERE id=3")
        self.assertEqual(self.db.execute(receipt).fetchone()[-1], 2)

    def test_external_edges_abort_entire_group(self):
        guard = sql("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE EXISTS (SELECT 1 FROM rps_world_decor_link").replace(" FOR UPDATE", "")
        ready = guard.format(1, "1,2,3", 2)
        self.db.execute(ready)
        for edge in ((1, 4), (4, 3)):
            self.db.execute("INSERT INTO rps_world_decor_link VALUES(?,?)", edge)
            with self.assertRaises(sqlite3.IntegrityError):
                self.db.execute(ready)
            self.db.rollback()


PROBE = r"""
#include <algorithm>
#include <cassert>
#include <chrono>
#include <format>
#include <map>
#include <tuple>
#include <utility>
#include "RoleplayCollectionWorld.h"
#include "RoleplayWorldDecorPlan.h"
#include "RoleplayWorldDecorGraph.cpp"

namespace Trinity {
    template<class... Args> std::string StringFormat(std::string_view sql, Args const&... args) {
        return std::vformat(sql,std::make_format_args(args...));
    }
}
struct Tx {
    std::vector<std::string> guards;
    std::vector<uint64> unlinked;
    std::map<uint64,bool> removing;
    void RequireSession() {}
    template<class... Args> void PAppend(char const* sql, Args const&... args) {
        guards.push_back(Trinity::StringFormat(sql,args...));
    }
};
struct {
    Tx tx;
    Tx* BeginTransaction() { tx={}; return &tx; }
    int AsyncCommitTransaction(Tx*) { return 1; }
} CharacterDatabase;
struct PendingCommit {
    std::function<void(bool)> verify;
    PendingCommit& AddCallback(int) { assert(!verify); return *this; }
    void AfterComplete(std::function<void(bool)> cb) { verify=std::move(cb); }
    void acknowledge() { auto cb=std::exchange(verify,{}); cb(true); }
} Commits;

namespace RpsCollection {
    bool Enabled() { return true; }
    namespace Spawn { bool Enabled() { return true; } }
    namespace GroupMeta {
        std::set<uint64> removed, forgotten;
        void Remove(Tx*, uint64 id) { removed.insert(id); }
        void Forget(uint64 id) { forgotten.insert(id); }
    }
}
namespace RpsWorldDecor::Store {
using Rows=std::vector<Record>;
using Clock=std::chrono::steady_clock;
std::unordered_map<uint64,Record> Objects;
std::unordered_map<uint64,Graph::Link> Edges;
std::unordered_map<uint64,std::set<uint64>> Kids;
bool Grouping=true;
std::set<uint64> Locked;
uint32 limit=5;
uint32 Limit() { return limit; }
uint32 Count(uint32,uint32,uint32) { return 0; }
uint32 ServiceCount(uint32,uint32) { return Objects.size(); }
bool writable=true;
bool Writable() { return writable; }
std::vector<std::string> quotaLog;
void TC_LOG_DEBUG(std::string_view category,std::string_view format,auto const&... args) {
    assert(category=="housing");
    quotaLog.push_back(Trinity::StringFormat(format,args...));
}
void checkQuota(std::string_view expected) {
    assert(quotaLog.size()==1 && quotaLog.front()=="RPS world decor: quota rejected "+std::string(expected));
    quotaLog.clear();
}
bool GroupingEnabled() { return true; }
bool Pending(uint64 id) { return Locked.contains(id); }
Record const* Lookup(uint64 id) { auto i=Objects.find(id); return i==Objects.end()?nullptr:&i->second; }
std::vector<uint64> Children(uint64 id) {
    std::vector<uint64> ids;
    for (auto const& [child,r] : Objects) if (r.ParentId==id) ids.push_back(child);
    return ids;
}
Graph::Link const* Attachment(uint64 id) { return Edges.contains(id)?&Edges.at(id):nullptr; }
bool Valid(Record const& r) { return r.Scale>0; }
uint32 rand32() { return 12; }
namespace Links {
    void Guard(Tx*) {}
    void Append(Tx* tx,uint64 id,uint64 old,Graph::Link const& edge) {
        assert((Lookup(id)?Lookup(id)->ParentId:0)==old);
        assert(edge.ParentId==id/2 || (!edge.ParentId && old==id/2));
        if (!edge.ParentId && old) tx->unlinked.push_back(id);
    }
}
namespace Pilot {
    using RpsCollection::World::BatchKind;
    using Batch=std::vector<uint64>;
    uint64 refuse=0;
    unsigned aborted=0;
    bool ResolveOffer(Record& r) { if (!r.Service) r.Dyes[0]=r.Id; return true; }
    bool PrepareConversion(Record& r,bool toGo) {
        r.GameObjectEntry=toGo?r.Entry:0;
        r.GameObjectPairVersion=toGo;
        return true;
    }
    bool Stage(Tx* tx,Record const& r,bool removing,uint64 nonce,Batch& batch,BatchKind kind) {
        assert(nonce==((uint64(12)<<32)|12));
        assert(tx->removing.at(r.Id)==removing);
        if (kind==BatchKind::Detach) {
            assert(removing==batch.empty() && !r.ParentId);
            assert(r.Revision==Lookup(r.Id)->Revision && r.Dyes==Lookup(r.Id)->Dyes);
        } else {
            assert((kind==BatchKind::DecorGroup || kind==BatchKind::SpawnGroup) && batch.size()+1==r.Id);
            assert(removing==(kind==BatchKind::DecorGroup && r.Revision));
        }
        if (refuse==r.Id) return false;
        batch.push_back(r.Id);
        return true;
    }
    void Finish(Batch const& rows,bool ok) { assert(!ok); aborted=rows.size(); }
}
""" + fragment("    using Quota =", "    bool Loaded =") + r"""
std::unordered_map<uint64,Write> Writes;
std::unordered_map<uint64,Reservation> Reservations;
void Release(uint64,uint64 id) { Reservations.erase(id); }
void AppendWrite(Tx* tx,Record const& row,Action action,uint64 nonce) {
    assert(action==Action::Remove || action==(row.Revision?Action::Move:Action::Create));
    assert(nonce==((uint64(12)<<32)|12) && tx->removing.emplace(row.Id,action==Action::Remove).second);
}
std::map<uint64,Action> dyes;
void AppendColors(Tx*,Record const& row,Action action) { dyes[row.Id]=action; }
void Erase(uint64 id) { Objects.erase(id); }
void Publish(Record const& row) { Objects[row.Id]=row; }
""" + fragment("    void SetAttachment(", "    void LoadAttachments(") + fragment(
    "    void PublishVerified(", "    // An UPDATE that matched") + r"""
// Run the actual query builder, stopping before the asynchronous database read.
std::string verificationSql(uint64 id, bool checkPrevious) {
    Write& write = Writes.at(id);
    assert(write.Operation != Action::Dye);
""" + fragment('        std::string sql = Trinity::StringFormat(\n            "SELECT d.nonce',
               "        if (checkPrevious)\n            sql = Pilot::CheckPreviousCopies") + r"""
    return sql;
}
void Verify(uint64 id) {
    auto sql=verificationSql(id,false);
    Write job=std::move(Writes.at(id));
    auto const& plan=job.Branch;
    assert(job.WholeTree!=job.Detaching && plan.Locks==Locked);
    if (job.WholeTree) {
        assert(plan.Followers.size()+1==Locked.size() && plan.ResizedLinks.size()==plan.Followers.size());
        if (job.Operation==Action::Remove)
            assert(sql.find("f.removed=1 AND f.nonce=")!=std::string::npos);
    }
    std::vector<uint64> refresh;
    PublishVerified(job,refresh);
    assert(refresh.size()==plan.Followers.size()+1 && refresh.front()==id);
    for (auto const& child : plan.Followers) {
        if (job.Detaching) {
            assert(!Objects.at(child.Id).ParentId && !Edges.contains(child.Id));
            continue;
        }
        if (job.Operation==Action::Remove) {
            assert(!Objects.contains(child.Id) && !Edges.contains(child.Id));
            continue;
        }
        assert(Graph::Matches(Objects.at(child.ParentId),Objects.at(child.Id),Edges.at(child.Id)));
        assert(Kids.at(child.ParentId).contains(child.Id));
    }
    Locked.clear();
    Writes.erase(id);
    job.Done(true,job.Next);
}
""" + fragment("    bool QueuePlan(", "    bool Queue(") + fragment(
    "    Record const* Editable(", "\n}") + fragment(
    "static bool HasCapacityFor(", "Record const* Lookup(") + fragment(
    "static bool PrepareSpawnExchange(", "bool ExchangeSpawn(") + fragment(
    "static bool QueueTree(", "bool Move(uint64 owner") + r"""
void test() {
    unsigned staged=0,done=0;
    auto exchange=[&](Rows rows) {
        return ExchangeSpawnGroup(rows,[&](auto){++staged;},[&](bool ok,Record const& root){
            assert(ok && root.Id==1 && Objects.size()==5 && !Pending(5));
            ++done;
        });
    };
    Rows rows;
    for (uint64 i=1;i<=5;++i) {
        Record r;
        r.Id=i; r.ParentId=i/2; r.Owner=9; r.GameAccountId=7; r.BnetAccountId=1; r.Entry=33; r.Service=true;
        r.X=-8000.f+i*.125f; r.Y=837.f+i*.2f; r.Z=100.f+i; r.Scale=.5+i*.1f;
        r.RotW=cos(.2f*i); r.RotY=sin(.2f*i);
        rows.push_back(r);
        Reservations.emplace(i,Reservation{9});
    }
    assert(!exchange({}) && !exchange({rows[0]}));
    { auto x=rows; x[1].Owner=99; assert(!exchange(x)); }
    { auto x=rows; x[2].Service=false; assert(!exchange(x)); }
    { auto x=rows; x[3].ParentId=5; assert(!exchange(x)); }
    { auto x=rows; x[3].Id=2; assert(!exchange(x)); }
    limit=4;
    writable=false;
    assert(!HasCapacityFor(1,7,0,true,5));
    writable=true;
    assert(!HasCapacityFor(0,0,0,true,5) && quotaLog.empty());
    assert(!exchange(rows));
    checkQuota("bnet=1 gameAccountId=7 map=0 service=true committed=0 reserved=0 incoming=5 limit=4");
    limit=5;
    Pilot::refuse=4;
    assert(!exchange(rows) && Pilot::aborted==3 && Reservations.size()==5);
    assert(!staged && !done && Locked.empty() && Writes.empty());
    Pilot::refuse=0;
    assert(exchange(rows) && Reservations.empty() && staged==1 && !done);
    assert(quotaLog.empty() && !exchange(rows));
    checkQuota("bnet=1 gameAccountId=7 map=0 service=true committed=0 reserved=5 incoming=5 limit=5");
    assert(!HasCapacity(1,7,0,true) && Objects.empty());
    checkQuota("bnet=1 gameAccountId=7 map=0 service=true committed=0 reserved=5 incoming=1 limit=5");
    Commits.acknowledge();
    assert(!HasCapacity(1,7,0,true));
    checkQuota("bnet=1 gameAccountId=7 map=0 service=true committed=5 reserved=0 incoming=1 limit=5");
    for (auto& r : rows) {
        r.Revision=1; r.GameObjectEntry=r.Entry; r.SpawnGuid=r.Id+100;
    }
    { auto x=rows; x.pop_back(); assert(!exchange(x)); }
    { auto x=rows; x[4].SpawnGuid=x[3].SpawnGuid; assert(!exchange(x)); }
    { auto x=rows; x[4].ParentId=1; assert(!exchange(x)); }
    { auto x=rows; x[4].Revision=2; assert(!exchange(x)); }
    Locked.insert(5); assert(!exchange(rows)); Locked.clear();
    assert(exchange(rows) && staged==2 && done==1);
    Commits.acknowledge();
    for (auto& r : rows) {
        assert(!Editable(r.Owner,r.Id,2));
        r.Revision=2; r.SpawnGuid=0; r.X+=r.Id; r.Y-=r.Id; r.Z+=.1f;
        r.RotY=0; r.RotW=cos(.3f*r.Id); r.RotX=sin(.3f*r.Id); r.Scale*=1.6f;
    }
    assert(exchange(rows) && !exchange(rows) && done==2);
    Commits.acknowledge();
    assert(staged==3 && done==3);
    for (auto const& r : rows) {
        auto const* n=Editable(r.Owner,r.Id,3);
        assert(n && !n->SpawnGuid && !n->GameObjectEntry && n->ParentId==r.ParentId);
        assert(n->X==r.X && n->Y==r.Y && n->Z==r.Z && n->Scale==r.Scale);
        assert(n->RotX==r.RotX && n->RotY==r.RotY && n->RotZ==r.RotZ && n->RotW==r.RotW);
    }
    Objects.clear(); Edges.clear(); Kids.clear();
    for (auto& r : rows) {
        r.Revision=0; r.GameObjectEntry=0; r.Service=false; r.Dyes[0]=r.Id;
        Reservations.emplace(r.Id,Reservation{r.Owner});
    }
    auto receipt=[&](auto){++staged;};
    auto verify=[&](bool ok,Record const& root){assert(ok && root.Id==1 && !Pending(4));++done;};
    { auto bad=rows; bad.back().Dyes[0]=0; assert(!CreateGroup(bad,receipt,verify)); }
    { auto bad=rows; bad.back().SpawnGuid=4; assert(!CreateGroup(bad,receipt,verify)); }
    assert(CreateGroup(rows,receipt,verify) && quotaLog.empty());
    // A second license on the same Battle.net account sees the pending tree
    // before publication. Other accounts, maps and the service quota stay free.
    assert(Objects.empty() && HasCapacity(2,8,0,false) && HasCapacity(1,8,1,false) && HasCapacity(1,8,0,true));
    assert(quotaLog.empty() && !HasCapacity(1,8,0,false));
    checkQuota("bnet=1 gameAccountId=8 map=0 service=false committed=0 reserved=5 incoming=1 limit=5");
    assert(!CreateGroup(rows,receipt,verify));
    checkQuota("bnet=1 gameAccountId=7 map=0 service=false committed=0 reserved=5 incoming=5 limit=5");
    assert(staged==4 && done==3 && !HasCapacity(1,7,0,false));
    checkQuota("bnet=1 gameAccountId=7 map=0 service=false committed=0 reserved=5 incoming=1 limit=5");
    for (auto const& r:rows) assert(dyes.at(r.Id)==Action::Create);
    Commits.acknowledge();
    for (auto& r:rows) ++r.Revision;
    { auto bad=rows; bad.pop_back(); assert(!RemoveGroup(bad,receipt,verify)); }
    { auto bad=rows; ++bad[2].Revision; assert(!RemoveGroup(bad,receipt,verify)); }
    { auto bad=rows; bad[3].ParentId=1; assert(!RemoveGroup(bad,receipt,verify)); }
    Pilot::refuse=4;
    Pilot::aborted=0;
    assert(!RemoveGroup(rows,receipt,verify) && Pilot::aborted==3 && staged==4 && done==4);
    assert(!Commits.verify && Writes.empty() && Locked.empty() && Objects.size()==5 && Edges.size()==4);
    Pilot::refuse=0;
    assert(RemoveGroup(rows,receipt,verify) && !RemoveGroup(rows,receipt,verify));
    assert(staged==5 && done==4 && Objects.size()==5 && Locked.size()==5);
    for (auto const& r:rows) assert(dyes.at(r.Id)==Action::Remove && RpsCollection::GroupMeta::removed.contains(r.Id));
    Commits.acknowledge();
    assert(done==5 && Objects.empty() && Edges.empty() && Kids.empty() && !RemoveGroup(rows,receipt,verify));
    assert(RpsCollection::GroupMeta::forgotten.size()==rows.size());
}

void detach(uint64 target, Pilot::Batch const& affected, std::string ids, std::string parents,
            std::string versions, std::string previous) {
    namespace Meta=RpsCollection::GroupMeta;
    Objects.clear(); Edges.clear(); Kids.clear();
    // The branch under 4 must survive removal of 2 but dissolve on removal of 1.
    for (uint64 id : {1,2,3,4,5,8}) {
        Record& r=Objects[id];
        r.Id=id; r.ParentId=id/2; r.Revision=10+id; r.Owner=9; r.Entry=33;
        r.Map=6063; r.Phase=17; r.Layers=42; r.X=id; r.Dyes[1]=id;
        if (r.ParentId) {
            Graph::Link link;
            assert(Graph::Relative(Objects.at(r.ParentId),r,link));
            SetAttachment(id,link);
        }
    }
    Record next=Objects.at(target);
    next.ParentId=0;
    Graph::Plan plan;
    assert(Graph::Prepare(Objects,Edges,Kids,next,true,Pending,Valid,plan,true));
    unsigned appended=0,done=0;
    auto queue=[&] {
        Meta::removed.clear(); Meta::forgotten.clear(); dyes.clear();
        return QueuePlan(next,Action::Remove,[&](bool ok,Record const& row) {
            assert(ok && row.Id==target && !Pending(target));
            ++done;
        },0,[&](auto){++appended;},plan,Pilot::BatchKind::Detach);
    };
    Pilot::aborted=0;
    Pilot::refuse=affected.back();
    assert(!queue() && Pilot::aborted==affected.size()-1);
    assert(!appended && !done && !Commits.verify && Locked.empty() && Writes.empty());
    assert(Objects.size()==6 && Edges.size()==5 && Meta::forgotten.empty());
    Pilot::refuse=0;
    assert(queue() && appended==1 && !done);
    auto const& job=Writes.at(target);
    assert(job.Detaching && !job.WholeTree && job.Copies==affected && Pending(1));
    assert(Meta::removed==std::set<uint64>{target} && Meta::forgotten.empty());
    assert(Objects.size()==6 && Edges.size()==5);
    for (uint64 id : affected)
        assert(Pending(id) && dyes.at(id)==(id==target?Action::Remove:Action::Move));
    auto const& tx=CharacterDatabase.tx;
    assert(tx.unlinked==Pilot::Batch(affected.begin()+(target==1),affected.end()));
    assert(tx.removing.size()==affected.size());
    auto const& guards=tx.guards;
    uint64 parent=target/2;
    assert(guards.size()==(parent?2u:1u));
    if (parent) {
        std::string expected=std::format("WHERE id={} AND ownerGuid=9 AND revision={} AND removed=0 "
            "AND mapId=6063 AND phaseId=17 AND layerMask=42 FOR UPDATE",parent,10+parent);
        assert(guards.front().find(expected)!=std::string::npos);
    }
    assert(guards.back().find("childId IN ("+ids+") FOR UPDATE")!=std::string::npos);
    assert(guards.back().find("parentId IN ("+parents+") FOR UPDATE")!=std::string::npos);
    auto sql=verificationSql(target,true);
    assert(sql.find("d.id="+std::to_string(target))!=std::string::npos);
    if (affected.size()>1) {
        assert(sql.find("(f.id,f.revision) IN ("+versions+") AND f.ownerGuid=9 AND f.removed=0 AND f.nonce="
            +std::to_string(job.Nonce))!=std::string::npos);
        assert(sql.find("(f.id,f.revision) IN ("+previous+") AND f.ownerGuid=9 AND f.removed=0")!=std::string::npos);
    } else assert(sql.find("verifiedFollowers")==std::string::npos);
    Commits.acknowledge();
    assert(done==1 && !Objects.contains(target) && Objects.size()==5 && Meta::forgotten==Meta::removed);
    for (auto const& [id,r] : Objects) {
        bool const changed=std::find(affected.begin(),affected.end(),id)!=affected.end();
        assert(r.ParentId==(changed?0:id/2) && r.Revision==10+id+changed && r.X==id && r.Dyes[1]==id);
        assert(bool(r.ParentId)==Edges.contains(id));
        if (r.ParentId) assert(Kids.at(r.ParentId).contains(id));
    }
}
void testDetach() {
    detach(1,{1,2,3,4,5,8},"1,2,3,4,5,8","1,2,3,4,5,8",
           "(2,13),(3,14),(4,15),(5,16),(8,19)","(2,12),(3,13),(4,14),(5,15),(8,18)");
    detach(2,{2,4,5},"2,4,5","2","(4,15),(5,16)","(4,14),(5,15)");
    detach(5,{5},"5","5","","");
}
}
int main(int argc,char**) {
    if (argc==1) RpsWorldDecor::Store::test();
    else RpsWorldDecor::Store::testDetach();
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20 and ASan/UBSan")
class GroupStoreTest(unittest.TestCase):
    def test_roundtrip_rebuilds_child_poses_and_reserves_all_members(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "Define.h").write_text(
                "#pragma once\n#include <cstdint>\nusing uint64=uint64_t;using uint32=uint32_t;\n#define TC_GAME_API\n")
            (root / "DatabaseEnvFwd.h").write_text(
                "#pragma once\nstruct Tx; using CharacterDatabaseTransaction=Tx*;\n")
            (root / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
                            f"-I{root}", f"-I{RP}", "probe.cpp", "-o", "probe"], cwd=root, check=True)
            with self.subTest("whole tree"):
                subprocess.run([root / "probe"], cwd=root, check=True)
            with self.subTest("single removal with detach"):
                subprocess.run([root / "probe","detach"], cwd=root, check=True)


if __name__ == "__main__":
    unittest.main()
