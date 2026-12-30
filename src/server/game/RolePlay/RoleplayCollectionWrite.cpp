#include "RoleplayCollectionWrite.h"
#include "DatabaseEnv.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayWorldDecorStore.h"
#include <array>

namespace RpsCollection::World
{
    namespace
    {
        using RpsWorldDecor::Store::Record;

        bool MatchesPose(Record const& record, Placement const& p)
        {
            return p.Position == Point{ record.X, record.Y, record.Z } && p.Scale == record.Scale
                && p.Rotation == std::array{ record.RotX, record.RotY, record.RotZ, record.RotW };
        }

        bool MatchesPlacement(Record const& record, Placement const& p)
        {
            return p.Object == record.Id && p.Placer == record.Owner
                && p.Location == Scope{ Area::World, record.Map, record.Map, 0, record.Phase, record.Layers, 0 };
        }

        bool MatchesStaffIdentity(Record const& record, Item const& item)
        {
            constexpr Id staffBase = Id(1) << 63;
            return record.Id < staffBase && item.Key == staffBase + record.Id && item.Author == record.Owner;
        }

        bool MatchesRecord(Record const& record, Item const& next, uint64 expectedRevision, Item const* previous)
        {
            bool const staff = next.Source == Origin::Staff;
            if (!record.Id || !record.Owner || !record.Entry || !next.Key || !next.Author
                || record.Unmanaged || record.Service != staff
                || !next.Revision || next.Revision != expectedRevision + 1
                || next.Decor != record.Entry || next.Colors != record.Dyes)
                return false;
            if (next.Kind == Form::GameObject)
            {
                if (!previous || !record.Revision || !next.Placed || (!staff && next.Source != Origin::Personal)
                    || !next.Go || next.Go != record.GameObjectEntry || !next.PairVersion
                    || next.PairVersion != record.GameObjectPairVersion)
                    return false;
            }
            else if (next.Kind != Form::Decor || record.GameObjectEntry || record.GameObjectPairVersion || record.SpawnGuid)
                return false;

            if (staff)
            {
                // Staff copies are born with their world object and never come off a shelf.
                if (next.Account || bool(record.Revision) != bool(expectedRevision)
                    || (next.Kind == Form::Decor && (next.Go || next.PairVersion)))
                    return false;
                if (!expectedRevision && !MatchesStaffIdentity(record, next))
                    return false;
            }
            else if (!expectedRevision || (next.Source != Origin::Personal && next.Source != Origin::Legacy)
                || !next.Account || next.Account != record.BnetAccountId)
                return false;

            if (!next.Placed)
                return record.Revision && next.Status == (staff ? State::Retired : State::Stored);

            return next.Status == State::Placed && MatchesPlacement(record, *next.Placed) && MatchesPose(record, *next.Placed);
        }

