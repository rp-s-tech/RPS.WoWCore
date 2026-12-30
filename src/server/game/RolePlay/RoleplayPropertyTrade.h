#ifndef RPS_ROLEPLAY_PROPERTY_TRADE_H
#define RPS_ROLEPLAY_PROPERTY_TRADE_H

#include "DatabaseEnvFwd.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyMarket.h"

namespace RpsProperty::Market
{
    bool StarterEnabled();
    bool HasOffer(Player const& player, Unit const& unit, Endpoint const& source);
    void AddTradeOptions(Fields& fields, Player const& player, Unit const& unit, Route const* route);
    bool ExpiredForRelease(Unit const& unit, uint64 now);
    // Appended to the same guarded unit mutation as the automatic archive.
    bool AppendExpiryReceipt(CharacterDatabaseTransaction const& tx, Unit const& oldUnit, Record const& scene);
}

#endif
