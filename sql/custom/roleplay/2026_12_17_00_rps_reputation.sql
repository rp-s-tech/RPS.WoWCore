-- Realm-scoped, immutable versions. The publisher writes a single validated graph
-- per transaction. An empty database grants no knowledge.
CREATE TABLE IF NOT EXISTS rps_reputation_catalog (
    realm_id INT UNSIGNED NOT NULL,
    revision INT UNSIGNED NOT NULL,
    payload LONGTEXT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
    sha256 CHAR(64) CHARACTER SET ascii COLLATE ascii_bin NOT NULL COMMENT 'Digest of original publication before stamping dates',
    publication_id BIGINT UNSIGNED NOT NULL,
    account_id INT UNSIGNED NOT NULL,
    applied_at BIGINT UNSIGNED NOT NULL,
    PRIMARY KEY (realm_id, revision),
    UNIQUE KEY publication (realm_id, publication_id),
    CHECK (revision > 0),
    CHECK (JSON_VALID(payload))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- A single insert is the change, history, and durable request receipt.
-- Guild periods stay in characters and never get frozen in this document.
-- The latest event per character is the full manual state. Never prune the last
-- event, reuse revisions, or update events in place.
CREATE TABLE IF NOT EXISTS rps_reputation_event (
    realm_id INT UNSIGNED NOT NULL,
    character_guid BIGINT UNSIGNED NOT NULL,
    revision INT UNSIGNED NOT NULL,
    catalog_revision INT UNSIGNED NOT NULL,
    account_id INT UNSIGNED NOT NULL,
    actor_guid BIGINT UNSIGNED NOT NULL,
    request_id VARCHAR(64) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    signature TEXT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
    operation VARCHAR(24) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    organization VARCHAR(48) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
    reason VARCHAR(240) NOT NULL,
    created_at BIGINT UNSIGNED NOT NULL,
    summary VARCHAR(512) NOT NULL,
    snapshot MEDIUMTEXT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
    was_secret TINYINT UNSIGNED NOT NULL,
    PRIMARY KEY (realm_id, character_guid, revision),
    UNIQUE KEY receipt (realm_id, account_id, request_id),
    KEY catalog (realm_id, catalog_revision),
    CONSTRAINT fk_rps_rep_catalog FOREIGN KEY (realm_id, catalog_revision)
        REFERENCES rps_reputation_catalog (realm_id, revision),
    CHECK (revision > 0),
    CHECK (was_secret IN (0, 1)),
    CHECK (JSON_VALID(snapshot))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
