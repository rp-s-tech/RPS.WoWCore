"""Offline tests for the server collection dry run."""

import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "contrib/server_collection/plan_import.py"
spec = importlib.util.spec_from_file_location("plan_import", SCRIPT)
planner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(planner)


def snapshot():
    return {
        "server_id": 1,
        "accounts": [42],
        "characters": [{"guid": 97, "bnet": 42}, {"guid": 98, "bnet": 42}],
        "go_stock": [{"bnet": 42, "entry": 400, "quantity": 1_000_000, "favorite": True}],
        "go_placed": [{"spawn_id": 21, "bnet": 42, "entry": 400}],
        "go_spawns": [{"spawn_id": 21, "entry": 400, "author_guid": 97},
                      {"spawn_id": 22, "entry": 400, "author_guid": 97}],
        "pairs": [{"version": 3, "go_entry": 400, "decor_entry": 401, "file_data_id": 802,
                   "go_file": 802, "decor_file": 802, "enabled": True, "static_m2": True,
                   "inert": True, "compatible_pivot": True}],
        "decor": [
            {"id": 21, "creator_guid": 98, "owner_guid": 98, "entry": 401, "revision": 8, "map_id": 0,
             "removed": False, "dyes": [0, 0, 0]},
            {"id": 22, "creator_guid": 97, "owner_guid": 97, "entry": 401, "revision": 9, "map_id": 0,
             "removed": True, "dyes": [0, 91, 23]},
            {"id": 23, "creator_guid": 97, "owner_guid": 97, "entry": 401, "revision": 4, "map_id": 0,
             "removed": True, "dyes": [0, 0, 0]},
        ],
    }


