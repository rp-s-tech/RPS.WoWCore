SET NAMES utf8mb4;

-- A follow-up to the AFK and DND label hotfixes, including clients that cached DND's old "OOC" reply.
DROP TEMPORARY TABLE IF EXISTS `rps_ooc_messages`;
CREATE TEMPORARY TABLE `rps_ooc_messages` (
    `ID` int unsigned PRIMARY KEY,
    `BaseTag` varchar(32) NOT NULL,
    `TagText` varchar(64) NOT NULL,
    `TextRu` varchar(64) NOT NULL,
    `CacheId` int unsigned NOT NULL DEFAULT 0
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
INSERT INTO `rps_ooc_messages` (`ID`, `BaseTag`, `TagText`, `TextRu`) VALUES
(11156, 'DEFAULT_AFK_MESSAGE', 'OOC - Away', 'ООС - Отсутствует'),
(11157, 'DEFAULT_DND_MESSAGE', 'OOC - Do not disturb', 'ООС - Не беспокоить');
UPDATE `rps_ooc_messages`
SET `CacheId` = CRC32(CONCAT('RPS:GlobalStrings:', `ID`, ':', `TagText`, ':', `TextRu`)) & 2147483647;

DROP TEMPORARY TABLE IF EXISTS `rps_ooc_message_locales`;
CREATE TEMPORARY TABLE `rps_ooc_message_locales` ENGINE=InnoDB AS
SELECT `ID`, `locale`, `TagText_lang`, `VerifiedBuild` FROM `global_strings_locale` WHERE 0;
INSERT INTO `rps_ooc_message_locales` (`ID`, `locale`, `TagText_lang`, `VerifiedBuild`)
SELECT s.`ID`, l.`locale`, IF(l.`locale` = 'ruRU', s.`TextRu`, s.`TagText`), 0
FROM `rps_ooc_messages` s
CROSS JOIN (
    SELECT 'deDE' AS `locale` UNION ALL SELECT 'esES' UNION ALL SELECT 'esMX'
    UNION ALL SELECT 'frFR' UNION ALL SELECT 'itIT' UNION ALL SELECT 'koKR'
    UNION ALL SELECT 'ptBR' UNION ALL SELECT 'ruRU' UNION ALL SELECT 'zhCN' UNION ALL SELECT 'zhTW'
) l;

DROP PROCEDURE IF EXISTS `rps_install_ooc_default_messages_20261206`;
DELIMITER //
CREATE PROCEDURE `rps_install_ooc_default_messages_20261206`()
BEGIN
    DECLARE first_push BIGINT;
    DECLARE table_hash INT UNSIGNED DEFAULT 0xBF0BC27A;
    DECLARE old_dnd_cache INT UNSIGNED DEFAULT (CRC32('RPS:GlobalStrings:11157:OOC:OOC') & 2147483647);
    DECLARE EXIT HANDLER FOR SQLEXCEPTION BEGIN ROLLBACK; RESIGNAL; END;

    START TRANSACTION;

    IF EXISTS (
        SELECT 1 FROM `global_strings` g JOIN `rps_ooc_messages` s ON g.`ID` = s.`ID`
        WHERE NOT (BINARY g.`BaseTag` <=> BINARY s.`BaseTag`) OR g.`Flags` <> 1
           OR (g.`VerifiedBuild` = 0 AND NOT (BINARY g.`TagText` <=> BINARY s.`TagText`)
               AND NOT (g.`ID` = 11157 AND (BINARY g.`TagText` <=> BINARY 'OOC')))
    ) OR EXISTS (
        SELECT 1 FROM `global_strings_locale` g JOIN `rps_ooc_message_locales` s
          ON g.`ID` = s.`ID` AND g.`locale` = s.`locale` AND g.`VerifiedBuild` = 0
        WHERE NOT (BINARY g.`TagText_lang` <=> BINARY s.`TagText_lang`)
          AND NOT (g.`ID` = 11157 AND (BINARY g.`TagText_lang` <=> BINARY 'OOC'))
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'OOC messages: GlobalStrings records conflict with existing data';
    END IF;

    IF EXISTS (
        SELECT 1 FROM `hotfix_data` h JOIN `rps_ooc_messages` s ON h.`UniqueId` = s.`CacheId`
        WHERE h.`TableHash` <> table_hash OR h.`RecordId` <> s.`ID`
           OR h.`Status` <> 1 OR h.`VerifiedBuild` <> 0
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'OOC messages: cache IDs conflict with existing hotfixes';
    END IF;

    IF EXISTS (
        SELECT 1 FROM `hotfix_data` h JOIN `rps_ooc_messages` s ON
          h.`TableHash` = table_hash AND h.`RecordId` = s.`ID`
        WHERE h.`VerifiedBuild` = 0 AND h.`UniqueId` <> s.`CacheId`
          AND NOT (h.`RecordId` = 11157 AND h.`UniqueId` = old_dnd_cache AND h.`Status` = 1)
    ) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'OOC messages: hotfix records conflict with existing data';
    END IF;

    SELECT GREATEST(COALESCE(MAX(`Id`), 0), 0) + 1 INTO first_push FROM `hotfix_data`;
    IF first_push > 2147483646 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'OOC messages: no free hotfix push IDs';
    END IF;

    INSERT INTO `global_strings` (`ID`, `BaseTag`, `TagText`, `Flags`, `VerifiedBuild`)
    SELECT `ID`, `BaseTag`, `TagText`, 1, 0 FROM `rps_ooc_messages`
    ON DUPLICATE KEY UPDATE `TagText` = VALUES(`TagText`);

    INSERT INTO `global_strings_locale` (`ID`, `locale`, `TagText_lang`, `VerifiedBuild`)
    SELECT `ID`, `locale`, `TagText_lang`, `VerifiedBuild` FROM `rps_ooc_message_locales`
    ON DUPLICATE KEY UPDATE `TagText_lang` = VALUES(`TagText_lang`);

    DELETE FROM `hotfix_data`
    WHERE `TableHash` = table_hash AND `RecordId` = 11157 AND `UniqueId` = old_dnd_cache
      AND `Status` = 1 AND `VerifiedBuild` = 0;

    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`)
    SELECT first_push + (s.`ID` = 11157), s.`CacheId`, table_hash, s.`ID`, 1, 0
    FROM `rps_ooc_messages` s
    WHERE NOT EXISTS (
        SELECT 1 FROM `hotfix_data` h WHERE h.`TableHash` = table_hash
          AND h.`RecordId` = s.`ID` AND h.`VerifiedBuild` = 0
    );

    COMMIT;
END//
DELIMITER ;

CALL `rps_install_ooc_default_messages_20261206`();
DROP PROCEDURE `rps_install_ooc_default_messages_20261206`;
DROP TEMPORARY TABLE `rps_ooc_message_locales`;
DROP TEMPORARY TABLE `rps_ooc_messages`;
