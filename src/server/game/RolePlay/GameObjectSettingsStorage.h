/*
 * Persistence boundary of GameObjectSettingsMgr. The manager talks only to this
 * interface, so unit tests can replace the database with an in-memory fake.
 */

#pragma once

#include "Define.h"
#include "ObjectGuid.h"
#include "Optional.h"

#include <string>
#include <unordered_map>

// Who placed a gameobject spawn. Zeros mean "unknown": the spawn predates tracking or came from SQL.
struct GameObjectAuthor
{
    uint32 BnetAccountId = 0;
    ObjectGuid::LowType PlayerGuid = 0;
};

// Where a click on a gameobject spawn takes the player.
struct GameObjectTeleport
{
    uint32 MapId = 0;
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float Orientation = 0.0f;
    // Client phase added after the jump. Only rows of the old Lua gobtele carry one.
    uint32 LegacyPhase = 0;
    // RP phase the player is moved into before the jump, 0 for the common world.
    // Empty in rows older than RP phases: the player keeps the current phase.
    Optional<uint64> RpPhaseId;

    friend bool operator==(GameObjectTeleport const&, GameObjectTeleport const&) = default;
};

// What a click on a gameobject spawn shows, as the author wrote it.
struct GameObjectNote
{
    // May be empty: the window then has a title of its own.
    std::string Title;
    std::string Text;

    friend bool operator==(GameObjectNote const&, GameObjectNote const&) = default;
};

class TC_GAME_API IGameObjectSettingsStorage
{
public:
    using AuthorMap = std::unordered_map<ObjectGuid::LowType, GameObjectAuthor>;
    using TeleportMap = std::unordered_map<ObjectGuid::LowType, GameObjectTeleport>;
    using NoteMap = std::unordered_map<ObjectGuid::LowType, GameObjectNote>;

    virtual ~IGameObjectSettingsStorage() = default;

    virtual AuthorMap LoadAuthors() = 0;

    // Author writes are queued, not confirmed: spawn and delete paths must not wait for the database.
    virtual void SaveAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author) = 0;
    virtual void DeleteAuthor(ObjectGuid::LowType spawnId) = 0;

    virtual TeleportMap LoadTeleports() = 0;

    // Teleport writes wait for the database. True only when it is known to hold the requested state.
    virtual bool SaveTeleport(ObjectGuid::LowType spawnId, uint32 entry, uint32 accountId, GameObjectTeleport const& teleport) = 0;
    virtual bool DeleteTeleport(ObjectGuid::LowType spawnId) = 0;

    virtual NoteMap LoadNotes() = 0;

    // Note writes wait for the database like teleport writes. `setBy` is who saved the note.
    virtual bool SaveNote(ObjectGuid::LowType spawnId, GameObjectNote const& note, GameObjectAuthor const& setBy) = 0;
    virtual bool DeleteNote(ObjectGuid::LowType spawnId) = 0;

    // Startup only: the world database still has the row of the spawn. A check that failed answers
    // true, so nothing is deleted on a doubt.
    virtual bool SpawnRowExists(ObjectGuid::LowType spawnId) = 0;
};

// Authors and notes: roleplay database, tables gameobject_extra and gameobject_note.
// Teleports: world database, table gameobject_teleport.
class TC_GAME_API GameObjectSettingsDatabaseStorage final : public IGameObjectSettingsStorage
{
public:
    AuthorMap LoadAuthors() override;
    void SaveAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author) override;
    void DeleteAuthor(ObjectGuid::LowType spawnId) override;

    TeleportMap LoadTeleports() override;
    bool SaveTeleport(ObjectGuid::LowType spawnId, uint32 entry, uint32 accountId, GameObjectTeleport const& teleport) override;
    bool DeleteTeleport(ObjectGuid::LowType spawnId) override;

    NoteMap LoadNotes() override;
    bool SaveNote(ObjectGuid::LowType spawnId, GameObjectNote const& note, GameObjectAuthor const& setBy) override;
    bool DeleteNote(ObjectGuid::LowType spawnId) override;

    bool SpawnRowExists(ObjectGuid::LowType spawnId) override;
};
