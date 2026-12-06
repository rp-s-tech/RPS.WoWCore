-- Publish the three manually learned appearance spells in the General Spellbook tab.
SET NAMES utf8mb4;

DROP PROCEDURE IF EXISTS rps_install_appearance_spellbook_20261206;
DELIMITER $$
CREATE PROCEDURE rps_install_appearance_spellbook_20261206()
install_package: BEGIN
    DECLARE first_push BIGINT UNSIGNED;
    DECLARE blocked_unique BIGINT UNSIGNED;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;

    START TRANSACTION;
    IF (SELECT COUNT(*) FROM `skill_line_ability` WHERE `ID` BETWEEN 1500030 AND 1500032
        AND `Spell` = `ID` AND `SkillLine` = 183 AND `ClassMask` = 16383 AND `AcquireMethod` = 0 AND `VerifiedBuild` = 0) = 3
       AND (SELECT COUNT(DISTINCT `RecordId`) FROM `hotfix_data` WHERE `TableHash` = 0xFF4446F6
        AND `RecordId` BETWEEN 1500030 AND 1500032 AND `Status` = 1 AND `VerifiedBuild` = 0) = 3 THEN
        COMMIT;
        LEAVE install_package;
    END IF;

    IF (SELECT COUNT(*) FROM `spell_name` WHERE `ID` BETWEEN 1500030 AND 1500032 AND `VerifiedBuild` = 0) <> 3 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Install appearance spells 1500030..1500032 first';
    END IF;
    IF EXISTS (SELECT 1 FROM `skill_line_ability` WHERE `ID` BETWEEN 1500030 AND 1500032 OR `Spell` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `skill_line_ability_locale` WHERE `ID` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `hotfix_blob` WHERE `TableHash` = 0xFF4446F6 AND `RecordId` BETWEEN 1500030 AND 1500032)
       OR EXISTS (SELECT 1 FROM `hotfix_data` WHERE `TableHash` = 0xFF4446F6 AND `RecordId` BETWEEN 1500030 AND 1500032) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Appearance spellbook entry collision (1500030..1500032)';
    END IF;

    SELECT COALESCE(MAX(`Id`), 0) + 1 INTO first_push FROM `hotfix_data`;
    find_push_range: LOOP
        IF first_push > 2147483645 THEN
            SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Appearance spellbook hotfix push IDs exhausted';
        END IF;
        SELECT MAX(`UniqueId`) INTO blocked_unique FROM `hotfix_data` WHERE `UniqueId` BETWEEN first_push AND first_push + 2;
        IF blocked_unique IS NULL THEN LEAVE find_push_range; END IF;
        SET first_push = blocked_unique + 1;
    END LOOP;

    INSERT INTO `skill_line_ability` (`AbilityVerb`, `AbilityAllVerb`, `ID`, `SkillLine`, `Spell`, `MinSkillLineRank`, `ClassMask`, `AcquireMethod`, `NumSkillUps`, `VerifiedBuild`) VALUES
    ('', '', 1500030, 183, 1500030, 1, 16383, 0, 1, 0),
    ('', '', 1500031, 183, 1500031, 1, 16383, 0, 1, 0),
    ('', '', 1500032, 183, 1500032, 1, 16383, 0, 1, 0);

    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
    (first_push, first_push, 0xFF4446F6, 1500030, 1, 0),
    (first_push + 1, first_push + 1, 0xFF4446F6, 1500031, 1, 0),
    (first_push + 2, first_push + 2, 0xFF4446F6, 1500032, 1, 0);
    COMMIT;
END$$
DELIMITER ;

CALL rps_install_appearance_spellbook_20261206();
DROP PROCEDURE rps_install_appearance_spellbook_20261206;
