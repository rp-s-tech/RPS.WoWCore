#include "RpsReputationState.h"
#include "catch2/catch_test_macros.hpp"

#include <algorithm>
#include <limits>

namespace
{
using namespace RpsReputation;

constexpr uint64 Start = 1800000000;
constexpr uint64 Day = 86400;

std::string Envelope(std::string const& op, std::string const& fields, uint32 revision = 0)
{
    return R"({"requestId":"gm:1-)" + std::to_string(revision) + R"(","targetGuid":"43","org":"guard","revision":)"
        + std::to_string(revision) + R"(,"catalogRevision":8,"op":")" + op + R"(","reason":"Основание")"
        + (fields.empty() ? "" : "," + fields) + "}";
}

Command Decode(std::string_view wire)
{
    Command cmd;
    REQUIRE(DecodeCommand(wire, cmd));
    return cmd;
}

struct CaseFile
{
    Catalog catalog;
    Profile target, observer;
    uint64 now = Start;
    std::string summary;

    CaseFile()
    {
        catalog.revision = 8;
        auto& org = catalog.nodes["guard"];
        org.id = "guard";
        org.name = "Стража";
        org.base = 6;
        org.since = Start;
        org.guildId = 10;
        org.guildInstance = 100;
        org.roles["guard"] = {"guard", "Стражник", 1, 21, Start};
        org.roles["officer"] = {"officer", "Офицер", 2, 22, Start};
        target.guid = 43;
        observer.guid = 17;
    }

    void Change(std::string const& op, std::string const& fields, bool secret = false)
    {
        uint32 const before = target.revision;
        Command cmd = Decode(Envelope(op, fields, before));
        REQUIRE(cmd.Write());
        REQUIRE(cmd.Staff());
        summary.clear();
        REQUIRE(ApplyChange(cmd, catalog, target, secret, now, summary) == "ok");
        REQUIRE(target.revision == before + 1);
        REQUIRE_FALSE(summary.empty());
    }

    void Reject(Command const& cmd, std::string_view reason, bool secret = false)
    {
        std::string const previous = EncodeState(target);
        uint32 const revision = target.revision;
        REQUIRE(ApplyChange(cmd, catalog, target, secret, now, summary) == reason);
        REQUIRE(target.revision == revision);
        REQUIRE(EncodeState(target) == previous);
    }

    Row Staff() const
    {
        auto rows = Evaluate(catalog, observer, target, View::SecretStaff, now);
        REQUIRE(rows.size() == 1);
        return rows.front();
    }

