"""Compile the world stock serializer against the core's real types without a server or DB."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
PROBE = r"""
#include "RoleplayWorldStock.h"
#include <algorithm>
#include <cassert>
#include <limits>

using namespace RpsWorldDecor::WorldStock;

int main()
{
    assert(Pages(9, 3, {}) == std::vector<std::string>{"S|9|3|1|1|"});
    assert(Pages(0, 3, {}).empty() && Pages(9, 0, {}).empty());
    assert(Pages(9, 3, {{1, 1}, {0, 1}}).empty());
    assert(Pages(9, 3, {{1, 1}, {1, 0}}).empty());

    // Both aliases and sparse dye channels affect the variant. Placement only affects counts.
    std::vector<Row> items{
        {10, 7, {3, 0, 2}}, {2, 8, {3, 0, 2}}, {2, 7, {3, 0, 2}, true},
        {2, 7, {3, 2, 0}}, {2, 7, {3, 0, 2}}, {2, 7, {}, true}, {2, 7, {3, 0, 2}}
    };
    std::vector<std::string> const expected{
        "S|9|3|1|1|2,7,0,0,0,0,1;2,7,3,0,2,2,1;2,7,3,2,0,1,0;2,8,3,0,2,1,0;10,7,3,0,2,1,0"
    };
    assert(Pages(9, 3, items) == expected);
    std::reverse(items.begin(), items.end());
    assert(Pages(9, 3, items) == expected);

    // Three 58-byte rows fit with a full-width header. Make page 1000 exactly 235 bytes.
    uint64 const token = std::numeric_limits<uint64>::max();
    uint32 const color = std::numeric_limits<uint32>::max();
    items.clear();
    auto add = [&](uint32 i) {
        int copies = i == 2997 || i == 2998 ? 100 : i == 2999 ? 10 : 1;
        items.insert(items.end(), copies, Row{1000000000 + i, color, {color, color, color}});
    };
    for (uint32 i = 0; i < 4096 * 3; ++i)
        add(i);
    auto pages = Pages(token, token, items);
    assert(pages.size() == 4096 && pages[999].size() == 235);
    for (uint32 i = 0; i < pages.size(); ++i)
    {
        std::string page = "S|18446744073709551615|18446744073709551615|" + std::to_string(i + 1) + "|4096|";
        for (uint32 j = 0; j < 3; ++j)
        {
            if (j)
                page += ';';
            page += std::to_string(1000000000 + i * 3 + j) + ",4294967295,4294967295,4294967295,4294967295,";
            page += i != 999 ? "1,0" : j == 2 ? "10,0" : "100,0";
        }
        assert(pages[i].size() <= 235 && pages[i] == page);
    }
    add(4096 * 3);
    assert(Pages(token, token, items).empty());
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++17")
class WorldStockTest(unittest.TestCase):
    def test_variants_counts_and_pages(self):
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", SRC / "server/game/RolePlay", "-I", SRC / "common",
                            "probe.cpp", "-o", "probe"], cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
