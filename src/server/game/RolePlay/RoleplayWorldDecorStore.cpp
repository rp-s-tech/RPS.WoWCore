#include "RoleplayWorldDecorStore.h"
#include "RoleplayCollectionGroupMeta.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayDecorDyeRecovery.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayWorldDecorPlan.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldModels.h"

#include "AsyncCallbackProcessor.h"
#include "BattlenetAccountMgr.h"
#include "CharacterCache.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "GridDefines.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "StringFormat.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace RpsWorldDecor::Store
{
namespace Pilot = RpsCollection::World;
namespace
{
    constexpr uint64 EndId = uint64(1) << 47;
    constexpr float CellSize = 128.0f;
    using Cell = std::tuple<uint32, int32, int32>;
    using Clock = std::chrono::steady_clock;

    // Keep unlinked game accounts in their own namespace. Map 0 is valid.
    using Quota = std::tuple<uint32, uint32, uint32, bool>;
    constexpr Quota AccountMap(uint32 bnetId, uint32 gameAccountId, uint32 mapId, bool service = false)
    {
        return { bnetId, bnetId ? 0u : gameAccountId, mapId, service };
    }

    constexpr Quota AccountMap(Record const& row)
    {
        return AccountMap(row.BnetAccountId, row.GameAccountId, row.Map, row.Service);
    }

    static_assert(AccountMap(1, 2, 0) == AccountMap(1, 3, 0));
    static_assert(AccountMap(1, 2, 0) != AccountMap(1, 2, 1));
    static_assert(AccountMap(1, 2, 0) != AccountMap(0, 1, 0));
    static_assert(AccountMap(0, 1, 0) != AccountMap(0, 2, 0));

    // A brand new preview has no database row. A returned instance may
    // reactivate only its own verified removal, once per revision.
    struct Reservation
    {
        uint64 Owner;
        uint32 Entry = 0;
        uint64 Revision = 0;
        Dyes::Slots Colors{};
    };

    enum class Action { Create, Restore, Move, Remove, Transfer, Dye };
    bool AllowDyes = false;
    bool HasGuard = false;

    struct Write
    {
        Record Next;
        uint64 Nonce;
        Action Operation;
        Callback Done;
        Graph::Plan Branch;
        uint64 EditorEpoch = 0;
        Pilot::Batch Copies;
        bool WholeTree = false;
        bool Detaching = false;
        Clock::time_point RetryAt = Clock::time_point::max();
        unsigned Attempts = 0;
        bool DyeSettled = false;
    };

    bool Loaded = false;
    bool Grouping = false;
    bool AutoDetach = false;
    bool DissolveRoot = false;
    bool ReadOnly = false;
    std::unordered_map<uint64, Graph::Link> Edges;
    std::unordered_map<uint64, std::set<uint64>> Kids;
    std::set<uint64> Locked;
    uint64 NextId = 1;
    uint32 MaxPerAccountPerMap = 500;
    std::map<Quota, uint32> Counts;
    std::unordered_map<uint64, Record> Objects;
    std::map<Cell, std::set<uint64>> Cells;
    std::unordered_map<uint64, Reservation> Reservations;
    bool KeepDyedReturns = false;
    // Only the IDs are indexed here. Each color triple belongs to one reservation.
    std::unordered_map<uint64, std::set<uint64>> DyedByOwner;

    void RememberReturn(uint64 id, Reservation const& item)
    {
        if (Reservations.emplace(id, item).second && KeepDyedReturns && item.Colors != Dyes::Slots{})
            DyedByOwner[item.Owner].insert(id);
    }

    // Startup only. LEFT JOIN supplies a NULL row only for an empty shelf.
    // UNION with untyped NULLs promotes unsigned fields to NEWDECIMAL on MySQL.
    // Historical blank tombstones are not inventory. Restore uses this row's
    // owner, entry and revision, never its old pose, map or attachment.
    bool LoadDyedReturns()
    {
        QueryResult result = CharacterDatabase.Query(
            "SELECT d.id,d.ownerGuid,d.decorEntry,d.revision,p.dye0,p.dye1,p.dye2 "
            "FROM (SELECT 1 AS marker) h LEFT JOIN (rps_world_decor_dye p JOIN rps_world_decor d ON d.id=p.id) "
            "ON d.removed=1 AND (p.dye0<>0 OR p.dye1<>0 OR p.dye2<>0)");
        if (!result)
            return false;
        do
        {
            Field* f = result->Fetch();
            if (f[0].IsNull())
                continue;
            uint64 const id = f[0].GetUInt64();
            Reservation const item{ f[1].GetUInt64(), f[2].GetUInt32(), f[3].GetUInt64(),
                { f[4].GetUInt32(), f[5].GetUInt32(), f[6].GetUInt32() } };
            if (!id || id >= NextId || !item.Owner || !item.Entry || !item.Revision || Objects.contains(id)
                || Models::IsReserved(item.Entry) || !sHouseDecorStore.HasRecord(item.Entry))
            {
                TC_LOG_ERROR("housing", "RPS world decor: ignoring invalid stored item {}", id);
                continue;
            }
            RememberReturn(id, item);
        } while (result->NextRow());
        TC_LOG_INFO("housing", "RPS world decor: loaded {} dyed returns for {} owners", Reservations.size(), DyedByOwner.size());
        return true;
    }

    std::unordered_map<uint64, Write> Writes;
    std::set<uint64> ResolvingTransfers;
    AsyncCallbackProcessor<TransactionCallback> Commits;
    QueryCallbackProcessor Checks;

    // Startup only. Resolve the legacy owner GUIDs in batches, even when the
    // login and character databases are on different hosts. A NULL link is a
    // game account, a failed lookup must not silently split a Battle.net quota.
    bool LoadAccounts(std::map<uint32, uint32>& accounts)
    {
        auto it = accounts.begin();
        while (it != accounts.end())
        {
            std::string ids;
            for (unsigned i = 0; i < 500 && it != accounts.end(); ++i, ++it)
            {
                if (i)
                    ids += ',';
                ids += std::to_string(it->first);
            }
            std::string sql = Trinity::StringFormat(
                "SELECT a.id,a.battlenet_account FROM (SELECT 1) s LEFT JOIN account a ON a.id IN ({})", ids);
            QueryResult result = LoginDatabase.Query(sql.c_str());
            if (!result)
                return false;
            do
            {
                Field* f = result->Fetch();
                if (!f[0].IsNull() && !f[1].IsNull())
                    accounts.at(f[0].GetUInt32()) = f[1].GetUInt32();
            } while (result->NextRow());
        }
        return true;
    }

    int32 CellIndex(float value)
    {
        return int32(std::floor(value / CellSize));
    }

    Cell Location(Record const& record)
    {
        return { record.Map, CellIndex(record.X), CellIndex(record.Y) };
    }

    bool Valid(Record const& row, bool beforeReconciliation = false)
    {
        // The scene table has no service bit. Only a matching collection
        // placement can establish it before the row is published.
        if (Models::IsReserved(row.Entry))
        {
            if (!RpsCollection::Enabled() || (!beforeReconciliation && !row.Service) || !Models::IsModel(row.Entry)
                || row.Unmanaged || row.Dyes != Dyes::Slots{}
                || bool(row.GameObjectEntry) != bool(row.GameObjectPairVersion)
                || (row.GameObjectEntry && row.GameObjectPairVersion != RpsCollection::StaffPairVersion(row.Entry - Models::FileBase)))
                return false;
        }
        else if (!sHouseDecorStore.HasRecord(row.Entry))
            return false;

        auto const* map = sMapStore.LookupEntry(row.Map);
        float norm = row.RotX * row.RotX + row.RotY * row.RotY + row.RotZ * row.RotZ + row.RotW * row.RotW;
        return row.Owner && row.Layers && row.Entry
            && map && map->InstanceType == MAP_COMMON && Trinity::IsValidMapCoord(row.X, row.Y, row.Z)
            && std::abs(norm - 1.0f) < 0.001f && row.Scale >= 0.01f && row.Scale <= 5.0f;
    }

    void Erase(uint64 id)
    {
        auto old = Objects.find(id);
        if (old == Objects.end())
            return;
        auto cell = Cells.find(Location(old->second));
        if (cell != Cells.end())
        {
            cell->second.erase(id);
            if (cell->second.empty())
                Cells.erase(cell);
        }
        auto count = Counts.find(AccountMap(old->second));
        if (!old->second.Unmanaged && count != Counts.end() && !--count->second)
            Counts.erase(count);
        Objects.erase(old);
    }

    void Publish(Record const& row)
    {
        Erase(row.Id);
        Objects.emplace(row.Id, row);
        if (!row.SpawnGuid)
            Cells[Location(row)].insert(row.Id);
        if (!row.Unmanaged && (row.GameAccountId || row.BnetAccountId))
            ++Counts[AccountMap(row)];
    }

    void SetAttachment(uint64 id, Graph::Link const& edge)
    {
        auto it = Edges.find(id);
        if (it != Edges.end())
        {
            auto parent = Kids.find(it->second.ParentId);
            parent->second.erase(id);
            if (parent->second.empty())
                Kids.erase(parent);
            Edges.erase(it);
        }
        if (edge.ParentId)
        {
            Edges.emplace(id, edge);
            Kids[edge.ParentId].insert(id);
        }
    }

    void LoadAttachments(std::set<uint64> const& omittedModels)
    {
        bool const requested = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Grouping.Enable", false, true);
        std::unordered_map<uint64, Graph::Link> links;
        auto const state = Links::Load(links);
        HasGuard = state == Links::State::Ready;
        if (state == Links::State::Missing)
        {
            if (requested)
                TC_LOG_ERROR("housing", "RPS decor grouping unavailable: apply characters/2026_12_27_00_rps_housing.sql");
            return;
        }
        // A partial migration or a damaged graph cannot safely be treated as
        // independent objects. Keep the world visible, fail closed for editing.
        ReadOnly = true;
        if (state == Links::State::Error)
            return;
        // A rollback to the old collection hides synthetic decor. Edges
        // between hidden or spawn-protected objects cannot be edited in that
        // mode. Keep them intact in SQL and restore them with the collection.
        if (!omittedModels.empty())
        {
            auto hidden = [&](uint64 id)
            {
                Record const* row = Lookup(id);
                return omittedModels.contains(id) || (row && row->SpawnGuid);
            };
            std::erase_if(links, [&](auto const& link)
            {
                auto const& [child, edge] = link;
                return (omittedModels.contains(child) || omittedModels.contains(edge.ParentId))
                    && hidden(child) && hidden(edge.ParentId);
            });
        }
        for (auto const& [child, edge] : links)
        {
            auto parent = Lookup(edge.ParentId);
            auto row = Lookup(child);
            // A materialized group retains its original tree and frozen scene
            // poses. A live decor must never inherit an attachment to a GO.
            if (!parent || !row || bool(parent->SpawnGuid) != bool(row->SpawnGuid)
                || (!parent->SpawnGuid && (parent->GameObjectEntry || row->GameObjectEntry))
                || (row->SpawnGuid && parent->Service != row->Service))
            {
                TC_LOG_ERROR("housing", "RPS world decor invalid attachment {} -> {}: missing placement or mixed forms",
                    child, edge.ParentId);
                return;
            }
            if (!Graph::Matches(*parent, *row, edge))
            {
                Record expected = *row;
                if (Graph::Apply(*parent, edge, expected))
                    TC_LOG_ERROR("housing", "RPS world decor invalid attachment {} -> {}: position ({}, {}, {}), expected ({}, {}, {}), "
                        "rotation ({}, {}, {}, {}), expected ({}, {}, {}, {})", child, edge.ParentId,
                        row->X, row->Y, row->Z, expected.X, expected.Y, expected.Z, row->RotX, row->RotY, row->RotZ, row->RotW,
                        expected.RotX, expected.RotY, expected.RotZ, expected.RotW);
                else
                    TC_LOG_ERROR("housing", "RPS world decor invalid attachment {} -> {}: incompatible scope or invalid transform",
                        child, edge.ParentId);
                return;
            }
        }
        for (auto const& [child, edge] : links)
            Objects.at(child).ParentId = edge.ParentId;
        if (!Graph::Forest(Objects))
        {
            for (auto const& [child, edge] : links)
                Objects.at(child).ParentId = 0;
            return;
        }
        for (auto const& [child, edge] : links)
            SetAttachment(child, edge);
        Grouping = requested;
        AutoDetach = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Grouping.AutoDetach", false, true);
        DissolveRoot = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Grouping.DissolveRoot", false, true);
        ReadOnly = false;
    }

    bool PrepareBranch(Record const& next, bool split, Graph::Plan& plan, std::function<bool(Record const&)> const& allowed = {},
        bool dissolveRoot = false)
    {
        if (ReadOnly || next.Revision == std::numeric_limits<uint64>::max() || Pending(next.Id))
            return false;
        if (!next.ParentId && !Edges.contains(next.Id) && !Kids.contains(next.Id))
            return !allowed || (allowed(next) && (!Lookup(next.Id) || allowed(*Lookup(next.Id))));
        return Grouping && Graph::Prepare(Objects, Edges, Kids, next, split, Pending,
            [&](Record const& row) { return !row.SpawnGuid && Valid(row) && (!allowed || allowed(row)); }, plan, dissolveRoot);
    }

    bool PrepareDetach(Record const& current, Record const& next, Graph::Plan& plan,
        std::function<bool(Record const&)> const& allowed)
    {
        if (!CanDetach(current))
            return false;
        // A split has no destination parent. Check the original support before
        // Graph::Prepare protects its path and validates each changing placement.
        if (current.ParentId)
        {
            Record const* parent = Lookup(current.ParentId);
            Graph::Link const* edge = Attachment(current.Id);
            if (!parent || !edge || !Graph::Matches(*parent, current, *edge) || !Valid(*parent)
                || (allowed && !allowed(*parent)))
                return false;
        }
        return PrepareBranch(next, true, plan, allowed, DissolveRootEnabled()) && !plan.Locks.empty();
    }

    // Called only after the root and every follower have been verified.
    // A single removal publishes the unlinked survivors in place. Only an
    // explicit whole-tree return removes their records and GO metadata.
    void PublishVerified(Write const& pending, std::vector<uint64>& refresh)
    {
        uint64 const id = pending.Next.Id;
        bool const removing = pending.Operation == Action::Remove;
        if (Grouping && pending.Operation != Action::Dye)
        {
            SetAttachment(id, pending.Branch.Attachment);
            refresh.push_back(id);
            for (auto const& child : pending.Branch.Followers)
            {
                refresh.push_back(child.Id);
                if (removing && pending.WholeTree)
                {
                    SetAttachment(child.Id, {});
                    RpsCollection::GroupMeta::Forget(child.Id);
                    Erase(child.Id);
                    continue;
                }
                if (!child.ParentId)
                    SetAttachment(child.Id, {});
                else if (auto link = pending.Branch.ResizedLinks.find(child.Id); link != pending.Branch.ResizedLinks.end())
                    SetAttachment(child.Id, link->second);
                Publish(child);
            }
        }
        if (removing)
            Erase(id);
        else
            Publish(pending.Next);
        if (removing || pending.Operation == Action::Transfer)
            RpsCollection::GroupMeta::Forget(id);
    }

    // An UPDATE that matched zero rows still commits successfully. Conversely,
    // a connection failure may have lost just the reply. Read our write token
    // on the primary before publishing anything, including a removal.
    void Verify(uint64 id, bool checkPrevious = false)
    {
        Write& write = Writes.at(id);
        write.RetryAt = Clock::time_point::max();
        if (write.Operation == Action::Dye && !write.DyeSettled)
        {
            // An autocommit SELECT may still see the previous version while
            // the writer finishes COMMIT. Wait off WORLD on the edited row.
            auto fence = CharacterDatabase.BeginTransaction();
            fence->RequireSession();
            fence->PAppend("DO (SELECT nonce FROM rps_world_decor WHERE id={} FOR UPDATE)", id);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(fence)).AfterComplete([id](bool settled)
            {
                if (!settled)
                {
                    Writes.at(id).RetryAt = Clock::now() + std::chrono::seconds(2);
                    return;
                }
                Writes.at(id).DyeSettled = true;
                Verify(id);
            });
            return;
        }
        std::string sql = Trinity::StringFormat(
            "SELECT d.nonce,d.revision,d.ownerGuid,d.removed FROM (SELECT 1) s "
            "LEFT JOIN rps_world_decor d ON d.id={}", id);
        if (!write.Branch.Followers.empty())
        {
            bool const verifyRevisions = write.WholeTree || write.Detaching;
            std::string ids, versions, previous;
            for (Record const& child : write.Branch.Followers)
            {
                if (!ids.empty())
                    ids += ',';
                ids += std::to_string(child.Id);
                if (verifyRevisions)
                {
                    if (!versions.empty())
                        versions += ',';
                    versions += Trinity::StringFormat("({},{})", child.Id, child.Revision);
                    if (checkPrevious && write.Operation != Action::Create)
                    {
                        if (!previous.empty())
                            previous += ',';
                        previous += Trinity::StringFormat("({},{})", child.Id, child.Revision - 1);
                    }
                }
            }
            if (verifyRevisions)
            {
                uint32 const removed = write.WholeTree && write.Operation == Action::Remove ? 1u : 0u;
                sql = Trinity::StringFormat("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f "
                    "WHERE (f.id,f.revision) IN ({}) AND f.ownerGuid={} AND f.removed={} AND f.nonce={}) "
                    "AS verifiedFollowers FROM ({}) v", versions, write.Next.Owner, removed, write.Nonce, sql);
                if (checkPrevious)
                {
                    std::string condition = write.Operation == Action::Create ? Trinity::StringFormat("f.id IN ({})", ids)
                        : Trinity::StringFormat("(f.id,f.revision) IN ({}) AND f.ownerGuid={} AND f.removed=0", previous, write.Next.Owner);
                    sql = Trinity::StringFormat("SELECT v.*, (SELECT COUNT(*) FROM rps_world_decor f WHERE {}) "
                        "AS priorFollowers FROM ({}) v", condition, sql);
                }
            }
            else
                sql = Trinity::StringFormat("SELECT r.*, (SELECT COUNT(*) FROM rps_world_decor f "
                    "WHERE f.id IN ({}) AND f.removed=0 AND f.nonce={}) AS verifiedFollowers FROM ({}) r",
                    ids, write.Nonce, sql);
        }
        if (checkPrevious)
            sql = Pilot::CheckPreviousCopies(write.Copies, sql);
        Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([id, checkPrevious](QueryResult result)
        {
            Write& pending = Writes.at(id);
            if (!result)
            {
                if (!pending.Attempts++)
                    TC_LOG_ERROR("housing", "RPS world decor {} awaiting write verification", id);
                pending.RetryAt = Clock::now() + std::chrono::seconds(std::min(15u, pending.Attempts));
                return;
            }
            Field* row = result->Fetch();
            Record const* old = Lookup(id);
            bool const removing = pending.Operation == Action::Remove;
            bool const missing = row[0].IsNull();
            bool const applied = !missing && row[0].GetUInt64() == pending.Nonce
                && row[1].GetUInt64() == pending.Next.Revision && row[2].GetUInt64() == pending.Next.Owner
                && (row[3].GetUInt8() != 0) == removing
                && (pending.Branch.Followers.empty() || row[4].GetUInt64() == pending.Branch.Followers.size());
            bool const unchanged = missing ? !old : (old && old->Revision == row[1].GetUInt64()
                && old->Owner == row[2].GetUInt64() && !row[3].GetUInt8());
            bool const rolledBack = pending.Operation == Action::Restore && !missing
                && row[3].GetUInt8() && row[2].GetUInt64() == pending.Next.Owner
                && row[1].GetUInt64() == pending.Next.Revision - 1;
            if (!applied && unchanged && !pending.Copies.empty())
            {
                if (!checkPrevious)
                    return Verify(id, true);
                size_t const expected = pending.Operation == Action::Create && pending.Next.Service ? 0 : pending.Copies.size();
                size_t const expectedFollowers = pending.Operation == Action::Create ? 0 : pending.Branch.Followers.size();
                bool const priorFollowers = !pending.Branch.Followers.empty() && (pending.WholeTree || pending.Detaching);
                size_t const copyColumn = priorFollowers ? 6 : (pending.Branch.Followers.empty() ? 4 : 5);
                if ((priorFollowers && row[5].GetUInt64() != expectedFollowers)
                    || row[copyColumn].GetUInt64() != expected)
                {
                    ReadOnly = true;
                    TC_LOG_ERROR("housing", "RPS collection: external change during world write {}, disabling edits until reconciliation", id);
                }
            }

            Record reply = (removing || !applied) && old ? *old : pending.Next;
            std::vector<uint64> refresh;
            uint64 const editorEpoch = pending.EditorEpoch;
            uint64 const previousOwner = old ? old->Owner : reply.Owner;
            bool const groupedMove = pending.Operation == Action::Move
                && (reply.ParentId || (old && old->ParentId) || !pending.Branch.Followers.empty());
            if (applied)
                PublishVerified(pending, refresh);
            else if (!unchanged && !rolledBack)
            {
                // A stale local owner must not retain control after an external
                // conflict. The authoritative row will load on the next startup.
                Erase(id);
                if (!pending.Branch.Locks.empty() || !pending.Copies.empty())
                    ReadOnly = true;
                refresh.push_back(id);
                TC_LOG_ERROR("housing", "RPS world decor {} external revision conflict, evicted stale record", id);
            }
            Pilot::Finish(pending.Copies, applied);
            if (!RpsCollection::Enabled() && ((applied && removing) || rolledBack))
                RememberReturn(id, { pending.Next.Owner, pending.Next.Entry, row[1].GetUInt64(), pending.Next.Dyes });
            Callback done = std::move(pending.Done);
            for (uint64 locked : pending.Branch.Locks)
                Locked.erase(locked);
            Writes.erase(id);
            // Placement must be acknowledged before CREATE, but REMOVE is
            // acknowledged after despawn. Always publish the complete cache first.
            // An UNLOCK queued behind MOVE can restore the private children
            // in done(). Ensure those CREATEs will use the committed anchors.
            bool const refreshFirst = removing || (groupedMove && Render::HasPreview(previousOwner));
            if (refreshFirst && !refresh.empty())
                Render::RefreshBatch(refresh);
            if (done)
                done(applied, reply);
            if (!refreshFirst && !refresh.empty())
                Render::RefreshBatch(refresh);
            if (!refresh.empty())
                Render::RefreshPreview(previousOwner);
            if (applied && editorEpoch && Grouping && groupedMove)
                Render::ConfirmMove(editorEpoch, refresh);
            if (editorEpoch && Grouping)
                Render::ResumeAfterMove(previousOwner, editorEpoch);
        }));
    }

    void AppendWrite(CharacterDatabaseTransaction const& tx, Record const& next, Action action, uint64 nonce)
    {
        if (action == Action::Create)
            tx->PAppend("INSERT INTO rps_world_decor (id,creatorGuid,ownerGuid,mapId,phaseId,layerMask,decorEntry,"
                "posX,posY,posZ,rotX,rotY,rotZ,rotW,scale,revision,nonce) VALUES ({},{},{},{},{},{},{},{},{},{},{},{},{},{},{},1,{})",
                next.Id, next.Owner, next.Owner, next.Map, next.Phase, next.Layers, next.Entry, next.X, next.Y, next.Z,
                next.RotX, next.RotY, next.RotZ, next.RotW, next.Scale, nonce);
        else if (action == Action::Restore)
            tx->PAppend("UPDATE rps_world_decor SET removed=0,mapId={},phaseId={},layerMask={},"
                "posX={},posY={},posZ={},rotX={},rotY={},rotZ={},rotW={},scale={},revision=revision+1,nonce={} "
                "WHERE id={} AND ownerGuid={} AND decorEntry={} AND removed=1 AND revision={}",
                next.Map, next.Phase, next.Layers, next.X, next.Y, next.Z, next.RotX, next.RotY, next.RotZ,
                next.RotW, next.Scale, nonce, next.Id, next.Owner, next.Entry, next.Revision);
        else
        {
            Record const& old = Objects.at(next.Id);
            // Only transfer may write ownerGuid. No edits move a placement
            // between maps, phases or layers, or turn it into another entry.
            std::string change, condition;
            if (action == Action::Move)
                change = Trinity::StringFormat("posX={},posY={},posZ={},rotX={},rotY={},rotZ={},rotW={},scale={}",
                    next.X, next.Y, next.Z, next.RotX, next.RotY, next.RotZ, next.RotW, next.Scale);
            else if (action == Action::Transfer)
            {
                change = Trinity::StringFormat("ownerGuid={}", next.Owner);
                condition = Trinity::StringFormat(" AND EXISTS (SELECT 1 FROM characters WHERE guid={} AND account={} AND deleteDate IS NULL)",
                    next.Owner, next.GameAccountId);
            }
            else
                change = "removed=1";
            tx->PAppend("UPDATE rps_world_decor SET {},revision=revision+1,nonce={} "
                "WHERE id={} AND ownerGuid={} AND revision={} AND removed=0{}", change, nonce, old.Id, old.Owner, old.Revision, condition);
        }
    }

    void AppendColors(CharacterDatabaseTransaction const& tx, Record const& row, Action action)
    {
        uint64 const id = row.Id;
        auto const& colors = row.Dyes;
        if (action == Action::Dye)
            tx->PAppend("INSERT INTO rps_world_decor_dye(id,dye0,dye1,dye2) VALUES ({},{},{},{}) "
                "ON DUPLICATE KEY UPDATE dye0=VALUES(dye0),dye1=VALUES(dye1),dye2=VALUES(dye2)",
                id, colors[0], colors[1], colors[2]);
        else if (action == Action::Create && colors != Dyes::Slots{})
            tx->PAppend("INSERT INTO rps_world_decor_dye(id,dye0,dye1,dye2) VALUES ({},{},{},{})",
                id, colors[0], colors[1], colors[2]);
        else if (action == Action::Remove)
            // A removed world ID must never become a second dyed legacy return.
            tx->PAppend("DELETE FROM rps_world_decor_dye WHERE id={}", id);
    }

    bool QueuePlan(Record next, Action action, Callback done, uint64 editorEpoch, Payment append,
        Graph::Plan plan, Pilot::BatchKind kind, bool guardUnlinked = false)
    {
        bool const detaching = kind == Pilot::BatchKind::Detach;
        bool const wholeTree = kind == Pilot::BatchKind::DecorGroup || kind == Pilot::BatchKind::SpawnGroup;
        Action const followerAction = wholeTree ? action : Action::Move;
        uint64 const nonce = (uint64(rand32()) << 32) | rand32();
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        uint64 const support = detaching ? Objects.at(next.Id).ParentId : next.ParentId;
        if (support)
        {
            // Pin the original support on detach, or the destination support
            // whose pose was used to compute a new local transform.
            Record const& parent = Objects.at(support);
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM rps_world_decor WHERE id={} AND ownerGuid={} AND revision={} "
                "AND removed=0 AND mapId={} AND phaseId={} AND layerMask={} FOR UPDATE)",
                parent.Id, parent.Owner, parent.Revision, parent.Map, parent.Phase, parent.Layers);
        }
        if (wholeTree)
        {
            // Each previous edge is checked by Links::Append below. Also
            // lock out an added sibling or a new parent above the group.
            std::string ids = std::to_string(next.Id);
            for (auto const& child : plan.Followers)
                ids += ',' + std::to_string(child.Id);
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_world_decor_link WHERE childId={} FOR UPDATE) "
                "OR (SELECT COUNT(*) FROM rps_world_decor_link WHERE parentId IN ({}) FOR UPDATE)<>{}",
                next.Id, ids, action == Action::Create ? 0 : plan.Followers.size());
        }
        AppendWrite(tx, next, action, nonce);
        if (RpsCollection::Enabled() && plan.Locks.empty())
            Links::Guard(tx);
        if (!plan.Locks.empty())
        {
            Links::Guard(tx);
            auto old = Lookup(next.Id);
            Links::Append(tx, next.Id, old ? old->ParentId : 0, plan.Attachment);
            for (auto& child : plan.Followers)
            {
                AppendWrite(tx, child, followerAction, nonce);
                Links::Guard(tx);
                if (action == Action::Remove || action == Action::Transfer)
                    Links::Append(tx, child.Id, Objects.at(child.Id).ParentId, {});
                else if (auto link = plan.ResizedLinks.find(child.Id); link != plan.ResizedLinks.end())
                    Links::Append(tx, child.Id, followerAction == Action::Create ? 0 : Objects.at(child.Id).ParentId, link->second);
                if (followerAction == Action::Remove)
                    RpsCollection::GroupMeta::Remove(tx, child.Id);
            }
        }
        if (detaching || guardUnlinked)
        {
            // Each expected edge was deleted by child and old parent with a
            // row-count guard. Reject any other parent or newly attached child.
            // An interior removal leaves the direct children's subtrees intact.
            std::string const target = std::to_string(next.Id);
            std::string ids = target;
            for (auto const& child : plan.Followers)
                ids += ',' + std::to_string(child.Id);
            std::string const& parents = Objects.at(next.Id).ParentId ? target : ids;
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE EXISTS (SELECT 1 FROM rps_world_decor_link WHERE childId IN ({}) FOR UPDATE) "
                "OR EXISTS (SELECT 1 FROM rps_world_decor_link WHERE parentId IN ({}) FOR UPDATE)",
                ids, parents);
        }
        if (action == Action::Remove || action == Action::Transfer)
            RpsCollection::GroupMeta::Remove(tx, next.Id);
        Pilot::Batch copies;
        if (RpsCollection::Enabled())
        {
            if (action == Action::Transfer || action == Action::Restore
                || !Pilot::Stage(tx, next, action == Action::Remove, nonce, copies, kind))
                return false;
            for (auto const& child : plan.Followers)
            {
                if (!Pilot::Stage(tx, child, followerAction == Action::Remove, nonce, copies, kind))
                {
                    Pilot::Finish(copies, false);
                    return false;
                }
                AppendColors(tx, child, followerAction);
            }
            AppendColors(tx, next, action);
        }
        if (append)
            append(tx);
        for (auto& child : plan.Followers)
            ++child.Revision;
        Locked.insert(plan.Locks.begin(), plan.Locks.end());
        ++next.Revision;
        Writes.emplace(next.Id, Write{ next, nonce, action, std::move(done), std::move(plan), editorEpoch, std::move(copies),
            wholeTree, detaching });
        Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([id = next.Id](bool) { Verify(id); });
        return true;
    }

    bool Queue(Record next, Action action, Callback done, uint64 editorEpoch = 0, Payment appendSpawn = {})
    {
        Record const* before = Lookup(next.Id);
        if ((next.SpawnGuid || (before && before->SpawnGuid)) && !appendSpawn)
            return false;
        bool const split = action == Action::Remove || action == Action::Transfer;
        if (split)
            next.ParentId = 0;
        Graph::Plan plan;
        if (action == Action::Remove && RpsCollection::Enabled() && before && (before->ParentId || Kids.contains(next.Id)))
        {
            if (!RpsCollection::IsWorldThread())
                return false;
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(before->Owner));
            if (!player)
                return false;
            // Build from the committed graph here, independently of any UI or
            // command preflight. Remove already cleared the destination GO fields.
            auto allowed = [&](Record const& row)
            {
                Position const pos(row.X, row.Y, row.Z);
                return !row.Unmanaged && !row.SpawnGuid && !row.GameObjectEntry && !row.GameObjectPairVersion
                    && Graph::SameScope(*before, row) && row.Service == before->Service
                    && row.GameAccountId == before->GameAccountId && row.BnetAccountId == before->BnetAccountId
                    && CanUsePlacement(*player, row) && CanEdit(*player, pos)
                    && ViewForPlacement(row.Owner, row.Map, row.Phase, row.Layers, pos).Serial;
            };
            if (!PrepareDetach(*before, next, plan, allowed))
                return false;
            return QueuePlan(next, action, std::move(done), editorEpoch, std::move(appendSpawn), std::move(plan),
                Pilot::BatchKind::Detach);
        }
        if (!PrepareBranch(next, split, plan))
            return false;
        return QueuePlan(next, action, std::move(done), editorEpoch, std::move(appendSpawn), std::move(plan),
            Pilot::BatchKind::Branch, action == Action::Remove && AutoDetachEnabled());
    }

    Record const* Editable(uint64 owner, uint64 id, uint64 revision)
    {
        Record const* row = Lookup(id);
        return row && !row->SpawnGuid && !Pending(id) && row->Owner == owner && row->Revision == revision ? row : nullptr;
    }
}

