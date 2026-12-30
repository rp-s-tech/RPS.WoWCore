#include "RoleplayCollectionSession.h"
#include "catch2/catch_test_macros.hpp"

namespace
{
    using Editor = RpsCollection::Session;
    using Mode = Editor::Mode;

    Editor::Context World()
    {
        Editor::Context ctx;
        ctx.Login = 11;
        ctx.Character = 42;
        ctx.BnetAccountId = 7;
        ctx.Layers = 1;
        ctx.WorldSettings = true;
        ctx.ScopeGeneration = 3;
        ctx.RightsRevision = 5;
        return ctx;
    }

    Editor::Context Home()
    {
        auto ctx = World();
        ctx.Location = Editor::Scope::Home;
        ctx.Map = 2783;
        ctx.Address = 9;
        ctx.UnitId = 83;
        return ctx;
    }
}

TEST_CASE("GM mode cannot fall back to personal stock", "[CollectionSession]")
{
    Editor editor;
    auto ctx = World();
    REQUIRE(editor.Open(ctx) == Mode::Personal);
    auto personal = editor.Issue(ctx);
    REQUIRE(personal.Source() == Mode::Personal);
    ctx.GameMaster = true;
    ctx.Security = 2;
    REQUIRE(editor.Open(ctx) == Mode::Denied);
    REQUIRE_FALSE(editor.Issue(ctx));
    REQUIRE_FALSE(editor.Consume(personal, ctx));
    ctx.Library = true;
    ctx.Security = 1;
    REQUIRE(editor.Open(ctx) == Mode::Denied);
    ctx.Security = 2;
    REQUIRE(editor.Open(ctx) == Mode::Service);
    auto service = editor.Issue(ctx);
    REQUIRE(service.Source() == Mode::Service);
    ctx.GameMaster = false;
    REQUIRE_FALSE(editor.Consume(service, ctx));
    REQUIRE(editor.Open(ctx) == Mode::Personal);
    ctx.WorldSettings = false;
    REQUIRE(editor.Open(ctx) == Mode::Denied);
    ctx.GameMaster = true;
    REQUIRE(editor.Open(ctx) == Mode::Denied);
}

TEST_CASE("Collection requires an identified player and an unambiguous scope", "[CollectionSession]")
{
    auto ctx = World();
    SECTION("no login") { ctx.Login = 0; }
    SECTION("no character") { ctx.Character = 0; }
    SECTION("no Battle.net account") { ctx.BnetAccountId = 0; }
    SECTION("no rights revision") { ctx.RightsRevision = 0; }
    SECTION("no world layers") { ctx.Layers = 0; }
    SECTION("world with address") { ctx.Address = 8; }
    SECTION("world with unit") { ctx.UnitId = 8; }
    SECTION("world on first interior map") { ctx.Map = 2783; }
    SECTION("world on second interior map") { ctx.Map = 5001; }
    REQUIRE(Editor::Resolve(ctx) == Mode::Denied);
}

TEST_CASE("A collection home uses the active property visit's map, layer and generation", "[CollectionSession]")
{
    auto ctx = Home();
    SECTION("no property") { ctx.Address = 0; }
    SECTION("outside the interior maps") { ctx.Map = 1; }
    SECTION("RP phase") { ctx.Phase = 1; }
    SECTION("additional layer") { ctx.Layers = 3; }
    SECTION("no layer") { ctx.Layers = 0; }
    SECTION("test home with market generation") { ctx.UnitId = 0; }
    SECTION("market unit with no generation") { ctx.ScopeGeneration = 0; }
    SECTION("generation outside Visit range") { ctx.ScopeGeneration = std::uint64_t{ UINT32_MAX } + 1; }
    REQUIRE(Editor::Resolve(ctx) == Mode::Denied);
}

TEST_CASE("Market and test homes work on both interior maps", "[CollectionSession]")
{
    for (std::uint32_t map : { 2783u, 5001u })
    {
        auto ctx = Home();
        ctx.Map = map;
        REQUIRE(Editor::Resolve(ctx) == Mode::Personal);
        ctx.UnitId = 0;
        ctx.ScopeGeneration = 0;
        REQUIRE(Editor::Resolve(ctx) == Mode::Personal);
    }
}

