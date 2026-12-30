#ifndef RPS_ROLEPLAY_WORLD_PLOT_H
#define RPS_ROLEPLAY_WORLD_PLOT_H

#include "Define.h"

class Player;
struct Position;

namespace RpsWorldDecor::Plot
{
    // The old fixed DB2 plot occupied slot zero. Clients can still have
    // that record cached. The moving slot must have no matching static plot.
    inline constexpr uint8 MovingIndex = 1;
    inline constexpr uint32 RoomId = 5002;
    inline constexpr float HalfSize = 500.0f;

    // Initialize after HousingMgr. The caller owns CurrentHouse, permissions,
    // the storage catalog and the lifetime of the authenticated editing session.
    TC_GAME_API bool Initialize();
    TC_GAME_API bool Spawn(Player& player, Position const& origin);
    TC_GAME_API void Enter(Player& player);
    TC_GAME_API void Despawn(Player& player);
    // MAP can check for a live plot without reading WORLD's editor sessions.
    bool HasProjection(Player const& player);
    // Drop bookkeeping when the client disconnected before Despawn.
    void Forget(uint64 owner);
}

#endif
