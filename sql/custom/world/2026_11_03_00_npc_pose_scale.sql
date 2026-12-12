-- An explicit native spawn scale takes precedence over the scale in an old saved pose.
INSERT INTO creature_extra_data (guid, size)
SELECT c.guid, p.size FROM creature c
JOIN saved_npc p ON p.guid = c.guid AND p.entry = c.id
WHERE p.size > 0 AND p.size <> 1
ON DUPLICATE KEY UPDATE size = IF(creature_extra_data.size > 0, creature_extra_data.size, VALUES(size));
