-- Gameobject collection: reticle spell 1500021 "Указать место". The player picks a ground point within 40 yd,
-- the server puts there the gameobject chosen in the collection window (.collection).
-- Spell range 1500020..1500029 is reserved for the world settings feature.
-- Select the HOTFIXES database explicitly; run only with writers stopped.
-- Custom records use VerifiedBuild=0 (DB2DatabaseLoader custom pass).
-- First verify the deployed client/server DB2 IDs; SQL cannot inspect those files.
-- Set @collection_push_id to a reviewed unused positive hotfix push range start (4 IDs) before SOURCE.
-- Default 1400004..1400007: the highest hotfix_data.Id on the dev database was 1400003 on 2026-12-04.
-- No REPLACE/IGNORE/upsert: any occupied id aborts; reruns intentionally fail.
-- Use a client that stops on SQL errors, never --force. Requires routine privileges.
-- The file is UTF-8: the client must send it as utf8mb4, otherwise the Russian strings are stored double-encoded.

SET NAMES utf8mb4;
SET @collection_push_id = 1400004;

DELIMITER $$
CREATE PROCEDURE collection_install_place_spell_20261204(IN push_id BIGINT)
BEGIN
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;
    IF push_id IS NULL OR push_id < 1 OR push_id > 2147483644 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Set an unused positive @collection_push_id first';
    END IF;
    START TRANSACTION;
    IF EXISTS (SELECT 1 FROM `artifact_power_rank` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `azerite_power` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `flight_capability` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `glyph_bindable_spell` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `glyph_properties` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `guild_perk_spells` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `item_effect` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `item_set_spell` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `journal_encounter_section` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `liquid_type` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `maw_power` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `pvp_talent` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `soulbind_conduit_rank` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `specialization_spells` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell` WHERE `ID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_locale` WHERE `ID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_aura_options` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_aura_restrictions` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_casting_requirements` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_categories` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_class_options` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_cooldowns` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_effect` WHERE `ID` = 1500021 OR `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_empower` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_equipped_items` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_interrupts` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_label` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_learn_spell` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_levels` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_misc` WHERE `ID` = 1500021 OR `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_name` WHERE `ID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_name_locale` WHERE `ID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_power` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_reagents` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_reagents_currency` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_scaling` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_shapeshift` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_target_restrictions` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_totems` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `spell_x_spell_visual` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `talent` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `trait_definition` WHERE `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `hotfix_blob` WHERE `TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` = 1500021)
       OR EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` BETWEEN push_id AND push_id + 3 OR `UniqueId` BETWEEN push_id AND push_id + 3 OR (`TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` = 1500021)) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Spell 1500021 or hotfix push ID already occupied; nothing inserted';
    END IF;
    INSERT INTO `spell_name` (`ID`, `Name`, `VerifiedBuild`) VALUES
        (1500021, 'Указать место', 0);
    INSERT INTO `spell_name_locale` (`ID`, `locale`, `Name_lang`, `VerifiedBuild`) VALUES
        (1500021, 'ruRU', 'Указать место', 0);
    INSERT INTO `spell` (`ID`, `NameSubtext`, `Description`, `AuraDescription`, `VerifiedBuild`) VALUES
        (1500021, '', 'Укажите точку на земле: туда встанет объект из вашей коллекции.', '', 0);
    INSERT INTO `spell_locale` (`ID`, `locale`, `NameSubtext_lang`, `Description_lang`, `AuraDescription_lang`, `VerifiedBuild`) VALUES
        (1500021, 'ruRU', '', 'Укажите точку на земле: туда встанет объект из вашей коллекции.', '', 0);
    -- Instant, no cost, no cooldown or GCD records. RangeIndex 5 = 40 yd (SpellRange.db2).
    -- No attributes: an ordinary known spell, so a secure button can cast it.
    -- Icon 236188 = Ability_Hunter_MarkedForDeath.
    INSERT INTO `spell_misc` (`ID`, `CastingTimeIndex`, `RangeIndex`, `SchoolMask`, `SpellIconFileDataID`, `SpellID`, `VerifiedBuild`) VALUES
        (1500021, 1, 5, 1, 236188, 1500021, 0);
    -- Effect 3 = DUMMY, ImplicitTarget1 87 = a ground point picked with the reticle (as retail 818, 41443),
    -- EffectRadiusIndex1 15 = 3 yd reticle (SpellRadius.db2). The script of the spell does the work.
    INSERT INTO `spell_effect` (`ID`, `Effect`, `EffectIndex`, `EffectRadiusIndex1`, `ImplicitTarget1`, `SpellID`, `VerifiedBuild`) VALUES
        (1500021, 3, 0, 15, 87, 1500021, 0);
    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
        (push_id + 0, push_id + 0, 0x46C66698, 1500021, 1, 0),
        (push_id + 1, push_id + 1, 0xC603EE28, 1500021, 1, 0),
        (push_id + 2, push_id + 2, 0xF04238A5, 1500021, 1, 0),
        (push_id + 3, push_id + 3, 0xE111669E, 1500021, 1, 0);
    COMMIT;
END$$
DELIMITER ;
CALL collection_install_place_spell_20261204(@collection_push_id);
DROP PROCEDURE collection_install_place_spell_20261204;
