-- Gameobject settings: a note has a title the author writes, like a letter.
-- Notes saved before have an empty title; the window shows "Записка" for them. Safe to run again.

SET @gobnote_add_title = (
  SELECT IF(
    COUNT(*) = 0,
    'ALTER TABLE `gameobject_note` ADD COLUMN `title` VARCHAR(64) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '''' COMMENT ''note title as the author wrote it, up to 64 characters, may be empty'' AFTER `guid`',
    'SELECT 1'
  )
  FROM `information_schema`.`COLUMNS`
  WHERE `TABLE_SCHEMA` = DATABASE()
    AND `TABLE_NAME` = 'gameobject_note'
    AND `COLUMN_NAME` = 'title'
);
PREPARE gobnote_add_title_stmt FROM @gobnote_add_title;
EXECUTE gobnote_add_title_stmt;
DEALLOCATE PREPARE gobnote_add_title_stmt;