bool Load()
{
    if (Loaded)
        return true;
    int32 const legacy = sConfigMgr->GetIntDefault("Roleplay.WorldDecor.MaxPerCharacter", 500, true);
    MaxPerAccountPerMap = uint32(std::max(0, sConfigMgr->GetIntDefault("Roleplay.WorldDecor.MaxPerAccountPerMap", legacy, true)));
    // This core treats a missing table or column as fatal. Probe metadata first
    // so enabling the module before its migration cannot take down the realm.
    QueryResult schema = CharacterDatabase.Query(
        "SELECT COUNT(*) AS foundColumns FROM information_schema.columns c "
        "JOIN information_schema.tables t ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
        "WHERE c.table_schema=DATABASE() AND c.table_name='rps_world_decor' AND t.engine='InnoDB' "
        "AND c.column_name IN ('id','creatorGuid','ownerGuid','mapId','phaseId','layerMask','decorEntry','posX','posY',"
        "'posZ','rotX','rotY','rotZ','rotW','scale','revision','nonce','removed')");
    if (!schema || schema->Fetch()[0].GetUInt64() != 18)
    {
        TC_LOG_ERROR("housing", "RPS world decor disabled: apply characters/2026_12_27_00_rps_housing.sql");
        return false;
    }
    // A missing optional migration must not turn off placement or grouping.
    // Read existing colors even if spending has been disabled by configuration.
    QueryResult dyeSchema = CharacterDatabase.Query(
        "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
        "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
        "WHERE c.table_schema=DATABASE() AND c.table_name='rps_world_decor_dye' AND t.engine='InnoDB' "
        "AND c.is_nullable='NO' AND c.column_type LIKE '%unsigned' AND "
        "((c.column_name='id' AND c.data_type='bigint' AND c.column_key='PRI') OR "
        "(c.column_name IN ('dye0','dye1','dye2') AND c.data_type='int'))");
    bool const readDyes = dyeSchema && dyeSchema->Fetch()[0].GetUInt64() == 4;
    bool const requestDyes = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Dyes.Enable", true, true);

    // Include a sentinel for an empty table and count deleted IDs in the high
    // water mark. A missing table/failed query must not start an empty store.
    // MariaDB's text protocol can round FLOAT to six significant digits.
    // Widen before serialization so the original floats round-trip when
    // validating world poses against the DOUBLE attachment offsets.
    std::string const loadQuery = Trinity::StringFormat(
        "SELECT h.lastId,d.id,d.ownerGuid,d.mapId,d.phaseId,d.layerMask,d.decorEntry,"
        "CAST(d.posX AS DOUBLE) AS posX,CAST(d.posY AS DOUBLE) AS posY,CAST(d.posZ AS DOUBLE) AS posZ,"
        "CAST(d.rotX AS DOUBLE) AS rotX,CAST(d.rotY AS DOUBLE) AS rotY,CAST(d.rotZ AS DOUBLE) AS rotZ,"
        "CAST(d.rotW AS DOUBLE) AS rotW,CAST(d.scale AS DOUBLE) AS scale,d.revision,d.nonce,d.creatorGuid,"
        "c.account AS ownerGameAccount,c.deleteInfos_Account AS deletedGameAccount{} "
        "FROM (SELECT CAST(COALESCE(MAX(id),0) AS UNSIGNED) AS lastId FROM rps_world_decor) h "
        "LEFT JOIN rps_world_decor d ON d.removed=0 LEFT JOIN characters c ON c.guid=d.ownerGuid{}",
        readDyes ? ",p.dye0,p.dye1,p.dye2" : "", readDyes ? " LEFT JOIN rps_world_decor_dye p ON p.id=d.id" : "");
    QueryResult result = CharacterDatabase.Query(loadQuery.c_str());
    if (!result || result->Fetch()[0].GetUInt64() >= EndId)
    {
        TC_LOG_ERROR("housing", "RPS world decor unavailable: check rps_world_decor schema and ID range");
        return false;
    }
    NextId = result->Fetch()[0].GetUInt64() + 1;
    std::vector<Record> rows;
    std::set<uint64> omittedModels;
    std::map<uint32, uint32> accounts;
    do
    {
        Field* f = result->Fetch();
        if (f[1].IsNull())
            continue;
        Record row{ f[1].GetUInt64(), f[2].GetUInt64(), f[3].GetUInt32(), f[4].GetUInt64(), f[5].GetUInt32(),
            f[6].GetUInt32(), float(f[7].GetDouble()), float(f[8].GetDouble()), float(f[9].GetDouble()),
            float(f[10].GetDouble()), float(f[11].GetDouble()), float(f[12].GetDouble()), float(f[13].GetDouble()),
            float(f[14].GetDouble()), f[15].GetUInt64() };
        if (readDyes && !f[20].IsNull())
            row.Dyes = { f[20].GetUInt32(), f[21].GetUInt32(), f[22].GetUInt32() };
        if (!RpsCollection::Enabled() && Models::IsReserved(row.Entry))
        {
            omittedModels.insert(row.Id);
            continue;
        }
        if (!row.Id || !row.Revision || !f[17].GetUInt64() || !Valid(row, true))
        {
            TC_LOG_ERROR("housing", "RPS world decor {} skipped: invalid identity, transform or template", row.Id);
            continue;
        }
        if (!f[18].IsNull())
            row.GameAccountId = f[18].GetUInt32();
        if (!row.GameAccountId && !f[19].IsNull())
            row.GameAccountId = f[19].GetUInt32();
        if (row.GameAccountId)
            accounts.try_emplace(row.GameAccountId, 0);
        rows.push_back(row);
    } while (result->NextRow());
    if (!LoadAccounts(accounts))
    {
        TC_LOG_ERROR("housing", "RPS world decor unavailable: failed to load owner accounts");
        return false;
    }
    for (Record& row : rows)
    {
        // Keep orphaned placements visible so a GM can still transfer them.
        if (row.GameAccountId)
            row.BnetAccountId = accounts.at(row.GameAccountId);
    }
    bool const collectionFailed = RpsCollection::Enabled() && (!readDyes || !Pilot::Load(rows));
    if (collectionFailed)
    {
        TC_LOG_ERROR("housing", "RPS collection: world editor read-only, check collection schema and placement reconciliation");
        ReadOnly = true;
    }
    if (!RpsCollection::Spawn::LoadBindings(rows))
    {
        TC_LOG_ERROR("housing", "RPS world decor disabled: failed to reconcile persistent gameobject bindings");
        return false;
    }
    for (Record const& row : rows)
        if (!Models::IsReserved(row.Entry) || row.Service)
            Publish(row);
    KeepDyedReturns = !RpsCollection::Enabled() && readDyes && sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Dyes.KeepStored", true, true);
    if (KeepDyedReturns && !LoadDyedReturns())
    {
        TC_LOG_ERROR("housing", "RPS world decor unavailable: could not read returned dyed instances");
        return false;
    }
    LoadAttachments(omittedModels);
    if (collectionFailed || (RpsCollection::Enabled() && !HasGuard))
        ReadOnly = true;
    AllowDyes = readDyes && requestDyes && HasGuard;
    if (AllowDyes && !Dyes::Recovery::Ready())
        TC_LOG_WARN("housing", "Paid dyes unavailable: check characters/2026_12_27_00_rps_housing.sql");
    if (requestDyes && !AllowDyes)
        TC_LOG_WARN("housing", "RPS world dye writes unavailable: check characters/2026_12_27_00_rps_housing.sql (world_decor_dyes)");
    if (ReadOnly)
        TC_LOG_ERROR("housing", "RPS world decor read-only: check grouping schema, attachment poses and cycles");
    Loaded = true;
    TC_LOG_INFO("housing", "RPS world decor: {} active placements, {} attachments, grouping={}", Objects.size(), Edges.size(), Grouping);
    return true;
}

