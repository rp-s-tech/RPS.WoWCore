#include "RpsReputationMgr.h"
#include "RpsReputationCatalog.h"
#include "RpsReputationState.h"
#include "AsyncCallbackProcessor.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RealmList.h"
#include "World.h"
#include "WorldSession.h"
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <algorithm>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

// All state below belongs to WORLD. Never retain a Player, WorldSession or Lua
// object across a database operation. The bridge correlates replies to login.
namespace RpsReputation
{
namespace
{
QueryCallbackProcessor Queries;
AsyncCallbackProcessor<TransactionCallback> Commits;
Catalog Current;
uint64 NextCheck = 0;
uint64 LastChange = 0, AllChanged = 0;
std::unordered_map<uint64, uint64> Changed;
Changes Pending;
bool Checking = false;
std::unordered_map<uint64, Profile> Profiles;
uint64 CacheExpires = 0;

// A write to A must fence stale reads involving A, including A as the
// observer, without discarding in-flight requests for unrelated characters.
void Invalidate(uint64 id = 0)
{
    if (!id || Changed.size() >= 4096)
    {
        AllChanged = ++LastChange;
        Pending.all = true;
        Pending.characters.clear();
        Profiles.clear();
        Changed.clear();
        return;
    }
    Changed[id] = ++LastChange;
    if (!Pending.all)
        Pending.characters.insert(id);
    Profiles.erase(id);
}

bool Stale(uint64 epoch, uint64 target, uint64 viewer)
{
    auto changed = [epoch](uint64 id)
    {
        auto itr = Changed.find(id);
        return itr != Changed.end() && itr->second > epoch;
    };
    return AllChanged > epoch || changed(target) || (viewer && changed(viewer));
}

struct ReloadJob
{
    uint64 serial = 0, target = 0;
    uint32 account = 0, revision = 0, started = 0;
    Scope scope = Scope::Factions;
};

struct RefreshBatch
{
    std::vector<uint64> remaining;
    ReloadJob issuer;
    uint32 pending = 0, completed = 0, failed = 0;
};
std::unique_ptr<RefreshBatch> Batch;

uint32 Realm() { return sRealmList->GetCurrentRealmId().Realm; }
uint64 Now() { return uint64(GameTime::GetGameTime()); }
bool Enabled()
{
    static bool const enabled = sConfigMgr->GetBoolDefault("Roleplay.Reputation.Enable", false, true);
    return enabled;
}

ObjectGuid Guid(uint64 id) { return ObjectGuid::Create<HighGuid::Player>(id); }

void Notify(ReloadJob job, bool ok, std::string_view text)
{
    char const* scope = job.scope == Scope::Guild ? "guild" : job.scope == Scope::Character ? "character" :
        job.scope == Scope::All ? "realm" : "factions";
    if (job.serial)
        TC_LOG_INFO("misc", "RP reload #{} realm={} scope={} id={} account={} catalog={}->{} duration={}ms ok={}",
            job.serial, Realm(), scope, job.target, job.account, job.revision, Current.revision,
            GameTime::GetGameTimeMS() - job.started, ok);
    if (ok)
        TC_LOG_INFO("misc", "RP reputation #{}: {}", job.serial, text);
    else
        TC_LOG_ERROR("misc", "RP reputation #{}: {}", job.serial, text);

    if (job.account)
        if (WorldSession* session = sWorld->FindSession(job.account))
            ChatHandler(session).SendSysMessage("№" + std::to_string(job.serial) + " " + std::string(text));
}

void LoadCatalog(ReloadJob issuer, bool force, std::function<void()> complete = {})
{
    Checking = true;
    NextCheck = Now() + 30;
    auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_REP_CATALOG);
    stmt->setUInt32(0, Realm());
    stmt->setUInt32(1, force ? 0 : Current.revision);
    Queries.AddCallback(RoleplayDatabase.AsyncQuery(stmt).WithPreparedCallback(
        [issuer, force, complete = std::move(complete)](PreparedQueryResult rows)
    {
        Checking = false;
        if (!rows)
        {
            if (force)
                Notify(issuer, false, "Нет подтверждённой версии фракций. Текущие данные сохранены.");
            return;
        }
        Field* f = rows->Fetch();
        Catalog next;
        uint32 const revision = f[0].GetUInt32();
        if (revision < Current.revision || !ParseCatalog(f[1].GetStringView(), revision, next))
        {
            Notify(issuer, false, "Версия фракций отклонена. Проверьте публикацию.");
            return;
        }
        bool const changed = Current.revision != revision;
        Current = std::move(next);
        if (changed || (force && !complete))
            Invalidate();
        if (complete)
            complete();
        else
            Notify(issuer, true, std::string(changed ? "Правила фракций обновлены. Версия " :
                "Правила фракций уже актуальны. Версия ") + std::to_string(revision));
    }));
}

using ProfileCallback = std::function<void(bool, Profile, Profile)>;
void LoadProfiles(uint64 target, uint64 viewer, bool force, ProfileCallback callback)
{
    // Cache only manual snapshots for one brief window. Live periods, disclosure
    // and roles are always resolved afresh. Never cache one viewer's response.
    if (!force && Profiles.contains(target) && (!viewer || Profiles.contains(viewer)))
    {
        callback(true, Profiles.at(target), viewer ? Profiles.at(viewer) : Profile{});
        return;
    }
    auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_REP_PROFILES);
    stmt->setUInt32(0, Realm());
    stmt->setUInt64(1, target);
    stmt->setUInt64(2, viewer);
    stmt->setUInt32(3, Realm());
    Queries.AddCallback(RoleplayDatabase.AsyncQuery(stmt).WithPreparedCallback(
        [target, viewer, callback = std::move(callback), epoch = LastChange](PreparedQueryResult rows)
    {
        Profile subject, observer;
        subject.guid = target;
        observer.guid = viewer;
        if (!rows || Stale(epoch, target, viewer))
            return callback(false, {}, {});
        do
        {
            Field* f = rows->Fetch();
            if (f[0].IsNull())
                continue;
            uint64 const guid = f[0].GetUInt64();
            Profile& profile = guid == target ? subject : observer;
            if (profile.guid != guid || !DecodeState(f[2].GetStringView(), profile))
                return callback(false, {}, {});
            profile.revision = f[1].GetUInt32();
        } while (rows->NextRow());
        if (Profiles.size() >= 512)
            Profiles.clear();
        Profiles[target] = subject;
        if (viewer)
            Profiles[viewer] = observer;
        callback(true, std::move(subject), std::move(observer));
    }));
}

