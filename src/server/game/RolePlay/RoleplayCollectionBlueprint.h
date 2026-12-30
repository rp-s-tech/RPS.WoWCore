#pragma once

#include "RoleplayCollectionBlueprintGeometry.h"
#include "RoleplayCollectionBlueprintStock.h"
#include <string>

class Player;

namespace RpsCollection::Blueprint
{
    // All operations run on WORLD. A plot serial changes on logout, transfer,
    // a new editing scope or a change between service and personal storage.
    struct Context
    {
        uint64 Actor, Serial, Phase;
        uint32 Account, Bnet, Map, Layers;
        bool Service;
        bool operator==(Context const&) const = default;
    };

    TC_GAME_API bool Enabled();
    TC_GAME_API bool Resolve(Player& player, bool write, Context& out, std::string& error);
    TC_GAME_API BlueprintStock::Plan InventoryPlan(Player& player, std::vector<Part> const& parts, bool service);
    TC_GAME_API bool Prepare(Player& player, Context const& scope, std::vector<Part> const& parts,
        std::vector<RpsWorldDecor::Store::Record>& rows, std::string& error);
    TC_GAME_API bool Place(Player& player, Context const& scope, uint64 token, uint64 layout, std::vector<Part> const& parts,
        std::vector<uint64> const& keys, RpsWorldDecor::Store::Callback done, std::string& error);
    TC_GAME_API bool ReturnGroup(Player& player, Context const& scope, uint64 token,
        std::vector<RpsWorldDecor::Store::Record> const& rows, RpsWorldDecor::Store::Callback done, std::string& error);
}
