#include "RpsReputationPolicy.h"

#include "catch2/catch_test_macros.hpp"
#include <algorithm>
#include <chrono>

namespace
{
using namespace RpsReputation;

constexpr uint64 Day = 86400;
constexpr uint64 Start = 1800000000;
constexpr uint64 Now = Start + 90 * Day;

uint64 Noon(int y, unsigned m, unsigned d)
{
    using namespace std::chrono;
    return duration_cast<seconds>((sys_days{year{y} / m / d} + hours{12}).time_since_epoch()).count();
}

Organization Org(std::string const& id, uint64 guild = 0)
{
    Organization org;
    org.id = id;
    org.name = id + " office";
    org.guildId = guild;
    org.guildInstance = guild ? guild + 100 : 0;
    org.since = Start;
    org.base = 6;
    org.roles["agent"] = { "agent", "Field agent", 2, 20, Start };
    org.roles["chief"] = { "chief", "Chief", 1, 10, Start };
    return org;
}

Rule Link(std::string const& from, std::string const& to, int level = 3)
{
    Rule link;
    link.from = from;
    link.to = to;
    link.who = link.whom = "agent";
    link.level = level;
    link.since = Start;
    return link;
}

Standing Agent()
{
    Standing entry;
    entry.role = "agent";
    entry.roleSince = entry.joinedAt = Start;
    return entry;
}

struct Scene
{
    Catalog catalog;
    Profile viewer, target;

    Scene()
    {
        catalog.nodes["A"] = Org("A", 7);
        viewer.guid = 1;
        viewer.entries["A"] = Agent();
        target.guid = 2;
        target.service.push_back({ 7, 107, 20, 2, Start, Start, 0 });
    }

    std::vector<Row> Inspect(uint64 now = Now) const
    {
        return Evaluate(catalog, viewer, target, View::Inspect, now);
    }

    Row Staff(std::string const& org, uint64 now = Now) const
    {
        auto rows = Evaluate(catalog, viewer, target, View::SecretStaff, now);
        auto it = std::ranges::find(rows, org, &Row::org);
        REQUIRE(it != rows.end());
        return *it;
    }
};

TEST_CASE("Former member threshold is strictly beyond a calendar month in UTC", "[reputation]")
{
    auto verify = [](uint64 start, uint64 end)
    {
        CHECK_FALSE(LongerThanMonth(start, end - 1));
        CHECK_FALSE(LongerThanMonth(start, end));
        CHECK(LongerThanMonth(start, end + 1));
    };
    verify(Noon(2027, 1, 31), Noon(2027, 2, 28));
    verify(Noon(2028, 1, 31), Noon(2028, 2, 29));
    verify(Noon(2026, 12, 31), Noon(2027, 1, 31));
    verify(Noon(2027, 4, 17), Noon(2027, 5, 17));
    CHECK_FALSE(LongerThanMonth(0, Now));
    CHECK_FALSE(LongerThanMonth(Now, Start));
}

TEST_CASE_METHOD(Scene, "Both eligibility clocks must mature under one active rule", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    REQUIRE(Inspect().empty());
    auto& link = catalog.rules.emplace_back(Link("A", "A"));
    link.clock = 1;
    link.wait = 14;
    link.known = 7;
    viewer.entries["A"].roleSince = Start + 2 * Day;
    target.service[0].joinedAt = Start + 10 * Day;
    target.service[0].rankSince = Start + 15 * Day;
    CHECK(Inspect(Start + 17 * Day - 1).empty());
    auto rows = Inspect(Start + 17 * Day);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].title == "Field agent");
    link.targetClock = 1;
    CHECK(Inspect(Start + 22 * Day - 1).empty());
    CHECK(Inspect(Start + 22 * Day).size() == 1);
    link.since = Now;
    CHECK(Inspect().empty());
    link.credit = true;
    CHECK(Inspect(Now - 1).empty());
    CHECK(Inspect().size() == 1);
    link.enabled = false;
    CHECK(Inspect().empty());
}

