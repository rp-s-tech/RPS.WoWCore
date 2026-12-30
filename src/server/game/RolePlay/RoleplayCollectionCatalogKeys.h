#ifndef RPS_ROLEPLAY_COLLECTION_CATALOG_KEYS_H
#define RPS_ROLEPLAY_COLLECTION_CATALOG_KEYS_H

#include "ObjectGuid.h"

namespace RpsCollection::Catalog
{
    // Recognizes stale catalog keys too. The active offer and owner still
    // have to be resolved before accepting a placement.
    bool IsOffer(ObjectGuid guid);

    // WORLD only. Initialize after the property schema check at startup.
    void InitializeKeys();
    ObjectGuid Allocate(uint32 decorEntry);
}

#endif