void ProcessBatch()
{
    if (!Batch)
        return;
    while (!Batch->remaining.empty() && Batch->pending < 8)
    {
        uint64 id = Batch->remaining.back();
        Batch->remaining.pop_back();
        ++Batch->pending;
        LoadProfiles(id, 0, true, [](bool ok, Profile, Profile)
        {
            --Batch->pending;
            if (ok)
                ++Batch->completed;
            else
                ++Batch->failed;
        });
    }
    if (!Batch->pending)
    {
        Notify(Batch->issuer, !Batch->failed, "Кэш репутации сброшен. Обновлено дел в сети " +
            std::to_string(Batch->completed) + ", пропущено " + std::to_string(Batch->failed) +
            ". Остальные будут перечитаны при обращении.");
        Batch.reset();
    }
}

void RefreshGuild(uint64 guild, ReloadJob issuer)
{
    // The only interpolated value is the resolved numeric guild ID.
    std::string query = "SELECT DISTINCT guid FROM (SELECT 1) s LEFT JOIN rps_reputation_service ON guild_id=" + std::to_string(guild);
    Queries.AddCallback(CharacterDatabase.AsyncQuery(query.c_str()).WithCallback([issuer](QueryResult result)
    {
        if (!result)
            return Notify(issuer, false, "Не удалось обновить состав гильдии.");
        do
        {
            Field* f = result->Fetch();
            if (!f[0].IsNull())
                Invalidate(f[0].GetUInt64());
        } while (result->NextRow());
        Notify(issuer, true, "Привязки гильдии обновлены. Стаж пересчитывается при обращении.");
    }));
}

