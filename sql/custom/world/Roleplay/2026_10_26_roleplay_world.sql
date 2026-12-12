-- creature spawn extra data (custom scale per spawn; missing row = default -1 = use creature_template scale)
CREATE TABLE IF NOT EXISTS `creature_extra_data` (
    `guid` BIGINT UNSIGNED NOT NULL,
    `size` FLOAT NOT NULL DEFAULT '-1',
    PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- gameobject spawn extra data (custom scale/visibility per spawn; missing row = defaults -1/150)
CREATE TABLE IF NOT EXISTS `gameobject_extra_data` (
    `guid` BIGINT UNSIGNED NOT NULL,
    `size` FLOAT NOT NULL DEFAULT '-1',
    `visibility` FLOAT NOT NULL DEFAULT '150',
    PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- npc_vendor extra data (custom gold price per vendor item; missing row = default -1 = use item_template buy price)
-- `slot` is a reference copy of npc_vendor.slot for manual lookups; the price stays bound to the
-- item itself, because npc_vendor.slot is not unique (`.npc add item` inserts rows with slot 0)
CREATE TABLE IF NOT EXISTS `npc_vendor_extra_data` (
    `entry` INT UNSIGNED NOT NULL,
    `slot` SMALLINT UNSIGNED NOT NULL DEFAULT '0',
    `item` INT NOT NULL,
    `ExtendedCost` INT UNSIGNED NOT NULL DEFAULT '0',
    `type` TINYINT UNSIGNED NOT NULL DEFAULT '0',
    `OverrideGoldCost` INT NOT NULL DEFAULT '-1',
    PRIMARY KEY (`entry`, `item`, `ExtendedCost`, `type`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Import overrides from installations with the former custom columns.
-- Existing sidecar values take precedence. The legacy columns are left for manual cleanup.
DROP PROCEDURE IF EXISTS `rps_upgrade_world_extra_data`;
DELIMITER //
CREATE PROCEDURE `rps_upgrade_world_extra_data`()
BEGIN
    IF EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE()
        AND table_name = 'creature' AND column_name = 'size') THEN
        INSERT INTO `creature_extra_data` (`guid`, `size`)
        SELECT `guid`, `size` FROM `creature` WHERE `size` > 0
        ON DUPLICATE KEY UPDATE `size` = `creature_extra_data`.`size`;
    END IF;

    IF (SELECT COUNT(*) FROM information_schema.columns WHERE table_schema = DATABASE()
        AND table_name = 'gameobject' AND column_name IN ('size', 'visibility')) = 2 THEN
        INSERT INTO `gameobject_extra_data` (`guid`, `size`, `visibility`)
        SELECT `guid`, `size`, IF(`visibility` = 256, 150, `visibility`)
        FROM `gameobject` WHERE `size` <> -1 OR `visibility` <> 256
        ON DUPLICATE KEY UPDATE `size` = `gameobject_extra_data`.`size`;
    END IF;

    IF EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE()
        AND table_name = 'npc_vendor' AND column_name = 'OverrideGoldCost') THEN
        INSERT INTO `npc_vendor_extra_data` (`entry`, `slot`, `item`, `ExtendedCost`, `type`, `OverrideGoldCost`)
        SELECT `entry`, `slot`, `item`, `ExtendedCost`, `type`, `OverrideGoldCost`
        FROM `npc_vendor` WHERE `OverrideGoldCost` >= 0
        ON DUPLICATE KEY UPDATE `OverrideGoldCost` = `npc_vendor_extra_data`.`OverrideGoldCost`;
    END IF;

    IF NOT EXISTS (SELECT 1 FROM information_schema.columns WHERE table_schema = DATABASE()
        AND table_name = 'item_template_addon' AND column_name = 'ScrappingLootId') THEN
        ALTER TABLE `item_template_addon` ADD COLUMN `ScrappingLootId` INT UNSIGNED DEFAULT 0 AFTER `MaxMoneyLoot`;
    END IF;
END//
DELIMITER ;
CALL `rps_upgrade_world_extra_data`();
DROP PROCEDURE `rps_upgrade_world_extra_data`;
