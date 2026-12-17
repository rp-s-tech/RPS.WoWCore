START TRANSACTION;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3090, 'RPS: View character reputation cases'),
(3091, 'RPS: Edit character reputation'),
(3092, 'RPS: Access secret reputation records'),
(3093, 'RPS: Publish reputation rules'),
(3094, 'Command: reload rps-guild'),
(3095, 'Command: reload rps-factions'),
(3096, 'Command: reload rps-reputation for one character'),
(3097, 'Command: reload rps-reputation for all characters')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

-- Administrator (192) inherits Gamemaster (193). Only administrators reload by default.
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(193, 3090), (193, 3091),
(192, 3092), (192, 3093), (192, 3094), (192, 3095), (192, 3096), (192, 3097);

COMMIT;
