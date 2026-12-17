"""Validate a reputation publication and derive authoritative activation dates."""

import json
import re


MAX_BYTES = 4 * 1024 * 1024
MAX_TIME = 253402300799
KEY = re.compile(r"[A-Za-z0-9_-]{1,48}")
INVALID_TEXT = re.compile(r"[\x00-\x1f\x7f-\x9f\ud800-\udfff|<>]")
CONDITIONS = ("from", "to", "who", "whom", "wait", "known", "clock", "targetClock", "credit")


class Rejected(Exception):
    """Permanent refusal. Only fixed result codes may reach the queue."""


def require(ok, code="invalid_catalog"):
    if not ok:
        raise Rejected(code)


def unique_fields(pairs):
    row = dict(pairs)
    require(len(row) == len(pairs))
    return row


def check_fields(value, keys, stamped):
    names = set(keys.split())
    if stamped:
        names.add("since")
    require(type(value) is dict and value.keys() == names)
    if stamped:
        integer(value["since"], 1, MAX_TIME)


def integer(value, low, high):
    require(type(value) is int and low <= value <= high)


def unique(seen, value):
    require(value not in seen, "duplicate_key")
    seen.add(value)


def identifier(value):
    require(type(value) is str and KEY.fullmatch(value))


def instance(value):
    require(type(value) is str and re.fullmatch(r"[1-9][0-9]{0,19}", value)
            and int(value) < 2 ** 64, "invalid_instance")


def label(value):
    require(type(value) is str and len(value) <= 70 and value.strip(" ")
            and not INVALID_TEXT.search(value), "invalid_label")
    return value.strip(" ").lower()


def validate(raw, *, stamped=False):
    """Queue format mirrors ReputationGraph::encode(..., true). No layout or client timestamps."""
    require(type(raw) is str and len(raw.encode("utf-8")) <= MAX_BYTES, "invalid_size")
    try:
        graph = json.loads(raw, object_pairs_hook=unique_fields)
    except (ValueError, RecursionError):
        raise Rejected("invalid_json") from None
    check_fields(graph, "nodes rules", False)
    require(type(graph["nodes"]) is list and 1 <= len(graph["nodes"]) <= 1024)
    require(type(graph["rules"]) is list and len(graph["rules"]) <= 8192)
    nodes, roles = {}, {}
    siblings, guilds, guild_instances, rank_instances = set(), set(), set(), set()
    for node in graph["nodes"]:
        check_fields(node, "id name parent guild guildId guildInstance secret base roles", stamped)
        key = node["id"]
        identifier(key)
        require(key not in nodes and type(node["secret"]) is bool)
        nodes[key] = node
        if node["parent"] != "":
            identifier(node["parent"])
        unique(siblings, (node["parent"], label(node["name"])))
        integer(node["base"], 0, 8)
        if node["guildId"] == "":
            require(node["guildInstance"] == node["guild"] == "")
        else:
            label(node["guild"])
            instance(node["guildId"])
            instance(node["guildInstance"])
            unique(guilds, node["guildId"])
            unique(guild_instances, node["guildInstance"])
        require(type(node["roles"]) is list and 1 <= len(node["roles"]) <= 64)
        roles[key], names, ranks = set(), set(), set()
        for role in node["roles"]:
            require(type(role) is dict)
            require(type(role.setdefault("manualOnly", False)) is bool)
            fields = "id name rank rankId rankInstance manualOnly"
            if stamped and "knowledgeSince" in role:
                require(not role["manualOnly"])
                integer(role["knowledgeSince"], 1, MAX_TIME)
                fields += " knowledgeSince"
            check_fields(role, fields, stamped)
            identifier(role["id"])
            unique(roles[key], role["id"])
            unique(names, label(role["name"]))
            if role["rankId"] is None:
                require(role["rankInstance"] == role["rank"] == "")
            else:
                require(node["guildId"] != "")
                label(role["rank"])
                integer(role["rankId"], 0, 255)
                instance(role["rankInstance"])
                unique(ranks, role["rankId"])
                unique(rank_instances, role["rankInstance"])

    secret = set()
    for node_id in nodes:
        seen = set()
        cursor = node_id
        while cursor:
            require(cursor in nodes and cursor not in seen, "invalid_tree")
            seen.add(cursor)
            if nodes[cursor]["secret"]:
                secret.add(node_id)
            cursor = nodes[cursor]["parent"]

    active, ids = set(), set()
    for rule in graph["rules"]:
        require(type(rule) is dict)
        rule.setdefault("credit", False)
        check_fields(rule, "id from to who whom wait known clock targetClock level base enabled credit", stamped)
        identifier(rule["id"])
        unique(ids, rule["id"])
        require(type(rule["enabled"]) is bool and type(rule["credit"]) is bool)
        for side, field in (("from", "who"), ("to", "whom")):
            org, role = rule[side], rule[field]
            identifier(org)
            require(org in roles and type(role) is str and (role == "*" or role in roles[org]), "bad_reference")
        for field in ("wait", "known"):
            integer(rule[field], 0, 36500)
        for field in ("clock", "targetClock"):
            integer(rule[field], 0, 1)
        integer(rule["level"], 1, 4)
        integer(rule["base"], 0, 8)
        if not rule["enabled"]:
            continue
        source, target = rule["from"], rule["to"]
        if target in secret:
            require(source == target and rule["who"] != "*", "private_target")
        if source in secret or target in secret:
            require(not rule["base"], "private_rating")
        unique(active, tuple(rule[k] for k in CONDITIONS))
    return graph


def activate(graph, previous, now):
    """Apply server dates; cosmetic edits do not restart a membership or rank clock."""
    old_nodes = {n["id"]: n for n in previous["nodes"]} if previous else {}
    old_rules = {r["id"]: r for r in previous["rules"]} if previous else {}
    for node in graph["nodes"]:
        old = old_nodes.get(node["id"])
        same = old and all(node[k] == old[k] for k in ("guildId", "guildInstance"))
        node["since"] = old["since"] if same else now
        old_roles = {r["id"]: r for r in old["roles"]} if old else {}
        for role in node["roles"]:
            was = old_roles.get(role["id"])
            unchanged = same and was and all(role[k] == was[k] for k in ("rankId", "rankInstance"))
            role["since"] = was["since"] if unchanged else now
            # Lifting a manual gate starts the observer's clock, never the target's.
            # Keep that bound across rebindings because direct appointments can persist.
            if was and not role.get("manualOnly", False):
                if was.get("manualOnly", False):
                    role["knowledgeSince"] = now
                elif "knowledgeSince" in was:
                    role["knowledgeSince"] = was["knowledgeSince"]
    for rule in graph["rules"]:
        old = old_rules.get(rule["id"])
        rule["since"] = old["since"] if old and all(old[k] == v for k, v in rule.items()) else now
    payload = json.dumps(graph, ensure_ascii=False, separators=(",", ":"))
    require(len(payload.encode("utf-8")) <= MAX_BYTES, "activated_catalog_too_large")
    return payload