    void Reload()
    {
        // The event revision and the character service intervals are hydrated separately.
        Profile restored;
        restored.guid = target.guid;
        restored.revision = target.revision;
        restored.service = target.service;
        std::string const state = EncodeState(target);
        REQUIRE(DecodeState(state, restored));
        REQUIRE(EncodeState(restored) == state);
        target = std::move(restored);
    }
};

TEST_CASE("Reputation requests distinguish offline staff lookup from self and nearby reads", "[reputation][state]")
{
    auto self = Decode(R"({"op":"self","requestId":"s"})");
    REQUIRE_FALSE(self.Staff());
    REQUIRE_FALSE(self.Write());
    auto inspect = Decode(R"({"op":"inspect","requestId":"i","targetGuid":"18446744073709551615"})");
    CHECK(inspect.target == std::numeric_limits<uint64>::max());
    CHECK_FALSE(inspect.Staff());
    CHECK_FALSE(inspect.Write());
    auto byName = Decode(R"({"op":"case","name":"Аделина","requestId":"a"})");
    CHECK(byName.Staff());
    CHECK_FALSE(byName.Write());
    CHECK(byName.name == "Аделина");
    auto history = Decode(R"({"op":"history","requestId":"older","targetGuid":"43","before":8})");
    CHECK(history.Staff());
    CHECK_FALSE(history.Write());
    CHECK(history.before == 8);
    REQUIRE(DecodeCommand(R"({"op":"self","requestId":"s"})", history));
    CHECK(history.target == 0);
    CHECK(history.before == 0);
    CHECK_FALSE(history.Staff());

    for (auto wire : {
        R"({"op":"self","op":"case","requestId":"x"})",
        R"({"op":"case","requestId":"x","name":"Иван","targetGuid":"43"})",
        R"({"op":"case","requestId":"x","name":" "})",
        R"({"op":"case","requestId":"x","targetGuid":43})",
        R"({"op":"case","requestId":"x","targetGuid":"043"})",
        R"({"op":"case","requestId":"x","targetGuid":"18446744073709551616"})",
        R"({"op":"inspect","requestId":"x","name":"Иван"})",
        R"({"op":"history","requestId":"x","targetGuid":"43","before":-1})",
        R"({"op":"event","requestId":"x","targetGuid":"43","delta":1})",
        R"({"op":"self","requestId":"x y"})",
        R"({"op":"other","requestId":"x"})"})
    {
        INFO(wire);
        Command cmd;
        CHECK_FALSE(DecodeCommand(wire, cmd));
    }
}

TEST_CASE("Reputation writes reject malformed limits and preserve UTF-8 titles", "[reputation][state]")
{
    for (auto const& wire : {
        Envelope("member", R"("role":"*")"),
        Envelope("override", R"("rating":9)"),
        Envelope("override", R"("rating":1,"rating":8)"),
        Envelope("event", R"("delta":0)"),
        Envelope("event", R"("delta":1.0)"),
        Envelope("event", R"("delta":2)"),
        Envelope("knowledge", R"("knowledge":3)"),
        Envelope("mask", ""),
        Envelope("mask", R"("masked":true)"),
        Envelope("mask", R"("masked":"1")"),
        Envelope("mask", R"("masked":1.0)"),
        Envelope("mask", R"("masked":-1)"),
        Envelope("mask", R"("masked":2)"),
        Envelope("mask", R"("masked":1,"expires":4294967296)"),
        Envelope("standing", R"("title":"Title","scope":4,"story":"Text")"),
        Envelope("standing", R"("title":"   ","scope":2,"story":"Text")"),
        Envelope("standing", R"("title":"X","scope":2,"story":"|Tname|t")"),
        Envelope("standing", R"("title":"<script>","scope":2,"story":"Text")"),
        Envelope("standing", R"("title":"X","scope":2,"story":"broken\u0000text")"),
        Envelope("standing", R"("title":"X\u0080","scope":2,"story":"Text")"),
        Envelope("standing", R"("title":"X","scope":2,"story":"Text\u009f")"),
        Envelope("standing", R"("title":"X","scope":2,"story":"\ud800")"),
        Envelope("override", R"("rating":2,"expires":-1)"),
        Envelope("override", R"("rating":true)"),
        Envelope("override", R"("rating":8)", std::numeric_limits<uint32>::max())})
    {
        INFO(wire);
        Command cmd;
        CHECK_FALSE(DecodeCommand(wire, cmd));
    }
    std::string title;
    for (int i = 0; i < 80; ++i)
        title += "Я";
    auto wire = [&](std::string const& value)
    {
        return Envelope("standing", R"("title":")" + value + R"(","story":"","scope":0)");
    };
    CHECK(Decode(wire(title)).title == title);
    CHECK(Decode(wire(R"(Капитан\u00a0Стражи)")).title == "Капитан\u00A0Стражи");
    Command cmd;
    CHECK_FALSE(DecodeCommand(wire(title + "Я"), cmd));
    CHECK_FALSE(DecodeCommand(wire(title) + '\0' + "tail", cmd));
    CHECK_FALSE(DecodeCommand(wire(title) + std::string(8192, ' '), cmd));
}

TEST_CASE("Reputation receipt signatures bind the normalized edit independently of transport order", "[reputation][state]")
{
    Command a = Decode(Envelope("standing", R"("scope":2,"title":"Звание","story":"Глава \"А\"")"));
    Command b = Decode(R"({"org":"guard","reason":"Основание","op":"standing","targetGuid":"43","title":"Звание","story":"Глава \"А\"","requestId":"gm:1-0","catalogRevision":8,"revision":0,"scope":2,"expires":0})");
    std::string signature = a.Signature(17);
    CHECK(signature == R"([17,43,"standing","guard",0,8,"Основание","Звание","Глава \"А\"","",0,2,0,0,0])");
    REQUIRE(signature == b.Signature(17));
    b.requestId = "different-receipt";
    CHECK(signature == b.Signature(17));
    CHECK(signature != b.Signature(18));
    for (auto key : {&Command::op, &Command::org, &Command::reason, &Command::title, &Command::story, &Command::role})
    {
        auto changed = a;
        changed.*key += "x";
        CHECK(signature != changed.Signature(17));
    }
    for (auto key : {&Command::scope, &Command::delta, &Command::knowledge, &Command::rating})
    {
        auto changed = a;
        ++(changed.*key);
        CHECK(signature != changed.Signature(17));
    }
    for (auto key : {&Command::target, &Command::expires})
    {
        auto changed = a;
        ++(changed.*key);
        CHECK(signature != changed.Signature(17));
    }
    for (auto key : {&Command::revision, &Command::catalogRevision})
    {
        auto changed = a;
        ++(changed.*key);
        CHECK(signature != changed.Signature(17));
    }
}

