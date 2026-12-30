#include "RoleplayCollectionHomeWrite.h"
#include "DatabaseEnv.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecorLinks.h"
#include "StringFormat.h"
#include <optional>

namespace RpsCollection::HomeWrite
{
    namespace
    {
        bool ValidEdit(Item const& old, Item const& next, uint64 actor, std::optional<uint64> grantRevision, bool dye)
        {
            if (!actor || !IsValidItem(old) || !IsValidItem(next) || (!old.Placed && !next.Placed)
                || old.Key != next.Key || old.Revision + 1 != next.Revision || old.Account != next.Account
                || old.Author != next.Author || old.Source != next.Source
                || (old.Source != Origin::Personal && old.Source != Origin::Legacy)
                || old.Kind != Form::Decor || next.Kind != Form::Decor || old.Decor != next.Decor
                || old.Go != next.Go || old.PairVersion != next.PairVersion || (old.Colors != next.Colors) != dye)
                return false;

            Placement const& p = old.Placed ? *old.Placed : *next.Placed;
            if (p.Location.Type != Area::House || (next.Placed && (next.Placed->Location != p.Location
                || next.Placed->Placer != p.Placer || next.Placed->Object != p.Object)))
                return false;
            if (dye)
                return !grantRevision && actor == p.Placer && old.Placed && next.Placed
                    && p.Position == next.Placed->Position && p.Rotation == next.Placed->Rotation && p.Scale == next.Placed->Scale;
            if (!grantRevision)
                return actor == p.Placer;

            return *grantRevision && actor != p.Placer && old.Placed && next.Placed
                && p.Rotation == next.Placed->Rotation && p.Scale == next.Placed->Scale;
        }

