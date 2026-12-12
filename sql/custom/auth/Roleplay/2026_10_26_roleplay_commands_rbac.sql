-- Bootstrap missing Roleplay records without deleting existing grants or account data.
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1002, 'Command: .barber');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1003, 'Command: .castgroup');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1004, 'Command: .castscene');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1360, 'Command: .customnpc set displayid');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1361, 'Command: .customnpc set guild');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1362, 'Command: .customnpc set rank');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1363, 'Command: .customnpc set scale');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1364, 'Command: .customnpc set tameable');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1365, 'Command: .customnpc remove variation');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1398, 'Command: .gobject set scale');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1589, 'Command: .npc set scale');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2101, 'Command: .customnpc create');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2102, 'Command: .customnpc spawn');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2103, 'Command: .customnpc set displayname');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2104, 'Command: .customnpc set face');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2105, 'Command: .customnpc set gender');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2106, 'Command: .customnpc set race');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2107, 'Command: .customnpc set subname');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2108, 'Command: .customnpc equip armor');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2109, 'Command: .customnpc equip left');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2110, 'Command: .customnpc equip ranged');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2111, 'Command: .customnpc equip right');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (2112, 'Command: .customnpc delete');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (3004, 'Command: .gob visible');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1005, 'Command: .typing on');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1006, 'Command: .typing off');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1008, 'Command: .disp');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1009, 'Command: .disp head');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1010, 'Command: .disp shoulders');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1011, 'Command: .disp shirt');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1012, 'Command: .disp chest');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1013, 'Command: .disp waist');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1014, 'Command: .disp legs');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1015, 'Command: .disp feet');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1016, 'Command: .disp wrists');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1017, 'Command: .disp hands');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1018, 'Command: .disp back');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1019, 'Command: .disp tabard');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1020, 'Command: .disp mainhand');
INSERT IGNORE INTO `rbac_permissions` (`id`, `name`) VALUES (1021, 'Command: .disp offhand');

INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1002);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1003);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1004);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1360);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1361);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1362);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1363);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1364);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1365);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1398);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 1589);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2101);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2102);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2103);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2104);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2105);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2106);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2107);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2108);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2109);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2110);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2111);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 2112);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (193, 3004);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1005);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1006);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1008);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1009);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1010);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1011);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1012);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1013);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1014);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1015);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1016);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1017);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1018);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1019);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1020);
INSERT IGNORE INTO `rbac_linked_permissions` (`id`, `linkedId`) VALUES (199, 1021);

-- ----------------------------
-- Table structure for account_bank_coinage
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_bank_coinage`  (
  `battlenetAccountId` int UNSIGNED NOT NULL,
  `coinage` bigint UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`battlenetAccountId`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_bank_item
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_bank_item`  (
  `battlenetAccountId` int UNSIGNED NOT NULL,
  `bag` tinyint UNSIGNED NOT NULL COMMENT 'tab index (0-4)',
  `slot` tinyint UNSIGNED NOT NULL COMMENT 'slot within tab (0-97)',
  `item` bigint UNSIGNED NOT NULL,
  `sourceRealm` int UNSIGNED NOT NULL COMMENT 'realm whose characters database holds the item_instance row',
  PRIMARY KEY (`battlenetAccountId`, `bag`, `slot`) USING BTREE,
  INDEX `idx_item`(`item` ASC) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_bank_tab_settings
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_bank_tab_settings`  (
  `battlenetAccountId` int UNSIGNED NOT NULL,
  `tabId` tinyint UNSIGNED NOT NULL,
  `name` varchar(16) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  `icon` varchar(64) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  `description` varchar(2048) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL DEFAULT '',
  `depositFlags` int NOT NULL DEFAULT 0,
  PRIMARY KEY (`battlenetAccountId`, `tabId`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_data_global
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_data_global`  (
  `accountId` int UNSIGNED NOT NULL,
  `type` tinyint UNSIGNED NOT NULL DEFAULT 0,
  `time` bigint NOT NULL DEFAULT 0,
  `data` longblob NULL,
  PRIMARY KEY (`accountId`, `type`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_realm_transfer
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_realm_transfer`  (
  `accountId` int UNSIGNED NOT NULL,
  `connectKey` int UNSIGNED NOT NULL,
  `characterGuid` bigint UNSIGNED NOT NULL,
  `createTime` bigint NOT NULL,
  PRIMARY KEY (`accountId`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_warband_group_members
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_warband_group_members`  (
  `groupId` bigint UNSIGNED NOT NULL,
  `accountId` int UNSIGNED NOT NULL DEFAULT 0,
  `realmId` int UNSIGNED NOT NULL DEFAULT 1,
  `characterGuid` bigint UNSIGNED NOT NULL,
  `placementId` int UNSIGNED NOT NULL,
  `type` int UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`accountId`, `groupId`, `characterGuid`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for account_warband_groups
-- ----------------------------
CREATE TABLE IF NOT EXISTS `account_warband_groups`  (
  `id` bigint UNSIGNED NOT NULL,
  `accountId` int UNSIGNED NOT NULL,
  `realmId` int UNSIGNED NOT NULL DEFAULT 1,
  `orderIndex` tinyint UNSIGNED NOT NULL,
  `name` varchar(257) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL,
  `warbandSceneId` int UNSIGNED NOT NULL DEFAULT 0,
  `flags` int UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`accountId`, `id`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for realm_character_schemas
-- ----------------------------
CREATE TABLE IF NOT EXISTS `realm_character_schemas`  (
  `realmId` int UNSIGNED NOT NULL,
  `schemaName` varchar(64) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci NOT NULL,
  PRIMARY KEY (`realmId`) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci ROW_FORMAT = Dynamic;

-- ----------------------------
-- Table structure for realmcharacters
-- ----------------------------
CREATE TABLE IF NOT EXISTS `realmcharacters`  (
  `realmid` int UNSIGNED NOT NULL DEFAULT 0,
  `acctid` int UNSIGNED NOT NULL,
  `numchars` tinyint UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`realmid`, `acctid`) USING BTREE,
  INDEX `acctid`(`acctid` ASC) USING BTREE
) ENGINE = InnoDB CHARACTER SET = utf8mb4 COLLATE = utf8mb4_unicode_ci COMMENT = 'Realm Character Tracker' ROW_FORMAT = Dynamic;
