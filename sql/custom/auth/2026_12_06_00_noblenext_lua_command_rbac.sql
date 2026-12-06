SET NAMES utf8mb4;

START TRANSACTION;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3070, 'Command: rps camera'),
(3071, 'Command: rps actioncam'),
(3072, 'Command: rps group targetcam'),
(3073, 'Command: rps group selfcam'),
(3074, 'Command: rps group streamcam'),
(3075, 'Command: rps group stopcam'),
(3076, 'Command: rps paura'),
(3077, 'Command: rps taura'),
(3078, 'Command: rps pemote'),
(3079, 'RPS: Use group cameras without being leader or assistant')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

-- Remove the previous defaults if this migration was already applied.
DELETE FROM `rbac_linked_permissions`
WHERE (`id` = 195 AND `linkedId` IN (3070, 3077))
   OR (`id` = 194 AND `linkedId` = 3079);

-- 195 = Player, 194 = Moderator (GM level 1), 193 = Gamemaster (GM level 2).
-- Group commands are available to players; Lua requires leader or raid assistant
-- unless the caller has the separate override. Group membership is always required.
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(193, 3070),
(195, 3071),
(195, 3072),
(195, 3073),
(195, 3074),
(195, 3075),
(195, 3076),
(194, 3077),
(195, 3078),
(193, 3079);

COMMIT;
