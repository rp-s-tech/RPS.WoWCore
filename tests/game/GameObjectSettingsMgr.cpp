/*
 * GameObjectSettingsMgr against an in-memory storage: no Player, ObjectMgr or database.
 */

#include "GameObjectSettingsMgr.h"
#include "GameObjectSettingsStorage.h"

#include "catch2/catch_test_macros.hpp"

#include <unordered_set>

namespace
{
class FakeStorage final : public IGameObjectSettingsStorage
{
public:
    AuthorMap Authors;
    TeleportMap Teleports;
    // Entry and game account of the last saved teleport row.
    uint32 SavedEntry = 0;
    uint32 SavedAccountId = 0;
    // Every attempt to save or delete a teleport, failed ones too.
    std::size_t TeleportWrites = 0;
    // The database is unreachable: teleport writes change nothing and report it.
    bool FailTeleportWrites = false;

    NoteMap Notes;
    // Who saved the last note.
    GameObjectAuthor NoteSetBy;
    // Every attempt to save or delete a note, failed ones too.
    std::size_t NoteWrites = 0;
    bool FailNoteWrites = false;

    // Spawns whose row is still in the world database although the core did not load them.
    std::unordered_set<ObjectGuid::LowType> SpawnRows;

    AuthorMap LoadAuthors() override { return Authors; }
    void SaveAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author) override { Authors[spawnId] = author; }
    void DeleteAuthor(ObjectGuid::LowType spawnId) override { Authors.erase(spawnId); }

    TeleportMap LoadTeleports() override { return Teleports; }

    bool SaveTeleport(ObjectGuid::LowType spawnId, uint32 entry, uint32 accountId, GameObjectTeleport const& teleport) override
    {
        ++TeleportWrites;
        if (FailTeleportWrites)
            return false;

        Teleports[spawnId] = teleport;
        SavedEntry = entry;
        SavedAccountId = accountId;
        return true;
    }

    bool DeleteTeleport(ObjectGuid::LowType spawnId) override
    {
        ++TeleportWrites;
        if (FailTeleportWrites)
            return false;

        Teleports.erase(spawnId);
        return true;
    }

    NoteMap LoadNotes() override { return Notes; }

    bool SaveNote(ObjectGuid::LowType spawnId, GameObjectNote const& note, GameObjectAuthor const& setBy) override
    {
        ++NoteWrites;
        if (FailNoteWrites)
            return false;

        Notes[spawnId] = note;
        NoteSetBy = setBy;
        return true;
    }

    bool DeleteNote(ObjectGuid::LowType spawnId) override
    {
        ++NoteWrites;
        if (FailNoteWrites)
            return false;

        Notes.erase(spawnId);
        return true;
    }

    bool SpawnRowExists(ObjectGuid::LowType spawnId) override { return SpawnRows.contains(spawnId); }
};

using GameObjectSettingsPolicy::ActionResult;
using GameObjectSettingsPolicy::UseDecision;

constexpr uint32 GameAccountId = 900;
constexpr uint32 GooberEntry = 188673;
constexpr uint32 DoorEntry = 190000;
constexpr uint32 ChairEntry = 180000;

GameObjectSettings::ActorFacts Actor(ObjectGuid::LowType playerGuid, uint32 bnetAccountId, bool modeActive = true)
{
    GameObjectSettings::ActorFacts actor;
    actor.PlayerGuid = playerGuid;
    actor.BnetAccountId = bnetAccountId;
    actor.AccountId = GameAccountId;
    actor.ModeActive = modeActive;
    return actor;
}

GameObjectSettings::SpawnFacts Goober(ObjectGuid::LowType spawnId)
{
    GameObjectSettings::SpawnFacts spawn;
    spawn.SpawnId = spawnId;
    spawn.Entry = GooberEntry;
    spawn.Type = GAMEOBJECT_TYPE_GOOBER;
    return spawn;
}

GameObjectSettings::SpawnFacts Door(ObjectGuid::LowType spawnId)
{
    GameObjectSettings::SpawnFacts spawn;
    spawn.SpawnId = spawnId;
    spawn.Entry = DoorEntry;
    spawn.Type = GAMEOBJECT_TYPE_DOOR;
    return spawn;
}

GameObjectSettings::SpawnFacts Chair(ObjectGuid::LowType spawnId)
{
    GameObjectSettings::SpawnFacts spawn;
    spawn.SpawnId = spawnId;
    spawn.Entry = ChairEntry;
    spawn.Type = GAMEOBJECT_TYPE_CHAIR;
    return spawn;
}

// A spot in the open world, outside RP phases unless rpPhaseId is given.
GameObjectSettings::PlaceFacts Place(uint32 mapId, float x, uint64 rpPhaseId = 0)
{
    GameObjectSettings::PlaceFacts place;
    place.MapId = mapId;
    place.RpPhaseId = rpPhaseId;
    place.X = x;
    place.Y = 20.5f;
    place.Z = 30.25f;
    place.Orientation = 1.5f;
    return place;
}

GameObjectNote Note(std::string text, std::string title = {})
{
    return { std::move(title), std::move(text) };
}

bool AllSpawnsExist(ObjectGuid::LowType /*spawnId*/)
{
    return true;
}

void AllowGoobers(GameObjectSettingsMgr& mgr)
{
    mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("10"));
}

// A manager where player 42 of Battle.net account 7 placed goober 100 and picked it in the settings mode.
struct AuthorWithSelection
{
    FakeStorage Storage;
    GameObjectSettingsMgr Mgr{ Storage };
    GameObjectSettings::ActorFacts Author = Actor(42, 7);

    AuthorWithSelection()
    {
        AllowGoobers(Mgr);
        Mgr.RecordAuthor(100, { 7, 42 });
        REQUIRE(Mgr.DecideUse(Author, Goober(100)) == UseDecision::OpenMenu);
    }
};
}

TEST_CASE("Recorded gameobject author is cached and stored", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);

    mgr.RecordAuthor(100, { 7, 42 });

    GameObjectAuthor const cached = mgr.GetAuthor(100);
    REQUIRE(cached.BnetAccountId == 7);
    REQUIRE(cached.PlayerGuid == 42);

    REQUIRE(storage.Authors.contains(100));
    REQUIRE(storage.Authors[100].BnetAccountId == 7);
    REQUIRE(storage.Authors[100].PlayerGuid == 42);
}

