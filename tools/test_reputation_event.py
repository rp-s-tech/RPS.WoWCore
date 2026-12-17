"""Run the real prepared SQL against new, offline MariaDB 11.8 tables.

Run python -B tools/test_reputation_event.py. The Docker image must already be
local. The test only connects through docker exec to its own disposable server.
"""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
import re
import subprocess
import time
import uuid

from test_reputation_service import CORE, IMAGE, SQL as MEMBERSHIP_SQL


EVENT_SQL = CORE / "sql/custom/roleplay/2026_12_17_00_rps_reputation.sql"
IMPLEMENTATION = CORE / "src/server/database/Database/Implementation"
GUID = 9007199254740993
OTHER = GUID + 1


def statement(file, name):
    """Extract adjacent C++ string literals, fail on a changed contract."""
    cpp = (IMPLEMENTATION / file).read_text(encoding="utf-8-sig")
    match = re.search(
        rf'PrepareStatement\(\s*{name},\s*((?:"(?:\\.|[^"\\])*"\s*)+),\s*CONNECTION_ASYNC\)',
        cpp)
    if not match:
        raise ValueError(f"{name} missing from {file}")
    return "".join(json.loads(s) for s in re.findall(r'"(?:\\.|[^"\\])*"', match[1]))


def literal(value):
    if isinstance(value, int):
        return f"CAST({value} AS UNSIGNED)"
    return "CONVERT(X'" + value.encode("utf-8").hex() + "' USING utf8mb4)"


def prepare(query, *params):
    assert query.count("?") == len(params)
    using = ",".join(literal(value) for value in params)
    return "PREPARE q FROM '" + query.replace("'", "''") + "';\nEXECUTE q USING " + using + ";\n"


