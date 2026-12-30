/*
 * Per-spawn gameobject settings kept in memory: who placed each persistent gameobject,
 * what a click on it does (a teleport or a note), which spawn each player is configuring
 * in the world settings mode and the windows waiting to be opened. Knows nothing about Player,
 * GameObject or ObjectMgr; callers pass plain ids and facts, persistence goes through
 * IGameObjectSettingsStorage.
 */

#pragma once

#include "Define.h"
#include "Duration.h"
#include "GameObjectSettingsFacts.h"
#include "GameObjectSettingsPolicy.h"
#include "GameObjectSettingsStorage.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <deque>
#include <functional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class TC_GAME_API GameObjectSettingsMgr
{
public:
    enum class UiEventKind : uint8
    {
        Menu,   // the settings menu of the spawn the player picked
        Note    // the note of the spawn the player clicked
    };

    // A window to open for a player. Clicks arrive on map threads, windows open from the world thread.
    struct UiEvent
    {
        ObjectGuid::LowType PlayerGuid = 0;
        ObjectGuid::LowType SpawnId = 0;
        UiEventKind Kind = UiEventKind::Menu;
    };

    static constexpr std::size_t MaxUiEvents = 1000;
    static constexpr std::size_t MaxUiEventsPerDrain = 50;
    // Switching the mode resends gameobject flags to the player, so it is not free to spam.
    static constexpr Milliseconds ModeToggleInterval = 2s;

    explicit GameObjectSettingsMgr(IGameObjectSettingsStorage& storage);

    // Server-wide instance on top of the roleplay database.
    static GameObjectSettingsMgr& Instance();

    // Replaces the cache with what storage has. A teleport or a note is loaded only for a spawn the
    // core loaded (`spawnLoaded`). It is deleted from storage when the spawn row is gone as well:
    // then the spawn id may go to a new gameobject. Notes are cleaned like typed text; a note that
    // is not text is not loaded, a title that is not one is dropped.
    void Load(std::function<bool(ObjectGuid::LowType /*spawnId*/)> const& spawnLoaded);

    // A new spawn got its author: every path that creates a persistent gameobject calls this.
    // The spawn id starts a new life, so a behaviour left on it by a previous gameobject is removed.
    void RecordAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author);

    // Same, for a caller that already wrote the author row inside its own transaction.
    void OnAuthorSaved(ObjectGuid::LowType spawnId, GameObjectAuthor const& author);

    // The spawn row is gone: forget everything stored for this spawn id.
    void OnSpawnDeleted(ObjectGuid::LowType spawnId);

    // Cache only for a locked, committed collection spawn. Null removes the author.
    void ApplyCommittedSpawn(ObjectGuid::LowType spawnId, GameObjectAuthor const* author);

    // Unknown author (zeros) when nothing is recorded for the spawn.
    GameObjectAuthor GetAuthor(ObjectGuid::LowType spawnId) const;

    // Gameobject types the settings mode works on (config Roleplay.WorldSettings.GameObjectTypes).
    void SetAllowedTypes(GameObjectSettingsPolicy::TypeSet const& types);

    // Gameobject types a collection may hold (config Roleplay.Collection.GameObjectTypes). In the mode their
    // author gets the menu as well, to move the spawn or take it back; a teleport and a note stay with
    // the types of SetAllowedTypes.
    void SetCollectionTypes(GameObjectSettingsPolicy::TypeSet const& types);

    // The type is one a teleport or a note can be set on.
    bool CanSetBehavior(uint32 type) const;

    // A player's click on a gameobject. On OpenMenu the spawn becomes the player's selection and
    // the menu is queued; on ShowNote the note window is queued. One pending window of a kind per
    // player. No other decision changes state.
    GameObjectSettingsPolicy::UseDecision DecideUse(GameObjectSettings::ActorFacts const& actor,
        GameObjectSettings::SpawnFacts const& spawn);

    // The adapter verifies template and feature eligibility. Unlike regular settings,
    // the spawn bridge requires the character that placed the object.
    bool OpenPassiveWmoMenu(GameObjectSettings::ActorFacts const& actor, ObjectGuid::LowType spawnId);

    // Makes the spawn the player's selection without a click: the player has just placed it.
    // The caller answers for the player being its author.
    void SelectSpawn(ObjectGuid::LowType playerGuid, ObjectGuid::LowType spawnId);

    // The spawn the player picked by a click in the settings mode. 0 when nothing is picked or the mode is off.
    ObjectGuid::LowType GetSelectedSpawn(GameObjectSettings::ActorFacts const& actor) const;

    // The settings mode was switched.
    void ClearSelection(ObjectGuid::LowType playerGuid);

    // False when the player switched the mode less than ModeToggleInterval ago; a refused attempt
    // does not prolong the wait.
    bool AllowModeToggle(ObjectGuid::LowType playerGuid, TimePoint now);

    // The player went offline: nothing is kept for them.
    void OnPlayerLogout(ObjectGuid::LowType playerGuid);

    // What the click rule needs about a spawn of the given gameobject type.
    GameObjectSettings::SpawnClickFacts GetClickFacts(ObjectGuid::LowType spawnId, uint32 type) const;

    // Called with the spawn id whenever the author or the behaviour of a spawn changed, after the
    // change is in place and outside the lock. Set once at startup.
    void SetSpawnChangedHandler(std::function<void(ObjectGuid::LowType /*spawnId*/)> handler);

    // Actions of the settings menu. `spawn` describes the actor's selected spawn as it is now.
    // The cache changes only after storage confirmed the write.
    GameObjectSettingsPolicy::ActionResult SetTeleport(GameObjectSettings::ActorFacts const& actor,
        GameObjectSettings::SpawnFacts const& spawn, GameObjectSettings::PlaceFacts const& destination);
    // `rawTitle` and `rawText` are what the actor typed: they are checked and cleaned by GameObjectNoteText.
    GameObjectSettingsPolicy::ActionResult SetNote(GameObjectSettings::ActorFacts const& actor,
        GameObjectSettings::SpawnFacts const& spawn, std::string_view rawTitle, std::string_view rawText);
    // Removes the behaviour of the spawn: its default action works again.
    GameObjectSettingsPolicy::ActionResult Clear(GameObjectSettings::ActorFacts const& actor,
        GameObjectSettings::SpawnFacts const& spawn);

    // Staff command .gob tele: any existing spawn, whoever its author is, unless it carries a note.
    // The command checks the staff rights, the RP phase of the spawn and its own list of gameobject types.
    GameObjectSettingsPolicy::ActionResult SetTeleportAsStaff(GameObjectSettings::ActorFacts const& staff,
        GameObjectSettings::SpawnFacts const& spawn, GameObjectSettings::PlaceFacts const& destination);

    Optional<GameObjectTeleport> GetTeleport(ObjectGuid::LowType spawnId) const;
    // The stored note, not escaped for display.
    Optional<GameObjectNote> GetNote(ObjectGuid::LowType spawnId) const;

    // Hands out the oldest queued events, at most MaxUiEventsPerDrain per call. Menu events
    // of players who dropped their selection in the meantime are discarded on the way.
    std::vector<UiEvent> DrainUiEvents();

