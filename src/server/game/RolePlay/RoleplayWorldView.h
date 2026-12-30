#ifndef RPS_WORLD_VIEW_H
#define RPS_WORLD_VIEW_H

#include "Define.h"

class Player;
class WorldSession;

namespace RpsWorldDecor::View
{
    // Only the client enters a neighborhood. All authorization, coordinates,
    // map instances and saved locations keep using the real continent.
    bool Eligible(Player const& player);
    bool Ready(Player const& player);
    uint32 WireMap(WorldSession const& session, uint32 real);
}
#endif