struct Response
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> w{buffer};

    void Text(char const* key, std::string const& value) { w.Key(key); w.String(value.data(), rapidjson::SizeType(value.size())); }
    void Number(char const* key, uint64 value) { w.Key(key); w.Uint64(value); }
    void Flag(char const* key, bool value) { w.Key(key); w.Bool(value); }

    Response(Command const& cmd, std::string const& code)
    {
        w.StartObject();
        Text("op", cmd.op);
        Text("requestId", cmd.requestId);
        Text("code", code);
        Flag("ok", code == "ok");
        if (cmd.target)
            Text("targetGuid", std::to_string(cmd.target));
    }

    void Finish(Reply& reply)
    {
        w.EndObject();
        if (Reply send = std::exchange(reply, {}))
            send({buffer.GetString(), buffer.GetSize()});
    }
};

bool CanRead(WorldSession* session)
{
    return session->HasPermission(rbac::RBAC_PERM_RPS_REPUTATION_VIEW);
}

bool CanEdit(WorldSession* session, uint32 owner)
{
    return owner && CanRead(session) &&
        session->HasPermission(rbac::RBAC_PERM_RPS_REPUTATION_EDIT);
}

bool CanInspect(Player* actor, Player* other)
{
    return other && actor != other && other->IsInWorld() && actor->GetMap() == other->GetMap() &&
        actor->CanShareRoleplayContext(other) && actor->CanSeeOrDetect(other) &&
        actor->IsWithinDistInMap(other, INSPECT_DISTANCE, false) && actor->IsWithinLOSInMap(other);
}

bool ServiceMatches(Profile const& profile)
{
    Player* current = ObjectAccessor::FindPlayer(Guid(profile.guid));
    if (!current)
        return true;
    for (Service const& service : profile.service)
        if (!service.leftAt)
            return current->GetGuildId() == service.guildId && int(current->GetGuildRank()) == service.rankId;
    return current->GetGuildId() == 0;
}

struct Operation : std::enable_shared_from_this<Operation>
{
    Command cmd;
    Reply callback;
    uint64 actor = 0, epoch = 0;
    uint32 account = 0, owner = 0;
    std::string name;
    Profile target, observer;
    bool secret = false, canEdit = false;

    void Finish(std::string const& status, uint32 revision = 0)
    {
        Response reply(cmd, status);
        if (status == "ok")
        {
            reply.Number("revision", revision);
            reply.Number("catalogRevision", Current.revision);
        }
        reply.Finish(callback);
    }

    bool Check()
    {
        Player* player = ObjectAccessor::FindPlayer(Guid(actor));
        if (!player || !player->IsInWorld() || player->GetSession()->GetAccountId() != account)
            return false;
        WorldSession* session = player->GetSession();
        if (cmd.Staff() && !CanRead(session))
        {
            Finish("forbidden");
            return false;
        }
        if (cmd.op == "inspect" && !CanInspect(player, ObjectAccessor::FindPlayer(Guid(cmd.target))))
        {
            Finish("invalid_target");
            return false;
        }
        CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(Guid(cmd.target));
        if (!entry || entry->IsDeleted || (owner && entry->AccountId != owner))
        {
            Finish("not_found");
            return false;
        }
        name = entry->Name;
        owner = entry->AccountId;
        if (cmd.Staff())
        {
            secret = session->HasPermission(rbac::RBAC_PERM_RPS_REPUTATION_SECRET);
            canEdit = CanEdit(session, owner);
            if (cmd.Write() && (!canEdit || !Current.nodes.contains(cmd.org) ||
                (Current.nodes.at(cmd.org).secret && !secret)))
            {
                Finish("forbidden");
                return false;
            }
        }
        return true;
    }

