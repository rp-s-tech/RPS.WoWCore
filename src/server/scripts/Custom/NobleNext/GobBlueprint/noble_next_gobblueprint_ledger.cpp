#include "noble_next_gobblueprint_ledger.h"
#include "../GobGroup/noble_next_gobgroup_transform.h"

#include "AsyncCallbackProcessor.h"
#include "Log.h"
#include "Random.h"
#include "RoleplayLayer.h"
#include "StringFormat.h"
#include <charconv>
#include <map>
#include <set>
#include <utility>

namespace RoleplayCore::NobleNext::GobBlueprintLedger
{
namespace
{
    enum class State { Start, Checking, Ready, Unavailable };
    State Startup = State::Start;
    std::map<uint32, std::string> Unresolved;
    QueryCallbackProcessor Checks;
    AsyncCallbackProcessor<TransactionCallback> Commits;

    void Unavailable()
    {
        Startup = State::Unavailable;
        TC_LOG_ERROR("scripts", "GobBlueprint spawn disabled: verify world/2026_12_27_00_rps_housing.sql and World DB connectivity");
    }

    // Never pass database text directly into an IN list. Each reserved GUID
    // must be present once, with the physical root first.
    void CheckPending(Field* row)
    {
        uint32 const account = row[0].GetUInt32(), bnet = row[6].GetUInt32(), map = row[7].GetUInt32();
        uint64 const root = row[1].GetUInt64(), ticket = row[2].GetUInt64(), owner = row[5].GetUInt64();
        uint64 const phase = row[8].GetUInt64();
        uint32 const layers = row[9].GetUInt32();
        std::string const ids = row[4].GetString();
        std::set<uint64> seen;
        char const* p = ids.data();
        char const* end = p + ids.size();
        for (;;)
        {
            uint64 value = 0;
            auto [next, ec] = std::from_chars(p, end, value);
            if (ec != std::errc{} || !value || (seen.empty() && value != root)
                || !seen.insert(value).second || seen.size() > GOBGROUP_MAX_MEMBERS)
                return;
            if (next == end)
                break;
            if (*next != ',')
                return;
            p = next + 1;
        }
        uint64 const count = seen.size();
        auto world = Trinity::StringFormat(
            "SELECT COUNT(DISTINCT g.guid), (SELECT COUNT(*) FROM gameobject_group WHERE root_guid={}) "
            "FROM gameobject g JOIN gameobject_extra_data e ON e.guid=g.guid "
            "JOIN gameobject_group_root r ON r.root_guid={} AND r.created_by={} "
            "LEFT JOIN gameobject_group m ON m.member_guid=g.guid AND m.root_guid=r.root_guid "
            "WHERE g.guid IN ({}) AND g.map={} AND (g.guid=r.root_guid OR m.member_guid IS NOT NULL)",
            root, root, account, ids, map);
        auto rp = Trinity::StringFormat(
            "SELECT COUNT(DISTINCT e.guid) FROM gameobject_extra e "
            "LEFT JOIN rp_phase_spawn p ON p.spawn_type='gameobject' AND p.spawn_id=e.guid "
            "LEFT JOIN rp_phase_layer l ON l.subject_type={} AND l.subject_id=e.guid AND l.phase_id={} "
            "WHERE e.guid IN ({}) AND e.id_creator_player={} AND e.id_creator_bnet={} "
            "AND COALESCE(p.phase_id,0)={} AND COALESCE(p.map_id,{})={} AND COALESCE(l.layer_mask,1)={}",
            uint32(RoleplayLayer::Kind::GameObject), phase, ids, owner, bnet, phase, map, map, layers);
        Checks.AddCallback(WorldDatabase.AsyncQuery(world.c_str()).WithCallback(
            [rp = std::move(rp), account, ticket, count](QueryResult result)
        {
            if (!result || result->Fetch()[0].GetUInt64() != count || result->Fetch()[1].GetUInt64() != count - 1)
            {
                TC_LOG_ERROR("scripts", "GobBlueprint Reconcile ticket={} world set unconfirmed", ticket);
                return;
            }
            // Layer storage is optional on installations predating the phase migration.
            Checks.AddCallback(RoleplayDatabase.AsyncQuery(
                "SELECT COUNT(*) FROM information_schema.columns WHERE table_schema=DATABASE() AND "
                "((table_name='gameobject_extra' AND column_name IN ('guid','id_creator_player','id_creator_bnet')) "
                "OR (table_name='rp_phase_spawn' AND column_name IN ('spawn_type','spawn_id','phase_id','map_id')) "
                "OR (table_name='rp_phase_layer' AND column_name IN ('subject_type','subject_id','phase_id','layer_mask')))")
                .WithCallback([rp, account, ticket, count](QueryResult schema)
            {
                if (!schema || schema->Fetch()[0].GetUInt64() != 11)
                {
                    TC_LOG_ERROR("scripts", "GobBlueprint Reconcile ticket={} roleplay schema unavailable", ticket);
                    return;
                }
                Checks.AddCallback(RoleplayDatabase.AsyncQuery(rp.c_str()).WithCallback([account, ticket, count](QueryResult authors)
                {
                    bool const match = authors && authors->Fetch()[0].GetUInt64() == count;
                    TC_LOG_WARN("scripts", "GobBlueprint Reconcile account={} ticket={} world=true roleplay={} count={} manual review required",
                        account, ticket, match, count);
                    if (match)
                        Unresolved[account] = Trinity::StringFormat("Операция {} найдена в обеих базах. Требуется подтверждение ГМ.", ticket);
                }));
            }));
        }));
    }

