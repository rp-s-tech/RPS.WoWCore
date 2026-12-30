"""Print one reviewed, offline import into an empty characters collection.

    python -B prepare_import.py snapshot.json approvals.json --auth-schema wow_auth --roleplay-schema wow_roleplay

Use the complete plan_import.py snapshot, without --existing. Example approvals:
    {"manifest_sha256":"<manifest.sha256>","positions":[
      {"source_key":"1:go_stock:42:400","author_guid":97,"first_item_id":100,"confirmed":true},
      {"source_key":"1:decor:21","author_guid":98,"first_item_id":500,"confirmed":true}]}

Confirm every gdecor source exactly once, reserving quantity consecutive IDs.
For GO choose a character of the stock owner. For decor confirm its original
creator even after transfer. Verify rights, approved models and dyes separately.
Legacy copies cannot be traded. Already placed GO stay with the old system.

Stop writers and verify the target server, backup and DB2 build first. Use one
fresh connection to characters with read access to auth and roleplay. Stop on
any SQL error. The transaction stays open for inspection. Commit manually only
if ready_to_commit = 1 and check_world_pilot.sql passes, otherwise roll back.
Keep old inventory paths disabled after cutover. Original balances remain intact.
"""

import argparse
import re

from plan_import import U64, fields, plan_import, read_local, uint


def approved_positions(snapshot, report, approvals):
    fields(approvals, ("manifest_sha256", "positions"))
    if approvals["manifest_sha256"] != report["manifest"]["sha256"]:
        raise ValueError("approval manifest does not match the complete plan")
    if not isinstance(approvals["positions"], list):
        raise ValueError("expected an array of approved positions")
    pending = {r["source_key"]: r for r in report["plan"] if r["kind"] == "gdecor"}
    owners = {r["guid"]: r["bnet"] for r in snapshot["characters"]}
    decor = {r["id"]: r for r in snapshot["decor"]}
    positions = []
    for approval in approvals["positions"]:
        fields(approval, ("source_key", "author_guid", "first_item_id", "confirmed"))
        key = approval["source_key"]
        if approval["confirmed"] is not True or not isinstance(key, str) or key not in pending:
            raise ValueError("unconfirmed, duplicate or unexpected source")
        row = pending.pop(key)
        first = uint(approval["first_item_id"], (1 << 63) - row["quantity"])
        author = uint(approval["author_guid"], U64)
        if "decor_id" in row:
            if author != row["author_guid"]:
                raise ValueError(f"{key}: wrong decor creator")
            owner = decor[row["decor_id"]]["owner_guid"]
            if row["state"] == "placed" and row["revision"] >= U64 - 1:
                raise ValueError(f"{key}: exhausted world revision")
        else:
            if owners.get(author) != row["bnet"]:
                raise ValueError(f"{key}: GO author does not belong to the stock owner")
            owner = author
        positions.append(dict(row, first=first, author=author, owner=owner))
    if pending:
        raise ValueError(f"missing approval for {next(iter(pending))}")
    positions.sort(key=lambda r: r["first"])
    for prev, row in zip(positions, positions[1:]):
        if prev["first"] + prev["quantity"] > row["first"]:
            raise ValueError("overlapping item ID ranges")
    return positions


def verify_source(row, auth, roleplay):
    # Count successes. A missing row or a failed statement cannot confirm a source.
    if "go_entry" in row:
        source = f"""JOIN `{roleplay}`.gameobject_collection g ON g.bnet_account_id=b.id
JOIN rps_collection_pair m ON m.goEntry=g.entry
WHERE g.entry={row['go_entry']} AND g.quantity={row['quantity']}
  AND m.version={row['pair_version']} AND m.decorEntry={row['entry']}
  AND m.fileDataId={row['file_data_id']} AND m.enabled=1
  AND NOT EXISTS (SELECT 1 FROM rps_collection_pair p WHERE p.enabled=1
      AND p.version<>m.version AND (p.goEntry=m.goEntry OR p.decorEntry=m.decorEntry))"""
    else:
        d0, d1, d2 = row["dyes"]
        source = f"""JOIN rps_world_decor d ON d.ownerGuid=c.guid
LEFT JOIN rps_world_decor_dye y ON y.id=d.id
WHERE d.id={row['decor_id']} AND d.creatorGuid={row['author']} AND d.mapId={row['map_id']}
  AND d.decorEntry={row['entry']} AND d.revision={row['revision']} AND d.removed={int(row['state'] == 'stored')}
  AND COALESCE(y.dye0,0)={d0} AND COALESCE(y.dye1,0)={d1} AND COALESCE(y.dye2,0)={d2}
  AND (d.removed=1 OR (d.layerMask>0 AND d.scale BETWEEN 0.01 AND 5
    AND ABS(d.rotX*d.rotX+d.rotY*d.rotY+d.rotZ*d.rotZ+d.rotW*d.rotW-1)<0.001))"""
    return f"""-- {row['source_key']}
SET @rps_verified = @rps_verified + EXISTS (
SELECT 1 FROM characters c
JOIN `{auth}`.account a ON a.id=c.account
JOIN `{auth}`.battlenet_accounts b ON b.id=a.battlenet_account
{source}
  AND c.guid={row['owner']} AND c.account>0 AND c.deleteDate IS NULL AND b.id={row['bnet']});"""