        void RequireMoveGrant(CharacterDatabaseTransaction const& tx, Item const& item, uint64 actor, uint64 revision)
        {
            Scope const& home = item.Placed->Location;
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_grant WHERE itemId={} AND characterGuid={} "
                "AND scopeType=1 AND scopeId={} AND unitId={} AND generation={} AND actions=1 AND revision={} "
                "AND (expiresAt=0 OR expiresAt>UNIX_TIMESTAMP()) FOR UPDATE)",
                item.Key, actor, home.Scene, home.UnitId, home.Generation, revision);
        }
    }

    void LockHome(CharacterDatabaseTransaction const& tx, Scope const& home, uint64 actor, uint32 account)
    {
        if (home.UnitId)
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_property_unit u JOIN rps_property h ON h.propertyId=u.propertyId "
                "AND h.ownerGuid=u.ownerGuid AND h.mapId=u.mapId AND h.generation=u.generation "
                "WHERE h.propertyId={} AND h.ownerGuid={} AND h.bnetAccountId={} AND h.mapId={} "
                "AND u.unitId={} AND u.generation={} AND u.templateId<>h.propertyId AND u.status=3 "
                "AND ((u.contract=0 AND u.paidUntil>UNIX_TIMESTAMP()) OR (u.contract IN (1,2) AND u.paidUntil=0)) FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM rps_property_unit WHERE templateId={} FOR UPDATE)",
                home.Scene, actor, account, home.Map, home.UnitId, home.Generation, home.Scene);
        else
            // Standalone test houses have registry generation 1 and no address generation.
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_property WHERE propertyId={} AND ownerGuid={} "
                "AND bnetAccountId={} AND mapId={} AND generation=1 FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM rps_property_unit WHERE propertyId={} OR templateId={} FOR UPDATE)",
                home.Scene, actor, account, home.Map, home.Scene, home.Scene);
    }

    void LockPlacement(CharacterDatabaseTransaction const& tx, Item const& old)
    {
        Placement const& p = *old.Placed;
        Scope const& home = p.Location;
        // Both rows and the in-memory pose must agree before moving or returning a copy.
        // Round the numeric literals back to the precision of the two FLOAT columns.
        tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE NOT EXISTS (SELECT 1 FROM rps_collection_placement p "
            "JOIN rps_property_decor d ON d.propertyId=p.scopeId AND d.id=p.objectId "
            "JOIN rps_property_rooms room ON room.propertyId=d.propertyId AND room.id=d.roomGuid "
            "WHERE p.itemId={} AND p.placerGuid={} AND p.scopeType=1 AND p.scopeId={} AND p.unitId={} "
            "AND p.generation={} AND p.phaseId=0 AND p.layerMask=1 AND p.objectType=1 AND p.objectId={} AND p.mapId={} "
            "AND d.houseDecorId={} AND d.dyeSlot0={} AND d.dyeSlot1={} AND d.dyeSlot2={} AND d.roomGuid>0 "
            "AND d.sourceType=0 AND CAST(d.sourceValue AS BINARY)='RPS_COLLECTION' AND d.locked=0 "
            "AND d.parentDecorGuid=0 AND d.petGuid=0 AND d.petFlag=0 "
            "AND (d.posX,d.posY,d.posZ,d.rotX,d.rotY,d.rotZ,d.rotW,d.scale)="
            "(p.posX,p.posY,p.posZ,p.rotX,p.rotY,p.rotZ,p.rotW,p.scale) "
            "AND (p.posX,p.posY,p.posZ,p.rotX,p.rotY,p.rotZ,p.rotW,p.scale)="
            "(CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),"
            "CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT)) FOR UPDATE) "
            "OR EXISTS (SELECT 1 FROM rps_property_decor WHERE propertyId={} AND parentDecorGuid={} FOR UPDATE)",
            old.Key, p.Placer, home.Scene, home.UnitId, home.Generation, p.Object, home.Map,
            old.Decor, old.Colors[0], old.Colors[1], old.Colors[2], p.Position.X, p.Position.Y, p.Position.Z,
            p.Rotation[0], p.Rotation[1], p.Rotation[2], p.Rotation[3], p.Scale, home.Scene, p.Object);
    }

    static void AppendEdit(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next,
        uint64 actor, uint64 nonce, std::optional<uint64> grantRevision, bool dye = false)
    {
        using RpsWorldDecor::Links::Guard;
        if (!nonce || !ValidEdit(previous, next, actor, grantRevision, dye))
        {
            tx->Append("INSERT INTO rps_world_decor_guard(id) VALUES (1),(1)");
            return;
        }

        Placement const& p = next.Placed ? *next.Placed : *previous.Placed;
        Scope const& home = p.Location;
        LockHome(tx, home, p.Placer, previous.Account);
        tx->PAppend("UPDATE rps_collection_item SET state={},revision=revision+1,dye0={},dye1={},dye2={} "
            "WHERE itemId={} AND revision={} AND state={} AND authorGuid={} AND bnetAccountId={} "
            "AND origin={} AND form=1 AND decorEntry={} AND goEntry={} AND pairVersion={} AND dye0={} AND dye1={} AND dye2={}",
            uint32(next.Status), next.Colors[0], next.Colors[1], next.Colors[2],
            previous.Key, previous.Revision, uint32(previous.Status), previous.Author,
            previous.Account, uint32(previous.Source), previous.Decor, previous.Go, previous.PairVersion,
            previous.Colors[0], previous.Colors[1], previous.Colors[2]);
        Guard(tx);

        if (previous.Placed)
            LockPlacement(tx, previous);
        if (grantRevision)
            RequireMoveGrant(tx, previous, actor, *grantRevision);

        if (!previous.Placed)
        {
            tx->PAppend("INSERT INTO rps_collection_placement (itemId,placerGuid,scopeType,scopeId,unitId,generation,"
                "phaseId,layerMask,objectType,objectId,mapId,posX,posY,posZ,rotX,rotY,rotZ,rotW,scale) "
                "SELECT {},{},1,{},{},{},0,1,1,{},{},{},{},{},{},{},{},{},{} "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_property_decor WHERE propertyId={} AND (id={} OR parentDecorGuid={}) FOR UPDATE)",
                next.Key, p.Placer, home.Scene, home.UnitId, home.Generation, p.Object, home.Map,
                p.Position.X, p.Position.Y, p.Position.Z, p.Rotation[0], p.Rotation[1], p.Rotation[2], p.Rotation[3], p.Scale,
                home.Scene, p.Object, p.Object);
            Guard(tx);
        }
        else if (!next.Placed)
        {
            // Placement deletion revokes its grants by foreign key in this transaction.
            tx->PAppend("DELETE FROM rps_collection_placement WHERE itemId={}", previous.Key);
            Guard(tx);
        }
        else if (p.Rotation != previous.Placed->Rotation || p.Scale != previous.Placed->Scale)
        {
            tx->PAppend("UPDATE rps_collection_placement SET posX={},posY={},posZ={},rotX={},rotY={},rotZ={},rotW={},"
                "scale={} WHERE itemId={}", p.Position.X, p.Position.Y, p.Position.Z, p.Rotation[0], p.Rotation[1],
                p.Rotation[2], p.Rotation[3], p.Scale, next.Key);
            Guard(tx);
        }
        else if (p.Position != previous.Placed->Position)
        {
            tx->PAppend("UPDATE rps_collection_placement SET posX={},posY={},posZ={} WHERE itemId={}",
                p.Position.X, p.Position.Y, p.Position.Z, next.Key);
            Guard(tx);
        }

        std::string const suffix = grantRevision ? Trinity::StringFormat(":grant={}", *grantRevision)
            : dye ? Trinity::StringFormat(":fromDyes={},{},{}", previous.Colors[0], previous.Colors[1], previous.Colors[2]) : "";
        tx->PAppend("INSERT INTO rps_collection_receipt (actorGuid,requestId,payload,result,createdAt) "
            "VALUES ({},{},'home:1:item={}:itemRev={}:state={},{}:object={}:entry={}:scope={},{},{},{}:"
            "pos={},{},{}:rot={},{},{},{}:scale={}:dyes={},{},{}{}','ok:{}:{}:{}',UNIX_TIMESTAMP())",
            actor, nonce, previous.Key, previous.Revision, uint32(previous.Status), uint32(next.Status), p.Object,
            next.Decor, home.Scene, home.UnitId, home.Generation, home.Map, p.Position.X, p.Position.Y, p.Position.Z,
            p.Rotation[0], p.Rotation[1], p.Rotation[2], p.Rotation[3], p.Scale, next.Colors[0], next.Colors[1], next.Colors[2],
            suffix, next.Key, next.Revision, p.Object);
        Guard(tx);

        // UNIX_TIMESTAMP() can predate a lock wait. Recheck both deadlines
        // after acquiring the home, item, placement, grant and receipt locks.
        if (home.UnitId)
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_property_unit WHERE unitId={} AND contract=0 "
                "AND paidUntil<=UNIX_TIMESTAMP() FOR UPDATE)", home.UnitId);

        if (grantRevision)
            RequireMoveGrant(tx, previous, actor, *grantRevision);
    }

    void Append(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor, uint64 nonce)
    {
        AppendEdit(tx, previous, next, actor, nonce, std::nullopt);
    }

    void AppendDye(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor, uint64 nonce)
    {
        AppendEdit(tx, previous, next, actor, nonce, std::nullopt, true);
    }

    void AppendGuest(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor,
        uint64 nonce, uint64 grantRevision)
    {
        AppendEdit(tx, previous, next, actor, nonce, grantRevision);
    }
}
