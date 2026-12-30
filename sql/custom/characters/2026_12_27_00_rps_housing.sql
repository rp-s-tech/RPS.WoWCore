-- RPS housing and server collection, characters database, 2026-12-27.
-- Run with game writers stopped. DDL commits implicitly. Stop on the first error.
-- Safe to apply to an empty schema, the pilot schema or a completed installation.
-- The address upgrade preserves ownership and the interior backfill inserts only
-- missing history roots. No routes, grants, currency, model pairs or inventory are seeded.

-- section: property
-- Additional properties only. A scene can be replaced without releasing its account profile.
CREATE TABLE IF NOT EXISTS `rps_property` (
  `propertyId` bigint unsigned NOT NULL,
  `ownerGuid` bigint unsigned NOT NULL,
  `bnetAccountId` int unsigned NOT NULL,
  `profileId` tinyint unsigned NOT NULL,
  `mapId` int unsigned NOT NULL,
  `generation` int unsigned NOT NULL DEFAULT 1,
  PRIMARY KEY (`propertyId`),
  UNIQUE KEY `uq_account_profile` (`bnetAccountId`, `profileId`),
  KEY `idx_owner_account` (`ownerGuid`, `bnetAccountId`, `propertyId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_scene` (
  `propertyId` bigint unsigned NOT NULL,
  `houseId` int unsigned NOT NULL DEFAULT 0,
  `neighborhoodGuid` bigint unsigned NOT NULL DEFAULT 0,
  `plotIndex` tinyint unsigned NOT NULL DEFAULT 0,
  `houseLevel` int unsigned NOT NULL DEFAULT 1,
  `favor` int unsigned NOT NULL DEFAULT 0,
  `settingsFlags` int unsigned NOT NULL DEFAULT 0,
  `exteriorLocked` tinyint unsigned NOT NULL DEFAULT 0,
  `houseSize` tinyint unsigned NOT NULL DEFAULT 2,
  `houseType` int unsigned NOT NULL DEFAULT 0,
  `createTime` int unsigned NOT NULL DEFAULT 0,
  `posX` float NOT NULL DEFAULT 0,
  `posY` float NOT NULL DEFAULT 0,
  `posZ` float NOT NULL DEFAULT 0,
  `facing` float NOT NULL DEFAULT 0,
  `houseName` varchar(64) NOT NULL DEFAULT '',
  `houseDescription` varchar(256) NOT NULL DEFAULT '',
  PRIMARY KEY (`propertyId`),
  CONSTRAINT `fk_property_scene` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_rooms` (
  `propertyId` bigint unsigned NOT NULL,
  `id` bigint unsigned NOT NULL,
  `houseRoomId` int unsigned NOT NULL,
  `slotIndex` int unsigned NOT NULL DEFAULT 0,
  `gridX` int NOT NULL DEFAULT 0,
  `gridY` int NOT NULL DEFAULT 0,
  `floorIndex` int NOT NULL DEFAULT 0,
  `orientation` int unsigned NOT NULL DEFAULT 0,
  `mirrored` tinyint unsigned NOT NULL DEFAULT 0,
  `themeId` int unsigned NOT NULL DEFAULT 0,
  `wallTextureId` int unsigned NOT NULL DEFAULT 0,
  `floorTextureId` int unsigned NOT NULL DEFAULT 0,
  `ceilingTextureId` int unsigned NOT NULL DEFAULT 0,
  `colorOverride` int NOT NULL DEFAULT -1,
  `doorTypeId` int unsigned NOT NULL DEFAULT 0,
  `doorSlot` tinyint unsigned NOT NULL DEFAULT 0,
  `ceilingTypeId` int unsigned NOT NULL DEFAULT 0,
  `ceilingSlot` tinyint unsigned NOT NULL DEFAULT 0,
  `wallThemeId` int unsigned NOT NULL DEFAULT 0,
  `floorThemeId` int unsigned NOT NULL DEFAULT 0,
  `ceilingThemeId` int unsigned NOT NULL DEFAULT 0,
  `doorTypes` varchar(255) NOT NULL DEFAULT '',
  `componentStyles` varchar(1024) NOT NULL DEFAULT '',
  PRIMARY KEY (`propertyId`, `id`),
  KEY `idx_room_id` (`id`),
  CONSTRAINT `fk_property_rooms` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_decor` (
  `propertyId` bigint unsigned NOT NULL,
  `id` bigint unsigned NOT NULL,
  `houseDecorId` int unsigned NOT NULL,
  `posX` float NOT NULL DEFAULT 0,
  `posY` float NOT NULL DEFAULT 0,
  `posZ` float NOT NULL DEFAULT 0,
  `rotX` float NOT NULL DEFAULT 0,
  `rotY` float NOT NULL DEFAULT 0,
  `rotZ` float NOT NULL DEFAULT 0,
  `rotW` float NOT NULL DEFAULT 1,
  `scale` float NOT NULL DEFAULT 1,
  `dyeSlot0` int unsigned NOT NULL DEFAULT 0,
  `dyeSlot1` int unsigned NOT NULL DEFAULT 0,
  `dyeSlot2` int unsigned NOT NULL DEFAULT 0,
  `roomGuid` bigint unsigned NOT NULL DEFAULT 0,
  `locked` tinyint unsigned NOT NULL DEFAULT 0,
  `placementTime` bigint unsigned NOT NULL DEFAULT 0,
  `sourceType` tinyint unsigned NOT NULL DEFAULT 0,
  `sourceValue` varchar(128) NOT NULL DEFAULT '',
  `petGuid` bigint unsigned NOT NULL DEFAULT 0,
  `petFlag` tinyint unsigned NOT NULL DEFAULT 0,
  `parentDecorGuid` bigint unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`propertyId`, `id`),
  KEY `idx_decor_id` (`id`),
  CONSTRAINT `fk_property_decor` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_fixtures` (
  `propertyId` bigint unsigned NOT NULL,
  `fixturePointId` int unsigned NOT NULL,
  `fixtureOptionId` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`propertyId`, `fixturePointId`),
  CONSTRAINT `fk_property_fixtures` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_catalog` (
  `propertyId` bigint unsigned NOT NULL,
  `houseDecorId` int unsigned NOT NULL,
  `quantity` int unsigned NOT NULL DEFAULT 0,
  `sourceType` tinyint unsigned NOT NULL DEFAULT 0,
  `sourceValue` varchar(128) NOT NULL DEFAULT '',
  PRIMARY KEY (`propertyId`, `houseDecorId`),
  CONSTRAINT `fk_property_catalog` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_wmo` (
  `propertyId` bigint unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `posX` float NOT NULL,
  `posY` float NOT NULL,
  `posZ` float NOT NULL,
  `orientation` float NOT NULL,
  PRIMARY KEY (`propertyId`),
  CONSTRAINT `fk_property_wmo` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- section: property_market
-- Pilot scenes stay private until an administrator registers a template and publishes its routes.
-- unitId is the stable address. The template survives buyback, while the
-- current occupant's propertyId belongs to one generation of ownership.
CREATE TABLE IF NOT EXISTS `rps_property_unit` (
  `unitId` bigint unsigned NOT NULL,
  `templateId` bigint unsigned NOT NULL,
  `propertyId` bigint unsigned DEFAULT NULL,
  `ownerGuid` bigint unsigned NOT NULL DEFAULT 0,
  `mapId` int unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `revision` int unsigned NOT NULL,
  `status` tinyint unsigned NOT NULL DEFAULT 0,
  `contract` tinyint unsigned NOT NULL DEFAULT 0,
  `name` varchar(64) NOT NULL,
  `price` int unsigned NOT NULL DEFAULT 0,
  `rent` int unsigned NOT NULL DEFAULT 0,
  `refund` int unsigned NOT NULL DEFAULT 0,
  `periodDays` int unsigned NOT NULL DEFAULT 14,
  `maxDays` int unsigned NOT NULL DEFAULT 28,
  `graceDays` int unsigned NOT NULL DEFAULT 7,
  `paidUntil` bigint unsigned NOT NULL DEFAULT 0,
  `accessMask` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`unitId`),
  UNIQUE KEY `uq_rps_unit_address` (`templateId`,`name`),
  UNIQUE KEY `uq_rps_unit_scene` (`propertyId`),
  KEY `idx_rps_unit_owner` (`ownerGuid`, `unitId`),
  CONSTRAINT `fk_rps_unit_template` FOREIGN KEY (`templateId`) REFERENCES `rps_property` (`propertyId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- A spawn may serve multiple units. Its live runtime GUID is validated on
-- each interaction and is never persisted as a route.
CREATE TABLE IF NOT EXISTS `rps_property_route` (
  `unitId` bigint unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `spawnId` bigint unsigned NOT NULL,
  `mapId` int unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `flags` int unsigned NOT NULL,
  `sortOrder` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`unitId`, `kind`, `spawnId`, `mapId`),
  KEY `idx_rps_route_source` (`kind`, `spawnId`, `mapId`, `sortOrder`),
  CONSTRAINT `fk_rps_route_unit` FOREIGN KEY (`unitId`) REFERENCES `rps_property_unit` (`unitId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

CREATE TABLE IF NOT EXISTS `rps_property_key` (
  `unitId` bigint unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `guestGuid` bigint unsigned NOT NULL,
  `expiresAt` bigint unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`unitId`, `generation`, `guestGuid`),
  KEY `idx_rps_key_guest` (`guestGuid`, `unitId`),
  CONSTRAINT `fk_rps_key_unit` FOREIGN KEY (`unitId`) REFERENCES `rps_property_unit` (`unitId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Immutable receipt of a committed mutation. The nonce disambiguates two
-- competing writers that both observed the same revision.
CREATE TABLE IF NOT EXISTS `rps_property_change` (
  `unitId` bigint unsigned NOT NULL,
  `revision` int unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `actorGuid` bigint unsigned NOT NULL,
  `operation` varchar(96) NOT NULL,
  `nonce` bigint unsigned NOT NULL,
  `createdAt` bigint unsigned NOT NULL,
  PRIMARY KEY (`unitId`, `revision`),
  KEY `idx_rps_change_actor` (`actorGuid`, `createdAt`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- One admission per physical interaction. This records the authorised
-- handoff, not a bypass for a future login or a successful worldport ACK.
CREATE TABLE IF NOT EXISTS `rps_property_admission` (
  `actorGuid` bigint unsigned NOT NULL,
  `interactionId` bigint unsigned NOT NULL,
  `unitId` bigint unsigned NOT NULL,
  `propertyId` bigint unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `spawnId` bigint unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `mapId` int unsigned NOT NULL,
  `returnX` float NOT NULL,
  `returnY` float NOT NULL,
  `returnZ` float NOT NULL,
  `returnO` float NOT NULL,
  `mode` tinyint unsigned NOT NULL,
  `createdAt` bigint unsigned NOT NULL,
  PRIMARY KEY (`actorGuid`,`interactionId`),
  KEY `idx_rps_admission_unit` (`unitId`,`generation`,`createdAt`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- A failed precondition inserts two identical keys in the transaction.
-- A successful transaction never stores a row in this table.
CREATE TABLE IF NOT EXISTS `rps_property_guard` (
  `id` tinyint unsigned NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- section: property_trade
-- Optional test economy for Roleplay.Properties.Trade.Enable.
-- The service never charges player gold or retail currency.
-- A missing character wallet has zero tokens. No balances are granted on install.
CREATE TABLE IF NOT EXISTS `rps_property_trade_wallet` (
  `ownerGuid` bigint unsigned NOT NULL,
  `balance` bigint unsigned NOT NULL DEFAULT 0,
  `revision` bigint unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`ownerGuid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Durable idempotency key and statement for one completed operation.
-- No foreign key to a particular scene: selling archives/deletes that scene.
CREATE TABLE IF NOT EXISTS `rps_property_trade_receipt` (
  `quoteId` bigint unsigned NOT NULL,
  `ownerGuid` bigint unsigned NOT NULL,
  `bnetAccountId` int unsigned NOT NULL,
  `unitId` bigint unsigned NOT NULL,
  `revision` int unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `propertyId` bigint unsigned NOT NULL,
  `profileId` tinyint unsigned NOT NULL,
  `kind` tinyint unsigned NOT NULL,
  `spawnId` bigint unsigned NOT NULL,
  `entry` int unsigned NOT NULL,
  `mapId` int unsigned NOT NULL,
  `operation` varchar(8) NOT NULL,
  `amount` int unsigned NOT NULL,
  `balanceBefore` bigint unsigned NOT NULL,
  `balanceAfter` bigint unsigned NOT NULL,
  `paidUntil` bigint unsigned NOT NULL,
  `createdAt` bigint unsigned NOT NULL,
  PRIMARY KEY (`quoteId`),
  UNIQUE KEY `uq_trade_revision` (`unitId`, `revision`),
  KEY `idx_trade_owner` (`ownerGuid`, `createdAt`, `quoteId`),
  KEY `idx_trade_scene` (`propertyId`, `operation`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- section: property_refund
CREATE TABLE IF NOT EXISTS `rps_property_refund` (
  `propertyId` BIGINT UNSIGNED NOT NULL,
  `quoteId` BIGINT UNSIGNED NOT NULL,
  `ownerGuid` BIGINT UNSIGNED NOT NULL,
  `bnetAccountId` INT UNSIGNED NOT NULL,
  `totalAmount` INT UNSIGNED NOT NULL,
  `remaining` INT UNSIGNED NOT NULL,
  `revision` INT UNSIGNED NOT NULL DEFAULT 0,
  `settledAt` BIGINT UNSIGNED DEFAULT NULL,
  PRIMARY KEY (`propertyId`),
  UNIQUE KEY `uq_property_refund_receipt` (`quoteId`),
  KEY `idx_property_refund_open` (`settledAt`,`propertyId`),
  CONSTRAINT `fk_property_refund_receipt` FOREIGN KEY (`quoteId`) REFERENCES `rps_property_trade_receipt` (`quoteId`),
  CONSTRAINT `chk_property_refund_balance` CHECK (`totalAmount` BETWEEN 1 AND 1000000000 AND `remaining` <= `totalAmount`
    AND ((`remaining` = 0 AND `settledAt` IS NOT NULL) OR (`remaining` > 0 AND `settledAt` IS NULL)))
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS `rps_property_refund_payment` (
  `propertyId` BIGINT UNSIGNED NOT NULL,
  `revision` INT UNSIGNED NOT NULL,
  `amount` INT UNSIGNED NOT NULL,
  `balanceBefore` BIGINT UNSIGNED NOT NULL,
  `balanceAfter` BIGINT UNSIGNED NOT NULL,
  `createdAt` BIGINT UNSIGNED NOT NULL,
  PRIMARY KEY (`propertyId`,`revision`),
  CONSTRAINT `fk_property_refund_payment` FOREIGN KEY (`propertyId`) REFERENCES `rps_property_refund` (`propertyId`),
  CONSTRAINT `chk_property_refund_payment` CHECK (`revision` > 0 AND `amount` > 0
    AND `balanceBefore` + `amount` = `balanceAfter` AND `balanceAfter` <= 1000000000000)
) ENGINE=InnoDB;

-- section: property_transfer
-- Keep this history. Its high-water mark prevents reuse of retired property IDs.
-- One row per purchase, with the sale and the entire scene archived atomically.
CREATE TABLE IF NOT EXISTS `rps_property_transfer` (
  `propertyId` bigint unsigned NOT NULL,
  `templateId` bigint unsigned NOT NULL,
  `unitId` bigint unsigned NOT NULL,
  `generation` int unsigned NOT NULL,
  `ownerGuid` bigint unsigned NOT NULL,
  `bnetAccountId` int unsigned NOT NULL,
  `profileId` tinyint unsigned NOT NULL,
  `mapId` int unsigned NOT NULL,
  `purchasedAt` bigint unsigned NOT NULL,
  `archivedAt` bigint unsigned DEFAULT NULL,
  PRIMARY KEY (`propertyId`),
  UNIQUE KEY `uq_rps_transfer_generation` (`unitId`, `generation`),
  KEY `idx_rps_transfer_owner` (`ownerGuid`, `bnetAccountId`, `archivedAt`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- A pilot catalog row aggregates all copies, remembering only its last source.
-- Compare total stock + placed copies with this immutable delivery manifest.
CREATE TABLE IF NOT EXISTS `rps_property_delivery` (
  `propertyId` bigint unsigned NOT NULL,
  `houseDecorId` int unsigned NOT NULL,
  `quantity` bigint unsigned NOT NULL,
  PRIMARY KEY (`propertyId`, `houseDecorId`),
  CONSTRAINT `fk_property_delivery` FOREIGN KEY (`propertyId`) REFERENCES `rps_property_transfer` (`propertyId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- LIKE copies columns and unique keys but intentionally omits foreign keys.
-- The original tables cascade from the active registry. Archive copies must
-- survive its removal. Mirror future scene column changes here as well.
CREATE TABLE IF NOT EXISTS `rps_property_archive_scene` LIKE `rps_property_scene`;
CREATE TABLE IF NOT EXISTS `rps_property_archive_rooms` LIKE `rps_property_rooms`;
CREATE TABLE IF NOT EXISTS `rps_property_archive_decor` LIKE `rps_property_decor`;
CREATE TABLE IF NOT EXISTS `rps_property_archive_catalog` LIKE `rps_property_catalog`;
CREATE TABLE IF NOT EXISTS `rps_property_archive_fixtures` LIKE `rps_property_fixtures`;
CREATE TABLE IF NOT EXISTS `rps_property_archive_wmo` LIKE `rps_property_wmo`;

-- section: property_addresses
-- Upgrade older markets in place. New installations already have the final schema.
-- Old agreements are renewable (contract 0). Existing unit IDs, routes and keys stay valid.
-- 1 = one-time purchase, 2 = free starter. Both have no expiry.
SET @rps_address_ddl = IF(
  EXISTS (SELECT 1 FROM information_schema.columns
          WHERE table_schema=DATABASE() AND table_name='rps_property_unit' AND column_name='contract'),
  'DO 0',
  'ALTER TABLE `rps_property_unit` ADD COLUMN `contract` tinyint unsigned NOT NULL DEFAULT 0 AFTER `status`'
);
PREPARE rps_address_change FROM @rps_address_ddl;
EXECUTE rps_address_change;
DEALLOCATE PREPARE rps_address_change;

-- Add the replacement first. Its leading templateId supports the existing FK.
-- If an unrelated index owns the target name, ADD UNIQUE KEY fails before
-- the legacy key can be removed.
SET @rps_address_ddl = IF(
  (SELECT COUNT(*)=2 AND COUNT(CASE WHEN non_unique=0 AND sub_part IS NULL AND
          ((seq_in_index=1 AND column_name='templateId') OR (seq_in_index=2 AND column_name='name'))
          THEN 1 END)=2
   FROM information_schema.statistics
   WHERE table_schema=DATABASE() AND table_name='rps_property_unit' AND index_name='uq_rps_unit_address'),
  'DO 0',
  'ALTER TABLE `rps_property_unit` ADD UNIQUE KEY `uq_rps_unit_address` (`templateId`,`name`)'
);
PREPARE rps_address_change FROM @rps_address_ddl;
EXECUTE rps_address_change;
DEALLOCATE PREPARE rps_address_change;

SET @rps_address_ddl = IF(
  (SELECT COUNT(*)=1 AND COUNT(CASE WHEN non_unique=0 AND sub_part IS NULL AND
          seq_in_index=1 AND column_name='templateId' THEN 1 END)=1
   FROM information_schema.statistics
   WHERE table_schema=DATABASE() AND table_name='rps_property_unit' AND index_name='uq_rps_unit_template')
  AND (SELECT COUNT(*)=2 AND COUNT(CASE WHEN non_unique=0 AND sub_part IS NULL AND
          ((seq_in_index=1 AND column_name='templateId') OR (seq_in_index=2 AND column_name='name'))
          THEN 1 END)=2
   FROM information_schema.statistics
   WHERE table_schema=DATABASE() AND table_name='rps_property_unit' AND index_name='uq_rps_unit_address'),
  'ALTER TABLE `rps_property_unit` DROP INDEX `uq_rps_unit_template`',
  'DO 0'
);
PREPARE rps_address_change FROM @rps_address_ddl;
EXECUTE rps_address_change;
DEALLOCATE PREPARE rps_address_change;
SET @rps_address_ddl = NULL;

-- section: property_interiors
-- One immutable link per issued property. The root property defines the
-- permanent interior ID. A UNIQUE predecessor can only be consumed once.
-- Neither link points to a live registry row, so buyback preserves the chain.
CREATE TABLE IF NOT EXISTS `rps_property_interior` (
  `propertyId` bigint unsigned NOT NULL,
  `interiorId` bigint unsigned NOT NULL,
  `previousPropertyId` bigint unsigned DEFAULT NULL,
  PRIMARY KEY (`propertyId`),
  UNIQUE KEY `uq_property_interior_previous` (`previousPropertyId`),
  KEY `idx_property_interior_history` (`interiorId`, `propertyId`),
  CONSTRAINT `fk_property_interior_scene` FOREIGN KEY (`propertyId`) REFERENCES `rps_property_transfer` (`propertyId`),
  CONSTRAINT `fk_property_interior_root` FOREIGN KEY (`interiorId`) REFERENCES `rps_property_transfer` (`propertyId`),
  CONSTRAINT `fk_property_interior_previous` FOREIGN KEY (`previousPropertyId`) REFERENCES `rps_property_transfer` (`propertyId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Existing sold and active properties are independent roots. Reapplying the
-- migration must not turn a restored scene into a second available snapshot.
INSERT INTO `rps_property_interior` (`propertyId`,`interiorId`,`previousPropertyId`)
SELECT t.`propertyId`,t.`propertyId`,NULL
FROM `rps_property_transfer` t
LEFT JOIN `rps_property_interior` i ON i.`propertyId`=t.`propertyId`
WHERE i.`propertyId` IS NULL;

-- section: property_starter
-- A free starter is granted once per
-- Battle.net account. Moving or retiring its scene never grants another claim.
-- Keep this receipt independent of the lifetime of the scene and character.
CREATE TABLE IF NOT EXISTS `rps_property_starter` (
  `bnetAccountId` int unsigned NOT NULL,
  `ownerGuid` bigint unsigned NOT NULL,
  `unitId` bigint unsigned NOT NULL,
  `propertyId` bigint unsigned NOT NULL,
  `quoteId` bigint unsigned NOT NULL,
  `createdAt` bigint unsigned NOT NULL,
  PRIMARY KEY (`bnetAccountId`),
  UNIQUE KEY `uq_property_starter_scene` (`propertyId`),
  UNIQUE KEY `uq_property_starter_quote` (`quoteId`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- section: property_grant
-- Optional event rewards for the test wallet.
-- One allowance per Battle.net account and UTC week beginning on Monday.
CREATE TABLE IF NOT EXISTS `rps_property_grant_week` (
  `bnetAccountId` int unsigned NOT NULL,
  `weekStart` bigint unsigned NOT NULL,
  `granted` int unsigned NOT NULL DEFAULT 0,
  PRIMARY KEY (`bnetAccountId`,`weekStart`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- Keep receipts across week boundaries and character deletion. Replaying a
-- confirmed event for an alt on the same account must never credit it twice.
CREATE TABLE IF NOT EXISTS `rps_property_grant` (
  `bnetAccountId` int unsigned NOT NULL,
  `eventId` varbinary(64) NOT NULL,
  `ownerGuid` bigint unsigned NOT NULL,
  `issuerGuid` bigint unsigned NOT NULL,
  `issuerAccountId` int unsigned NOT NULL,
  `weekStart` bigint unsigned NOT NULL,
  `amount` int unsigned NOT NULL,
  `balanceBefore` bigint unsigned NOT NULL,
  `balanceAfter` bigint unsigned NOT NULL,
  `walletRevision` bigint unsigned NOT NULL,
  `createdAt` bigint unsigned NOT NULL,
  `nonce` bigint unsigned NOT NULL,
  PRIMARY KEY (`bnetAccountId`,`eventId`),
  KEY `idx_grant_owner` (`ownerGuid`,`createdAt`),
  KEY `idx_grant_issuer` (`issuerAccountId`,`createdAt`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- section: property_furnishing
-- Each offer represents the archived placement of one occupancy.
-- Free catalog stock stays with its original owner.
-- activeUnitId = unitId while awaiting a decision. A declined offer retains
-- both nullable fields as NULL. An accepted offer names one new occupancy.
CREATE TABLE IF NOT EXISTS `rps_property_furnishing` (
  `propertyId` bigint unsigned NOT NULL,
  `unitId` bigint unsigned NOT NULL,
  `activeUnitId` bigint unsigned DEFAULT NULL,
  `targetPropertyId` bigint unsigned DEFAULT NULL,
  PRIMARY KEY (`propertyId`),
  UNIQUE KEY `uq_property_furnishing_pending` (`activeUnitId`),
  UNIQUE KEY `uq_property_furnishing_target` (`targetPropertyId`),
  KEY `idx_property_furnishing_unit` (`unitId`),
  CONSTRAINT `fk_property_furnishing_source` FOREIGN KEY (`propertyId`) REFERENCES `rps_property_transfer` (`propertyId`),
  CONSTRAINT `fk_property_furnishing_address` FOREIGN KEY (`unitId`) REFERENCES `rps_property_unit` (`unitId`),
  CONSTRAINT `ck_property_furnishing_pending` CHECK (`activeUnitId` IS NULL OR (`activeUnitId`=`unitId` AND `targetPropertyId` IS NULL)),
  CONSTRAINT `ck_property_furnishing_target` CHECK (`targetPropertyId` IS NULL OR (`targetPropertyId`>0 AND `targetPropertyId`<>`propertyId`))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- targetPropertyId is reserved before the new transfer record is inserted.
-- Both writes belong to the same transaction. An immediate FK to the target
-- would reject every new purchase at the decision step.

-- section: property_resume
-- characters remains the safe outside destination. Never persist runtime instance ids.
CREATE TABLE IF NOT EXISTS `rps_property_resume` (
  `guid` BIGINT UNSIGNED NOT NULL PRIMARY KEY,
  `accountId` INT UNSIGNED NOT NULL,
  `propertyId` BIGINT UNSIGNED NOT NULL,
  `unitId` BIGINT UNSIGNED NOT NULL,
  `generation` INT UNSIGNED NOT NULL,
  `interactionId` BIGINT UNSIGNED NOT NULL,
  `guest` TINYINT UNSIGNED NOT NULL,
  `mapId` INT UNSIGNED NOT NULL,
  `posX` FLOAT NOT NULL,
  `posY` FLOAT NOT NULL,
  `posZ` FLOAT NOT NULL,
  `orientation` FLOAT NOT NULL,
  `outsideMap` INT UNSIGNED NOT NULL,
  `outsideX` FLOAT NOT NULL,
  `outsideY` FLOAT NOT NULL,
  `outsideZ` FLOAT NOT NULL
) ENGINE=InnoDB;

-- section: property_entry
-- Only overrides are stored. Ownership transfer retires the old property.
-- Public interiors and purchases without an override use the template arrival.
CREATE TABLE IF NOT EXISTS `rps_property_entry` (
  `propertyId` BIGINT UNSIGNED NOT NULL,
  `posX` FLOAT NOT NULL,
  `posY` FLOAT NOT NULL,
  `posZ` FLOAT NOT NULL,
  `orientation` FLOAT NOT NULL,
  PRIMARY KEY (`propertyId`),
  CONSTRAINT `fk_property_entry` FOREIGN KEY (`propertyId`) REFERENCES `rps_property` (`propertyId`) ON DELETE CASCADE
) ENGINE=InnoDB;

-- section: world_decor
-- World placements are independent of houses, temporary plots and accounts.
-- creatorGuid never changes. Only the explicit GM transfer changes ownerGuid.
-- Retain removed IDs so an old placement GUID cannot name a new object.
CREATE TABLE IF NOT EXISTS `rps_world_decor` (
  `id` BIGINT UNSIGNED NOT NULL,
  `creatorGuid` BIGINT UNSIGNED NOT NULL,
  `ownerGuid` BIGINT UNSIGNED NOT NULL,
  `mapId` INT UNSIGNED NOT NULL,
  `phaseId` BIGINT UNSIGNED NOT NULL,
  `layerMask` INT UNSIGNED NOT NULL,
  `decorEntry` INT UNSIGNED NOT NULL,
  `posX` FLOAT NOT NULL,
  `posY` FLOAT NOT NULL,
  `posZ` FLOAT NOT NULL,
  `rotX` FLOAT NOT NULL,
  `rotY` FLOAT NOT NULL,
  `rotZ` FLOAT NOT NULL,
  `rotW` FLOAT NOT NULL,
  `scale` FLOAT NOT NULL,
  `revision` BIGINT UNSIGNED NOT NULL,
  `nonce` BIGINT UNSIGNED NOT NULL,
  `removed` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  KEY `idx_world_decor_owner` (`ownerGuid`,`removed`),
  CONSTRAINT `chk_world_decor_identity` CHECK (`id` BETWEEN 1 AND 140737488355327 AND `ownerGuid` > 0 AND `creatorGuid` > 0),
  CONSTRAINT `chk_world_decor_record` CHECK (`revision` > 0 AND `layerMask` > 0 AND `decorEntry` > 0 AND `removed` IN (0,1))
) ENGINE=InnoDB;

-- section: world_decor_grouping
-- An unlinked placement has no row here. Existing world poses and IDs stay intact.
-- The offsets and rotation are relative to the parent, never to the editor room.
CREATE TABLE IF NOT EXISTS `rps_world_decor_link` (
  `childId` BIGINT UNSIGNED NOT NULL,
  `parentId` BIGINT UNSIGNED NOT NULL,
  `localX` DOUBLE NOT NULL,
  `localY` DOUBLE NOT NULL,
  `localZ` DOUBLE NOT NULL,
  `rotX` DOUBLE NOT NULL,
  `rotY` DOUBLE NOT NULL,
  `rotZ` DOUBLE NOT NULL,
  `rotW` DOUBLE NOT NULL,
  PRIMARY KEY (`childId`),
  KEY `idx_world_decor_parent` (`parentId`),
  CONSTRAINT `fk_world_decor_child` FOREIGN KEY (`childId`) REFERENCES `rps_world_decor` (`id`),
  CONSTRAINT `fk_world_decor_parent` FOREIGN KEY (`parentId`) REFERENCES `rps_world_decor` (`id`),
  CONSTRAINT `chk_world_decor_parent` CHECK (`childId` <> `parentId`)
) ENGINE=InnoDB;

-- A stale revision must abort the whole operation. Only a failed precondition
-- attempts to insert two identical keys, so a committed transaction leaves no rows.
CREATE TABLE IF NOT EXISTS `rps_world_decor_guard` (
  `id` TINYINT UNSIGNED NOT NULL,
  PRIMARY KEY (`id`)
) ENGINE=InnoDB;

-- section: world_decor_dyes
-- A removed instance keeps its own colors.
CREATE TABLE IF NOT EXISTS `rps_world_decor_dye` (
  `id` BIGINT UNSIGNED NOT NULL,
  `dye0` INT UNSIGNED NOT NULL DEFAULT 0,
  `dye1` INT UNSIGNED NOT NULL DEFAULT 0,
  `dye2` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`id`),
  CONSTRAINT `fk_world_decor_dye` FOREIGN KEY (`id`) REFERENCES `rps_world_decor` (`id`)
) ENGINE=InnoDB;

-- section: decor_dye_payment
CREATE TABLE IF NOT EXISTS `rps_decor_dye_payment` (
    `actorGuid` BIGINT UNSIGNED NOT NULL,
    `nonce` BIGINT UNSIGNED NOT NULL,
    `item0` INT UNSIGNED NOT NULL,
    `item1` INT UNSIGNED NOT NULL,
    `item2` INT UNSIGNED NOT NULL,
    `state` TINYINT UNSIGNED NOT NULL COMMENT '0 saved without paint, 1 applied, 2 mailed',
    `createdAt` BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (`actorGuid`, `nonce`),
    KEY `idx_dye_recovery` (`state`, `actorGuid`, `nonce`),
    CONSTRAINT `chk_dye_payment` CHECK (`actorGuid` > 0 AND `nonce` > 0 AND `state` <= 2 AND `item0` > 0
        AND (`item1` = 0 OR `item1` >= `item0`) AND (`item2` = 0 OR (`item1` > 0 AND `item2` >= `item1`)))
) ENGINE=InnoDB;

-- section: native_decor_stock
CREATE TABLE IF NOT EXISTS `rps_native_decor_stock` (
    `scopeType` TINYINT UNSIGNED NOT NULL,
    `scopeId` BIGINT UNSIGNED NOT NULL,
    `houseDecorId` INT UNSIGNED NOT NULL,
    `slotIndex` INT UNSIGNED NOT NULL,
    `sourceType` TINYINT UNSIGNED NOT NULL,
    `sourceValue` VARBINARY(512) NOT NULL,
    `dyeSlot0` INT UNSIGNED NOT NULL,
    `dyeSlot1` INT UNSIGNED NOT NULL,
    `dyeSlot2` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`scopeType`, `scopeId`, `houseDecorId`, `slotIndex`),
    CHECK (`scopeType` IN (0,1) AND `scopeId` > 0 AND `houseDecorId` BETWEEN 1 AND 999999
        AND `slotIndex` < 100000 AND `sourceType` IN (0,3,5,6)
        AND `sourceValue` <> _binary'RPS_COLLECTION' AND LOCATE(X'00',`sourceValue`)=0)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS `rps_native_decor_archive_stock` LIKE `rps_native_decor_stock`;

-- section: server_collection
-- Inventory import is separate. Existing GO and decor stores remain independent.
-- One row per copy. Keep sourceKey across transfers, conversions and retirement.
-- An aggregated import uses the source namespace, original key and copy ordinal.
CREATE TABLE IF NOT EXISTS `rps_collection_item` (
  `itemId` BIGINT UNSIGNED NOT NULL,
  `bnetAccountId` INT UNSIGNED NOT NULL,
  `authorGuid` BIGINT UNSIGNED NOT NULL,
  `origin` TINYINT UNSIGNED NOT NULL COMMENT '0 personal, 1 staff, 2 legacy, 3 bound',
  `form` TINYINT UNSIGNED NOT NULL COMMENT '0 GO, 1 decor',
  `goEntry` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Mapping metadata only when form is decor',
  `decorEntry` INT UNSIGNED NOT NULL DEFAULT 0,
  `pairVersion` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 for an unpaired item',
  `dye0` INT UNSIGNED NOT NULL DEFAULT 0,
  `dye1` INT UNSIGNED NOT NULL DEFAULT 0,
  `dye2` INT UNSIGNED NOT NULL DEFAULT 0,
  `state` TINYINT UNSIGNED NOT NULL COMMENT '0 stored, 1 placed, 2 offered, 3 retired, 4 pending',
  `revision` BIGINT UNSIGNED NOT NULL DEFAULT 1,
  `sourceKey` VARBINARY(191) NOT NULL,
  PRIMARY KEY (`itemId`),
  UNIQUE KEY `uq_collection_source` (`sourceKey`),
  KEY `idx_collection_go` (`bnetAccountId`,`state`,`form`,`goEntry`,`itemId`),
  KEY `idx_collection_decor` (`bnetAccountId`,`state`,`form`,`decorEntry`,`itemId`),
  CONSTRAINT `chk_collection_identity` CHECK (`itemId` > 0 AND `authorGuid` > 0 AND `revision` > 0 AND OCTET_LENGTH(`sourceKey`) > 0),
  CONSTRAINT `chk_collection_origin` CHECK (
    (`origin` = 0 AND `bnetAccountId` > 0) OR
    (`origin` IN (1,3) AND `bnetAccountId` = 0 AND `state` IN (1,3,4)) OR
    (`origin` = 2 AND `bnetAccountId` > 0 AND `state` <> 2)
  ),
  CONSTRAINT `chk_collection_state` CHECK (`state` IN (0,1,2,3,4)),
  CONSTRAINT `chk_collection_shelf` CHECK (`state` NOT IN (0,2) OR (`form` = 1 AND `decorEntry` > 0)),
  CONSTRAINT `chk_collection_form` CHECK ((`form` = 0 AND `goEntry` > 0) OR (`form` = 1 AND `decorEntry` > 0)),
  CONSTRAINT `chk_collection_pair` CHECK (`pairVersion` = 0 OR (`goEntry` > 0 AND `decorEntry` > 0))
) ENGINE=InnoDB;

-- A generation change invalidates permissions without creating another object.
-- Pose is in map coordinates for world objects and scene coordinates for a property.
-- World spawn GUIDs and world decor IDs are global within their respective types.
-- A NULL worldObjectId permits reuse of local IDs across property addresses.
CREATE TABLE IF NOT EXISTS `rps_collection_placement` (
  `itemId` BIGINT UNSIGNED NOT NULL,
  `placerGuid` BIGINT UNSIGNED NOT NULL COMMENT 'Current placement owner, independent of the original author',
  `scopeType` TINYINT UNSIGNED NOT NULL COMMENT '0 world, 1 property',
  `scopeId` BIGINT UNSIGNED NOT NULL COMMENT 'World map ID (including 0) or property ID',
  `unitId` BIGINT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'Address, 0 for world or test property',
  `generation` INT UNSIGNED NOT NULL,
  `phaseId` BIGINT UNSIGNED NOT NULL,
  `layerMask` INT UNSIGNED NOT NULL,
  `objectType` TINYINT UNSIGNED NOT NULL COMMENT '0 GO, 1 decor',
  `objectId` BIGINT UNSIGNED NOT NULL,
  `mapId` INT UNSIGNED NOT NULL,
  `posX` FLOAT NOT NULL,
  `posY` FLOAT NOT NULL,
  `posZ` FLOAT NOT NULL,
  `rotX` FLOAT NOT NULL,
  `rotY` FLOAT NOT NULL,
  `rotZ` FLOAT NOT NULL,
  `rotW` FLOAT NOT NULL,
  `scale` FLOAT NOT NULL,
  `worldObjectId` BIGINT UNSIGNED GENERATED ALWAYS AS (CASE WHEN `scopeType` = 0 THEN `objectId` ELSE NULL END) STORED,
  PRIMARY KEY (`itemId`),
  UNIQUE KEY `uq_collection_world_object` (`objectType`,`worldObjectId`),
  UNIQUE KEY `uq_collection_object` (`scopeType`,`scopeId`,`unitId`,`objectType`,`objectId`),
  UNIQUE KEY `uq_collection_scene` (`itemId`,`scopeType`,`scopeId`,`unitId`,`generation`),
  CONSTRAINT `fk_collection_placement_item` FOREIGN KEY (`itemId`) REFERENCES `rps_collection_item` (`itemId`),
  CONSTRAINT `chk_collection_placer` CHECK (`placerGuid` > 0),
  CONSTRAINT `chk_collection_scope` CHECK (
    (`scopeType` = 0 AND `scopeId` = `mapId` AND `unitId` = 0 AND `layerMask` > 0 AND `mapId` NOT IN (2783,5001)) OR
    (`scopeType` = 1 AND `scopeId` > 0 AND `phaseId` = 0 AND `layerMask` = 1 AND `mapId` IN (2783,5001)
      AND ((`unitId` = 0 AND `generation` = 0) OR (`unitId` > 0 AND `generation` > 0)))
  ),
  CONSTRAINT `chk_collection_object` CHECK (`objectType` IN (0,1) AND `objectId` > 0),
  CONSTRAINT `chk_collection_pose` CHECK (`scale` > 0 AND ABS(`rotX`*`rotX` + `rotY`*`rotY` + `rotZ`*`rotZ` + `rotW`*`rotW` - 1) < 0.001)
) ENGINE=InnoDB;

-- Revoke grants before changing a placement's scope or generation.
-- Removing the placement revokes its grants in the same transaction.
CREATE TABLE IF NOT EXISTS `rps_collection_grant` (
  `itemId` BIGINT UNSIGNED NOT NULL,
  `characterGuid` BIGINT UNSIGNED NOT NULL,
  `scopeType` TINYINT UNSIGNED NOT NULL,
  `scopeId` BIGINT UNSIGNED NOT NULL,
  `unitId` BIGINT UNSIGNED NOT NULL DEFAULT 0,
  `generation` INT UNSIGNED NOT NULL,
  `actions` INT UNSIGNED NOT NULL,
  `expiresAt` BIGINT UNSIGNED NOT NULL COMMENT 'Unix seconds, 0 for no expiry',
  `revision` BIGINT UNSIGNED NOT NULL DEFAULT 1,
  PRIMARY KEY (`itemId`,`characterGuid`),
  KEY `idx_collection_grantee` (`characterGuid`,`expiresAt`),
  KEY `idx_collection_grant_scene` (`itemId`,`scopeType`,`scopeId`,`unitId`,`generation`),
  CONSTRAINT `fk_collection_grant_placement` FOREIGN KEY (`itemId`,`scopeType`,`scopeId`,`unitId`,`generation`)
    REFERENCES `rps_collection_placement` (`itemId`,`scopeType`,`scopeId`,`unitId`,`generation`) ON DELETE CASCADE,
  CONSTRAINT `chk_collection_grant` CHECK (`characterGuid` > 0 AND `revision` > 0 AND `scopeType` = 1 AND `actions` = 1)
) ENGINE=InnoDB;

-- Commit with the mutation. Compare the canonical operation and arguments
-- byte for byte before returning a saved result for the same request.
CREATE TABLE IF NOT EXISTS `rps_collection_receipt` (
  `actorGuid` BIGINT UNSIGNED NOT NULL,
  `requestId` BIGINT UNSIGNED NOT NULL,
  `payload` BLOB NOT NULL,
  `result` BLOB NOT NULL,
  `createdAt` BIGINT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`actorGuid`,`requestId`),
  CONSTRAINT `chk_collection_receipt` CHECK (`actorGuid` > 0 AND `requestId` > 0 AND OCTET_LENGTH(`payload`) > 0 AND OCTET_LENGTH(`result`) > 0)
) ENGINE=InnoDB;

-- Each version has a unique mapping in both directions, including disabled rows.
CREATE TABLE IF NOT EXISTS `rps_collection_pair` (
  `version` INT UNSIGNED NOT NULL,
  `goEntry` INT UNSIGNED NOT NULL,
  `decorEntry` INT UNSIGNED NOT NULL,
  `fileDataId` INT UNSIGNED NOT NULL,
  `enabled` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`version`,`goEntry`),
  UNIQUE KEY `uq_collection_pair_decor` (`version`,`decorEntry`),
  CONSTRAINT `chk_collection_pair_model` CHECK (`version` > 0 AND `goEntry` > 0 AND `decorEntry` > 0 AND `fileDataId` > 0 AND `enabled` IN (0,1))
) ENGINE=InnoDB;

-- section: collection_trade
CREATE TABLE IF NOT EXISTS `rps_collection_vendor` (
  `vendorEntry` INT UNSIGNED NOT NULL,
  `decorEntry` INT UNSIGNED NOT NULL,
  `price` BIGINT UNSIGNED NOT NULL,
  `buyback` BIGINT UNSIGNED NOT NULL DEFAULT 0,
  `stock` INT UNSIGNED NOT NULL DEFAULT 0,
  `version` INT UNSIGNED NOT NULL DEFAULT 1,
  PRIMARY KEY (`vendorEntry`,`decorEntry`),
  CONSTRAINT `chk_collection_vendor_entry` CHECK (`vendorEntry` > 0 AND `decorEntry` > 0 AND `version` > 0),
  CONSTRAINT `chk_collection_vendor_price` CHECK (`price` BETWEEN 1 AND 1000000000000 AND `buyback` < `price`)
) ENGINE=InnoDB COMMENT='rps_collection_vendor/v1';

-- A committed receipt is also the immutable journal entry. The fee is the
-- treasury credit, never spendable by a player. NPCs use zero for both IDs.
-- Retain the original purchase receipt, including after a gift or retirement.
CREATE TABLE IF NOT EXISTS `rps_collection_trade` (
  `token` BIGINT UNSIGNED NOT NULL,
  `kind` TINYINT UNSIGNED NOT NULL COMMENT '0 gift, 1 player sale, 2 NPC purchase, 3 NPC buyback',
  `itemId` BIGINT UNSIGNED NOT NULL,
  `revision` BIGINT UNSIGNED NOT NULL COMMENT 'resulting item revision',
  `sellerGuid` BIGINT UNSIGNED NOT NULL,
  `buyerGuid` BIGINT UNSIGNED NOT NULL,
  `sellerAccount` INT UNSIGNED NOT NULL COMMENT 'Battle.net',
  `buyerAccount` INT UNSIGNED NOT NULL COMMENT 'Battle.net',
  `vendorEntry` INT UNSIGNED NOT NULL,
  `version` INT UNSIGNED NOT NULL COMMENT 'quoted vendor version',
  `decorEntry` INT UNSIGNED NOT NULL,
  `dye0` INT UNSIGNED NOT NULL,
  `dye1` INT UNSIGNED NOT NULL,
  `dye2` INT UNSIGNED NOT NULL,
  `price` BIGINT UNSIGNED NOT NULL,
  `fee` BIGINT UNSIGNED NOT NULL,
  `createdAt` BIGINT UNSIGNED NOT NULL,
  `payload` VARBINARY(512) NOT NULL,
  PRIMARY KEY (`token`),
  UNIQUE KEY `uq_collection_trade_revision` (`itemId`,`revision`),
  KEY `idx_collection_trade_seller` (`sellerGuid`,`createdAt`),
  KEY `idx_collection_trade_buyer` (`buyerGuid`,`createdAt`),
  CONSTRAINT `chk_collection_trade_identity` CHECK (
    `token` > 0 AND `itemId` > 0 AND `revision` > 0 AND `decorEntry` > 0 AND OCTET_LENGTH(`payload`) > 0),
  CONSTRAINT `chk_collection_trade_sides` CHECK (
    `sellerGuid` <> `buyerGuid` AND `sellerAccount` <> `buyerAccount` AND
    (`sellerGuid` = 0) = (`kind` = 2) AND (`sellerAccount` = 0) = (`kind` = 2) AND
    (`buyerGuid` = 0) = (`kind` = 3) AND (`buyerAccount` = 0) = (`kind` = 3) AND
    (`vendorEntry` > 0) = (`kind` IN (2,3)) AND (`version` > 0) = (`kind` IN (2,3))),
  CONSTRAINT `chk_collection_trade_payment` CHECK (
    `kind` IN (0,1,2,3) AND (`price` = 0) = (`kind` = 0) AND `price` <= 1000000000000
    AND `fee` = IF(`kind` = 1, (`price` + 19) DIV 20, 0))
) ENGINE=InnoDB COMMENT='rps_collection_trade/v1';

-- section: collection_spawn
-- The character's placement keeps its original identity, dyes and quota.
-- World.gameobject is authoritative for the pose until the reverse operation.
CREATE TABLE IF NOT EXISTS `rps_collection_spawn` (
    `decorId` BIGINT UNSIGNED NOT NULL,
    `spawnId` BIGINT UNSIGNED NOT NULL,
    `goEntry` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`decorId`),
    UNIQUE KEY `uk_collection_spawn_guid` (`spawnId`),
    CONSTRAINT `chk_collection_spawn_ids` CHECK (`decorId` > 0 AND `spawnId` > 0 AND `goEntry` > 0)
) ENGINE=InnoDB;

-- section: collection_group_meta
-- GO facing and model rotation are independent. Retain the facing reference
-- on the decor placement while the original spawn GUID no longer exists.
CREATE TABLE IF NOT EXISTS `rps_collection_group_meta` (
    `decorId` BIGINT UNSIGNED NOT NULL,
    `ownerGuid` BIGINT UNSIGNED NOT NULL,
    `decorEntry` INT UNSIGNED NOT NULL,
    `facing` FLOAT NOT NULL,
    `modelYaw` FLOAT NOT NULL,
    `groupName` VARCHAR(100) NOT NULL DEFAULT '',
    PRIMARY KEY (`decorId`),
    CONSTRAINT `chk_collection_group_meta_ids` CHECK (`decorId` > 0 AND `ownerGuid` > 0 AND `decorEntry` > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- section: collection_blueprint
-- Private, immutable GobBlueprint layouts. A layout describes a scene, never
-- an inventory item. The same account has separate personal and GM libraries.
CREATE TABLE IF NOT EXISTS `rps_collection_blueprint` (
    `blueprintId` BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    `bnetAccountId` INT UNSIGNED NOT NULL,
    `service` TINYINT UNSIGNED NOT NULL,
    `name` VARCHAR(64) NOT NULL,
    `partCount` INT UNSIGNED NOT NULL,
    `requestId` BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (`blueprintId`),
    UNIQUE KEY `uq_blueprint_name` (`bnetAccountId`, `service`, `name`),
    UNIQUE KEY `uq_blueprint_request` (`bnetAccountId`, `service`, `requestId`),
    KEY `idx_blueprint_list` (`bnetAccountId`, `service`, `blueprintId`),
    CONSTRAINT `chk_blueprint_scope` CHECK (`bnetAccountId` > 0 AND `service` IN (0,1) AND `requestId` > 0),
    CONSTRAINT `chk_blueprint_size` CHECK (`partCount` BETWEEN 2 AND 128 AND CHAR_LENGTH(TRIM(`name`)) > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Parent numbers are local to the layout. The single root is part 1.
CREATE TABLE IF NOT EXISTS `rps_collection_blueprint_part` (
    `blueprintId` BIGINT UNSIGNED NOT NULL,
    `partNo` INT UNSIGNED NOT NULL,
    `parentNo` INT UNSIGNED NOT NULL,
    `decorEntry` INT UNSIGNED NOT NULL,
    `posX` DOUBLE NOT NULL,
    `posY` DOUBLE NOT NULL,
    `posZ` DOUBLE NOT NULL,
    `rotX` DOUBLE NOT NULL,
    `rotY` DOUBLE NOT NULL,
    `rotZ` DOUBLE NOT NULL,
    `rotW` DOUBLE NOT NULL,
    `scale` DOUBLE NOT NULL,
    `dye0` INT UNSIGNED NOT NULL,
    `dye1` INT UNSIGNED NOT NULL,
    `dye2` INT UNSIGNED NOT NULL,
    PRIMARY KEY (`blueprintId`, `partNo`),
    CONSTRAINT `fk_blueprint_part_layout` FOREIGN KEY (`blueprintId`)
        REFERENCES `rps_collection_blueprint` (`blueprintId`) ON DELETE CASCADE,
    CONSTRAINT `chk_blueprint_part_order` CHECK ((`partNo` = 1 AND `parentNo` = 0)
        OR (`partNo` BETWEEN 2 AND 128 AND `parentNo` >= 1 AND `parentNo` < `partNo`)),
    CONSTRAINT `chk_blueprint_part_model` CHECK (`decorEntry` > 0 AND `scale` > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;

-- Inserted in the same transaction as the placement or return of the group.
-- Deleting a layout must never clear a consumed operation token.
CREATE TABLE IF NOT EXISTS `rps_collection_blueprint_receipt` (
    `token` BIGINT UNSIGNED NOT NULL,
    `actor` BIGINT UNSIGNED NOT NULL,
    `createdAt` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (`token`),
    CONSTRAINT `chk_blueprint_receipt` CHECK (`token` > 0 AND `actor` > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;
