#ifndef RPS_WORLD_DECOR_ACTIONS_H
#define RPS_WORLD_DECOR_ACTIONS_H

#include "Define.h"

class Player;
class ObjectGuid;
namespace RpsWorldDecor::Store { struct Record; }
namespace WorldPackets::Housing
{
    class HousingDecorPlace;
    class HousingDecorMove;
    class HousingDecorRemove;
    class HousingDecorLock;
    class HousingDecorSetDyeSlots;
}

namespace RpsWorldDecor::Actions
{
    Store::Record const* EditablePlacement(Player const& player, uint64 id, ObjectGuid decor);
    bool Dye(Player& player, WorldPackets::Housing::HousingDecorSetDyeSlots const& packet);
    // WORLD only. A true result consumes the packet, including rejected or stale world edits.
    bool Place(Player& player, WorldPackets::Housing::HousingDecorPlace const& packet);
    bool Move(Player& player, WorldPackets::Housing::HousingDecorMove const& packet);
    bool Remove(Player& player, WorldPackets::Housing::HousingDecorRemove const& packet);
    bool Lock(Player& player, WorldPackets::Housing::HousingDecorLock const& packet);
}

#endif
