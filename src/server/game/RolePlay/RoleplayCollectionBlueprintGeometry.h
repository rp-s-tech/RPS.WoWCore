#ifndef RPS_COLLECTION_BLUEPRINT_GEOMETRY_H
#define RPS_COLLECTION_BLUEPRINT_GEOMETRY_H

#include "RoleplayWorldDecorStore.h"

namespace RpsCollection::Blueprint
{
    inline constexpr uint32 MaxParts = 128;

    // All poses share the root's horizontal frame. Parent is the one-based
    // index of a preceding part, or zero for the first part only.
    struct Part
    {
        uint32 Parent = 0, Entry = 0;
        float X = 0, Y = 0, Z = 0;
        float RotX = 0, RotY = 0, RotZ = 0, RotW = 1;
        float Scale = 1;
        RpsWorldDecor::Dyes::Slots Dyes{};
    };

    TC_GAME_API bool Validate(std::vector<Part> const& parts);
    TC_GAME_API bool Capture(std::vector<RpsWorldDecor::Store::Record> const& rows, std::vector<Part>& parts);

    // Success returns temporary Id/ParentId indices only. The caller must
    // reserve new placements and supply their owner, scope and inventory.
    TC_GAME_API bool Materialize(std::vector<Part> const& parts, float x, float y, float z, float yaw,
        std::vector<RpsWorldDecor::Store::Record>& rows);
}

#endif