void Update()
{
    Commits.ProcessReadyCallbacks();
    Checks.ProcessReadyCallbacks();
    auto const now = Clock::now();
    for (auto const& [id, write] : Writes)
        if (now >= write.RetryAt)
            Verify(id);
}

bool Ready() { return Loaded; }
bool Writable() { return Loaded && !ReadOnly; }
bool Pending(uint64 id) { return Writes.contains(id) || ResolvingTransfers.contains(id) || Locked.contains(id); }

bool CanSelectMovingChild(uint64 owner, uint64 id, uint64 editorEpoch)
{
    // A pending branch also locks its ancestors. Only actual followers of our
    // own MOVE can be selected early, never mutated until verification.
    if (!editorEpoch || !Locked.contains(id) || Writes.contains(id) || ResolvingTransfers.contains(id))
        return false;
    for (auto const& [root, write] : Writes)
        if (write.Operation == Action::Move && write.Next.Owner == owner && write.EditorEpoch == editorEpoch
            && std::ranges::any_of(write.Branch.Followers, [id](Record const& row) { return row.Id == id; }))
            return true;
    return false;
}

bool DyesEnabled() { return AllowDyes && Writable(); }

Dyes::Slots ReturnedDyes(uint64 owner, uint64 id)
{
    auto it = Reservations.find(id);
    return it != Reservations.end() && it->second.Owner == owner ? it->second.Colors : Dyes::Slots{};
}

