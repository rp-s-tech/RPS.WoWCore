#include "GameObjectSettingsMgr.h"
#include "GameObjectNoteText.h"
#include "Log.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "Timer.h"

#include <algorithm>
#include <mutex>

using GameObjectSettings::Behavior;
using GameObjectSettingsPolicy::ActionResult;

namespace
{
    bool ProtectedSpawn(ObjectGuid::LowType id)
    {
        return RpsCollection::GoLock::Busy(id) || RpsCollection::Spawn::Bound(id);
    }
}

GameObjectSettingsMgr::GameObjectSettingsMgr(IGameObjectSettingsStorage& storage) : _storage(storage)
{
}

GameObjectSettingsMgr& GameObjectSettingsMgr::Instance()
{
    static GameObjectSettingsDatabaseStorage storage;
    static GameObjectSettingsMgr instance(storage);
    return instance;
}

void GameObjectSettingsMgr::Load(std::function<bool(ObjectGuid::LowType)> const& spawnLoaded)
{
    uint32 const oldMSTime = getMSTime();

    IGameObjectSettingsStorage::AuthorMap authors = _storage.LoadAuthors();
    IGameObjectSettingsStorage::TeleportMap teleports = _storage.LoadTeleports();
    IGameObjectSettingsStorage::NoteMap notes = _storage.LoadNotes();

    // A behaviour is loaded only for a spawn the core has. The core may have skipped the spawn row
    // (no template, no map): then the behaviour waits in the database for a better day. It is deleted
    // only when the row itself is gone, because then the spawn id may go to a new gameobject.
    std::size_t skipped = 0;
    std::size_t removed = 0;
    std::unordered_set<ObjectGuid::LowType> undeletedSpawnIds;
    auto dropMissing = [&](auto& behaviors, char const* name, auto&& deleteFromStorage)
    {
        std::erase_if(behaviors, [&](auto const& behavior)
        {
            ObjectGuid::LowType const spawnId = behavior.first;
            if (spawnLoaded(spawnId))
                return false;

            if (_storage.SpawnRowExists(spawnId))
            {
                ++skipped;
                return true;
            }

            ++removed;
            if (!deleteFromStorage(spawnId))
            {
                TC_LOG_ERROR("server.loading", "{} of the missing gameobject spawn {} was not deleted from the database", name, spawnId);
                undeletedSpawnIds.insert(spawnId);
            }
            return true;
        });
    };
    dropMissing(teleports, "Teleport", [&](ObjectGuid::LowType spawnId) { return _storage.DeleteTeleport(spawnId); });
    dropMissing(notes, "Note", [&](ObjectGuid::LowType spawnId) { return _storage.DeleteNote(spawnId); });

    // Rows edited by hand go through the same cleaning as typed text, so everything in memory is
    // text a client can show. What does not pass is not loaded; the row is left for a human.
    std::erase_if(notes, [](auto& note)
    {
        std::string text;
        if (GameObjectNoteText::Normalize(note.second.Text, text) != GameObjectNoteText::Verdict::Ok)
        {
            TC_LOG_ERROR("server.loading", "Note of gameobject spawn {} is not loaded: its text is empty, too long or not UTF-8", note.first);
            return true;
        }

        // A bad title costs the note only its title: the window shows a title of its own then.
        std::string title;
        if (GameObjectNoteText::NormalizeTitle(note.second.Title, title) != GameObjectNoteText::Verdict::Ok)
            TC_LOG_WARN("server.loading", "Note of gameobject spawn {} is loaded without its title: the title is too long or not UTF-8", note.first);

        note.second = { std::move(title), std::move(text) };
        return false;
    });

    // This server never stores two behaviours for one spawn; rows edited by hand may hold both.
    for (auto const& note : notes)
        if (teleports.erase(note.first))
            TC_LOG_WARN("server.loading", "Gameobject spawn {} has both a note and a teleport: the note is used", note.first);

    std::size_t const authorCount = authors.size();
    std::size_t const teleportCount = teleports.size();
    std::size_t const noteCount = notes.size();

    {
        std::unique_lock lock(_lock);
        _authors = std::move(authors);
        _teleports = std::move(teleports);
        _notes = std::move(notes);
        _undeletedSpawnIds = std::move(undeletedSpawnIds);
    }

    TC_LOG_INFO("server.loading", ">> Loaded {} gameobject authors, {} teleports and {} notes in {} ms. Skipped {} settings of gameobjects "
        "that are not loaded, removed {} settings without a gameobject",
        authorCount, teleportCount, noteCount, GetMSTimeDiffToNow(oldMSTime), skipped, removed);
}

