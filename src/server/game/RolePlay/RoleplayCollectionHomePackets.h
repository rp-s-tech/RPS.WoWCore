#ifndef RPS_COLLECTION_HOME_PACKETS_H
#define RPS_COLLECTION_HOME_PACKETS_H

#include "ObjectGuid.h"
#include <vector>

class Housing;
class Player;
namespace WorldPackets::Housing
{
    class HousingDecorPlace;
    class HousingDecorMove;
    class HousingDecorRemove;
    class HousingDecorLock;
    class HousingDecorSetDyeSlots;
    class HousingDecorDeleteFromStorage;
}

namespace RpsCollection::HomePackets
{
    // WORLD only, after the native house ownership check. False continues the native operation.
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorPlace const& packet);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorMove const& packet);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorRemove const& packet);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorLock const& packet);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorSetDyeSlots const& packet);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorDeleteFromStorage const& packet);
    bool BlockRoomRemoval(Housing const& house, ObjectGuid room, std::vector<ObjectGuid> const& column);
    void RefreshCatalog(Player& player, Housing const& house);
    void EndEditor(Player& player);
}

#endif
