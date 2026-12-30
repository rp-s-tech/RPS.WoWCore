-- Local MariaDB opt-in. Apply to the characters database only.
-- The two factions share these quest IDs. Record completion, never grant loot.
-- Disable for future characters with DROP TRIGGER IF EXISTS rps_home_intro_on_create;
CREATE TRIGGER IF NOT EXISTS rps_home_intro_on_create
AFTER INSERT ON characters FOR EACH ROW
INSERT INTO character_queststatus_rewarded (guid, quest, active) VALUES
    (NEW.guid, 93057, 1),
    (NEW.guid, 91863, 1),
    (NEW.guid, 91968, 1),
    (NEW.guid, 91969, 1),
    (NEW.guid, 94455, 1),
    (NEW.guid, 89450, 1),
    (NEW.guid, 94210, 1),
    (NEW.guid, 94379, 1)
ON DUPLICATE KEY UPDATE active=1;

CREATE TEMPORARY TABLE rps_intro_ids (quest INT UNSIGNED PRIMARY KEY);
INSERT INTO rps_intro_ids VALUES (93057),(91863),(91968),(91969),(94455),(89450),(94210),(94379);

START TRANSACTION;
INSERT INTO character_queststatus_rewarded (guid, quest, active)
SELECT c.guid, q.quest, 1 FROM characters c CROSS JOIN rps_intro_ids q
WHERE c.deleteDate IS NULL
ON DUPLICATE KEY UPDATE active=1;

DELETE s FROM character_queststatus_objectives_spawn_tracking s
JOIN rps_intro_ids q ON q.quest=s.quest
JOIN characters c ON c.guid=s.guid WHERE c.deleteDate IS NULL;

DELETE s FROM character_queststatus_objectives s
JOIN rps_intro_ids q ON q.quest=s.quest
JOIN characters c ON c.guid=s.guid WHERE c.deleteDate IS NULL;

DELETE s FROM character_queststatus s
JOIN rps_intro_ids q ON q.quest=s.quest
JOIN characters c ON c.guid=s.guid WHERE c.deleteDate IS NULL;
COMMIT;
DROP TEMPORARY TABLE rps_intro_ids;
