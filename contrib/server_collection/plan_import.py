"""Offline review of one complete server snapshot. No SQL, credentials or writes.

    python -B plan_import.py snapshot.json [--existing previous.json]

Snapshot (all arrays required except pairs):
    server_id: positive integer
    accounts: [bnet, ...]
    characters: [{guid, bnet}]
    go_stock: [{bnet, entry, quantity, favorite?}]
    go_placed: [{spawn_id, bnet, entry}]                 # collection marks
    go_spawns: [{spawn_id, entry, author_guid}]           # world + author
    decor: [{id, creator_guid, owner_guid, entry, map_id, revision, removed, dyes:[0,0,0]}]
    pairs: [{version, go_entry, decor_entry, file_data_id, go_file, decor_file,
             enabled, static_m2, inert, compatible_pivot}]

Use JSON integers, boolean flags and null for unresolved character links.
Supply the complete server-approved pair catalog with resolved model facts.
Only one active mapping in both directions may normalize a positive GO stack.
The output keeps its original source key, pins the mapping and stores decor.
Zero stacks are preference metadata only. Unmapped placed GO stay in place.
House interiors require separate reconciliation with their address and owner.
The creator stays the author after transfer. Only the current owner determines
the Battle.net account and, for active placements, the placer and map quota.
Supply only a previously reconciled manifest (or full report) as --existing.
The manifest fingerprints normalized inventory, not proof of an applied import.
Exit 0 for a clean plan, 1 for conflicts (no manifest), 2 for invalid input.
"""

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import stat
import sys


