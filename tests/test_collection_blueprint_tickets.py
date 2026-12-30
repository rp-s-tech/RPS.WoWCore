"""Exercise the actual one-shot blueprint confirmations without a running realm."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
PROBE = r"""
#include "RoleplayCollectionBlueprintTickets.h"
#include <cassert>
#include <limits>
#include <memory>

using RpsCollection::Blueprint::Tickets;

int main()
{
    constexpr uint64 actor = (uint64(1) << 53) + 1;
    constexpr uint64 token = std::numeric_limits<uint64>::max();
    Tickets<std::unique_ptr<int>> tickets;
    tickets.Put(actor, token, 100, std::make_unique<int>(11));
    assert(!tickets.Take(actor - 1, token, 101));
    assert(!tickets.Take(actor, token - 1, 102));
    auto result = tickets.Take(actor, token, 60'099);
    assert(result && **result == 11);
    assert(!tickets.Take(actor, token, 60'099));

    tickets.Put(actor, 10, 70'000, std::make_unique<int>(22));
    assert(!tickets.Take(actor, 10, 130'000));
    tickets.Put(0, 1, 130'000, std::make_unique<int>(33));
    tickets.Put(actor, 0, 130'000, std::make_unique<int>(44));
    assert(!tickets.Take(0, 1, 130'000));
    assert(!tickets.Take(actor, 0, 130'000));

    // Replacing a ticket removes its old queue node without affecting other owners.
    Tickets<std::shared_ptr<int>> queue;
    auto old = std::make_shared<int>(1);
    auto other = std::make_shared<int>(2);
    auto current = std::make_shared<int>(3);
    queue.Put(1, 10, 0, old);
    queue.Put(2, 20, 1, other);
    queue.Put(1, 11, 2, current);
    assert(old.use_count() == 1);
    assert(!queue.Take(1, 10, 3));
    queue.Expire(60'001);
    assert(other.use_count() == 1);
    assert(current.use_count() == 2);
    assert(queue.Take(1, 11, 60'001) == current);
    queue.Expire(60'002);
    queue.Put(1, 12, 60'003, current);
    queue.Drop(1);
    queue.Drop(1);
    assert(current.use_count() == 1);
    assert(!queue.Take(1, 12, 60'004));

    // No unchecked expiry timestamp addition, even at the uint64 boundary.
    queue.Put(1, 13, token - 59'999, old);
    assert(queue.Take(1, 13, token) == old);
    queue.Put(2, 14, token, other);
    assert(!queue.Take(2, 14, 0));
}
"""


@unittest.skipUnless(shutil.which("g++"), "Requires g++ with C++20")
class BlueprintTicketsTest(unittest.TestCase):
    def test_consumption_replacement_and_expiration(self):
        includes = (SRC / "server/game/RolePlay", SRC / "common", SRC / "common/Utilities")
        with tempfile.TemporaryDirectory() as work:
            tmp = Path(work)
            (tmp / "probe.cpp").write_text(PROBE, encoding="utf-8")
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            *(f"-I{path}" for path in includes), "probe.cpp", "-o", "probe"],
                           cwd=tmp, check=True)
            subprocess.run([tmp / "probe"], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
