#include "RpsReputationCatalog.h"
#include "catch2/catch_test_macros.hpp"
#include <limits>

namespace
{
using namespace RpsReputation;

std::string const Kingdom = R"({
    "id":"king","name":"Штормград","parent":"","secret":false,"base":8,"since":10,
    "guild":"Двор","guildId":"18446744073709551615","guildInstance":"300",
    "roles":[{"id":"advisor","name":"Советник","rank":"Ранг 0","rankId":0,"rankInstance":"121","since":22}]
})";
std::string const Secret = R"({
    "id":"si","name":"ШРУ","parent":"king","secret":true,"base":0,"since":28,
    "guild":"","guildId":"","guildInstance":"",
    "roles":[{"id":"agent","name":"Агент","rank":"","rankId":null,"rankInstance":"","since":29}]
})";
std::string const Branch = R"({
    "id":"port","name":"Порт","parent":"si","secret":false,"base":0,"since":42,
    "guild":"","guildId":"","guildInstance":"",
    "roles":[{"id":"spy","name":"Разведчик","rank":"","rankId":null,"rankInstance":"","since":43}]
})";
std::string const Outbound = R"({
    "id":"intel","from":"port","to":"king","who":"spy","whom":"advisor",
    "wait":14,"known":7,"clock":1,"targetClock":0,"level":3,"base":0,"enabled":true,"credit":false,"since":46
})";
std::string const Internal = R"({
    "id":"inside","from":"port","to":"port","who":"spy","whom":"*",
    "wait":0,"known":36500,"clock":0,"targetClock":1,"level":4,"base":0,"enabled":true,"credit":true,"since":40
})";

std::string Example(std::string const& rules = Outbound)
{
    return R"({"nodes":[)" + Branch + "," + Secret + "," + Kingdom + R"(],"rules":[)" + rules + "]}";
}

std::string Replace(std::string value, std::string_view old, std::string_view replacement)
{
    auto pos = value.find(old);
    REQUIRE(pos != std::string::npos);
    value.replace(pos, old.size(), replacement);
    return value;
}

void Reject(std::string_view json)
{
    Catalog old;
    old.revision = 42;
    old.nodes["untouched"].name = "Current";
    REQUIRE_FALSE(ParseCatalog(json, 43, old));
    REQUIRE(old.revision == 42);
    REQUIRE(old.nodes.size() == 1);
    REQUIRE(old.nodes.at("untouched").name == "Current");
    REQUIRE(old.rules.empty());
}

TEST_CASE("Published reputation data preserves activation, role scopes and guild identities", "[reputation][catalog]")
{
    Catalog catalog;
    REQUIRE(ParseCatalog(Example(Outbound + "," + Internal), 12, catalog));
    REQUIRE(catalog.revision == 12);
    REQUIRE(catalog.nodes.size() == 3);
    REQUIRE(catalog.nodes.at("si").secret);
    REQUIRE(catalog.nodes.at("port").secret);
    REQUIRE(catalog.nodes.at("port").roles.at("spy").rankId == -1);
    auto const& king = catalog.nodes.at("king");
    REQUIRE_FALSE(king.secret);
    REQUIRE(king.since == 10);
    REQUIRE(king.guildId == std::numeric_limits<uint64>::max());
    REQUIRE(king.guildInstance == 300);
    auto const& advisor = king.roles.at("advisor");
    REQUIRE(advisor.rankId == 0);
    REQUIRE(advisor.rankInstance == 121);
    REQUIRE(advisor.since == 22);
    REQUIRE(catalog.rules.size() == 2);
    REQUIRE(catalog.rules[0].since == 46);
    REQUIRE(catalog.rules[0].wait == 14);
    REQUIRE(catalog.rules[0].known == 7);
    REQUIRE(catalog.rules[0].clock == 1);
    REQUIRE(catalog.rules[0].targetClock == 0);
    REQUIRE(catalog.rules[1].credit);
    REQUIRE_FALSE(ParseCatalog(Example(), 0, catalog));
    REQUIRE(catalog.revision == 12);
    REQUIRE(ParseCatalog(Example(""), 13, catalog));
    REQUIRE(catalog.rules.empty());
}

