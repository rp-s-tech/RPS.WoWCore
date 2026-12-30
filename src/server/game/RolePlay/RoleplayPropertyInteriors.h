#ifndef RPS_ROLEPLAY_PROPERTY_INTERIORS_H
#define RPS_ROLEPLAY_PROPERTY_INTERIORS_H

#include "RoleplayPropertyMarket.h"

namespace RpsProperty::Market
{
    void ListInteriors(Player& player, Request const& request, Unit const* offer);
    void Recall(Player& player, Request const& request);
    void UpdateInteriors();
}

#endif