void GameObjectSettingsMgr::RecordAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author)
{
    if (ProtectedSpawn(spawnId))
        return;
    {
        // The write is queued under the lock, so the cache and the write queue change in the same order.
        std::unique_lock lock(_lock);
        _storage.SaveAuthor(spawnId, author);
        _authors[spawnId] = author;
        EraseBehavior(spawnId);
    }

    NotifySpawnChanged(spawnId);
}

void GameObjectSettingsMgr::OnAuthorSaved(ObjectGuid::LowType spawnId, GameObjectAuthor const& author)
{
    if (ProtectedSpawn(spawnId))
        return;
    {
        std::unique_lock lock(_lock);
        _authors[spawnId] = author;
        EraseBehavior(spawnId);
    }

    NotifySpawnChanged(spawnId);
}

void GameObjectSettingsMgr::OnSpawnDeleted(ObjectGuid::LowType spawnId)
{
    if (ProtectedSpawn(spawnId))
        return;
    std::unique_lock lock(_lock);
    // The author row is always deleted from storage: one may exist that this cache never saw
    // (written by hand or by another process).
    _storage.DeleteAuthor(spawnId);
    _authors.erase(spawnId);
    EraseBehavior(spawnId);
    std::erase_if(_selectedSpawns, [spawnId](auto const& selected) { return selected.second == spawnId; });
}

void GameObjectSettingsMgr::ApplyCommittedSpawn(ObjectGuid::LowType spawnId, GameObjectAuthor const* author)
{
    if (!RpsCollection::GoLock::Busy(spawnId))
        return;
    std::unique_lock lock(_lock);
    if (author)
        _authors[spawnId] = *author;
    else
        _authors.erase(spawnId);
    // EraseBehavior can issue additional storage writes. The transaction has
    // already verified that no click behaviour belongs to this spawn.
    _teleports.erase(spawnId);
    _notes.erase(spawnId);
    _undeletedSpawnIds.erase(spawnId);
    std::erase_if(_selectedSpawns, [spawnId](auto const& selected) { return selected.second == spawnId; });
    std::erase_if(_uiEvents, [spawnId](UiEvent const& event) { return event.SpawnId == spawnId; });
}

GameObjectAuthor GameObjectSettingsMgr::GetAuthor(ObjectGuid::LowType spawnId) const
{
    std::shared_lock lock(_lock);
    auto itr = _authors.find(spawnId);
    return itr != _authors.end() ? itr->second : GameObjectAuthor();
}

void GameObjectSettingsMgr::SetAllowedTypes(GameObjectSettingsPolicy::TypeSet const& types)
{
    std::unique_lock lock(_lock);
    _allowedTypes = types;
}

void GameObjectSettingsMgr::SetCollectionTypes(GameObjectSettingsPolicy::TypeSet const& types)
{
    std::unique_lock lock(_lock);
    _collectionTypes = types;
}

bool GameObjectSettingsMgr::CanSetBehavior(uint32 type) const
{
    std::shared_lock lock(_lock);
    return GameObjectSettingsPolicy::IsTypeAllowed(_allowedTypes, type);
}