bool Dye(uint64 owner, uint64 id, uint64 revision, Dyes::Slots const& colors, DyePayment charge, Callback done)
{
    Record const* old = Editable(owner, id, revision);
    if (!DyesEnabled() || !old || old->GameObjectEntry || Models::IsReserved(old->Entry)
        || (old->Service && !RpsCollection::Enabled())
        || revision == std::numeric_limits<uint64>::max() || old->Dyes == colors)
        return false;

    Record next = *old;
    next.Dyes = colors;
    uint64 const nonce = (uint64(rand32()) << 32) | rand32();
    if (!nonce || !charge)
        return false;
    auto tx = CharacterDatabase.BeginTransaction();
    tx->RequireSession();
    tx->PAppend("UPDATE rps_world_decor SET revision=revision+1,nonce={} "
        "WHERE id={} AND ownerGuid={} AND revision={} AND removed=0", nonce, id, owner, revision);
    Links::Guard(tx);
    AppendColors(tx, next, Action::Dye);
    // Keep parent links and the transforms of the entire branch untouched.
    Pilot::Batch copies;
    if (RpsCollection::Enabled() && !Pilot::Stage(tx, next, false, nonce, copies, Pilot::BatchKind::Dye))
        return false;
    ++next.Revision;
    Writes.emplace(id, Write{ next, nonce, Action::Dye, std::move(done), {}, 0, std::move(copies) });
    charge(tx, nonce);
    Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([id](bool acknowledged)
    {
        Writes.at(id).DyeSettled = acknowledged;
        Verify(id);
    });
    return true;
}
bool GroupingEnabled() { return Grouping && !ReadOnly; }
bool AutoDetachEnabled() { return GroupingEnabled() && RpsCollection::Enabled() && AutoDetach; }
bool DissolveRootEnabled() { return AutoDetachEnabled() && DissolveRoot; }

