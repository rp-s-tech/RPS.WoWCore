"""Round-trip real decor blueprint poses without a DB or game runtime."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
RP = SRC / "server/game/RolePlay"
PROBE = r"""
#include "RoleplayCollectionBlueprintGeometry.h"
#include <cassert>
#include <cmath>
#include <limits>
#include <numbers>
#include <string_view>

namespace B = RpsCollection::Blueprint;
using Row = RpsWorldDecor::Store::Record;
using Parts = std::vector<B::Part>;
using Rows = std::vector<Row>;

Rows Fixture()
{
    Rows rows(4);
    for (size_t i = 0; i < rows.size(); ++i)
    {
        Row& item = rows[i];
        item.Id = (uint64(1) << 54) + i;
        item.ParentId = !i ? 0 : rows[i == 2 ? 1 : 0].Id;
        item.Entry = i ? 42 : 13;
        item.Owner = 9;
        item.Service = false;
        item.Scale = 0.75f + float(i) / 4.f;
        item.Dyes = { uint32(i), 0, 7 };
        item.SpawnGuid = 200 + i;
        item.Revision = 42;
        item.X = -8430.f;
        item.Y = 400.f;
        item.Z = 125.f;
    }

    // Rz(90) Ry(30). Both the tilt of the root and a child's own
    // independent roll must survive the change to a new heading.
    rows[0].RotX = -0.183012702f; rows[0].RotY = 0.183012702f;
    rows[0].RotZ = 0.683012702f; rows[0].RotW = 0.683012702f;
    rows[1].Y += 3;
    rows[1].RotX = 0.5f; rows[1].RotW = 0.866025404f;
    rows[2].X -= 2; rows[2].Y += 3; rows[2].Z += 4;
    rows[3].Y += 2; rows[3].X += 1;
    return rows;
}

bool Near(double a, double b) { return std::abs(a - b) < 1e-5; }

void RoundTrip()
{
    Rows rows = Fixture(), placed;
    Parts parts;
    assert(B::Capture(rows, parts) && parts.size() == 4);
    assert(B::Materialize(parts, 10, 20, 30, 0, placed));
    assert(placed[0].ParentId == 0 && placed[1].ParentId == 1);
    assert(placed[2].ParentId == 2 && placed[3].ParentId == 1);
    assert(Near(placed[0].RotY, 0.258819045) && Near(placed[0].RotW, 0.965925826));
    assert(Near(placed[0].RotX, 0) && Near(placed[0].RotZ, 0));
    assert(Near(placed[1].X, 13) && Near(placed[1].Y, 20));
    assert(Near(placed[1].RotX, 0.353553391) && Near(placed[1].RotY, -0.353553391));
    assert(Near(placed[1].RotZ, -0.612372436) && Near(placed[1].RotW, 0.612372436));
    assert(Near(placed[2].X, 13) && Near(placed[2].Y, 22) && Near(placed[2].Z, 34));
    assert(Near(placed[3].X, 12) && Near(placed[3].Y, 19));
    for (size_t i = 0; i < placed.size(); ++i)
    {
        Row const& copy = placed[i];
        assert(copy.Id == i + 1 && !copy.Owner && !copy.SpawnGuid && !copy.Revision);
        assert(copy.Entry == rows[i].Entry && copy.Scale == rows[i].Scale && copy.Dyes == rows[i].Dyes);
    }
    for (int n = 0; n < 20; ++n)
    {
        assert(B::Capture(placed, parts));
        assert(B::Materialize(parts, rows[0].X, rows[0].Y, rows[0].Z, std::numbers::pi_v<float>/2, placed));
    }
    for (size_t i = 0; i < placed.size(); ++i)
    {
        Row const& m = placed[i];
        Row const& r = rows[i];
        assert(Near(m.X, r.X) && Near(m.Y, r.Y) && Near(m.Z, r.Z));
        assert(Near(m.RotX, r.RotX) && Near(m.RotY, r.RotY));
        assert(Near(m.RotZ, r.RotZ) && Near(m.RotW, r.RotW));
    }
}

