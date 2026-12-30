#ifndef RPS_ROLEPLAY_PROPERTY_FURNISHING_H
#define RPS_ROLEPLAY_PROPERTY_FURNISHING_H

#include "DatabaseEnvFwd.h"
#include "Define.h"

namespace RpsProperty::Furnishing
{
    // Load pending offers even if creation of new offers has been disabled.
    bool Initialize();
    bool Installed();
    uint64 Pending(uint64 unitId);
    uint64 Count(uint64 unitId);
    bool CanRecall(uint64 unitId, uint64 propertyId, uint64 owner, uint32 account);

    // WORLD only, after reading the committed receipt. Zero clears an offer.
    void Publish(uint64 unitId, uint64 sourceId, uint64 placed = 0, uint64 owner = 0, uint32 account = 0);

    // The caller owns the locked address and the full sale/purchase transaction.
    void AppendOffer(CharacterDatabaseTransaction const& tx, uint64 unitId, uint64 propertyId, uint64 placed);
    void AppendDecision(CharacterDatabaseTransaction const& tx, uint64 unitId, uint64 propertyId, uint64 targetPropertyId);
}

#endif