GameObjectSettingsPolicy::UseDecision GameObjectSettingsMgr::DecideUse(GameObjectSettings::ActorFacts const& actor,
    GameObjectSettings::SpawnFacts const& spawn)
{
    using GameObjectSettingsPolicy::UseDecision;

    auto decide = [&]
    {
        return GameObjectSettingsPolicy::DecideUse(actor, spawn, _allowedTypes,
            GetAuthorBnetAccountId(spawn.SpawnId), GetBehavior(spawn.SpawnId), _collectionTypes);
    };

    // Only a click that opens a window changes state: every other click in the world stays on the shared lock.
    {
        std::shared_lock lock(_lock);
        UseDecision const decision = decide();
        if (decision != UseDecision::OpenMenu && decision != UseDecision::ShowNote)
            return decision;
    }

    // The spawn may have been deleted between the two locks, so the click is decided again.
    std::unique_lock lock(_lock);
    UseDecision const decision = decide();
    if (decision == UseDecision::OpenMenu)
    {
        _selectedSpawns[actor.PlayerGuid] = spawn.SpawnId;
        QueueUiEvent(UiEventKind::Menu, actor.PlayerGuid, spawn.SpawnId);
    }
    else if (decision == UseDecision::ShowNote)
        QueueUiEvent(UiEventKind::Note, actor.PlayerGuid, spawn.SpawnId);

    return decision;
}

bool GameObjectSettingsMgr::OpenPassiveWmoMenu(GameObjectSettings::ActorFacts const& actor, ObjectGuid::LowType spawnId)
{
    if (!spawnId || !actor.PlayerGuid || !actor.BnetAccountId || !actor.ModeActive)
        return false;

    std::unique_lock lock(_lock);
    auto const author = _authors.find(spawnId);
    if (author == _authors.end() || author->second.BnetAccountId != actor.BnetAccountId
        || author->second.PlayerGuid != actor.PlayerGuid || GetBehavior(spawnId) != Behavior::None)
        return false;

    _selectedSpawns[actor.PlayerGuid] = spawnId;
    QueueUiEvent(UiEventKind::Menu, actor.PlayerGuid, spawnId);
    return true;
}

void GameObjectSettingsMgr::SelectSpawn(ObjectGuid::LowType playerGuid, ObjectGuid::LowType spawnId)
{
    std::unique_lock lock(_lock);
    _selectedSpawns[playerGuid] = spawnId;
}

ObjectGuid::LowType GameObjectSettingsMgr::GetSelectedSpawn(GameObjectSettings::ActorFacts const& actor) const
{
    if (!actor.ModeActive)
        return 0;

    std::shared_lock lock(_lock);
    auto itr = _selectedSpawns.find(actor.PlayerGuid);
    return itr != _selectedSpawns.end() ? itr->second : 0;
}

void GameObjectSettingsMgr::ClearSelection(ObjectGuid::LowType playerGuid)
{
    std::unique_lock lock(_lock);
    _selectedSpawns.erase(playerGuid);
}

bool GameObjectSettingsMgr::AllowModeToggle(ObjectGuid::LowType playerGuid, TimePoint now)
{
    std::unique_lock lock(_lock);
    auto [itr, first] = _modeToggles.try_emplace(playerGuid, now);
    if (first)
        return true;

    if (now - itr->second < ModeToggleInterval)
        return false;

    itr->second = now;
    return true;
}

void GameObjectSettingsMgr::OnPlayerLogout(ObjectGuid::LowType playerGuid)
{
    std::unique_lock lock(_lock);
    _selectedSpawns.erase(playerGuid);
    _modeToggles.erase(playerGuid);
}

GameObjectSettings::SpawnClickFacts GameObjectSettingsMgr::GetClickFacts(ObjectGuid::LowType spawnId, uint32 type) const
{
    // A temporary gameobject has no author and no behaviour and cannot be configured.
    if (!spawnId)
        return {};

    std::shared_lock lock(_lock);
    // The author of decor a collection may hold sees it highlighted as well: the menu moves it and takes it back.
    return { GetAuthorBnetAccountId(spawnId), GetBehavior(spawnId) != Behavior::None,
        GameObjectSettingsPolicy::IsTypeAllowed(_allowedTypes, type) || GameObjectSettingsPolicy::IsTypeAllowed(_collectionTypes, type) };
}

