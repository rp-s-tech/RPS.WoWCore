SET NAMES utf8mb4;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3080, 'Command: whispers lock'),
(3081, 'Command: whispers gm')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

-- Moderator Commands (198), inherited by higher staff roles.
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(198, 3080),
(198, 3081);
