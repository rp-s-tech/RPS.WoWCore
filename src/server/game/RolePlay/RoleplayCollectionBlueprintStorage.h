#ifndef RPS_COLLECTION_BLUEPRINT_STORAGE_H
#define RPS_COLLECTION_BLUEPRINT_STORAGE_H

#include "RoleplayCollectionBlueprintGeometry.h"
#include <functional>
#include <string>

namespace RpsCollection::Blueprint
{
    struct Header
    {
        uint64 Key = 0;
        std::string Name;
        uint32 Count = 0;
    };

    inline constexpr uint32 PageSize = 10;
    using Done = std::function<void(bool, Header)>;
    using Loaded = std::function<void(bool, Header, std::vector<Part>)>;
    using Listed = std::function<void(bool, std::vector<Header>)>;

    // WORLD only. The first Update schedules the schema probe. Refusals before
    // enqueue return false without a callback. Recheck the actor on completion.
    TC_GAME_API void Update();
    TC_GAME_API bool StorageReady();
    TC_GAME_API bool ValidName(std::string const& name);
    TC_GAME_API bool Save(uint32 bnet, bool service, std::string name, std::vector<Part> const& parts, Done done);
    TC_GAME_API bool Read(uint32 bnet, bool service, uint64 key, Loaded done);
    TC_GAME_API bool List(uint32 bnet, bool service, Listed done, uint32 page = 1);
    TC_GAME_API bool Erase(uint32 bnet, bool service, uint64 key, Done done);
}

#endif
