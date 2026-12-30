#pragma once

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include <optional>
#include <vector>

namespace RpsProperty::Market
{
    struct Unit;

    namespace Recovery
    {
        // WORLD holds these reservations through the address nonce readback.
        // No player session is required, including after a server restart.
        struct Batch
        {
            uint64 Property;
            std::vector<uint64> Items;
            void Finish(bool committed) const;
        };

        // Append before replacing the old lease. Failure releases all reservations.
        std::optional<Batch> Stage(CharacterDatabaseTransaction const& tx, Unit const& lease);
    }
}
