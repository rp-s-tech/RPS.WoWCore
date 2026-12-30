-- Characters, on a stopped realm or consistent snapshot after the collection
-- and world decor migrations. Every BLOCK result must be empty before startup.
-- Check the Battle.net owner in auth and the models and dye slots in DB2 separately.
-- Both forms use the same rps_world_decor ID and decorEntry. Legacy GO spawns
-- remain in the roleplay store and are outside this characters snapshot.

-- INFO. Compare these counts with the approved pilot stock. A native decor
-- item needs no GO pair. Personal conversions require an approved catalog pair.
-- The server validates staff projections against the static model at startup.
SELECT (SELECT COUNT(*) FROM rps_collection_item WHERE state = 0 AND form = 1) AS stored_decor,
       (SELECT COUNT(*) FROM rps_collection_placement WHERE scopeType = 0 AND objectType = 1) AS placed_world_decor,
       (SELECT COUNT(*) FROM rps_collection_placement WHERE scopeType = 0 AND objectType = 0) AS projected_world_go,
       (SELECT COUNT(*) FROM rps_collection_pair WHERE enabled = 1) AS enabled_pairs;

-- INFO. Legacy world decor without a collection placement stays visible and
-- read-only. The generated worldObjectId excludes local IDs inside properties.
SELECT COUNT(*) AS read_only_legacy_world_decor
FROM rps_world_decor d
LEFT JOIN rps_collection_placement p ON p.objectType IN (0, 1) AND p.worldObjectId = d.id
WHERE d.removed = 0 AND p.itemId IS NULL;

-- REVIEW before importing GO balances. An unversioned source needs exactly
-- one active pair in both directions. Never select the latest version by default.
SELECT 'ambiguous_go' AS issue, goEntry AS entry_id, COUNT(*) AS active_pairs
FROM rps_collection_pair WHERE enabled = 1 GROUP BY goEntry HAVING COUNT(*) > 1
UNION ALL
SELECT 'ambiguous_decor', decorEntry, COUNT(*)
FROM rps_collection_pair WHERE enabled = 1 GROUP BY decorEntry HAVING COUNT(*) > 1;

-- REVIEW. A missing or disabled pinned pair prevents changing form. It does
-- not invalidate an existing decor copy. Never credit another copy for a GO.
SELECT 'unconfirmed_pair' AS issue, i.itemId, i.pairVersion, i.goEntry, i.decorEntry
FROM rps_collection_item i
LEFT JOIN rps_collection_pair m ON m.version = i.pairVersion AND m.goEntry = i.goEntry
    AND m.decorEntry = i.decorEntry AND m.enabled = 1 AND m.fileDataId > 0
WHERE i.form = 1 AND i.state IN (0, 1, 2) AND i.pairVersion > 0 AND m.version IS NULL;

-- REVIEW. An exact disabled pair can still display a placed GO. Neither
-- switching back to decor nor returning it to stock is allowed while disabled.
SELECT 'disabled_go_pair' AS issue, i.itemId, p.objectId, i.pairVersion, i.goEntry, i.decorEntry
FROM rps_collection_placement p
JOIN rps_collection_item i ON i.itemId = p.itemId
JOIN rps_collection_pair m ON m.version = i.pairVersion AND m.goEntry = i.goEntry
    AND m.decorEntry = i.decorEntry AND m.fileDataId > 0
WHERE p.scopeType = 0 AND p.objectType = 0 AND i.form = 0 AND i.state = 1 AND i.origin = 0 AND m.enabled = 0;

-- REVIEW. A cached GO entry on an unversioned decor copy cannot authorize conversion.
SELECT 'missing_active_pair' AS issue, i.itemId, i.goEntry, i.decorEntry
FROM rps_collection_item i
WHERE i.form = 1 AND i.state IN (0, 1, 2) AND i.pairVersion = 0 AND i.goEntry > 0
  AND NOT EXISTS (SELECT 1 FROM rps_collection_pair m
      WHERE m.enabled = 1 AND m.fileDataId > 0 AND m.goEntry = i.goEntry
        AND (i.decorEntry = 0 OR i.decorEntry = m.decorEntry));