def copies(quantity):
    # Bound SQL size even for a million copies, without a recursive CTE limit.
    if quantity == 1:
        return "(SELECT 0 AS n) copies"
    digits = " UNION ALL ".join(f"SELECT {i} AS n" for i in range(10))
    powers = range(len(str(quantity - 1)))
    number = " + ".join(f"d{i}.n*{10**i}" for i in powers)
    tables = "\nCROSS JOIN ".join(f"({digits}) d{i}" for i in powers)
    return f"(SELECT {number} AS n FROM {tables}) copies"


def insert_source(row):
    placed = int(row["state"] == "placed")
    first = row["first"]
    d0, d1, d2 = row["dyes"]
    sql = f"""INSERT INTO rps_collection_item
  (itemId,bnetAccountId,authorGuid,origin,form,goEntry,decorEntry,pairVersion,dye0,dye1,dye2,state,sourceKey)
SELECT {first}+copies.n,{row['bnet']},{row['author']},2,1,{row.get('go_entry', 0)},{row['entry']},
       {row.get('pair_version', 0)},{d0},{d1},{d2},{placed},CONCAT('{row['source_key']}:',copies.n+1)
FROM {copies(row['quantity'])}
WHERE @rps_import_ok=1 AND copies.n<{row['quantity']};"""
    if placed:
        # Copy native FLOAT values directly. A world scene has no unit or generation.
        sql += f"""
INSERT INTO rps_collection_placement
  (itemId,placerGuid,scopeType,scopeId,unitId,generation,phaseId,layerMask,objectType,objectId,
   mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)
SELECT i.itemId,d.ownerGuid,0,d.mapId,0,0,d.phaseId,d.layerMask,1,d.id,
       d.mapId,d.posX,d.posY,d.posZ,d.rotX,d.rotY,d.rotZ,d.rotW,d.scale
FROM rps_world_decor d JOIN rps_collection_item i ON i.itemId={first} AND i.sourceKey='{row['source_key']}:1'
WHERE @rps_import_ok=1 AND d.id={row['decor_id']} AND d.removed=0 AND d.revision={row['revision']};"""
    return sql


def prepare(snapshot, approvals, auth_schema, roleplay_schema):
    if not all(re.fullmatch(r"[A-Za-z0-9_]{1,64}", name) for name in (auth_schema, roleplay_schema)):
        raise ValueError("invalid auth or roleplay schema name")
    report = plan_import(snapshot)
    if report["conflicts"]:
        raise ValueError(f"resolve plan conflicts first: {report['conflicts'][0]}")
    positions = approved_positions(snapshot, report, approvals)
    stock = sum("go_entry" in r for r in positions)
    total = sum(r["quantity"] for r in positions)
    placed = sum(r["state"] == "placed" for r in positions)
    lines = [f"-- Offline import, server {report['server_id']}, manifest {report['manifest']['sha256']}",
             f"-- {total} legacy decor copies, {placed} placed. Original sources remain unchanged.",
             "-- Fresh characters connection only. Stop on errors and roll back. Never run with old writers enabled."]
    for row in report["plan"]:
        if row["kind"] != "gdecor":
            lines.append(f"-- SKIP {row['source_key']} ({row['kind']})")
    for reason, count in report["skipped"].items():
        lines.append(f"-- SKIP {reason}: {count}")
    # An empty collection has no row to lock. All importers must lock the same
    # existing InnoDB row before the first consistent read, even if they specify
    # different server IDs, accounts or item ranges. No character is modified.
    lines.append("""START TRANSACTION;
SET @rps_import_ok=0, @rps_verified=0, @rps_anchor=NULL;
SELECT guid INTO @rps_anchor FROM characters WHERE guid>0 ORDER BY guid LIMIT 1 FOR UPDATE;""")
    lines.extend(verify_source(row, auth_schema, roleplay_schema) for row in positions)
    # Only the first full cutover can mint inventory. Even a changed manifest,
    # a different server ID or a new ID range cannot top up a used collection.
    lines.append(f"""SET @rps_import_ok = (@rps_anchor IS NOT NULL AND @rps_verified={len(positions)}
  AND NOT EXISTS (SELECT 1 FROM rps_collection_item)
  AND NOT EXISTS (SELECT 1 FROM rps_collection_placement)
  AND NOT EXISTS (SELECT 1 FROM rps_collection_grant)
  AND NOT EXISTS (SELECT 1 FROM rps_collection_receipt)
  AND (SELECT COUNT(*) FROM `{roleplay_schema}`.gameobject_collection WHERE quantity>0)={stock}
  AND (SELECT COUNT(*) FROM rps_world_decor d LEFT JOIN rps_world_decor_dye y ON y.id=d.id
       WHERE d.removed=0 OR y.dye0<>0 OR y.dye1<>0 OR y.dye2<>0)={len(positions) - stock});
SELECT @rps_verified AS verified_sources, @rps_import_ok AS preflight_ok;""")
    lines.extend(insert_source(row) for row in positions)
    lines.append(f"""SET @rps_import_ok = (@rps_import_ok=1
  AND (SELECT COUNT(*) FROM rps_collection_item)={total}
  AND (SELECT COUNT(*) FROM rps_collection_placement)={placed});
-- Transaction still open. Roll back on any error or mismatch. Check check_world_pilot.sql before manual commit.
SELECT @rps_import_ok AS ready_to_commit;""")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("snapshot")
    parser.add_argument("approvals")
    parser.add_argument("--auth-schema", required=True)
    parser.add_argument("--roleplay-schema", required=True)
    args = parser.parse_args()
    try:
        sql = prepare(read_local(args.snapshot), read_local(args.approvals), args.auth_schema, args.roleplay_schema)
    except (ValueError, OSError, RecursionError) as error:
        parser.error(str(error))
    print(sql)


if __name__ == "__main__":
    main()
