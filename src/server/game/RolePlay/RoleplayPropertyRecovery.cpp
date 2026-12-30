#include "RoleplayPropertyRecovery.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Random.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeWrite.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPropertyTrade.h"
#include "RoleplayWorldDecorLinks.h"
#include <algorithm>
#include <limits>

namespace RpsProperty::Market::Recovery
{
namespace
{
    namespace Collection = RpsCollection;

    bool Reserve(Batch& batch, Unit const& lease, uint32 account, std::vector<uint64> const& objects)
    {
        Collection::Scope const location{ Collection::Area::House, lease.PropertyId, lease.MapId, lease.Generation, 0, 1, lease.Id };
        for (uint64 object : objects)
        {
            auto const* old = Collection::World::Inventory().AtHouse(lease.PropertyId, object);
            if (!old || old->Account != account || old->Status != Collection::State::Placed
                || !old->Placed || old->Placed->Location != location || old->Placed->Object != object
                || old->Placed->Placer != lease.Owner || old->Kind != Collection::Form::Decor
                || (old->Source != Collection::Origin::Personal && old->Source != Collection::Origin::Legacy)
                || old->Revision == std::numeric_limits<Collection::Id>::max())
                return false;

            Collection::Item next = *old;
            next.Placed.reset();
            next.Status = Collection::State::Stored;
            ++next.Revision;
            if (!Collection::World::ReserveHome(next, old->Revision))
                return false;
            batch.Items.push_back(old->Key);
        }
        std::sort(batch.Items.begin(), batch.Items.end());
        return true;
    }

    void ReturnCopy(CharacterDatabaseTransaction const& tx, Collection::Item const& old)
    {
        using RpsWorldDecor::Links::Guard;
        auto const& placement = *old.Placed;
        auto const& home = placement.Location;
        // Preserve the original item and its provenance, mapping and dyes.
        tx->PAppend("UPDATE rps_collection_item SET state=0,revision=revision+1 "
            "WHERE itemId={} AND revision={} AND state=1 AND authorGuid={} AND bnetAccountId={} "
            "AND origin={} AND form=1 AND decorEntry={} AND goEntry={} AND pairVersion={} AND dye0={} AND dye1={} AND dye2={}",
            old.Key, old.Revision, old.Author, old.Account, uint32(old.Source), old.Decor, old.Go, old.PairVersion,
            old.Colors[0], old.Colors[1], old.Colors[2]);
        Guard(tx);
        // The same placement, room, pose and attachment checks as a manual return.
        Collection::HomeWrite::LockPlacement(tx, old);
        tx->PAppend("DELETE FROM rps_collection_placement WHERE itemId={}", old.Key);
        Guard(tx); // revokes all guest grants through the placement FK
        tx->PAppend("DELETE FROM rps_property_decor WHERE propertyId={} AND id={} "
            "AND CAST(sourceValue AS BINARY)='RPS_COLLECTION'", home.Scene, placement.Object);
        Guard(tx);

        uint64 const nonce = (uint64(rand32()) << 32) | rand32();
        tx->PAppend("INSERT INTO rps_collection_receipt (actorGuid,requestId,payload,result,createdAt) "
            "VALUES ({},{},'expiry:unit={}:generation={}:property={}:object={}:item={}:revision={}:dyes={},{},{}',"
            "'ok:{}:{}:{}',UNIX_TIMESTAMP())", placement.Placer, nonce, home.UnitId, home.Generation, home.Scene,
            placement.Object, old.Key, old.Revision, old.Colors[0], old.Colors[1], old.Colors[2],
            old.Key, old.Revision + 1, placement.Object);
        Guard(tx);
    }
}

void Batch::Finish(bool committed) const
{
    RpsCollection::World::Finish(Items, committed);
    RpsCollection::Home::FinishRecovery(Property, committed);
}

std::optional<Batch> Stage(CharacterDatabaseTransaction const& tx, Unit const& lease)
{
    if (!ExpiryEnabled() || !ExpiredForRelease(lease, uint64(GameTime::GetGameTime()))
        || !IsClosing(lease.PropertyId) || !RpsCollection::HomesEnabled() || !RpsWorldDecor::Store::Writable())
        return std::nullopt;
    Record const* scene = Lookup(lease.PropertyId);
    std::vector<uint64> objects;
    if (!scene || !scene->Account || scene->Owner != lease.Owner || scene->MapId != lease.MapId
        || !RpsCollection::Home::ReserveRecovery(lease.PropertyId, objects))
        return std::nullopt;

    Batch batch{ lease.PropertyId, {} };
    if (!Reserve(batch, lease, scene->Account, objects))
    {
        batch.Finish(false);
        return std::nullopt;
    }

    // Unlike a manual return this requires an expired lease. Lock it before
    // Store overwrites the owner, generation and paidUntil in the same session.
    tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        "WHERE NOT EXISTS (SELECT 1 FROM rps_property_unit u JOIN rps_property h ON h.propertyId=u.propertyId "
        "AND h.ownerGuid=u.ownerGuid AND h.mapId=u.mapId AND h.generation=u.generation "
        "WHERE u.unitId={} AND u.revision={} AND u.generation={} AND u.templateId={} AND u.propertyId={} "
        "AND u.ownerGuid={} AND u.mapId={} AND h.bnetAccountId={} AND h.profileId={} "
        "AND u.status=3 AND u.contract=0 AND u.paidUntil={} AND u.graceDays={} AND u.refund={} "
        "AND u.paidUntil+86400*u.graceDays<=UNIX_TIMESTAMP() FOR UPDATE)",
        lease.Id, lease.Revision, lease.Generation, lease.TemplateId, lease.PropertyId, lease.Owner,
        lease.MapId, scene->Account, scene->Profile, lease.PaidUntil, lease.GraceDays, lease.Refund);

    for (uint64 key : batch.Items)
        ReturnCopy(tx, *RpsCollection::World::Inventory().Find(key));
    // Store also rejects any remaining physical marker before archiving.
    tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        "WHERE EXISTS (SELECT 1 FROM rps_collection_placement WHERE scopeType=1 AND scopeId={} FOR UPDATE)",
        lease.PropertyId);
    return batch;
}
}