TEST_CASE("Recording an author on a reused spawn id replaces the previous one", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);

    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(100, { 8, 43 });

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 8);
    REQUIRE(mgr.GetAuthor(100).PlayerGuid == 43);
    REQUIRE(storage.Authors.size() == 1);
    REQUIRE(storage.Authors[100].BnetAccountId == 8);
}

TEST_CASE("Deleted spawn loses its author in cache and storage", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(101, { 7, 42 });

    mgr.OnSpawnDeleted(100);

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 0);
    REQUIRE_FALSE(storage.Authors.contains(100));
    REQUIRE(mgr.GetAuthor(101).BnetAccountId == 7);
    REQUIRE(storage.Authors.contains(101));
}

TEST_CASE("Deleted spawn is removed from storage even when the cache never saw it", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    storage.Authors[100] = { 7, 42 };
    GameObjectSettingsMgr mgr(storage);

    mgr.OnSpawnDeleted(100);

    REQUIRE_FALSE(storage.Authors.contains(100));
}

TEST_CASE("Spawn without a recorded author reads as unknown author 0", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.RecordAuthor(101, { 7, 42 });

    GameObjectAuthor const author = mgr.GetAuthor(100);

    REQUIRE(author.BnetAccountId == 0);
    REQUIRE(author.PlayerGuid == 0);
}

TEST_CASE("Load fills the gameobject author cache from storage", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    storage.Authors[100] = { 7, 42 };
    storage.Authors[101] = { 8, 43 };
    GameObjectSettingsMgr mgr(storage);

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 0);

    mgr.Load(AllSpawnsExist);

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 7);
    REQUIRE(mgr.GetAuthor(100).PlayerGuid == 42);
    REQUIRE(mgr.GetAuthor(101).BnetAccountId == 8);
    REQUIRE(mgr.GetAuthor(101).PlayerGuid == 43);
}

TEST_CASE("Load drops cached gameobject authors that storage no longer has", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.RecordAuthor(100, { 7, 42 });
    storage.Authors.clear();

    mgr.Load(AllSpawnsExist);

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 0);
}

TEST_CASE("Author row saved by the caller's own transaction only updates the cache", "[GameObjectSettings][author]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);

    mgr.OnAuthorSaved(100, { 7, 42 });

    REQUIRE(mgr.GetAuthor(100).BnetAccountId == 7);
    REQUIRE(mgr.GetAuthor(100).PlayerGuid == 42);
    REQUIRE(storage.Authors.empty());
}

TEST_CASE("Settings mode click on own gameobject selects it and queues the menu", "[GameObjectSettings][use]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });

    REQUIRE(mgr.DecideUse(Actor(42, 7), Goober(100)) == UseDecision::OpenMenu);

    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 100);
    std::vector<GameObjectSettingsMgr::UiEvent> const events = mgr.DrainUiEvents();
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].PlayerGuid == 42);
    REQUIRE(events[0].SpawnId == 100);
    REQUIRE(mgr.DrainUiEvents().empty());
}

TEST_CASE("Another character of the author's Battle.net account gets the menu too", "[GameObjectSettings][use]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });

    REQUIRE(mgr.DecideUse(Actor(43, 7), Goober(100)) == UseDecision::OpenMenu);
    REQUIRE(mgr.GetSelectedSpawn(Actor(43, 7)) == 100);
}

TEST_CASE("Denied settings mode clicks select nothing and queue nothing", "[GameObjectSettings][use]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });

    REQUIRE(mgr.DecideUse(Actor(50, 8), Goober(100)) == UseDecision::DenyNotAuthor);
    REQUIRE(mgr.DecideUse(Actor(50, 8), Goober(101)) == UseDecision::DenyNotAuthor);
    REQUIRE(mgr.DecideUse(Actor(50, 8), Goober(0)) == UseDecision::DenyTemporary);

    REQUIRE(mgr.GetSelectedSpawn(Actor(50, 8)) == 0);
    REQUIRE(mgr.DrainUiEvents().empty());
}

TEST_CASE("Click outside the settings mode or on a type outside the list is left to the core", "[GameObjectSettings][use]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.RecordAuthor(100, { 7, 42 });

    // Nothing is configurable until the type list is set.
    REQUIRE(mgr.DecideUse(Actor(42, 7), Goober(100)) == UseDecision::DefaultAction);

    AllowGoobers(mgr);
    REQUIRE(mgr.DecideUse(Actor(42, 7, false), Goober(100)) == UseDecision::DefaultAction);

    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 0);
    REQUIRE(mgr.DrainUiEvents().empty());
}

TEST_CASE("Selected gameobject is replaced by the next own click and dropped by ClearSelection", "[GameObjectSettings][selection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(101, { 7, 42 });
    mgr.RecordAuthor(200, { 8, 50 });
    mgr.DecideUse(Actor(42, 7), Goober(100));
    mgr.DecideUse(Actor(50, 8), Goober(200));

    mgr.DecideUse(Actor(42, 7), Goober(101));
    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 101);

    mgr.ClearSelection(42);
    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 0);
    REQUIRE(mgr.GetSelectedSpawn(Actor(50, 8)) == 200);
}

TEST_CASE("Selected gameobject is not readable while the settings mode is off", "[GameObjectSettings][selection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.DecideUse(Actor(42, 7), Goober(100));

    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7, false)) == 0);
}

TEST_CASE("Deleted spawn is dropped from every player's selection", "[GameObjectSettings][selection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(101, { 7, 42 });
    mgr.DecideUse(Actor(42, 7), Goober(100));
    mgr.DecideUse(Actor(43, 7), Goober(100));
    mgr.DecideUse(Actor(44, 7), Goober(101));

    mgr.OnSpawnDeleted(100);

    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 0);
    REQUIRE(mgr.GetSelectedSpawn(Actor(43, 7)) == 0);
    REQUIRE(mgr.GetSelectedSpawn(Actor(44, 7)) == 101);
}

TEST_CASE("Repeated clicks of one player keep a single pending menu event for the last spawn", "[GameObjectSettings][events]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(101, { 7, 42 });
    mgr.DecideUse(Actor(42, 7), Goober(100));
    mgr.DecideUse(Actor(42, 7), Goober(100));
    mgr.DecideUse(Actor(42, 7), Goober(101));

    std::vector<GameObjectSettingsMgr::UiEvent> const events = mgr.DrainUiEvents();

    REQUIRE(events.size() == 1);
    REQUIRE(events[0].PlayerGuid == 42);
    REQUIRE(events[0].SpawnId == 101);
}

