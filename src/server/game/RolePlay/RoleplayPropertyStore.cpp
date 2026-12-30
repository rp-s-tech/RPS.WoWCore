#include "RoleplayPropertyStore.h"

#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "Random.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayPropertyAccessPolicy.h"
#include "RoleplayPropertyRecovery.h"
#include "StringFormat.h"
#include "Util.h"
#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <set>
#include <tuple>
#include <utility>

namespace RpsProperty::Market::Store
{
namespace
{
    using Clock = std::chrono::steady_clock;
    using SourceKey = std::pair<uint8, uint64>;
    // Keep independently allocated addresses outside the pilot's scene ID
    // range. Legacy addresses keep their original IDs across an upgrade.
    constexpr uint64 FirstAddress = 1'000'000'000;
    constexpr uint64 LastAddress = std::numeric_limits<uint32>::max();
    uint64 NextAddress = FirstAddress;
    bool AddressSchema = false;

    // One writer per address, including wallet and ownership changes. An
    // indeterminate commit holds the reservation until primary readback.
    struct Write
    {
        Unit Next;
        uint32 PreviousRevision;
        uint64 Nonce;
        uint64 Actor;
        std::string Operation;
        std::function<void(bool)> Done;
        Clock::time_point RetryAt = Clock::time_point::max();
        uint32 Attempts = 0;
        bool Acknowledged = false;
        bool Settled = false;
    };

    std::map<uint64, Unit> Units;
    std::map<uint64, Write> Writes;
    AsyncCallbackProcessor<TransactionCallback> Commits;
    QueryCallbackProcessor Checks;
    bool Ready = false;

    // The catalog and callback queues are confined to WORLD. Only the
    // temporary spawn/template reservations below are read by MAP threads.
    std::mutex ReservationLock;
    std::map<SourceKey, uint32> ReservedRoutes;
    std::map<uint64, uint32> ReservedTemplates;

    void Reserve(Unit const& unit, bool active)
    {
        std::lock_guard lock(ReservationLock);
        if (active)
            ++ReservedTemplates[unit.TemplateId];
        else if (auto it = ReservedTemplates.find(unit.TemplateId); it != ReservedTemplates.end() && !--it->second)
            ReservedTemplates.erase(it);
        for (Route const& route : unit.Routes)
        {
            SourceKey const key{ route.Source.Kind, route.Source.Spawn };
            if (active)
                ++ReservedRoutes[key];
            else if (auto it = ReservedRoutes.find(key); it != ReservedRoutes.end() && !--it->second)
                ReservedRoutes.erase(it);
        }
    }

    bool ValidText(std::string value, size_t maxBytes, size_t maxChars)
    {
        if (value.empty() || value.size() > maxBytes || value.find('\0') != std::string::npos)
            return false;
        size_t length = utf8length(value);
        return length && length <= maxChars;
    }

    bool Extended(Unit const& u)
    {
        return u.Id != u.TemplateId || u.Contract != 0;
    }

    bool Valid(Unit const& u)
    {
        if (!u.Id || !u.TemplateId || !u.Generation || (u.MapId != 2783 && u.MapId != 5001)
            || (!AddressSchema && Extended(u)) || !AccessPolicy::ValidContract(u)
            || (u.Id != u.TemplateId && (u.Id < FirstAddress || u.Id > LastAddress))
            || u.Status > Parked || !ValidText(u.Name, 128, 64)
            || u.Price > 1'000'000'000 || u.Rent > 1'000'000'000 || u.Refund > u.Price
            || u.Keys.size() > AccessPolicy::MaxKeys || u.Keys.contains(0) || u.Routes.size() > 256)
            return false;
        if (u.Contract)
        {
            if (u.Status == Public || u.Rent || u.Refund || u.Days || u.MaxDays || u.GraceDays
                || (u.Contract == 1) != (u.Price != 0))
                return false;
        }
        else if (!u.Days || u.Days > 365 || u.MaxDays < u.Days || u.MaxDays > 3650 || u.GraceDays > 365)
            return false;
        if (u.Status == Parked)
        {
            // A parked owner retains the address but has no active scene.
            if (!u.Contract || !u.Owner || u.PropertyId || u.PaidUntil || u.Generation < 2)
                return false;
        }
        else if (u.Status == Owned ? !u.Owner || !u.PropertyId || u.PropertyId == u.TemplateId : u.Owner || u.PropertyId)
            return false;
        if ((u.Status == Public || u.Status == Owned) ? !AccessPolicy::ValidMask(u.Status, u.Access)
                                                     : u.Access || !u.Keys.empty())
            return false;

        std::set<std::tuple<uint8, uint64, uint32>> seen;
        for (Route const& route : u.Routes)
        {
            Endpoint const& ep = route.Source;
            if ((ep.Kind != 1 && ep.Kind != 2) || !ep.Spawn || !ep.Entry || !route.Flags
                || route.Flags > 31 || route.Sort > 65535 || !seen.emplace(ep.Kind, ep.Spawn, ep.Map).second)
                return false;
        }
        return true;
    }

