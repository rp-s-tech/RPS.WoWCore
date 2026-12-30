#pragma once

#include "Define.h"

class MySQLConnection;

namespace NativeDecorCatalog
{
    enum class Schema { Unavailable, Absent, Installed };

    // The catalog projection and the counts used by the property loader
    // must use the same schema for the entire lifetime of the pool.
    void Prepare(MySQLConnection& connection, bool reconnecting);
    TC_DATABASE_API Schema Current();
    char const* Character();
    char const* Property();
    char const* Counts();
}
