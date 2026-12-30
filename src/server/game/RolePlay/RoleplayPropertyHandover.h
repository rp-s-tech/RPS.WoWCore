#ifndef RPS_ROLEPLAY_PROPERTY_HANDOVER_H
#define RPS_ROLEPLAY_PROPERTY_HANDOVER_H

#include "RoleplayPropertyMarket.h"

namespace RpsProperty::Market::Handover
{
    // One immutable quote for one party. An invitation retains the seller's
    // approved terms until the buyer confirms a separate, linked quote.
    struct Quote
    {
        Endpoint Source;
        uint64 Id = 0, Session = 0, UnitId = 0, PropertyId = 0, Owner = 0, Expires = 0, PaidUntil = 0;
        uint64 TemplateId = 0, InteriorId = 0, ArchiveId = 0;
        uint64 Balance = 0, WalletRevision = 0, After = 0;
        uint32 Account = 0, Revision = 0, Generation = 0, Amount = 0, MapId = 0;
        uint32 Price = 0;
        uint8 Contract = 0;
        RouteFlag Action = Buy;
        bool Furnished = false, Give = false;
        uint64 OfferId = 0, Peer = 0, From = 0, Placed = 0;
        uint32 PeerAccount = 0;
        std::string PeerName;
    };

    void Initialize();
    void Update(uint64 now);
    std::string Prepare(Player& actor, Request const& request, Unit const& unit, Quote& quote);
    bool Valid(Player const& actor, Unit const& unit, Quote const& quote);
    bool Invite(Player& actor, Quote quote);
    Quote const* Find(uint64 unitId);
    void Remove(uint64 unitId);
    bool Offered(Player const& player, uint64 quoteId, Response& result);
}

#endif