TEST_CASE("Menu event of a player who dropped the selection is not handed out", "[GameObjectSettings][events]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(200, { 8, 50 });
    mgr.DecideUse(Actor(42, 7), Goober(100));
    mgr.DecideUse(Actor(50, 8), Goober(200));
    mgr.ClearSelection(50);

    std::vector<GameObjectSettingsMgr::UiEvent> const events = mgr.DrainUiEvents();

    REQUIRE(events.size() == 1);
    REQUIRE(events[0].PlayerGuid == 42);
    REQUIRE(events[0].SpawnId == 100);
}

TEST_CASE("UI event queue never grows past its limit", "[GameObjectSettings][events]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });

    // One click per player: every event stays valid, so only the limit can drop one.
    for (ObjectGuid::LowType player = 1; player <= GameObjectSettingsMgr::MaxUiEvents + 1; ++player)
        REQUIRE(mgr.DecideUse(Actor(player, 7), Goober(100)) == UseDecision::OpenMenu);

    std::size_t handedOut = 0;
    for (std::vector<GameObjectSettingsMgr::UiEvent> events = mgr.DrainUiEvents(); !events.empty(); events = mgr.DrainUiEvents())
        handedOut += events.size();

    REQUIRE(handedOut == GameObjectSettingsMgr::MaxUiEvents);
}

TEST_CASE("One drain hands out a bounded batch of UI events, oldest first", "[GameObjectSettings][events]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    for (ObjectGuid::LowType player = 1; player <= GameObjectSettingsMgr::MaxUiEventsPerDrain + 10; ++player)
        mgr.DecideUse(Actor(player, 7), Goober(100));

    std::vector<GameObjectSettingsMgr::UiEvent> const first = mgr.DrainUiEvents();
    std::vector<GameObjectSettingsMgr::UiEvent> const second = mgr.DrainUiEvents();

    REQUIRE(first.size() == GameObjectSettingsMgr::MaxUiEventsPerDrain);
    REQUIRE(first.front().PlayerGuid == 1);
    REQUIRE(second.size() == 10);
    REQUIRE(second.front().PlayerGuid == GameObjectSettingsMgr::MaxUiEventsPerDrain + 1);
}

TEST_CASE("Author sets a teleport on the selected gameobject from where they stand", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(530, 10.5f, 55)) == ActionResult::Ok);

    GameObjectTeleport expected;
    expected.MapId = 530;
    expected.X = 10.5f;
    expected.Y = 20.5f;
    expected.Z = 30.25f;
    expected.Orientation = 1.5f;
    expected.RpPhaseId = 55;

    REQUIRE(test.Mgr.GetTeleport(100) == expected);
    REQUIRE(test.Storage.Teleports.contains(100));
    REQUIRE(test.Storage.Teleports[100] == expected);
    REQUIRE(test.Storage.SavedEntry == GooberEntry);
    REQUIRE(test.Storage.SavedAccountId == GameAccountId);
}

TEST_CASE("Being the author is enough to set a teleport in the common world", "[GameObjectSettings][teleport]")
{
    // The facts carry no GM level and no RP phase role: the manager has nothing else to ask for.
    AuthorWithSelection test;

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    Optional<GameObjectTeleport> const teleport = test.Mgr.GetTeleport(100);
    REQUIRE(teleport);
    // Phase 0 is stored, not "no phase": the click brings a player from an RP phase back to the common world.
    REQUIRE(teleport->RpPhaseId == Optional<uint64>(0));
}

TEST_CASE("Setting a teleport again replaces the destination", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(1, 77.0f)) == ActionResult::Ok);

    REQUIRE(test.Mgr.GetTeleport(100)->MapId == 1);
    REQUIRE(test.Mgr.GetTeleport(100)->X == 77.0f);
    REQUIRE(test.Storage.Teleports.size() == 1);
    REQUIRE(test.Storage.Teleports[100].MapId == 1);
}

TEST_CASE("Menu action of a player who is not the author is refused", "[GameObjectSettings][teleport]")
{
    // The spawn id got a new owner while the old one still had it selected (row replaced by hand, id reused).
    AuthorWithSelection test;
    test.Mgr.RecordAuthor(100, { 8, 50 });

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::NotAuthor);
    REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::NotAuthor);

    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Menu action outside the settings mode is refused", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    GameObjectSettings::ActorFacts const modeOff = Actor(42, 7, false);

    REQUIRE(test.Mgr.SetTeleport(modeOff, Goober(100), Place(0, 10.5f)) == ActionResult::NoMode);
    REQUIRE(test.Mgr.Clear(modeOff, Goober(100)) == ActionResult::NoMode);

    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Menu action without a selected gameobject is refused", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    test.Mgr.RecordAuthor(101, { 7, 42 });

    SECTION("another own spawn than the selected one")
    {
        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(101), Place(0, 10.5f)) == ActionResult::NoTarget);
    }

    SECTION("the selection was dropped: the mode was switched or the player left")
    {
        test.Mgr.ClearSelection(42);

        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::NoTarget);
        REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::NoTarget);
    }

    SECTION("the selected spawn was deleted behind the manager's back")
    {
        GameObjectSettings::SpawnFacts gone = Goober(100);
        gone.Exists = false;

        REQUIRE(test.Mgr.SetTeleport(test.Author, gone, Place(0, 10.5f)) == ActionResult::NoTarget);
        REQUIRE(test.Mgr.Clear(test.Author, gone) == ActionResult::NoTarget);
    }

    SECTION("the selected spawn was deleted through the core")
    {
        test.Mgr.OnSpawnDeleted(100);

        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::NoTarget);
    }

    REQUIRE(test.Storage.Teleports.empty());
}

TEST_CASE("Teleport cannot lead into an instance or to the Housing map", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;

    GameObjectSettings::PlaceFacts dungeon = Place(36, 10.5f);
    dungeon.Instanced = true;

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), dungeon) == ActionResult::BadPlace);
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(GameObjectSettingsPolicy::HousingMapId, 10.5f)) == ActionResult::BadPlace);
    REQUIRE(test.Mgr.SetTeleportAsStaff(Actor(50, 8, false), Goober(100), dungeon) == ActionResult::BadPlace);

    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Menu action on a type removed from the configured list is refused", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    test.Mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("0"));

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::TypeNotAllowed);
    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Failed teleport write is reported and leaves the cache as it was", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;

    SECTION("first teleport of the spawn")
    {
        test.Storage.FailTeleportWrites = true;

        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::DbError);
        REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    }

    SECTION("new destination over an existing teleport")
    {
        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
        test.Storage.FailTeleportWrites = true;

        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(1, 77.0f)) == ActionResult::DbError);
        REQUIRE(test.Mgr.GetTeleport(100)->MapId == 0);
    }

    SECTION("removing the behaviour")
    {
        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
        test.Storage.FailTeleportWrites = true;

        REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::DbError);
        REQUIRE(test.Mgr.GetTeleport(100));
    }
}