    bool ValidParkingTransition(Unit const* old, Unit const& desired, bool transfer)
    {
        if (desired.Status != Parked && (!old || old->Status != Parked))
            return true;
        if (!old || old->Owner != desired.Owner || old->Contract != desired.Contract || old->Price != desired.Price)
            return false;
        // Changes to the physical routes may leave a parked address parked.
        if (old->Status == desired.Status)
            return desired.Generation == old->Generation;
        // Entering or leaving storage must include the scene transfer in the
        // same transaction. Old visits and keys cannot survive the transition.
        return transfer && (old->Status == Owned || desired.Status == Owned)
            && old->Generation != std::numeric_limits<uint32>::max() && desired.Generation == old->Generation + 1
            && !desired.Access && desired.Keys.empty();
    }

    bool SameRoutes(Unit const& a, Unit const& b)
    {
        return std::ranges::equal(a.Routes, b.Routes, [](Route const& left, Route const& right)
            { return left.Source == right.Source && left.Flags == right.Flags && left.Sort == right.Sort; });
    }

    bool ValidHandover(Unit const* old, Unit const& desired, uint64 actor, bool handover, bool transfer)
    {
        if (!handover)
            return !old || old->Status != Owned || desired.Status != Owned
                || (old->Owner == desired.Owner && old->PropertyId == desired.PropertyId);
        if (!old || !transfer || !TradeEnabled() || !InteriorsEnabled() || !HandoverEnabled()
            || old->Status != Owned || desired.Status != Owned || old->Contract || desired.Contract
            || desired.Owner != actor || old->Owner == desired.Owner || old->PropertyId == desired.PropertyId
            || old->Generation == std::numeric_limits<uint32>::max() || desired.Generation != old->Generation + 1
            || desired.Access || !desired.Keys.empty() || !SameRoutes(*old, desired)
            || old->Name != desired.Name || old->Price != desired.Price || old->Rent != desired.Rent
            || old->Refund != desired.Refund || old->Days != desired.Days || old->MaxDays != desired.MaxDays
            || old->GraceDays != desired.GraceDays)
            return false;

        uint64 const now = uint64(GameTime::GetGameTime());
        if (old->PaidUntil <= now || desired.PaidUntil <= now)
            return false;

        bool entrance = false, exchange = false;
        for (Route const& route : old->Routes)
            if (CanBind(route.Source))
            {
                entrance = entrance || (route.Flags & Enter);
                exchange = exchange || (route.Flags & (Sell | Buy)) == (Sell | Buy);
            }
        return entrance && exchange;
    }

    void RequireHandoverReceipts(CharacterDatabaseTransaction const& tx, Unit const& old, Unit const& next)
    {
        // The interaction layer checks the live participants. The transaction
        // also binds both receipts to the same persisted buying/selling route.
        tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE (SELECT COUNT(*) FROM rps_property_trade_receipt sold "
            "JOIN rps_property_trade_receipt bought ON bought.unitId=sold.unitId AND bought.kind=sold.kind "
            "AND bought.spawnId=sold.spawnId AND bought.entry=sold.entry AND bought.mapId=sold.mapId "
            "JOIN rps_property_route r ON r.unitId=sold.unitId AND r.kind=sold.kind "
            "AND r.spawnId=sold.spawnId AND r.entry=sold.entry AND r.mapId=sold.mapId "
            "WHERE sold.unitId={} AND sold.operation='sell' AND sold.revision={} AND sold.generation={} "
            "AND sold.ownerGuid={} AND sold.propertyId={} AND bought.operation='buy' AND bought.revision={} "
            "AND bought.generation={} AND bought.ownerGuid={} AND bought.propertyId={} AND bought.paidUntil={} "
            "AND (r.flags & {})={} AND EXISTS (SELECT 1 FROM rps_property_route e "
            "WHERE e.unitId=sold.unitId AND (e.flags & {})<>0))<>1",
            old.Id, old.Revision + 1, old.Generation, old.Owner, old.PropertyId, next.Revision,
            next.Generation, next.Owner, next.PropertyId, next.PaidUntil, uint32(Buy | Sell), uint32(Buy | Sell), uint32(Enter));
    }

