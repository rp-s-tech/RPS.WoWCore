#include "GameObjectSettingsStorage.h"
#include "DatabaseEnv.h"

IGameObjectSettingsStorage::AuthorMap GameObjectSettingsDatabaseStorage::LoadAuthors()
{
    AuthorMap authors;

    PreparedQueryResult result = RoleplayDatabase.Query(RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECTEXTRA));
    if (!result)
        return authors;

    authors.reserve(result->GetRowCount());
    do
    {
        Field* fields = result->Fetch();
        authors[fields[0].GetUInt64()] = { fields[1].GetUInt32(), fields[2].GetUInt64() };
    } while (result->NextRow());

    return authors;
}

void GameObjectSettingsDatabaseStorage::SaveAuthor(ObjectGuid::LowType spawnId, GameObjectAuthor const& author)
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_GAMEOBJECTEXTRA);
    stmt->setUInt64(0, spawnId);
    stmt->setUInt32(1, author.BnetAccountId);
    stmt->setUInt64(2, author.PlayerGuid);
    RoleplayDatabase.Execute(stmt);
}

void GameObjectSettingsDatabaseStorage::DeleteAuthor(ObjectGuid::LowType spawnId)
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_GAMEOBJECTEXTRA);
    stmt->setUInt64(0, spawnId);
    RoleplayDatabase.Execute(stmt);
}

namespace
{
    // Columns of WORLD_SEL_GAMEOBJECT_TELEPORTS and WORLD_SEL_GAMEOBJECT_TELEPORT after the leading guid.
    GameObjectTeleport ReadTeleport(Field const* fields)
    {
        GameObjectTeleport teleport;
        teleport.MapId = fields[1].GetUInt32();
        teleport.X = fields[2].GetFloat();
        teleport.Y = fields[3].GetFloat();
        teleport.Z = fields[4].GetFloat();
        teleport.Orientation = fields[5].GetFloat();
        teleport.LegacyPhase = fields[6].GetUInt32();
        teleport.RpPhaseId = fields[7].GetUInt64OrNull();
        return teleport;
    }
}

IGameObjectSettingsStorage::TeleportMap GameObjectSettingsDatabaseStorage::LoadTeleports()
{
    TeleportMap teleports;

    PreparedQueryResult result = WorldDatabase.Query(WorldDatabase.GetPreparedStatement(WORLD_SEL_GAMEOBJECT_TELEPORTS));
    if (!result)
        return teleports;

    teleports.reserve(result->GetRowCount());
    do
    {
        Field* fields = result->Fetch();
        teleports[fields[0].GetUInt64()] = ReadTeleport(fields);
    } while (result->NextRow());

    return teleports;
}

bool GameObjectSettingsDatabaseStorage::SaveTeleport(ObjectGuid::LowType spawnId, uint32 entry, uint32 accountId, GameObjectTeleport const& teleport)
{
    WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_REP_GAMEOBJECT_TELEPORT);
    stmt->setUInt64(0, spawnId);
    stmt->setUInt32(1, entry);
    stmt->setUInt32(2, teleport.MapId);
    stmt->setFloat(3, teleport.X);
    stmt->setFloat(4, teleport.Y);
    stmt->setFloat(5, teleport.Z);
    stmt->setFloat(6, teleport.Orientation);
    stmt->setUInt32(7, accountId);
    stmt->setUInt32(8, teleport.LegacyPhase);
    if (teleport.RpPhaseId)
        stmt->setUInt64(9, *teleport.RpPhaseId);
    else
        stmt->setNull(9);
    WorldDatabase.DirectExecute(stmt);

    // DirectExecute does not report failures, so the row is read back: FLOAT columns return the written bits unchanged.
    stmt = WorldDatabase.GetPreparedStatement(WORLD_SEL_GAMEOBJECT_TELEPORT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = WorldDatabase.Query(stmt);
    return result && ReadTeleport(result->Fetch()) == teleport;
}

bool GameObjectSettingsDatabaseStorage::DeleteTeleport(ObjectGuid::LowType spawnId)
{
    WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_DEL_GAMEOBJECT_TELEPORT);
    stmt->setUInt64(0, spawnId);
    WorldDatabase.DirectExecute(stmt);

    // COUNT always returns a row, so an empty result means the check itself failed.
    stmt = WorldDatabase.GetPreparedStatement(WORLD_SEL_GAMEOBJECT_TELEPORT_COUNT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = WorldDatabase.Query(stmt);
    return result && result->Fetch()[0].GetUInt64() == 0;
}

IGameObjectSettingsStorage::NoteMap GameObjectSettingsDatabaseStorage::LoadNotes()
{
    NoteMap notes;

    PreparedQueryResult result = RoleplayDatabase.Query(RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECTNOTES));
    if (!result)
        return notes;

    notes.reserve(result->GetRowCount());
    do
    {
        Field* fields = result->Fetch();
        notes[fields[0].GetUInt64()] = { fields[1].GetString(), fields[2].GetString() };
    } while (result->NextRow());

    return notes;
}

bool GameObjectSettingsDatabaseStorage::SaveNote(ObjectGuid::LowType spawnId, GameObjectNote const& note, GameObjectAuthor const& setBy)
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_REP_GAMEOBJECTNOTE);
    stmt->setUInt64(0, spawnId);
    stmt->setString(1, note.Title);
    stmt->setString(2, note.Text);
    stmt->setUInt32(3, setBy.BnetAccountId);
    stmt->setUInt64(4, setBy.PlayerGuid);
    RoleplayDatabase.DirectExecute(stmt);

    // DirectExecute does not report failures, so the note is read back.
    stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECTNOTE);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    if (!result)
        return false;

    Field const* fields = result->Fetch();
    return fields[0].GetStringView() == note.Title && fields[1].GetStringView() == note.Text;
}

bool GameObjectSettingsDatabaseStorage::DeleteNote(ObjectGuid::LowType spawnId)
{
    RoleplayDatabasePreparedStatement* stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_DEL_GAMEOBJECTNOTE);
    stmt->setUInt64(0, spawnId);
    RoleplayDatabase.DirectExecute(stmt);

    // COUNT always returns a row, so an empty result means the check itself failed.
    stmt = RoleplayDatabase.GetPreparedStatement(Roleplay_SEL_GAMEOBJECTNOTE_COUNT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = RoleplayDatabase.Query(stmt);
    return result && result->Fetch()[0].GetUInt64() == 0;
}

bool GameObjectSettingsDatabaseStorage::SpawnRowExists(ObjectGuid::LowType spawnId)
{
    WorldDatabasePreparedStatement* stmt = WorldDatabase.GetPreparedStatement(WORLD_SEL_GAMEOBJECT_SPAWN_COUNT);
    stmt->setUInt64(0, spawnId);
    PreparedQueryResult result = WorldDatabase.Query(stmt);
    return !result || result->Fetch()[0].GetUInt64() != 0;
}
