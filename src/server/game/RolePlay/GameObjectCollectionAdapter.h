/*
 * Thin layer between the core and GameObjectCollectionMgr: gathers plain facts from Player
 * and GameObject, asks the manager and carries out its decision. The only place of the
 * gameobject collection that creates, moves and deletes gameobjects.
 *
 * Everything here except Load is for the world thread: gameobjects are changed on their maps
 * and the writes wait for the database. The reticle spell runs on a map thread and only queues
 * (GameObjectCollectionMgr::QueueReticle).
 */

#pragma once

#include "Common.h"
#include "GameObjectCollectionMgr.h"
#include "GameObjectCollectionPolicy.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Player;

namespace GameObjectCollectionAdapter
{
    using Result = GameObjectCollectionPolicy::Result;

    // A tile of the collection window.
    struct ItemView
    {
        uint32 Entry = 0;
        // Same name the player sees in the tooltip of the gameobject.
        std::string Name;
        // Model of the template (GameObjectDisplayInfo.FileDataID), 0 when it has none.
        uint32 FileDataId = 0;
        uint32 Stored = 0;
        uint32 Placed = 0;
        // Starred by the player in the collection window.
        bool Favorite = false;
    };

    struct StateView
    {
        // Favorites first, then by name; at most MaxStateItems.
        std::vector<ItemView> Items;
        uint32 PlacedTotal = 0;
        uint32 PlacedLimit = 0;
    };

    // The gameobject a player is editing: the spawn they picked in the world settings mode.
    struct SelectedView
    {
        uint32 Entry = 0;
        std::string Name;
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        // Degrees.
        float Yaw = 0.0f;
        float Pitch = 0.0f;
        float Roll = 0.0f;
        float Scale = 1.0f;
        // Placed from a collection, not by a staff command or a blueprint.
        bool FromCollection = false;
    };

    // What a reticle click did.
    struct ReticleOutcome
    {
        GameObjectCollectionMgr::IntentKind Kind = GameObjectCollectionMgr::IntentKind::PlaceNew;
        Result Outcome = Result::Ok;
    };

    // Other owners of gameobject spawns (gameobject groups live in the scripts library). All optional.
    struct SpawnHooks
    {
        // False while the spawn must not be edited or deleted: its group is being transformed.
        std::function<bool(ObjectGuid::LowType /*spawnId*/)> CanEdit;
        std::function<void(ObjectGuid::LowType /*spawnId*/)> OnTransformSaved;
        std::function<void(ObjectGuid::LowType /*spawnId*/)> OnDeleted;
    };

    constexpr std::size_t MaxStateItems = 500;

    // Loads the collections from the database; once at startup, after the gameobject spawns.
    TC_GAME_API void Load();

    // Config Roleplay.Collection.*: the types a collection may hold, the limit of placed spawns per
    // account and the set granted once to an account without a collection.
    TC_GAME_API void Configure(GameObjectCollectionPolicy::TypeSet const& types, uint32 maxPlacedPerAccount,
        std::vector<std::pair<uint32 /*entry*/, uint32 /*count*/>> starterSet);

    // Startup check: logs an error when the reticle spell or its script binding is not installed.
    TC_GAME_API void ValidatePlaceSpell();

    // Set once at startup.
    TC_GAME_API void SetSpawnHooks(SpawnHooks hooks);

    // Grants the starter set to an account without a collection and teaches the reticle spell.
    TC_GAME_API void OnLogin(Player* player);

    TC_GAME_API StateView GetState(Player const* player);
    // The collection of any account, for staff; names in the given locale.
    TC_GAME_API StateView GetState(uint32 bnetAccountId, LocaleConstant locale);

    // Empty when the player has no selected gameobject, the mode is off or they are not its author.
    TC_GAME_API Optional<SelectedView> GetSelected(Player const* player);

    // A spawn of this gameobject type can be moved by its author and taken into the collection.
    TC_GAME_API bool CanPickUp(uint32 type);

    // Stars or unstars a template of the player's collection; the star is kept per Battle.net account.
    TC_GAME_API Result SetFavorite(Player const* player, uint32 entry, bool favorite);

    // What the next reticle click of the player does.
    TC_GAME_API Result PrepareNew(Player const* player, uint32 entry);
    TC_GAME_API Result PrepareMove(Player const* player);
    // Sends the player the model the reticle spell draws at the cursor: of the template `entry`, or of
    // the selected spawn when `entry` is 0. The client draws the model it has when the aim starts, so
    // the window asks for it before the reticle button is pressed; Prepare* send it once more.
    TC_GAME_API void ShowReticleModel(Player const* player, uint32 entry);

    // A reticle click handed out by GameObjectCollectionMgr::DrainReticleRequests. Empty when the
    // player prepared nothing: then nothing happened.
    TC_GAME_API Optional<ReticleOutcome> HandleReticle(Player* player, GameObjectCollectionMgr::ReticleRequest const& request);

    // Edits of the selected gameobject, by its author.
    // `direction` is "F", "B", "L", "R", "UP" or "DOWN", relative to where the player looks.
    TC_GAME_API Result Nudge(Player* player, std::string_view direction, float step);
    // Degrees, added to the current angles.
    TC_GAME_API Result Rotate(Player* player, float yaw, float pitch, float roll);
    // Puts the gameobject upright: pitch and roll 0, the yaw stays.
    TC_GAME_API Result ResetRotation(Player* player);
    TC_GAME_API Result SetScale(Player* player, float scale);

    // Takes the selected gameobject into the collection of its author; its teleport or note goes with the spawn.
    TC_GAME_API Result PickUp(Player* player);

    // Staff commands; `taken` gets how many were there to remove.
    TC_GAME_API Result Grant(uint32 bnetAccountId, uint32 entry, uint32 count);
    TC_GAME_API Result Take(uint32 bnetAccountId, uint32 entry, uint32 count, uint32* taken = nullptr);
}