TEST_CASE_METHOD(CaseFile, "Character masks require a valid organization but never create a standing", "[reputation][state]")
{
    auto enable = Decode(Envelope("mask", R"("masked":1)"));
    auto disable = Decode(Envelope("mask", R"("masked":0)"));
    CHECK(enable.Signature(17) != disable.Signature(17));
    auto timed = Decode(Envelope("mask", R"("masked":1,"expires":1800000001)"));
    CHECK(enable.Signature(17) != timed.Signature(17));
    Reject(Decode(Envelope("mask", R"("masked":1,"expires":1800000000)")), "invalid");
    catalog.nodes.at("guard").secret = true;
    Reject(enable, "forbidden");
    Change("mask", R"("masked":1)", true);
    CHECK(summary == "Узнавание при осмотре отключено");
    Reload();
    CHECK(target.entries.empty());
    CHECK(target.masked);
    CHECK(target.maskExpires == 0);
    Reject(disable, "conflict", true);
    Change("mask", R"("masked":0,"expires":1800000001)", true);
    CHECK(summary == "Узнавание при осмотре доступно");
    CHECK_FALSE(target.masked);
    CHECK(target.maskExpires == 0);
    CHECK(EncodeState(target) == "{}");
}

TEST_CASE_METHOD(CaseFile, "Masking one character hides all their public statuses until expiry", "[reputation][state]")
{
    auto& other = catalog.nodes["crown"];
    other.id = "crown";
    other.name = "Королевство";
    other.since = Start;
    Change("standing", R"("title":"Страж","scope":3,"story":"Охрана ворот")");
    target.entries["crown"] = target.entries.at("guard");
    target.entries["crown"].title = "Рыцарь";
    auto const oldSnapshot = EncodeState(target);
    REQUIRE(Evaluate(catalog, observer, target, View::Inspect, now).size() == 2);
    Change("mask", R"("masked":1,"expires":1800000005)");
    Reload();
    CHECK(target.masked);
    CHECK(target.maskExpires == Start + 5);
    CHECK(Evaluate(catalog, observer, target, View::Inspect, Start + 4).empty());
    CHECK(Evaluate(catalog, observer, target, View::Staff, now).size() == 2);
    CHECK(Evaluate(catalog, observer, target, View::Inspect, Start + 5).size() == 2);
    REQUIRE(DecodeState(oldSnapshot, target));
    CHECK_FALSE(target.masked);
    CHECK(target.maskExpires == 0);
    CHECK(EncodeState(target) == oldSnapshot);
}

