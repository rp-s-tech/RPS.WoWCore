"""Read the deployed housing migrations, or a named section for SQLite fixtures."""

import re
from pathlib import Path


CUSTOM = Path(__file__).resolve().parents[1] / "sql/custom"
FILE = "2026_12_27_00_rps_housing.sql"


def read(database, *sections):
    sql = (CUSTOM / database / FILE).read_text(encoding="utf-8-sig")
    if not sections:
        return sql
    # Match standalone labels, never split SQL strings or prepared statements.
    parts = re.split(r"^-- section: ([a-z0-9_]+)[ \t]*\n", sql, flags=re.MULTILINE)
    bodies = dict(zip(parts[1::2], parts[2::2]))
    if len(bodies) != len(parts) // 2:
        raise ValueError(f"{database}/{FILE}: duplicate section")
    for key in sections:
        if not bodies.get(key, "").strip():
            raise ValueError(f"{database}/{FILE}: missing or empty section {key}")
    return "\n".join(bodies[key] for key in sections)


def sqlite_auth():
    # Keep name checks case sensitive even if the RBAC tables use NOCASE.
    sql = read("auth").replace("START TRANSACTION", "BEGIN")
    sql = re.sub(r"^SET NAMES \w+;", "", sql, flags=re.MULTILINE)
    sql = re.sub(r"BINARY (\w+\.`name`)", r"\1 COLLATE BINARY", sql)
    return re.sub(r"ON DUPLICATE KEY UPDATE `(\w+)` = rbac_\w+\.\1;", "ON CONFLICT DO NOTHING;", sql)
