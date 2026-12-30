-- Auth. Housing, world decor and the server collection share one RBAC update.
-- Keep existing grants, including denials assigned directly to an account.
-- The world editor and decor blueprints reuse permission 3067.
START TRANSACTION;

INSERT INTO `rbac_permissions` (`id`, `name`) VALUES
    (3103, 'Command: rps home'),
    (3104, 'RPS: Manage property entrances'),
    (3105, 'RPS: Manage property offers'),
    (3106, 'RPS: Staff property visit'),
    (3107, 'Command: rps home leave'),
    (3108, 'Command: rps home grant'),
    (3110, 'Command: rps home setentry'),
    (3111, 'Command: worlddecor transfer'),
    (3112, 'Command: worlddecor build'),
    (3114, 'RPS: Server collection library'),
    (3115, 'RPS: Server collection convert'),
    (3116, 'Command: worlddecor editgo')
ON DUPLICATE KEY UPDATE `id` = rbac_permissions.id;

-- Both endpoints must match, even on a case-insensitive auth database.
-- A conflicting ID is left untouched and cannot receive a new link.
INSERT INTO `rbac_linked_permissions` (`id`, `linkedId`)
SELECT r.`id`, p.`id`
FROM `rbac_permissions` AS r
JOIN `rbac_permissions` AS p ON
       (r.`id` = 195 AND p.`id` = 3115)
    OR (r.`id` = 196 AND p.`id` IN (3105, 3108))
    OR (r.`id` = 197 AND p.`id` IN (3103, 3104, 3106, 3111, 3112, 3114, 3116))
    OR (r.`id` = 199 AND p.`id` IN (3107, 3110))
WHERE (
       (r.`id` = 195 AND BINARY r.`name` = 'Role: Sec Level Player')
    OR (r.`id` = 196 AND BINARY r.`name` = 'Role: Administrator Commands')
    OR (r.`id` = 197 AND BINARY r.`name` = 'Role: Gamemaster Commands')
    OR (r.`id` = 199 AND BINARY r.`name` = 'Role: Player Commands')
)
AND (
       (p.`id` = 3103 AND BINARY p.`name` = 'Command: rps home')
    OR (p.`id` = 3104 AND BINARY p.`name` = 'RPS: Manage property entrances')
    OR (p.`id` = 3105 AND BINARY p.`name` = 'RPS: Manage property offers')
    OR (p.`id` = 3106 AND BINARY p.`name` = 'RPS: Staff property visit')
    OR (p.`id` = 3107 AND BINARY p.`name` = 'Command: rps home leave')
    OR (p.`id` = 3108 AND BINARY p.`name` = 'Command: rps home grant')
    OR (p.`id` = 3110 AND BINARY p.`name` = 'Command: rps home setentry')
    OR (p.`id` = 3111 AND BINARY p.`name` = 'Command: worlddecor transfer')
    OR (p.`id` = 3112 AND BINARY p.`name` = 'Command: worlddecor build')
    OR (p.`id` = 3114 AND BINARY p.`name` = 'RPS: Server collection library')
    OR (p.`id` = 3115 AND BINARY p.`name` = 'RPS: Server collection convert')
    OR (p.`id` = 3116 AND BINARY p.`name` = 'Command: worlddecor editgo')
)
ON DUPLICATE KEY UPDATE `linkedId` = rbac_linked_permissions.linkedId;

COMMIT;
