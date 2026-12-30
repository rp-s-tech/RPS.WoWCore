#pragma once

#include "Define.h"
#include "Optional.h"
#include "RoleplayLayer.h"

class GameObject;
class Map;
class Player;
namespace RpsWorldDecor::Store { struct Record; }

namespace RpsCollection::Projection
{
    // WORLD only. The store owns the placement, the grid owns its current representation.
    bool Show(Map& map, RpsWorldDecor::Store::Record const& row);
    void Hide(uint64 id);
    bool VisibleTo(Player const& player, RpsWorldDecor::Store::Record const& row);

    // Safe on MAP. Read only the identity attached before the object entered the map.
    TC_GAME_API bool IsManaged(GameObject const& object);
    TC_GAME_API uint64 Id(GameObject const& object);
    Optional<RoleplayLayer::Context> ContextFor(GameObject const& object);
}
