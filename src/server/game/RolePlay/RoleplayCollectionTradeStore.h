#ifndef RPS_ROLEPLAY_COLLECTION_TRADE_STORE_H
#define RPS_ROLEPLAY_COLLECTION_TRADE_STORE_H

#include "Define.h"
#include "RoleplayServerCollection.h"
#include <functional>
#include <vector>

namespace RpsCollection::Trade
{
    // Persisted in rps_collection_trade. A vendor has no character or account.
    enum class Kind : uint8 { Gift, Sale, BuyNpc, SellNpc };

    struct Deal
    {
        uint64 Token = 0;
        Kind Type = Kind::Gift;
        uint64 Seller = 0, Buyer = 0;
        uint32 SellerAccount = 0, BuyerAccount = 0; // Battle.net
        uint32 SellerGameAccount = 0, BuyerGameAccount = 0; // characters.account
        uint32 Vendor = 0, Version = 0;
        uint64 Price = 0, Fee = 0;
        Item Next;
    };

    struct Product
    {
        uint32 Decor = 0, Version = 0;
        uint64 Price = 0, Buyback = 0;
        uint32 Stock = 0;
    };

    // InsufficientFunds is a settled rejection. Only the buyer may see the reason.
    enum class Outcome : uint8 { Committed, Rejected, Unknown, InsufficientFunds };

    namespace Store
    {
        // WORLD only. Hold the ledger reservation across Unknown and retry
        // Resolve with the original immutable deal, never resubmit a payment.
        bool Update();
        void Commit(Deal const& deal, std::function<void(Outcome)> done);
        // A non-null selling copy restricts this read to a proven buyback.
        // Only its values are used to construct the query before returning.
        void Products(uint32 vendor, Item const* selling, std::function<void(std::vector<Product>)> done);
        void Resolve(Deal const& deal, std::function<void(Outcome)> done);
    }
}

#endif
