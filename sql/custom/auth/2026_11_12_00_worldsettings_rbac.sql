SET NAMES utf8mb4;

-- World settings mode: .worldsettings is open to every player (195 = Role: Sec Level Player).

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3067, 'Command: worldsettings')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(195, 3067);
