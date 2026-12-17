"""Exercise publish.py against an isolated, disposable MariaDB with synthetic data."""

import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import time

import pymysql

from test_publish import graph


HERE = Path(__file__).resolve().parent
SQL = HERE.parents[1] / "sql"


def tables(schema, names):
    base = (SQL / "base" / f"{schema}_database.sql").read_text(encoding="utf-8-sig")
    return "\n".join(re.search(rf"CREATE TABLE `{name}` \(.*?\) ENGINE=InnoDB[^;]+;", base, re.S).group()
                     for name in names.split())


def migration(schema, suffix):
    return (SQL / "custom" / schema / f"2026_12_17_00_rps_reputation{suffix}.sql").read_text(encoding="utf-8-sig")


def setup(container, password):
    # Build only the website tables required by the worker. No Yii process or application migration.
    sql = f"""
        CREATE DATABASE site CHARACTER SET utf8mb4;
        USE site;
        CREATE TABLE p_user (id INT PRIMARY KEY, status INT, role INT);
        INSERT INTO p_user VALUES (58,10,30);
        CREATE TABLE p_midnight_account_link (site_user_id INT PRIMARY KEY, status VARCHAR(16),
            midnight_game_account_id INT, midnight_bnet_account_id INT);
        INSERT INTO p_midnight_account_link VALUES (58,'synced',71,7);
        CREATE TABLE rps_reputation_publication (
            id BIGINT AUTO_INCREMENT PRIMARY KEY, realm_id INT, revision INT, draft_revision INT,
            site_user_id INT, account_id INT, payload LONGTEXT, sha256 CHAR(64), snapshot_hash CHAR(64),
            status VARCHAR(16) DEFAULT 'pending', result VARCHAR(255), processed_at INT,
            UNIQUE KEY (realm_id,revision));

        CREATE DATABASE auth CHARACTER SET utf8mb4;
        USE auth;
        CREATE TABLE battlenet_accounts (id INT UNSIGNED PRIMARY KEY);
        INSERT INTO battlenet_accounts VALUES (7);
        {tables("auth", "account account_access account_banned rbac_permissions rbac_default_permissions rbac_linked_permissions rbac_account_permissions")}
        INSERT INTO account (id, salt, verifier, battlenet_account) VALUES (71,'','',7);
        INSERT INTO account_access (AccountID,SecurityLevel,RealmID) VALUES (71,3,-1);
        INSERT INTO rbac_permissions VALUES (192,'admin'), (193,'gm');
        INSERT INTO rbac_default_permissions VALUES (3,192,-1);
        {migration("auth", "_rbac")}

        CREATE DATABASE chars CHARACTER SET utf8mb4;
        USE chars;
        {tables("characters", "guild guild_rank guild_member")}
        INSERT INTO guild (guildid,name) VALUES (19,'Гарнизон');
        INSERT INTO guild_rank (guildid,rid,rname) VALUES (19,0,'Командир');
        {migration("characters", "_service")}

        CREATE DATABASE roleplay CHARACTER SET utf8mb4;
        USE roleplay;
        {migration("roleplay", "")}
    """
    # The MariaDB client handles DELIMITER in the guild triggers.
    subprocess.run(["docker", "exec", "-i", "-e", "MYSQL_PWD", container, "mariadb", "--no-defaults",
                    "--protocol=socket", "-uroot", "--default-character-set=utf8mb4"],
                   env=dict(os.environ, MYSQL_PWD=password), input=sql.encode(), check=True, timeout=60)


def worker_env(db, port):
    env = {k: v for k, v in os.environ.items() if not k.startswith("RPS_REP_")}
    env.update(RPS_REP_REALM="7", RPS_REP_SITE_PREFIX="p_", RPS_REP_AUTH_DB="auth", RPS_REP_CHARACTERS_DB="chars")
    for key, schema, user in (("SITE", "site", "reader"), ("GAME", "roleplay", "writer")):
        password = secrets.token_hex(18)
        db.execute("CREATE USER %s@'%%' IDENTIFIED BY %s", (user, password))
        for field, value in dict(USER=user, PASSWORD=password, DB=schema, HOST="127.0.0.1", PORT=str(port)).items():
            env[f"RPS_REP_{key}_{field}"] = value
    db.execute("GRANT SELECT ON site.* TO 'reader'@'%'")
    db.execute("GRANT UPDATE(status,result,processed_at) ON site.rps_reputation_publication TO 'reader'@'%'")
    db.execute("GRANT SELECT ON chars.* TO 'writer'@'%'")
    db.execute("GRANT SELECT ON auth.* TO 'writer'@'%'")
    db.execute("GRANT SELECT, INSERT ON roleplay.rps_reputation_catalog TO 'writer'@'%'")
    return env