-- BLOCK. Multiple copies of a model are valid. Each needs its own source key.
SELECT 'duplicate_source' AS issue, MIN(itemId) AS first_item, MAX(itemId) AS last_item, COUNT(*) AS copies
FROM rps_collection_item GROUP BY sourceKey HAVING COUNT(*) > 1;

SELECT 'duplicate_placement' AS issue, itemId, COUNT(*) AS placements
FROM rps_collection_placement GROUP BY itemId HAVING COUNT(*) > 1;

-- The per-type unique key alone would allow a GO and decor to claim the same row.
SELECT 'duplicate_world_object' AS issue, objectId, COUNT(*) AS placements
FROM rps_collection_placement WHERE scopeType = 0 GROUP BY objectId HAVING COUNT(*) > 1;

-- BLOCK. Personal projections require their exact pinned database pair.
-- Staff projections pin 0x80000000 | fileDataId, with 0 < fileDataId < 2^30.
-- Only synthetic files lack dye channels. The world_record_mismatch check
-- compares the actual colors for both projection origins.
-- The tag alone cannot prove that the loaded templates still share a safe model.
SELECT 'invalid_go_projection' AS issue, i.itemId, p.objectId, i.pairVersion, i.goEntry, i.decorEntry
FROM rps_collection_placement p
JOIN rps_collection_item i ON i.itemId = p.itemId
LEFT JOIN rps_collection_pair m ON m.version = i.pairVersion AND m.goEntry = i.goEntry
    AND m.decorEntry = i.decorEntry AND m.fileDataId > 0
WHERE p.scopeType = 0 AND p.objectType = 0
  AND (i.origin NOT IN (0, 1) OR i.form <> 0 OR i.pairVersion = 0 OR i.goEntry = 0
    OR (i.origin = 0 AND (m.version IS NULL
      OR (SELECT COUNT(*) FROM rps_collection_pair v WHERE v.version = i.pairVersion
          AND (v.goEntry = i.goEntry OR v.decorEntry = i.decorEntry)) <> 1))
    OR (i.origin = 1 AND (i.bnetAccountId <> 0 OR i.authorGuid <> p.placerGuid
      OR p.objectId >= 9223372036854775808 OR i.itemId <> (9223372036854775808 | p.objectId)
      OR i.pairVersion <= 2147483648 OR i.pairVersion >= 3221225472
      OR (i.decorEntry >= 1073741824 AND i.decorEntry < 2147483648
        AND (i.pairVersion <> i.decorEntry + 1073741824 OR i.dye0 <> 0 OR i.dye1 <> 0 OR i.dye2 <> 0)))));

-- BLOCK. A GO must support conversion back at its current scale.
SELECT 'go_scale_out_of_range' AS issue, p.itemId, p.objectId, p.scale
FROM rps_collection_placement p
WHERE p.scopeType = 0 AND p.objectType = 0 AND (p.scale < 0.1 OR p.scale > 3.0);

-- BLOCK. A materialized GobGroup retains its dormant decor tree. Both
-- endpoints of every such edge need their own matching permanent spawn,
-- a common owner and scope, and the same kind of inventory. On a snapshot
-- before the spawn migration there are no eligible links. Resolve only the
-- optional table dynamically, using fixed SQL strings on the same connection.
SET @rps_pilot_bindings = IF(EXISTS (
    SELECT 1 FROM information_schema.tables
    WHERE table_schema = DATABASE() AND table_name = 'rps_collection_spawn'),
    'SELECT decorId,spawnId,goEntry FROM rps_collection_spawn',
    'SELECT 0 AS decorId,0 AS spawnId,0 AS goEntry WHERE 1=0');
