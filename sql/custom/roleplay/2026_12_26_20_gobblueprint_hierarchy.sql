-- Roleplay database, after 2026_08_09_00_gameobject_blueprint.sql.
-- Run before enabling Roleplay.GobBlueprint.Hierarchy.Enable. Each ALTER commits independently.
-- Existing rows retain their orientation convention and their original names, including tombstones.
SET @nn_bp_ddl = IF(EXISTS (
    SELECT 1 FROM information_schema.columns
    WHERE table_schema = DATABASE() AND table_name = 'gameobject_blueprint_member'
      AND column_name = 'size_override'
), 'SELECT 1',
'ALTER TABLE gameobject_blueprint_member
    ADD COLUMN size_override FLOAT NOT NULL DEFAULT -1,
    ADD CONSTRAINT chk_gbp_size CHECK (size_override = -1 OR size_override > 0)');
PREPARE nn_bp_stmt FROM @nn_bp_ddl;
EXECUTE nn_bp_stmt;
DEALLOCATE PREPARE nn_bp_stmt;

-- A soft delete frees the display name. NULL values in the unique index allow more than
-- one historical deletion of the same name without changing the owner or the external key.
SET @nn_bp_ddl = IF(EXISTS (
    SELECT 1 FROM information_schema.columns
    WHERE table_schema = DATABASE() AND table_name = 'gameobject_blueprint'
      AND column_name = 'transform_version'
), 'SELECT 1',
'ALTER TABLE gameobject_blueprint
    ADD COLUMN transform_version TINYINT UNSIGNED NOT NULL DEFAULT 1,
    ADD COLUMN revision BIGINT UNSIGNED NOT NULL DEFAULT 1,
    ADD COLUMN active_name VARCHAR(100) CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci
        GENERATED ALWAYS AS (IF(deleted = 0, name, NULL)) STORED,
    ADD CONSTRAINT chk_gbp_transform CHECK (transform_version IN (1, 2)),
    ADD CONSTRAINT chk_gbp_revision CHECK (revision > 0),
    DROP INDEX uniq_gbp_owner_name,
    ADD UNIQUE KEY uniq_gbp_owner_active_name (owner_account_id, active_name)');
PREPARE nn_bp_stmt FROM @nn_bp_ddl;
EXECUTE nn_bp_stmt;
DEALLOCATE PREPARE nn_bp_stmt;
SET @nn_bp_ddl = NULL;

-- Roll back by disabling the feature in the upgraded server. Preserve the columns and index.
-- A pre-v2 binary cannot interpret rigid rotations or size overrides.
