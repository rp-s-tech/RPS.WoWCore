-- Gameobject collection: proxy gameobject of the reticle spell 1500021.
-- The spell summons it (hotfixes/2026_12_05_00_collection_place_spell_proxy.sql) only so that the client draws
-- a model at the cursor while the player aims. Before each aim the server sends the player this template with
-- the model of the object being placed; the spell script prevents the summon itself.
-- Display 192 (a campfire) is what the client shows if that message did not arrive.
-- Safe to run again.

DELETE FROM `gameobject_template` WHERE `entry` = 1500021;
INSERT INTO `gameobject_template` (`entry`, `type`, `displayId`, `name`, `size`, `VerifiedBuild`) VALUES
(1500021, 5, 192, 'Collection reticle proxy', 1, 0);
