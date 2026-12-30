"""Print SQL to initialize an empty pilot pair registry from a reviewed JSON file.

    python -B prepare_pairs.py review.json [--dialect mysql|mariadb]

Input: {"confirmed": true, "pairs": [...]} using plan_import.py pair facts.
Include only approved, enabled, unambiguous rows. Confirm model, pivot,
collision and template behavior on the intended build before marking them.
No data is read from the database or changed by this tool. Use one fresh
Characters connection with writers stopped. Roll back on any error or if
ready_to_commit != 1. Never silently replace a version pinned to a copy.
"""

import argparse

from plan_import import fields, read_local, stock_pairs


def prepare(review, dialect="mysql"):
    if dialect not in ("mysql", "mariadb"):
        raise ValueError("expected mysql or mariadb dialect")
    fields(review, ("confirmed", "pairs"))
    rows = review["pairs"]
    if review["confirmed"] is not True or not isinstance(rows, list) or not rows:
        raise ValueError("expected an explicitly confirmed, nonempty pair list")
    approved, denied = stock_pairs(rows)
    if denied or len(approved) != len(rows):
        raise ValueError("disabled, ambiguous or incompatible pair")
    sql = ["""-- First initialization only. Never change an existing registry.
START TRANSACTION;
SET @rps_pairs_ok=0;
SELECT COUNT(*)=0 INTO @rps_pairs_ok FROM rps_collection_pair FOR UPDATE;"""]
    ordered = sorted(approved.items())
    # Bound MariaDB's UNION size. Keep every batch in the same transaction
    # and carry a failed precondition or short insert through to the final check.
    size = 250 if dialect == "mariadb" else len(ordered)
    for offset in range(0, len(ordered), size):
        batch = ordered[offset:offset + size]
        if dialect == "mariadb":
            values = "\nUNION ALL\n".join(
                f"SELECT {p['version']} AS v,{go} AS g,{p['decor_entry']} AS d,{p['file_data_id']} AS f,1 AS e"
                for go, p in batch)
            source = f"(\n{values}\n) AS approved"
        else:
            values = ",\n".join(f"ROW({p['version']},{go},{p['decor_entry']},{p['file_data_id']},1)"
                                for go, p in batch)
            source = f"(VALUES\n{values}\n) AS approved(v,g,d,f,e)"
        sql.append("INSERT INTO rps_collection_pair (version,goEntry,decorEntry,fileDataId,enabled)\n"
                   f"SELECT v,g,d,f,e FROM {source} WHERE @rps_pairs_ok=1;")
        check = f"@rps_pairs_ok=1 AND ROW_COUNT()={len(batch)}"
        if offset + size < len(ordered):
            sql.append(f"SET @rps_pairs_ok=({check});")
        else:
            sql.append(f"SELECT {check} AS ready_to_commit;")
    return "\n".join(sql)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("review")
    parser.add_argument("--dialect", choices=("mysql", "mariadb"), default="mysql",
                        help="SQL dialect for the target database (default: mysql)")
    args = parser.parse_args()
    try:
        print(prepare(read_local(args.review), args.dialect))
    except (ValueError, OSError, RecursionError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
