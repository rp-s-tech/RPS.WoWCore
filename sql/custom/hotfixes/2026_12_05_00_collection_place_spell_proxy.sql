-- Gameobject collection: the reticle spell 1500021 now summons the proxy gameobject 1500021
-- (world/2026_12_05_00_collection_reticle_proxy.sql), so the client draws a model at the cursor while aiming.
-- Effect 76 = SUMMON_OBJECT_WILD, EffectMiscValue1 = gameobject entry. The spell script prevents the summon.
-- Back to the old reticle without a model: Effect = 3, EffectMiscValue1 = 0, and a new hotfix_data row.
-- Select the HOTFIXES database explicitly. Clients pick the change up on the next login.
-- Set @collection_push_id to an unused hotfix push id first. Default 1400009: the highest hotfix_data.Id
-- on the dev database was 1400008 on 2026-12-05. No REPLACE/IGNORE: an occupied id aborts.

SET @collection_push_id = 1400009;

UPDATE `spell_effect` SET `Effect` = 76, `EffectMiscValue1` = 1500021 WHERE `ID` = 1500021;
-- TableHash 0x46C66698 = SpellEffect.
INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
(@collection_push_id, @collection_push_id, 0x46C66698, 1500021, 1, 0);
