-- World settings, teleports: one row per gameobject spawn.
-- Some databases got gameobject_teleport without a primary key (created before
-- 2026_06_24_01_noble_next_gameobject_teleport.sql). There REPLACE INTO adds a row instead of
-- replacing it, so a spawn collects duplicates. This removes them and adds PRIMARY KEY (guid).
--
-- Which row of a spawn is kept: the first one in storage order, which for a table without a key
-- is the order the rows were inserted. That is the teleport the core last confirmed to the player:
-- every later save failed its read-back check and was reported as an error.
--
-- Works on MariaDB and MySQL. Does nothing when the key is already there. Safe to run again,
-- also after a run that stopped half-way.

SET @gobtele_has_pk = (
  SELECT COUNT(*)
  FROM `information_schema`.`TABLE_CONSTRAINTS`
  WHERE `TABLE_SCHEMA` = DATABASE()
    AND `TABLE_NAME` = 'gameobject_teleport'
    AND `CONSTRAINT_TYPE` = 'PRIMARY KEY'
);
SET @gobtele_has_order = (
  SELECT COUNT(*)
  FROM `information_schema`.`COLUMNS`
  WHERE `TABLE_SCHEMA` = DATABASE()
    AND `TABLE_NAME` = 'gameobject_teleport'
    AND `COLUMN_NAME` = 'dedupe_order'
);

-- 1. Number the rows in storage order: the helper column gets its values in the order the table is read.
SET @gobtele_pk_step = IF(@gobtele_has_pk = 0 AND @gobtele_has_order = 0,
  'ALTER TABLE `gameobject_teleport` ADD COLUMN `dedupe_order` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT, ADD UNIQUE KEY `dedupe_order` (`dedupe_order`)',
  'SELECT 1');
PREPARE gobtele_pk_stmt FROM @gobtele_pk_step;
EXECUTE gobtele_pk_stmt;
DEALLOCATE PREPARE gobtele_pk_stmt;

-- 2. Keep the first row of every spawn.
SET @gobtele_pk_step = IF(@gobtele_has_pk = 0,
  'DELETE later FROM `gameobject_teleport` later JOIN `gameobject_teleport` earlier ON earlier.`guid` = later.`guid` AND earlier.`dedupe_order` < later.`dedupe_order`',
  'SELECT 1');
PREPARE gobtele_pk_stmt FROM @gobtele_pk_step;
EXECUTE gobtele_pk_stmt;
DEALLOCATE PREPARE gobtele_pk_stmt;

-- 3. Drop the helper column and add the key.
SET @gobtele_pk_step = IF(@gobtele_has_pk = 0,
  'ALTER TABLE `gameobject_teleport` DROP COLUMN `dedupe_order`, ADD PRIMARY KEY (`guid`)',
  'SELECT 1');
PREPARE gobtele_pk_stmt FROM @gobtele_pk_step;
EXECUTE gobtele_pk_stmt;
DEALLOCATE PREPARE gobtele_pk_stmt;
