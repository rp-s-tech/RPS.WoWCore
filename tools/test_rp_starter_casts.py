"""Verify the world updates on synthetic starter rows, without a running realm."""

import sqlite3
import unittest
from pathlib import Path


WORLD = Path(__file__).resolve().parents[1] / "sql/custom/world"
UNDEAD = (16, 925, 0, 73523)
GNOMES = [(64, mask, 0, 80653) for mask in (1, 4, 8, 16, 128, 256, 512)]


class StarterCasts(unittest.TestCase):
    def test_only_normal_rp_intros_removed(self):
        controls = [
            (16, 925, 1, 73523), (16, 32, 0, 73523), (16, 925, 0, 123),
            (64, 1, 1, 80653), (64, 32, 0, 80653), (64, 1, 0, 86298),
            (0, 0, 0, 73523), (80, 1, 0, 80653), (64, 925, 0, 80653),
        ]
        db = sqlite3.connect(":memory:")
        self.addCleanup(db.close)
        db.execute("CREATE TABLE playercreateinfo_cast_spell "
                   "(raceMask INTEGER, classMask INTEGER, createMode INTEGER, spell INTEGER)")
        db.executemany("INSERT INTO playercreateinfo_cast_spell VALUES (?, ?, ?, ?)",
                       controls + [UNDEAD] + GNOMES)
        for migration, expected in (
            ("2026_12_18_00_rp_undead_start.sql", controls + GNOMES),
            ("2026_12_18_01_rp_gnome_start.sql", controls),
        ):
            for attempt in range(2):
                with self.subTest(migration=migration, attempt=attempt):
                    db.execute((WORLD / migration).read_text(encoding="utf-8"))
                    self.assertCountEqual(db.execute("SELECT * FROM playercreateinfo_cast_spell"), expected)


if __name__ == "__main__":
    unittest.main()
