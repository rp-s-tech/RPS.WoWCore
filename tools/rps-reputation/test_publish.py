import copy
import hashlib
import json
import unittest
from unittest.mock import MagicMock

from catalog import Rejected, activate, validate
from publish import Settings, has_permission, process_one


def graph():
    return {
        "nodes": [
            {"id": "guard", "parent": "", "name": "Стража", "base": 5, "secret": False,
             "guildId": "19", "guildInstance": "91", "guild": "Гарнизон",
             "roles": [{"id": "captain", "name": "Капитан", "rank": "Командир", "rankId": 0, "rankInstance": "29"}]},
            {"id": "intel", "parent": "guard", "name": "ШРУ", "base": 4, "secret": True,
             "guildId": "", "guildInstance": "", "guild": "",
             "roles": [{"id": "agent", "name": "Агент", "rank": "", "rankId": None, "rankInstance": ""}]},
        ],
        "rules": [
            {"id": "agents", "from": "intel", "to": "intel", "who": "agent", "whom": "*",
             "wait": 14, "known": 7, "clock": 1, "targetClock": 0, "level": 3, "base": 0, "enabled": True}
        ],
    }


def full_tree():
    data = graph()
    nodes = data["nodes"]
    for i in range(1022):
        nodes.append(dict(copy.deepcopy(nodes[1]), id=f"n{i}", name="Office", parent=nodes[-1]["id"], secret=False))
    nodes.reverse()  # Publish leaves before their ancestors.
    return data


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.data = graph()
        self.node = self.data["nodes"][0]
        self.rule = self.data["rules"][0]

    def decode(self):
        return validate(json.dumps(self.data))

    def test_strict_json(self):
        for raw in ('{"nodes":[],"nodes":[],"rules":[]}', '{}', '{"nodes":false}', '[]', 'not json'):
            with self.assertRaises(Rejected):
                validate(raw)
        self.node["since"] = 1
        with self.assertRaises(Rejected):
            self.decode()

    def test_invalid_input(self):
        for prop, value in (("id", "invalid key"), ("id", []), ("name", "a|b"), ("name", "a\x7f"),
                            ("name", "a" * 71), ("name", "\udc00"), ("secret", 0), ("base", True),
                            ("guildId", "0"), ("guildId", str(2**64)), ("guildInstance", "002"),
                            ("roles", []), ("parent", "intel"), ("parent", "missing")):
            with self.subTest(prop=prop, value=value):
                data = graph()
                data["nodes"][0][prop] = value
                with self.assertRaises(Rejected):
                    validate(json.dumps(data))

    def test_role_references_and_timers(self):
        for prop, value in (("from", "none"), ("to", {}), ("who", "captain"), ("whom", ["agent"]),
                            ("wait", -1), ("known", 36501), ("wait", 1.5), ("clock", 2),
                            ("level", 0), ("enabled", 1), ("credit", 1), ("base", 5)):
            with self.subTest(prop=prop, value=value):
                data = graph()
                data["rules"][0][prop] = value
                with self.assertRaises(Rejected):
                    validate(json.dumps(data))

    def test_role_gate_is_optional_and_strict_on_queue_and_catalog(self):
        source = self.decode()
        self.assertIs(source["nodes"][0]["roles"][0]["manualOnly"], False)
        stamped = json.loads(activate(source, None, 50))
        del stamped["nodes"][0]["roles"][0]["manualOnly"]
        legacy = validate(json.dumps(stamped), stamped=True)
        self.assertIs(legacy["nodes"][0]["roles"][0]["manualOnly"], False)
        for data, active in ((self.data, False), (stamped, True)):
            for value in (True, False):
                data["nodes"][0]["roles"][0]["manualOnly"] = value
                result = validate(json.dumps(data), stamped=active)
                self.assertIs(result["nodes"][0]["roles"][0]["manualOnly"], value)
            for bad in (0, 1, None, "false", [], {}):
                with self.subTest(value=bad, active=active), self.assertRaises(Rejected):
                    data["nodes"][0]["roles"][0]["manualOnly"] = bad
                    validate(json.dumps(data), stamped=active)

    def test_lifting_manual_gate_only_starts_observer_clock(self):
        source = self.decode()
        for node in source["nodes"]:
            del node["roles"][0]["manualOnly"]
        previous = json.loads(activate(source, None, 100))
        for now, manual, start in ((120, False, None), (150, True, None), (170, True, None),
                                  (200, False, 200), (300, False, 200), (330, True, None),
                                  (350, False, 350), (360, False, 350)):
            with self.subTest(now=now):
                for node in self.data["nodes"]:
                    node["roles"][0]["manualOnly"] = manual
                previous = validate(activate(self.decode(), previous, now), stamped=True)
                for node in previous["nodes"]:
                    role = node["roles"][0]
                    self.assertIs(role["manualOnly"], manual)
                    self.assertEqual(role.get("knowledgeSince"), start)
                    self.assertEqual(role["since"], 100)
                    self.assertEqual(node["since"], 100)
                self.assertEqual(previous["rules"][0]["since"], 100)

        # A rank binding can change separately from a manual appointment.
        self.node["roles"][0]["rankInstance"] = "33"
        rebound = validate(activate(self.decode(), previous, 410), stamped=True)
        role = rebound["nodes"][0]["roles"][0]
        self.assertEqual(role["since"], 410)
        self.assertEqual(role["knowledgeSince"], 350)

    def test_knowledge_clock_is_server_only(self):
        active = json.loads(activate(self.decode(), None, 100))
        self.node["roles"][0]["knowledgeSince"] = 100
        with self.assertRaises(Rejected):
            self.decode()
        role = active["nodes"][0]["roles"][0]
        for bad in (0, -1, True, None, "100", 100.5, 253402300800):
            with self.subTest(bad=bad), self.assertRaises(Rejected):
                role["knowledgeSince"] = bad
                validate(json.dumps(active), stamped=True)
        role.update(manualOnly=True, knowledgeSince=100)
        with self.assertRaises(Rejected):
            validate(json.dumps(active), stamped=True)

    def test_closed_branch_inheritance(self):
        self.data["nodes"][1]["secret"] = False
        self.node["secret"] = True
        self.rule.update({"from": "guard", "who": "captain"})
        with self.assertRaisesRegex(Rejected, "private_target"):
            self.decode()
        self.rule["enabled"] = False
        self.decode()
        self.rule.update({"from": "intel", "who": "*", "enabled": True})
        with self.assertRaisesRegex(Rejected, "private_target"):
            self.decode()

    def test_deep_tree_rejects_cycles_and_inherits_secrecy(self):
        self.data = full_tree()
        leaf, root = self.data["nodes"][0], self.data["nodes"][-1]
        for parent in (root["id"], leaf["id"], "missing"):
            root["parent"] = parent
            with self.subTest(parent=parent), self.assertRaisesRegex(Rejected, "invalid_tree"):
                self.decode()
        root["parent"] = ""
        self.data["rules"][0].update({"from": "guard", "who": "captain", "to": leaf["id"]})
        with self.assertRaisesRegex(Rejected, "private_target"):
            self.decode()
        self.data["nodes"][-2]["secret"] = False
        self.decode()

    def test_catalog_size_counts_utf8_bytes_before_and_after_activation(self):
        for data, stamped in ((self.data, False), (json.loads(activate(self.decode(), None, 100)), True)):
            raw = json.dumps(data, ensure_ascii=False)
            raw += " " * (4 * 1024 * 1024 - len(raw.encode("utf-8")))
            with self.subTest(stamped=stamped):
                validate(raw, stamped=stamped)
                with self.assertRaisesRegex(Rejected, "invalid_size"):
                    validate(raw + " ", stamped=stamped)

    def test_rule_limit_on_queue_and_activated_catalog(self):
        self.data = full_tree()
        self.data["rules"] = [dict(self.rule, id=f"r{i}", wait=i) for i in range(8192)]
        active = validate(activate(self.decode(), None, 100), stamped=True)
        self.assertEqual(len(active["rules"]), 8192)
        self.assertEqual(active["rules"][-1]["since"], 100)
        for data, stamped in ((self.data, False), (active, True)):
            rules = data["rules"]
            rules.append(dict(rules[0], id="extra", wait=8192))
            with self.subTest(stamped=stamped), self.assertRaisesRegex(Rejected, "invalid_catalog"):
                validate(json.dumps(data), stamped=stamped)

    def test_duplicate_active_conditions_and_distinct_steps(self):
        self.data["rules"].append(dict(self.rule, id="agents2", level=4))
        with self.assertRaisesRegex(Rejected, "duplicate_key"):
            self.decode()
        self.rule["wait"] = 30
        self.decode()

    def test_guild_and_rank_dates(self):
        previous = json.loads(activate(self.decode(), None, 100))
        self.node.update(name="Переименование", base=6)
        self.node["roles"][0]["rank"] = "Новый заголовок"
        self.rule["wait"] += 1
        current = validate(activate(self.decode(), previous, 250), stamped=True)
        self.assertEqual(current["nodes"][0]["since"], 100)
        self.assertEqual(current["nodes"][0]["roles"][0]["since"], 100)
        self.assertEqual(current["rules"][0]["since"], 250)
        self.node["roles"][0]["rankInstance"] = "100"
        changed = json.loads(activate(self.decode(), current, 300))
        self.assertEqual(changed["nodes"][0]["since"], 100)
        self.assertEqual(changed["nodes"][0]["roles"][0]["since"], 300)
        self.assertEqual(changed["rules"][0]["since"], 250)
        self.node["guildInstance"] = "111"
        changed = json.loads(activate(self.decode(), changed, 450))
        self.assertEqual(changed["nodes"][0]["since"], 450)
        self.assertEqual(changed["nodes"][0]["roles"][0]["since"], 450)

    def test_reenable_restarts_rule(self):
        snapshot = json.loads(activate(self.decode(), None, 100))
        self.rule["enabled"] = False
        snapshot = json.loads(activate(self.decode(), snapshot, 150))
        self.rule["enabled"] = True
        self.assertEqual(json.loads(activate(self.decode(), snapshot, 200))["rules"][0]["since"], 200)


