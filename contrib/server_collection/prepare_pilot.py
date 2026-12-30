"""Print review SQL for one explicitly approved pilot decor copy. No database connection.

    python -B prepare_pilot.py pilot.json --auth-schema wow_auth
    python -B prepare_pilot.py pilot.json --auth-schema wow_auth --verify-stored

Example local JSON (illustrative IDs only):
    {"eventId":"qa-42-1","confirmed":true,"bnetAccountId":42,"authorGuid":97,
     "itemId":17001,"decorEntry":401,"dyes":[0,91,23]}

Use the stable event ID from the approval record, unique per copy. Confirmation
is an operator assertion. Verify approval, decor and dye compatibility against
the target build separately. Use only on an isolated, stopped pilot realm with
the collection migration installed and auth on the same database server.
Select the characters schema and review the preflight before any manual write.
On conflict or changed data reconcile the original event, never mint a new ID.
"""

import argparse
import re

from plan_import import U64, fields, read_local, uint


def prepare(event, auth_schema, *, verify_stored=False):
    if not re.fullmatch(r"[A-Za-z0-9_]{1,64}", auth_schema):
        raise ValueError("invalid auth schema name")
    fields(event, ("eventId", "confirmed", "bnetAccountId", "authorGuid", "itemId", "decorEntry", "dyes"))
    if event["confirmed"] is not True:
        raise ValueError("expected an explicitly confirmed event")
    key = event["eventId"]
    if not isinstance(key, str) or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,63}", key):
        raise ValueError("expected a stable lowercase event ID of up to 64 ASCII characters")
    bnet = uint(event["bnetAccountId"])
    author = uint(event["authorGuid"], U64)
    item = uint(event["itemId"], (1 << 63) - 1)
    decor = uint(event["decorEntry"])
    if not isinstance(event["dyes"], list) or len(event["dyes"]) != 3:
        raise ValueError("expected three dye channels")
    d0, d1, d2 = (uint(value, minimum=0) for value in event["dyes"])

    # The source identifies the event alone. A corrected payload cannot grant another copy.
    source = f"X'{('pilot:' + key).encode('ascii').hex()}'"
    owner = f"""FROM characters c
JOIN `{auth_schema}`.account a ON a.id = c.account
JOIN `{auth_schema}`.battlenet_accounts b ON b.id = a.battlenet_account"""
    match = f"c.guid = {author} AND c.deleteDate IS NULL AND c.account > 0 AND b.id = {bnet}"
    if verify_stored:
        # Compare the approved copy after a round trip, even when no placement
        # survives to serve as a dye reference. Its revision may have advanced.
        return f"""SELECT {item} AS expected_item, CASE
  WHEN NOT EXISTS (SELECT 1 {owner} WHERE {match}) THEN 'owner_mismatch'
  WHEN i.itemId IS NULL THEN 'missing'
  WHEN i.sourceKey <> {source} OR i.origin <> 0 OR i.bnetAccountId <> {bnet}
    OR i.authorGuid <> {author} OR i.decorEntry <> {decor} THEN 'identity_mismatch'
  WHEN i.state <> 0 OR i.form <> 1 OR EXISTS (
    SELECT 1 FROM rps_collection_placement p WHERE p.itemId = i.itemId) THEN 'not_stored'
  WHEN i.dye0 <> {d0} OR i.dye1 <> {d1} OR i.dye2 <> {d2} THEN 'dye_mismatch'
  ELSE 'stored'
END AS pilot_check, i.revision, i.dye0, i.dye1, i.dye2
FROM (SELECT {item} AS itemId) expected
LEFT JOIN rps_collection_item i ON i.itemId = expected.itemId;"""
    occupied = f"i.itemId = {item} OR i.sourceKey = {source}"
    return f"""-- Characters schema, offline pilot only. Approved event pilot:{key}
-- Review this SELECT first. Only 'ready' permits a new copy.
SELECT CASE
  WHEN NOT EXISTS (SELECT 1 {owner}
    WHERE {match}) THEN 'owner_mismatch'
  WHEN EXISTS (SELECT 1 FROM rps_collection_item i
    WHERE i.itemId = {item} AND i.sourceKey = {source} AND i.bnetAccountId = {bnet}
      AND i.authorGuid = {author} AND i.origin = 0 AND i.form = 1 AND i.decorEntry = {decor}
      AND i.goEntry = 0 AND i.pairVersion = 0 AND i.state = 0 AND i.revision = 1
      AND i.dye0 = {d0} AND i.dye1 = {d1} AND i.dye2 = {d2}) THEN 'already_present'
  WHEN EXISTS (SELECT 1 FROM rps_collection_item i WHERE {occupied}) THEN 'conflict_or_changed'
  ELSE 'ready'
END AS pilot_preflight;

-- Recheck both ownership and uniqueness in the only write. Never reset an existing row.
INSERT INTO rps_collection_item
  (itemId, bnetAccountId, authorGuid, origin, form, decorEntry, dye0, dye1, dye2, state, sourceKey)
SELECT {item}, b.id, c.guid, 0, 1, {decor}, {d0}, {d1}, {d2}, 0, {source}
{owner}
LEFT JOIN rps_collection_item i ON ({occupied})
WHERE {match} AND i.itemId IS NULL;

SELECT i.* FROM rps_collection_item i WHERE {occupied} ORDER BY i.itemId;"""


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("event")
    parser.add_argument("--auth-schema", required=True)
    parser.add_argument("--verify-stored", action="store_true",
                        help="Print a read-only comparison with the expected returned copy, without grant SQL.")
    args = parser.parse_args()
    try:
        sql = prepare(read_local(args.event), args.auth_schema, verify_stored=args.verify_stored)
    except (ValueError, OSError, RecursionError) as error:
        parser.error(str(error))
    print(sql)


if __name__ == "__main__":
    main()