TEST_CASE("A full reputation tree inherits secrecy up to the last ancestor without truncating staff views", "[reputation][catalog]")
{
    // Send leaves first so the parser cannot rely on an earlier parent row.
    std::string nodes;
    for (unsigned i = 0; i < 1022; ++i)
    {
        std::string parent = i == 1021 ? "si" : "n" + std::to_string(i + 1);
        nodes += R"({"id":"n)" + std::to_string(i) + R"(","name":"Office","parent":")" + parent +
            R"(","secret":false,"base":0,"since":42,"guild":"","guildId":"","guildInstance":"",)"
            R"("roles":[{"id":"spy","name":"Agent","rank":"","rankId":null,"rankInstance":"","since":43}]},)";
    }
    std::string json = R"({"nodes":[)" + nodes + Secret + "," + Kingdom + R"(],"rules":[]})";
    Catalog catalog;
    REQUIRE(ParseCatalog(json, 1, catalog));
    REQUIRE(catalog.nodes.size() == 1024);
    CHECK(catalog.nodes.at("n0").secret);
    auto staff = Evaluate(catalog, {}, {}, View::Staff, 100);
    REQUIRE(staff.size() == 1);
    CHECK(staff.front().org == "king");
    CHECK(Evaluate(catalog, {}, {}, View::SecretStaff, 100).size() == 1024);
    CHECK(Evaluate(catalog, {}, {}, View::Self, 100).empty());

    auto open = Replace(json, R"("secret":true)", R"("secret":false)");
    REQUIRE(ParseCatalog(open, 2, catalog));
    CHECK(Evaluate(catalog, {}, {}, View::Staff, 100).size() == 1024);

    // A separate sibling exceeds the node count without extending the chain.
    Reject(Replace(json, Kingdom, Kingdom + "," + Branch));
    Reject(Replace(json, R"("parent":"")", R"("parent":"n0")"));
    Reject(Replace(json, R"("parent":"")", R"("parent":"king")"));
}

TEST_CASE("A full reputation catalog uses the final rule and rejects rule 8193", "[reputation][catalog]")
{
    auto rule = [](unsigned wait)
    {
        std::string days = std::to_string(wait);
        return R"({"id":"r)" + days + R"(","from":"port","to":"king","who":"spy","whom":"advisor","wait":)" +
            days + R"(,"known":0,"clock":0,"targetClock":0,"level":1,"base":0,"enabled":true,"credit":false,"since":46})";
    };
    std::string rules;
    for (unsigned wait = 8191; wait > 0; --wait)
        rules += rule(wait) + ",";
    rules += rule(0); // Only this last rule can apply before the first full day.

    Catalog catalog;
    REQUIRE(ParseCatalog(Example(rules), 1, catalog));
    REQUIRE(catalog.rules.size() == 8192);
    Profile target;
    auto& member = target.entries["port"];
    member.role = "spy";
    member.joinedAt = member.roleSince = 50;
    auto rows = Evaluate(catalog, {}, target, View::Self, 100);
    REQUIRE(rows.size() == 2);
    CHECK(rows.front().org == "king");
    CHECK(rows.front().source == "knowledge");
    Reject(Example(rules + "," + rule(8192)));
}

TEST_CASE("Manual observer clearance is optional, strictly boolean and scoped to one role", "[reputation][catalog]")
{
    Catalog catalog;
    auto flag = [](std::string const& value)
    {
        return Replace(Example(), R"("since":43)", R"("since":43,"manualOnly":)" + value);
    };
    REQUIRE(ParseCatalog(Example(), 1, catalog));
    CHECK_FALSE(catalog.nodes.at("port").roles.at("spy").manualOnly);
    CHECK(catalog.nodes.at("port").roles.at("spy").knowledgeSince == 0);
    REQUIRE(ParseCatalog(flag("true"), 2, catalog));
    CHECK(catalog.nodes.at("port").roles.at("spy").manualOnly);
    CHECK_FALSE(catalog.nodes.at("si").roles.at("agent").manualOnly);
    REQUIRE(ParseCatalog(flag("false"), 3, catalog));
    CHECK_FALSE(catalog.nodes.at("port").roles.at("spy").manualOnly);
    REQUIRE(ParseCatalog(flag(R"(false,"knowledgeSince":63)"), 4, catalog));
    CHECK(catalog.nodes.at("port").roles.at("spy").knowledgeSince == 63);
    REQUIRE(ParseCatalog(Replace(Example(), R"("since":43)", R"("since":43,"knowledgeSince":71)"), 5, catalog));
    CHECK(catalog.nodes.at("port").roles.at("spy").knowledgeSince == 71);
    for (auto value : {"0", "1", "null", R"("true")", R"(false,"manualOnly":true)", R"(true,"extra":false)"})
        Reject(flag(value));
    Reject(Replace(Example(), R"("since":42)", R"("since":42,"manualOnly":true)"));
    Reject(flag(R"(true,"knowledgeSince":63)"));
    Reject(flag(R"(false,"knowledgeSince":63,"knowledgeSince":64)"));
    for (auto value : {"0", "-1", "null", R"("123")", "253402300800", "1.5"})
        Reject(flag(std::string(R"(false,"knowledgeSince":)") + value));
}