Graph::Link const* Attachment(uint64 id)
{
    if (!GroupingEnabled())
        return nullptr;
    auto it = Edges.find(id);
    return it != Edges.end() ? &it->second : nullptr;
}

std::vector<uint64> Children(uint64 id)
{
    auto it = Kids.find(id);
    if (it == Kids.end())
        return {};
    return { it->second.begin(), it->second.end() };
}

bool CheckMove(Record const& next, std::function<bool(Record const&)> const& allowed)
{
    Graph::Plan plan;
    return Editable(next.Owner, next.Id, next.Revision) && PrepareBranch(next, false, plan, allowed);
}

bool CheckRemove(uint64 id, std::function<bool(Record const&)> const& allowed)
{
    auto row = Lookup(id);
    if (!row)
        return false;
    Record next = *row;
    next.ParentId = 0;
    Graph::Plan plan;
    if (RpsCollection::Enabled() && (row->ParentId || Kids.contains(id)))
        return PrepareDetach(*row, next, plan, allowed);
    return PrepareBranch(next, true, plan, allowed);
}
uint32 Limit() { return MaxPerAccountPerMap; }

uint32 Count(uint32 bnetId, uint32 gameAccountId, uint32 mapId)
{
    auto it = Counts.find(AccountMap(bnetId, gameAccountId, mapId));
    return it == Counts.end() ? 0 : it->second;
}

