#ifndef RPS_ROLEPLAY_COLLECTION_LOAD_H
#define RPS_ROLEPLAY_COLLECTION_LOAD_H

#include "RoleplayServerCollection.h"
#include <vector>

namespace RpsCollection::World
{
    // Startup only, after DB2 and HousingMgr initialization. HomesEnabled adds
    // occupied property copies to the same snapshot. They are never free stock.
    // On any schema or placement mismatch the output remains unchanged.
    bool LoadWorldItems(std::vector<Item>& result);
}

#endif
