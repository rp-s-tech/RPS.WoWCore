#!/usr/bin/env python3
"""Drain a bounded batch of approved faction graphs for one realm."""

import argparse
from dataclasses import dataclass
import hashlib
import os
import re
import sys

from catalog import MAX_BYTES, Rejected, activate, integer, require, validate


PUBLISH_PERMISSION = 3093


@dataclass(frozen=True)
class Settings:
    realm: int
    auth: str
    characters: str
    prefix: str = ""

    def __post_init__(self):
        if not 0 < self.realm <= 2**31 - 1:
            raise ValueError("invalid realm")
        for name in (self.auth, self.characters, self.prefix + "user", self.prefix + "midnight_account_link"):
            if not re.fullmatch(r"[a-zA-Z0-9_]{1,64}", name):
                raise ValueError("invalid database identifier")


def connection(prefix):
    import pymysql

    env = "RPS_REP_" + prefix + "_"
    host = os.getenv(env + "HOST", "127.0.0.1")
    socket = os.getenv(env + "SOCKET")
    ca = os.getenv(env + "TLS_CA")
    if not socket and host not in ("127.0.0.1", "::1", "localhost") and not ca:
        raise ValueError("TLS CA required")
    options = dict(ssl_ca=ca, ssl_verify_cert=True, ssl_verify_identity=True) if ca else {}
    return pymysql.connect(
        host=host, port=int(os.getenv(env + "PORT", "3306")), unix_socket=socket,
        user=os.environ[env + "USER"], password=os.environ[env + "PASSWORD"],
        database=os.environ[env + "DB"], charset="utf8mb4", autocommit=False,
        connect_timeout=5, read_timeout=20, write_timeout=20,
        cursorclass=pymysql.cursors.DictCursor, **options)


def has_permission(defaults, assignments, links):
    # Walk back from the single required capability. A denied parent also denies descendants.
    ancestors = {PUBLISH_PERMISSION}
    parents = {}
    for link in links:
        parents.setdefault(link["linkedId"], []).append(link["id"])
    todo = [PUBLISH_PERMISSION]
    while todo:
        for parent in parents.get(todo.pop(), ()):
            if parent not in ancestors:
                ancestors.add(parent)
                todo.append(parent)
    granted = any(p["permissionId"] in ancestors for p in defaults)
    for row in assignments:
        if row["permissionId"] in ancestors:
            if not row["granted"]:
                return False
            granted = True
    return granted


def check_actor(site, game, cfg, job):
    site.execute(f"""
        SELECT l.midnight_bnet_account_id AS bnet
        FROM `{cfg.prefix}user` u
        JOIN `{cfg.prefix}midnight_account_link` l ON l.site_user_id=u.id
        WHERE u.id=%s AND u.status=10 AND u.role IN (25,30) AND l.status='synced'
          AND l.midnight_game_account_id=%s AND l.midnight_bnet_account_id>0
        LOCK IN SHARE MODE""", (job["site_user_id"], job["account_id"]))
    link = site.fetchone()
    require(link, "site_access_revoked")
    game.execute(f"""
        SELECT aa.SecurityLevel AS security
        FROM `{cfg.auth}`.account a
        JOIN `{cfg.auth}`.account_access aa ON aa.AccountID=a.id
        LEFT JOIN `{cfg.auth}`.account_banned ab ON ab.id=a.id AND ab.active=1
            AND (ab.unbandate=ab.bandate OR ab.unbandate>UNIX_TIMESTAMP())
        WHERE a.id=%s AND a.battlenet_account=%s AND aa.RealmID IN (-1,%s)
            AND ab.id IS NULL
        ORDER BY aa.RealmID DESC LIMIT 1 LOCK IN SHARE MODE""",
                 (job["account_id"], link["bnet"], cfg.realm))
    actor = game.fetchone()
    require(actor and actor["security"] == 3, "realm_access_revoked")
    game.execute(f"""SELECT permissionId, granted FROM `{cfg.auth}`.rbac_account_permissions
                     WHERE accountId=%s AND realmId IN (-1,%s) LOCK IN SHARE MODE""",
                 (job["account_id"], cfg.realm))
    assignments = game.fetchall()
    game.execute(f"""SELECT permissionId FROM `{cfg.auth}`.rbac_default_permissions
                     WHERE secId=3 AND realmId IN (-1,%s) LOCK IN SHARE MODE""", (cfg.realm,))
    defaults = game.fetchall()
    game.execute(f"SELECT id, linkedId FROM `{cfg.auth}`.rbac_linked_permissions LOCK IN SHARE MODE")
    require(has_permission(defaults, assignments, game.fetchall()), "publish_denied")


def check_bindings(game, cfg, nodes):
    bound = [node for node in nodes if node["guildId"]]
    if not bound:
        return
    marks = ",".join(["%s"] * len(bound))
    db = f"`{cfg.characters}`"
    game.execute(f"""
        SELECT g.guildid, g.name, gi.guild_instance, r.rid, r.rname, ri.rank_instance
        FROM {db}.guild g
        JOIN {db}.rps_guild_instance gi ON gi.guild_id=g.guildid AND gi.retired_at=0
        LEFT JOIN {db}.rps_guild_rank_instance ri ON ri.guild_instance=gi.guild_instance AND ri.retired_at=0
        LEFT JOIN {db}.guild_rank r ON r.guildid=g.guildid AND r.rid=ri.rank_id
        WHERE g.guildid IN ({marks}) LOCK IN SHARE MODE""", tuple(int(n["guildId"]) for n in bound))
    guilds, ranks = {}, {}
    for row in game.fetchall():
        gid = str(row["guildid"])
        guilds[gid] = (str(row["guild_instance"]), row["name"])
        if row["rid"] is not None:
            ranks[gid, row["rid"]] = (str(row["rank_instance"]), row["rname"])
    for node in bound:
        gid = node["guildId"]
        require(guilds.get(gid) == (node["guildInstance"], node["guild"]), "guild_changed")
        for role in node["roles"]:
            if role["rankId"] is not None:
                require(ranks.get((gid, role["rankId"])) == (role["rankInstance"], role["rank"]), "rank_changed")