TEST_CASE_METHOD(Scene, "Ranks, guild instances and distinct role sources never lend each other tenure", "[reputation]")
{
    auto& link = catalog.rules.emplace_back(Link("A", "A"));
    link.wait = link.known = 7;
    viewer.entries["A"].role = "chief";
    viewer.service.push_back({ 7, 107, 20, 2, Now - Day, Now - Day, 0 });
    CHECK(Inspect().empty());
    viewer.service.front().joinedAt = Start;
    CHECK(Inspect().size() == 1);
    link.clock = 1;
    CHECK(Inspect().empty());
    viewer.service.front().rankSince = Start;
    CHECK(Inspect().size() == 1);
    target.service.front().rankInstance = 21;
    CHECK(Inspect().empty());
    target.service.front().rankInstance = 20;
    target.service.front().guildInstance = 108;
    CHECK(Inspect().empty());
    CHECK_FALSE(Staff("A").member);
    target.service.front().guildInstance = 107;
    target.service.front().rankSince = 0;
    CHECK(Inspect().empty());
    target.service.front().rankSince = Start;
    catalog.nodes["A"].since = Now - Day;
    CHECK(Inspect().empty());
}

TEST_CASE_METHOD(Scene, "Role and text disclosure is capped by the active grant", "[reputation]")
{
    auto& status = target.entries["A"];
    status.hasStatus = true;
    status.title = "Ambassador";
    status.story = "Official visit";
    status.scope = 2;
    status.manual = 8;
    auto& link = catalog.rules.emplace_back(Link("A", "A", 1));
    CHECK(Inspect().empty());
    link.level = 2;
    auto rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == "Участник");
    CHECK(rows.front().story.empty());
    CHECK(rows.front().org.empty());
    CHECK(rows.front().source.empty());
    CHECK(rows.front().roleName.empty());
    CHECK_FALSE(rows.front().member);
    CHECK(rows.front().rating == 0);
    link.level = 3;
    rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == status.title);
    CHECK(rows.front().story.empty());
    catalog.rules.push_back(Link("A", "A", 4));
    rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().story == status.story);
    status.scope = 0;
    CHECK(Inspect().empty());
    status.expires = Now;
    rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == "Field agent");
    CHECK(rows.front().story.empty());
}

TEST_CASE_METHOD(Scene, "No inbound mass recognition or implicit clearance in a classified organization", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    catalog.nodes["B"] = Org("B");
    viewer.entries.clear();
    viewer.entries["B"] = Agent();
    catalog.rules.push_back(Link("B", "A", 4));
    auto& status = target.entries["A"];
    status.scope = 3; // A formerly public status after a classification change.
    status.hasStatus = true;
    status.title = "Ambassador";
    CHECK(Inspect().empty());
    auto& permit = viewer.entries["A"];
    permit.manual = 8;
    permit.knowledge = 1;
    CHECK(Inspect().empty());
    permit.knowledge = 2;
    permit.knowledgeExpires = Now;
    CHECK(Inspect(Now - 1).size() == 1);
    CHECK(Inspect().empty());
    status.scope = 1;
    CHECK(Inspect(Now - 1).empty());
    viewer.entries["A"] = Agent();
    catalog.rules.push_back(Link("A", "A"));
    catalog.rules.back().who = "*";
    CHECK(Inspect().empty());
    catalog.rules.back().who = "agent";
    CHECK(Inspect().size() == 1);
    auto rows = Evaluate(catalog, viewer, target, View::Staff, Now);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().org == "B");
    CHECK(Evaluate(catalog, viewer, target, View::SecretStaff, Now).size() == 2);
}

TEST_CASE_METHOD(Scene, "All appointed roles in a secret organization may recognize a public one", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    catalog.nodes["B"] = Org("B");
    target.entries["B"] = Agent();
    auto& link = catalog.rules.emplace_back(Link("A", "B"));
    link.who = "*";
    link.wait = 7;
    CHECK(Inspect(Start + 7 * Day - 1).empty());
    auto rows = Inspect(Start + 7 * Day);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().orgName == "B office");
    CHECK(rows.front().title == "Field agent");
    viewer.entries["A"].role = "chief";
    CHECK(Inspect().size() == 1);
    CHECK(Evaluate(catalog, target, viewer, View::Inspect, Now).empty());
    viewer.entries.clear();
    CHECK(Inspect().empty());
    viewer.entries["A"] = Agent();
    catalog.nodes["B"].secret = true;
    CHECK(Inspect().empty());
}

