#ifndef RPS_REPUTATION_CATALOG_H
#define RPS_REPUTATION_CATALOG_H

#include "RpsReputationPolicy.h"
#include <string_view>

namespace RpsReputation
{
// Only accepts published data with server-issued activation dates. On failure the
// caller keeps the previous catalog, including its revision and disclosure rules.
TC_GAME_API bool ParseCatalog(std::string_view input, uint32 revision, Catalog& result);
}

#endif
