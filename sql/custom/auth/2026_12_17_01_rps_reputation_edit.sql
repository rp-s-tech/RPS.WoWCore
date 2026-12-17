-- Move case editing to administrators. Keep direct account grants and denies.
INSERT IGNORE INTO rbac_linked_permissions (id, linkedId) VALUES (192, 3091);
DELETE FROM rbac_linked_permissions WHERE id = 193 AND linkedId = 3091;