void GameObjectSettingsMgr::SetSpawnChangedHandler(std::function<void(ObjectGuid::LowType)> handler)
{
    _spawnChangedHandler = std::move(handler);
}

// The menu actions below hold the lock across the database writes: the cache and the rows change together.
// A spawn has one behaviour kept in two databases, so the old one is removed and confirmed before the new
// one is written. If the new one then fails, the spawn is left without a behaviour and the actor is told.

ActionResult GameObjectSettingsMgr::SetTeleport(GameObjectSettings::ActorFacts const& actor,
    GameObjectSettings::SpawnFacts const& spawn, GameObjectSettings::PlaceFacts const& destination)
{
    std::unique_lock lock(_lock);
    ActionResult const allowed = CheckMenuAction(actor, spawn);
    if (allowed != ActionResult::Ok)
        return allowed;

    // Checked before the note is touched: a refused destination must not cost the author the note.
    if (!GameObjectSettingsPolicy::IsTeleportDestinationAllowed(destination))
        return ActionResult::BadPlace;

    bool const hadNote = _notes.contains(spawn.SpawnId);
    if (hadNote && !RemoveNote(spawn.SpawnId))
        return ActionResult::DbError;

    bool const stored = StoreTeleport(actor, spawn, destination);
    lock.unlock();

    if (hadNote || stored)
        NotifySpawnChanged(spawn.SpawnId);
    return stored ? ActionResult::Ok : ActionResult::DbError;
}

ActionResult GameObjectSettingsMgr::SetNote(GameObjectSettings::ActorFacts const& actor,
    GameObjectSettings::SpawnFacts const& spawn, std::string_view rawTitle, std::string_view rawText)
{
    std::unique_lock lock(_lock);
    ActionResult const allowed = CheckMenuAction(actor, spawn);
    if (allowed != ActionResult::Ok)
        return allowed;

    GameObjectNote note;
    switch (GameObjectNoteText::NormalizeTitle(rawTitle, note.Title))
    {
        case GameObjectNoteText::Verdict::Ok:
        case GameObjectNoteText::Verdict::Empty:
            break;
        case GameObjectNoteText::Verdict::TooLong:
            return ActionResult::TitleTooLong;
        case GameObjectNoteText::Verdict::Invalid:
            return ActionResult::TitleInvalid;
    }

    switch (GameObjectNoteText::Normalize(rawText, note.Text))
    {
        case GameObjectNoteText::Verdict::Ok:
            break;
        case GameObjectNoteText::Verdict::Empty:
            return ActionResult::TextEmpty;
        case GameObjectNoteText::Verdict::TooLong:
            return ActionResult::TextTooLong;
        case GameObjectNoteText::Verdict::Invalid:
            return ActionResult::TextInvalid;
    }

    bool const hadTeleport = _teleports.contains(spawn.SpawnId);
    if (hadTeleport && !RemoveTeleport(spawn.SpawnId))
        return ActionResult::DbError;

    // When an edit of an existing note fails, the cache keeps the old note: the row was not replaced.
    bool const stored = _storage.SaveNote(spawn.SpawnId, note, { actor.BnetAccountId, actor.PlayerGuid });
    if (stored)
        _notes[spawn.SpawnId] = std::move(note);
    else
        TC_LOG_ERROR("roleplay", "Note of gameobject spawn {} was not saved: the database did not confirm the write", spawn.SpawnId);
    lock.unlock();

    if (hadTeleport || stored)
        NotifySpawnChanged(spawn.SpawnId);
    return stored ? ActionResult::Ok : ActionResult::DbError;
}