    void Start(Player* player)
    {
        actor = player->GetGUID().GetCounter();
        account = player->GetSession()->GetAccountId();
        if (!Enabled() || !Current.revision)
            return Finish("unavailable");
        if (cmd.Staff() && !CanRead(player->GetSession()))
            return Finish("forbidden");
        if (cmd.op == "self")
            cmd.target = actor;
        else if (!cmd.name.empty())
        {
            if (!normalizePlayerName(cmd.name))
                return Finish("not_found");
            cmd.target = sCharacterCache->GetCharacterGuidByName(cmd.name).GetCounter();
        }
        if (!cmd.target || cmd.target > ObjectGuid::GetMaxCounter(HighGuid::Player))
            return Finish("invalid_target");
        if (!Check())
            return;
        if (cmd.op == "history")
            return History();
        if (cmd.Write())
            return Receipt(false);
        Load();
    }

    void Load()
    {
        LoadProfiles(cmd.target, cmd.op == "inspect" ? actor : 0, cmd.Write(),
            [op = shared_from_this()](bool ok, Profile subject, Profile viewer)
        {
            if (!ok)
                return op->Finish("unavailable");
            op->target = std::move(subject);
            op->observer = std::move(viewer);
            op->LoadService();
        });
    }

    void LoadService()
    {
        epoch = LastChange;
        auto* stmt = CharacterDatabase.GetPreparedStatement(CHAR_SEL_RPS_REPUTATION_SERVICE);
        stmt->setUInt64(0, target.guid);
        stmt->setUInt64(1, observer.guid);
        Queries.AddCallback(CharacterDatabase.AsyncQuery(stmt).WithPreparedCallback(
            [op = shared_from_this()](PreparedQueryResult rows)
        {
            if (!rows || Stale(op->epoch, op->target.guid, op->observer.guid))
                return op->Finish("unavailable");
            do
            {
                Field* f = rows->Fetch();
                if (f[0].IsNull())
                    continue;
                Profile& profile = f[0].GetUInt64() == op->target.guid ? op->target : op->observer;
                Service s;
                s.guildId = f[1].GetUInt64();
                s.guildInstance = f[2].GetUInt64();
                s.rankId = f[3].GetUInt8();
                s.rankInstance = f[4].GetUInt64();
                s.joinedAt = f[5].GetUInt64();
                s.rankSince = f[6].GetUInt64();
                s.leftAt = f[7].GetUInt64();
                s.membershipId = f[8].GetUInt64();
                profile.service.push_back(s);
            } while (rows->NextRow());
            if (!op->Check())
                return;
            if (!ServiceMatches(op->target) || (op->observer.guid && !ServiceMatches(op->observer)))
                return op->Finish("unavailable");
            if (op->cmd.Write())
                op->Save();
            else
                op->Display();
        }));
    }

    void Display()
    {
        View view = cmd.op == "inspect" ? View::Inspect : cmd.op == "self" ? View::Self :
            secret ? View::SecretStaff : View::Staff;
        uint64 now = Now();
        Response response(cmd, "ok");
        if (view != View::Inspect)
        {
            response.Text("name", name);
            if (cmd.Staff())
            {
                response.Number("revision", target.revision);
                response.Number("catalogRevision", Current.revision);
                response.Flag("canEdit", canEdit);
                response.Flag("ownAccount", owner == account);
                bool const hidden = target.masked && (!target.maskExpires || target.maskExpires > now);
                response.Flag("masked", hidden);
                response.Number("maskExpires", hidden ? target.maskExpires : 0);
            }
        }
        auto& w = response.w;
        w.Key("rows");
        w.StartArray();
        for (Row const& row : Evaluate(Current, observer, target, view, now))
        {
            w.StartObject();
            response.Text("orgName", row.orgName);
            response.Text("title", row.title);
            response.Text("story", row.story);
            if (view == View::Inspect)
            {
                w.EndObject();
                continue;
            }

            response.Text("org", row.org);
            response.Text("source", row.source);
            response.Text("roleName", row.roleName);
            response.Number("rating", row.rating);
            response.Number("scope", row.scope);
            response.Number("expires", row.expires);
            response.Flag("member", row.member);
            response.Flag("former", row.former);
            if (cmd.Staff())
            {
                auto const& org = Current.nodes.at(row.org);
                Standing const& s = target.entries[row.org];
                bool status = HasCurrentStatus(s, org, target, now);
                response.Flag("secret", org.secret);
                response.Text("parent", org.parent);
                response.Text("role", s.role);
                response.Text("customTitle", status ? s.title : "");
                response.Text("customStory", status ? s.story : "");
                response.Number("customScope", status ? s.scope : 0);
                response.Number("manual", s.manualExpires && s.manualExpires <= now ? 0 : s.manual);
                response.Number("manualExpires", s.manualExpires);
                response.Number("game", s.game);
                response.Number("knowledge", s.knowledgeExpires && s.knowledgeExpires <= now ? 0 : s.knowledge);
                response.Number("knowledgeExpires", s.knowledgeExpires);
                w.Key("roles");
                w.StartArray();
                for (auto const& [id, role] : org.roles)
                {
                    w.StartObject();
                    response.Text("id", id);
                    response.Text("name", role.name);
                    w.EndObject();
                }
                w.EndArray();
            }
            w.EndObject();
        }
        w.EndArray();
        response.Finish(callback);
    }

