#pragma once

#include <vector>

class ChatHandler;
namespace RpsCollection::Blueprint { struct Part; struct GoIssue; }
namespace RpsCollection::BlueprintStock { struct Plan; }
namespace RpsWorldDecor::Store { struct Record; }

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    void ReportCompatibility(ChatHandler* handler, std::size_t count, std::vector<RpsCollection::Blueprint::GoIssue> const& issues);
    void ReportTree(ChatHandler* handler, std::vector<RpsCollection::Blueprint::Part> const& parts,
        std::vector<RpsWorldDecor::Store::Record> const& source);
    void ReportStock(ChatHandler* handler, RpsCollection::BlueprintStock::Plan const& plan, bool service);
}