ActionResult GameObjectSettingsMgr::Clear(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn)
{
    std::unique_lock lock(_lock);
    ActionResult const allowed = CheckMenuAction(actor, spawn);
    if (allowed != ActionResult::Ok)
        return allowed;

    switch (GetBehavior(spawn.SpawnId))
    {
        case Behavior::None:
            return ActionResult::Ok;
        case Behavior::Teleport:
            if (!RemoveTeleport(spawn.SpawnId))
                return ActionResult::DbError;
            break;
        case Behavior::Note:
            if (!RemoveNote(spawn.SpawnId))
                return ActionResult::DbError;
            break;
    }
    lock.unlock();

    NotifySpawnChanged(spawn.SpawnId);
    return ActionResult::Ok;
}

ActionResult GameObjectSettingsMgr::SetTeleportAsStaff(GameObjectSettings::ActorFacts const& staff,
    GameObjectSettings::SpawnFacts const& spawn, GameObjectSettings::PlaceFacts const& destination)
{
    if (!spawn.SpawnId || !spawn.Exists)
        return ActionResult::NoTarget;
    if (ProtectedSpawn(spawn.SpawnId))
        return ActionResult::Busy;

    std::unique_lock lock(_lock);
    // Staff do not wipe the note of an author without a word: the command explains and stops.
    if (_notes.contains(spawn.SpawnId))
        return ActionResult::HasNote;

    if (!GameObjectSettingsPolicy::IsTeleportDestinationAllowed(destination))
        return ActionResult::BadPlace;

    if (!StoreTeleport(staff, spawn, destination))
        return ActionResult::DbError;
    lock.unlock();

    NotifySpawnChanged(spawn.SpawnId);
    return ActionResult::Ok;
}

Optional<GameObjectTeleport> GameObjectSettingsMgr::GetTeleport(ObjectGuid::LowType spawnId) const
{
    std::shared_lock lock(_lock);
    auto itr = _teleports.find(spawnId);
    if (itr == _teleports.end())
        return {};

    return itr->second;
}

Optional<GameObjectNote> GameObjectSettingsMgr::GetNote(ObjectGuid::LowType spawnId) const
{
    std::shared_lock lock(_lock);
    auto itr = _notes.find(spawnId);
    if (itr == _notes.end())
        return {};

    return itr->second;
}

std::vector<GameObjectSettingsMgr::UiEvent> GameObjectSettingsMgr::DrainUiEvents()
{
    std::vector<UiEvent> events;

    std::unique_lock lock(_lock);
    for (std::size_t taken = 0; taken < MaxUiEventsPerDrain && !_uiEvents.empty(); ++taken)
    {
        UiEvent const event = _uiEvents.front();
        _uiEvents.pop_front();

        if (event.Kind == UiEventKind::Menu)
        {
            auto selected = _selectedSpawns.find(event.PlayerGuid);
            if (selected == _selectedSpawns.end() || selected->second != event.SpawnId)
                continue;
        }

        events.push_back(event);
    }
    return events;
}

ActionResult GameObjectSettingsMgr::CheckMenuAction(GameObjectSettings::ActorFacts const& actor,
    GameObjectSettings::SpawnFacts const& spawn) const
{
    if (ProtectedSpawn(spawn.SpawnId))
        return ActionResult::Busy;
    auto selected = _selectedSpawns.find(actor.PlayerGuid);
    return GameObjectSettingsPolicy::CheckMenuAction(actor, spawn, _allowedTypes,
        GetAuthorBnetAccountId(spawn.SpawnId), selected != _selectedSpawns.end() ? selected->second : 0);
}

uint32 GameObjectSettingsMgr::GetAuthorBnetAccountId(ObjectGuid::LowType spawnId) const
{
    auto itr = _authors.find(spawnId);
    return itr != _authors.end() ? itr->second.BnetAccountId : 0;
}

