START TRANSACTION;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
(3086, 'Command: rps pperm slot'),
(3087, 'Command: rps pperm slots'),
(3088, 'Command: rps pperm effects'),
(3089, 'Command: rps sslot')
ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);

INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES
(195, 3086), (195, 3087), (195, 3088), (194, 3089);

COMMIT;