GO_LIMIT = 300
DECOR_LIMIT = 500
U32 = (1 << 32) - 1
U64 = (1 << 64) - 1


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def unique_fields(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate JSON field {key!r}")
        obj[key] = value
    return obj


def read_local(filename):
    # Refuse UNC/device names before touching the filesystem, including mapped network drives.
    if filename.startswith(("//", "\\\\")) or "://" in filename:
        raise ValueError("expected a local JSON file")
    path = Path(filename).absolute()
    if os.name == "nt":
        import ctypes
        if len(path.drive) != 2 or ctypes.windll.kernel32.GetDriveTypeW(path.anchor) not in (2, 3, 5, 6):
            raise ValueError("expected a local drive")
    for part in [*reversed(path.parents), path]:
        mode = part.lstat()
        if stat.S_ISLNK(mode.st_mode) or getattr(mode, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError("use a direct local path without links")
    if not stat.S_ISREG(mode.st_mode):
        raise ValueError("expected a regular file")
    with path.open(encoding="utf-8-sig") as src:
        return json.load(src, object_pairs_hook=unique_fields)


def uint(value, maximum=U32, minimum=1):
    if type(value) is not int or not minimum <= value <= maximum:
        raise ValueError(f"expected integer in [{minimum}, {maximum}], got {value!r}")
    return value


def fields(row, required, optional=()):
    if not isinstance(row, dict) or not set(required) <= row.keys() <= set(required).union(optional):
        raise ValueError(f"expected fields {required}, optional {optional}")


def previous_hashes(report, server_id):
    if report is None:
        return {}
    if not isinstance(report, dict):
        raise ValueError("expected a manifest or complete report")
    manifest = report.get("manifest", report)
    fields(manifest, ("version", "server_id", "sources", "sha256"))
    if uint(manifest["version"]) != 1 or uint(manifest["server_id"]) != server_id:
        raise ValueError("manifest version or server mismatch")
    if digest({k: v for k, v in manifest.items() if k != "sha256"}) != manifest["sha256"]:
        raise ValueError("manifest checksum mismatch")
    sources = manifest["sources"]
    if not isinstance(sources, dict) or not all(
        isinstance(k, str) and k.startswith(f"{server_id}:") and isinstance(v, str) and len(v) == 64
        and all(c in "0123456789abcdef" for c in v) for k, v in sources.items()
    ):
        raise ValueError("invalid source fingerprints")
    if "manifest" in report:
        fields(report, ("server_id", "plan", "manifest", "conflicts", "skipped", "quota", "prior_sources_sha256"))
        if uint(report["server_id"]) != server_id or report["conflicts"] != []:
            raise ValueError("conflicted report or server mismatch")
        if not isinstance(report["plan"], list) or not isinstance(report["skipped"], dict):
            raise ValueError("invalid plan or skipped counts")
        # A delta lists only new rows. The rest of the cumulative manifest must
        # exactly match the previously reconciled source set, even on a no-op run.
        prior = sources.copy()
        for row in report["plan"]:
            key = row.get("source_key") if isinstance(row, dict) else None
            if not isinstance(key, str) or prior.pop(key, None) != digest(row):
                raise ValueError("duplicate or inconsistent plan source")
        if (len(prior) != uint(report["skipped"].get("already_imported", 0), U64, 0)
                or digest(prior) != report["prior_sources_sha256"]):
            raise ValueError("inconsistent cumulative sources")
    return sources


def stock_pairs(rows):
    """Unversioned old balances must never pick the first (or newest) match."""
    identifiers = ("version", "go_entry", "decor_entry", "file_data_id", "go_file", "decor_file")
    checks = ("static_m2", "inert", "compatible_pivot")
    version_go = Counter()
    version_decor = Counter()
    active_go = Counter()
    active_decor = Counter()
    active = {}
    for pair in rows:
        fields(pair, (*identifiers, "enabled", *checks))
        for field in identifiers:
            uint(pair[field])
        if any(type(pair[field]) is not bool for field in ("enabled", *checks)):
            raise ValueError("pair approvals must be booleans")
        version, go, decor = pair["version"], pair["go_entry"], pair["decor_entry"]
        # The registry requires uniqueness even for disabled rows of this version.
        version_go[version, go] += 1
        version_decor[version, decor] += 1
        if pair["enabled"]:
            active_go[go] += 1
            active_decor[decor] += 1
            active[go] = pair

    approved, denied = {}, {}
    for go, pair in active.items():
        version, decor = pair["version"], pair["decor_entry"]
        if (active_go[go] != 1 or active_decor[decor] != 1
                or version_go[version, go] != 1 or version_decor[version, decor] != 1):
            denied[go] = "ambiguous_decor_pair"
        elif not all(pair[field] for field in checks) or not (
                pair["go_file"] == pair["file_data_id"] == pair["decor_file"]):
            denied[go] = "incompatible_decor_pair"
        else:
            approved[go] = pair
    return approved, denied


def plan_import(snapshot, existing=None):
    sections = ("accounts", "characters", "go_stock", "go_placed", "go_spawns", "decor")
    fields(snapshot, ("server_id", *sections), ("pairs",))
    if any(not isinstance(snapshot.get(name, []), list) for name in (*sections, "pairs")):
        raise ValueError("expected arrays for all snapshot sections")
    server_id = uint(snapshot["server_id"])
    previous = previous_hashes(existing, server_id)
    pairs, denied = stock_pairs(snapshot.get("pairs", []))
    conflicts = []
    skipped = Counter()
    rows = {}

    def reject(key, reason, **details):
        conflicts.append(dict(source_key=key, reason=reason, **details))

    def index(name, ids, required, optional=()):
        # Quarantine every copy, even if the first row looked valid.
        unique = {}
        duplicates = set()
        for row in snapshot[name]:
            if name == "accounts":
                row = {"bnet": row}
            fields(row, required, optional)
            identity = tuple(uint(row[field], limit) for field, limit in ids)
            if identity in unique:
                duplicates.add(identity)
            else:
                unique[identity] = row
        for identity in duplicates:
            del unique[identity]
            reject(":".join(map(str, (server_id, name, *identity))), "duplicate")
        return unique

    accounts = index("accounts", (("bnet", U32),), ("bnet",))
    characters = index("characters", (("guid", U64),), ("guid", "bnet"))
    owners = {}
    for (guid,), row in characters.items():
        if row["bnet"] is not None and (uint(row["bnet"]),) in accounts:
            owners[guid] = row["bnet"]

    stock = index("go_stock", (("bnet", U32), ("entry", U32)), ("bnet", "entry", "quantity"), ("favorite",))
    marks = index("go_placed", (("spawn_id", U64),), ("spawn_id", "bnet", "entry"))
    spawns = index("go_spawns", (("spawn_id", U64),), ("spawn_id", "entry", "author_guid"))
    decor = index("decor", (("id", (1 << 47) - 1),),
                  ("id", "creator_guid", "owner_guid", "entry", "map_id", "revision", "removed", "dyes"))

    def add(key, kind, state, bnet, entry, quantity=1, **metadata):
        # No source proves paid ownership. Neither previews nor staff spawns create trade rights.
        rows[key] = dict(source_key=key, kind=kind, state=state, bnet=bnet, entry=entry,
                         quantity=quantity, origin="legacy", tradable=False, **metadata)

    for (bnet, entry), row in stock.items():
        key = f"{server_id}:go_stock:{bnet}:{entry}"
        quantity = uint(row["quantity"], 1_000_000, 0)
        favorite = row.get("favorite", False)
        if type(favorite) is not bool:
            raise ValueError("favorite must be boolean")
        if (bnet,) not in accounts:
            reject(key, "unknown_bnet")
            continue
        # Keep the anti-regrant marker and favorite without materializing a copy.
        if not quantity:
            add(key, "go_preference", "metadata", bnet, entry, 0, favorite=favorite)
            continue
        pair = pairs.get(entry)
        if pair is None:
            reject(key, denied.get(entry, "missing_active_decor_pair"), quantity=quantity)
            continue
        # One source and quantity, never a GO credit alongside a decor credit.
        add(key, "gdecor", "stored", bnet, pair["decor_entry"], quantity, favorite=favorite,
            go_entry=entry, pair_version=pair["version"], file_data_id=pair["file_data_id"], dyes=[0, 0, 0])

    go_counts = Counter()
    decor_counts = Counter()
    for (spawn_id,), mark in marks.items():
        key = f"{server_id}:go_placed:{spawn_id}"
        bnet, entry = uint(mark["bnet"]), uint(mark["entry"])
        spawn = spawns.get((spawn_id,))
        if spawn is None:
            reject(key, "missing_spawn")
        elif uint(spawn["entry"]) != entry:
            reject(key, "entry_mismatch")
        elif spawn["author_guid"] is None or owners.get(uint(spawn["author_guid"], U64)) != bnet:
            reject(key, "unresolved_or_mismatched_author")
        elif (bnet, entry) not in stock:
            reject(key, "missing_stock_row")
        else:
            add(key, "gobject", "placed", bnet, entry, spawn_id=spawn_id, author_guid=spawn["author_guid"])
            go_counts[bnet] += 1
    skipped["unmarked_go"] = len(spawns.keys() - marks.keys())

    for (decor_id,), row in decor.items():
        key = f"{server_id}:decor:{decor_id}"
        entry = uint(row["entry"])
        creator = uint(row["creator_guid"], U64)
        revision = uint(row["revision"], U64)
        map_id = uint(row["map_id"], U32, 0)
        removed = row["removed"]
        if type(removed) is not bool or not isinstance(row["dyes"], list) or len(row["dyes"]) != 3:
            raise ValueError("decor requires boolean removed and three dye channels")
        dyes = [uint(i, U32, 0) for i in row["dyes"]]
        if removed and not any(dyes):
            skipped["blank_tombstone"] += 1
            continue
        if map_id in (2783, 5001):
            reject(key, "house_reconciliation_required")
            continue
        guid = row["owner_guid"]
        if guid is None or uint(guid, U64) not in owners:
            reject(key, "unresolved_decor_owner")
            continue
        bnet = owners[guid]
        add(key, "gdecor", "stored" if removed else "placed", bnet, entry,
            decor_id=decor_id, revision=revision, dyes=dyes, author_guid=creator, map_id=map_id)
        if not removed:
            rows[key]["placer_guid"] = guid
            decor_counts[bnet, map_id] += 1

    # Quotas include already imported placements, across all characters of a Battle.net account.
    quota = []
    for bnet, used in sorted(go_counts.items()):
        quota.append(dict(kind="gobject", bnet=bnet, used=used, limit=GO_LIMIT))
        if used > GO_LIMIT:
            reject(f"{server_id}:go_quota:{bnet}", "over_quota", used=used, limit=GO_LIMIT)
    for (bnet, map_id), used in sorted(decor_counts.items()):
        quota.append(dict(kind="gdecor", bnet=bnet, map_id=map_id, used=used, limit=DECOR_LIMIT))
        if used > DECOR_LIMIT:
            reject(f"{server_id}:decor_quota:{bnet}:{map_id}", "over_quota", used=used, limit=DECOR_LIMIT)

    sources = {key: digest(rows[key]) for key in sorted(rows)}
    for key, old in previous.items():
        if key not in sources:
            reject(key, "existing_source_missing", previous=old)
        elif sources[key] != old:
            reject(key, "existing_source_changed", previous=old, incoming=sources[key])
        else:
            skipped["already_imported"] += 1

    manifest = {"version": 1, "server_id": server_id, "sources": sources}
    manifest["sha256"] = digest(manifest)
    # Fail the entire batch closed. In particular, never pick an arbitrary winner over quota.
    return {
        "server_id": server_id,
        "prior_sources_sha256": digest(previous),
        "plan": [] if conflicts else [rows[k] for k in sources if k not in previous],
        "manifest": None if conflicts else manifest,
        "conflicts": sorted(conflicts, key=lambda x: (x["source_key"], x["reason"])),
        "skipped": dict(skipped),
        "quota": quota,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("snapshot")
    parser.add_argument("--existing")
    args = parser.parse_args()
    try:
        existing = read_local(args.existing) if args.existing is not None else None
        if args.existing is not None and existing is None:
            raise ValueError("expected an existing manifest")
        report = plan_import(read_local(args.snapshot), existing)
    except (ValueError, OSError, RecursionError) as error:
        parser.error(str(error))
    json.dump(report, sys.stdout, indent=2, sort_keys=True)
    print()
    return int(bool(report["conflicts"]))


if __name__ == "__main__":
    sys.exit(main())