TEST_CASE("Clear removes the teleport and the default action is back", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::Ok);

    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.Teleports.empty());
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);
}

TEST_CASE("Clear on a gameobject without a behaviour succeeds without touching storage", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;

    REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::Ok);
    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Click on a gameobject with a teleport runs it unless the author configures it", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    // Outside the mode everybody is teleported, the author too.
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::Teleport);
    REQUIRE(test.Mgr.DecideUse(Actor(42, 7, false), Goober(100)) == UseDecision::Teleport);

    // In the mode nobody is: the author gets the menu, anyone else only the refusal.
    REQUIRE(test.Mgr.DecideUse(test.Author, Goober(100)) == UseDecision::OpenMenu);
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8), Goober(100)) == UseDecision::DenyNotAuthor);
}

TEST_CASE("New author on a spawn id wipes the teleport left by the previous gameobject", "[GameObjectSettings][teleport]")
{
    FakeStorage storage;
    storage.Teleports[100].MapId = 530;
    storage.Teleports[101].MapId = 530;
    storage.Teleports[102].MapId = 530;
    GameObjectSettingsMgr mgr(storage);
    mgr.Load(AllSpawnsExist);

    mgr.RecordAuthor(100, { 7, 42 });
    mgr.OnAuthorSaved(101, { 7, 42 });

    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE_FALSE(mgr.GetTeleport(101));
    REQUIRE(mgr.GetTeleport(102));
    REQUIRE(storage.Teleports.size() == 1);
    REQUIRE(storage.Teleports.contains(102));
}

TEST_CASE("Deleted spawn loses its teleport in cache and storage", "[GameObjectSettings][teleport]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    test.Mgr.OnSpawnDeleted(100);

    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.Teleports.empty());
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);
}

TEST_CASE("Spawns without a teleport are created and deleted without teleport queries", "[GameObjectSettings][teleport]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);

    mgr.RecordAuthor(100, { 7, 42 });
    mgr.OnAuthorSaved(101, { 7, 42 });
    mgr.OnSpawnDeleted(100);
    mgr.OnSpawnDeleted(102);

    REQUIRE(storage.TeleportWrites == 0);
}

TEST_CASE("Load keeps teleports placed by the old .gob tele", "[GameObjectSettings][teleport]")
{
    // Such a row has no author and may predate RP phases (no phase id) or carry a client phase.
    GameObjectTeleport old;
    old.MapId = 571;
    old.X = 5800.0f;
    old.LegacyPhase = 1;

    FakeStorage storage;
    storage.Teleports[100] = old;
    GameObjectSettingsMgr mgr(storage);

    mgr.Load(AllSpawnsExist);

    REQUIRE(mgr.GetTeleport(100) == old);
    REQUIRE(mgr.DecideUse(Actor(50, 8, false), Door(100)) == UseDecision::Teleport);
    REQUIRE(storage.Teleports.contains(100));
}

TEST_CASE("Load drops teleports whose gameobject no longer exists", "[GameObjectSettings][teleport]")
{
    FakeStorage storage;
    storage.Teleports[100].MapId = 530;
    storage.Teleports[101].MapId = 530;
    GameObjectSettingsMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType spawnId) { return spawnId == 101; });

    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE(mgr.GetTeleport(101));
    REQUIRE(storage.Teleports.size() == 1);
    REQUIRE(storage.Teleports.contains(101));
}

TEST_CASE("Teleport of a missing gameobject is not loaded even when its row cannot be deleted", "[GameObjectSettings][teleport]")
{
    FakeStorage storage;
    storage.Teleports[100].MapId = 530;
    storage.FailTeleportWrites = true;
    GameObjectSettingsMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });

    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE(mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);
}

TEST_CASE("Staff sets a teleport on any existing gameobject", "[GameObjectSettings][teleport]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    // Not the author, the settings mode is off, nothing is selected.
    GameObjectSettings::ActorFacts const staff = Actor(50, 8, false);

    SECTION("a door, while the settings mode covers goobers only")
    {
        REQUIRE(mgr.SetTeleportAsStaff(staff, Door(200), Place(0, 10.5f, 55)) == ActionResult::Ok);

        REQUIRE(mgr.GetTeleport(200));
        REQUIRE(mgr.GetTeleport(200)->RpPhaseId == Optional<uint64>(55));
        REQUIRE(storage.Teleports.contains(200));
        REQUIRE(storage.SavedEntry == DoorEntry);
        REQUIRE(mgr.DecideUse(Actor(42, 7), Door(200)) == UseDecision::Teleport);
    }

    SECTION("someone else's gameobject")
    {
        REQUIRE(mgr.SetTeleportAsStaff(staff, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
        REQUIRE(mgr.GetTeleport(100));
    }

    SECTION("not a temporary or a deleted one")
    {
        GameObjectSettings::SpawnFacts gone = Door(200);
        gone.Exists = false;

        REQUIRE(mgr.SetTeleportAsStaff(staff, gone, Place(0, 10.5f)) == ActionResult::NoTarget);
        REQUIRE(mgr.SetTeleportAsStaff(staff, Door(0), Place(0, 10.5f)) == ActionResult::NoTarget);
        REQUIRE(storage.TeleportWrites == 0);
    }

    SECTION("a failed write is reported")
    {
        storage.FailTeleportWrites = true;

        REQUIRE(mgr.SetTeleportAsStaff(staff, Door(200), Place(0, 10.5f)) == ActionResult::DbError);
        REQUIRE_FALSE(mgr.GetTeleport(200));
    }
}

TEST_CASE("Click facts of a spawn come from its author, behaviour and type", "[GameObjectSettings][click]")
{
    AuthorWithSelection test;

    REQUIRE(test.Mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GOOBER) == GameObjectSettings::SpawnClickFacts{ 7, false, true });
    // Generic is not in the list this manager was given.
    REQUIRE(test.Mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GENERIC) == GameObjectSettings::SpawnClickFacts{ 7, false, false });

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE(test.Mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GOOBER) == GameObjectSettings::SpawnClickFacts{ 7, true, true });

    // A spawn the manager knows nothing about, and a temporary gameobject.
    REQUIRE(test.Mgr.GetClickFacts(200, GAMEOBJECT_TYPE_GOOBER) == GameObjectSettings::SpawnClickFacts{ 0, false, true });
    REQUIRE(test.Mgr.GetClickFacts(0, GAMEOBJECT_TYPE_DOOR) == GameObjectSettings::SpawnClickFacts{});
}