uint32 ServiceCount(uint32 bnetId, uint32 mapId)
{
    auto it = Counts.find(AccountMap(bnetId, 0, mapId, true));
    return it == Counts.end() ? 0 : it->second;
}

static bool HasCapacityFor(uint32 bnetId, uint32 gameAccountId, uint32 mapId, bool service, std::size_t incoming)
{
    if (!Writable() || (!bnetId && !gameAccountId))
        return false;
    Quota const key = AccountMap(bnetId, gameAccountId, mapId, service);
    uint32 const committed = service ? ServiceCount(bnetId, mapId) : Count(bnetId, gameAccountId, mapId);
    uint64 reserved = 0;
    // Keep the old slot until Verify. Only placements and transfers from
    // another account reserve a new slot. Catalog previews consume nothing.
    for (auto const& [id, write] : Writes)
        if (write.Operation != Action::Remove && AccountMap(write.Next) == key)
            if (auto const* old = Lookup(id); !old || AccountMap(*old) != key)
                reserved += 1 + (write.Operation == Action::Create ? write.Branch.Followers.size() : 0);
    uint32 const limit = Limit();
    if (committed + reserved + incoming <= limit)
        return true;

    TC_LOG_DEBUG("housing", "RPS world decor: quota rejected bnet={} gameAccountId={} map={} service={} committed={} reserved={} incoming={} limit={}",
        bnetId, gameAccountId, mapId, service, committed, reserved, incoming, limit);
    return false;
}

