-- MariaDB 11.8. Apply per character schema with guild writes paused for DDL.
-- Guild IDs are local to the schema. UNIX_TIMESTAMP() without an argument
-- is UTC epoch seconds, even when the writer's session time zone differs.
-- Keep this schema's instance IDs and history in the same backup as guilds.
-- TRUNCATE and restores bypass row triggers. Never replace the native tables
-- independently while serving reputation. Use ordinary committed DML.
-- ON DUPLICATE KEY UPDATE retains tenure on no-ops. REPLACE fires DELETE
-- then INSERT, intentionally starting a fresh membership or generation.
-- Expose only SELECT to readers. Filter retired_at = 0 for current instances
-- and left_at = 0 for current service. The view also includes closed periods.
-- Offline integration checks: python tools/test_reputation_service.py
-- An active key is NULL on closed rows so the unique key only limits live rows.
CREATE TABLE IF NOT EXISTS rps_guild_instance (
    guild_instance BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    guild_id BIGINT UNSIGNED NOT NULL,
    created_at BIGINT UNSIGNED NOT NULL,
    retired_at BIGINT UNSIGNED NOT NULL DEFAULT 0,
    active_guild_id BIGINT UNSIGNED AS (IF(retired_at = 0, guild_id, NULL)) STORED,
    PRIMARY KEY (guild_instance),
    UNIQUE KEY active_guild (active_guild_id),
    KEY guild_history (guild_id, retired_at)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS rps_guild_rank_instance (
    rank_instance BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    guild_instance BIGINT UNSIGNED NOT NULL,
    rank_id TINYINT UNSIGNED NOT NULL,
    created_at BIGINT UNSIGNED NOT NULL,
    retired_at BIGINT UNSIGNED NOT NULL DEFAULT 0,
    active_rank_id TINYINT UNSIGNED AS (IF(retired_at = 0, rank_id, NULL)) STORED,
    PRIMARY KEY (rank_instance),
    UNIQUE KEY active_rank (guild_instance, active_rank_id),
    KEY rank_history (guild_instance, rank_id, retired_at)
) ENGINE=InnoDB;

-- One row per continuous membership. Rank 0 is the guild master. Only
-- rank_instance = 0 denotes an unavailable rank (with rank_since = 0).
CREATE TABLE IF NOT EXISTS rps_guild_membership (
    membership_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    guid BIGINT UNSIGNED NOT NULL,
    guild_id BIGINT UNSIGNED NOT NULL,
    guild_instance BIGINT UNSIGNED NOT NULL,
    rank_id TINYINT UNSIGNED NOT NULL,
    rank_instance BIGINT UNSIGNED NOT NULL,
    joined_at BIGINT UNSIGNED NOT NULL,
    rank_since BIGINT UNSIGNED NOT NULL,
    left_at BIGINT UNSIGNED NOT NULL DEFAULT 0,
    active_guid BIGINT UNSIGNED AS (IF(left_at = 0, guid, NULL)) STORED,
    PRIMARY KEY (membership_id),
    UNIQUE KEY active_member (active_guid),
    KEY service_history (guid, left_at, guild_instance),
    KEY by_rank (guild_instance, left_at, rank_id)
) ENGINE=InnoDB;

-- Append-only history. Ties within a second are ordered by event_id, not
-- by the timestamp. A removal alone does not establish a kick or misconduct.
CREATE TABLE IF NOT EXISTS rps_guild_membership_event (
    event_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    membership_id BIGINT UNSIGNED NOT NULL,
    guid BIGINT UNSIGNED NOT NULL,
    guild_id BIGINT UNSIGNED NOT NULL,
    guild_instance BIGINT UNSIGNED NOT NULL,
    event_type ENUM('join','rank','leave') NOT NULL,
    rank_id TINYINT UNSIGNED NOT NULL,
    rank_instance BIGINT UNSIGNED NOT NULL,
    occurred_at BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (event_id),
    KEY by_membership (membership_id, event_id),
    KEY by_character (guid, event_id)
) ENGINE=InnoDB;

DELIMITER $$
CREATE OR REPLACE TRIGGER rps_membership_open AFTER INSERT ON rps_guild_membership
FOR EACH ROW
    INSERT INTO rps_guild_membership_event
        (membership_id, guid, guild_id, guild_instance, event_type, rank_id, rank_instance, occurred_at)
    VALUES (NEW.membership_id, NEW.guid, NEW.guild_id, NEW.guild_instance, 'join',
            NEW.rank_id, NEW.rank_instance, NEW.joined_at)$$

CREATE OR REPLACE TRIGGER rps_membership_change AFTER UPDATE ON rps_guild_membership
FOR EACH ROW
BEGIN
    IF OLD.left_at = 0 AND (NEW.left_at <> 0 OR OLD.rank_instance <> NEW.rank_instance OR OLD.rank_id <> NEW.rank_id) THEN
        INSERT INTO rps_guild_membership_event
            (membership_id, guid, guild_id, guild_instance, event_type, rank_id, rank_instance, occurred_at)
        VALUES (NEW.membership_id, NEW.guid, NEW.guild_id, NEW.guild_instance,
                IF(NEW.left_at = 0, 'rank', 'leave'), NEW.rank_id, NEW.rank_instance, UNIX_TIMESTAMP());
    END IF;
END$$

-- Deleting and recreating a rank can reuse its rid. Never carry the previous
-- rank's tenure or RP mapping into the new generation.
CREATE OR REPLACE TRIGGER rps_rank_open AFTER INSERT ON rps_guild_rank_instance
FOR EACH ROW
    UPDATE rps_guild_membership
    SET rank_instance = NEW.rank_instance, rank_since = NEW.created_at
    WHERE guild_instance = NEW.guild_instance AND left_at = 0
      AND rank_id = NEW.rank_id AND rank_instance = 0$$

CREATE OR REPLACE TRIGGER rps_rank_close AFTER UPDATE ON rps_guild_rank_instance
FOR EACH ROW
BEGIN
    IF OLD.retired_at = 0 AND NEW.retired_at <> 0 THEN
        UPDATE rps_guild_membership
        SET rank_instance = 0, rank_since = 0
        WHERE guild_instance = OLD.guild_instance AND left_at = 0
          AND rank_id = OLD.rank_id AND rank_instance = OLD.rank_instance;
    END IF;
END$$

-- Open a new generation for every guild insert, including REPLACE. If native
-- rank/member rows already exist, service starts no earlier than this insert.
CREATE OR REPLACE TRIGGER rps_instance_open AFTER INSERT ON rps_guild_instance
FOR EACH ROW
BEGIN
    INSERT INTO rps_guild_rank_instance (guild_instance, rank_id, created_at)
    SELECT NEW.guild_instance, rid, NEW.created_at FROM guild_rank WHERE guildid = NEW.guild_id;

    INSERT INTO rps_guild_membership (guid, guild_id, guild_instance, rank_id, rank_instance, joined_at, rank_since)
    SELECT m.guid, NEW.guild_id, NEW.guild_instance, m.`rank`, COALESCE(r.rank_instance, 0),
           NEW.created_at, IF(r.rank_instance IS NULL, 0, NEW.created_at)
    FROM guild_member m
    LEFT JOIN rps_guild_rank_instance r ON r.guild_instance = NEW.guild_instance AND r.active_rank_id = m.`rank`
    WHERE m.guildid = NEW.guild_id;
END$$

CREATE OR REPLACE TRIGGER rps_instance_close AFTER UPDATE ON rps_guild_instance
FOR EACH ROW
BEGIN
    IF OLD.retired_at = 0 AND NEW.retired_at <> 0 THEN
        UPDATE rps_guild_membership SET left_at = NEW.retired_at
        WHERE guild_instance = OLD.guild_instance AND left_at = 0;
        UPDATE rps_guild_rank_instance SET retired_at = NEW.retired_at
        WHERE guild_instance = OLD.guild_instance AND retired_at = 0;
    END IF;
END$$

CREATE OR REPLACE TRIGGER rps_guild_insert AFTER INSERT ON guild
FOR EACH ROW
    INSERT INTO rps_guild_instance (guild_id, created_at) VALUES (NEW.guildid, UNIX_TIMESTAMP())$$

CREATE OR REPLACE TRIGGER rps_guild_delete AFTER DELETE ON guild
FOR EACH ROW
    UPDATE rps_guild_instance SET retired_at = UNIX_TIMESTAMP() WHERE active_guild_id = OLD.guildid$$

CREATE OR REPLACE TRIGGER rps_guild_update AFTER UPDATE ON guild
FOR EACH ROW
BEGIN
    IF NEW.guildid <> OLD.guildid THEN
        UPDATE rps_guild_instance SET retired_at = UNIX_TIMESTAMP() WHERE active_guild_id = OLD.guildid;
        INSERT INTO rps_guild_instance (guild_id, created_at) VALUES (NEW.guildid, UNIX_TIMESTAMP());
    END IF;
END$$

CREATE OR REPLACE TRIGGER rps_guild_rank_insert AFTER INSERT ON guild_rank
FOR EACH ROW
    INSERT INTO rps_guild_rank_instance (guild_instance, rank_id, created_at)
    SELECT guild_instance, NEW.rid, UNIX_TIMESTAMP() FROM rps_guild_instance WHERE active_guild_id = NEW.guildid$$

CREATE OR REPLACE TRIGGER rps_guild_rank_delete AFTER DELETE ON guild_rank
FOR EACH ROW
    UPDATE rps_guild_rank_instance r JOIN rps_guild_instance g USING (guild_instance)
    SET r.retired_at = UNIX_TIMESTAMP()
    WHERE g.active_guild_id = OLD.guildid AND r.active_rank_id = OLD.rid$$

CREATE OR REPLACE TRIGGER rps_guild_rank_update AFTER UPDATE ON guild_rank
FOR EACH ROW
BEGIN
    IF NEW.guildid <> OLD.guildid OR NEW.rid <> OLD.rid THEN
        UPDATE rps_guild_rank_instance r JOIN rps_guild_instance g USING (guild_instance)
        SET r.retired_at = UNIX_TIMESTAMP()
        WHERE g.active_guild_id = OLD.guildid AND r.active_rank_id = OLD.rid;
        INSERT INTO rps_guild_rank_instance (guild_instance, rank_id, created_at)
        SELECT guild_instance, NEW.rid, UNIX_TIMESTAMP() FROM rps_guild_instance WHERE active_guild_id = NEW.guildid;
    END IF;
END$$

CREATE OR REPLACE TRIGGER rps_guild_member_insert AFTER INSERT ON guild_member
FOR EACH ROW
    INSERT INTO rps_guild_membership (guid, guild_id, guild_instance, rank_id, rank_instance, joined_at, rank_since)
    SELECT NEW.guid, NEW.guildid, g.guild_instance, NEW.`rank`, COALESCE(r.rank_instance, 0),
           UNIX_TIMESTAMP(), IF(r.rank_instance IS NULL, 0, UNIX_TIMESTAMP())
    FROM rps_guild_instance g
    LEFT JOIN rps_guild_rank_instance r ON r.guild_instance = g.guild_instance AND r.active_rank_id = NEW.`rank`
    WHERE g.active_guild_id = NEW.guildid$$

CREATE OR REPLACE TRIGGER rps_guild_member_delete AFTER DELETE ON guild_member
FOR EACH ROW
    UPDATE rps_guild_membership SET left_at = UNIX_TIMESTAMP()
    WHERE active_guid = OLD.guid AND guild_id = OLD.guildid$$

CREATE OR REPLACE TRIGGER rps_guild_member_update AFTER UPDATE ON guild_member
FOR EACH ROW
BEGIN
    IF OLD.guid <> NEW.guid OR OLD.guildid <> NEW.guildid THEN
        UPDATE rps_guild_membership SET left_at = UNIX_TIMESTAMP()
        WHERE active_guid = OLD.guid AND guild_id = OLD.guildid;
        INSERT INTO rps_guild_membership (guid, guild_id, guild_instance, rank_id, rank_instance, joined_at, rank_since)
        SELECT NEW.guid, NEW.guildid, g.guild_instance, NEW.`rank`, COALESCE(r.rank_instance, 0),
               UNIX_TIMESTAMP(), IF(r.rank_instance IS NULL, 0, UNIX_TIMESTAMP())
        FROM rps_guild_instance g
        LEFT JOIN rps_guild_rank_instance r ON r.guild_instance = g.guild_instance AND r.active_rank_id = NEW.`rank`
        WHERE g.active_guild_id = NEW.guildid;
    ELSEIF OLD.`rank` <> NEW.`rank` THEN
        UPDATE rps_guild_membership m
        LEFT JOIN rps_guild_rank_instance r ON r.guild_instance = m.guild_instance AND r.active_rank_id = NEW.`rank`
        SET m.rank_id = NEW.`rank`, m.rank_instance = COALESCE(r.rank_instance, 0),
            m.rank_since = IF(r.rank_instance IS NULL, 0, UNIX_TIMESTAMP())
        WHERE m.active_guid = NEW.guid AND m.guild_id = NEW.guildid;
    END IF;
END$$
DELIMITER ;

-- Only the first observation is provable for existing members. Re-running this
-- migration does not reset active periods or replay previously delivered facts.
INSERT INTO rps_guild_instance (guild_id, created_at)
SELECT native.guildid, UNIX_TIMESTAMP()
FROM guild native
LEFT JOIN rps_guild_instance g ON g.active_guild_id = native.guildid
WHERE g.guild_instance IS NULL;

CREATE OR REPLACE VIEW rps_reputation_service AS
SELECT guid, guild_id, guild_instance, rank_id, rank_instance, joined_at, rank_since, left_at, membership_id
FROM rps_guild_membership;
