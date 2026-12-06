CREATE TABLE IF NOT EXISTS `rps_character_appearance` (
  `guid` BIGINT UNSIGNED NOT NULL,
  `perm_scale` DOUBLE NOT NULL DEFAULT 1,
  `perm_morph` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`),
  CONSTRAINT `fk_rps_character_appearance_guid` FOREIGN KEY (`guid`) REFERENCES `characters` (`guid`) ON DELETE CASCADE
) ENGINE=InnoDB;
