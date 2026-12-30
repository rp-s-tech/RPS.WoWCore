#pragma once

#include "DatabaseEnvFwd.h"
#include "Define.h"

namespace RpsProperty
{
    struct Record;
    namespace Market
    {
        struct Unit;
        namespace Refund
        {
            void Initialize();
            bool Available();
            // Uses the base trade schema only, including on legacy realms.
            void LockWallet(CharacterDatabaseTransaction const& tx, uint64 owner);
            void Append(CharacterDatabaseTransaction const& tx, Unit const& lease, Record const& scene, uint64 quote);
            void Update();
        }
    }
}
