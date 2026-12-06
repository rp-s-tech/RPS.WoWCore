SET NAMES utf8mb4;

-- GlobalStrings.db2: keep the original string IDs and the native DND flag.
DROP TEMPORARY TABLE IF EXISTS `rps_dnd_ooc_strings`;
CREATE TEMPORARY TABLE `rps_dnd_ooc_strings` LIKE `global_strings`;
ALTER TABLE `rps_dnd_ooc_strings` ADD COLUMN `CacheId` int unsigned NOT NULL DEFAULT 0;
INSERT INTO `rps_dnd_ooc_strings` (`ID`, `BaseTag`, `TagText`, `Flags`, `VerifiedBuild`) VALUES
(9970, 'CHAT_FLAG_DND', '<OOC>', 1, 0),
(11029, 'CHAT_DND_GET', '%s is OOC: ', 1, 0),
(11157, 'DEFAULT_DND_MESSAGE', 'OOC', 1, 0),
(12744, 'MARKED_DND', 'OOC enabled. Message: "%s".', 1, 0),
(12810, 'CLEARED_DND', 'OOC disabled.', 1, 0),
(13131, 'DND', 'OOC', 1, 0);

DROP TEMPORARY TABLE IF EXISTS `rps_dnd_ooc_locales`;
CREATE TEMPORARY TABLE `rps_dnd_ooc_locales` ENGINE=InnoDB AS
SELECT `ID`, `locale`, `TagText_lang`, `VerifiedBuild` FROM `global_strings_locale` WHERE 0;
INSERT INTO `rps_dnd_ooc_locales` (`ID`, `locale`, `TagText_lang`, `VerifiedBuild`)
SELECT s.`ID`, l.`locale`,
       CASE WHEN l.`locale` = 'ruRU' THEN
           CASE s.`ID`
               WHEN 11029 THEN '%s вне роли: '
               WHEN 12744 THEN 'Режим OOC включён. Сообщение: "%s".'
               WHEN 12810 THEN 'Режим OOC выключен.'
               ELSE s.`TagText`
           END
       ELSE s.`TagText` END, 0
FROM `rps_dnd_ooc_strings` s
CROSS JOIN (
    SELECT 'deDE' AS `locale` UNION ALL SELECT 'esES' UNION ALL SELECT 'esMX'
    UNION ALL SELECT 'frFR' UNION ALL SELECT 'itIT' UNION ALL SELECT 'koKR'
    UNION ALL SELECT 'ptBR' UNION ALL SELECT 'ruRU' UNION ALL SELECT 'zhCN' UNION ALL SELECT 'zhTW'
) l;

-- A change to either language needs a new cache ID.
UPDATE `rps_dnd_ooc_strings` s
JOIN `rps_dnd_ooc_locales` l ON l.`ID` = s.`ID` AND l.`locale` = 'ruRU'
SET s.`CacheId` = CRC32(CONCAT('RPS:GlobalStrings:', s.`ID`, ':', s.`TagText`, ':', l.`TagText_lang`)) & 2147483647;

DROP PROCEDURE IF EXISTS `rps_install_dnd_ooc_status_20261206`;
DELIMITER //
CREATE PROCEDURE `rps_install_dnd_ooc_status_20261206`()
BEGIN
    DECLARE first_push BIGINT;
    DECLARE table_hash INT UNSIGNED DEFAULT 0xBF0BC27A;
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;

    START TRANSACTION;

    IF EXISTS (
        SELECT 1 FROM `global_strings` g JOIN `rps_dnd_ooc_strings` s ON g.`ID` = s.`ID`
        WHERE NOT (BINARY g.`BaseTag` <=> BINARY s.`BaseTag`) OR g.`Flags` <> s.`Flags`
           OR (g.`VerifiedBuild` = 0 AND NOT (BINARY g.`TagText` <=> BINARY s.`TagText`))
    ) OR EXISTS (
        SELECT 1 FROM `global_strings_locale` g JOIN `rps_dnd_ooc_locales` s
          ON g.`ID` = s.`ID` AND g.`locale` = s.`locale` AND g.`VerifiedBuild` = 0
        WHERE NOT (BINARY g.`TagText_lang` <=> BINARY s.`TagText_lang`)
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'DND OOC status: GlobalStrings records conflict with existing data';
    END IF;

    IF EXISTS (
        SELECT 1 FROM `hotfix_data` h JOIN `rps_dnd_ooc_strings` s ON h.`UniqueId` = s.`CacheId`
        WHERE h.`TableHash` <> table_hash OR h.`RecordId` <> s.`ID`
           OR h.`Status` <> 1 OR h.`VerifiedBuild` <> 0
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'DND OOC status: cache IDs conflict with existing hotfixes';
    END IF;

    IF EXISTS (
        SELECT 1 FROM `hotfix_data` h JOIN `rps_dnd_ooc_strings` s ON
          h.`TableHash` = table_hash AND h.`RecordId` = s.`ID`
        WHERE h.`VerifiedBuild` = 0 AND h.`UniqueId` <> s.`CacheId`
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'DND OOC status: hotfix records conflict with existing data';
    END IF;

    SELECT GREATEST(COALESCE(MAX(`Id`), 0), 0) + 1 INTO first_push FROM `hotfix_data`;
    IF first_push > 2147483642 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'DND OOC status: no free hotfix push IDs';
    END IF;

    INSERT INTO `global_strings` (`ID`, `BaseTag`, `TagText`, `Flags`, `VerifiedBuild`)
    SELECT `ID`, `BaseTag`, `TagText`, `Flags`, `VerifiedBuild` FROM `rps_dnd_ooc_strings`
    ON DUPLICATE KEY UPDATE `TagText` = `global_strings`.`TagText`;

    INSERT INTO `global_strings_locale` (`ID`, `locale`, `TagText_lang`, `VerifiedBuild`)
    SELECT `ID`, `locale`, `TagText_lang`, `VerifiedBuild` FROM `rps_dnd_ooc_locales`
    ON DUPLICATE KEY UPDATE `TagText_lang` = `global_strings_locale`.`TagText_lang`;

    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`)
    SELECT first_push + ROW_NUMBER() OVER (ORDER BY s.`ID`) - 1, s.`CacheId`, table_hash, s.`ID`, 1, 0
    FROM `rps_dnd_ooc_strings` s
    WHERE NOT EXISTS (
        SELECT 1 FROM `hotfix_data` h WHERE h.`TableHash` = table_hash
          AND h.`RecordId` = s.`ID` AND h.`VerifiedBuild` = 0
    );

    COMMIT;
END//
DELIMITER ;

CALL `rps_install_dnd_ooc_status_20261206`();
DROP PROCEDURE `rps_install_dnd_ooc_status_20261206`;
DROP TEMPORARY TABLE `rps_dnd_ooc_locales`;
DROP TEMPORARY TABLE `rps_dnd_ooc_strings`;