def apply(site, game, cfg, job):
    integer(job["revision"], 1, 2**32-1)
    integer(job["draft_revision"], 1, 2**32-1)
    integer(job["account_id"], 1, 2**32-1)
    integer(job["site_user_id"], 1, 2**31-1)
    require(job["payload"] and hashlib.sha256(job["payload"].encode("utf-8")).hexdigest() == job["sha256"],
            "checksum_mismatch")
    # Match ReputationEditor::plan, including the identity and the version that was previewed.
    snapshot = ":".join(map(str, (cfg.realm, job["site_user_id"], job["account_id"],
                                 job["draft_revision"], job["revision"], job["sha256"])))
    require(hashlib.sha256(snapshot.encode("ascii")).hexdigest() == job["snapshot_hash"], "preview_mismatch")
    game.execute("""SELECT revision, account_id, sha256 FROM rps_reputation_catalog
                    WHERE realm_id=%s AND publication_id=%s FOR UPDATE""", (cfg.realm, job["id"]))
    receipt = game.fetchone()
    if receipt:
        # The site acknowledgement may have failed after the independent game commit.
        require(all(receipt[k] == job[k] for k in ("revision", "account_id", "sha256")), "receipt_conflict")
        return "already_applied"
    graph = validate(job["payload"])
    check_actor(site, game, cfg, job)
    game.execute("""SELECT revision, payload, applied_at FROM rps_reputation_catalog
                    WHERE realm_id=%s ORDER BY revision DESC LIMIT 1 FOR UPDATE""", (cfg.realm,))
    latest = game.fetchone()
    if latest:
        require(latest["revision"] < job["revision"], "stale_revision")
        # An unreadable active graph is an operational failure, not a bad pending request.
        try:
            previous = validate(latest["payload"], stamped=True)
        except Rejected as exc:
            raise RuntimeError("unreadable active catalog") from exc
    else:
        previous = None
    check_bindings(game, cfg, graph["nodes"])
    game.execute("SELECT UNIX_TIMESTAMP() AS unix_now")
    now = game.fetchone()["unix_now"]
    if latest and now < latest["applied_at"]:
        raise RuntimeError("database clock moved backwards")
    payload = activate(graph, previous, now)
    game.execute("""INSERT INTO rps_reputation_catalog
                   (realm_id, revision, payload, sha256, publication_id, account_id, applied_at)
                   VALUES (%s,%s,%s,%s,%s,%s,%s)""",
                 (cfg.realm, job["revision"], payload, job["sha256"], job["id"], job["account_id"], now))
    if game.rowcount != 1:
        raise RuntimeError("missing catalog row")
    return "applied"


def process_one(site_db, game_db, cfg):
    """Keep the pending row locked until the game DB has accepted this exact publication."""
    try:
        with site_db.cursor() as site, game_db.cursor() as game:
            site.execute("""SELECT id, revision, site_user_id, account_id, sha256, draft_revision, snapshot_hash,
                              IF(OCTET_LENGTH(payload)<=%s,payload,NULL) AS payload
                            FROM rps_reputation_publication
                            WHERE realm_id=%s AND status='pending'
                            ORDER BY revision, id LIMIT 1 FOR UPDATE""", (MAX_BYTES, cfg.realm))
            job = site.fetchone()
            if not job:
                site_db.rollback()
                return None
            try:
                result = apply(site, game, cfg, job)
            except Rejected as exc:
                game_db.rollback()
                status, result = "rejected", str(exc)
            else:
                game_db.commit()
                status = "applied"
            site.execute("""UPDATE rps_reputation_publication
                            SET status=%s, result=%s, processed_at=UNIX_TIMESTAMP()
                            WHERE id=%s AND realm_id=%s AND status='pending'""",
                         (status, result, job["id"], cfg.realm))
            if site.rowcount != 1:
                raise RuntimeError("missing publication row")
            site_db.commit()
            return job["id"], job["revision"], status, result
    except Exception:
        try:
            game_db.rollback()
        finally:
            site_db.rollback()
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apply", required=True, action="store_true", help="consume and acknowledge pending requests")
    parser.add_argument("--limit", type=int, default=1, help="maximum number of rows (1-100)")
    args = parser.parse_args()
    if not 1 <= args.limit <= 100:
        parser.error("--limit must be in 1..100")
    try:
        cfg = Settings(int(os.environ["RPS_REP_REALM"]), os.environ["RPS_REP_AUTH_DB"],
                       os.environ["RPS_REP_CHARACTERS_DB"], os.getenv("RPS_REP_SITE_PREFIX", ""))
        with connection("SITE") as site, connection("GAME") as game:
            applied = rejected = 0
            for _ in range(args.limit):
                row = process_one(site, game, cfg)
                if not row:
                    break
                publication, revision, status, result = row
                applied += status == "applied"
                rejected += status == "rejected"
                print(f"realm={cfg.realm} publication={publication} revision={revision} status={status} result={result}")
            print(f"applied={applied} rejected={rejected}")
            return 2 if rejected else 0
    except Exception as exc:
        # Database exceptions may include the full statement, private content or connection settings.
        print(f"Publication interrupted ({type(exc).__name__}). Check configuration and retry.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
