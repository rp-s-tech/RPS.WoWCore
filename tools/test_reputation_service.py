"""Exercise guild lifecycle triggers on a disposable, offline MariaDB 11.8.

Run python tools/test_reputation_service.py with the local mariadb:11.8 image.
No persistent volumes, network, credentials, or running database are used.
"""

from pathlib import Path
import re
import subprocess
import time
import uuid


CORE = Path(__file__).resolve().parents[1]
SQL = CORE / "sql/custom/characters/2026_12_17_00_rps_reputation_service.sql"
IMAGE = "mariadb:11.8"


def test_reputation_service():
    base = (CORE / "sql/base/characters_database.sql").read_text(encoding="utf-8-sig")
    tables = "\n".join(re.search(
        rf"CREATE TABLE `{table}` \(.*?\) ENGINE=InnoDB[^;]+;", base, re.S
    ).group() for table in ["guild", "guild_member", "guild_rank"])
    migration = SQL.read_text(encoding="utf-8-sig")
    name = "rps-guild-test-" + uuid.uuid4().hex

    def execute(statement):
        result = subprocess.run(
            ["docker", "exec", "-i", name, "mariadb", "--no-defaults",
             "-uroot", "--batch", "--skip-column-names", "--show-warnings"],
            input=statement, capture_output=True, encoding="utf-8", timeout=60)
        if result.returncode:
            raise RuntimeError(result.stderr)
        return result.stdout.strip()

    subprocess.run(["docker", "run", "--pull=never", "--rm", "-d", "--network=none",
                    "--tmpfs=/var/lib/mysql", "--name", name,
                    "-e", "MARIADB_ALLOW_EMPTY_ROOT_PASSWORD=1", IMAGE, "--skip-networking"],
                   check=True, stdout=subprocess.DEVNULL)
    try:
        # The entrypoint starts a separate temporary daemon while initializing.
        for _ in range(90):
            if subprocess.run(["docker", "exec", name, "sh", "-c",
                               'test "$(cat /proc/1/comm)" = mariadbd && mariadb-admin --no-defaults ping -uroot'],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
                break
            time.sleep(1)
        else:
            raise TimeoutError("Isolated MariaDB failed to start")
        execute("CREATE DATABASE fixture; USE fixture;\n" + tables + """
            INSERT INTO guild (guildid,name) VALUES (10,'A'),(20,'B');
            INSERT INTO guild_rank (guildid,rid,rname) VALUES (10,0,'Leader'),(10,4,'Scout'),(20,0,'Leader');
            INSERT INTO guild_member (guildid,guid,`rank`) VALUES (10,9007199254740993,4),(20,2,0);
        """)

        def at(second, sql):
            return execute("USE fixture; SET time_zone = '+07:00'; SET timestamp = "
                           + str(1800000000 + second) + ";\n" + sql)

        def state(guid=9007199254740993):
            values = at(0, f"SELECT * FROM rps_reputation_service WHERE guid = {guid} AND left_at = 0;")
            return tuple(map(int, values.split())) if values else ()

        at(0, migration)
        original = state()
        assert original[0:2] == (9007199254740993, 10)
        assert original[2] > 0 and original[3] == 4 and original[4] > 0
        assert original[5:8] == (1800000000, 1800000000, 0) and original[8] > 0
        at(1, migration)
        assert state() == original
        assert at(1, "SELECT COUNT(*) FROM rps_guild_membership_event;") == "2"

        # Ordinary edits and no-op upserts must not reset either clock.
        at(2, """
            UPDATE guild SET name = 'Renamed' WHERE guildid = 10;
            UPDATE guild_rank SET RankOrder = 2, rname = 'Renamed' WHERE guildid = 10 AND rid = 4;
            INSERT INTO guild_member (guildid,guid,`rank`) VALUES (10,9007199254740993,4)
            ON DUPLICATE KEY UPDATE `rank` = VALUES(`rank`), pnote = 'other';
        """)
        assert state() == original
        at(3, """
            START TRANSACTION;
            UPDATE guild_member SET `rank` = 0 WHERE guildid = 10;
            DELETE FROM guild WHERE guildid = 10;
            ROLLBACK;
        """)
        assert state() == original
        assert at(3, "SELECT COUNT(*) FROM rps_guild_membership_event;") == "2"

        # Promotion to guild master, demotion, removal and reuse of a rank ID.
        at(4, "UPDATE guild_member SET `rank` = 0 WHERE guildid = 10;")
        assert state()[3] == 0 and state()[4] > 0
        assert state()[5:7] == (1800000000, 1800000004)
        at(5, "UPDATE guild_member SET `rank` = 4 WHERE guildid = 10;")
        assert state()[4:7] == (original[4], 1800000000, 1800000005)
        at(6, "DELETE FROM guild_rank WHERE guildid = 10 AND rid = 4;")
        assert state()[4:7] == (0, 1800000000, 0)
        at(7, "INSERT INTO guild_rank (guildid,rid) VALUES (10,4);")
        assert state()[4] > original[4] and state()[5:7] == (1800000000, 1800000007)
        previous = state()
        at(8, "REPLACE INTO guild_rank (guildid,rid) VALUES (10,4);")
        assert state()[4] > previous[4] and state()[5:7] == (1800000000, 1800000008)
        at(9, "UPDATE guild_rank SET rid = 5 WHERE guildid = 10 AND rid = 4;")
        assert state()[4:7] == (0, 1800000000, 0)
        at(10, "UPDATE guild_member SET `rank` = 5 WHERE guildid = 10;")
        assert state()[3] == 5 and state()[4] > previous[4]
        assert state()[5:7] == (1800000000, 1800000010)

        # A REPLACE is a genuine close and reopening, even with identical data.
        at(11, "REPLACE INTO guild_member (guildid,guid,`rank`) VALUES (10,9007199254740993,5);")
        assert state()[5:7] == (1800000011, 1800000011)
        assert at(11, "SELECT left_at FROM rps_reputation_service WHERE guid = 9007199254740993 AND left_at > 0;") == "1800000011"
        assert at(11, """
            SELECT GROUP_CONCAT(event_type ORDER BY event_id)
            FROM rps_guild_membership_event WHERE guid = 9007199254740993;
        """) == "join,rank,rank,rank,rank,rank,rank,rank,rank,leave,join"
        at(12, "UPDATE guild_member SET guildid = 20, `rank` = 0 WHERE guildid = 10;")
        assert state()[1:5] == state(2)[1:5] and state()[5:7] == (1800000012, 1800000012)
        at(13, "UPDATE guild_member SET guid = 3 WHERE guid = 9007199254740993;")
        assert not state() and state(3)[5:7] == (1800000013, 1800000013)
        at(14, "DELETE FROM guild_member WHERE guid = 3;")
        assert not state(3)

        # A guild replacement closes service, re-observes still-present rows,
        # and allocates new generation IDs. Old RP bindings cannot match.
        before = state(2)
        at(15, "REPLACE INTO guild (guildid,name) VALUES (20,'B');")
        after = state(2)
        assert after[2] > before[2] and after[4] > before[4]
        assert after[5:7] == (1800000015, 1800000015)
        assert at(15, f"""
            SELECT COUNT(*) FROM rps_guild_instance g
            JOIN rps_guild_rank_instance r USING (guild_instance)
            WHERE g.guild_id = 20 AND g.retired_at = 0 AND r.retired_at = 0
              AND g.guild_instance = {after[2]} AND r.rank_instance = {after[4]};
        """) == "1"
        at(16, """
            START TRANSACTION;
            DELETE FROM guild_member WHERE guildid = 20;
            DELETE FROM guild WHERE guildid = 20;
            DELETE FROM guild_rank WHERE guildid = 20;
            COMMIT;
        """)
        assert not state(2)
        at(17, """
            INSERT INTO guild (guildid,name) VALUES (20,'B');
            INSERT INTO guild_rank (guildid,rid) VALUES (20,0);
            INSERT INTO guild_member (guildid,guid,`rank`) VALUES (20,2,0);
        """)
        assert state(2)[2] > after[2] and state(2)[4] > after[4]
        assert state(2)[5:7] == (1800000017, 1800000017)
        at(18, """
            UPDATE guild SET guildid = 21 WHERE guildid = 20;
            UPDATE guild_rank SET guildid = 21 WHERE guildid = 20;
            UPDATE guild_member SET guildid = 21 WHERE guildid = 20;
        """)
        assert state(2)[1] == 21 and state(2)[4] > 0
        assert state(2)[5:7] == (1800000018, 1800000018)
        current = state(2)
        at(19, migration)
        assert state(2) == current
        # Two admissions with identical timestamps still have distinct identities.
        at(20, "INSERT INTO guild_member (guildid,guid,`rank`) VALUES (21,4,0);")
        previous = state(4)
        at(20, """
            DELETE FROM guild_member WHERE guid = 4;
            INSERT INTO guild_member (guildid,guid,`rank`) VALUES (21,4,0);
        """)
        assert state(4)[:8] == previous[:8] and state(4)[8] > previous[8]
        assert at(20, f"SELECT left_at FROM rps_reputation_service WHERE membership_id = {previous[8]};") == "1800000020"
    finally:
        subprocess.run(["docker", "stop", "--time=10", name], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    test_reputation_service()
    print("MariaDB reputation service checks passed")