private:
    // The helpers below expect _lock to be held by the caller.
    // 0 when the author of the spawn is unknown.
    uint32 GetAuthorBnetAccountId(ObjectGuid::LowType spawnId) const;
    GameObjectSettingsPolicy::ActionResult CheckMenuAction(GameObjectSettings::ActorFacts const& actor,
        GameObjectSettings::SpawnFacts const& spawn) const;
    GameObjectSettings::Behavior GetBehavior(ObjectGuid::LowType spawnId) const;
    void QueueUiEvent(UiEventKind kind, ObjectGuid::LowType playerGuid, ObjectGuid::LowType spawnId);
    // Confirmed writes: false when the database did not confirm, then the cache is unchanged.
    bool StoreTeleport(GameObjectSettings::ActorFacts const& actor, GameObjectSettings::SpawnFacts const& spawn,
        GameObjectSettings::PlaceFacts const& destination);
    bool RemoveTeleport(ObjectGuid::LowType spawnId);
    bool RemoveNote(ObjectGuid::LowType spawnId);
    // Forgets the teleport and the note of a spawn id on the paths where nobody waits for the database.
    void EraseBehavior(ObjectGuid::LowType spawnId);
    // Expects _lock to be released.
    void NotifySpawnChanged(ObjectGuid::LowType spawnId) const;

    IGameObjectSettingsStorage& _storage;
    std::function<void(ObjectGuid::LowType)> _spawnChangedHandler;

    // Clicks arrive from several map threads at once and spawns are deleted from map threads too (Eluna),
    // so all state below is guarded.
    mutable std::shared_mutex _lock;
    IGameObjectSettingsStorage::AuthorMap _authors;
    IGameObjectSettingsStorage::TeleportMap _teleports;
    IGameObjectSettingsStorage::NoteMap _notes;
    // Spawn ids whose behaviour rows could not be deleted at startup. The rows get another try
    // when the id goes to a new gameobject, so it does not inherit them after the next restart.
    std::unordered_set<ObjectGuid::LowType> _undeletedSpawnIds;
    GameObjectSettingsPolicy::TypeSet _allowedTypes;
    GameObjectSettingsPolicy::TypeSet _collectionTypes;
    std::unordered_map<ObjectGuid::LowType /*playerGuid*/, ObjectGuid::LowType /*spawnId*/> _selectedSpawns;
    std::unordered_map<ObjectGuid::LowType /*playerGuid*/, TimePoint> _modeToggles;
    std::deque<UiEvent> _uiEvents;
};

#define sGameObjectSettingsMgr GameObjectSettingsMgr::Instance()