Behavior GameObjectSettingsMgr::GetBehavior(ObjectGuid::LowType spawnId) const
{
    if (_notes.contains(spawnId))
        return Behavior::Note;

    return _teleports.contains(spawnId) ? Behavior::Teleport : Behavior::None;
}

void GameObjectSettingsMgr::QueueUiEvent(UiEventKind kind, ObjectGuid::LowType playerGuid, ObjectGuid::LowType spawnId)
{
    // One pending window of a kind per player, so a player who spams clicks cannot fill the queue for everyone.
    // A full queue means the world thread is not draining it; the player simply clicks again.
    auto pending = std::ranges::find_if(_uiEvents, [&](UiEvent const& event) { return event.PlayerGuid == playerGuid && event.Kind == kind; });
    if (pending != _uiEvents.end())
        pending->SpawnId = spawnId;
    else if (_uiEvents.size() < MaxUiEvents)
        _uiEvents.push_back({ playerGuid, spawnId, kind });
}

bool GameObjectSettingsMgr::StoreTeleport(GameObjectSettings::ActorFacts const& actor,
    GameObjectSettings::SpawnFacts const& spawn, GameObjectSettings::PlaceFacts const& destination)
{
    GameObjectTeleport teleport;
    teleport.MapId = destination.MapId;
    teleport.X = destination.X;
    teleport.Y = destination.Y;
    teleport.Z = destination.Z;
    teleport.Orientation = destination.Orientation;
    teleport.RpPhaseId = destination.RpPhaseId;

    if (!_storage.SaveTeleport(spawn.SpawnId, spawn.Entry, actor.AccountId, teleport))
    {
        TC_LOG_ERROR("roleplay", "Teleport of gameobject spawn {} was not saved: the database did not confirm the write", spawn.SpawnId);
        return false;
    }

    _teleports[spawn.SpawnId] = teleport;
    return true;
}

bool GameObjectSettingsMgr::RemoveTeleport(ObjectGuid::LowType spawnId)
{
    if (!_storage.DeleteTeleport(spawnId))
    {
        TC_LOG_ERROR("roleplay", "Teleport of gameobject spawn {} was not removed: the database did not confirm the delete", spawnId);
        return false;
    }

    _teleports.erase(spawnId);
    return true;
}

bool GameObjectSettingsMgr::RemoveNote(ObjectGuid::LowType spawnId)
{
    if (!_storage.DeleteNote(spawnId))
    {
        TC_LOG_ERROR("roleplay", "Note of gameobject spawn {} was not removed: the database did not confirm the delete", spawnId);
        return false;
    }

    _notes.erase(spawnId);
    return true;
}

void GameObjectSettingsMgr::EraseBehavior(ObjectGuid::LowType spawnId)
{
    // Every behaviour this server stored is in the cache, so a spawn without one costs no query.
    // A row written by hand is unknown until the next startup, which also removes it if its spawn is gone.
    // Nobody waits for the outcome on the spawn and delete paths, so a failure is only logged.
    if (_teleports.erase(spawnId) && !_storage.DeleteTeleport(spawnId))
        TC_LOG_ERROR("roleplay", "Teleport of gameobject spawn {} was not deleted from the database", spawnId);

    if (_notes.erase(spawnId) && !_storage.DeleteNote(spawnId))
        TC_LOG_ERROR("roleplay", "Note of gameobject spawn {} was not deleted from the database", spawnId);

    if (_undeletedSpawnIds.erase(spawnId))
    {
        bool const teleportDeleted = _storage.DeleteTeleport(spawnId);
        bool const noteDeleted = _storage.DeleteNote(spawnId);
        if (!teleportDeleted || !noteDeleted)
            TC_LOG_ERROR("roleplay", "Settings left by a deleted gameobject on spawn id {} were not deleted from the database", spawnId);
    }
}

void GameObjectSettingsMgr::NotifySpawnChanged(ObjectGuid::LowType spawnId) const
{
    if (_spawnChangedHandler)
        _spawnChangedHandler(spawnId);
}
