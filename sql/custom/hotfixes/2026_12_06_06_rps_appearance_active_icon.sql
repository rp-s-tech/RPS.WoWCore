-- A self aura signals that the same spell is active. Its DUMMY effect leaves appearance to the script.
DROP PROCEDURE IF EXISTS rps_install_appearance_active_icon_20261206;
DELIMITER $$
CREATE PROCEDURE rps_install_appearance_active_icon_20261206()
install_package: BEGIN
    DECLARE first_push BIGINT UNSIGNED;
    DECLARE blocked_unique BIGINT UNSIGNED;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;

    START TRANSACTION;
    IF (SELECT COUNT(*) FROM `spell_misc` WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0
        AND `DurationIndex` = 21 AND `SpellIconFileDataID` = 1723991 AND `ActiveIconFileDataID` = 136116 AND (`Attributes4` & 0x00100000) <> 0) = 3
       AND (SELECT COUNT(*) FROM `spell_effect` WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0
        AND `EffectIndex` = 0 AND `Effect` = 6 AND `EffectAura` = 4 AND `ImplicitTarget1` = 1) = 3 THEN
        COMMIT;
        LEAVE install_package;
    END IF;

    IF (SELECT COUNT(*) FROM `spell_misc` WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0) <> 3
       OR (SELECT COUNT(*) FROM `spell_effect` WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0
        AND `EffectIndex` = 0 AND `Effect` = 3 AND `ImplicitTarget1` = 1) <> 3 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Expected three original appearance DUMMY spells';
    END IF;

    SELECT COALESCE(MAX(`Id`), 0) + 1 INTO first_push FROM `hotfix_data`;
    find_push_range: LOOP
        IF first_push > 2147483642 THEN
            SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Appearance active icon hotfix push IDs exhausted';
        END IF;
        SELECT MAX(`UniqueId`) INTO blocked_unique FROM `hotfix_data` WHERE `UniqueId` BETWEEN first_push AND first_push + 5;
        IF blocked_unique IS NULL THEN LEAVE find_push_range; END IF;
        SET first_push = blocked_unique + 1;
    END LOOP;

    -- 21 is the permanent duration used by class forms. Retain the selected slot through death.
    UPDATE `spell_misc`
    SET `DurationIndex` = 21, `SpellIconFileDataID` = 1723991, `ActiveIconFileDataID` = 136116,
        `Attributes4` = `Attributes4` | 0x00100000
    WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0;

    UPDATE `spell_effect` SET `Effect` = 6, `EffectAura` = 4
    WHERE `ID` BETWEEN 1500030 AND 1500032 AND `SpellID` = `ID` AND `VerifiedBuild` = 0 AND `EffectIndex` = 0;

    -- Fresh notices invalidate the original SpellEffect and SpellMisc records in the client cache.
    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
    (first_push, first_push, 0x46C66698, 1500030, 1, 0),
    (first_push + 1, first_push + 1, 0xC603EE28, 1500030, 1, 0),
    (first_push + 2, first_push + 2, 0x46C66698, 1500031, 1, 0),
    (first_push + 3, first_push + 3, 0xC603EE28, 1500031, 1, 0),
    (first_push + 4, first_push + 4, 0x46C66698, 1500032, 1, 0),
    (first_push + 5, first_push + 5, 0xC603EE28, 1500032, 1, 0);
    COMMIT;
END$$
DELIMITER ;

CALL rps_install_appearance_active_icon_20261206();
DROP PROCEDURE rps_install_appearance_active_icon_20261206;
