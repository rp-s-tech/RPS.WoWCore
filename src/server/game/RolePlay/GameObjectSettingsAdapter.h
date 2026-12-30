/*
 * Thin layer between the core and GameObjectSettingsMgr: gathers plain facts from Player
 * and GameObject, asks the manager and carries out its decision. Owns the way the world
 * settings mode is stored on a player.
 */

#pragma once

#include "Define.h"
#include "GameObjectSettingsPolicy.h"
#include "GameObjectSettingsStorage.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <string>
#include <string_view>

class GameObject;
class Player;

namespace GameObjectSettingsAdapter
{
    inline constexpr uint32 MenuRange = 100;
    TC_GAME_API bool AcceptDecor(Player const& player, uint32 entry);
    TC_GAME_API bool CanSelectGo(Player const& player, GameObject const& go);
    TC_GAME_API void RefreshSelection(Player* player);
    TC_GAME_API void SendSelection(Player* player);
    void TryRemoteMenu(Player* player, ObjectGuid const& guid);
    // The gameobject a player is configuring from the settings menu.
    struct SelectedSpawn
    {
        ObjectGuid::LowType SpawnId = 0;
        uint32 Entry = 0;
        std::string Name;
        // The behaviour of the spawn: one of the two, or neither when a click runs its default action.
        Optional<GameObjectTeleport> Teleport;
        // The note as stored, not escaped for display.
        Optional<GameObjectNote> Note;
        // The type takes a teleport or a note (Roleplay.WorldSettings.GameObjectTypes).
        bool CanSetBehavior = false;
        // The spawn can be moved and taken into the gameobject collection (Roleplay.Collection.GameObjectTypes).
        bool CanPickUp = false;
        // Read-only UI hints. Only WORLD can inspect live models and group snapshots.
        bool CanConvertDecor = false;
        bool CanEditGo = false;
        Optional<bool> Grouped;
    };

    // What the note window of a gameobject shows, ready for a client: bars are doubled
    // (GameObjectNoteText::EscapeForDisplay).
    struct NoteView
    {
        // The title the author wrote, or a title of the window's own when there is none.
        std::string Title;
        std::string Text;
    };

    // Loads all settings from the databases; once at startup, after the gameobject spawns.
    TC_GAME_API void Load();

    // Startup check: logs an error when the mode aura spell or its script binding is not installed.
    TC_GAME_API void ValidateModeSpell();

    // The world settings mode of the player (.worldsettings).
    TC_GAME_API bool IsModeActive(Player const* player);

    // Switching the mode either way drops the player's selected gameobject.
    // The mode stays off when the aura cannot be applied, e.g. on a dead player.
    TC_GAME_API void SetModeActive(Player* player, bool active);

    // A gameobject enters the world: the facts the click rule needs are put on the object.
    TC_GAME_API void OnAddToWorld(GameObject* go);

    // Rebuild per-viewer click facts after a world-thread change to a spawn's behaviour.
    TC_GAME_API void RefreshSpawn(ObjectGuid::LowType spawnId);

    // Adjusts the DynamicFlags the core computed for one viewer of the gameobject: decor without an action
    // of its own is clickable only when the spawn has a behaviour or the viewer is configuring it.
    // Runs for every viewer on map threads, so it reads only the gameobject and the viewer (the mode
    // aura included): no manager lock, no database.
    TC_GAME_API void ApplyClickState(uint32& dynamicFlags, GameObject const* go, Player const* viewer);

    // The mode of the player was switched: the gameobjects they may configure change their look, for
    // them alone. One packet, built from what the client has in sight. Runs on the thread that updates
    // the player (the mode aura changes there).
    TC_GAME_API void SendOwnClickStates(Player* player);

    // A player's click, straight from GameObject::Use (may run on a map thread).
    // Returns true when the default action of the gameobject must not run.
    TC_GAME_API bool HandleUse(Player* player, GameObject const* go);

    // Shared by use and report-only interactions for the author's passive WMO.
    TC_GAME_API bool HandlePassiveWmoUse(Player* player, GameObject const* go);

    // How the server learns of a click on a mailbox. The client opens mail by itself, reports the use and
    // asks for the mail list, and it throttles that request for seconds.
    enum class MailboxSignal
    {
        ReportedUse,
        MailListRequest
    };

    // In the world settings mode the author of a mailbox gets its menu on every click, and the mail window
    // stays open. The mail list request opens the menu only while no client has reported a mailbox use.
    // May run on a map thread.
    TC_GAME_API void HandleMailboxClick(Player* player, GameObject const* mailbox, MailboxSignal signal);

    // Empty when the player has no selected gameobject, the mode is off or the spawn is gone.
    TC_GAME_API Optional<SelectedSpawn> GetSelectedSpawn(Player const* player);

    // Actions of the settings menu on the selected gameobject. They are for the world thread only:
    // they wait for the database and then update the live gameobject on its map.
    // The destination is the spot and the RP phase the player stands in.
    TC_GAME_API GameObjectSettingsPolicy::ActionResult SetTeleportHere(Player const* player);
    TC_GAME_API GameObjectSettingsPolicy::ActionResult SetNote(Player const* player, std::string_view title, std::string_view text);
    TC_GAME_API GameObjectSettingsPolicy::ActionResult ClearBehavior(Player const* player);

    // The note of a spawn as its window shows it; empty when the note is gone.
    TC_GAME_API Optional<NoteView> GetNoteView(ObjectGuid::LowType spawnId);

    // Staff command .gob tele: the same teleport on any spawn; rights are the command's business.
    TC_GAME_API GameObjectSettingsPolicy::ActionResult SetTeleportAsStaff(Player const* staff, ObjectGuid::LowType spawnId);

    // Error code of a failed action as Lua scripts know it, e.g. "NO_MODE"; nullptr for Ok.
    TC_GAME_API char const* GetErrorCode(GameObjectSettingsPolicy::ActionResult result);
}