SET @rps_pilot_edges = CONCAT('WITH bindings AS (', @rps_pilot_bindings, '),
edges AS (
    SELECT childId AS objectId, parentId AS peerId FROM rps_world_decor_link
    UNION ALL SELECT parentId, childId FROM rps_world_decor_link
)
SELECT DISTINCT ''linked_go_projection'' AS issue, p.itemId, p.objectId
FROM edges e
JOIN rps_collection_placement p ON p.worldObjectId = e.objectId AND p.objectType = 0
JOIN rps_collection_item i ON i.itemId = p.itemId
LEFT JOIN bindings b ON b.decorId = p.objectId AND b.goEntry = i.goEntry
LEFT JOIN rps_collection_placement q ON q.worldObjectId = e.peerId AND q.objectType = 0
LEFT JOIN rps_collection_item j ON j.itemId = q.itemId
LEFT JOIN bindings peer ON peer.decorId = q.objectId AND peer.goEntry = j.goEntry
WHERE b.spawnId IS NULL OR peer.spawnId IS NULL OR b.spawnId = peer.spawnId
   OR p.placerGuid <> q.placerGuid OR p.mapId <> q.mapId
   OR p.phaseId <> q.phaseId OR p.layerMask <> q.layerMask
   OR i.origin <> j.origin OR i.bnetAccountId <> j.bnetAccountId');
PREPARE rps_pilot_edge_check FROM @rps_pilot_edges;
EXECUTE rps_pilot_edge_check;
DEALLOCATE PREPARE rps_pilot_edge_check;
SET @rps_pilot_edges = NULL, @rps_pilot_bindings = NULL;

-- BLOCK. Stored and offered copies are decor only. goEntry may be metadata.
-- Pending writes need reconciliation even if no placement exists.
SELECT 'invalid_stock_or_state' AS issue, itemId, state, origin, bnetAccountId, form, goEntry, decorEntry
FROM rps_collection_item
WHERE state >= 4 OR (state IN (0, 2) AND
    (form <> 1 OR decorEntry = 0 OR bnetAccountId = 0 OR origin NOT IN (0, 2) OR (state = 2 AND origin <> 0)));

-- BLOCK. A placed item must have a placement, and only placed items may have one.
SELECT 'missing_placement' AS issue, i.itemId
FROM rps_collection_item i
LEFT JOIN rps_collection_placement p ON p.itemId = i.itemId
WHERE i.state = 1 AND p.itemId IS NULL;

SELECT 'invalid_placement' AS issue, p.itemId, p.objectId, p.objectType, i.form, i.state
FROM rps_collection_placement p
LEFT JOIN rps_collection_item i ON i.itemId = p.itemId
WHERE i.itemId IS NULL OR i.state <> 1 OR i.form <> p.objectType OR p.objectType > 1
   OR p.scopeType > 1 OR p.objectId = 0 OR p.placerGuid = 0
   OR (p.scopeType = 0 AND (p.worldObjectId IS NULL OR p.worldObjectId <> p.objectId));

-- BLOCK. The pilot loads stored copies and both forms of world placements.
SELECT 'invalid_pilot_item' AS issue, i.itemId, i.origin, i.bnetAccountId, i.revision
FROM rps_collection_item i
LEFT JOIN rps_collection_placement p ON p.itemId = i.itemId
WHERE (i.state = 0 OR (i.state = 1 AND p.scopeType = 0))
  AND (i.itemId = 0 OR i.authorGuid = 0 OR i.revision = 0 OR i.revision >= 18446744073709551614
    OR OCTET_LENGTH(i.sourceKey) = 0 OR i.decorEntry = 0 OR (i.pairVersion > 0 AND i.goEntry = 0)
    OR i.origin NOT IN (0, 1, 2) OR (i.origin = 1 AND i.bnetAccountId <> 0)
    OR (i.origin = 1 AND i.form = 1 AND (i.goEntry <> 0 OR i.pairVersion <> 0))
    OR (i.origin IN (0, 2) AND i.bnetAccountId = 0));

-- BLOCK. Match by global world decor ID before checking map and phase.
-- The current placer can differ from the original author. Item and scene
-- revisions advance independently. A missing dye row means three zeros.
SELECT 'world_record_mismatch' AS issue, world_check.* FROM (
    SELECT p.itemId, p.objectId,
           (d.id IS NULL OR d.removed <> 0) AS missing_or_removed,
           (i.decorEntry <> d.decorEntry) AS wrong_entry,
           (p.placerGuid <> d.ownerGuid) AS wrong_owner,
           (p.scopeId <> d.mapId OR p.mapId <> d.mapId OR p.unitId <> 0 OR p.generation <> 0
             OR p.mapId IN (2783, 5001)) AS wrong_scope,
           (p.phaseId <> d.phaseId OR p.layerMask <> d.layerMask OR p.layerMask = 0) AS wrong_phase_or_layers,
           (i.dye0 <> COALESCE(c.dye0, 0) OR i.dye1 <> COALESCE(c.dye1, 0)
             OR i.dye2 <> COALESCE(c.dye2, 0)) AS wrong_dyes,
           (p.posX <> d.posX OR p.posY <> d.posY OR p.posZ <> d.posZ OR p.scale <> d.scale
             OR p.rotX <> d.rotX OR p.rotY <> d.rotY OR p.rotZ <> d.rotZ OR p.rotW <> d.rotW) AS wrong_pose
    FROM rps_collection_placement p
    JOIN rps_collection_item i ON i.itemId = p.itemId
    LEFT JOIN rps_world_decor d ON d.id = p.objectId
    LEFT JOIN rps_world_decor_dye c ON c.id = d.id
    WHERE p.scopeType = 0 AND p.objectType IN (0, 1)
) AS world_check
WHERE missing_or_removed OR wrong_entry OR wrong_owner OR wrong_scope
   OR wrong_phase_or_layers OR wrong_dyes OR wrong_pose;

-- REVIEW. A text dump can round both world poses identically while breaking
-- an attachment. Check the position part of Graph::Matches on active edges.
-- For q=(w,v), rotate offset r by r + w*t + v cross t, t=2*(v cross r)/|q|^2.
-- Scale is independent. Round the predicted world coordinates to FLOAT first.
WITH link_pose AS (
    SELECT l.childId, l.parentId, l.localX, l.localY, l.localZ,
           p.posX AS px, p.posY AS py, p.posZ AS pz, c.posX AS cx, c.posY AS cy, c.posZ AS cz,
           p.rotX AS x, p.rotY AS y, p.rotZ AS z, p.rotW AS w,
           p.rotX*p.rotX + p.rotY*p.rotY + p.rotZ*p.rotZ + p.rotW*p.rotW AS q2
    FROM rps_world_decor_link l
    JOIN rps_world_decor p ON p.id = l.parentId AND p.removed = 0
    JOIN rps_world_decor c ON c.id = l.childId AND c.removed = 0
), link_turn AS (
    SELECT link_pose.*, 2*(y*localZ - z*localY)/q2 AS tx,
           2*(z*localX - x*localZ)/q2 AS ty, 2*(x*localY - y*localX)/q2 AS tz
    FROM link_pose WHERE ABS(q2 - 1) < 0.001
), link_error AS (
    SELECT childId, parentId, cx - CAST(px + (localX + w*tx + y*tz - z*ty) AS FLOAT) AS dx,
           cy - CAST(py + (localY + w*ty + z*tx - x*tz) AS FLOAT) AS dy,
           cz - CAST(pz + (localZ + w*tz + x*ty - y*tx) AS FLOAT) AS dz
    FROM link_turn
)
SELECT 'link_position_mismatch' AS issue, childId, parentId, dx, dy, dz
FROM link_error WHERE dx*dx + dy*dy + dz*dz > 0.002*0.002;

-- BLOCK. Removed records may retain their colors, but every dye ID needs a record.
SELECT 'orphan_dyes' AS issue, c.id
FROM rps_world_decor_dye c
LEFT JOIN rps_world_decor d ON d.id = c.id
WHERE d.id IS NULL;