TEST_CASE_METHOD(CaseFile, "Invalid mask metadata cannot partially replace a profile", "[reputation][state]")
{
    Change("event", R"("delta":1)");
    Change("mask", R"("masked":1,"expires":1800000005)");
    auto const original = EncodeState(target);
    for (auto wire : {
        R"({"$mask":null})",
        R"({"$mask":{"masked":1,"expires":0}})",
        R"({"$mask":{"masked":true}})",
        R"({"$mask":{"masked":true,"expires":-1}})",
        R"({"$mask":{"masked":true,"expires":4294967296}})",
        R"({"$mask":{"masked":false,"expires":1800000001}})",
        R"({"$mask":{"masked":true,"expires":0,"extra":false}})",
        R"({"$mask":{"masked":true,"expires":0,"expires":1}})",
        R"({"$mask":{"masked":false,"expires":0},"$mask":{"masked":true,"expires":0}})",
        R"({"$mask":{"masked":false,"expires":0},"bad":{}})"})
    {
        INFO(wire);
        REQUIRE_FALSE(DecodeState(wire, target));
        CHECK(EncodeState(target) == original);
    }
    REQUIRE(DecodeState(R"({"$mask":{"masked":false,"expires":0}})", target));
    CHECK_FALSE(target.masked);
    CHECK(target.maskExpires == 0);
}

TEST_CASE_METHOD(CaseFile, "Stale and unauthorized edits do not mutate history", "[reputation][state]")
{
    auto cmd = Decode(Envelope("member", R"("role":"guard")"));
    Reject(Decode(R"({"op":"case","targetGuid":"43","requestId":"read"})"), "invalid");
    Reject(Decode(Envelope("member", R"("role":"missing")")), "invalid");
    Reject(Decode(Envelope("override", R"("rating":2,"expires":1800000000)")), "invalid");
    cmd.target = observer.guid;
    Reject(cmd, "invalid");
    cmd.target = target.guid;
    --cmd.catalogRevision;
    Reject(cmd, "conflict");
    ++cmd.catalogRevision;
    catalog.nodes.at("guard").secret = true;
    Reject(cmd, "forbidden");
    Reject(Decode(Envelope("standing", R"("title":"Public","story":"","scope":3)")), "forbidden", true);
    Change("member", R"("role":"guard")", true);
    Reload();
    Reject(cmd, "conflict", true);
    CHECK(Evaluate(catalog, observer, target, View::Staff, now).empty());
    CHECK(Staff().member);
}

TEST_CASE_METHOD(CaseFile, "Story events under a manual rating replay from their own last value", "[reputation][state]")
{
    Change("member", R"("role":"guard")");
    Change("override", R"("rating":8,"expires":1800000005)");
    Change("event", R"("delta":-1)");
    auto snapshot = EncodeState(target);
    Reload();
    CHECK(Staff().rating == 8);
    CHECK(Staff().source == "manual");
    CHECK(Staff().automatic == 6);
    CHECK(target.entries.at("guard").game == 5);
    Reject(Decode(Envelope("event", R"("delta":-1)", 2)), "conflict");
    Change("event", R"("delta":-1)");
    now += 5;
    CHECK(Staff().rating == 4);
    CHECK(Staff().source == "event");
    Change("override", R"("rating":1)");
    CHECK(Staff().rating == 1);
    Change("override", R"("rating":0)");
    CHECK(Staff().rating == 4);
    CHECK(target.entries.at("guard").manualExpires == 0);

    Profile historical;
    REQUIRE(DecodeState(snapshot, historical));
    CHECK(historical.entries.at("guard").game == 5);
    CHECK(historical.entries.at("guard").manual == 8);
    CHECK(historical.entries.at("guard").manualExpires == Start + 5);
    CHECK(target.entries.at("guard").game == 4);
    CHECK(target.revision == 6);
}

