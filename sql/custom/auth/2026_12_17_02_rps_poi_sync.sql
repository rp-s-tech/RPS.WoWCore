-- Read-only snapshot of the same POIs already broadcast to all players.
INSERT INTO rbac_permissions (id, name) VALUES
(3098, 'Command: poi sync'),
(3099, 'Command: gobject group capabilities')
ON DUPLICATE KEY UPDATE name = VALUES(name);
INSERT IGNORE INTO rbac_linked_permissions (id, linkedId) VALUES (199, 3098), (199, 3099);