class ImportPlan(unittest.TestCase):
    def blocked(self, data, reason, previous=None):
        report = planner.plan_import(data, previous)
        self.assertIn(reason, [c["reason"] for c in report["conflicts"]])
        self.assertIsNone(report["manifest"])
        self.assertEqual(report["plan"], [])

    def test_legacy_only_and_no_unmarked_or_deleted_blank_grants(self):
        report = planner.plan_import(snapshot())
        self.assertEqual(report["conflicts"], [])
        self.assertEqual(report["skipped"], {"unmarked_go": 1, "blank_tombstone": 1})
        self.assertEqual(len(report["plan"]), 4)
        items = {r["source_key"]: r for r in report["plan"]}
        self.assertTrue(all(r["origin"] == "legacy" and not r["tradable"] and r["bnet"] == 42
                            for r in report["plan"]))
        stack = items["1:go_stock:42:400"]
        self.assertEqual(stack["quantity"], 1_000_000)
        self.assertTrue(stack["favorite"])
        self.assertEqual((stack["kind"], stack["state"], stack["entry"], stack["go_entry"]),
                         ("gdecor", "stored", 401, 400))
        self.assertEqual((stack["pair_version"], stack["file_data_id"], stack["dyes"]), (3, 802, [0, 0, 0]))
        self.assertTrue(all(r["kind"] == "gdecor" for r in items.values() if r["state"] == "stored"))
        self.assertEqual(items["1:go_placed:21"]["author_guid"], 97)
        self.assertEqual(items["1:decor:21"]["author_guid"], 98)
        self.assertEqual(items["1:decor:21"]["state"], "placed")
        self.assertEqual(items["1:decor:22"]["state"], "stored")
        self.assertEqual(items["1:decor:22"]["dyes"], [0, 91, 23])

    def test_unmapped_go_remains_placed_and_zero_favorite_is_metadata_only(self):
        data = snapshot()
        del data["pairs"]
        self.blocked(data, "missing_active_decor_pair")
        data["go_stock"][0]["quantity"] = 0
        report = planner.plan_import(data)
        self.assertFalse(report["conflicts"])
        rows = {r["source_key"]: r for r in report["plan"]}
        pref = rows["1:go_stock:42:400"]
        self.assertEqual((pref["kind"], pref["state"], pref["quantity"], pref["favorite"]),
                         ("go_preference", "metadata", 0, True))
        placed = rows["1:go_placed:21"]
        self.assertEqual((placed["kind"], placed["state"], placed["entry"]), ("gobject", "placed", 400))
        self.assertEqual(planner.plan_import(data, report)["plan"], [])

    def test_disabled_incompatible_and_ambiguous_pairs_never_credit_any_stock(self):
        data = snapshot()
        pair = data["pairs"][0]
        self.blocked(dict(data, pairs=[dict(pair, enabled=False)]), "missing_active_decor_pair")
        for field in ("static_m2", "inert", "compatible_pivot", "go_file", "decor_file", "file_data_id"):
            bad = dict(pair, **{field: 803 if type(pair[field]) is int else False})
            with self.subTest(field=field):
                self.blocked(dict(data, pairs=[bad]), "incompatible_decor_pair")
        for other in (pair, dict(pair, version=4), dict(pair, go_entry=402, version=4),
                      dict(pair, decor_entry=402, version=4), dict(pair, enabled=False)):
            for catalog in ([pair, other], [other, pair]):
                with self.subTest(other=other):
                    self.blocked(dict(data, pairs=catalog), "ambiguous_decor_pair")
        older = dict(pair, version=2, enabled=False)
        self.assertEqual(planner.plan_import(dict(data, pairs=[older, pair])), planner.plan_import(data))
        for change in ({"enabled": 1}, {"version": 0}, {"go_file": None}, {"static_m2": "true"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                planner.plan_import(dict(data, pairs=[dict(pair, **change)]))

    def test_version_or_destination_change_and_replayed_old_go_report_require_reconciliation(self):
        data = snapshot()
        first = planner.plan_import(data)
        for change in ({"version": 4}, {"decor_entry": 402}, {"go_file": 1, "decor_file": 1, "file_data_id": 1}):
            self.blocked(dict(data, pairs=[dict(data["pairs"][0], **change)]), "existing_source_changed", first)
        # A previous release planned a stored GO under the same source key.
        old = next(r for r in first["plan"] if r["source_key"] == "1:go_stock:42:400")
        old.update(kind="gobject", entry=old.pop("go_entry"))
        for key in ("pair_version", "file_data_id", "dyes"):
            del old[key]
        manifest = first["manifest"]
        manifest["sources"][old["source_key"]] = planner.digest(old)
        del manifest["sha256"]
        manifest["sha256"] = planner.digest(manifest)
        self.blocked(data, "existing_source_changed", first)

    def test_interiors_require_separate_reconciliation_even_for_colored_returns(self):
        for map_id in (2783, 5001):
            for index in (0, 1):
                data = snapshot()
                data["decor"][index]["map_id"] = map_id
                self.blocked(data, "house_reconciliation_required")

    def test_transfer_keeps_original_author_but_uses_current_owners_account_and_quota(self):
        data = snapshot()
        data["accounts"].append(43)
        data["characters"].append({"guid": 99, "bnet": 43})
        for row in data["decor"]:
            row["owner_guid"] = 99
        report = planner.plan_import(data)
        self.assertFalse(report["conflicts"])
        items = {r["decor_id"]: r for r in report["plan"] if "decor_id" in r}
        self.assertEqual((items[21]["author_guid"], items[21]["placer_guid"], items[21]["bnet"]), (98, 99, 43))
        self.assertEqual((items[22]["author_guid"], items[22]["bnet"]), (97, 43))
        self.assertNotIn("placer_guid", items[22])
        self.assertEqual([q for q in report["quota"] if q["kind"] == "gdecor"],
                         [{"kind": "gdecor", "bnet": 43, "map_id": 0, "used": 1, "limit": 500}])
        del data["decor"][0]["creator_guid"]
        with self.assertRaises(ValueError):
            planner.plan_import(data)

    def test_rerun_is_order_independent_and_only_appends_new_keys(self):
        data = snapshot()
        first = planner.plan_import(data)
        data["decor"].reverse()
        self.assertEqual(first, planner.plan_import(data))
        repeat = planner.plan_import(data, first)
        self.assertEqual(repeat["plan"], [])
        self.assertEqual(repeat["skipped"]["already_imported"], 4)
        self.assertEqual(repeat["manifest"], first["manifest"])
        self.assertEqual(repeat["quota"], first["quota"])
        data["go_stock"].append({"bnet": 42, "entry": 402, "quantity": 0})
        delta = planner.plan_import(data, first["manifest"])
        self.assertEqual([r["quantity"] for r in delta["plan"]], [0])
        self.assertEqual(len(delta["manifest"]["sources"]), 5)
        self.assertEqual(planner.plan_import(data, delta)["plan"], [])

    def test_full_report_binds_server_conflicts_unique_rows_and_manifest(self):
        data = snapshot()
        first = planner.plan_import(data)
        empty_manifest = planner.plan_import(dict(data, go_stock=[], go_placed=[], decor=[]))["manifest"]
        for fields in ({"server_id": 2}, {"conflicts": [{"reason": "duplicate"}]},
                       {"manifest": empty_manifest}, {"plan": first["plan"] * 2},
                       {"plan": first["plan"][1:]},
                       {"plan": [dict(first["plan"][0], tradable=True), *first["plan"][1:]]}):
            with self.subTest(fields=fields.keys()), self.assertRaises(ValueError):
                planner.plan_import(data, dict(first, **fields))

    def test_cumulative_report_cannot_drop_or_substitute_previous_activations(self):
        data = snapshot()
        first = planner.plan_import(data)
        repeat = planner.plan_import(data, first)
        self.assertEqual(planner.plan_import(data, repeat)["plan"], [])
        empty = planner.plan_import(dict(data, go_stock=[], go_placed=[], decor=[]))
        with self.assertRaises(ValueError):
            planner.plan_import(data, dict(repeat, manifest=empty["manifest"]))
        data["go_stock"].append({"bnet": 42, "entry": 402, "quantity": 3})
        data["pairs"].append(dict(data["pairs"][0], go_entry=402, decor_entry=403))
        delta = planner.plan_import(data, repeat)
        partial = planner.plan_import(dict(data, decor=[]))
        with self.assertRaises(ValueError):
            planner.plan_import(data, dict(delta, manifest=partial["manifest"]))
        data["decor"][0]["revision"] += 1
        replacement = planner.plan_import(data)
        with self.assertRaises(ValueError):
            planner.plan_import(data, dict(delta, manifest=replacement["manifest"]))
        data["decor"].clear()
        self.blocked(data, "existing_source_missing", delta)

    def test_existing_changes_and_disappearance_never_mint_a_second_item(self):
        data = snapshot()
        first = planner.plan_import(data)
        data["go_stock"][0]["quantity"] -= 1
        self.blocked(data, "existing_source_changed", first)
        data = snapshot()
        data["decor"][0]["dyes"][1] = 15
        self.blocked(data, "existing_source_changed", first)
        data["decor"].pop(0)
        self.blocked(data, "existing_source_missing", first)

    def test_duplicate_and_orphan_sources_block_the_batch(self):
        for section in ("accounts", "characters", "go_stock", "go_placed", "go_spawns", "decor"):
            with self.subTest(section=section):
                data = snapshot()
                data[section].append(data[section][0])
                self.blocked(data, "duplicate")
        data = snapshot()
        data["go_spawns"][0]["entry"] = 401
        self.blocked(data, "entry_mismatch")
        data["go_spawns"].clear()
        self.blocked(data, "missing_spawn")
        data = snapshot()
        data["accounts"].append(43)
        data["characters"][0]["bnet"] = 43
        self.blocked(data, "unresolved_or_mismatched_author")
        data["characters"][1]["bnet"] = None
        self.blocked(data, "unresolved_decor_owner")
        data = snapshot()
        data["go_stock"].clear()
        self.blocked(data, "missing_stock_row")
        data = snapshot()
        data["accounts"].clear()
        self.blocked(data, "unknown_bnet")

    def test_quota_includes_existing_and_siblings_but_separates_maps(self):
        data = snapshot()
        data["go_placed"] = [dict(data["go_placed"][0], spawn_id=i) for i in range(1, 301)]
        data["go_spawns"] = [dict(data["go_spawns"][0], spawn_id=i, author_guid=97 + i % 2)
                             for i in range(1, 301)]
        data["decor"] = [dict(data["decor"][0], id=i, owner_guid=97 + i % 2) for i in range(1, 501)]
        data["decor"].append(dict(data["decor"][0], id=501, map_id=1))
        first = planner.plan_import(data)
        self.assertFalse(first["conflicts"])
        self.assertEqual([row["used"] for row in first["quota"]], [300, 500, 1])
        data["decor"].append(dict(data["decor"][0], id=502))
        self.blocked(data, "over_quota", first)
        data["decor"].pop()
        data["go_placed"].append(dict(data["go_placed"][0], spawn_id=301))
        data["go_spawns"].append(dict(data["go_spawns"][0], spawn_id=301))
        self.blocked(data, "over_quota", first)

    def test_strict_input_and_manifest(self):
        for value in (True, 1.0, -1, 1_000_001):
            data = snapshot()
            data["go_stock"][0]["quantity"] = value
            with self.assertRaises(ValueError):
                planner.plan_import(data)
        data = snapshot()
        data["decor"][0]["dyes"] = [1, 2]
        with self.assertRaises(ValueError):
            planner.plan_import(data)
        manifest = planner.plan_import(snapshot())["manifest"]
        with self.assertRaises(ValueError):
            planner.plan_import(dict(snapshot(), server_id=2), manifest)
        manifest["sources"].clear()
        with self.assertRaises(ValueError):
            planner.plan_import(snapshot(), manifest)
        for name in ("//server/share/data.json", "https://example.invalid/snapshot"):
            with self.assertRaises(ValueError):
                planner.read_local(name)

    def test_cli_exit_codes_and_json_roundtrip(self):
        with tempfile.TemporaryDirectory() as work:
            src = Path(work) / "snapshot.json"
            previous = Path(work) / "previous.json"

            def run(expected, *args):
                result = subprocess.run([sys.executable, "-B", SCRIPT, src, *args],
                                        check=False, capture_output=True, text=True)
                self.assertEqual(result.returncode, expected, result.stderr)
                return result.stdout

            data = snapshot()
            src.write_text(json.dumps(data), encoding="utf-8-sig")
            previous.write_text(run(0), encoding="utf-8")
            self.assertEqual(json.loads(run(0, "--existing", previous))["plan"], [])
            forged = json.loads(previous.read_text(encoding="utf-8"))
            forged["manifest"] = planner.plan_import(dict(data, go_stock=[], go_placed=[], decor=[]))["manifest"]
            previous.write_text(json.dumps(forged), encoding="utf-8")
            self.assertEqual(run(2, "--existing", previous), "")
            data["go_spawns"].clear()
            src.write_text(json.dumps(data), encoding="utf-8")
            self.assertTrue(json.loads(run(1))["conflicts"])
            src.write_text('{"accounts":[],"accounts":[]}', encoding="utf-8")
            self.assertEqual(run(2), "")


if __name__ == "__main__":
    unittest.main()