    bool Duplicate(Unit const& desired, uint64 actor, std::string const& action)
    {
        auto sameAddress = [&](Unit const& other)
        {
            return desired.Id != other.Id && desired.TemplateId == other.TemplateId
                && ((!desired.Revision && !InteriorsEnabled()) || desired.Name == other.Name);
        };
        return std::ranges::any_of(Units, [&](auto const& item) { return sameAddress(item.second); })
            || std::ranges::any_of(Writes, [&](auto const& item)
            {
                Write const& write = item.second;
                return sameAddress(write.Next) || (action.starts_with("draft:") && write.Actor == actor && write.Operation == action);
            });
    }

    // Detect 04 independently of the flag. On downgrade read the contract
    // column so a perpetual agreement can never be rewritten as a lease.
    bool CheckAddresses()
    {
        QueryResult schema = CharacterDatabase.Query(
            "SELECT (SELECT COUNT(*) FROM information_schema.columns WHERE table_schema=DATABASE() "
            "AND table_name='rps_property_unit' AND column_name='contract'),"
            "COUNT(CASE WHEN index_name='uq_rps_unit_template' AND column_name='templateId' THEN 1 END),"
            "COUNT(CASE WHEN index_name='uq_rps_unit_address' THEN 1 END),"
            "COUNT(CASE WHEN index_name='uq_rps_unit_address' AND non_unique=0 AND sub_part IS NULL AND "
            "((seq_in_index=1 AND column_name='templateId') OR (seq_in_index=2 AND column_name='name')) THEN 1 END) "
            "FROM information_schema.statistics WHERE table_schema=DATABASE() AND table_name='rps_property_unit'");
        if (!schema)
            return false;
        Field* f = schema->Fetch();
        AddressSchema = f[0].GetUInt64() == 1 && !f[1].GetUInt64() && f[2].GetUInt64() == 2 && f[3].GetUInt64() == 2;
        if (AddressSchema)
            return true;
        if (!InteriorsEnabled() && !f[0].GetUInt64() && f[1].GetUInt64() == 1 && !f[2].GetUInt64())
            return true;
        TC_LOG_ERROR("housing", "RPS property market: missing or incomplete characters/2026_12_27_00_rps_housing.sql");
        return false;
    }

    // Missing tables or columns in a direct query abort the core. Preflight
    // this optional migration before touching any market table at startup.
    bool HasSchema()
    {
        QueryResult schema = CharacterDatabase.Query(
            "SELECT COUNT(*) FROM information_schema.columns c "
            "JOIN information_schema.tables t ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
            "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND ("
            "(c.table_name='rps_property' AND c.column_name IN ('propertyId','ownerGuid','mapId','generation')) OR "
            "(c.table_name='rps_property_unit' AND c.column_name IN ('unitId','templateId','propertyId','ownerGuid',"
            "'mapId','generation','revision','status','name','price','rent','refund','periodDays','maxDays',"
            "'graceDays','paidUntil','accessMask')) OR "
            "(c.table_name='rps_property_route' AND c.column_name IN ('unitId','kind','spawnId','mapId','entry','flags','sortOrder')) OR "
            "(c.table_name='rps_property_key' AND c.column_name IN ('unitId','generation','guestGuid','expiresAt')) OR "
            "(c.table_name='rps_property_change' AND c.column_name IN ('unitId','revision','generation','actorGuid','operation','nonce','createdAt')) OR "
            "(c.table_name='rps_property_admission' AND c.column_name IN ('actorGuid','interactionId','unitId','propertyId','generation',"
            "'kind','spawnId','entry','mapId','returnX','returnY','returnZ','returnO','mode','createdAt')) OR "
            "(c.table_name='rps_property_guard' AND c.column_name='id' AND c.column_key='PRI'))");
        return schema && schema->Fetch()[0].GetUInt64() == 55;
    }

