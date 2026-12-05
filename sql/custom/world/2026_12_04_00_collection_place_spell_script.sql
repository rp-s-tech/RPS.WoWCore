-- Gameobject collection: binds the script of the reticle spell 1500021 (spell_noble_next_collection_place).
-- The script takes the ground point the player picked and queues it for the world thread.
-- Safe to run again.

DELETE FROM `spell_script_names` WHERE `spell_id` = 1500021;
INSERT INTO `spell_script_names` (`spell_id`, `ScriptName`) VALUES
(1500021, 'spell_noble_next_collection_place');
