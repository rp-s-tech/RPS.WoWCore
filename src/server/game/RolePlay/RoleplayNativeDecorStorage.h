#pragma once

#include "DatabaseEnvFwd.h"
#include "RoleplayNativeDecorStock.h"

class Field;

namespace RpsCollection::NativeDyes
{
    bool Requested();
    bool Ready();
    bool Usable();
    bool Enabled();

    // Called with the existing catalog result. No additional queries on
    // WORLD or MAP. Under the extended schema, field 4 is non-null on
    // individual stock rows and the empty-catalog sentinel.
    bool Load(Scope scope, Stock& stock, PreparedQueryResult const& catalog);
    bool LoadRow(Stock& stock, Field const* fields);

    // Caller owns the catalog transaction. A zero entry replaces all of the
    // scope's overrides, otherwise only that exact catalog entry is written.
    void Save(CharacterDatabaseTransaction const& tx, Scope scope, Stock const& stock, uint32 entry = 0);
}
