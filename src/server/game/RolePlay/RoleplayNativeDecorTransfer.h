#ifndef RPS_ROLEPLAY_NATIVE_DECOR_TRANSFER_H
#define RPS_ROLEPLAY_NATIVE_DECOR_TRANSFER_H

#include "DatabaseEnvFwd.h"
#include "Define.h"

namespace RpsCollection::NativeDyes
{
    // Transfer is blocked when the feature was requested but its tables are
    // missing. Existing per-copy stock still travels with the catalog on rollback.
    bool TransferAvailable();
    void Inherit(CharacterDatabaseTransaction const& tx, uint64 owner, uint64 heir);

    // Each caller holds the scene lock and owns the whole Characters transaction.
    void CopyStarterCatalog(CharacterDatabaseTransaction const& tx, uint64 from, uint64 to);
    void ArchiveCatalog(CharacterDatabaseTransaction const& tx, uint64 property);
    void RestoreCatalog(CharacterDatabaseTransaction const& tx, uint64 from, uint64 to);
}

#endif