TEST_CASE("A collection ticket authorizes a single selection in one editor", "[CollectionSession]")
{
    Editor a, b;
    auto const ctx = World();
    REQUIRE_FALSE(a.Issue(ctx));
    REQUIRE(a.Open(ctx) == Mode::Personal);
    REQUIRE_FALSE(a.Valid({}, ctx));
    auto old = a.Issue(ctx);
    auto selected = a.Issue(ctx);
    REQUIRE_FALSE(a.Consume(old, ctx));
    REQUIRE(b.Open(ctx) == Mode::Personal);
    auto other = b.Issue(ctx);
    REQUIRE_FALSE(b.Consume(selected, ctx));
    REQUIRE(b.Consume(other, ctx));
    REQUIRE(a.Consume(selected, ctx));
    REQUIRE_FALSE(a.Consume(selected, ctx));
    auto before = a.Issue(ctx);
    REQUIRE(a.Open(ctx) == Mode::Personal);
    auto after = a.Issue(ctx);
    REQUIRE_FALSE(a.Valid(before, ctx));
    a.Close();
    REQUIRE_FALSE(a.Valid(after, ctx));
}

TEST_CASE("Observed scope or permission changes permanently invalidate outstanding collection tickets", "[CollectionSession]")
{
    Editor editor;
    auto ctx = World();
    ctx.Security = 2;
    ctx.GameMaster = true;
    ctx.Library = true;
    REQUIRE(editor.Open(ctx) == Mode::Service);
    auto ticket = editor.Issue(ctx);
    auto changed = ctx;
    SECTION("login") { ++changed.Login; }
    SECTION("character") { ++changed.Character; }
    SECTION("account") { ++changed.BnetAccountId; }
    SECTION("map") { ++changed.Map; }
    SECTION("phase") { ++changed.Phase; }
    SECTION("layers") { ++changed.Layers; }
    SECTION("scope generation") { ++changed.ScopeGeneration; }
    SECTION("rights revision") { ++changed.RightsRevision; }
    SECTION("security") { ++changed.Security; }
    SECTION("GM off") { changed.GameMaster = false; }
    SECTION("library revoked") { changed.Library = false; }
    SECTION("worldsettings revoked") { changed.WorldSettings = false; }
    SECTION("enter home")
    {
        changed.Location = Editor::Scope::Home;
        changed.Map = 2783;
        changed.Address = 9;
        changed.UnitId = 83;
    }
    REQUIRE_FALSE(editor.Valid(ticket, changed));
    REQUIRE_FALSE(editor.Consume(ticket, ctx));
    REQUIRE_FALSE(editor.Issue(ctx));
}

TEST_CASE("Collection tickets cannot cross home addresses or survive a return to the world", "[CollectionSession]")
{
    Editor editor;
    auto home = Home();
    REQUIRE(editor.Open(home) == Mode::Personal);
    auto ticket = editor.Issue(home);
    SECTION("new property") { ++home.Address; }
    SECTION("same property, new unit") { ++home.UnitId; }
    SECTION("new contract") { ++home.ScopeGeneration; }
    SECTION("leave home") { home = World(); }
    REQUIRE_FALSE(editor.Consume(ticket, home));
}

TEST_CASE("A stale ticket and its captured context cannot close the replacement editor", "[CollectionSession]")
{
    Editor editor;
    auto const oldCtx = World();
    auto const current = Home();
    REQUIRE(editor.Open(oldCtx) == Mode::Personal);
    auto old = editor.Issue(oldCtx);
    REQUIRE(editor.Open(current) == Mode::Personal);
    REQUIRE_FALSE(editor.Valid(old, oldCtx));
    auto fresh = editor.Issue(current);
    REQUIRE(fresh);
    REQUIRE_FALSE(editor.Valid(old, oldCtx));
    REQUIRE_FALSE(editor.Consume(old, oldCtx));
    REQUIRE(editor.Consume(fresh, current));
}

TEST_CASE("GM off and on between requests revokes the previous service ticket", "[CollectionSession]")
{
    Editor editor;
    auto ctx = World();
    ctx.GameMaster = true;
    ctx.Library = true;
    ctx.Security = 2;
    ctx.RightsRevision = 0;
    REQUIRE(editor.Open(ctx) == Mode::Denied);
    ctx.RightsRevision = 1;
    REQUIRE(editor.Open(ctx) == Mode::Service);
    auto ticket = editor.Issue(ctx);
    REQUIRE(ticket);
    ctx.GameMaster = false;
    ++ctx.RightsRevision;
    ctx.GameMaster = true;
    ++ctx.RightsRevision;
    REQUIRE_FALSE(editor.Consume(ticket, ctx));
    REQUIRE_FALSE(editor.Issue(ctx));
    REQUIRE(editor.Open(ctx) == Mode::Service);
    REQUIRE(editor.Consume(editor.Issue(ctx), ctx));
}