    void History()
    {
        auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_REP_HISTORY);
        stmt->setUInt32(0, Realm());
        stmt->setUInt64(1, cmd.target);
        stmt->setUInt32(2, cmd.before ? cmd.before : std::numeric_limits<uint32>::max());
        std::string allowed;
        if (!secret)
            for (auto const& [id, org] : Current.nodes)
                if (!org.secret)
                {
                    if (!allowed.empty())
                        allowed += ',';
                    allowed += id;
                }
        stmt->setUInt8(3, secret ? 1 : 0);
        stmt->setString(4, allowed);
        Queries.AddCallback(RoleplayDatabase.AsyncQuery(stmt).WithPreparedCallback(
            [op = shared_from_this(), privileged = secret, revision = Current.revision](PreparedQueryResult rows)
        {
            if (!op->Check())
                return;
            if (!rows || privileged != op->secret || revision != Current.revision)
                return op->Finish("unavailable");
            Response response(op->cmd, "ok");
            response.Text("name", op->name);
            auto& w = response.w;
            w.Key("rows");
            w.StartArray();
            if (!rows->Fetch()[0].IsNull())
            {
                do
                {
                    Field* f = rows->Fetch();
                    std::string id = f[2].GetString();
                    auto org = Current.nodes.find(id);
                    if (!op->secret && (org == Current.nodes.end() || org->second.secret))
                        continue;
                    w.StartObject();
                    response.Number("revision", f[0].GetUInt32());
                    response.Text("op", f[1].GetString());
                    response.Text("org", id);
                    response.Text("orgName", org == Current.nodes.end() ? id : org->second.name);
                    response.Text("reason", f[3].GetString());
                    response.Text("actor", std::to_string(f[4].GetUInt32()));
                    response.Number("at", f[5].GetUInt64());
                    response.Text("summary", f[6].GetString());
                    w.EndObject();
                } while (rows->NextRow());
            }
            w.EndArray();
            response.Finish(op->callback);
        }));
    }

    // A successful transaction can still mean an INSERT ... SELECT matched
    // zero rows. The account-scoped receipt is the authority for success.
    void Receipt(bool afterWrite)
    {
        auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_REP_RECEIPT);
        stmt->setUInt32(0, Realm());
        stmt->setUInt32(1, account);
        stmt->setString(2, cmd.requestId);
        Queries.AddCallback(RoleplayDatabase.AsyncQuery(stmt).WithPreparedCallback(
            [op = shared_from_this(), afterWrite](PreparedQueryResult result)
        {
            if (!result)
                return op->Finish("unavailable");
            if (!op->Check())
                return;
            Field* f = result->Fetch();
            if (f[0].IsNull())
            {
                if (afterWrite)
                    return op->Finish("conflict");
                return op->Load();
            }
            if (f[0].GetUInt64() != op->cmd.target || f[2].GetStringView() != op->cmd.Signature(op->actor))
                return op->Finish("request_conflict");
            op->Finish("ok", f[1].GetUInt32());
        }));
    }

    void Save()
    {
        uint64 now = Now();
        std::string summary;
        std::string status = ApplyChange(cmd, Current, target, secret, now, summary);
        if (status != "ok")
            return Finish(status);
        std::string snapshot = EncodeState(target);
        if (snapshot.size() > 2*1024*1024)
            return Finish("invalid");

        auto* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_INS_REP_EVENT);
        stmt->setUInt32(0, Realm());
        stmt->setUInt64(1, target.guid);
        stmt->setUInt32(2, target.revision);
        stmt->setUInt32(3, Current.revision);
        stmt->setUInt32(4, account);
        stmt->setUInt64(5, actor);
        stmt->setString(6, cmd.requestId);
        stmt->setString(7, cmd.Signature(actor));
        stmt->setString(8, cmd.op);
        stmt->setString(9, cmd.org);
        stmt->setString(10, cmd.reason);
        stmt->setUInt64(11, now);
        stmt->setString(12, summary);
        stmt->setString(13, snapshot);
        stmt->setUInt8(14, Current.nodes.at(cmd.org).secret ? 1 : 0);
        stmt->setUInt32(15, Realm());
        stmt->setUInt32(16, Current.revision);
        auto transaction = RoleplayDatabase.BeginTransaction();
        transaction->Append(stmt);
        auto commit = RoleplayDatabase.AsyncCommitTransaction(transaction);
        commit.AfterComplete([op = shared_from_this()](bool)
        {
            // A concurrent writer may already have committed this same request.
            Invalidate(op->cmd.target);
            op->Receipt(true);
        });
        Commits.AddCallback(std::move(commit));
    }
};
}

