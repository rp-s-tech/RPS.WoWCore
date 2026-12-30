#ifndef RPS_ROLEPLAY_PROPERTY_WMO_H
#define RPS_ROLEPLAY_PROPERTY_WMO_H

#include "Define.h"

class HouseInteriorMap;
class Player;
struct Position;
namespace Trinity { struct VisibleNotifier; }

namespace RpsProperty::Wmo
{
    // Client-only DB2 identities. The persisted entry hall stays unchanged.
    inline constexpr uint32 RoomId = 5001;
    TC_GAME_API bool Initialize();
    void PublishClientData();
    bool DiscoverBounds(Position const& origin, float minZ, float maxZ, Position& lower, Position& upper);
    bool PublishRoom(Position const& origin, Position const& lower, Position const& upper);
    void VisitRoom(Trinity::VisibleNotifier& notifier);
    TC_GAME_API void Update();
    TC_GAME_API void Add(Player& owner, uint32 entry);
    TC_GAME_API void Remove(Player& owner, uint64 propertyId = 0);

    // World thread. A transfer publishes a shell only after its receipt is verified.
    TC_GAME_API bool HasShell(uint64 propertyId);
    bool GetBounds(Position& lower, Position& upper);
    bool IsPending(uint64 propertyId);
    void PublishCopy(uint64 source, uint64 target);
    void Forget(uint64 propertyId);

    // Called while forming / clearing the logical room of a custom interior.
    bool Spawn(HouseInteriorMap& map);
    void Despawn(HouseInteriorMap& map);
}

#endif