TEST_CASE("Manager reports every spawn whose author or behaviour changed", "[GameObjectSettings][click]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);

    std::vector<ObjectGuid::LowType> changed;
    // The handler reads the manager back: it runs outside the lock and sees the new state.
    std::vector<GameObjectSettings::SpawnClickFacts> seen;
    mgr.SetSpawnChangedHandler([&](ObjectGuid::LowType spawnId)
    {
        changed.push_back(spawnId);
        seen.push_back(mgr.GetClickFacts(spawnId, GAMEOBJECT_TYPE_GOOBER));
    });

    GameObjectSettings::ActorFacts const author = Actor(42, 7);
    GameObjectSettings::ActorFacts const staff = Actor(50, 8, false);

    mgr.RecordAuthor(100, { 7, 42 });
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100 });
    REQUIRE(seen.back() == GameObjectSettings::SpawnClickFacts{ 7, false, true });

    mgr.OnAuthorSaved(101, { 7, 42 });
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100, 101 });

    REQUIRE(mgr.DecideUse(author, Goober(100)) == UseDecision::OpenMenu);
    REQUIRE(mgr.SetTeleport(author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100, 101, 100 });
    REQUIRE(seen.back().HasBehavior);

    REQUIRE(mgr.Clear(author, Goober(100)) == ActionResult::Ok);
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100, 101, 100, 100 });
    REQUIRE_FALSE(seen.back().HasBehavior);

    REQUIRE(mgr.SetTeleportAsStaff(staff, Door(200), Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100, 101, 100, 100, 200 });

    SECTION("nothing is reported when nothing changed")
    {
        changed.clear();

        // Nothing to remove, a refused action, a failed write.
        REQUIRE(mgr.Clear(author, Goober(100)) == ActionResult::Ok);
        REQUIRE(mgr.SetTeleport(Actor(50, 8), Goober(100), Place(0, 10.5f)) == ActionResult::NoTarget);
        storage.FailTeleportWrites = true;
        REQUIRE(mgr.SetTeleport(author, Goober(100), Place(0, 10.5f)) == ActionResult::DbError);
        REQUIRE(mgr.SetTeleportAsStaff(staff, Door(201), Place(0, 10.5f)) == ActionResult::DbError);

        REQUIRE(changed.empty());
    }

    SECTION("a deleted spawn is not reported: its gameobject is going away")
    {
        changed.clear();
        mgr.OnSpawnDeleted(200);
        REQUIRE(changed.empty());
    }
}

TEST_CASE("Settings mode cannot be switched more often than once in two seconds", "[GameObjectSettings][click]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    TimePoint const start = TimePoint() + 1h;

    REQUIRE(mgr.AllowModeToggle(42, start));
    REQUIRE_FALSE(mgr.AllowModeToggle(42, start + 500ms));
    // A refused attempt does not prolong the wait.
    REQUIRE_FALSE(mgr.AllowModeToggle(42, start + 1999ms));
    REQUIRE(mgr.AllowModeToggle(42, start + 2s));
    REQUIRE_FALSE(mgr.AllowModeToggle(42, start + 3s));

    // Players do not hold each other back.
    REQUIRE(mgr.AllowModeToggle(43, start + 3s));
}

TEST_CASE("Logout forgets the selection and the mode switch time of the player", "[GameObjectSettings][click]")
{
    AuthorWithSelection test;
    TimePoint const start = TimePoint() + 1h;
    REQUIRE(test.Mgr.AllowModeToggle(42, start));

    test.Mgr.OnPlayerLogout(42);

    REQUIRE(test.Mgr.GetSelectedSpawn(test.Author) == 0);
    REQUIRE(test.Mgr.AllowModeToggle(42, start + 1ms));
}

TEST_CASE("Author writes a note on the selected gameobject", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;

    // The text is stored cleaned: trimmed, without the control character.
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "  Hello\x07, world\n\n\n\nBye  ") == ActionResult::Ok);

    REQUIRE(test.Mgr.GetNote(100) == Note("Hello, world\n\nBye"));
    REQUIRE(test.Storage.Notes[100].Text == "Hello, world\n\nBye");
    REQUIRE(test.Storage.NoteSetBy.BnetAccountId == 7);
    REQUIRE(test.Storage.NoteSetBy.PlayerGuid == 42);
    REQUIRE(test.Mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GOOBER).HasBehavior);
}

TEST_CASE("Saving a note again replaces the text", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "first") == ActionResult::Ok);

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "second") == ActionResult::Ok);

    REQUIRE(test.Mgr.GetNote(100) == Note("second"));
    REQUIRE(test.Storage.Notes.size() == 1);
    REQUIRE(test.Storage.Notes[100].Text == "second");
}

TEST_CASE("Author writes a note with a title", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;

    // The title is stored cleaned as well: one line, trimmed.
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "  To the\ncaptain ", "text") == ActionResult::Ok);

    REQUIRE(test.Mgr.GetNote(100) == Note("text", "To the captain"));
    REQUIRE(test.Storage.Notes[100] == Note("text", "To the captain"));

    // Saving again replaces the title too, an empty one included.
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
    REQUIRE(test.Mgr.GetNote(100) == Note("text"));
    REQUIRE(test.Storage.Notes[100] == Note("text"));
}

TEST_CASE("Note with a bad title is refused", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), std::string(65, 'a'), "text") == ActionResult::TitleTooLong);
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "abc\xFF", "text") == ActionResult::TitleInvalid);

    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.NoteWrites == 0);
}

TEST_CASE("A gameobject has one behaviour: a note replaces a teleport and back", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
    REQUIRE(test.Mgr.GetNote(100));
    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.Teleports.empty());

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE(test.Mgr.GetTeleport(100));
    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.Notes.empty());
}

