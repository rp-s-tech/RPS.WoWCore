-- wow_auth. Moderator command role, inherited by GM and administrator.
-- Never attach a role to another feature using one of these IDs.
START TRANSACTION;
INSERT INTO rbac_permissions (id, name) VALUES
(3100, 'Command: rps phase layer info'),
(3101, 'Command: rps phase layer player edit'),
(3102, 'Command: rps phase layer spawn edit')
ON DUPLICATE KEY UPDATE id = rbac_permissions.id;

INSERT INTO rbac_linked_permissions (id, linkedId)
SELECT 198, id FROM rbac_permissions WHERE
    (id = 3100 AND name = 'Command: rps phase layer info') OR
    (id = 3101 AND name = 'Command: rps phase layer player edit') OR
    (id = 3102 AND name = 'Command: rps phase layer spawn edit')
ON DUPLICATE KEY UPDATE linkedId = rbac_linked_permissions.linkedId;
COMMIT;
