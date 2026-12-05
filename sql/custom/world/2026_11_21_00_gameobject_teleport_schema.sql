-- World settings, teleports: the final schema of gameobject_teleport for a database that has no such table yet.
-- A database that already has it is changed by the migrations around this one; the primary key comes
-- in 2026_11_21_01_gameobject_teleport_primary_key.sql. Safe to run again.

CREATE TABLE IF NOT EXISTS `gameobject_teleport` (
  `guid` BIGINT UNSIGNED NOT NULL COMMENT 'gameobject spawn id (gameobject.guid)',
  `entry` INT UNSIGNED NOT NULL COMMENT 'gameobject template when the teleport was set',
  `position_x` FLOAT NOT NULL,
  `position_y` FLOAT NOT NULL,
  `position_z` FLOAT NOT NULL,
  `orientation` FLOAT NOT NULL,
  `map` INT UNSIGNED NOT NULL,
  `user` INT UNSIGNED NOT NULL COMMENT 'game account that set the teleport',
  `phase` INT UNSIGNED NOT NULL DEFAULT 1 COMMENT 'client phase added after the jump, rows of the old Lua gobtele only',
  `server_phase_id` BIGINT UNSIGNED NULL DEFAULT NULL COMMENT 'RP phase entered before the jump, 0 for the common world, NULL keeps the current one',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='NobleNext gob teleports';