def exercise(db, env):
    data = graph()
    data["nodes"][0]["guildInstance"] = "1"
    data["nodes"][0]["roles"][0]["rankInstance"] = "1"

    def enqueue(revision):
        body = json.dumps(data, ensure_ascii=False, separators=(",", ":"))
        digest = hashlib.sha256(body.encode()).hexdigest()
        snapshot = hashlib.sha256(f"7:58:71:9:{revision}:{digest}".encode()).hexdigest()
        db.execute("""INSERT INTO site.rps_reputation_publication
            (realm_id,revision,draft_revision,site_user_id,account_id,payload,sha256,snapshot_hash)
            VALUES (7,%s,9,58,71,%s,%s,%s)""", (revision, body, digest, snapshot))
        return digest

    def run(revision, expected):
        proc = subprocess.run([sys.executable, "-B", str(HERE / "publish.py"), "--apply"],
                              env=env, timeout=30)
        success = expected in ("applied", "already_applied")
        db.execute("""SELECT status,result,processed_at FROM site.rps_reputation_publication
                      WHERE realm_id=7 AND revision=%s""", (revision,))
        status, result, processed = db.fetchone()
        assert (status, result) == ("applied" if success else "rejected", expected), (status, result)
        assert processed > 0 and proc.returncode == (0 if success else 2)

    def rows():
        db.execute("SELECT revision, payload, sha256, applied_at FROM roleplay.rps_reputation_catalog ORDER BY revision")
        return db.fetchall()

    digest = enqueue(1)
    run(1, "applied")
    first = rows()
    assert len(first) == 1 and first[0][2] == digest
    started = first[0][3]
    assert json.loads(first[0][1])["rules"][0]["since"] == started
    # Acknowledgement was lost between the two independent commits.
    db.execute("UPDATE site.rps_reputation_publication SET status='pending', result=NULL, processed_at=NULL WHERE revision=1")
    run(1, "already_applied")
    assert rows() == first

    db.execute("INSERT INTO auth.rbac_account_permissions VALUES (71,3093,0,7)")
    enqueue(2)
    run(2, "publish_denied")
    db.execute("DELETE FROM auth.rbac_account_permissions WHERE accountId=71")
    db.execute("INSERT INTO auth.account_access (AccountID,SecurityLevel,RealmID) VALUES (71,2,7)")
    enqueue(3)
    run(3, "realm_access_revoked")
    db.execute("DELETE FROM auth.account_access WHERE RealmID=7")
    db.execute("INSERT INTO auth.account_banned (id,bandate,unbandate,bannedby,banreason) VALUES (71,1,1,'test','test')")
    enqueue(4)
    run(4, "realm_access_revoked")
    db.execute("UPDATE auth.account_banned SET active=0 WHERE id=71")
    db.execute("UPDATE site.p_user SET role=10 WHERE id=58")
    enqueue(5)
    run(5, "site_access_revoked")
    db.execute("UPDATE site.p_user SET role=30 WHERE id=58")
    assert rows() == first

    time.sleep(1)
    data["rules"][0]["wait"] = 30
    enqueue(6)
    run(6, "applied")
    saved = rows()
    assert len(saved) == 2 and saved[0] == first[0] and saved[1][0] == 6
    updated = json.loads(saved[1][1])
    assert updated["nodes"][0]["since"] == updated["nodes"][0]["roles"][0]["since"] == started
    assert updated["rules"][0]["since"] == saved[1][3] > started
    db.execute("REPLACE INTO chars.guild_rank (guildid,rid,rname) VALUES (19,0,'Командир')")
    enqueue(7)
    run(7, "rank_changed")
    db.execute("REPLACE INTO chars.guild (guildid,name) VALUES (19,'Гарнизон')")
    enqueue(8)
    run(8, "guild_changed")
    assert rows() == saved


def main():
    if not __debug__:
        raise RuntimeError("Run integration checks without Python optimization")
    password = secrets.token_hex(24)
    container = subprocess.check_output([
        "docker", "run", "--pull=never", "--rm", "-d", "--tmpfs=/var/lib/mysql",
        "-e", "MARIADB_ROOT_PASSWORD", "-e", "MARIADB_ROOT_HOST=%",
        "--publish", "127.0.0.1::3306", "mariadb:11.8"],
        env=dict(os.environ, MARIADB_ROOT_PASSWORD=password), text=True).strip()
    if not re.fullmatch("[0-9a-f]{64}", container):
        raise RuntimeError("Expected disposable container ID")
    try:
        binding = subprocess.check_output(["docker", "port", container, "3306/tcp"], text=True).strip()
        if not re.fullmatch(r"127\.0\.0\.1:[0-9]+", binding):
            raise RuntimeError("Expected a single disposable loopback port")
        port = int(binding.split(":")[1])
        for _ in range(60):
            try:
                root = pymysql.connect(host="127.0.0.1", port=port, user="root", password=password,
                                       autocommit=True, charset="utf8mb4", connect_timeout=2, read_timeout=5)
                break
            except pymysql.OperationalError:
                time.sleep(1)
        else:
            raise TimeoutError("Isolated MariaDB failed to start")
        with root, root.cursor() as db:
            setup(container, password)
            exercise(db, worker_env(db, port))
    finally:
        subprocess.run(["docker", "stop", "--time", "10", container], check=True, stdout=subprocess.DEVNULL)
    print("MariaDB publication integration passed")


if __name__ == "__main__":
    main()
