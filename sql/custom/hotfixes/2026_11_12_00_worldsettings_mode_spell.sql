-- World settings mode aura 1500020 "Режим настройки мира": visible, no timer, cancelable (.worldsettings).
-- Spell range 1500020..1500029 is reserved for the world settings feature.
-- Select the HOTFIXES database explicitly; run only with writers stopped.
-- Custom records use VerifiedBuild=0 (DB2DatabaseLoader custom pass).
-- First verify the deployed client/server DB2 IDs; SQL cannot inspect those files.
-- Set @worldsettings_push_id to a reviewed unused positive hotfix push range start (4 IDs) before SOURCE.
-- Default 1400000..1400003: the highest hotfix_data.Id on the dev database was 1399960 on 2026-11-11.
-- No REPLACE/IGNORE/upsert: any occupied id aborts; reruns intentionally fail.
-- Use a client that stops on SQL errors, never --force. Requires routine privileges.
-- The file is UTF-8: the client must send it as utf8mb4, otherwise the Russian strings are stored double-encoded.

SET NAMES utf8mb4;
SET @worldsettings_push_id = 1400000;

DELIMITER $$
CREATE PROCEDURE worldsettings_install_mode_aura_20261112(IN push_id BIGINT)
BEGIN
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;
    IF push_id IS NULL OR push_id < 1 OR push_id > 2147483644 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Set an unused positive @worldsettings_push_id first';
    END IF;
    START TRANSACTION;
    IF EXISTS (SELECT 1 FROM `artifact_power_rank` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `azerite_power` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `flight_capability` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `glyph_bindable_spell` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `glyph_properties` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `guild_perk_spells` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `item_effect` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `item_set_spell` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `journal_encounter_section` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `liquid_type` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `maw_power` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `pvp_talent` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `soulbind_conduit_rank` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `specialization_spells` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell` WHERE `ID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_locale` WHERE `ID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_aura_options` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_aura_restrictions` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_casting_requirements` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_categories` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_class_options` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_cooldowns` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_effect` WHERE `ID` = 1500020 OR `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_empower` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_equipped_items` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_interrupts` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_label` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_learn_spell` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_levels` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_misc` WHERE `ID` = 1500020 OR `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_name` WHERE `ID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_name_locale` WHERE `ID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_power` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_reagents` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_reagents_currency` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_scaling` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_shapeshift` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_target_restrictions` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_totems` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `spell_x_spell_visual` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `talent` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `trait_definition` WHERE `SpellID` = 1500020)
       OR EXISTS (SELECT 1 FROM `hotfix_blob` WHERE `TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` = 1500020)
       OR EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` BETWEEN push_id AND push_id + 3 OR `UniqueId` BETWEEN push_id AND push_id + 3 OR (`TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` = 1500020)) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Spell 1500020 or hotfix push ID already occupied; nothing inserted';
    END IF;
    INSERT INTO `spell_name` (`ID`, `Name`, `VerifiedBuild`) VALUES
        (1500020, 'Режим настройки мира', 0);
    INSERT INTO `spell_name_locale` (`ID`, `locale`, `Name_lang`, `VerifiedBuild`) VALUES
        (1500020, 'ruRU', 'Режим настройки мира', 0);
    -- The buff tooltip shows AuraDescription; Description is for the spell tooltip.
    INSERT INTO `spell` (`ID`, `NameSubtext`, `Description`, `AuraDescription`, `VerifiedBuild`) VALUES
        (1500020, '', 'Правый клик по своему объекту открывает меню настройки.', 'Правый клик по своему объекту открывает меню настройки.', 0);
    INSERT INTO `spell_locale` (`ID`, `locale`, `NameSubtext_lang`, `Description_lang`, `AuraDescription_lang`, `VerifiedBuild`) VALUES
        (1500020, 'ruRU', '', 'Правый клик по своему объекту открывает меню настройки.', 'Правый клик по своему объекту открывает меню настройки.', 0);
    -- Instant, self range, no cooldown or GCD records. DurationIndex 21 = infinite (SpellDuration.db2: -1).
    -- No attributes: not passive, so it shows among buffs and can be cancelled by right click.
    -- Icon 134063 = INV_Misc_Gear_01.
    INSERT INTO `spell_misc` (`ID`, `CastingTimeIndex`, `DurationIndex`, `RangeIndex`, `SchoolMask`, `SpellIconFileDataID`, `SpellID`, `VerifiedBuild`) VALUES
        (1500020, 1, 21, 1, 1, 134063, 1500020, 0);
    -- Effect 6 = APPLY_AURA, EffectAura 4 = DUMMY, ImplicitTarget1 1 = caster.
    INSERT INTO `spell_effect` (`ID`, `EffectAura`, `Effect`, `EffectIndex`, `ImplicitTarget1`, `SpellID`, `VerifiedBuild`) VALUES
        (1500020, 4, 6, 0, 1, 1500020, 0);
    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
        (push_id + 0, push_id + 0, 0x46C66698, 1500020, 1, 0),
        (push_id + 1, push_id + 1, 0xC603EE28, 1500020, 1, 0),
        (push_id + 2, push_id + 2, 0xF04238A5, 1500020, 1, 0),
        (push_id + 3, push_id + 3, 0xE111669E, 1500020, 1, 0);
    COMMIT;
END$$
DELIMITER ;
CALL worldsettings_install_mode_aura_20261112(@worldsettings_push_id);
DROP PROCEDURE worldsettings_install_mode_aura_20261112;