TEST_CASE_METHOD(Scene, "A manual-only appointment never unlocks knowledge through tenure or a wildcard", "[reputation]")
{
    uint64 const later = Start + 3653 * Day;
    catalog.nodes["A"].roles.at("agent").manualOnly = true;
    catalog.nodes["B"] = Org("B");
    target.entries["B"] = Agent();
    catalog.rules = { Link("A", "A"), Link("A", "B") };
    auto& outgoing = catalog.rules.back();
    outgoing.who = "*";
    outgoing.wait = 7;
    outgoing.credit = true;
    outgoing.base = 5;
    CHECK(Inspect(later).empty());
    auto sheet = Evaluate(catalog, viewer, viewer, View::Self, later);
    REQUIRE(sheet.size() == 1);
    CHECK(sheet.front().member);
    CHECK(sheet.front().rating == 6);
    CHECK(sheet.front().roleName == "Field agent");
    outgoing.base = 0;
    outgoing.level = 1;
    CHECK(Evaluate(catalog, viewer, viewer, View::Self, later).size() == 1);

    // Another appointment can independently authorize the observer. The
    // restricted role on the target remains recognizable to a supervisor.
    viewer.service.push_back({ 7, 107, 10, 1, Start, Start, 0 });
    catalog.rules.front().who = "chief";
    auto rows = Inspect(later);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == "Field agent");
    CHECK(Evaluate(catalog, viewer, viewer, View::Self, later).size() == 2);
    viewer.service.front().leftAt = later;
    CHECK(Inspect(later).empty());
}

TEST_CASE_METHOD(Scene, "Lifting a restriction starts only the observer clock even with service credit", "[reputation]")
{
    auto& role = catalog.nodes["A"].roles.at("agent");
    role.knowledgeSince = Now;
    auto& link = catalog.rules.emplace_back(Link("A", "A"));
    link.wait = 7;
    link.known = 30;
    link.targetClock = 1;
    for (bool guild : {false, true})
    {
        if (guild)
        {
            viewer.entries.clear();
            viewer.service = target.service;
        }
        for (int clock : {0, 1})
        {
            link.clock = clock;
            for (bool credit : {false, true})
            {
                link.credit = credit;
                CHECK(Inspect(Now - 1).empty());
                CHECK(Inspect(Now + 7 * Day - 1).empty());
                CHECK(Inspect(Now + 7 * Day).size() == 1);
            }
        }
    }
    // A later actual appointment still starts its own full delay.
    viewer.service.front().rankSince = Now + Day;
    CHECK(Inspect(Now + 8 * Day - 1).empty());
    CHECK(Inspect(Now + 8 * Day).size() == 1);
}

TEST_CASE_METHOD(Scene, "A restricted observer only recognizes secret colleagues with an active personal grant", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    catalog.nodes["A"].roles.at("agent").manualOnly = true;
    catalog.rules.push_back(Link("A", "A"));
    auto& permit = viewer.entries["A"];
    CHECK(Inspect().empty());
    permit.knowledge = 1;
    CHECK(Inspect().empty());
    permit.knowledge = 2;
    permit.knowledgeExpires = Now;
    CHECK(Inspect(Now - 1).size() == 1);
    CHECK(Inspect().empty());
    permit.knowledgeExpires = 0;
    target.masked = true;
    CHECK(Inspect().empty());
    target.masked = false;
    auto& status = target.entries["A"];
    status.hasStatus = true;
    status.scope = 0;
    CHECK(Inspect().empty());
    status.scope = 1;
    CHECK(Inspect().empty());
    status.scope = 2;
    CHECK(Inspect().size() == 1);
    permit.knowledge = 0;
    CHECK(Inspect().empty());
    catalog.nodes["A"].secret = false;
    status.scope = 3;
    CHECK(Inspect().size() == 1);
}

TEST_CASE_METHOD(Scene, "A restricted observer cannot recall former members through an implicit membership grant", "[reputation]")
{
    catalog.nodes["A"].roles.at("agent").manualOnly = true;
    target.service[0].leftAt = Now;
    viewer.service.push_back({ 7, 107, 20, 2, Start, Start, 0 });
    auto& rule = catalog.rules.emplace_back(Link("A", "A"));
    rule.whom = "*";
    for (bool secret : {false, true})
    {
        catalog.nodes["A"].secret = secret;
        CHECK(Inspect().empty());
        target.entries["A"].former = true;
        CHECK(Inspect().empty());
        target.entries["A"].former = false;
    }
    viewer.entries["A"].role = "chief";
    rule.who = "chief";
    CHECK(Inspect().empty());
    viewer.service[0].rankId = 1;
    viewer.service[0].rankInstance = 10;
    CHECK(Inspect().size() == 1);
}

TEST_CASE_METHOD(Scene, "Relationships do not propagate, mirror, or bypass a local restriction", "[reputation]")
{
    catalog.nodes["B"] = Org("B");
    catalog.nodes["C"] = Org("C");
    catalog.nodes["A"].parent = "B";
    viewer.entries.clear();
    viewer.entries["C"] = Agent();
    catalog.rules = { Link("C", "B"), Link("B", "A"), Link("A", "C") };
    CHECK(Inspect().empty());
    catalog.rules.push_back(Link("C", "A"));
    CHECK(Inspect().size() == 1);
    target.entries["A"].hasStatus = true;
    target.entries["A"].title = "Internal";
    target.entries["A"].scope = 1;
    CHECK(Inspect().empty());
    target.entries["A"].scope = 3;
    viewer.entries.clear();
    CHECK(Inspect().size() == 1);
}

