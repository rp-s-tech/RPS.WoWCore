"""Offline contract of prepare_pairs.py. No database or server is required."""

import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

if __package__:
    from .test_server_collection_import import snapshot
else:
    from test_server_collection_import import snapshot


SCRIPT = Path(__file__).resolve().parents[1] / "contrib/server_collection/prepare_pairs.py"


def generate_pairs(pairs, confirmed=True, dialect=None):
    with tempfile.TemporaryDirectory() as work:
        review = Path(work) / "review.json"
        review.write_text(json.dumps(dict(confirmed=confirmed, pairs=pairs)), encoding="utf-8")
        command = [sys.executable, "-B", SCRIPT, review]
        if dialect is not None:
            command.extend(["--dialect", dialect])
        return subprocess.run(command, capture_output=True, text=True, timeout=30)


class PairSeed(unittest.TestCase):
    def setUp(self):
        self.pair = snapshot()["pairs"][0]
        self.other = dict(self.pair, version=2, go_entry=900, decor_entry=800,
                          file_data_id=700, go_file=700, decor_file=700)

    def test_seed_keeps_exact_ids_and_order_across_versions(self):
        maximum = (1 << 32) - 1
        upper = dict(self.pair, version=maximum, go_entry=maximum, decor_entry=maximum - 1,
                     file_data_id=maximum - 2, go_file=maximum - 2, decor_file=maximum - 2)
        pairs = [self.other, upper, self.pair]
        result = generate_pairs(pairs)
        self.assertEqual(result.returncode, 0, result.stderr)
        reordered = generate_pairs(pairs[::-1])
        self.assertEqual(reordered.returncode, 0, reordered.stderr)
        self.assertEqual(result.stdout, reordered.stdout)
        rows = [tuple(map(int, row.split(","))) for row in re.findall(r"\bROW\(([^)]+)\)", result.stdout)]
        self.assertEqual(rows, [(3, 400, 401, 802, 1), (2, 900, 800, 700, 1),
                                (maximum, maximum, maximum - 1, maximum - 2, 1)])
        self.assertRegex(result.stdout, r"ROW_COUNT\(\)\s*=\s*3\s+AS ready_to_commit")
        self.assertEqual(generate_pairs(pairs, dialect="mysql").stdout, result.stdout)
        self.assertEqual(self.mariadb_rows(pairs), rows)

    def mariadb_rows(self, pairs):
        run = generate_pairs(pairs, dialect="mariadb")
        self.assertEqual(run.returncode, 0, run.stderr)
        # Check all statements, including the guard on every write. Even a
        # disjoint second seed must remain a no-op on an occupied registry.
        commands = [s.strip() for s in re.sub(r"(?m)^--.*$", "", run.stdout).split(";") if s.strip()]
        self.assertEqual(commands[:3], [
            "START TRANSACTION", "SET @rps_pairs_ok=0",
            "SELECT COUNT(*)=0 INTO @rps_pairs_ok FROM rps_collection_pair FOR UPDATE",
        ])
        self.assertEqual(len(commands), 3 + 2 * ((len(pairs) + 249) // 250))
        rows = []
        for i in range(3, len(commands), 2):
            batch = re.fullmatch(
                r"INSERT INTO rps_collection_pair \(version,goEntry,decorEntry,fileDataId,enabled\)\s+"
                r"SELECT v,g,d,f,e FROM \(\s*(.*?)\s*\) AS approved WHERE @rps_pairs_ok=1", commands[i], re.S)
            self.assertIsNotNone(batch)
            selects = batch[1].split("\nUNION ALL\n")
            self.assertLessEqual(len(selects), 250)
            for select in selects:
                row = re.fullmatch(r"SELECT (\d+) AS v,(\d+) AS g,(\d+) AS d,(\d+) AS f,(1) AS e", select)
                self.assertIsNotNone(row, select)
                rows.append(tuple(map(int, row.groups())))
            check = f"@rps_pairs_ok=1 AND ROW_COUNT()={len(selects)}"
            if i + 2 < len(commands):
                self.assertEqual(commands[i + 1], f"SET @rps_pairs_ok=({check})")
            else:
                self.assertEqual(commands[i + 1], f"SELECT {check} AS ready_to_commit")
        return rows

    def test_mariadb_guards_the_empty_registry_and_all_batch_boundaries(self):
        for count in (1, 250, 251, 1500):
            with self.subTest(count=count):
                pairs = [dict(self.pair, go_entry=n, decor_entry=n + 2000) for n in range(1, count + 1)]
                self.assertEqual(self.mariadb_rows(pairs[::-1]),
                                 [(3, n, n + 2000, 802, 1) for n in range(1, count + 1)])

    def test_mariadb_validates_the_complete_review_before_printing_the_first_batch(self):
        pairs = [dict(self.pair, go_entry=n, decor_entry=n + 2000) for n in range(1, 252)]
        for last in (dict(pairs[-1], inert=False), dict(pairs[-1], go_entry=1), dict(pairs[-1], decor_entry=2001)):
            with self.subTest(last=last):
                run = generate_pairs(pairs[:-1] + [last], dialect="mariadb")
                self.assertEqual(run.returncode, 2, run.stderr)
                self.assertEqual(run.stdout, "")
        for dialect, confirmed in (("mariadb", False), ("unsupported", True)):
            run = generate_pairs(pairs, confirmed, dialect)
            self.assertEqual(run.returncode, 2, run.stderr)
            self.assertEqual(run.stdout, "")

    def test_partial_approval_never_emits_a_subset(self):
        for change in (dict(enabled=False), dict(static_m2=False), dict(compatible_pivot=False),
                       dict(decor_file=701), dict(go_entry=self.pair["go_entry"]),
                       dict(decor_entry=self.pair["decor_entry"]), dict(enabled=1), dict(extra=True),
                       dict(version=True), dict(go_entry=1 << 32), dict(decor_entry=0)):
            with self.subTest(change=change):
                result = generate_pairs([self.pair, dict(self.other, **change)])
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, "")

    def test_review_needs_boolean_confirmation_and_an_array(self):
        for rows, confirmed in (([self.pair], 1), ([self.pair], "true"), ([self.pair], None),
                                (self.pair, True), ([self.pair, self.pair], True)):
            with self.subTest(rows=rows, confirmed=confirmed):
                result = generate_pairs(rows, confirmed)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, "")


if __name__ == "__main__":
    unittest.main()
