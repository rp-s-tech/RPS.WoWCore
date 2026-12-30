#ifndef RPS_WORLD_MODELS_H
#define RPS_WORLD_MODELS_H

#include "Define.h"
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

class DB2StorageBase;
class WorldSession;
struct HouseDecorData;

namespace RpsWorldDecor::Models
{
    // Persistent keys identify the file, never a search slot, template or client alias.
    constexpr uint32 FileBase = 0x40000000;
    constexpr bool IsReserved(uint32 entry) { return entry >= FileBase && entry < 2 * FileBase; }
    constexpr size_t Limit = 1024;

    void Initialize(std::set<std::pair<uint32, uint32>> const& reserved, std::set<int32> const& orders);
    bool Enabled();
    TC_GAME_API bool IsModel(uint32 entry);
    TC_GAME_API HouseDecorData const* Lookup(uint32 entry);
    uint32 ClientId(uint32 entry);
    uint32 OriginalId(uint32 client);
    DB2StorageBase const* Storage(uint32 tableHash, uint32 client);

    struct Results
    {
        std::vector<uint32> Entries;
        size_t Total = 0;
    };

    Results Search(std::string_view text);
    void Send(WorldSession& client, std::span<uint32 const> entries);
}

#endif