TEST_CASE_METHOD(Scene, "Direct ratings survive a short term and remote ratings need a real source", "[reputation]")
{
    catalog.nodes["B"] = Org("B");
    auto& link = catalog.rules.emplace_back(Link("A", "B"));
    link.wait = 1;
    link.known = 200;
    link.base = 5;
    CHECK(Staff("B", Start).rating == 0);
    CHECK(Staff("B", Start + Day).source == "relation");
    auto& entry = target.entries["B"];
    entry = Agent();
    CHECK(Staff("B").rating == 6);
    entry.game = 7;
    entry.manual = 1;
    entry.manualExpires = Now;
    auto row = Staff("B", Now - 1);
    CHECK(row.source == "manual");
    CHECK(row.automatic == 6);
    CHECK(row.rating == 1);
    CHECK(Staff("B").rating == 7);
    entry.role.clear();
    target.service.front().leftAt = Start + 14 * Day;
    CHECK(Staff("B").rating == 7);
    CHECK(Staff("B").automatic == 0);
    CHECK(Staff("A").rating == 0);
    CHECK_FALSE(Staff("A").former);
}

TEST_CASE_METHOD(Scene, "Leaving revokes a bound title and only real colleagues remember long service", "[reputation]")
{
    auto& entry = target.entries["A"];
    entry.hasStatus = true;
    entry.boundJoinedAt = Start;
    entry.boundGuildInstance = 107;
    entry.title = "Officer";
    entry.scope = 3;
    CHECK(HasCurrentStatus(entry, catalog.nodes.at("A"), target, Now));
    target.service.front().leftAt = Start + 45 * Day;
    CHECK(Staff("A").former);
    CHECK(Inspect().empty()); // Direct RP member, not the same guild.
    viewer.entries.clear();
    viewer.service.push_back({ 7, 107, 10, 1, Start, Start, 0 });
    auto rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == "Бывший участник");
    catalog.nodes["A"].secret = true;
    CHECK(Inspect().empty());
    auto& recall = catalog.rules.emplace_back(Link("A", "A"));
    recall.who = "chief";
    recall.whom = "*";
    CHECK(Inspect().size() == 1);
    target.service.push_back({ 7, 107, 20, 2, Now - 3 * Day, Now - 3 * Day, 0 });
    CHECK_FALSE(HasCurrentStatus(entry, catalog.nodes.at("A"), target, Now));
    CHECK_FALSE(Staff("A").former);
    CHECK(Staff("A").title == "Field agent");
    target.service.back().leftAt = Now;
    CHECK(Staff("A").former);
}

TEST_CASE_METHOD(Scene, "A guild appointment cannot be exposed via a parallel direct role", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    Standing& entry = target.entries["A"];
    entry = Agent();
    entry.hasStatus = true;
    entry.boundGuildInstance = 107;
    entry.boundJoinedAt = Start;
    entry.title = "Restricted officer";
    entry.scope = 2;
    target.service.front().rankId = 1;
    target.service.front().rankInstance = 10;
    auto& link = catalog.rules.emplace_back(Link("A", "A"));
    CHECK(Inspect().empty());
    link.whom = "chief";
    auto rows = Inspect();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().title == entry.title);

    entry.role.clear();
    target.service.front().leftAt = Start + 46 * Day;
    viewer.service.push_back({ 7, 107, 10, 1, Start, Start, 0 });
    link.whom = "*";
    CHECK(Inspect().empty()); // The viewer's eligible agent role is not the guild rank.
    link.who = "chief";
    CHECK(Inspect().size() == 1);
}

TEST_CASE_METHOD(Scene, "A self sheet cannot reveal a secret organization through a personal rating alone", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    target.service.clear();
    target.entries["A"].manual = 8;
    CHECK(Evaluate(catalog, target, target, View::Self, Now).empty());
    target.entries["A"].knowledge = 1;
    target.entries["A"].knowledgeExpires = Now + 1;
    auto rows = Evaluate(catalog, target, target, View::Self, Now);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().rating == 8);
    CHECK_FALSE(rows.front().member);
    CHECK(Evaluate(catalog, target, target, View::Self, Now + 1).empty());
}