        bool MatchesPrevious(Record const& record, Item const& old, Item const& next, uint32 pairFile, Record const* bound,
            bool spawnGroup)
        {
            if (old.Key != next.Key || old.Revision + 1 != next.Revision || old.Account != next.Account
                || old.Source != next.Source || old.Author != next.Author || old.Decor != next.Decor)
                return false;
            if (record.Revision)
            {
                if (old.Status != State::Placed || !old.Placed || !MatchesPlacement(record, *old.Placed))
                    return false;
            }
            else if (old.Status != State::Stored || old.Placed)
                return false;

            // Only the reverse handoff from an actual spawn may bring a new pose.
            // The import statement locks and verifies that spawn in the same tx.
            if (bound && (old.Kind != Form::GameObject || next.Kind != Form::Decor || !old.Placed || !next.Placed
                || !old.Go || !old.PairVersion || bound->GameObjectEntry != old.Go || bound->GameObjectPairVersion != old.PairVersion
                || bound->Id != record.Id || bound->Revision != record.Revision || bound->Entry != old.Decor
                || bound->ParentId != record.ParentId || (!spawnGroup && record.ParentId)
                || !MatchesPlacement(*bound, *old.Placed) || !MatchesPose(*bound, *old.Placed)))
                return false;
            if (record.SpawnGuid && old.Kind != Form::Decor)
                return false;

            if (old.Source == Origin::Staff && (old.Kind == Form::GameObject || next.Kind == Form::GameObject))
            {
                // Stage rechecked the static model. Pin that exact file on the GO
                // side only, including a move. A GO must convert back before deletion.
                Item const& go = old.Kind == Form::GameObject ? old : next;
                Entry const version = StaffPairVersion(pairFile);
                if (!old.Placed || !next.Placed || (!spawnGroup && record.ParentId) || !MatchesStaffIdentity(record, go)
                    || !go.Go || !version || go.PairVersion != version
                    || next.Colors != old.Colors
                    || !(record.Scale >= 0.1f && record.Scale <= 3.0f))
                    return false;
                if (old.Kind != next.Kind)
                    return (old.Kind == Form::GameObject || (old.Kind == Form::Decor && !old.Go && !old.PairVersion))
                        && (bound || MatchesPose(record, *old.Placed));
            }
            if (old.Kind == next.Kind)
                return old.Go == next.Go && old.PairVersion == next.PairVersion;

            // Conversion keeps the item, provenance, colors and world placement ID.
            return old.Placed && old.Source == Origin::Personal && old.Colors == next.Colors
                && (old.Kind == Form::Decor || (old.Kind == Form::GameObject && old.Go && old.PairVersion))
                && pairFile && next.Go && next.PairVersion && (!old.Go || old.Go == next.Go)
                && (!old.PairVersion || old.PairVersion == next.PairVersion)
                && record.Scale >= 0.1f && record.Scale <= 3.0f && (bound || MatchesPose(record, *old.Placed));
        }
    }