TEST_CASE("Note of a player who may not configure the gameobject is refused", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;

    SECTION("not the author")
    {
        test.Mgr.RecordAuthor(100, { 8, 50 });
        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::NotAuthor);
    }

    SECTION("the settings mode is off")
    {
        REQUIRE(test.Mgr.SetNote(Actor(42, 7, false), Goober(100), "", "text") == ActionResult::NoMode);
    }

    SECTION("nothing is selected")
    {
        test.Mgr.ClearSelection(42);
        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::NoTarget);
    }

    SECTION("the gameobject is gone")
    {
        GameObjectSettings::SpawnFacts gone = Goober(100);
        gone.Exists = false;
        REQUIRE(test.Mgr.SetNote(test.Author, gone, "", "text") == ActionResult::NoTarget);
    }

    SECTION("the type left the configured list")
    {
        test.Mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("0"));
        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::TypeNotAllowed);
    }

    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.NoteWrites == 0);
}

TEST_CASE("Bad note text is refused and the behaviour of the gameobject stays", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    std::size_t const teleportWrites = test.Storage.TeleportWrites;

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "  \n ") == ActionResult::TextEmpty);
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", std::string(1001, 'a')) == ActionResult::TextTooLong);
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "abc\xFF") == ActionResult::TextInvalid);

    REQUIRE(test.Mgr.GetTeleport(100));
    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.TeleportWrites == teleportWrites);
    REQUIRE(test.Storage.NoteWrites == 0);
}

TEST_CASE("Note is not saved when the old behaviour cannot be removed", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    test.Storage.FailTeleportWrites = true;

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::DbError);

    // Nothing changed: the teleport still works.
    REQUIRE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.Teleports.contains(100));
    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.NoteWrites == 0);
}

TEST_CASE("Gameobject is left without a behaviour when the new one cannot be written", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;

    SECTION("a note over a teleport")
    {
        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
        test.Storage.FailNoteWrites = true;

        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::DbError);
    }

    SECTION("a teleport over a note")
    {
        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
        test.Storage.FailTeleportWrites = true;

        REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::DbError);
    }

    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.Teleports.empty());
    REQUIRE(test.Storage.Notes.empty());
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);
}

TEST_CASE("Failed edit of a note keeps the old text", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "first") == ActionResult::Ok);
    test.Storage.FailNoteWrites = true;

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "second") == ActionResult::DbError);

    REQUIRE(test.Mgr.GetNote(100) == Note("first"));
}

TEST_CASE("Teleport to a forbidden place does not cost the author the note", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);

    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(GameObjectSettingsPolicy::HousingMapId, 10.5f)) == ActionResult::BadPlace);

    REQUIRE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.Notes.contains(100));
}

TEST_CASE("Clearing the behaviour removes the note", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);

    REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::Ok);

    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.Notes.empty());
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);

    SECTION("a failed delete is reported and the note stays")
    {
        REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
        test.Storage.FailNoteWrites = true;

        REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::DbError);
        REQUIRE(test.Mgr.GetNote(100));
    }
}

TEST_CASE("New life of a spawn id starts without the note of the previous gameobject", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);

    SECTION("a new author is recorded")
    {
        test.Mgr.RecordAuthor(100, { 8, 50 });
    }

    SECTION("the author row was saved by the caller")
    {
        test.Mgr.OnAuthorSaved(100, { 8, 50 });
    }

    SECTION("the spawn is deleted")
    {
        test.Mgr.OnSpawnDeleted(100);
    }

    REQUIRE_FALSE(test.Mgr.GetNote(100));
    REQUIRE(test.Storage.Notes.empty());
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::DefaultAction);
}

TEST_CASE("Click outside the settings mode queues the note window", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
    test.Mgr.DrainUiEvents();

    REQUIRE(test.Mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::ShowNote);

    std::vector<GameObjectSettingsMgr::UiEvent> const events = test.Mgr.DrainUiEvents();
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].PlayerGuid == 50);
    REQUIRE(events[0].SpawnId == 100);
    REQUIRE(events[0].Kind == GameObjectSettingsMgr::UiEventKind::Note);

    // In the mode the author gets the menu, someone else gets neither window.
    REQUIRE(test.Mgr.DecideUse(test.Author, Goober(100)) == UseDecision::OpenMenu);
    REQUIRE(test.Mgr.DrainUiEvents().front().Kind == GameObjectSettingsMgr::UiEventKind::Menu);
    REQUIRE(test.Mgr.DecideUse(Actor(50, 8), Goober(100)) == UseDecision::DenyNotAuthor);
    REQUIRE(test.Mgr.DrainUiEvents().empty());
}

TEST_CASE("A player has one pending note window and one pending menu", "[GameObjectSettings][note]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    GameObjectSettings::ActorFacts const author = Actor(42, 7);
    for (ObjectGuid::LowType spawnId : { 100, 101, 102 })
        mgr.RecordAuthor(spawnId, { 7, 42 });
    for (ObjectGuid::LowType spawnId : { 100, 101 })
    {
        REQUIRE(mgr.DecideUse(author, Goober(spawnId)) == UseDecision::OpenMenu);
        REQUIRE(mgr.SetNote(author, Goober(spawnId), "", "text") == ActionResult::Ok);
    }
    mgr.DrainUiEvents();

    // The reader clicks two notes before the world thread gets to them, then opens a menu of their own.
    GameObjectSettings::ActorFacts const reader = Actor(42, 7, false);
    REQUIRE(mgr.DecideUse(reader, Goober(100)) == UseDecision::ShowNote);
    REQUIRE(mgr.DecideUse(reader, Goober(101)) == UseDecision::ShowNote);
    REQUIRE(mgr.DecideUse(author, Goober(102)) == UseDecision::OpenMenu);

    std::vector<GameObjectSettingsMgr::UiEvent> const events = mgr.DrainUiEvents();
    REQUIRE(events.size() == 2);
    REQUIRE(events[0].Kind == GameObjectSettingsMgr::UiEventKind::Note);
    REQUIRE(events[0].SpawnId == 101);
    REQUIRE(events[1].Kind == GameObjectSettingsMgr::UiEventKind::Menu);
    REQUIRE(events[1].SpawnId == 102);
}

TEST_CASE("Staff teleport does not replace a note", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);

    REQUIRE(test.Mgr.SetTeleportAsStaff(Actor(50, 8, false), Goober(100), Place(0, 10.5f)) == ActionResult::HasNote);

    REQUIRE(test.Mgr.GetNote(100) == Note("text"));
    REQUIRE_FALSE(test.Mgr.GetTeleport(100));
    REQUIRE(test.Storage.TeleportWrites == 0);
}