TEST_CASE_METHOD(Scene, "Same-second guild rejoin does not revive a previous title", "[reputation]")
{
    Standing& entry = target.entries["A"];
    entry.hasStatus = true;
    entry.boundGuildInstance = 107;
    entry.boundJoinedAt = Start;
    entry.boundMembershipId = 41;
    entry.title = "Old post";
    entry.scope = 3;
    target.service[0].membershipId = 41;
    CHECK(Inspect().size() == 1);
    target.service[0].leftAt = Start;
    target.service.push_back({ 7, 107, 20, 2, Start, Start, 0, 42 });
    CHECK(Inspect().empty());
    CHECK(Staff("A").title == "Field agent");
    entry.boundMembershipId = 42;
    CHECK(Inspect().size() == 1);
}

TEST_CASE_METHOD(Scene, "A target's mask overrides every inspection grant until its expiration", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    catalog.nodes["B"] = Org("B");
    catalog.rules.push_back(Link("A", "A"));
    viewer.entries["A"].knowledge = 2;
    target.entries["B"].hasStatus = true;
    target.entries["B"].scope = 3;
    target.entries["B"].title = "Ambassador";
    REQUIRE(Inspect().size() == 2);
    target.masked = true;
    CHECK(Inspect().empty());
    CHECK(Evaluate(catalog, target, target, View::Self, Now).size() == 2);
    CHECK(Evaluate(catalog, viewer, target, View::Staff, Now).size() == 1);
    CHECK(Evaluate(catalog, viewer, target, View::SecretStaff, Now).size() == 2);
    target.maskExpires = Now;
    CHECK(Inspect(Now - 1).empty());
    CHECK(Inspect().size() == 2);
    target.masked = false;
    viewer.masked = true;
    CHECK(Inspect(Now - 1).size() == 2);
}

TEST_CASE_METHOD(Scene, "Active personal knowledge reveals only an organization name on a blank sheet", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    viewer.entries.clear();
    Standing& entry = viewer.entries["A"];
    entry.knowledgeExpires = Now;
    entry.hasStatus = true;
    entry.title = "Old title";
    entry.story = "Expired";
    entry.expires = Start;
    for (int level : {1, 2})
    {
        entry.knowledge = level;
        auto rows = Evaluate(catalog, viewer, viewer, View::Self, Now - 1);
        REQUIRE(rows.size() == 1);
        auto const& row = rows.front();
        CHECK(row.org == "A");
        CHECK(row.orgName == "A office");
        CHECK(row.source == "knowledge");
        CHECK(row.title.empty());
        CHECK(row.story.empty());
        CHECK(row.roleName.empty());
        CHECK_FALSE(row.member);
        CHECK_FALSE(row.former);
        CHECK(row.scope == 0);
        CHECK(row.rating == 0);
        CHECK(row.automatic == 0);
        CHECK(row.expires == 0);
        CHECK(Inspect(Now - 1).size() == size_t(level - 1));
        CHECK(Evaluate(catalog, viewer, viewer, View::Self, Now).empty());
    }
}

TEST_CASE_METHOD(Scene, "Rules can teach a public organization name independently of target service", "[reputation]")
{
    catalog.nodes["A"].secret = true;
    catalog.nodes["B"] = Org("B");
    target.entries["B"] = Agent();
    auto& link = catalog.rules.emplace_back(Link("A", "B", 1));
    link.wait = 7;
    link.known = 90;
    auto sheet = [&](uint64 now) { return Evaluate(catalog, viewer, viewer, View::Self, now); };
    CHECK(sheet(Start + 7 * Day - 1).size() == 1);
    auto rows = sheet(Start + 7 * Day);
    REQUIRE(rows.size() == 2);
    CHECK(rows.back().org == "B");
    CHECK(rows.back().source == "knowledge");
    CHECK(rows.back().rating == 0);
    CHECK(Inspect().empty());
    link.level = 3;
    CHECK(sheet(Start + 7 * Day).size() == 2);
    CHECK(Inspect(Start + 7 * Day).empty());
    CHECK(Inspect().size() == 1);
    viewer.entries["B"].game = 4;
    rows = sheet(Now);
    REQUIRE(rows.size() == 2);
    CHECK(rows.back().source == "event");
    viewer.entries.erase("B");
    link.enabled = false;
    CHECK(sheet(Now).size() == 1);
    link.enabled = true;
    catalog.nodes["B"].secret = true;
    CHECK(sheet(Now).size() == 1);
    link.to = "A";
    rows = sheet(Now);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().source == "guild");
    viewer.entries.clear();
    CHECK(sheet(Now).empty());
}
}