void Pole()
{
    Rows rows = Fixture();
    rows[0].RotX = -0.5f; rows[0].RotY = 0.5f;
    rows[0].RotZ = 0.5f; rows[0].RotW = 0.5f;
    rows[3].RotX = 1.f; rows[3].RotW = 0.f;
    Parts a, b;
    assert(B::Capture(rows, a));
    assert(Near(a[1].X, 3) && Near(a[1].Y, 0));
    for (Row& row : rows)
    {
        row.RotX *= -1; row.RotY *= -1; row.RotZ *= -1; row.RotW *= -1;
    }
    assert(B::Capture(rows, b));
    for (size_t i = 0; i < a.size(); ++i)
    {
        assert(a[i].RotX == b[i].RotX && a[i].RotY == b[i].RotY);
        assert(a[i].RotZ == b[i].RotZ && a[i].RotW == b[i].RotW);
    }
}

void Reject()
{
    Parts parts;
    Rows src = Fixture(), placed;
    assert(B::Capture(src, parts));
    auto invalid = [&](auto edit)
    {
        auto bad = parts;
        edit(bad);
        assert(!B::Validate(bad) && !B::Materialize(bad, 0, 0, 0, 0, placed) && placed.empty());
    };
    invalid([](Parts& p){ p[0].Parent = 1; });
    invalid([](Parts& p){ p[1].Parent = 3; });
    invalid([](Parts& p){ p[2].Parent = 0; });
    invalid([](Parts& p){ p[2].Parent = 3; });
    invalid([](Parts& p){ p[0].X = 1; });
    invalid([](Parts& p){ p[2].RotZ = 2; });
    invalid([](Parts& p){ p[3].Entry = 0; });
    invalid([](Parts& p){ p[3].Scale = 0; });
    invalid([](Parts& p){ p[1].Scale = 5.1f; });
    invalid([](Parts& p){ p[1].Scale = std::numeric_limits<float>::quiet_NaN(); });
    invalid([](Parts& p){ p[2].Z = std::numeric_limits<float>::infinity(); });
    assert(!B::Materialize(parts, 0, 0, 0, std::numeric_limits<float>::infinity(), placed));
    assert(!B::Materialize(parts, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0, placed));
    auto badRows = [&](auto edit)
    {
        auto rows = src;
        edit(rows);
        Parts target;
        assert(!B::Capture(rows, target) && target.empty());
    };
    badRows([](Rows& r){ r[2].Id = r[1].Id; });
    badRows([](Rows& r){ r[1].ParentId = r[2].Id; });
    badRows([](Rows& r){ r[2].ParentId = 99; });
    badRows([](Rows& r){ r[2].Owner++; });
    badRows([](Rows& r){ r[2].Layers++; });
    badRows([](Rows& r){ r[2].Service = true; });
}

void Limits()
{
    Rows rows(128), placed;
    Parts parts;
    assert(!B::Capture({}, parts));
    for (uint32 i = 0; i < rows.size(); ++i)
    {
        rows[i].Id = i+1;
        rows[i].ParentId = i;
        rows[i].X = float(i);
        rows[i].Entry = 1;
    }
    assert(!B::Capture({rows[0]}, parts));
    assert(B::Capture(rows, parts));
    assert(B::Materialize(parts, 0, 0, 0, 0, placed));
    assert(placed.size() == 128 && placed.back().ParentId == 127 && Near(placed.back().X, 127));
    parts.push_back(parts.back());
    assert(!B::Validate(parts));
    rows.push_back(rows.back());
    rows.back().Id++;
    assert(!B::Capture(rows, parts));
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    std::string_view test(argv[1]);
    if (test == "roundtrip") RoundTrip();
    else if (test == "pole") Pole();
    else if (test == "reject") Reject();
    else if (test == "limits") Limits();
    else return 1;
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class BlueprintGeometry(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        cls.probe = tmp / "probe"
        includes = (RP, SRC / "server/database/Database", SRC / "common", SRC / "common/Utilities")
        (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        *(f"-I{path}" for path in includes), "probe.cpp", RP / "RoleplayCollectionBlueprintGeometry.cpp",
                        "-o", cls.probe], cwd=tmp, check=True)

    def test_nested_pose_scale_and_dyes(self):
        subprocess.run([self.probe, "roundtrip"], check=True)

    def test_vertical_root_and_rotation_sign(self):
        subprocess.run([self.probe, "pole"], check=True)

    def test_invalid_trees_and_poses(self):
        subprocess.run([self.probe, "reject"], check=True)

    def test_deepest_allowed_hierarchy(self):
        subprocess.run([self.probe, "limits"], check=True)


if __name__ == "__main__":
    unittest.main()