@contextmanager
def isolated_server():
    name = "rps-event-" + uuid.uuid4().hex
    subprocess.run(["docker", "run", "--pull=never", "--rm", "-d", "--network=none",
                    "--tmpfs=/var/lib/mysql", "--name", name,
                    "-e", "MARIADB_ALLOW_EMPTY_ROOT_PASSWORD=1", IMAGE, "--skip-networking"],
                   check=True, stdout=subprocess.DEVNULL)
    try:
        # Wait for the final server, not the bootstrap server.
        for _ in range(90):
            if subprocess.run(["docker", "exec", name, "sh", "-c",
                               'test "$(cat /proc/1/comm)" = mariadbd && mariadb-admin --no-defaults ping -uroot'],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
                break
            time.sleep(1)
        else:
            raise TimeoutError("Isolated MariaDB failed to start")
        yield ["docker", "exec", "-i", name, "timeout", "45", "mariadb", "--no-defaults",
               "-uroot", "--batch", "--skip-column-names", "--unbuffered", "--default-character-set=utf8mb4"]
    finally:
        subprocess.run(["docker", "stop", "--time=10", name], check=True, stdout=subprocess.DEVNULL)


def test_reputation_event():
    catalog, profiles, receipt, history, insert = [
        statement("RoleplayDatabase.cpp", "Roleplay_" + name)
        for name in ("SEL_REP_CATALOG", "SEL_REP_PROFILES", "SEL_REP_RECEIPT", "SEL_REP_HISTORY", "INS_REP_EVENT")
    ]
    service = statement("CharacterDatabase.cpp", "CHAR_SEL_RPS_REPUTATION_SERVICE")
    base = (CORE / "sql/base/characters_database.sql").read_text(encoding="utf-8-sig")
    guild_schema = "\n".join(re.search(
        rf"CREATE TABLE `{table}` \(.*?\) ENGINE=InnoDB[^;]+;", base, re.S
    ).group() for table in ["guild", "guild_member", "guild_rank"])

    with isolated_server() as client:
        def sql(commands, expected_error=None, schema="roleplay"):
            result = subprocess.run(client, input=(f"USE {schema};\n" if schema else "") + commands,
                                    capture_output=True, encoding="utf-8", timeout=60)
            if expected_error:
                assert result.returncode and f"ERROR {expected_error} " in result.stderr, result.stderr
            elif result.returncode:
                raise RuntimeError(result.stderr)
            return result.stdout.strip()

        sql("CREATE DATABASE roleplay; CREATE DATABASE characters;", schema=None)
        migration = EVENT_SQL.read_text(encoding="utf-8-sig")
        sql(migration)
        sql(guild_schema + "\n" + MEMBERSHIP_SQL.read_text(encoding="utf-8-sig"), schema="characters")

        def check_sentinel(query, args, expected, schema="roleplay"):
            # Wrong numeric metadata (e.g. UNION with signed zero -> DECIMAL)
            # breaks native Field accessors even when printed values look right.
            assert sql(prepare(query, *args), schema=schema) == "\t".join(["NULL"] * len(expected))
            shape = sql(prepare("CREATE TEMPORARY TABLE shape AS " + query, *args)
                        + "SHOW COLUMNS FROM shape;", schema=schema)
            columns = []
            for line in shape.splitlines():
                name, kind, nullable, *_ = line.split("\t")
                assert nullable == "YES", line
                columns.append((name, re.sub(r"\(\d+\)", "", kind)))
            assert columns == expected, columns

        big = "bigint unsigned"
        rev = ("revision", "int unsigned")
        check_sentinel(profiles, (1, GUID, OTHER, 1),
                       [("character_guid", big), rev, ("snapshot", "mediumtext")])
        check_sentinel(receipt, (1, 7, "first"),
                       [("character_guid", big), rev, ("signature", "text")])
        check_sentinel(history, (1, GUID, 1, 0, "guard"),
                       [rev, ("operation", "varchar"), ("organization", "varchar"),
                        ("reason", "varchar"), ("account_id", "int unsigned"),
                        ("created_at", big), ("summary", "varchar")])
        check_sentinel(service, (GUID, OTHER),
                       [(col, "tinyint unsigned" if col == "rank_id" else big) for col in
                        ("guid", "guild_id", "guild_instance", "rank_id", "rank_instance",
                         "joined_at", "rank_since", "left_at", "membership_id")], schema="characters")

        def publish(realm, revision):
            sql("INSERT INTO rps_reputation_catalog (realm_id,revision,payload,sha256,publication_id,account_id,applied_at) "
                f"VALUES ({realm},{revision},'{{}}',SHA2('{{}}',256),{revision},7,1800000000);")

        def event(request_id, revision, version=1, guid=GUID, account=7, realm=1,
                  secret=0, organization="guard"):
            payload = json.dumps({"v": revision, "request": request_id}, separators=(",", ":"))
            return prepare(insert, realm, guid, revision, version, account, OTHER, request_id,
                           "sig-" + request_id, "set", organization, "Решение", 1800000001, "Капитан",
                           payload, secret, realm, version) + "SELECT ROW_COUNT();\n"

        def find(request_id, account=7, realm=1):
            return sql(prepare(receipt, realm, account, request_id))

        missing = "NULL\tNULL\tNULL"
        assert sql(event("first", 1)) == "0"
        assert find("first") == missing
        publish(1, 1)
        publish(2, 1)
        publish(2, 2)
        assert sql(prepare(catalog, 1, 0)) == "1\t{}"
        assert sql(prepare(catalog, 1, 1)) == ""
        assert sql("START TRANSACTION;\n" + event("first", 1) + "ROLLBACK;") == "1"
        assert find("first") == missing
        assert sql(prepare(profiles, 1, GUID, OTHER, 1)) == missing

        # Keep the first write uncommitted until the second transaction waits
        # on it. Observing an actual InnoDB lock wait makes this a race test.
        with subprocess.Popen(client, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, encoding="utf-8") as writer:
            writer.stdin.write("USE roleplay;\nSTART TRANSACTION;\n" + event("first", 1))
            writer.stdin.flush()
            assert writer.stdout.readline().strip() == "1"
            assert find("first") == missing
            with ThreadPoolExecutor(1) as pool:
                second = pool.submit(sql, event("second", 1, account=8), 1062)
                try:
                    for _ in range(30):
                        if sql("SELECT COUNT(*) FROM information_schema.INNODB_LOCK_WAITS;") != "0":
                            break
                        if second.done():
                            second.result()
                            raise AssertionError("Second writer did not wait")
                        time.sleep(0.1)
                    else:
                        raise TimeoutError("No row-lock contention")
                finally:
                    writer.communicate("COMMIT;\n", timeout=30)
                assert writer.returncode == 0
                second.result(timeout=30)

        assert find("first") == f"{GUID}\t1\tsig-first"
        assert find("second", 8) == find("first", 8) == find("first", realm=2) == missing
        sql(event("first", 1), 1062)
        sql(event("first", 2), 1062)
        sql(event("first", 1, guid=OTHER), 1062)
        assert find("first") == f"{GUID}\t1\tsig-first"
        assert sql("SELECT COUNT(*) FROM rps_reputation_event;") == "1"
        assert sql(event("first", 1, guid=OTHER, account=8)) == "1"
        assert sql(event("first", 1, version=2, realm=2)) == "1"

        publish(1, 2)
        assert sql(event("retry", 2, version=1)) == "0"
        assert sql(event("retry", 2, version=3)) == "0"
        assert find("retry") == missing
        assert sql(event("retry", 2, version=2)) == "1"
        sql(migration)
        assert find("retry") == f"{GUID}\t2\tsig-retry"
        rows = sql(prepare(profiles, 1, GUID, OTHER, 1)).splitlines()
        assert sorted(rows) == [f'{GUID}\t2\t{{"v":2,"request":"retry"}}',
                                f'{OTHER}\t1\t{{"v":1,"request":"first"}}']
        def page(before, secret=0, allowed="army,guard"):
            return sql(prepare(history, 1, GUID, before, secret, allowed)).splitlines()

        history_rows = page(3)
        assert history_rows == [f"{i}\tset\tguard\tРешение\t7\t1800000001\tКапитан" for i in [2, 1]]
        assert page(2) == history_rows[1:]
        empty_page = ["\t".join(["NULL"] * 7)]
        assert page(1) == page(3, allowed="") == page(3, allowed="army,guards") == empty_page

        # Hidden events must never consume the page limit. Include a normal
        # event from an organization that is no longer visible to this GM.
        batch = "".join(event(f"entry-{i}", i, version=2, secret=int(i > 23),
                              organization="private" if i == 23 else "guard")
                        for i in range(3, 44))
        assert sql(batch).splitlines() == ["1"] * 41

        def revisions(rows):
            return [int(row.split("\t")[0]) for row in rows]

        assert revisions(page(44, secret=1, allowed="")) == list(range(43, 23, -1))
        assert revisions(page(44)) == list(range(22, 2, -1))
        assert page(3) == history_rows
        assert revisions(page(44, allowed="guard,private")) == list(range(23, 3, -1))
        assert revisions(page(44, allowed="private")) == [23]
        assert page(44, allowed="") == empty_page


if __name__ == "__main__":
    test_reputation_event()
    print("MariaDB reputation event checks passed")
