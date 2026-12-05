-- Gameobject settings: the note a click on a gameobject spawn shows (world settings mode, .worldsettings).
-- One row per spawn; guid is gameobject.guid of the world database. Safe to run again.

CREATE TABLE IF NOT EXISTS `gameobject_note` (
  `guid` BIGINT UNSIGNED NOT NULL COMMENT 'gameobject spawn id (world.gameobject.guid)',
  `text` VARCHAR(1000) NOT NULL COMMENT 'note text as the author wrote it, up to 1000 characters',
  `set_by_bnet` INT UNSIGNED NOT NULL COMMENT 'Battle.net account that saved the text',
  `set_by_player` BIGINT UNSIGNED NOT NULL COMMENT 'character the text was saved from',
  `created` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  `modified` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