    void Load(QueryResult rows)
    {
        if (!rows)
            return Unavailable();
        do
        {
            Field* row = rows->Fetch();
            if (row[0].IsNull())
                continue; // Sentinel: a successful read of an empty ledger.
            uint32 const account = row[0].GetUInt32();
            uint64 const root = row[1].GetUInt64(), ticket = row[2].GetUInt64();
            Unresolved[account] = Trinity::StringFormat(
                "Требуется сверка группы {} (операция {}). Повторная установка заблокирована.", root, ticket);
            TC_LOG_ERROR("scripts", "GobBlueprint Reconcile account={} root={} ticket={} template={} spawns={}",
                account, root, ticket, row[3].GetString(), row[4].GetString());
            CheckPending(row);
        } while (rows->NextRow());
        Startup = State::Ready;
    }
}

void Poll()
{
    if (Startup == State::Start)
    {
        Startup = State::Checking;
        // A missing table/column in a regular query is fatal in this core.
        Checks.AddCallback(WorldDatabase.AsyncQuery(
            "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
            "ON t.table_schema=c.table_schema AND t.table_name=c.table_name "
            "WHERE c.table_schema=DATABASE() AND c.table_name='gameobject_blueprint_spawn' AND t.engine='InnoDB' "
            "AND c.column_name IN ('ticket','root_guid','account_id','open_account','owner_guid','bnet_id',"
            "'map_id','phase_id','layer_mask','blueprint_key','blueprint_revision','spawn_ids','state','closed_at') "
            "AND (SELECT COUNT(*) FROM information_schema.columns d JOIN information_schema.tables a "
            "ON a.table_schema=d.table_schema AND a.table_name=d.table_name "
            "WHERE d.table_schema=DATABASE() AND a.engine='InnoDB' AND ("
            "(d.table_name='gameobject' AND d.column_name IN ('guid','map')) OR "
            "(d.table_name='gameobject_extra_data' AND d.column_name='guid') OR "
            "(d.table_name='gameobject_group' AND d.column_name IN ('root_guid','member_guid')) OR "
            "(d.table_name='gameobject_group_root' AND d.column_name IN ('root_guid','created_by'))))=7 "
            "AND EXISTS (SELECT 1 FROM information_schema.statistics s WHERE s.table_schema=DATABASE() "
            "AND s.table_name='gameobject_blueprint_spawn' AND s.index_name='PRIMARY' GROUP BY s.index_name "
            "HAVING COUNT(*)=1 AND MAX(s.column_name)='ticket') "
            "AND EXISTS (SELECT 1 FROM information_schema.statistics s WHERE s.table_schema=DATABASE() "
            "AND s.table_name='gameobject_blueprint_spawn' AND s.non_unique=0 GROUP BY s.index_name "
            "HAVING COUNT(*)=1 AND MAX(s.column_name)='open_account')").WithCallback([](QueryResult result)
        {
            if (!result || result->Fetch()[0].GetUInt64() != 14)
                return Unavailable();
            Checks.AddCallback(WorldDatabase.AsyncQuery(
                "SELECT l.account_id,l.root_guid,l.ticket,l.blueprint_key,l.spawn_ids,"
                "l.owner_guid,l.bnet_id,l.map_id,l.phase_id,l.layer_mask FROM (SELECT 1) seed "
                "LEFT JOIN gameobject_blueprint_spawn l ON l.state='pending'").WithCallback(Load));
        }));
    }
    Commits.ProcessReadyCallbacks();
    Checks.ProcessReadyCallbacks();
}

std::string Blocked(uint32 accountId)
{
    if (Startup == State::Unavailable)
        return "Журнал установок недоступен. Проверьте миграцию базы мира.";
    if (Startup != State::Ready)
        return "Проверяется журнал установок. Дождитесь окончания сверки.";
    auto it = Unresolved.find(accountId);
    return it == Unresolved.end() ? std::string() : it->second;
}

std::string StaffStatus()
{
    if (Unresolved.empty())
        return {};
    return Trinity::StringFormat("Требуют сверки {} установок. Первая учётная запись {}. Подробности в журнале сервера.",
        Unresolved.size(), Unresolved.begin()->first);
}

uint64 NewTicket()
{
    uint64 const ticket = (uint64(rand32()) << 32) | rand32();
    return ticket ? ticket : 1;
}

void Close(uint64 ticket, uint64 root, uint32 account, bool compensated, std::function<void(bool)> done)
{
    std::string const condition = Trinity::StringFormat("ticket={} AND root_guid={} AND account_id={}", ticket, root, account);
    char const* state = compensated ? "compensated" : "completed";
    auto tx = WorldDatabase.BeginTransaction();
    tx->RequireSession();
    tx->PAppend("UPDATE gameobject_blueprint_spawn SET state='{}',open_account=NULL,closed_at=CURRENT_TIMESTAMP "
        "WHERE {} AND state='pending' AND open_account={}", state, condition, account);
    // A successful UPDATE may match zero rows, or COMMIT may lose its reply.
    std::string sql = Trinity::StringFormat("SELECT COUNT(*) FROM gameobject_blueprint_spawn "
        "WHERE {} AND state='{}' AND open_account IS NULL", condition, state);
    Commits.AddCallback(WorldDatabase.AsyncCommitTransaction(tx)).AfterComplete(
        [sql = std::move(sql), done = std::move(done)](bool)
    {
        Checks.AddCallback(WorldDatabase.AsyncQuery(sql.c_str()).WithCallback([done](QueryResult result)
        {
            done(result && result->Fetch()[0].GetUInt64() == 1);
        }));
    });
}
}