    // LEFT JOIN a singleton to distinguish an empty registry from a failed SELECT.
    bool Load(std::map<uint64, Unit>& result)
    {
        QueryResult rows = CharacterDatabase.PQuery(
            "SELECT u.unitId,u.templateId,u.propertyId,u.ownerGuid,u.mapId,u.generation,u.revision,u.status,u.name,"
            "u.price,u.rent,u.refund,u.periodDays,u.maxDays,u.graceDays,u.paidUntil,u.accessMask,"
            "t.propertyId AS templatePropertyId,p.propertyId AS ownedPropertyId,c.revision AS changeRevision,{} AS contractType "
            "FROM (SELECT 1) s LEFT JOIN rps_property_unit u ON 1=1 "
            "LEFT JOIN rps_property t ON t.propertyId=u.templateId AND t.mapId=u.mapId "
            "LEFT JOIN rps_property p ON p.propertyId=u.propertyId AND p.ownerGuid=u.ownerGuid "
            "AND p.mapId=u.mapId AND p.generation=u.generation "
            "LEFT JOIN rps_property_change c ON c.unitId=u.unitId AND c.revision=u.revision AND c.generation=u.generation",
            AddressSchema ? "u.contract" : "0");
        if (!rows)
            return false;
        do
        {
            Field* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            Unit u;
            u.Id = f[0].GetUInt64();
            u.TemplateId = f[1].GetUInt64();
            u.PropertyId = f[2].GetUInt64();
            u.Owner = f[3].GetUInt64();
            u.MapId = f[4].GetUInt32();
            u.Generation = f[5].GetUInt32();
            u.Revision = f[6].GetUInt32();
            u.Status = f[7].GetUInt8();
            u.Name = f[8].GetString();
            u.Price = f[9].GetUInt32();
            u.Rent = f[10].GetUInt32();
            u.Refund = f[11].GetUInt32();
            u.Days = f[12].GetUInt32();
            u.MaxDays = f[13].GetUInt32();
            u.GraceDays = f[14].GetUInt32();
            u.PaidUntil = f[15].GetUInt64();
            u.Access = f[16].GetUInt32();
            if (AddressSchema)
                u.Contract = f[20].GetUInt8();
            if (!u.Revision || f[17].IsNull() || (!f[2].IsNull() && f[18].IsNull()) || f[19].IsNull()
                || !result.emplace(u.Id, std::move(u)).second)
                return false;
        } while (rows->NextRow());

        rows = CharacterDatabase.Query("SELECT r.unitId,r.kind,r.spawnId,r.entry,r.mapId,r.flags,r.sortOrder "
            "FROM (SELECT 1) s LEFT JOIN rps_property_route r ON 1=1 ORDER BY r.unitId,r.sortOrder,r.kind,r.spawnId,r.mapId");
        if (!rows)
            return false;
        do
        {
            Field* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            auto it = result.find(f[0].GetUInt64());
            if (it == result.end() || it->second.Routes.size() >= 256)
                return false;
            it->second.Routes.push_back({ { f[1].GetUInt8(), f[2].GetUInt64(), f[3].GetUInt32(), f[4].GetUInt32() },
                f[5].GetUInt32(), f[6].GetUInt32() });
        } while (rows->NextRow());

        rows = CharacterDatabase.Query("SELECT k.unitId,k.generation,k.guestGuid,k.expiresAt "
            "FROM (SELECT 1) s LEFT JOIN rps_property_key k ON 1=1");
        if (!rows)
            return false;
        do
        {
            Field* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            auto it = result.find(f[0].GetUInt64());
            if (it == result.end() || it->second.Generation != f[1].GetUInt32() || it->second.Keys.size() >= AccessPolicy::MaxKeys
                || !it->second.Keys.emplace(f[2].GetUInt64(), f[3].GetUInt64()).second)
                return false;
        } while (rows->NextRow());

        std::set<uint64> templates;
        for (auto const& [id, u] : result)
            templates.insert(u.TemplateId);
        for (auto const& [id, u] : result)
            if (!Valid(u) || templates.contains(u.PropertyId))
            {
                TC_LOG_ERROR("housing", "RPS property market: invalid unit {}", id);
                return false;
            }
        return true;
    }