bool HasCapacity(uint32 bnetId, uint32 gameAccountId, uint32 mapId, bool service)
{
    return HasCapacityFor(bnetId, gameAccountId, mapId, service, 1);
}

Record const* Lookup(uint64 id)
{
    auto it = Objects.find(id);
    return it != Objects.end() ? &it->second : nullptr;
}

std::vector<uint64> Nearby(uint32 map, float x, float y, float radius)
{
    std::vector<uint64> out;
    if (!Trinity::IsValidMapCoord(x, y) || !std::isfinite(radius) || radius < 0)
        return out;
    radius = std::min(radius, 3.0f * MAP_HALFSIZE);
    int32 const lastX = CellIndex(x + radius), firstY = CellIndex(y - radius), lastY = CellIndex(y + radius);
    for (int32 cx = CellIndex(x - radius); cx <= lastX; ++cx)
    {
        auto it = Cells.lower_bound(Cell{ map, cx, firstY });
        Cell const last{ map, cx, lastY };
        for (; it != Cells.end() && it->first <= last; ++it)
            for (uint64 id : it->second)
            {
                Record const& row = Objects.at(id);
                float const dx = x - row.X, dy = y - row.Y;
                if (dx * dx + dy * dy <= radius * radius)
                    out.push_back(id);
            }
    }
    return out;
}

uint64 Reserve(uint64 owner)
{
    if (!Writable() || !owner || NextId >= EndId)
        return 0;
    uint64 id = NextId++;
    Reservations.emplace(id, Reservation{ owner });
    return id;
}

void Release(uint64 owner, uint64 id)
{
    Pilot::Forget(owner, id);
    auto it = Reservations.find(id);
    if (it != Reservations.end() && it->second.Owner == owner && (!KeepDyedReturns || it->second.Colors == Dyes::Slots{}))
        Reservations.erase(it);
}

bool IsStored(uint64 owner, uint64 id, uint32 entry)
{
    auto it = Reservations.find(id);
    return KeepDyedReturns && it != Reservations.end() && it->second.Owner == owner
        && it->second.Entry == entry && it->second.Revision && it->second.Colors != Dyes::Slots{};
}

std::vector<StoredItem> Stored(uint64 owner)
{
    std::vector<StoredItem> items;
    if (auto shelf = DyedByOwner.find(owner); shelf != DyedByOwner.end())
    {
        items.reserve(shelf->second.size());
        for (uint64 id : shelf->second)
        {
            auto const& item = Reservations.at(id);
            items.push_back({ id, item.Entry, item.Colors });
        }
    }
    return items;
}

bool HasReturn(uint64 owner, uint64 id, uint32 entry)
{
    auto it = Reservations.find(id);
    return it != Reservations.end() && it->second.Owner == owner && it->second.Revision && it->second.Entry == entry;
}

static bool CreateReserved(Record data, Callback cb, Payment appendSpawn)
{
    data.GameObjectEntry = 0;
    data.GameObjectPairVersion = 0;
    data.Service = false;
    data.Unmanaged = false;
    if (!Loaded || data.Revision || (RpsCollection::Enabled() && !Pilot::ResolveOffer(data)) || !Valid(data)
        || !HasCapacity(data.BnetAccountId, data.GameAccountId, data.Map, data.Service))
        return false;
    bool const allocated = !data.Id;
    if (allocated)
        data.Id = Reserve(data.Owner);
    auto it = Reservations.find(data.Id);
    if (it == Reservations.end() || it->second.Owner != data.Owner || Pending(data.Id) || Lookup(data.Id))
        return false;
    data.Revision = it->second.Revision;
    if (!RpsCollection::Enabled())
        data.Dyes = it->second.Colors;
    if (data.Revision && it->second.Entry != data.Entry)
        return false;
    if (!Queue(data, data.Revision ? Action::Restore : Action::Create, std::move(cb), 0, std::move(appendSpawn)))
    {
        if (allocated)
            Reservations.erase(it);
        return false;
    }
    if (auto shelf = DyedByOwner.find(data.Owner); shelf != DyedByOwner.end())
    {
        shelf->second.erase(data.Id);
        if (shelf->second.empty())
            DyedByOwner.erase(shelf);
    }
    Pilot::Forget(data.Owner, data.Id);
    Reservations.erase(it);
    return true;
}

bool Create(Record data, Callback cb)
{
    return !data.SpawnGuid && CreateReserved(data, std::move(cb), {});
}

static bool PrepareSpawnExchange(Record& data)
{
    Record const* old = Lookup(data.Id);
    if (!old || old->ParentId != data.ParentId || old->Revision != data.Revision || old->Owner != data.Owner
        || old->Entry != data.Entry || old->Map != data.Map || old->Phase != data.Phase || old->Layers != data.Layers
        || old->Service != data.Service || old->GameAccountId != data.GameAccountId || old->BnetAccountId != data.BnetAccountId
        || bool(old->SpawnGuid) == bool(data.SpawnGuid) || bool(old->GameObjectEntry) != bool(old->SpawnGuid)
        || (old->SpawnGuid && old->GameObjectEntry != data.GameObjectEntry))
        return false;

    Record next = *old;
    if (!Pilot::PrepareConversion(next, data.SpawnGuid != 0))
        return false;
    next.SpawnGuid = data.SpawnGuid;
    if (next.SpawnGuid)
    {
        if (next.GameObjectEntry != data.GameObjectEntry)
            return false;
    }
    else
    {
        // Import the current GO transform, never the pose saved on export.
        next.X = data.X;
        next.Y = data.Y;
        next.Z = data.Z;
        next.RotX = data.RotX;
        next.RotY = data.RotY;
        next.RotZ = data.RotZ;
        next.RotW = data.RotW;
        next.Scale = data.Scale;
    }
    data = next;
    return Valid(data);
}

bool ExchangeSpawn(Record data, Payment append, Callback done)
{
    if (!append || !Writable() || !RpsCollection::Spawn::Enabled() || !data.Id || Pending(data.Id)
        || data.ParentId || !Children(data.Id).empty())
        return false;
    if (!data.Revision)
        return !data.SpawnGuid && data.Service && CreateReserved(data, std::move(done), std::move(append));
    return PrepareSpawnExchange(data) && Queue(data, Action::Move, std::move(done), 0, std::move(append));
}

