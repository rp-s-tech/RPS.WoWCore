#ifndef RPS_COLLECTION_BLUEPRINT_MODELS_H
#define RPS_COLLECTION_BLUEPRINT_MODELS_H

#include "RoleplayCollectionBlueprintGeometry.h"
#include <string>

class Player;

namespace RpsCollection::Blueprint
{
    struct GoIssue
    {
        uint32 Number;
        uint32 Entry;
        bool MissingPair;
        bool InvalidScale;
    };

    // WORLD only. A missing GO pair does not prevent decor placement.
    TC_GAME_API bool CheckModels(std::vector<Part> const& parts, bool service, std::string& error,
        std::vector<GoIssue>* issues = nullptr);

    // After enqueue, before the server publishes the new group to the plot.
    TC_GAME_API void SendModels(Player& player, std::vector<Part> const& parts);
}

#endif
