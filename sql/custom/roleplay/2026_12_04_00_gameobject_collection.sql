-- Gameobject collection: what a Battle.net account keeps "in the chest" and which spawns in the world
-- were placed from it (.collection). Safe to run again.

-- One row per account and gameobject template. A row with quantity 0 is kept: it shows that the
-- account already had a collection, so the starter set (Roleplay.Collection.StarterSet) is not granted again.
CREATE TABLE IF NOT EXISTS `gameobject_collection` (
  `bnet_account_id` INT UNSIGNED NOT NULL COMMENT 'Battle.net account, the owner',
  `entry` INT UNSIGNED NOT NULL COMMENT 'gameobject template (world.gameobject_template.entry)',
  `quantity` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'how many are stored, not placed in the world',
  `favorite` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '1 = starred in the collection window',
  `modified` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (`bnet_account_id`, `entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- One row per spawn placed from a collection; guid is gameobject.guid of the world database.
-- When the spawn is deleted, by anyone, one unit of `entry` returns to `bnet_account_id`.
CREATE TABLE IF NOT EXISTS `gameobject_collection_spawn` (
  `guid` BIGINT UNSIGNED NOT NULL COMMENT 'gameobject spawn id (world.gameobject.guid)',
  `bnet_account_id` INT UNSIGNED NOT NULL COMMENT 'Battle.net account whose collection the spawn returns to',
  `entry` INT UNSIGNED NOT NULL COMMENT 'gameobject template at the moment of placing',
  `created` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (`guid`),
  KEY `idx_bnet_account_id` (`bnet_account_id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
