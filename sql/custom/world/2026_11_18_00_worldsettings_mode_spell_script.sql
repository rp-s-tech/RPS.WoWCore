-- World settings mode: binds the script of the mode aura 1500020 (spell_noble_next_worldsettings_mode).
-- When the aura appears or goes, the script resends the click state of the player's own gameobjects.
-- Safe to run again.

DELETE FROM `spell_script_names` WHERE `spell_id` = 1500020;
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES
(1500020, 'spell_noble_next_worldsettings_mode');
