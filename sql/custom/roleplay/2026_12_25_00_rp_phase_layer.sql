-- Roleplay database, after 2026_08_08_00_rp_phase.sql. No backfill:
-- a missing row means layer 1. Phase 0 is the common world, not an rp_phase row.
CREATE TABLE IF NOT EXISTS `rp_phase_layer` (
  `phase_id` BIGINT UNSIGNED NOT NULL,
  `subject_type` TINYINT UNSIGNED NOT NULL COMMENT '0 character, 1 creature, 2 gameobject',
  `subject_id` BIGINT UNSIGNED NOT NULL COMMENT 'character GUID counter or permanent spawn ID',
  `layer_mask` INT UNSIGNED NOT NULL DEFAULT 1,
  PRIMARY KEY (`subject_type`, `subject_id`, `phase_id`),
  CONSTRAINT `chk_rp_phase_layer_subject` CHECK (`subject_type` IN (0, 1, 2) AND `subject_id` > 0),
  CONSTRAINT `chk_rp_phase_layer_mask` CHECK (`layer_mask` > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