    // The extension is optional. Its statements must not be prepared when the
    // feature is disabled. Variable text is always bound as hex byte literals.
    std::string Hex(std::string const& text)
    {
        return Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(text.data()), text.size());
    }

    void AppendUnit(CharacterDatabaseTransaction const& tx, Unit const& u, Unit const* old)
    {
        std::string fields = Trinity::StringFormat(
            "templateId={},propertyId={},ownerGuid={},mapId={},generation={},revision={},status={},name=x'{}',"
            "price={},rent={},refund={},periodDays={},maxDays={},graceDays={},paidUntil={},accessMask={}",
            u.TemplateId, u.PropertyId ? std::to_string(u.PropertyId) : "NULL", u.Owner, u.MapId, u.Generation,
            u.Revision, u.Status, Hex(u.Name), u.Price, u.Rent, u.Refund, u.Days, u.MaxDays, u.GraceDays, u.PaidUntil, u.Access);
        if (AddressSchema)
            fields += ",contract=" + std::to_string(u.Contract);
        if (old)
        {
            tx->PAppend("UPDATE rps_property_unit SET {} WHERE unitId={} AND revision={} AND generation={}",
                fields, u.Id, old->Revision, old->Generation);
            // A stale revision must abort the entire transaction, including any
            // subsequent wallet mutation. A zero-row UPDATE alone is successful.
            tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE ROW_COUNT()<>1");
        }
        else
            tx->PAppend("INSERT INTO rps_property_unit SET unitId={},{}", u.Id, fields);

        if (!old || old->Generation != u.Generation || old->Keys != u.Keys)
        {
            tx->PAppend("DELETE FROM rps_property_key WHERE unitId={}", u.Id);
            for (auto const& [guest, expiry] : u.Keys)
                tx->PAppend("INSERT INTO rps_property_key (unitId,generation,guestGuid,expiresAt) VALUES ({},{},{},{})",
                    u.Id, u.Generation, guest, expiry);
        }

        if (!old || !SameRoutes(*old, u))
        {
            tx->PAppend("DELETE FROM rps_property_route WHERE unitId={}", u.Id);
            for (Route const& route : u.Routes)
                tx->PAppend("INSERT INTO rps_property_route (unitId,kind,spawnId,mapId,entry,flags,sortOrder) "
                    "VALUES ({},{},{},{},{},{},{})", u.Id, route.Source.Kind, route.Source.Spawn, route.Source.Map,
                    route.Source.Entry, route.Flags, route.Sort);
        }
    }

    void Check(uint64 id)
    {
        Write& write = Writes.at(id);
        write.RetryAt = Clock::time_point::max();
        // A new connection can race an unacknowledged COMMIT. A locking
        // SELECT in autocommit is insufficient on MariaDB. Wait for the
        // address writer in a separate worker transaction before readback.
        if (!write.Settled)
        {
            auto barrier = CharacterDatabase.BeginTransaction();
            barrier->RequireSession();
            barrier->PAppend("DO (SELECT revision FROM rps_property_unit WHERE unitId={} FOR UPDATE)", id);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(barrier)).AfterComplete([id](bool settled)
            {
                Write& current = Writes.at(id);
                if (!settled)
                {
                    if (!current.Attempts++)
                        TC_LOG_ERROR("housing", "RPS property market: pending commit barrier for unit {}", id);
                    current.RetryAt = Clock::now() + std::chrono::seconds(std::min(current.Attempts, 15u));
                    return;
                }
                current.Settled = true;
                Check(id);
            });
            return;
        }
        std::string sql = Trinity::StringFormat(
            "SELECT c.nonce,u.revision,u.generation FROM (SELECT 1) s "
            "LEFT JOIN rps_property_unit u ON u.unitId={} "
            "LEFT JOIN rps_property_change c ON c.revision={} AND c.unitId={}", id, write.Next.Revision, id);
        Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([id](QueryResult result)
        {
            Write& current = Writes.at(id);
            if (!result)
            {
                if (!current.Attempts++)
                    TC_LOG_ERROR("housing", "RPS property market: pending readback for unit {}", id);
                current.RetryAt = Clock::now() + std::chrono::seconds(std::min(current.Attempts, 15u));
                return;
            }

            Field* row = result->Fetch();
            uint32 const revision = row[1].GetUInt32();
            bool const committed = !row[0].IsNull() && row[0].GetUInt64() == current.Nonce
                && revision == current.Next.Revision && row[2].GetUInt32() == current.Next.Generation;
            bool const unchanged = !current.Acknowledged && row[0].IsNull() && revision == current.PreviousRevision;
            if (!committed && !unchanged)
            {
                // Unexpected external writer. Never expose a stale authorization
                // or retry the debit. Keep this address fenced until reload.
                TC_LOG_ERROR("housing", "RPS property market: revision conflict for unit {}, restart after reconciliation", id);
                return;
            }

            auto done = std::move(current.Done);
            if (committed)
            {
                Units.insert_or_assign(id, current.Next);
                Refresh();
            }
            Reserve(current.Next, false);
            Writes.erase(id);
            if (done)
                done(committed);
        }));
    }
}

