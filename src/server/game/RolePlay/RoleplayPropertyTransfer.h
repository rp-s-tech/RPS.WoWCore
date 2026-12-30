#ifndef RPS_ROLEPLAY_PROPERTY_TRANSFER_H
#define RPS_ROLEPLAY_PROPERTY_TRANSFER_H

#include "DatabaseEnvFwd.h"
#include "RoleplayProperty.h"
#include <string>

namespace RpsProperty::Transfer
{
    // At registry startup even when new deals are disabled, then on trade startup.
    bool RestoreNextId();
    bool Initialize();
    bool InitializeInteriors();
    std::string CanArchiveSql(uint64 propertyId);
    std::string AvailableArchiveSql(uint64 owner, uint32 account, uint64 templateId, uint32 mapId, uint64 interiorId);
    std::string ReservedArchiveSql(uint64 owner, uint32 account, uint64 unitId, uint64 templateId, uint32 mapId);

    // Called on WORLD. Caller owns the unit/profile lock and the entire transaction.
    // A handover archives the seller with successor before issuing the buyer's
    // scene. Only a settled furnishing decision may supply furnishedFrom.
    bool AppendPurchase(CharacterDatabaseTransaction const& tx, Player& actor, Record const& target, Record const& source,
        uint64 unitId, uint64 interiorId = 0, uint64 archiveId = 0, bool resume = false, uint64 furnishedFrom = 0);
    bool AppendSale(CharacterDatabaseTransaction const& tx, Player* actor, Record const& target, Record const& source,
        uint64 unitId, bool automatic = false, bool park = false, Record const* successor = nullptr);
    void PublishPurchase(Record const& target, Record const& source);
    void PublishSale(Record const& sold);
}

#endif
