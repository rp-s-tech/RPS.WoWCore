"""Exercise the real duplicate command and its placement checks without a server or DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
RP = SRC / "server/game/RolePlay"
COMMANDS = SRC / "server/scripts/Custom/NobleNext/WorldSettings/custom_worlddecor_build_commands.cpp"

PROBE = r"""
#include "RoleplayCollectionMode.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include <algorithm>
#include <cassert>
#include <cmath>

namespace Store = RpsWorldDecor::Store;
namespace Models = RpsWorldDecor::Models;
using RpsCollection::WorldMode;
using Row = Store::Record;
template<class T> using Optional = std::optional<T>;
struct Position { float x,y,z; };
struct ObjectGuid {
    uint64 id; uint32 entry;
    uint64 GetCounter() const { return id; }
    bool operator==(ObjectGuid const&) const = default;
};
struct Player {
    ObjectGuid GetGUID() const { return {77,0}; }
    Player const* GetMap() const { return this; }
    Player const* GetSession() const { return this; }
    uint32 GetMapId() const { return 1; }
    uint32 GetAccountId() const { return 42; }
    uint32 GetBattlenetAccountId() const { return 13; }
    float GetPositionX() const { return 3; } float GetPositionY() const { return 4; }
    float GetPositionZ() const { return 5; } float GetOrientation() const { return 0; }
    float GetExactDist(float,float,float) const { return 10; }
    float GetVisibilityRange() const { return 100; }
    bool IsGridLoaded(float,float) const { return true; }
} actor;
struct ChatHandler {
    int messages=0;
    void SendSysMessage(char const*) { ++messages; }
    void PSendSysMessage(char const*,...) { ++messages; }
} chat;
namespace RoleplayLayer { struct Context { uint64 PhaseId; uint32 LayerMask; }; }
struct PhaseMgr { RoleplayLayer::Context GetPlayerContext(uint64,uint32){ return {5,2}; } } sRoleplayPhaseMgr;
struct HouseDecorData { float InitialScale=4; } visual;
WorldMode mode=WorldMode::Personal;
Row original, created;
RpsCollection::Item item;
std::vector<Store::StoredItem> copies;
std::string DecorActionLink(char const* key, char const*, uint64 id, uint64 rev=0) {
    return std::string(key)+":"+std::to_string(id)+":"+std::to_string(rev);
}
bool visible=true, pending=false, capacity=true, stock=true, enqueue=true, wrongGuid=false;
unsigned taken=0, cancelled=0, writes=0;
namespace RpsCollection {
    bool Enabled(){ return true; }
    WorldMode ResolveWorldMode(Player const&){ return mode; }
    namespace World {
        struct Inventory { Item* AtObject(uint64 id){ return id==original.Id ? &item : nullptr; } } Items;
        Scope Location(Row const& row){ return {Area::World,row.Map,row.Map,0,row.Phase,row.Layers,0}; }
        bool MatchesForm(Item const& i,Row const&){ return i.Kind==Form::Decor; }
    }
}
namespace Render {
    bool VisibleTo(Player const&,Row const&){ return visible; }
    bool Supports(uint32){ return true; }
    uint64 Id(ObjectGuid guid){ return guid.id; }
    ObjectGuid DecorGuid(uint64 id,uint32 entry){ return {id,entry}; }
}
namespace RpsWorldDecor {
    bool Models::IsModel(uint32 entry){ return entry==Models::FileBase+7959391; }
    HouseDecorData const* Models::Lookup(uint32){ return &visual; }
    bool CanEdit(Player const&,Position){ return true; }
    bool TakeForCommand(Player& p,uint32 entry,uint64 stored,ObjectGuid& guid) {
        assert(&p==&actor && entry==original.Entry && !stored);
        ++taken; guid={original.Id+taken,entry+wrongGuid}; return stock;
    }
    void CancelCommandOffer(Player&,ObjectGuid guid,uint32 entry) {
        assert(guid.id==original.Id+taken && entry==original.Entry); ++cancelled;
    }
    namespace Store {
        std::vector<StoredItem> AccountStock(Player const&){ assert(mode==WorldMode::Personal); return copies; }
        namespace Collection = RpsCollection::World;
        // ACCESS
        Record const* Lookup(uint64 id){ return id==original.Id ? &original : nullptr; }
        bool Pending(uint64){ return pending; }
        bool HasCapacity(uint32 bnet,uint32 game,uint32 map,bool service){
            assert(bnet==13 && game==42 && map==1 && service==(mode==WorldMode::Service)); return capacity;
        }
        bool Create(Record row, Callback){ ++writes; created=row; return enqueue; }
    }
}
struct Commands {
    enum class Action { Add };
    static Player* Builder(ChatHandler*){ return &actor; }
    static Store::Callback Completion(Player&,Action,Row const&){ return {}; }
    // SCOPE
    // DUPLICATE
};
int main() {
    auto& r=original;
    r.Id=500; r.Revision=9; r.Owner=77; r.Map=1; r.Phase=5; r.Layers=2; r.Entry=71;
    r.X=12; r.Y=13; r.Z=14; r.RotX=.5f; r.RotY=-.5f; r.RotZ=.5f; r.RotW=.5f; r.Scale=2;
    r.ParentId=99; r.Dyes={31,32,33}; r.BnetAccountId=13;
    auto links=[&]{ return Commands::PlacementActions(actor,mode,r); };
    auto ready="info:500:0 add:71:0 duplicate:500:9";
    assert(links()=="info:500:0 stock:71:0");
    copies={{81,71,{0,1,0}},{82,72,{}}};
    assert(links()=="info:500:0 stock:71:0");
    copies.push_back({83,71,{}});
    assert(links()==ready);
    copies.clear();
    mode=WorldMode::Service; assert(links()==ready);
    mode=WorldMode::Legacy; assert(links()==ready);
    mode=WorldMode::Personal;
    item.Decor=r.Entry; item.Account=13; item.Placed.emplace();
    item.Placed->Placer=r.Owner; item.Placed->Location=RpsCollection::World::Location(r);
    auto reject=[](uint64 id=500,uint64 rev=9){
        int before=chat.messages;
        assert(Commands::HandleDuplicate(&chat,id,rev) && chat.messages==before+1);
    };
    reject(501); reject(500,0); reject(500,8);
    ++r.Owner; reject(); --r.Owner;
    r.GameObjectEntry=40; reject(); r.GameObjectEntry=0;
    ++item.Account; reject(); --item.Account;  // Ownership comes from the live collection copy.
    pending=true; reject(); pending=false;
    visible=false; reject(); visible=true;
    capacity=false; reject(); capacity=true;
    assert(!taken && !writes && !cancelled);
    stock=false; reject(); stock=true; assert(taken==1 && !writes && !cancelled);
    wrongGuid=true; reject(); wrongGuid=false; assert(taken==2 && !writes && cancelled==1);
    enqueue=false; reject(); enqueue=true; assert(taken==3 && writes==1 && cancelled==2);
    auto duplicate=[&]{
        unsigned before=taken, count=writes;
        assert(Commands::HandleDuplicate(&chat,r.Id,r.Revision));
        assert(taken==before+1 && writes==count+1 && cancelled==2);
        auto const& c=created;
        assert(c.Id==500+taken && c.Entry==r.Entry && c.Owner==77 && !c.Revision);
        assert(c.Map==1 && c.Phase==5 && c.Layers==2 && c.GameAccountId==42 && c.BnetAccountId==13);
        assert(c.X==3 && c.Y==4 && c.Z==5 && c.Scale==r.Scale);
        assert(c.RotX==r.RotX && c.RotY==r.RotY && c.RotZ==r.RotZ && c.RotW==r.RotW);
        assert(!c.ParentId && c.Dyes==RpsWorldDecor::Dyes::Slots{} && !c.GameObjectEntry);
        assert(r.Id==500 && r.Revision==9 && r.ParentId==99 && r.Dyes[1]==32 && r.X==12);
    };
    duplicate();
    mode=WorldMode::Service; reject(); assert(taken==4);
    r.Service=true; r.Entry=item.Decor=Models::FileBase+7959391;
    item.Source=RpsCollection::Origin::Staff;
    duplicate();
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20 and ASan/UBSan")
class GdecorDuplicateTest(unittest.TestCase):
    def test_duplicate_uses_fresh_offer_at_player(self):
        source = COMMANDS.read_text(encoding="utf-8")
        world = (RP / "RoleplayCollectionWorld.cpp").read_text(encoding="utf-8")
        access = world[world.index("bool CanUsePlacement("):world.index("std::vector<StoredItem> AccountStock(")]
        scope = source[source.index("static bool InScope("):source.index("static Store::Callback Completion(")]
        duplicate = source[source.index("static bool HandleDuplicate("):source.index("static void Turn(")]
        probe = PROBE.replace("// ACCESS", access).replace("// SCOPE", scope).replace("// DUPLICATE", duplicate)
        includes = (RP, SRC / "server/database/Database", SRC / "common", SRC / "common/Utilities")
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            (root / "probe.cpp").write_text(probe, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie",
                            *(f"-I{path}" for path in includes), "probe.cpp", "-o", "probe"], cwd=root, check=True)
            subprocess.run([root / "probe"], cwd=root, check=True)


if __name__ == "__main__":
    unittest.main()