static bool QueueTree(std::vector<Record>& rows, Action action, Pilot::BatchKind kind, Payment append, Callback done)
{
    if (!append || !Writable() || !GroupingEnabled() || !RpsCollection::Enabled()
        || rows.size() < 2 || rows.size() > 129 || rows.front().ParentId)
        return false;

    Record const& root = rows.front();
    bool const create = action == Action::Create;
    bool const exchange = kind == Pilot::BatchKind::SpawnGroup;
    bool const exporting = root.SpawnGuid != 0;
    if ((!exchange && exporting) || (create && (exporting || (exchange && !root.Service)
        || !HasCapacityFor(root.BnetAccountId, root.GameAccountId, root.Map, root.Service, rows.size()))))
        return false;

    // On placement or import compute new parent-local poses from the actual
    // member transforms. On export or return verify every committed edge.
    Graph::Plan plan;
    std::unordered_map<uint64, Record const*> seen;
    std::set<uint64> spawns;
    for (Record& row : rows)
    {
        if (!row.Id || Pending(row.Id) || !plan.Locks.insert(row.Id).second
            || row.Revision == std::numeric_limits<uint64>::max() || (!row.Revision) != create
            || bool(row.SpawnGuid) != exporting || (exporting && !spawns.insert(row.SpawnGuid).second)
            || row.Unmanaged || !Graph::SameScope(root, row) || row.Service != root.Service
            || row.BnetAccountId != root.BnetAccountId || row.GameAccountId != root.GameAccountId)
            return false;
        if (create)
        {
            auto reservation = Reservations.find(row.Id);
            if (reservation == Reservations.end() || reservation->second.Owner != row.Owner
                || reservation->second.Revision || Lookup(row.Id))
                return false;
            bool const service = row.Service;
            auto const colors = row.Dyes;
            if (row.GameObjectEntry || row.GameObjectPairVersion || !Pilot::ResolveOffer(row)
                || row.Service != service || row.Dyes != colors || !Valid(row))
                return false;
        }
        else if (action == Action::Remove)
        {
            Record const* old = Editable(root.Owner, row.Id, row.Revision);
            if (!old || old->GameObjectEntry || old->GameObjectPairVersion || old->Unmanaged
                || old->ParentId != row.ParentId || old->Entry != row.Entry || old->Dyes != row.Dyes
                || !Graph::SameScope(row, *old) || old->Service != row.Service
                || old->BnetAccountId != row.BnetAccountId || old->GameAccountId != row.GameAccountId)
                return false;
            row = *old;
        }
        else if (!PrepareSpawnExchange(row))
            return false;

        if (row.Id != root.Id)
        {
            auto parent = seen.find(row.ParentId);
            if (parent == seen.end())
                return false;
            Graph::Link& link = plan.ResizedLinks[row.Id];
            if (exporting || action == Action::Remove)
            {
                auto edge = Attachment(row.Id);
                if (!edge || edge->ParentId != row.ParentId || !Graph::Matches(*parent->second, row, *edge))
                    return false;
                link = *edge;
            }
            else if (!Graph::Relative(*parent->second, row, link))
                return false;
            plan.Followers.push_back(row);
        }
        seen.emplace(row.Id, &row);
    }

    // A caller may not supply only one subtree or omit a sibling. Holding
    // every ancestor also serializes attach/detach while the SQL is pending.
    for (Record const& row : rows)
        for (uint64 child : Children(row.Id))
            if (!seen.contains(child) || seen.at(child)->ParentId != row.Id)
                return false;

    if (!QueuePlan(root, action, std::move(done), 0, std::move(append), std::move(plan), kind))
        return false;
    if (create)
        for (Record const& row : rows)
            Release(row.Owner, row.Id);
    return true;
}

bool ExchangeSpawnGroup(std::vector<Record> rows, Payment append, Callback done)
{
    if (!RpsCollection::Spawn::Enabled() || rows.empty())
        return false;
    return QueueTree(rows, rows.front().Revision ? Action::Move : Action::Create, Pilot::BatchKind::SpawnGroup,
        std::move(append), std::move(done));
}

bool CreateGroup(std::vector<Record> rows, Payment append, Callback done)
{
    return QueueTree(rows, Action::Create, Pilot::BatchKind::DecorGroup, std::move(append), std::move(done));
}

bool RemoveGroup(std::vector<Record> rows, Payment append, Callback done)
{
    return QueueTree(rows, Action::Remove, Pilot::BatchKind::DecorGroup, std::move(append), std::move(done));
}

bool Move(uint64 owner, Record data, Callback cb, uint64 editorEpoch)
{
    Record const* old = Editable(owner, data.Id, data.Revision);
    if (!old || data.Owner != owner || data.Entry != old->Entry || data.Map != old->Map
        || data.GameObjectEntry != old->GameObjectEntry || data.GameObjectPairVersion != old->GameObjectPairVersion
        || data.Phase != old->Phase || data.Layers != old->Layers)
        return false;
    data.GameAccountId = old->GameAccountId;
    data.Service = old->Service;
    data.Unmanaged = old->Unmanaged;
    data.Dyes = old->Dyes;
    data.BnetAccountId = old->BnetAccountId;
    return Valid(data) && Queue(data, Action::Move, std::move(cb), editorEpoch);
}

bool Convert(uint64 owner, uint64 id, uint64 revision, bool toGo, Callback cb)
{
    // Backward compatibility for restoring pre-bridge projections only.
    if (toGo || !RpsCollection::Enabled() || !Writable())
        return false;
    Record const* old = Editable(owner, id, revision);
    if (!old || old->ParentId || !Children(id).empty())
        return false;
    Record next = *old;
    return Pilot::PrepareConversion(next, toGo) && Valid(next) && Queue(next, Action::Move, std::move(cb));
}

bool Remove(uint64 owner, uint64 id, uint64 revision, Callback cb)
{
    Record const* row = Editable(owner, id, revision);
    if (!row || (row->Service && row->GameObjectEntry))
        return false;
    Record next = *row;
    next.GameObjectEntry = 0;
    next.GameObjectPairVersion = 0;
    return Queue(next, Action::Remove, std::move(cb));
}

bool Transfer(uint64 currentOwner, uint64 newOwner, uint64 id, uint64 revision, Callback cb)
{
    if (RpsCollection::Enabled())
        return false;
    Record const* row = Editable(currentOwner, id, revision);
    if (!Writable() || !row || !newOwner || newOwner == currentOwner || newOwner > ObjectGuid::GetMaxCounter(HighGuid::Player))
        return false;
    auto const* target = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(newOwner));
    if (!target || target->IsDeleted || !target->AccountId)
        return false;

    // Serialize by decor id while resolving the recipient, including offline
    // characters. Recheck capacity on WORLD just before reserving the slot.
    uint32 const account = target->AccountId;
    ResolvingTransfers.insert(id);
    Checks.AddCallback(Battlenet::AccountMgr::GetIdByGameAccountAsync(account).WithPreparedCallback(
        [source = *row, newOwner, account, cb = std::move(cb)](PreparedQueryResult result)
    {
        ResolvingTransfers.erase(source.Id);
        if (result && Editable(source.Owner, source.Id, source.Revision))
        {
            Record next = source;
            next.Owner = newOwner;
            next.GameAccountId = account;
            next.BnetAccountId = (*result)[0].IsNull() ? 0 : (*result)[0].GetUInt32();
            if ((AccountMap(next) == AccountMap(source) || HasCapacity(next.BnetAccountId, account, next.Map))
                && Queue(next, Action::Transfer, cb))
                return;
        }
        if (cb)
            cb(false, source);
    }));
    return true;
}
}