Changes PollChanges()
{
    return std::exchange(Pending, {});
}

void Request(Player* actor, std::string json, Reply callback)
{
    auto op = std::make_shared<Operation>();
    op->callback = std::move(callback);
    if (!actor || !actor->IsInWorld() || !DecodeCommand(json, op->cmd))
        return op->Finish("invalid");
    op->Start(actor);
}

uint64 Reload(Scope scope, uint64 id, uint32 accountId)
{
    if (!Enabled())
        return 0;
    static uint64 serial = 0;
    ReloadJob issuer{ ++serial, id, accountId, Current.revision, GameTime::GetGameTimeMS(), scope };
    switch (scope)
    {
        case Scope::Factions:
            if (Checking)
                return 0;
            LoadCatalog(issuer, true);
            return issuer.serial;
        case Scope::Guild:
            if (!id || Checking)
                return 0;
            LoadCatalog(issuer, true, [id, issuer] { RefreshGuild(id, issuer); });
            return issuer.serial;
        case Scope::Character:
            if (!id)
                return 0;
            Invalidate(id);
            LoadProfiles(id, 0, true, [issuer](bool ok, Profile, Profile)
            {
                Notify(issuer, ok, ok ? "Дело персонажа обновлено." : "Не удалось обновить дело персонажа.");
            });
            return issuer.serial;
        case Scope::All:
            if (Batch)
                return 0;
            Invalidate();
            Batch = std::make_unique<RefreshBatch>();
            Batch->issuer = issuer;
            for (auto const& [account, session] : sWorld->GetAllSessions())
                if (Player* player = session->GetPlayer(); player && player->IsInWorld())
                    Batch->remaining.push_back(player->GetGUID().GetCounter());
            return issuer.serial;
    }
    return 0;
}

void Update()
{
    if (!Enabled())
        return;
    Commits.ProcessReadyCallbacks();
    Queries.ProcessReadyCallbacks();
    uint64 now = Now();
    if (now >= CacheExpires)
    {
        Profiles.clear();
        CacheExpires = now + 5;
    }
    if (!Checking && now >= NextCheck)
        LoadCatalog({}, false);
    ProcessBatch();
}
}