class QueueTests(unittest.TestCase):
    def setUp(self):
        self.cfg = Settings(7, "auth", "chars", "prefix_")
        self.site = MagicMock()
        self.game = MagicMock()
        self.s = self.site.cursor.return_value.__enter__.return_value
        self.g = self.game.cursor.return_value.__enter__.return_value
        self.s.rowcount = self.g.rowcount = 1
        self.set_payload(graph())
        self.receipt = None
        self.latest = None
        self.link = {"bnet": 7}
        self.actor = {"security": 3}
        self.assignments = []
        self.defaults = [{"permissionId": 192}]
        self.links = [{"id": 192, "linkedId": 3093}]
        self.guild = {"guildid": 19, "guild_instance": 91, "name": "Гарнизон",
                      "rid": 0, "rname": "Командир", "rank_instance": 29}

    def set_payload(self, data):
        payload = json.dumps(data, ensure_ascii=False)
        self.job = {"id": 55, "revision": 4, "draft_revision": 9, "site_user_id": 58, "account_id": 71,
                    "payload": payload, "sha256": hashlib.sha256(payload.encode()).hexdigest()}
        self.job["snapshot_hash"] = hashlib.sha256(("7:58:71:9:4:" + self.job["sha256"]).encode()).hexdigest()

    def process(self):
        self.s.fetchone.side_effect = [self.job, self.link]
        self.g.fetchone.side_effect = [self.receipt, self.actor, self.latest, {"unix_now": 12345}]
        self.g.fetchall.side_effect = [self.assignments, self.defaults, self.links, [self.guild]]
        return process_one(self.site, self.game, self.cfg)

    def test_no_pending_jobs(self):
        self.job = None
        self.assertIsNone(self.process())
        self.g.execute.assert_not_called()
        self.site.commit.assert_not_called()

    def test_insert_and_acknowledge(self):
        self.latest = {"revision": 2, "applied_at": 200, "payload": activate(validate(self.job["payload"]), None, 200)}
        self.assertEqual(self.process(), (55, 4, "applied", "applied"))
        self.assertIn("`prefix_midnight_account_link`", self.s.execute.call_args_list[1].args[0])
        self.assertIn("ORDER BY aa.RealmID DESC", self.g.execute.call_args_list[1].args[0])
        self.assertIn("ab.id IS NULL", self.g.execute.call_args_list[1].args[0])
        sql, params = self.g.execute.call_args.args
        self.assertIn("INSERT INTO rps_reputation_catalog", sql)
        self.assertEqual(params[0:2], (7, 4))
        self.assertEqual(json.loads(params[2])["rules"][0]["since"], 200)
        self.assertEqual(params[3:], (self.job["sha256"], 55, 71, 12345))
        self.game.commit.assert_called_once()
        self.site.commit.assert_called_once()

    def test_full_catalog_survives_publication_but_extra_sibling_is_rejected(self):
        data = full_tree()
        self.set_payload(data)
        self.assertEqual(self.process()[2:], ("applied", "applied"))
        active = validate(self.g.execute.call_args.args[1][2], stamped=True)
        self.assertEqual(len(active["nodes"]), 1024)
        self.assertEqual(active["nodes"][0]["since"], 12345)
        data["nodes"].append(dict(data["nodes"][0], id="extra", name="Extra"))
        self.set_payload(data)
        self.assertEqual(self.process()[2:], ("rejected", "invalid_catalog"))
        self.game.commit.assert_called_once()
        self.game.rollback.assert_called_once()

    def test_no_grants_and_inherited_denials(self):
        for denied in (3093, 192, 1):
            self.assertFalse(has_permission(self.defaults, [{"permissionId": denied, "granted": 0}],
                                            self.links + [{"id": 1, "linkedId": 192}]))
        self.assertFalse(has_permission([], [], self.links))
        self.assertTrue(has_permission([], [{"permissionId": 3093, "granted": 1}], []))
        self.assignments.append({"permissionId": 3093, "granted": 0})
        self.assertEqual(self.process()[3], "publish_denied")
        self.game.commit.assert_not_called()

    def test_bad_link_or_realm(self):
        self.actor = {"security": 2}
        self.assertEqual(self.process()[3], "realm_access_revoked")
        self.link = None
        self.assertEqual(self.process()[3], "site_access_revoked")
        self.game.commit.assert_not_called()

    def test_changed_bindings(self):
        self.guild["rank_instance"] = 555
        self.assertEqual(self.process()[3], "rank_changed")
        self.guild["guild_instance"] = 999
        self.assertEqual(self.process()[3], "guild_changed")
        self.game.commit.assert_not_called()

    def test_wrong_digest_and_stale_catalog(self):
        self.latest = {"revision": 8}
        self.assertEqual(self.process()[3], "stale_revision")
        self.job["payload"] += " "
        self.assertEqual(self.process()[3], "checksum_mismatch")
        self.game.commit.assert_not_called()

    def test_preview_identifies_actor_and_revision(self):
        self.job["draft_revision"] -= 1
        self.assertEqual(self.process()[3], "preview_mismatch")
        self.g.execute.assert_not_called()

    def test_interrupted_ack_is_idempotent(self):
        self.site.commit.side_effect = TimeoutError
        with self.assertRaises(TimeoutError):
            self.process()
        self.game.commit.assert_called_once()
        self.site.commit.side_effect = None
        self.receipt = copy.copy(self.job)
        self.assertEqual(self.process()[3], "already_applied")
        self.receipt["account_id"] = 12
        self.assertEqual(self.process()[3], "receipt_conflict")
        self.assertEqual(sum("INSERT INTO" in call.args[0] for call in self.g.execute.call_args_list), 1)

    def test_no_affected_rows_and_db_failure_are_not_rejections(self):
        self.g.rowcount = 0
        with self.assertRaises(RuntimeError):
            self.process()
        self.g.execute.side_effect = TimeoutError
        with self.assertRaises(TimeoutError):
            self.process()
        self.game.commit.assert_not_called()
        self.site.commit.assert_not_called()

    def test_unsafe_database_identifier(self):
        with self.assertRaises(ValueError):
            Settings(1, "auth", "chars", "bad-prefix")


if __name__ == "__main__":
    unittest.main()
