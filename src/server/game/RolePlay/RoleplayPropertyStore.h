#ifndef RPS_ROLEPLAY_PROPERTY_STORE_H
#define RPS_ROLEPLAY_PROPERTY_STORE_H

#include "RoleplayPropertyMarket.h"
#include "DatabaseEnvFwd.h"

namespace RpsProperty::Market::Store
{
    bool Initialize();
    void Update();
    TC_GAME_API Unit const* Get(uint64 id);
    TC_GAME_API std::map<uint64, Unit> const& All();
    TC_GAME_API bool Busy(uint64 id);
    // Called on WORLD for new addresses; zero if the feature is not available.
    TC_GAME_API uint64 AllocateId();
    // The following two lookups are safe on map threads.
    bool PendingRoute(uint8 kind, uint64 spawnId);
    bool PendingTemplate(uint64 propertyId);

    // World thread. Supply the currently observed revision (0 for a new unit).
    // The optional append runs synchronously while constructing the transaction.
    // done runs exactly once on rejection or after the commit is verified.
    using Append = std::function<bool(CharacterDatabaseTransaction const&)>;
    TC_GAME_API void Save(Unit desired, uint64 actor, std::string action,
        std::function<void(bool)> done, Append append = {});
}

#endif
