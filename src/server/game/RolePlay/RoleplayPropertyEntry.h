#ifndef RPS_ROLEPLAY_PROPERTY_ENTRY_H
#define RPS_ROLEPLAY_PROPERTY_ENTRY_H

#include "Define.h"
#include "Position.h"
#include <optional>

class Housing;
class Player;

namespace RpsProperty::Arrival
{
    // A copy of the committed override, safe on map threads as well.
    TC_GAME_API std::optional<Position> Get(uint64 propertyId);

    // WORLD only. The caller handles the higher-priority reconnect position.
    void Initialize();
    void Update();
    void Forget(uint64 propertyId);
    Position Destination(Housing const& house, uint64 unitId);
    TC_GAME_API void Set(Player& player, bool reset);
}

#endif