    void AppendCollectionWrite(CharacterDatabaseTransaction const& tx, Record const& record,
        Item const& next, uint64 expectedRevision, uint64 nonce, bool root, Item const* previous, uint32 pairFile,
        bool spawnGroup)
    {
        using RpsWorldDecor::Links::Guard;

        Record const* scene = record.Revision ? RpsWorldDecor::Store::Lookup(record.Id) : nullptr;
        Record const* bound = scene && scene->SpawnGuid ? scene : nullptr;
        if (!nonce || !MatchesRecord(record, next, expectedRevision, previous)
            || (bound && ((!root && !spawnGroup) || !previous))
            || (spawnGroup && (root != !record.ParentId || !next.Placed
                || (record.Revision ? (!scene || scene->ParentId != record.ParentId || bool(bound) == bool(record.SpawnGuid))
                                    : (!record.Service || record.SpawnGuid))))
            || (previous && !MatchesPrevious(record, *previous, next, pairFile, bound, spawnGroup)))
        {
            // The caller already queued a world mutation. Abort the entire transaction.
            tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return;
        }

        Item const& old = previous ? *previous : next;
        bool const converting = old.Kind != next.Kind;
        if (next.Source == Origin::Staff && (converting || next.Kind == Form::GameObject))
        {
            // ExchangeSpawnGroup already guarded the complete edge set in
            // this transaction. A single exchange still requires no edges.
            // A missing scene dye row denotes three zeros, including for staff.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE ({}=0 AND (EXISTS (SELECT 1 FROM rps_world_decor_link WHERE childId={} FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM rps_world_decor_link WHERE parentId={} FOR UPDATE))) "
                "OR NOT EXISTS (SELECT 1 FROM rps_world_decor d JOIN rps_collection_placement p ON p.objectId=d.id "
                "LEFT JOIN rps_world_decor_dye c ON c.id=d.id "
                "WHERE d.id={} AND d.ownerGuid=p.placerGuid AND d.decorEntry={} AND d.removed=0 AND d.revision={} "
                "AND COALESCE(c.dye0,0)={} AND COALESCE(c.dye1,0)={} AND COALESCE(c.dye2,0)={} "
                "AND d.nonce={} AND p.itemId={} AND d.mapId=p.mapId AND d.phaseId=p.phaseId AND d.layerMask=p.layerMask "
                "AND ({}=0 OR (d.posX=p.posX AND d.posY=p.posY AND d.posZ=p.posZ AND d.scale=p.scale "
                "AND d.rotX=p.rotX AND d.rotY=p.rotY AND d.rotZ=p.rotZ AND d.rotW=p.rotW)) FOR UPDATE)",
                uint32(spawnGroup), record.Id, record.Id, record.Id, record.Entry, record.Revision + 1,
                old.Colors[0], old.Colors[1], old.Colors[2], nonce, old.Key, uint32(converting && !bound));
        }
        else if (converting)
        {
            // Both directions are UNIQUE within a version. On first conversion
            // also lock out another active version matching either endpoint.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_pair WHERE version={} AND goEntry={} "
                "AND decorEntry={} AND fileDataId={} AND enabled=1 FOR UPDATE) "
                "OR ({}=0 AND EXISTS (SELECT 1 FROM rps_collection_pair WHERE enabled=1 AND version<>{} "
                "AND (goEntry={} OR decorEntry={}) FOR UPDATE))",
                next.PairVersion, next.Go, next.Decor, pairFile, old.PairVersion, next.PairVersion, next.Go, next.Decor);
        }

        if (!expectedRevision)
            tx->PAppend("INSERT INTO rps_collection_item (itemId,bnetAccountId,authorGuid,origin,form,decorEntry,"
                "dye0,dye1,dye2,state,revision,sourceKey) VALUES ({},0,{},1,1,{},{},{},{},1,1,'staff:world:{}')",
                next.Key, next.Author, next.Decor, next.Colors[0], next.Colors[1], next.Colors[2], record.Id);
        else if (!record.Revision)
            tx->PAppend("UPDATE rps_collection_item SET state=1,revision=revision+1 "
                "WHERE itemId={} AND bnetAccountId={} AND authorGuid={} AND origin={} AND form=1 AND decorEntry={} "
                "AND goEntry={} AND pairVersion={} AND state=0 AND revision={} AND dye0={} AND dye1={} AND dye2={}",
                next.Key, next.Account, next.Author, uint32(next.Source), next.Decor, next.Go, next.PairVersion,
                expectedRevision, next.Colors[0], next.Colors[1], next.Colors[2]);
        else
            // Lock the exact placement with the item CAS. Dyeing or unlinking can leave the
            // pose unchanged, so the subsequent pose UPDATE can legitimately affect zero rows.
            tx->PAppend("UPDATE rps_collection_item SET state={},revision=revision+1,dye0={},dye1={},dye2={},"
                "form={},goEntry={},pairVersion={} "
                "WHERE itemId={} AND bnetAccountId={} AND authorGuid={} AND origin={} AND form={} AND decorEntry={} "
                "AND goEntry={} AND pairVersion={} AND state=1 AND revision={} "
                "AND ({}=0 OR (dye0={} AND dye1={} AND dye2={})) "
                "AND EXISTS (SELECT 1 FROM rps_collection_placement WHERE itemId={} AND placerGuid={} "
                "AND scopeType=0 AND scopeId={} AND unitId=0 AND generation=0 AND phaseId={} AND layerMask={} "
                "AND objectType={} AND objectId={} AND mapId={} FOR UPDATE)",
                uint32(next.Status), next.Colors[0], next.Colors[1], next.Colors[2], uint32(next.Kind), next.Go,
                next.PairVersion, old.Key, old.Account, old.Author, uint32(old.Source), uint32(old.Kind), old.Decor,
                old.Go, old.PairVersion, expectedRevision, uint32(previous != nullptr), old.Colors[0], old.Colors[1],
                old.Colors[2], old.Key, record.Owner, record.Map, record.Phase, record.Layers, uint32(old.Kind), record.Id, record.Map);
        Guard(tx);

        if (!record.Revision)
        {
            tx->PAppend("INSERT INTO rps_collection_placement (itemId,placerGuid,scopeType,scopeId,unitId,generation,"
                "phaseId,layerMask,objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale) "
                "VALUES ({},{},0,{},0,0,{},{},1,{},{},{},{},{},{},{},{},{},{})",
                next.Key, record.Owner, record.Map, record.Phase, record.Layers, record.Id, record.Map,
                record.X, record.Y, record.Z, record.RotX, record.RotY, record.RotZ, record.RotW, record.Scale);
            Guard(tx);
        }
        else if (!next.Placed)
        {
            // The placement FK revokes grants atomically, including on staff retirement.
            tx->PAppend("DELETE FROM rps_collection_placement WHERE itemId={}", next.Key);
            Guard(tx);
        }
        else if (bound)
        {
            // For a materialized GO the placement stores the last exported pose.
            // Compare all fields before replacing it with the current spawn pose.
            tx->PAppend("UPDATE rps_collection_placement SET objectType=1,posX={},posY={},posZ={},rotX={},rotY={},rotZ={},rotW={},scale={} "
                "WHERE itemId={} AND objectType=0 AND objectId={} "
                "AND CAST(posX AS DOUBLE)={} AND CAST(posY AS DOUBLE)={} AND CAST(posZ AS DOUBLE)={} "
                "AND CAST(rotX AS DOUBLE)={} AND CAST(rotY AS DOUBLE)={} AND CAST(rotZ AS DOUBLE)={} "
                "AND CAST(rotW AS DOUBLE)={} AND CAST(scale AS DOUBLE)={}",
                record.X, record.Y, record.Z, record.RotX, record.RotY, record.RotZ, record.RotW, record.Scale,
                next.Key, record.Id, double(bound->X), double(bound->Y), double(bound->Z), double(bound->RotX),
                double(bound->RotY), double(bound->RotZ), double(bound->RotW), double(bound->Scale));
            Guard(tx);
        }
        else if (converting)
        {
            tx->PAppend("UPDATE rps_collection_placement SET objectType={} WHERE itemId={} AND objectType={}",
                uint32(next.Kind), next.Key, uint32(old.Kind));
            Guard(tx);
        }
        else
            tx->PAppend("UPDATE rps_collection_placement SET posX={},posY={},posZ={},rotX={},rotY={},rotZ={},rotW={},"
                "scale={} WHERE itemId={}", record.X, record.Y, record.Z, record.RotX, record.RotY, record.RotZ,
                record.RotW, record.Scale, next.Key);

        if (root)
        {
            // The versioned payload describes the requested world edit, including attachment and dyes.
            Item const& mapping = old.Kind == Form::GameObject ? old : next;
            tx->PAppend("INSERT INTO rps_collection_receipt (actorGuid,requestId,payload,result,createdAt) "
                "VALUES ({},{},'world:2:item={}:itemRev={}:state={}:object={}:worldRev={}:entry={}:parent={}:"
                "forms={},{}:pair={},{},{}:"
                "scope={},{},{}:pos={},{},{}:rot={},{},{},{}:scale={}:dyes={},{},{}','ok:{}:{}:{}',UNIX_TIMESTAMP())",
                record.Owner, nonce, next.Key, expectedRevision, uint32(next.Status), record.Id, record.Revision,
                record.Entry, record.ParentId, uint32(old.Kind), uint32(next.Kind), mapping.PairVersion, mapping.Go, pairFile,
                record.Map, record.Phase, record.Layers, record.X, record.Y, record.Z,
                record.RotX, record.RotY, record.RotZ, record.RotW, record.Scale, next.Colors[0], next.Colors[1],
                next.Colors[2], next.Key, next.Revision, record.Id);
            Guard(tx);
        }
    }
}
