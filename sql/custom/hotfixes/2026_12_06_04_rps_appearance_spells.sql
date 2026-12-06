-- Instant self-casts. The server SpellScript switches the appearance on the DUMMY hit.
-- Verify 1500030..1500032 against the deployed client/server DB2 data before installation.
SET NAMES utf8mb4;

DROP PROCEDURE IF EXISTS rps_install_appearance_spells_20261206;
DELIMITER $$
CREATE PROCEDURE rps_install_appearance_spells_20261206()
BEGIN
    DECLARE first_push BIGINT UNSIGNED;
    DECLARE blocked_unique BIGINT UNSIGNED;
    DECLARE description_en VARCHAR(255) DEFAULT 'Toggle this appearance. Configure model, size and effect with .rps pperm slot.';
    DECLARE description_ru VARCHAR(255) DEFAULT 'Принимает выбранный облик. Повторное применение снимает его. Настройка модели, размера и эффекта: .rps pperm slot.';
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;

    START TRANSACTION;
    IF EXISTS (SELECT 1 FROM `spell` WHERE `ID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_locale` WHERE `ID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_name` WHERE `ID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_name_locale` WHERE `ID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_misc` WHERE `ID` BETWEEN 1500030 AND 1500032 OR `SpellID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_effect` WHERE `ID` BETWEEN 1500030 AND 1500032 OR `SpellID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_shapeshift` WHERE `SpellID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `spell_x_spell_visual` WHERE `SpellID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `hotfix_blob` WHERE `TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `hotfix_data` WHERE `TableHash` IN (0x46C66698, 0xC603EE28, 0xF04238A5, 0xE111669E) AND `RecordId` BETWEEN 1500030 AND 1500032) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Appearance spell ID collision (1500030..1500032)';
    END IF;

    SELECT GREATEST(COALESCE(MAX(`Id`), 0), 1400007) + 1
      INTO first_push FROM `hotfix_data`;
    find_push_range: LOOP
        IF first_push > 2147483636 THEN
            SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Appearance hotfix push IDs exhausted';
        END IF;
        SELECT MAX(`UniqueId`) INTO blocked_unique FROM `hotfix_data` WHERE `UniqueId` BETWEEN first_push AND first_push + 11;
        IF blocked_unique IS NULL THEN LEAVE find_push_range; END IF;
        SET first_push = blocked_unique + 1;
    END LOOP;

    INSERT INTO `spell_name` (`ID`, `Name`, `VerifiedBuild`) VALUES
    (1500030, 'Appearance I', 0), (1500031, 'Appearance II', 0), (1500032, 'Appearance III', 0);
    INSERT INTO `spell_name_locale` (`ID`, `locale`, `Name_lang`, `VerifiedBuild`) VALUES
    (1500030, 'ruRU', 'Облик I', 0), (1500031, 'ruRU', 'Облик II', 0), (1500032, 'ruRU', 'Облик III', 0);

    INSERT INTO `spell` (`ID`, `NameSubtext`, `Description`, `AuraDescription`, `VerifiedBuild`) VALUES
    (1500030, '', description_en, '', 0), (1500031, '', description_en, '', 0), (1500032, '', description_en, '', 0);
    INSERT INTO `spell_locale` (`ID`, `locale`, `NameSubtext_lang`, `Description_lang`, `AuraDescription_lang`, `VerifiedBuild`) VALUES
    (1500030, 'ruRU', '', description_ru, '', 0), (1500031, 'ruRU', '', description_ru, '', 0), (1500032, 'ruRU', '', description_ru, '', 0);

    -- Allow while mounted, preserve action-sensitive auras such as stealth, and suppress procs on both sides.
    INSERT INTO `spell_misc` (`ID`, `Attributes1`, `Attributes3`, `Attributes4`, `CastingTimeIndex`, `RangeIndex`, `SchoolMask`, `SpellIconFileDataID`, `SpellID`, `VerifiedBuild`) VALUES
    (1500030, 0x01000000, 0x10000000, 0x00030000, 1, 1, 1, 132115, 1500030, 0),
    (1500031, 0x01000000, 0x10000000, 0x00030000, 1, 1, 1, 132276, 1500031, 0),
    (1500032, 0x01000000, 0x10000000, 0x00030000, 1, 1, 1, 136071, 1500032, 0);
    INSERT INTO `spell_effect` (`ID`, `Effect`, `EffectIndex`, `ImplicitTarget1`, `SpellID`, `VerifiedBuild`) VALUES
    (1500030, 3, 0, 1, 1500030, 0), (1500031, 3, 0, 1, 1500031, 0), (1500032, 3, 0, 1, 1500032, 0);

    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`)
    SELECT `push`, `push`, `hash`, `record`, 1, 0
    FROM (
        SELECT first_push + (s.`ID` - 1500030) * 4 + h.`offset` AS `push`, h.`hash`, s.`ID` AS `record`
        FROM `spell_name` s
        CROSS JOIN (
            SELECT 0 AS `offset`, 0x46C66698 + 0 AS `hash`
            UNION ALL SELECT 1, 0xC603EE28 + 0
            UNION ALL SELECT 2, 0xF04238A5 + 0
            UNION ALL SELECT 3, 0xE111669E + 0
        ) h
        WHERE s.`ID` BETWEEN 1500030 AND 1500032 AND s.`VerifiedBuild` = 0
    ) pushes;
    COMMIT;
END$$
DELIMITER ;

CALL rps_install_appearance_spells_20261206();
DROP PROCEDURE rps_install_appearance_spells_20261206;
