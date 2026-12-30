"""Use the real blueprint selector and per-copy ledger without a server or DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
RP = SRC / "server/game/RolePlay"
PROBE = r"""
#include "RoleplayCollectionBlueprintStock.h"
#include "RoleplayCollectionLedger.h"
#include <cassert>

namespace C = RpsCollection;
namespace B = C::BlueprintStock;
using Copy = RpsWorldDecor::Store::StoredItem;

int main()
{
    B::Need red{42,{5,0,9}}, blue{42,{0,5,9}}, blank{42,{}}, other{55,{5,0,9}};
    uint64 large = (uint64(1) << 53) + 1;
    std::vector<Copy> stock{
        {large,42,red.Colors}, {1,55,other.Colors}, {5,42,blue.Colors},
        {4,42,red.Colors}, {2,42,{}}, {4,42,red.Colors}
    };
    auto plan = B::Select({red,blue,blank,red,other}, stock, false);
    assert(plan && plan.Keys == std::vector<uint64>({4,5,2,large,1}));
    std::reverse(stock.begin(), stock.end());
    assert(B::Select({red,blue,blank,red,other}, stock, false).Keys == plan.Keys);

    // A duplicated stock row never covers a second copy. No partial selection.
    auto deficit = B::Select({red,red,red,other,blank,blank,blue}, stock, false);
    assert(!deficit && deficit.Keys.empty() && deficit.Missing.size() == 2);
    auto const& first = deficit.Missing[0];
    auto const& second = deficit.Missing[1];
    assert(first.Model == blank && first.Required == 2 && first.Available == 1);
    assert(second.Model == red && second.Required == 3 && second.Available == 2);
    assert(!B::Select({red}, {{1,42,{5,0,8}}}, false));
    assert(!B::Select({red}, {{1,42,red.Colors},{1,42,blue.Colors}}, false));
    assert(!B::Select({red}, {{0,42,red.Colors}}, false));
    assert(!B::Select({}, stock, false));
    assert(!B::Select({{}}, stock, true));

    // The service library never borrows personal copies or strips dye.
    auto staff = B::Select({blank,blank}, stock, true);
    assert(staff && staff.Keys == std::vector<uint64>({0,0}));
    assert(B::Select({blank,red,blue}, stock, true).Keys == std::vector<uint64>({0,0,0}));
    assert(B::Select({red,red}, {}, true).Keys == std::vector<uint64>({0,0}));
    assert(B::Select(std::vector<B::Need>(128,blank), {}, true));
    assert(!B::Select(std::vector<B::Need>(129,blank), {}, true));
    auto tooMany = B::Select(std::vector<B::Need>(129,blank), stock, false);
    assert(!tooMany && tooMany.Missing.empty());

    // Simulate two simultaneous requests. Only one can reserve the last copy.
    C::Ledger ledger;
    C::Item item;
    item.Author = 77;
    item.Account = 11;
    item.Key = 9;
    item.Revision = 2;
    item.Decor = red.Entry;
    item.Colors = red.Colors;
    C::Item foreign = item;
    foreign.Key = 1;
    foreign.Account = 22;
    assert(ledger.Load({foreign,item}));
    auto choose = [&] {
        std::vector<Copy> available;
        for (auto k : ledger.Available(11))
        {
            auto const* current = ledger.Find(k);
            available.push_back({k,current->Decor,current->Colors});
        }
        return B::Select({red}, available, false);
    };
    assert(choose().Keys == std::vector<uint64>({9}));
    C::Item next = item;
    ++next.Revision;
    next.Status = C::State::Placed;
    next.Placed = C::Placement{{},600,77,{}};
    assert(ledger.Begin(next,item.Revision));
    assert(!choose() && !ledger.Begin(next,item.Revision));
    ledger.Finish(item.Key,false);
    assert(choose() && ledger.Begin(next,item.Revision));
    ledger.Finish(item.Key,true);
    assert(!choose() && !ledger.Begin(next,item.Revision));
    assert(ledger.AtObject(600)->Colors == red.Colors);
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class BlueprintStockTest(unittest.TestCase):
    def test_exact_copies_and_reservations(self):
        includes = (RP, SRC / "server/database/Database", SRC / "common", SRC / "common/Utilities")
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayServerCollection.cpp",
                            "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
