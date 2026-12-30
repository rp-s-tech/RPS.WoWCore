"""Run production placement and preview checks with a controlled offer queue."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
RP = SRC / "server/game/RolePlay"
COMMAND = SRC / "server/scripts/Custom/NobleNext/GobBlueprint/noble_next_gobblueprint_decor.cpp"

FAKES = r"""
#include "RoleplayCollectionBlueprint.h"
#include "RoleplayCollectionBlueprintModels.h"
#include <cassert>
#include <cmath>
#include <set>
#include <utility>
namespace BP = RpsCollection::Blueprint;
namespace Store = RpsWorldDecor::Store;
using Row = Store::Record;
using Rows = std::vector<Row>;
struct Position {
    float x,y,z;
    bool IsPositionValid() const { return true; }
};
struct Player {
    float GetPositionX() const { return 0; }
    float GetPositionY() const { return 0; }
    float GetPositionZ() const { return 0; }
    float GetOrientation() const { return 0; }
    Player* GetMap() { return this; }
    bool IsGridLoaded(float,float) const { return true; }
    double GetExactDist(float x,float y,float z) const { return std::hypot(x,y,z); }
};
BP::Context current{81,9,10,1,7,0,3,false};
uint64 rejectKey = 0, nextId = 700;
bool accept = false;
std::vector<Store::StoredItem> stock{{44,1,{}},{51,2,{3,0,0}},{52,2,{0,0,7}}};
std::set<uint64> offers;
std::vector<RpsWorldDecor::Dyes::Slots> staffOffers;
Rows sent;
namespace RpsWorldDecor {
    bool CanEdit(Player&, Position) { return true; }
}
namespace RpsWorldDecor::Store {
    uint32 Limit() { return 500; }
    uint32 Count(uint32,uint32,uint32) { return 2; }
    uint32 ServiceCount(uint32,uint32) { return 0; }
    std::vector<StoredItem> AccountStock(Player const&) { assert(!current.Service); return stock; }
    uint64 Offer(Player const&,uint32,uint64 key,Dyes::Slots staffColors) {
        assert(current.Service == !key);
        if (current.Service) staffOffers.push_back(staffColors);
        else assert(staffColors == Dyes::Slots{});
        if (key && key == rejectKey) return 0;
        offers.insert(++nextId);
        return nextId;
    }
    void Release(uint64 owner,uint64 id) { assert(owner==81 && offers.erase(id)==1); }
    bool CreateGroup(Rows rows,Payment,Callback) {
        if (!accept) return false;
        sent = std::move(rows);
        for (auto& row:sent) assert(offers.erase(row.Id)==1);
        return true;
    }
    bool RemoveGroup(Rows,Payment,Callback) { return true; }
}
namespace RpsCollection::Blueprint {
    namespace Decor = RpsWorldDecor;
    bool Resolve(Player&,bool,Context& scope,std::string&) { scope=current; return true; }
    bool CheckModels(std::vector<Part> const& parts,bool,std::string&,std::vector<GoIssue>*) { return Validate(parts); }
    void SendModels(Player&,std::vector<Part> const&) {}
    bool Fail(std::string& error,char const* text) {error=text;return false;}
    Store::Payment Receipt(Context,uint64,uint64,uint32) {return {};}
"""

CASES = r"""
int main() {
    Player player;
    BP::Context scope=current;
    std::vector<BP::Part> parts(3);
    parts[0].Entry=1;
    parts[1].Entry=parts[2].Entry=2;
    parts[1].Parent=1;
    parts[2].Parent=2;
    parts[1].Dyes=stock[1].Colors;
    parts[2].Dyes=stock[2].Colors;
    auto keys=BP::InventoryPlan(player,parts,false).Keys;
    assert(keys==std::vector<uint64>({44,51,52}));
    std::string error;
    auto place=[&]{ return BP::Place(player,scope,4,91,parts,keys,{},error); };
    ++current.Serial;
    assert(!place() && nextId==700);
    current=scope;
    stock[2].Id=53;
    assert(!place() && nextId==700);
    stock[2].Id=52;
    parts[2].X=101;
    assert(!place() && nextId==700);
    parts[2].X=1;
    rejectKey=52;
    assert(!place() && nextId==702 && offers.empty() && sent.empty());
    rejectKey=0;
    assert(!place() && nextId==705 && offers.empty() && sent.empty());
    accept=true;
    assert(place() && offers.empty() && sent.size()==3);
    assert(sent[0].Id==706 && sent[1].ParentId==706 && sent[2].ParentId==707);
    assert(sent[2].Dyes==stock[2].Colors && sent[1].Dyes==stock[1].Colors);
    for(auto const& row:sent)
        assert(row.Owner==81 && row.Phase==10 && row.Layers==3 && row.BnetAccountId==7 && !row.Service);
    Rows live=sent;
    assert(SameSource(sent,live));
    auto changed=[&](auto field,auto value){
        live.back().*field=value;
        assert(!SameSource(sent,live));
        live=sent;
    };
    changed(&Row::Revision,7);
    changed(&Row::ParentId,706);
    changed(&Row::Entry,55);
    changed(&Row::SpawnGuid,123);
    changed(&Row::Dyes,stock[1].Colors);
    changed(&Row::Scale,0.5f);
    changed(&Row::X,4.f);
    changed(&Row::RotX,0.5f);
    live.pop_back();
    assert(!SameSource(sent,live));

    // Staff templates have no inventory keys, even when identical personal
    // copies exist. The resolved mode must still match at confirmation.
    scope.Service=true;
    assert(!place() && offers.empty());
    current=scope;
    assert(!place() && offers.empty());
    keys=BP::InventoryPlan(player,parts,true).Keys;
    assert(keys==std::vector<uint64>({0,0,0}));
    assert(place() && offers.empty() && staffOffers.size()==3);
    for (size_t i=0;i<parts.size();++i)
        assert(sent[i].Service && sent[i].Dyes==parts[i].Dyes && staffOffers[i]==parts[i].Dyes);
    current.Service=false;
    assert(!place() && offers.empty());
    scope=current;
    assert(!place() && offers.empty());
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class BlueprintActionsTest(unittest.TestCase):
    def test_preview_confirmation_and_reservation_lifetime(self):
        actions = (RP / "RoleplayCollectionBlueprint.cpp").read_text(encoding="utf-8")
        cmd = COMMAND.read_text(encoding="utf-8")
        source = (FAKES + actions[actions.index("        struct Reservations"):actions.index("\n    }\n\n    bool Enabled()")]
                  + actions[actions.index("    BlueprintStock::Plan InventoryPlan"):]
                  + cmd[cmd.index("        bool SameSource"):cmd.index("        void Stage")] + CASES)
        includes = (RP, SRC / "server/database/Database", SRC / "common", SRC / "common/Utilities")
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "probe.cpp").write_text(source, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayCollectionBlueprintGeometry.cpp",
                            "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
