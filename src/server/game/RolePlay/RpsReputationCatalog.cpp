#include "RpsReputationCatalog.h"
#include "Util.h"
#include <rapidjson/document.h>
#include <utf8.h>
#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <set>
#include <tuple>
#include <utility>

namespace RpsReputation
{
namespace
{
using rapidjson::Value;

bool Fields(Value const& object, std::initializer_list<char const*> fields, std::initializer_list<char const*> optional = {})
{
    if (!object.IsObject())
        return false;
    auto present = [&](char const* field) { return object.HasMember(field); };
    // Both checks together reject missing, unknown and duplicate JSON members.
    return object.MemberCount() == fields.size() + std::ranges::count_if(optional, present)
        && std::ranges::all_of(fields, present);
}

bool ReadNumber(Value const& value, int min, int max, int& out)
{
    if (!value.IsInt() || value.GetInt() < min || value.GetInt() > max)
        return false;
    out = value.GetInt();
    return true;
}

bool ReadSince(Value const& value, uint64& out)
{
    if (!value.IsUint64() || !value.GetUint64() || value.GetUint64() > 253402300799ULL)
        return false;
    out = value.GetUint64();
    return true;
}

bool ReadInstance(Value const& value, uint64& out)
{
    if (!value.IsString() || !value.GetStringLength() || value.GetStringLength() > 20 || *value.GetString() == '0')
        return false;
    char const* end = value.GetString() + value.GetStringLength();
    auto [ptr, error] = std::from_chars(value.GetString(), end, out);
    return error == std::errc{} && ptr == end;
}

bool Empty(Value const& value)
{
    return value.IsString() && !value.GetStringLength();
}

bool ReadId(Value const& value, std::string& out, bool wildcard = false)
{
    if (!value.IsString() || !value.GetStringLength() || value.GetStringLength() > 48)
        return false;
    out.assign(value.GetString(), value.GetStringLength());
    return (wildcard && out == "*") || std::ranges::all_of(out, [](char c)
    {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

bool ReadLabel(Value const& value, std::string& out)
{
    if (!value.IsString() || value.GetStringLength() > 70 * 4)
        return false;
    std::string_view label(value.GetString(), value.GetStringLength());
    std::size_t first = label.find_first_not_of(' ');
    if (first == std::string_view::npos)
        return false;
    // RapidJSON has already validated UTF-8. Count code points, not bytes.
    unsigned length = 0;
    for (auto it = label.begin(); it != label.end();)
    {
        auto ch = utf8::unchecked::next(it);
        if (++length > 70 || ch < 32 || (ch >= 127 && ch < 160) || ch == '|' || ch == '<' || ch == '>')
            return false;
    }
    out = label.substr(first, label.find_last_not_of(' ') - first + 1);
    return true;
}

std::u32string LabelKey(std::string_view label)
{
    std::u32string key;
    for (auto it = label.begin(); it != label.end();)
    {
        auto ch = utf8::unchecked::next(it);
        key.push_back(ch <= 0xFFFF ? char32_t(wcharToLower(wchar_t(ch))) : char32_t(ch));
    }
    return key;
}

struct Bindings
{
    std::set<uint64> guilds;
    std::set<uint64> guildInstances;
    std::set<uint64> rankInstances;
};

bool ReadRoles(Value const& roles, Organization& node, Bindings& bindings)
{
    if (!roles.IsArray() || roles.Empty() || roles.Size() > 64)
        return false;

    std::set<std::u32string> names;
    std::set<int> rankIds;
    for (Value const& row : roles.GetArray())
    {
        Role role;
        if (!Fields(row, {"id", "name", "rank", "rankId", "rankInstance", "since"}, {"manualOnly", "knowledgeSince"})
            || !ReadId(row["id"], role.id) || !ReadLabel(row["name"], role.name) || !ReadSince(row["since"], role.since)
            || !names.insert(LabelKey(role.name)).second)
            return false;

        if (row.HasMember("manualOnly"))
        {
            if (!row["manualOnly"].IsBool())
                return false;
            role.manualOnly = row["manualOnly"].GetBool();
        }
        if (row.HasMember("knowledgeSince") && (role.manualOnly || !ReadSince(row["knowledgeSince"], role.knowledgeSince)))
            return false;

        std::string rank;
        if (row["rankId"].IsNull())
        {
            if (!Empty(row["rank"]) || !Empty(row["rankInstance"]))
                return false;
        }
        else if (!node.guildId || !ReadNumber(row["rankId"], 0, 255, role.rankId) || !ReadLabel(row["rank"], rank)
            || !ReadInstance(row["rankInstance"], role.rankInstance) || !rankIds.insert(role.rankId).second
            || !bindings.rankInstances.insert(role.rankInstance).second)
            return false;

        if (!node.roles.emplace(role.id, std::move(role)).second)
            return false;
    }
    return true;
}

bool ReadNodes(Value const& nodes, Catalog& catalog)
{
    if (!nodes.IsArray() || nodes.Empty() || nodes.Size() > 1024)
        return false;

    Bindings bindings;
    std::set<std::pair<std::string, std::u32string>> siblings;
    for (Value const& row : nodes.GetArray())
    {
        Organization node;
        if (!Fields(row, {"id", "name", "parent", "guild", "guildId", "guildInstance", "secret", "base", "roles", "since"})
            || !ReadId(row["id"], node.id) || !ReadLabel(row["name"], node.name)
            || (!Empty(row["parent"]) && !ReadId(row["parent"], node.parent))
            || !row["secret"].IsBool() || !ReadNumber(row["base"], 0, 8, node.base)
            || !ReadSince(row["since"], node.since) || !siblings.emplace(node.parent, LabelKey(node.name)).second)
            return false;
        node.secret = row["secret"].GetBool();

        std::string guild;
        if (Empty(row["guildId"]))
        {
            if (!Empty(row["guild"]) || !Empty(row["guildInstance"]))
                return false;
        }
        else if (!ReadInstance(row["guildId"], node.guildId) || !ReadInstance(row["guildInstance"], node.guildInstance)
            || !ReadLabel(row["guild"], guild) || !bindings.guilds.insert(node.guildId).second
            || !bindings.guildInstances.insert(node.guildInstance).second)
            return false;

        if (!ReadRoles(row["roles"], node, bindings) || !catalog.nodes.emplace(node.id, std::move(node)).second)
            return false;
    }

    // Only the parent tree inherits secrecy. Knowledge edges may be reciprocal.
    for (auto& [id, node] : catalog.nodes)
    {
        std::size_t depth = 0;
        for (Organization const* current = &node; !current->parent.empty();)
        {
            auto parent = catalog.nodes.find(current->parent);
            if (parent == catalog.nodes.end() || ++depth >= catalog.nodes.size())
                return false;
            current = &parent->second;
            node.secret |= current->secret;
        }
    }
    return true;
}

bool ReadRules(Value const& rules, Catalog& catalog)
{
    if (!rules.IsArray() || rules.Size() > 8192)
        return false;
    std::set<std::string> ids;
    std::set<std::tuple<std::string, std::string, std::string, std::string, int, int, int, int, bool>> active;
    catalog.rules.reserve(rules.Size());
    for (Value const& row : rules.GetArray())
    {
        Rule rule;
        if (!Fields(row, {"id", "from", "to", "who", "whom", "wait", "known", "clock", "targetClock", "level", "base", "enabled", "credit", "since"})
            || !ReadId(row["id"], rule.id) || !ids.insert(rule.id).second
            || !ReadId(row["from"], rule.from) || !ReadId(row["to"], rule.to)
            || !ReadId(row["who"], rule.who, true) || !ReadId(row["whom"], rule.whom, true)
            || !ReadNumber(row["wait"], 0, 36500, rule.wait) || !ReadNumber(row["known"], 0, 36500, rule.known)
            || !ReadNumber(row["clock"], 0, 1, rule.clock) || !ReadNumber(row["targetClock"], 0, 1, rule.targetClock)
            || !ReadNumber(row["level"], 1, 4, rule.level) || !ReadNumber(row["base"], 0, 8, rule.base)
            || !row["enabled"].IsBool() || !row["credit"].IsBool() || !ReadSince(row["since"], rule.since))
            return false;

        rule.enabled = row["enabled"].GetBool();
        rule.credit = row["credit"].GetBool();
        auto from = catalog.nodes.find(rule.from);
        auto to = catalog.nodes.find(rule.to);
        if (from == catalog.nodes.end() || to == catalog.nodes.end()
            || (rule.who != "*" && !from->second.roles.contains(rule.who))
            || (rule.whom != "*" && !to->second.roles.contains(rule.whom)))
            return false;

        if (rule.enabled)
        {
            if (to->second.secret && (from != to || rule.who == "*"))
                return false;
            if (rule.base && (from->second.secret || to->second.secret))
                return false;
            if (!active.emplace(rule.from, rule.to, rule.who, rule.whom, rule.wait, rule.known, rule.clock, rule.targetClock, rule.credit).second)
                return false;
        }
        catalog.rules.push_back(std::move(rule));
    }
    return true;
}
}

bool ParseCatalog(std::string_view input, uint32 revision, Catalog& result)
{
    if (!revision || input.empty() || input.size() > 4 * 1024 * 1024 || input.find('\0') != std::string_view::npos)
        return false;

    rapidjson::Document root;
    root.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag>(input.data(), input.size());
    Catalog candidate;
    if (root.HasParseError() || !Fields(root, {"nodes", "rules"})
        || !ReadNodes(root["nodes"], candidate) || !ReadRules(root["rules"], candidate))
        return false;

    candidate.revision = revision;
    result = std::move(candidate);
    return true;
}
}