TEST_CASE("Load prefers the note when a gameobject has a note and a teleport", "[GameObjectSettings][note]")
{
    // Our code never writes both: the rows were edited by hand.
    FakeStorage storage;
    storage.Notes[100] = Note("text");
    storage.Teleports[100].MapId = 530;
    GameObjectSettingsMgr mgr(storage);

    mgr.Load(AllSpawnsExist);

    REQUIRE(mgr.GetNote(100) == Note("text"));
    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE(mgr.DecideUse(Actor(50, 8, false), Goober(100)) == UseDecision::ShowNote);
}

TEST_CASE("Load skips settings of a spawn the core did not load and keeps their rows", "[GameObjectSettings][note]")
{
    // The core skips a spawn row at startup for many reasons (no template, no map). Its settings must survive that.
    FakeStorage storage;
    storage.Teleports[100].MapId = 530;
    storage.Notes[101] = Note("text");
    storage.SpawnRows = { 100, 101 };
    GameObjectSettingsMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });

    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE_FALSE(mgr.GetNote(101));
    REQUIRE(storage.Teleports.contains(100));
    REQUIRE(storage.Notes.contains(101));
    REQUIRE(storage.TeleportWrites == 0);
    REQUIRE(storage.NoteWrites == 0);
}

TEST_CASE("Load deletes notes whose gameobject row is gone", "[GameObjectSettings][note]")
{
    FakeStorage storage;
    storage.Notes[100] = Note("orphan");
    storage.Notes[101] = Note("kept");
    GameObjectSettingsMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType spawnId) { return spawnId == 101; });

    REQUIRE_FALSE(mgr.GetNote(100));
    REQUIRE(mgr.GetNote(101) == Note("kept"));
    REQUIRE(storage.Notes.size() == 1);
    REQUIRE(storage.Notes.contains(101));
}

TEST_CASE("Manager reports a spawn whose note changed", "[GameObjectSettings][note]")
{
    AuthorWithSelection test;
    std::vector<ObjectGuid::LowType> changed;
    test.Mgr.SetSpawnChangedHandler([&](ObjectGuid::LowType spawnId) { changed.push_back(spawnId); });

    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::Ok);
    REQUIRE(changed.size() == 1);
    REQUIRE(test.Mgr.Clear(test.Author, Goober(100)) == ActionResult::Ok);
    REQUIRE(changed.size() == 2);

    // A refused text changes nothing.
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "") == ActionResult::TextEmpty);
    REQUIRE(changed.size() == 2);

    // The teleport is gone although the note was not written: the gameobject changed.
    REQUIRE(test.Mgr.SetTeleport(test.Author, Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    test.Storage.FailNoteWrites = true;
    changed.clear();
    REQUIRE(test.Mgr.SetNote(test.Author, Goober(100), "", "text") == ActionResult::DbError);
    REQUIRE(changed == std::vector<ObjectGuid::LowType>{ 100 });
}

TEST_CASE("Load cleans notes edited by hand and skips the ones that are not text", "[GameObjectSettings][note]")
{
    FakeStorage storage;
    storage.Notes[100] = Note("  typed by hand\x07  ");
    storage.Notes[101] = Note("abc\xFF");
    storage.Notes[102] = Note("   ");
    GameObjectSettingsMgr mgr(storage);

    mgr.Load(AllSpawnsExist);

    // Every note in memory went through the same rules as a note typed in the game.
    REQUIRE(mgr.GetNote(100) == Note("typed by hand"));
    REQUIRE_FALSE(mgr.GetNote(101));
    REQUIRE_FALSE(mgr.GetNote(102));
    REQUIRE(mgr.DecideUse(Actor(50, 8, false), Goober(101)) == UseDecision::DefaultAction);
    // The rows are left for a human to look at.
    REQUIRE(storage.Notes.size() == 3);
    REQUIRE(storage.NoteWrites == 0);
}

TEST_CASE("Load cleans note titles and drops the ones that are not a title", "[GameObjectSettings][note]")
{
    FakeStorage storage;
    storage.Notes[100] = Note("text", "  Letter\t");
    storage.Notes[101] = Note("text", std::string(65, 'a'));
    storage.Notes[102] = Note("text", "abc\xFF");
    GameObjectSettingsMgr mgr(storage);

    mgr.Load(AllSpawnsExist);

    // A bad title costs the note only its title.
    REQUIRE(mgr.GetNote(100) == Note("text", "Letter"));
    REQUIRE(mgr.GetNote(101) == Note("text"));
    REQUIRE(mgr.GetNote(102) == Note("text"));
    REQUIRE(storage.NoteWrites == 0);
}

TEST_CASE("Behaviour that could not be deleted at startup does not pass to a new gameobject", "[GameObjectSettings][note]")
{
    FakeStorage storage;
    storage.Teleports[100].MapId = 530;
    storage.Notes[100] = Note("left by a deleted gameobject");
    storage.FailTeleportWrites = true;
    storage.FailNoteWrites = true;
    GameObjectSettingsMgr mgr(storage);

    mgr.Load([](ObjectGuid::LowType /*spawnId*/) { return false; });
    REQUIRE(storage.Teleports.contains(100));
    REQUIRE(storage.Notes.contains(100));

    // The database is back. The spawn id goes to a new gameobject: the rows get another try.
    storage.FailTeleportWrites = false;
    storage.FailNoteWrites = false;

    SECTION("a new author is recorded")
    {
        mgr.RecordAuthor(100, { 7, 42 });
    }

    SECTION("the author row was saved by the caller")
    {
        mgr.OnAuthorSaved(100, { 7, 42 });
    }

    REQUIRE(storage.Teleports.empty());
    REQUIRE(storage.Notes.empty());

    // Once is enough: the next life of the id costs no queries again.
    std::size_t const writes = storage.TeleportWrites + storage.NoteWrites;
    mgr.RecordAuthor(100, { 8, 50 });
    REQUIRE(storage.TeleportWrites + storage.NoteWrites == writes);
}

TEST_CASE("A passive WMO offers its author a menu without granting behavior rights", "[GameObjectSettings][collection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5,10"));
    mgr.SetCollectionTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5,7,10,19"));
    mgr.RecordAuthor(100, { 7, 42 });
    auto const author = Actor(42, 7);
    GameObjectSettings::SpawnFacts const wmo{ 100, true, 9153373, GAMEOBJECT_TYPE_PHASEABLE_MO };

    REQUIRE(mgr.DecideUse(author, wmo) == UseDecision::DefaultAction);
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(author, 0));
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(author, 101));
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(Actor(42, 7, false), 100));
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(Actor(43, 7), 100));
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(Actor(42, 8), 100));
    REQUIRE(mgr.DrainUiEvents().empty());
    REQUIRE(mgr.OpenPassiveWmoMenu(author, 100));
    REQUIRE(mgr.OpenPassiveWmoMenu(author, 100)); // both use packets in one tick
    REQUIRE(mgr.GetSelectedSpawn(author) == 100);
    auto const events = mgr.DrainUiEvents();
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].Kind == GameObjectSettingsMgr::UiEventKind::Menu);
    REQUIRE(events[0].SpawnId == 100);
    REQUIRE(mgr.SetTeleport(author, wmo, Place(0, 10.5f)) == ActionResult::TypeNotAllowed);
    REQUIRE(mgr.SetNote(author, wmo, "", "text") == ActionResult::TypeNotAllowed);
    REQUIRE(mgr.Clear(author, wmo) == ActionResult::TypeNotAllowed);
    REQUIRE_FALSE(mgr.CanSetBehavior(wmo.Type));
    REQUIRE(mgr.SetTeleportAsStaff(author, wmo, Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE_FALSE(mgr.OpenPassiveWmoMenu(author, 100));
    REQUIRE(mgr.DecideUse(author, wmo) == UseDecision::Teleport);
}

TEST_CASE("In the settings mode the menu opens for an own chair, but a teleport or a note on it is refused", "[GameObjectSettings][collection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    mgr.SetAllowedTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5,10"));
    mgr.SetCollectionTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5,7,10,19"));
    mgr.RecordAuthor(100, { 7, 42 });
    GameObjectSettings::ActorFacts const author = Actor(42, 7);

    REQUIRE(mgr.DecideUse(author, Chair(100)) == UseDecision::OpenMenu);

    REQUIRE(mgr.GetSelectedSpawn(author) == 100);
    std::vector<GameObjectSettingsMgr::UiEvent> const events = mgr.DrainUiEvents();
    REQUIRE(events.size() == 1);
    REQUIRE(events[0].Kind == GameObjectSettingsMgr::UiEventKind::Menu);
    REQUIRE(events[0].SpawnId == 100);

    // The menu of a chair moves it and takes it back; behaviours stay with the types of the settings mode.
    REQUIRE(mgr.SetTeleport(author, Chair(100), Place(0, 10.5f)) == ActionResult::TypeNotAllowed);
    REQUIRE(mgr.SetNote(author, Chair(100), "", "text") == ActionResult::TypeNotAllowed);
    REQUIRE(mgr.Clear(author, Chair(100)) == ActionResult::TypeNotAllowed);
    REQUIRE_FALSE(mgr.GetTeleport(100));
    REQUIRE_FALSE(mgr.GetNote(100));
    REQUIRE(storage.TeleportWrites == 0);
    REQUIRE(storage.NoteWrites == 0);

    REQUIRE_FALSE(mgr.CanSetBehavior(GAMEOBJECT_TYPE_CHAIR));
    REQUIRE(mgr.CanSetBehavior(GAMEOBJECT_TYPE_GOOBER));
    REQUIRE(mgr.CanSetBehavior(GAMEOBJECT_TYPE_GENERIC));
}

