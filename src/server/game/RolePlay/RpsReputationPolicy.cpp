#include "RpsReputationPolicy.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace RpsReputation
{
bool LongerThanMonth(uint64 joinedAt, uint64 leftAt)
{
    using namespace std::chrono;
    if (!joinedAt || leftAt <= joinedAt || leftAt > 253402300799ULL) // Last second of year 9999.
        return false;

    sys_seconds const start{seconds{static_cast<int64>(joinedAt)}};
    sys_days const date = floor<days>(start);
    year_month_day anniversary = year_month_day{date} + months{1};
    if (!anniversary.ok())
        anniversary = anniversary.year() / anniversary.month() / last;
    return sys_seconds{seconds{static_cast<int64>(leftAt)}} > sys_days{anniversary} + (start - date);
}

namespace
{
bool Active(uint64 until, uint64 now)
{
    return !until || now < until;
}

bool MatchesGuild(Service const& service, Organization const& org, uint64 now)
{
    return org.guildId && org.guildInstance && service.guildId == org.guildId && service.guildInstance == org.guildInstance &&
        service.joinedAt && service.joinedAt <= now && org.since <= now;
}
}

bool HasCurrentStatus(Standing const& entry, Organization const& org, Profile const& target, uint64 now)
{
    if (!entry.hasStatus || !Active(entry.expires, now))
        return false;
    if (!entry.boundGuildInstance && !entry.boundJoinedAt && !entry.boundMembershipId)
        return true;

    // Rejoining the same guild must not restore a title from a previous term.
    return std::ranges::any_of(target.service, [&](Service const& period)
    {
        return !period.leftAt && period.membershipId == entry.boundMembershipId && period.guildInstance == entry.boundGuildInstance &&
            period.joinedAt == entry.boundJoinedAt && MatchesGuild(period, org, now);
    });
}

namespace
{
struct Appointment
{
    Role const* role;
    uint64 joined;
    uint64 appointed;
    bool guild;

    // An unmapped guild member can still remember former public colleagues.
    // Directed rules always require a mapped role in Eligible().
    bool CanLearn(uint64 now) const { return !role || (!role->manualOnly && role->knowledgeSince <= now); }
};

struct Affiliation
{
    std::vector<Appointment> terms;
    bool formerGuild = false;
    bool hasStatus = false;
    bool membersOnly = false;
    bool guildTitle = false;
    bool canRecall = false;
    bool canRecallGuild = false;
    bool knownOrganization = false;
    int relatedRating = 0;
    int disclosure = 0;
    Role const* visibleRole = nullptr;

    bool Member() const { return !terms.empty(); }
};

using Affiliations = std::map<std::string, Affiliation>;

Standing const& Entry(Profile const& profile, std::string const& id)
{
    static Standing const empty;
    auto it = profile.entries.find(id);
    return it != profile.entries.end() ? it->second : empty;
}

Affiliations Memberships(Catalog const& catalog, Profile const& player, uint64 now)
{
    Affiliations result;
    for (auto const& [id, org] : catalog.nodes)
    {
        Affiliation& affiliation = result[id];
        Standing const& entry = Entry(player, id);
        affiliation.hasStatus = HasCurrentStatus(entry, org, player, now);
        affiliation.membersOnly = entry.scope == 1 && affiliation.hasStatus;
        affiliation.guildTitle = entry.boundGuildInstance && affiliation.hasStatus;
        auto role = org.roles.find(entry.role);
        if (role != org.roles.end() && entry.joinedAt && entry.joinedAt <= now && entry.roleSince && entry.roleSince <= now)
            affiliation.terms.push_back({ &role->second, entry.joinedAt, std::max(entry.joinedAt, entry.roleSince), false });

        if (!org.guildInstance)
            continue;
        for (Service const& period : player.service)
        {
            if (!MatchesGuild(period, org, now))
                continue;
            uint64 const joined = std::max(period.joinedAt, org.since);
            if (period.leftAt)
            {
                if (period.leftAt <= now && LongerThanMonth(joined, period.leftAt))
                    affiliation.formerGuild = true;
                continue;
            }

            Role const* mapped = nullptr;
            if (period.rankInstance && period.rankId >= 0 && period.rankSince && period.rankSince <= now)
                for (auto const& [key, rank] : org.roles)
                    if (rank.rankId == period.rankId && rank.rankInstance == period.rankInstance && rank.since <= now)
                    {
                        mapped = &rank;
                        break;
                    }

            // The guild can be confirmed even when its rank no longer maps to a role.
            uint64 const appointed = mapped ? std::max({joined, mapped->since, period.rankSince}) : 0;
            affiliation.terms.push_back({ mapped, joined, appointed, true });
        }
    }
    return result;
}

bool Eligible(Appointment const& term, Rule const& rule, bool observer, uint64 now)
{
    std::string const& role = observer ? rule.who : rule.whom;
    if (!term.role || (observer && !term.CanLearn(now)) || (role != "*" && role != term.role->id))
        return false;
    int const clock = observer ? rule.clock : rule.targetClock;
    int const days = observer ? rule.wait : rule.known;
    uint64 const since = clock ? term.appointed : term.joined;
    uint64 start = rule.credit ? since : std::max(since, rule.since);
    if (observer)
        start = std::max(start, term.role->knowledgeSince);
    return since && now >= start && days >= 0 && (now - start) / 86400 >= uint64(days);
}

void ApplyRules(Catalog const& catalog, Affiliations const& observer, Affiliations& subject, bool inspect, uint64 now)
{
    for (Rule const& rule : catalog.rules)
    {
        if (!rule.enabled || rule.since > now)
            continue;
        auto from = catalog.nodes.find(rule.from);
        auto to = catalog.nodes.find(rule.to);
        if (from == catalog.nodes.end() || to == catalog.nodes.end())
            continue;
        bool const internal = rule.from == rule.to;
        if (to->second.secret && (!internal || rule.who == "*"))
            continue;

        // A qualifying role and its tenure must come from the same appointment.
        auto const& sources = observer.at(rule.from).terms;
        if (!std::ranges::any_of(sources, [&](Appointment const& term) { return Eligible(term, rule, true, now); }))
            continue;

        Affiliation& dst = subject.at(rule.to);
        if (!inspect)
        {
            // Only the observer's appointment determines familiarity with the
            // organization. Target tenure applies when inspecting a person.
            if (!internal && !to->second.secret && rule.level >= 1 && rule.level <= 4)
                dst.knownOrganization = true;
            if (rule.base && !internal && !from->second.secret)
            {
                // Ambiguous automatic ratings must not depend on catalog order.
                if (dst.relatedRating && dst.relatedRating != rule.base)
                    dst.relatedRating = -1;
                else
                    dst.relatedRating = rule.base;
            }
            continue;
        }

        if (rule.level < 2 || rule.level > 4 || (dst.membersOnly && !internal))
            continue;
        // A former colleague has no current role. Only an internal grant covering
        // all targets without a minimum current target tenure can cover them.
        if (internal && rule.whom == "*" && !rule.known)
        {
            dst.canRecall = true;
            dst.canRecallGuild |= std::ranges::any_of(sources, [&](Appointment const& term)
                { return term.guild && Eligible(term, rule, true, now); });
        }
        for (Appointment const& term : dst.terms)
            if (rule.level > dst.disclosure && (!dst.guildTitle || term.guild) && Eligible(term, rule, false, now))
            {
                dst.disclosure = rule.level;
                dst.visibleRole = term.role;
            }
    }
}

void Rate(Standing const& entry, Organization const& org, Affiliation const& subject, Row& row, uint64 now)
{
    int const direct = subject.Member() ? org.base : 0;
    row.automatic = direct ? direct : std::max(0, subject.relatedRating);
    row.rating = row.automatic;
    row.source = direct ? "guild" : row.rating ? "relation" : "none";
    if (entry.manual && Active(entry.manualExpires, now))
    {
        row.rating = entry.manual;
        row.source = "manual";
    }
    else if (entry.game)
    {
        row.rating = entry.game;
        row.source = "event";
    }
}
}

std::vector<Row> Evaluate(Catalog const& catalog, Profile const& viewer, Profile const& target, View view, uint64 now)
{
    bool const inspect = view == View::Inspect;
    if (inspect && target.masked && Active(target.maskExpires, now))
        return {};
    Affiliations subject = Memberships(catalog, target, now);
    Affiliations const observer = inspect ? Memberships(catalog, viewer, now) : Affiliations{};
    ApplyRules(catalog, inspect ? observer : subject, subject, inspect, now);

    std::vector<Row> result;
    for (auto const& [id, org] : catalog.nodes)
    {
        if (view == View::Staff && org.secret)
            continue;
        Standing const& entry = Entry(target, id);
        Affiliation const& dst = subject.at(id);
        bool const status = dst.hasStatus;
        bool const former = !dst.Member() && (entry.former || dst.formerGuild);
        int const scope = status ? entry.scope : dst.Member() ? 2 : former ? 1 : 0;
        Role const* role = dst.Member() ? dst.terms.front().role : nullptr;

        if (inspect)
        {
            if (!scope)
                continue;
            int level = dst.disclosure;
            if (!status && former)
            {
                Affiliation const& src = observer.at(id);
                bool const peer = entry.former && (org.secret ? dst.canRecall :
                    std::ranges::any_of(src.terms, [now](Appointment const& term) { return term.CanLearn(now); }));
                bool const guildPeer = dst.formerGuild && (org.secret ? dst.canRecallGuild :
                    std::ranges::any_of(src.terms, [now](Appointment const& term) { return term.guild && term.CanLearn(now); }));
                if (!peer && !guildPeer)
                    continue;
                level = 2;
            }
            else if (scope == 3 && !org.secret)
                level = 4;
            else if (scope >= 2)
            {
                Standing const& permit = Entry(viewer, id);
                if (permit.knowledge == 2 && Active(permit.knowledgeExpires, now))
                    level = 4;
            }
            if (level < 2)
                continue;

            // Only project permitted fields. In particular, never attach the
            // internal organization key, rating or the viewer's unlock dates.
            Row visible;
            visible.orgName = org.name;
            visible.title = !status && former ? "Бывший участник" : "Участник";
            if (level >= 3)
            {
                if (status)
                    visible.title = entry.title;
                else if (Role const* allowed = dst.visibleRole ? dst.visibleRole : role)
                    visible.title = allowed->name;
            }
            if (status && level == 4)
                visible.story = entry.story;
            result.push_back(std::move(visible));
            continue;
        }

        Row row;
        Rate(entry, org, dst, row, now);
        if (view == View::Self)
        {
            bool const personal = (entry.knowledge == 1 || entry.knowledge == 2) && Active(entry.knowledgeExpires, now);
            if (org.secret && !dst.Member() && !personal)
                continue;
            if (!status && !dst.Member() && !former && !row.rating)
            {
                if (!personal && !dst.knownOrganization)
                    continue;
                Row knowledge;
                knowledge.org = id;
                knowledge.orgName = org.name;
                knowledge.source = "knowledge";
                result.push_back(std::move(knowledge));
                continue;
            }
        }
        row.org = id;
        row.orgName = org.name;
        row.member = dst.Member();
        row.former = former;
        row.scope = scope;
        if (role)
            row.roleName = role->name;
        if (status)
        {
            row.title = entry.title;
            row.story = entry.story;
            row.expires = entry.expires;
        }
        else if (row.member)
            row.title = role ? role->name : "Участник";
        else if (former)
            row.title = "Бывший участник";
        result.push_back(std::move(row));
    }
    return result;
}
}
