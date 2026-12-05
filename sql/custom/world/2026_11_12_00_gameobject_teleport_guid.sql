-- World settings, teleports: gameobject_teleport.guid is a gameobject spawn id, 64-bit in the core.
SET @gobtele_widen_guid = (
  SELECT IF(
    COUNT(*) = 0,
    'SELECT 1',
    'ALTER TABLE `gameobject_teleport` MODIFY COLUMN `guid` BIGINT UNSIGNED NOT NULL'
  )
  FROM `information_schema`.`COLUMNS`
  WHERE `TABLE_SCHEMA` = DATABASE()
    AND `TABLE_NAME` = 'gameobject_teleport'
    AND `COLUMN_NAME` = 'guid'
    AND `DATA_TYPE` <> 'bigint'
);
PREPARE gobtele_widen_guid_stmt FROM @gobtele_widen_guid;
EXECUTE gobtele_widen_guid_stmt;
DEALLOCATE PREPARE gobtele_widen_guid_stmt;

-- One-off cleanup. Teleports of deleted gameobjects were never removed, and a spawn id can be
-- given to a new gameobject after a restart, which would inherit the old teleport.
-- From now on the core removes them itself: when the gameobject is deleted and at startup.
-- Nothing is deleted while `gameobject` is empty (a world database that is not restored yet).
DELETE t
FROM `gameobject_teleport` t
LEFT JOIN `gameobject` g ON g.`guid` = t.`guid`
WHERE g.`guid` IS NULL
  AND EXISTS (SELECT 1 FROM `gameobject`);
