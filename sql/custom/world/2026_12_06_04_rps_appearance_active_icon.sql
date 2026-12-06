START TRANSACTION;

INSERT IGNORE INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES
(1500030, 'spell_noble_next_appearance_slot_state'),
(1500031, 'spell_noble_next_appearance_slot_state'),
(1500032, 'spell_noble_next_appearance_slot_state');

-- SPELL_ATTR0_CU_AURA_CANNOT_BE_SAVED: the selected slot is reset at login.
INSERT INTO `spell_custom_attr` (`entry`, `attributes`) VALUES
(1500030, 0x01000000), (1500031, 0x01000000), (1500032, 0x01000000)
ON DUPLICATE KEY UPDATE `attributes` = `spell_custom_attr`.`attributes` | VALUES(`attributes`);

COMMIT;
