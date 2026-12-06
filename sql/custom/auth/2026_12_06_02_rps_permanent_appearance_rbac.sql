START TRANSACTION;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3082, 'Command: rps pperm scale'),
(3083, 'Command: rps pperm morph'),
(3084, 'Command: rps sscale'),
(3085, 'Command: rps smorph')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

-- 195 = Player, 194 = Moderator (GM level 1).
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(195, 3082),
(195, 3083),
(194, 3084),
(194, 3085);

COMMIT;
