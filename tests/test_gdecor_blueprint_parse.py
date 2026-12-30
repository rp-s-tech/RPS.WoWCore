"""Compile and exercise the real command parser independently of the server."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
BP = SRC / "server/scripts/Custom/NobleNext/GobBlueprint"
PROBE = r"""
#include "noble_next_gobblueprint_parse.h"
#include <cassert>

using namespace RoleplayCore::NobleNext::DecorBlueprint;
using namespace std::string_view_literals;

int main()
{
    auto expect = [](std::string_view text, Verb action, Source kind, uint64 id, std::string_view name = {})
    {
        auto result = Parse(text);
        assert(result && result->Action == action && result->Kind == kind);
        assert(result->Id == id && result->Name == name);
    };
    expect("save decor 2 Таверна  №1", Verb::Save, Source::Decor, 2, "Таверна  №1");
    expect("  save   go  3   QA one  ", Verb::Save, Source::Go, 3, "QA one");
    expect("list", Verb::List, Source::Plan, 1);
    expect("list 10000", Verb::List, Source::Plan, 10000);
    expect("tree decor 4", Verb::Tree, Source::Decor, 4);
    expect("tree go 5", Verb::Tree, Source::Go, 5);
    expect("tree plan D6", Verb::Tree, Source::Plan, 6);
    expect("check decor 7", Verb::Check, Source::Decor, 7);
    expect("check go 8", Verb::Check, Source::Go, 8);
    expect("check plan D9", Verb::Check, Source::Plan, 9);
    expect("copy decor 10", Verb::Copy, Source::Decor, 10);
    expect("copy go 11", Verb::Copy, Source::Go, 11);
    expect("store 12", Verb::Store, Source::Decor, 12);
    expect("spawn D13", Verb::Spawn, Source::Plan, 13);
    expect("erase D18446744073709551615", Verb::Erase, Source::Plan, UINT64_MAX);
    expect("confirm 9007199254740993", Verb::Confirm, Source::Decor, 9007199254740993ULL);
    expect("confirm 18446744073709551615", Verb::Confirm, Source::Decor, UINT64_MAX);

    for (auto text : {
        "", "   ", "save", "save decor", "save go 5 ", "save plan D12 name", "save decor D12 name",
        "list 0", "list 10001", "list D4", "list 1 2", "tree D1", "check plan 1", "copy plan D1",
        "copy go 1 x", "check go 12 extra", "store decor 1", "store D3", "store 0", "store -1",
        "spawn D", "spawn 5", "spawn D0", "spawn D01", "spawn D-1", "spawn d1", "erase D+1",
        "confirm", "confirm 0", "confirm +1", "confirm 1.0", "confirm 1e1", "confirm 1 extra",
        "confirm 18446744073709551616", "spawn D18446744073709551616", "conf 1", "save go 1 |r",
        "save go 1 a\r\nb", "save go 1 \x7f", "save go 1 \xc2\x80", "store\t1", "store 2\n"
    })
        assert(!Parse(text));
    assert(!Parse("confirm 1\0more"sv));
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class BlueprintParseTest(unittest.TestCase):
    def test_strict_commands(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work)
            (path / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            f"-I{BP}", f"-I{SRC / 'common'}", "probe.cpp", "-o", "probe"],
                           cwd=path, check=True)
            subprocess.run([path / "probe"], cwd=path, check=True)


if __name__ == "__main__":
    unittest.main()