bool Initialize()
{
    if (Ready)
        return true;
    std::map<uint64, Unit> loaded;
    if (!HasSchema() || !CheckAddresses() || !Load(loaded))
    {
        TC_LOG_ERROR("housing", "RPS property market disabled: invalid or unavailable registry");
        return false;
    }
    Units.swap(loaded);
    if (!Units.empty() && Units.rbegin()->first >= FirstAddress)
        NextAddress = Units.rbegin()->first + 1;
    Ready = true;
    return true;
}

void Update()
{
    Commits.ProcessReadyCallbacks();
    Checks.ProcessReadyCallbacks();
    auto const now = Clock::now();
    for (auto const& [id, write] : Writes)
        if (now >= write.RetryAt)
            Check(id);
}

Unit const* Get(uint64 id)
{
    auto it = Units.find(id);
    return it != Units.end() ? &it->second : nullptr;
}

std::map<uint64, Unit> const& All() { return Units; }
bool Busy(uint64 id) { return Writes.contains(id); }

uint64 AllocateId()
{
    if (!Ready || !AddressSchema || !InteriorsEnabled())
        return 0;
    while (NextAddress <= LastAddress && (Units.contains(NextAddress) || Busy(NextAddress)))
        ++NextAddress;
    return NextAddress <= LastAddress ? NextAddress++ : 0;
}

bool PendingRoute(uint8 kind, uint64 spawnId)
{
    std::lock_guard lock(ReservationLock);
    return ReservedRoutes.contains({ kind, spawnId });
}

bool PendingTemplate(uint64 propertyId)
{
    std::lock_guard lock(ReservationLock);
    return ReservedTemplates.contains(propertyId);
}

