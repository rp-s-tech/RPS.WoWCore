-- Gameobject collection: target restrictions of the reticle spell 1500021 "Указать место".
-- The client shows the ground reticle only for a spell whose SpellTargetRestrictions.Targets has 0x40
-- (a ground point); every retail reticle spell has such a row (1543, 6544, 43265, 73920, 84996).
-- Without it the client casts at once and the gameobject lands at the feet of the player.
-- Run after 2026_12_04_00_collection_place_spell.sql: the spell must exist.
-- Select the HOTFIXES database explicitly; run only with writers stopped.
-- Custom records use VerifiedBuild=0 (DB2DatabaseLoader custom pass).
-- Set @collection_targets_push_id to a reviewed unused positive hotfix push ID before SOURCE.
-- Default 1400008: the highest hotfix_data.Id on the dev database was 1400007 on 2026-12-04.
-- No REPLACE/IGNORE/upsert: an occupied id aborts; reruns intentionally fail.
-- Use a client that stops on SQL errors, never --force. Requires routine privileges.

SET NAMES utf8mb4;
SET @collection_targets_push_id = 1400008;

DELIMITER $$
CREATE PROCEDURE collection_install_place_spell_targets_20261204(IN push_id BIGINT)
BEGIN
    DECLARE EXIT HANDLER FOR SQLEXCEPTION
    BEGIN
        ROLLBACK;
        RESIGNAL;
    END;
    IF push_id IS NULL OR push_id < 1 OR push_id > 2147483647 THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Set an unused positive @collection_targets_push_id first';
    END IF;
    START TRANSACTION;
    IF NOT EXISTS (SELECT 1 FROM `spell_name` WHERE `ID` = 1500021) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Spell 1500021 is missing: apply 2026_12_04_00_collection_place_spell.sql first';
    END IF;
    -- 0xE064A75C = SpellTargetRestrictions (table hash from the client DB2 header).
    IF EXISTS (SELECT 1 FROM `spell_target_restrictions` WHERE `ID` = 1500021 OR `SpellID` = 1500021)
       OR EXISTS (SELECT 1 FROM `hotfix_blob` WHERE `TableHash` = 0xE064A75C AND `RecordId` = 1500021)
       OR EXISTS (SELECT 1 FROM `hotfix_data` WHERE `Id` = push_id OR `UniqueId` = push_id OR (`TableHash` = 0xE064A75C AND `RecordId` = 1500021)) THEN
        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'Target restrictions of spell 1500021 or hotfix push ID already occupied; nothing inserted';
    END IF;
    -- Targets 64 = 0x40, a destination location: the client asks for a ground point with the reticle.
    INSERT INTO `spell_target_restrictions` (`ID`, `DifficultyID`, `ConeDegrees`, `MaxTargets`, `MaxTargetLevel`, `TargetCreatureType`, `Targets`, `Width`, `SpellID`, `VerifiedBuild`) VALUES
        (1500021, 0, 0, 0, 0, 0, 64, 0, 1500021, 0);
    INSERT INTO `hotfix_data` (`Id`, `UniqueId`, `TableHash`, `RecordId`, `Status`, `VerifiedBuild`) VALUES
        (push_id, push_id, 0xE064A75C, 1500021, 1, 0);
    COMMIT;
END$$
DELIMITER ;
CALL collection_install_place_spell_targets_20261204(@collection_targets_push_id);
DROP PROCEDURE collection_install_place_spell_targets_20261204;
