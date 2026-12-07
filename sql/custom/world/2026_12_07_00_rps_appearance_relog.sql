-- The self aura of the selected slot is saved and restored through character_aura.
-- Clear only SPELL_ATTR0_CU_AURA_CANNOT_BE_SAVED from the three appearance spells.
UPDATE `spell_custom_attr`
SET `attributes` = `attributes` & 0xFEFFFFFF
WHERE `entry` BETWEEN 1500030 AND 1500032 AND (`attributes` & 0x01000000) <> 0;
