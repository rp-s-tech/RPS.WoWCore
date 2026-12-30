#ifndef RPS_ROLEPLAY_PROPERTY_H
#define RPS_ROLEPLAY_PROPERTY_H

#include "Define.h"
#include "Position.h"
#include <optional>
#include <memory>
#include <vector>

class Player;
class WorldLocation;

namespace RpsProperty
{
    struct Record
    {
        uint64 Id;
        uint64 Owner;
        uint32 Account;
        uint32 Profile;
        uint32 MapId;
    };

    // Issued by the world service after checking a live entrance. Source identifies
    // that interaction, never a client-supplied map position or player GUID.
    struct Visit
    {
        uint64 UnitId = 0;
        uint64 PropertyId = 0;
        uint32 Generation = 0;
        uint64 Source = 0;
        bool Preview = false;
        bool Guest = false;
        uint8 Kind = 0;
        uint64 Spawn = 0;
        uint32 Entry = 0;
        // Server-only continuation. No live door interaction survives logout.
        std::optional<Position> ResumeAt = std::nullopt;
        // Only a deliberate admission by staff permission sets this. Never persisted.
        bool StaffEntry = false;
    };

    TC_GAME_API bool Enabled();
    // WORLD only. A returning character first loads the safe outdoor position.
    TC_GAME_API void ResumeOnLogin(Player& player);
    void OnLoginScreen(Player& player, int32 clientMap, bool showing);
    TC_GAME_API void CancelResume(Player& player);
    TC_GAME_API bool WmoEnabled();
    // WORLD only, before unloading an empty map awaiting a worldport ACK.
    bool HasIncomingTransfer(uint64 propertyId, uint32 mapId, uint32 instanceId);
    TC_GAME_API void Initialize();
    TC_GAME_API void Update();
    TC_GAME_API std::vector<Record> List(Player const& player);
    TC_GAME_API Record const* Lookup(uint64 id);
    TC_GAME_API bool CanVisit(Player const& player, Visit const& visit, bool atSource);
    TC_GAME_API WorldLocation const* ReturnPoint(Player const& player);

    // World thread only. The caller commits storage and publishes its verified result.
    TC_GAME_API void EnsureNextId(uint64 next);
    TC_GAME_API uint32 FindProfile(Player const& player);
    TC_GAME_API bool Reserve(Player& buyer, uint32 mapId, Record& record);
    TC_GAME_API void FinishReserve(Record const& record, bool success);
    TC_GAME_API bool IsInUse(uint64 id);
    // Checked by the editor and map threads, including the bounded evacuation
    // period before an exclusive transfer can start.
    TC_GAME_API bool IsClosing(uint64 id);
    TC_GAME_API void CloseVisits(uint64 id);
    TC_GAME_API void CancelClose(uint64 id);
    TC_GAME_API bool LockForSale(uint64 id);
    TC_GAME_API void FinishSale(uint64 id, bool success, bool retainOwnership = false);

    // Lifetime spans the queued statement, including retries in the DB worker.
    struct SceneWrite;
    std::shared_ptr<SceneWrite> TrackWrite(uint64 id);
}

#endif
