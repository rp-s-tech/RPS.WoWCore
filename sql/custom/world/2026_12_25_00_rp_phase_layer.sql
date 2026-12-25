-- wow_world. Avoid bare pipes: the WoW chat renderer interprets them as formatting.
START TRANSACTION;

UPDATE trinity_string SET
content_default = 'RP phases: .rps phase list, info, enter, leave, goto.\nManagement: create, invite, revoke, set, spawn, archive, unarchive, reload.\nLayers: .rps phase layer info. Help: .help rps phase layer',
content_loc8 = 'RP-фазы: .rps phase list, info, enter, leave, goto.\nУправление: create, invite, revoke, set, spawn, archive, unarchive, reload.\nСлои: .rps phase layer info. Справка: .help rps phase layer'
WHERE entry = 11130;

UPDATE trinity_string SET
content_default = '.rps phase spawn info, assign, clear\n.npc set rps phase set 12345 7\n.gobject set rps phase del 67890 7\nOne phase per spawn. add assigns, set moves, del clears the specified phase. Applies to the entire object group.',
content_loc8 = '.rps phase spawn info, assign, clear\n.npc set rps phase set 12345 7\n.gobject set rps phase del 67890 7\nОдна фаза на спавн. add назначает, set переносит, del снимает указанную фазу. У группы объектов меняется фаза всей группы.'
WHERE entry = 11140;

UPDATE trinity_string SET content_default = REPLACE(content_default, '|', ' / '),
    content_loc8 = REPLACE(content_loc8, '|', ' / ')
WHERE entry IN (11132,11136,11141,11142,11143,11144,11146);

INSERT INTO trinity_string (entry, content_default, content_loc8) VALUES
(11156,
'Use your target or clear it for self. Layer numbers: 1 to 32.\n.rps phase layer set 2   - only 2\n.rps phase layer add 1 3   - add 1 and 3\n.rps phase layer del 3   - remove 3\n.rps phase layer info   - inspect. reset returns to 1.\n.npc set rps layer set 12345 1 2\n.gobject set rps layer add 67890 2\nFor a single RP phase use phase instead of layer. Editor: /nnlayers.',
'С целью - игрок или НИП. Без цели - вы. Номера слоёв от 1 до 32.\n.rps phase layer set 2   - оставить только 2\n.rps phase layer add 1 3   - добавить 1 и 3\n.rps phase layer del 3   - снять 3\n.rps phase layer info   - проверить. reset возвращает в 1.\n.npc set rps layer set 12345 1 2\n.gobject set rps layer add 67890 2\nДля одной RP-фазы вместо layer используйте phase. Окно: /nnlayers.')
ON DUPLICATE KEY UPDATE content_default = VALUES(content_default), content_loc8 = VALUES(content_loc8);
COMMIT;