void Save(Unit desired, uint64 actor, std::string action, std::function<void(bool)> done, Append append)
{
    uint64 const id = desired.Id;
    Unit const* old = Get(id);
    bool const handover = action == "handover";
    // Two participant receipts need distinct (unitId, revision) keys, but only
    // the final state is ever published or visible to an admission check.
    uint32 const step = handover ? 2u : 1u;
    uint32 const previousRevision = old ? old->Revision : 0u;
    // On WORLD this check and the reservation below are indivisible. A pending
    // collection edit holds the old scene even after its owner disconnects.
    // GuestAccess checks Busy() in the opposite direction. Keep the entrance
    // rules stable until the collection write has been verified on WORLD.
    bool const changesScene = !old || old->Generation != desired.Generation
        || old->Owner != desired.Owner || old->PropertyId != desired.PropertyId;
    uint64 const previousProperty = old ? old->PropertyId : 0;
    bool const release = old && action == "expired" && desired.Status == Closed && !desired.Owner
        && !desired.PropertyId && desired.Generation == old->Generation + 1;
    bool const keep = old && action == "recover" && !changesScene && desired.Status == Owned
        && desired.PaidUntil == old->PaidUntil && desired.Contract == old->Contract;
    bool const recover = previousProperty && !actor && append && (release || keep)
        && RpsCollection::Home::Occupied(previousProperty);
    if (!Ready || Busy(id) || !Valid(desired) || !ValidText(action, 96, 96)
        || (action == "recover" && !recover)
        || (old && previousProperty && (old->Access != desired.Access || old->Keys != desired.Keys)
            && RpsCollection::Home::Pending(previousProperty))
        || (changesScene && (RpsCollection::Home::Occupied(desired.TemplateId)
            || (previousProperty && !recover && RpsCollection::Home::Occupied(previousProperty))
            || (desired.PropertyId && RpsCollection::Home::Occupied(desired.PropertyId))))
        || (!InteriorsEnabled() && (Extended(desired) || (old && Extended(*old))))
        || !ValidParkingTransition(old, desired, bool(append))
        || !ValidHandover(old, desired, actor, handover, bool(append))
        || (old && old->TemplateId != desired.TemplateId)
        || ((!old || old->Name != desired.Name) && Duplicate(desired, actor, action))
        || desired.Revision != previousRevision || desired.Revision > std::numeric_limits<uint32>::max() - step
        || (old && (old->MapId != desired.MapId || desired.Generation < old->Generation))
        || (old && (old->Owner != desired.Owner || old->PropertyId != desired.PropertyId)
            && (desired.Generation == old->Generation || desired.Access || !desired.Keys.empty())))
    {
        if (done)
            done(false);
        return;
    }

    desired.Revision += step;
    auto tx = CharacterDatabase.BeginTransaction();
    tx->RequireSession();
    if (recover)
    {
        auto batch = Recovery::Stage(tx, *old);
        if (!batch)
        {
            if (done)
                done(false);
            return;
        }
        // The same callback handles early aborts and the verified commit.
        // If readback is inconclusive, Check retains both reservations.
        done = [items = std::move(*batch), callback = std::move(done)](bool committed)
        {
            items.Finish(committed);
            if (callback)
                callback(committed);
        };
    }
    if (!old && action.starts_with("draft:"))
        tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE EXISTS (SELECT 1 FROM rps_property_change WHERE actorGuid={} AND operation=x'{}')", actor, Hex(action));
    AppendUnit(tx, desired, old);
    // The address is locked. Check persisted markers before the transfer can
    // save, archive or delete any scene, even if the collection is offline.
    if (changesScene || recover)
        tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE EXISTS (SELECT 1 FROM rps_property_decor WHERE propertyId IN ({},{},{}) "
            "AND CAST(sourceValue AS BINARY)='RPS_COLLECTION' FOR UPDATE)",
            desired.TemplateId, previousProperty, desired.PropertyId);
    if (append && !append(tx))
    {
        if (done)
            done(false);
        return;
    }
    if (handover)
        RequireHandoverReceipts(tx, *old, desired);

    // Ownership is inserted after the address in a purchase. Verify both
    // references after the optional transaction extension, before the receipt.
    tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        "WHERE NOT EXISTS (SELECT 1 FROM rps_property_unit u "
        "JOIN rps_property t ON t.propertyId=u.templateId AND t.mapId=u.mapId "
        "LEFT JOIN rps_property p ON p.propertyId=u.propertyId AND p.ownerGuid=u.ownerGuid "
        "AND p.mapId=u.mapId AND p.generation=u.generation "
        "WHERE u.unitId={} AND u.revision={} AND u.generation={} AND (u.propertyId IS NULL OR p.propertyId IS NOT NULL)) "
        "OR EXISTS (SELECT 1 FROM rps_property_unit WHERE propertyId={} OR templateId={})",
        id, desired.Revision, desired.Generation, desired.TemplateId, desired.PropertyId);
    uint64 const nonce = (uint64(rand32()) << 32) | rand32();
    tx->PAppend("INSERT INTO rps_property_change (unitId,revision,generation,actorGuid,operation,nonce,createdAt) "
        "VALUES ({},{},{},{},x'{}',{},UNIX_TIMESTAMP())", id, desired.Revision, desired.Generation, actor, Hex(action), nonce);

    Reserve(desired, true);
    Writes.emplace(id, Write{ std::move(desired), previousRevision, nonce, actor, std::move(action), std::move(done) });
    Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([id](bool acknowledged)
    {
        Write& current = Writes.at(id);
        current.Acknowledged = acknowledged;
        current.Settled = acknowledged;
        Check(id);
    });
}
}