TEST_CASE("Malformed, unverified and ambiguous catalogs leave the prior revision intact", "[reputation][catalog]")
{
    for (auto input : {"", "null", "[]", "{}", "{invalid", R"({"nodes":[],"rules":[]})", R"({"nodes":[null],"rules":[]})"})
        Reject(input);
    Reject(Example() + '\0' + "ignored");
    Reject(Example() + std::string(4 * 1024 * 1024, ' '));
    Reject(Replace(Example(), R"("nodes":)", R"("nodes":[],"nodes":)"));
    Reject(Replace(Example(), R"("parent":"si")", R"("parent":"si","x":11)"));
    Reject(Replace(Example(), R"("parent":"si")", R"("parent":"missing")"));
    Reject(Replace(Example(), R"("parent":"king")", R"("parent":"port")"));
    Reject(Replace(Example(), R"("id":"port")", R"("id":"si")"));
    Reject(Replace(Example(), R"("id":"port")", R"("id":"in valid")"));
    Reject(Replace(Example(), R"("id":"spy")", R"("id":"*")"));
    Reject(Replace(Example(), R"("since":42)", R"("since":253402300800)"));
    Reject(Replace(Example(), R"("since":43)", R"("since":0)"));
    Reject(Replace(Example(), R"(,"since":46)", ""));
    Reject(Replace(Example(), R"("secret":false)", R"("secret":0)"));
    Reject(Replace(Example(), R"("since":43})", R"("since":43},{"id":"spy2","name":" разведчик ","rank":"","rankId":null,"rankInstance":"","since":43})"));
    Reject(Replace(Example(), R"("since":43})", R"("since":43},{"id":"spy","name":"Другой","rank":"","rankId":null,"rankInstance":"","since":43})"));
    Reject(Replace(Example(), R"("name":"Порт","parent":"si")", R"("name":"шру","parent":"king")"));
}

TEST_CASE("Reputation catalog accepts readable Unicode but not markup and invalid encodings", "[reputation][catalog]")
{
    Catalog catalog;
    std::string name;
    for (int i = 0; i < 70; ++i)
        name += "Я";
    REQUIRE(ParseCatalog(Replace(Example(), "Порт", name), 1, catalog));
    Reject(Replace(Example(), "Порт", name + "Я"));
    for (auto label : {"", " ", "|T123|t", "test<>", "\\u0000", "\\u0080", "\\ud800", "\xC0\xAF"})
        Reject(Replace(Example(), "Порт", label));
}

TEST_CASE("Guild and rank bindings require complete canonical identifiers", "[reputation][catalog]")
{
    for (auto id : {"0", "-1", "01", " 12", "42 ", "121.0", "7x", "18446744073709551616"})
        Reject(Replace(Example(), "18446744073709551615", id));
    Reject(Replace(Example(), R"("guildInstance":"300")", R"("guildInstance":300)"));
    Reject(Replace(Example(), R"("guildInstance":"300")", R"("guildInstance":"")"));
    Reject(Replace(Example(), R"("guildId":"")", R"("guildId":"10")"));
    Reject(Replace(Example(), R"("rankId":0)", R"("rankId":256)"));
    Reject(Replace(Example(), R"("rankId":null)", R"("rankId":0)"));
    Reject(Replace(Example(), R"("rankInstance":"121")", R"("rankInstance":"")"));
    Reject(Replace(Example(), R"("rankInstance":"")", R"("rankInstance":"121")"));
}

TEST_CASE("Reputation rules validate both endpoints, conditions and inherited secrecy", "[reputation][catalog]")
{
    std::string inbound = Replace(Internal, R"("from":"port")", R"("from":"king")");
    inbound = Replace(inbound, R"("who":"spy")", R"("who":"advisor")");
    Reject(Example(inbound));
    Reject(Example(Replace(Internal, R"("who":"spy")", R"("who":"*")")));
    Reject(Example(Replace(Outbound, R"("base":0)", R"("base":4)")));
    Reject(Example(Replace(Outbound, R"("known":7)", R"("known":36501)")));
    Reject(Example(Replace(Outbound, R"("wait":14)", R"("wait":1.0)")));
    Reject(Example(Replace(Outbound, R"("clock":1)", R"("clock":2)")));
    Reject(Example(Replace(Outbound, R"("level":3)", R"("level":0)")));
    Reject(Example(Replace(Outbound, R"("whom":"advisor")", R"("whom":"spy")")));
    Reject(Example(Outbound + "," + Outbound));
    std::string next = Replace(Outbound, "intel", "tier2");
    Reject(Example(Outbound + "," + next));
    Catalog catalog;
    REQUIRE(ParseCatalog(Example(Outbound + "," + Replace(next, R"("wait":14)", R"("wait":30)")), 2, catalog));
    std::string disabled = Replace(inbound, R"("enabled":true)", R"("enabled":false)");
    REQUIRE(ParseCatalog(Example(disabled), 3, catalog));
    REQUIRE_FALSE(catalog.rules[0].enabled);
    Reject(Example(Replace(disabled, "advisor", "missing")));
}
}