TEST_CASE("Chair of someone else, or of nobody, works as usual in the settings mode", "[GameObjectSettings][collection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.SetCollectionTypes(GameObjectSettingsPolicy::ParseAllowedTypes("7"));
    mgr.RecordAuthor(100, { 7, 42 });

    REQUIRE(mgr.DecideUse(Actor(50, 8), Chair(100)) == UseDecision::DefaultAction);
    REQUIRE(mgr.DecideUse(Actor(42, 7), Chair(101)) == UseDecision::DefaultAction);
    REQUIRE(mgr.DecideUse(Actor(42, 7, false), Chair(100)) == UseDecision::DefaultAction);

    REQUIRE(mgr.GetSelectedSpawn(Actor(50, 8)) == 0);
    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 0);
    REQUIRE(mgr.DrainUiEvents().empty());
}

TEST_CASE("Decor of a collection type is configurable for the click rule", "[GameObjectSettings][collection]")
{
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    REQUIRE(mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GENERIC) == GameObjectSettings::SpawnClickFacts{ 7, false, false });

    mgr.SetCollectionTypes(GameObjectSettingsPolicy::ParseAllowedTypes("5"));

    // The author sees it highlighted in the mode: the menu moves it and takes it back.
    REQUIRE(mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GENERIC) == GameObjectSettings::SpawnClickFacts{ 7, false, true });
    REQUIRE(mgr.GetClickFacts(100, GAMEOBJECT_TYPE_GOOBER) == GameObjectSettings::SpawnClickFacts{ 7, false, true });
    REQUIRE(mgr.GetClickFacts(100, GAMEOBJECT_TYPE_DOOR) == GameObjectSettings::SpawnClickFacts{ 7, false, false });
}

TEST_CASE("Spawn selected without a click is the player's selection", "[GameObjectSettings][collection]")
{
    // The player has just placed the spawn from the collection.
    FakeStorage storage;
    GameObjectSettingsMgr mgr(storage);
    AllowGoobers(mgr);
    mgr.RecordAuthor(100, { 7, 42 });
    mgr.RecordAuthor(101, { 7, 42 });
    REQUIRE(mgr.DecideUse(Actor(42, 7), Goober(101)) == UseDecision::OpenMenu);
    mgr.DrainUiEvents();

    mgr.SelectSpawn(42, 100);

    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 100);
    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7, false)) == 0);
    // No window is queued: the caller opens what it needs.
    REQUIRE(mgr.DrainUiEvents().empty());
    // The menu actions work as after a click.
    REQUIRE(mgr.SetTeleport(Actor(42, 7), Goober(100), Place(0, 10.5f)) == ActionResult::Ok);
    REQUIRE(mgr.SetTeleport(Actor(42, 7), Goober(101), Place(0, 10.5f)) == ActionResult::NoTarget);

    mgr.OnSpawnDeleted(100);
    REQUIRE(mgr.GetSelectedSpawn(Actor(42, 7)) == 0);
}
