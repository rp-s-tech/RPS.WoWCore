#include "RoleplayPropertyExpiry.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyTrade.h"
#include "RoleplayPropertyTransfer.h"
#include "RoleplayPropertyWmo.h"
#include "GameTime.h"
#include "Housing.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <utility>

namespace RpsProperty::Market
{
namespace
{
    using Clock = std::chrono::steady_clock;
    struct Retry
    {
        uint64 PropertyId = 0;
        Clock::time_point Next;
        uint32 Delay = 0;
    };

    // Only the WORLD thread reads or writes these, including Store callbacks.
    std::map<uint64, Retry> Retries;
    uint32 InFlight = 0;

    void Defer(uint64 id, uint64 property, char const* reason)
    {
        Retry& retry = Retries[id];
        retry.PropertyId = property;
        retry.Delay = retry.Delay ? std::min(retry.Delay * 2, 3600u) : 30u;
        retry.Next = Clock::now() + std::chrono::seconds(retry.Delay);
        TC_LOG_ERROR("housing", "RPS expiry deferred for unit {}, property {}: {}. Retrying in {}s",
            id, property, reason, retry.Delay);
    }

    void Release(Unit const& unit)
    {
        // Existing edits must settle first. Store returns all committed copies
        // in the same transaction as the refund, archive and address release.
        if (RpsCollection::Home::Pending(unit.PropertyId))
            return Defer(unit.Id, unit.PropertyId, "waiting for a collection write");

        Record const* source = Lookup(unit.TemplateId);
        Record const* scene = Lookup(unit.PropertyId);
        if (!source || !scene || source->Id == scene->Id || scene->Owner != unit.Owner || !scene->Account ||
            source->MapId != unit.MapId || scene->MapId != unit.MapId ||
            unit.Generation == std::numeric_limits<uint32>::max() || unit.Revision == std::numeric_limits<uint32>::max())
            return Defer(unit.Id, unit.PropertyId, "check template, ownership and revisions");
        bool const shell = unit.MapId != MapManager::PropertyWmoMapId ||
            (WmoEnabled() && Wmo::HasShell(source->Id) && Wmo::HasShell(scene->Id));
        bool const service = shell && ServiceAvailable(unit);
        if (!service && !RpsCollection::Home::Occupied(unit.PropertyId))
            return Defer(unit.Id, unit.PropertyId, shell ? "entrance or contract service unavailable" : "WMO unavailable");

        if (!LockForSale(scene->Id))
        {
            CloseVisits(scene->Id);
            return Defer(unit.Id, unit.PropertyId, "waiting for visits to end");
        }

        if (!service)
        {
            // A missing entrance must not strand personal copies. Keep the
            // contract and its refund intact until the service is repaired.
            ++InFlight;
            Store::Save(unit, 0, "recover",
                [id = unit.Id, property = scene->Id](bool committed)
                {
                    --InFlight;
                    FinishSale(property, committed, true);
                    Defer(id, property, committed ? "items recovered, waiting for entrance or service"
                        : "collection recovery pending, check inventory");
                },
                [scene](CharacterDatabaseTransaction const& tx)
                {
                    // FinishSale discards the cached scene. Persist all native
                    // changes first. SaveToDB omits collection-owned objects.
                    if (Player* owner = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(scene->Owner)))
                        if (Housing* house = owner->GetHousingByPropertyId(scene->Id))
                        {
                            if (house->GetOwnerGuid() != owner->GetGUID() || house->GetPropertyId() != scene->Id)
                                return false;
                            house->SaveToDB(tx);
                        }
                    return true;
                });
            return;
        }

        Unit next = unit;
        next.Status = Closed;
        next.Owner = 0;
        next.PropertyId = 0;
        next.PaidUntil = 0;
        next.Access = 0;
        next.Keys.clear();
        ++next.Generation;

        // The append runs synchronously. Store fences the unit until the exact
        // revision and nonce are verified, including on an uncertain COMMIT.
        ++InFlight;
        Store::Save(std::move(next), 0, "expired",
            [id = unit.Id, sold = *scene](bool committed)
            {
                --InFlight;
                if (committed)
                    Transfer::PublishSale(sold);
                FinishSale(sold.Id, committed);
                if (!committed)
                    return Defer(id, sold.Id, "check original receipt, wallet and inventory");
                Retries.erase(id);
                TC_LOG_INFO("housing", "RPS expiry archived property {} and closed unit {}", sold.Id, id);
            },
            [&unit, scene, source](CharacterDatabaseTransaction const& tx)
            {
                return ExpiredForRelease(unit, uint64(GameTime::GetGameTime())) &&
                    AppendExpiryReceipt(tx, unit, *scene) &&
                    Transfer::AppendSale(tx, nullptr, *scene, *source, unit.Id, true);
            });
    }
}

void UpdateExpiry()
{
    if (!ExpiryEnabled() || !TradeEnabled() || !InteriorsEnabled())
        return;

    // Bound both the scan and the number of outstanding transactions after
    // downtime. Keep a key instead of an iterator across registry updates.
    static Clock::time_point next;
    static uint64 cursor = 0;
    auto tick = Clock::now();
    if (tick < next)
        return;
    next = tick + std::chrono::seconds(1);
    uint64 const now = uint64(GameTime::GetGameTime());
    auto const& units = Store::All();
    auto it = units.upper_bound(cursor);
    for (uint32 count = 0; count < 128 && it != units.end() && InFlight < 4; ++count, ++it)
    {
        Unit const& unit = it->second;
        cursor = it->first;
        if (Store::Busy(unit.Id))
            continue;
        if (unit.Status != Owned || !unit.Owner || !unit.PropertyId || !unit.PaidUntil || !ExpiredForRelease(unit, now))
        {
            Retries.erase(unit.Id);
            continue;
        }
        if (auto retry = Retries.find(unit.Id); retry != Retries.end())
        {
            if (retry->second.PropertyId != unit.PropertyId)
                Retries.erase(retry);
            else if (tick < retry->second.Next)
                continue;
        }
        Release(unit);
    }
    if (it == units.end())
        cursor = 0;
}
}
