SET NAMES utf8mb4;

-- Gameobject collection: .collection is open to every player (195 = Role: Sec Level Player),
-- .collection add / remove / list / meshprobe are for staff (197 = Role: Gamemaster Commands).

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3068, 'Command: collection'),
(3069, 'Command: collection manage')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(195, 3068),
(197, 3069);
