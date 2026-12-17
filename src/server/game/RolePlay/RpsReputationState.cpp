#include "RpsReputationState.h"
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <utf8.h>
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace RpsReputation
{
namespace
{
using Value = rapidjson::Value;
using Writer = rapidjson::Writer<rapidjson::StringBuffer>;
constexpr uint32 ParseFlags = rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag;

bool Text(Value const& in, char const* key, std::string& out, size_t max, bool allowEmpty = false)
{
    auto it = in.FindMember(key);
    if (it == in.MemberEnd() || !it->value.IsString())
        return false;
    out.assign(it->value.GetString(), it->value.GetStringLength());
    if (!allowEmpty && out.find_first_not_of(' ') == std::string::npos)
        return false;
    // Both decoders validate UTF-8 before checking code points.
    size_t count = 0;
    for (auto cursor = out.cbegin(); cursor != out.cend();)
    {
        auto ch = utf8::unchecked::next(cursor);
        if (++count > max || ch < 32 || (ch >= 127 && ch < 160) || ch == '|' || ch == '<' || ch == '>')
            return false;
    }
    return true;
}

template<class T>
bool Number(Value const& in, char const* key, T& out, uint64 limit)
{
    auto it = in.FindMember(key);
    if (it == in.MemberEnd() || !it->value.IsUint64() || it->value.GetUint64() > limit)
        return false;
    out = T(it->value.GetUint64());
    return true;
}

bool Identifier(std::string const& s)
{
    return !s.empty() && s.size() <= 48 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}

void ClearTitle(Standing& s)
{
    s.title.clear();
    s.story.clear();
    s.hasStatus = false;
    s.scope = 0;
    s.expires = s.boundGuildInstance = s.boundJoinedAt = s.boundMembershipId = 0;
}
}

bool DecodeCommand(std::string_view input, Command& cmd)
{
    cmd = {};
    constexpr auto max32 = std::numeric_limits<uint32>::max();
    if (input.empty() || input.size() > 8192 || input.find('\0') != input.npos)
        return false;
    rapidjson::Document in;
    in.Parse<ParseFlags>(input.data(), input.size());
    if (in.HasParseError() || !in.IsObject() || !Text(in, "op", cmd.op, 24) || !Text(in, "requestId", cmd.requestId, 64) ||
        cmd.requestId.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:-") != std::string::npos)
        return false;

    std::set<std::string_view> keys;
    for (auto const& m : in.GetObject())
        if (!keys.emplace(m.name.GetString(), m.name.GetStringLength()).second)
            return false;
    if (cmd.op == "self")
        return true;
    if (cmd.op == "case" && in.HasMember("name"))
        return !in.HasMember("targetGuid") && Text(in, "name", cmd.name, 32);

    std::string guid;
    if (!Text(in, "targetGuid", guid, 20) || guid.front() == '0')
        return false;
    auto [end, error] = std::from_chars(guid.data(), guid.data() + guid.size(), cmd.target);
    if (error != std::errc{} || end != guid.data() + guid.size() || !cmd.target)
        return false;
    if (cmd.op == "case" || cmd.op == "inspect")
        return true;
    if (cmd.op == "history")
        return !in.HasMember("before") || Number(in, "before", cmd.before, max32);
    if (!Text(in, "org", cmd.org, 48) || !Identifier(cmd.org) || !Text(in, "reason", cmd.reason, 240) ||
        !Number(in, "revision", cmd.revision, max32-2) || !Number(in, "catalogRevision", cmd.catalogRevision, max32) ||
        (in.HasMember("expires") && !Number(in, "expires", cmd.expires, max32)))
        return false;
    if (cmd.op == "standing")
        return Text(in, "title", cmd.title, 80) && Text(in, "story", cmd.story, 240, true) && Number(in, "scope", cmd.scope, 3);
    if (cmd.op == "member")
        return Text(in, "role", cmd.role, 48, true) && (cmd.role.empty() || Identifier(cmd.role));
    if (cmd.op == "override")
        return Number(in, "rating", cmd.rating, 8);
    if (cmd.op == "knowledge")
        return Number(in, "knowledge", cmd.knowledge, 2);
    if (cmd.op == "mask")
        return Number(in, "masked", cmd.masked, 1);
    if (cmd.op == "event")
    {
        if (!in.HasMember("delta") || !in["delta"].IsInt())
            return false;
        cmd.delta = in["delta"].GetInt();
        return cmd.delta == 1 || cmd.delta == -1;
    }
    return cmd.op == "revoke";
}

std::string Command::Signature(uint64 actor) const
{
    // Lua table order is undefined. Serialize the normalized operation in fixed order.
    rapidjson::StringBuffer buf;
    Writer w(buf);
    w.StartArray();
    w.Uint64(actor);
    w.Uint64(target);
    w.String(op.c_str());
    w.String(org.c_str());
    w.Uint(revision);
    w.Uint(catalogRevision);
    w.String(reason.c_str());
    w.String(title.c_str());
    w.String(story.c_str());
    w.String(role.c_str());
    w.Uint64(expires);
    w.Int(scope);
    w.Int(rating);
    w.Int(knowledge);
    w.Int(delta);
    // Keep existing receipt signatures byte-for-byte compatible.
    if (op == "mask")
        w.Int(masked);
    w.EndArray();
    return {buf.GetString(), buf.GetSize()};
}

std::string EncodeState(Profile const& profile)
{
    rapidjson::StringBuffer buf;
    Writer w(buf);
    w.StartObject();
    if (profile.masked)
    {
        w.Key("$mask");
        w.StartObject();
        w.Key("masked"); w.Bool(profile.masked);
        w.Key("expires"); w.Uint64(profile.maskExpires);
        w.EndObject();
    }
    for (auto const& [id, s] : profile.entries)
    {
        w.Key(id.c_str());
        w.StartObject();
        w.Key("role"); w.String(s.role.c_str());
        w.Key("joined"); w.Uint64(s.joinedAt);
        w.Key("appointed"); w.Uint64(s.roleSince);
        w.Key("former"); w.Bool(s.former);
        w.Key("status"); w.Bool(s.hasStatus);
        w.Key("title"); w.String(s.title.c_str());
        w.Key("story"); w.String(s.story.c_str());
        w.Key("scope"); w.Int(s.scope);
        w.Key("expires"); w.Uint64(s.expires);
        w.Key("manual"); w.Int(s.manual);
        w.Key("game"); w.Int(s.game);
        w.Key("knowledge"); w.Int(s.knowledge);
        w.Key("manualExpires"); w.Uint64(s.manualExpires);
        w.Key("knowledgeExpires"); w.Uint64(s.knowledgeExpires);
        w.Key("guild"); w.Uint64(s.boundGuildInstance);
        w.Key("guildJoined"); w.Uint64(s.boundJoinedAt);
        w.Key("membership"); w.Uint64(s.boundMembershipId);
        w.EndObject();
    }
    w.EndObject();
    return {buf.GetString(), buf.GetSize()};
}

bool DecodeState(std::string_view input, Profile& profile)
{
    if (input.empty() || input.size() > 2*1024*1024 || input.find('\0') != input.npos)
        return false;
    rapidjson::Document in;
    in.Parse<ParseFlags>(input.data(), input.size());
    if (in.HasParseError() || !in.IsObject())
        return false;
    std::map<std::string, Standing> entries;
    // Old snapshots contain only organization IDs. '$' is reserved for metadata.
    bool seenMask = false, masked = false;
    uint64 maskExpires = 0;
    for (auto const& member : in.GetObject())
    {
        std::string id(member.name.GetString(), member.name.GetStringLength());
        auto const& v = member.value;
        if (id == "$mask")
        {
            if (seenMask || !v.IsObject() || v.MemberCount() != 2 || !v.HasMember("masked") || !v["masked"].IsBool() ||
                !Number(v, "expires", maskExpires, std::numeric_limits<uint32>::max()))
                return false;
            seenMask = true;
            masked = v["masked"].GetBool();
            if (!masked && maskExpires)
                return false;
            continue;
        }
        Standing s;
        constexpr uint64 max = std::numeric_limits<uint64>::max();
        if (!Identifier(id) || !v.IsObject() || !v.HasMember("former") || !v["former"].IsBool() ||
            !v.HasMember("status") || !v["status"].IsBool() ||
            !Text(v,"role",s.role,48,true) || (!s.role.empty() && !Identifier(s.role)) ||
            !Text(v,"title",s.title,80,true) || !Text(v,"story",s.story,240,true) ||
            !Number(v,"scope",s.scope,3) || !Number(v,"joined",s.joinedAt,max) ||
            !Number(v,"appointed",s.roleSince,max) || !Number(v,"expires",s.expires,max) ||
            !Number(v,"manual",s.manual,8) || !Number(v,"game",s.game,8) || !Number(v,"knowledge",s.knowledge,2) ||
            !Number(v,"manualExpires",s.manualExpires,max) || !Number(v,"knowledgeExpires",s.knowledgeExpires,max) ||
            !Number(v,"guild",s.boundGuildInstance,max) || !Number(v,"guildJoined",s.boundJoinedAt,max) ||
            !Number(v,"membership",s.boundMembershipId,max))
            return false;
        s.former = v["former"].GetBool();
        s.hasStatus = v["status"].GetBool();
        if (!entries.emplace(id, std::move(s)).second)
            return false;
    }
    profile.entries = std::move(entries);
    profile.masked = masked;
    profile.maskExpires = maskExpires;
    return true;
}

std::string ApplyChange(Command const& cmd, Catalog const& catalog, Profile& target, bool hasSecretAccess,
    uint64 now, std::string& summary)
{
    if (!cmd.Write() || cmd.target != target.guid)
        return "invalid";
    if (target.revision != cmd.revision || catalog.revision != cmd.catalogRevision)
        return "conflict";
    auto it = catalog.nodes.find(cmd.org);
    if (it == catalog.nodes.end() || (it->second.secret && !hasSecretAccess))
        return "forbidden";
    Organization const& org = it->second;
    if (cmd.expires && cmd.expires <= now)
        return "invalid";
    if (cmd.op == "mask")
    {
        // The organization authorizes and identifies the edit in history only.
        if ((cmd.masked != 0 && cmd.masked != 1) || cmd.expires > std::numeric_limits<uint32>::max())
            return "invalid";
        target.masked = cmd.masked != 0;
        target.maskExpires = target.masked ? cmd.expires : 0;
        summary = target.masked ? "Узнавание при осмотре отключено" : "Узнавание при осмотре доступно";
        ++target.revision;
        return "ok";
    }
    Standing s;
    if (auto old = target.entries.find(cmd.org); old != target.entries.end())
        s = old->second;

    if (cmd.op == "standing")
    {
        if (org.secret && cmd.scope == 3)
            return "forbidden";
        ClearTitle(s);
        s.title = cmd.title;
        s.story = cmd.story;
        s.hasStatus = true;
        s.scope = cmd.scope;
        s.expires = cmd.expires;
        if (s.role.empty() && org.guildInstance)
            for (Service const& service : target.service)
                if (service.guildInstance == org.guildInstance && !service.leftAt)
                {
                    s.boundJoinedAt = service.joinedAt;
                    s.boundGuildInstance = service.guildInstance;
                    s.boundMembershipId = service.membershipId;
                    break;
                }
        summary = "Статус «" + s.title + "», известность " + std::to_string(s.scope);
    }
    else if (cmd.op == "member")
    {
        if (cmd.role == s.role || (!cmd.role.empty() && !org.roles.contains(cmd.role)))
            return "invalid";
        if (cmd.role.empty())
        {
            s.former |= LongerThanMonth(s.joinedAt, now);
            s.joinedAt = s.roleSince = 0;
            summary = "Выход из организации";
        }
        else
        {
            if (s.role.empty())
                s.joinedAt = now;
            s.roleSince = now;
            summary = "Роль «" + org.roles.at(cmd.role).name + "»";
        }
        if (!s.role.empty() && !s.boundGuildInstance)
            ClearTitle(s);
        s.role = cmd.role;
    }
    else if (cmd.op == "revoke")
    {
        ClearTitle(s);
        summary = "Снят личный статус";
    }
    else if (cmd.op == "knowledge")
    {
        s.knowledge = cmd.knowledge;
        s.knowledgeExpires = s.knowledge ? cmd.expires : 0;
        summary = "Личный допуск " + std::to_string(s.knowledge);
    }
    else if (cmd.op == "override")
    {
        s.manual = cmd.rating;
        s.manualExpires = s.manual ? cmd.expires : 0;
        summary = s.manual ? "Ручная оценка " + std::to_string(s.manual) : "Снята ручная оценка";
    }
    else if (cmd.op == "event")
    {
        int base = s.game;
        if (!base)
            for (Row const& row : Evaluate(catalog, target, target, View::SecretStaff, now))
                if (row.org == cmd.org)
                {
                    base = row.automatic;
                    break;
                }
        s.game = std::clamp((base ? base : 4) + cmd.delta, 1, 8);
        summary = "Игровая оценка " + std::to_string(s.game);
    }
    else
        return "invalid";

    target.entries[cmd.org] = std::move(s);
    ++target.revision;
    return "ok";
}
}
