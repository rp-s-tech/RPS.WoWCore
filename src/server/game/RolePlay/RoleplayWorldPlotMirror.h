#ifndef RPS_ROLEPLAY_WORLD_PLOT_MIRROR_H
#define RPS_ROLEPLAY_WORLD_PLOT_MIRROR_H

#include "ObjectGuid.h"

class Player;

namespace RpsWorldDecor::Plot
{
    ObjectGuid NeighborhoodGuid(Player const& player);
    // A cached world-editor destination can outlive the plot and its map.
    bool IsSynthetic(ObjectGuid guid);
    void SendMirror(Player& player);
    bool SendRoster(Player& player, ObjectGuid requested);
    bool SendName(Player& player, ObjectGuid requested);
}

#endif
