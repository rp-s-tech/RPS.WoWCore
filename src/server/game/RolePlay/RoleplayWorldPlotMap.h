#ifndef RPS_WORLD_PLOT_MAP_H
#define RPS_WORLD_PLOT_MAP_H

#include "Define.h"
#include <span>

class DB2StorageBase;

namespace RpsWorldDecor::Plot
{
    // Called at startup after the stock DB2 and housing data have been loaded.
    TC_GAME_API bool InitializeMaps();
    void ReserveDecorKeys(DB2StorageBase const& store);

    // Input is the authoritative world map. Zero means no editor profile.
    TC_GAME_API uint32 ClientMap(uint32 real);
    TC_GAME_API uint32 Profile(uint32 real);
    TC_GAME_API bool IsClientMap(uint32 alias);
    bool IsWorldProfile(uint32 profile);

    // The original entry always owns storage, policy and payment. Only the
    // visual carried by the client GUID can differ.
    std::span<uint32 const> Catalog();
    TC_GAME_API std::span<uint32 const> ModelsForFile(int32 fileDataId);
    TC_GAME_API bool InCatalog(uint32 entry);
    uint32 ClientDecor(uint32 entry);
    uint32 OriginalDecor(uint32 clientEntry);
    uint32 HomeDecor(uint32 entry);
    bool IsHomeAlias(uint32 clientEntry);

    // Only the two client DB2 reply paths may use these additional records.
    TC_GAME_API DB2StorageBase const* ClientStorage(uint32 tableHash, uint32 recordId);
}

#endif