TEST_CASE_METHOD(CaseFile, "Direct promotion changes role tenure without restarting service", "[reputation][state]")
{
    Change("member", R"("role":"guard")");
    Change("standing", R"("scope":3,"title":"Капитан","story":"Оборона ворот")");
    REQUIRE(Staff().title == "Капитан");
    now += 16 * Day;
    Change("member", R"("role":"officer")");
    Reload();
    CHECK(target.entries.at("guard").joinedAt == Start);
    CHECK(target.entries.at("guard").roleSince == now);
    CHECK_FALSE(target.entries.at("guard").hasStatus);
    CHECK(Staff().title == "Офицер");
    now += 16 * Day;
    Change("member", R"("role":"")");
    CHECK_FALSE(Staff().member);
    CHECK(Staff().former);
    CHECK(Staff().rating == 0);
    now += Day;
    Change("member", R"("role":"guard")");
    CHECK(target.entries.at("guard").joinedAt == now);
    CHECK_FALSE(Staff().former);
    now += Day;
    Change("member", R"("role":"")");
    Reload();
    CHECK(Staff().former);
}

TEST_CASE_METHOD(CaseFile, "An expiring personal permit cannot reveal a private status", "[reputation][state]")
{
    catalog.nodes.at("guard").secret = true;
    Change("member", R"("role":"guard")", true);
    Change("standing", R"("scope":2,"title":"Агент","story":"Посланник")", true);
    auto permit = Decode(Envelope("knowledge", R"("knowledge":2,"expires":1800000005)"));
    permit.target = observer.guid;
    REQUIRE(ApplyChange(permit, catalog, observer, true, now, summary) == "ok");
    auto visible = Evaluate(catalog, observer, target, View::Inspect, now);
    REQUIRE(visible.size() == 1);
    CHECK(visible[0].title == "Агент");
    CHECK(visible[0].story == "Посланник");
    CHECK(visible[0].org.empty());
    CHECK(Evaluate(catalog, observer, target, View::Inspect, Start + 5).empty());
    Change("standing", R"("scope":0,"title":"Скрыто","story":"Посланник")", true);
    CHECK(Evaluate(catalog, observer, target, View::Inspect, now).empty());
    Change("revoke", "", true);
    Reload();
    CHECK(Staff().member);
    CHECK_FALSE(target.entries.at("guard").hasStatus);
    CHECK(target.entries.at("guard").story.empty());
}

TEST_CASE_METHOD(CaseFile, "A guild appointment is bound to the exact membership even on same-second rejoin", "[reputation][state]")
{
    target.service.push_back({10, 100, 21, 1, Start, Start, 0, 700});
    Change("standing", R"("title":"Дозорный","scope":3,"story":"Охрана ворот")");
    Reload();
    REQUIRE(target.entries.at("guard").boundMembershipId == 700);
    REQUIRE(Staff().title == "Дозорный");
    target.service.front().leftAt = now;
    target.service.push_back({10, 100, 21, 1, Start, Start, 0, 701});
    CHECK(Staff().title == "Стражник");
    CHECK(Evaluate(catalog, observer, target, View::Inspect, now).empty());
    Change("revoke", "");
    CHECK(target.entries.at("guard").boundMembershipId == 0);
}

TEST_CASE_METHOD(CaseFile, "Corrupt snapshots cannot partially replace an incumbent profile", "[reputation][state]")
{
    Change("event", R"("delta":1)");
    REQUIRE(Staff().rating == 5);
    auto const original = EncodeState(target);
    for (auto const& wire : {std::string("null"), std::string(R"({"bad":{}})"), original.substr(0, original.size() - 1),
        original + '\0', original.substr(0, original.size() - 1) + "," + original.substr(1)})
    {
        REQUIRE_FALSE(DecodeState(wire, target));
        CHECK(EncodeState(target) == original);
    }
}
}
