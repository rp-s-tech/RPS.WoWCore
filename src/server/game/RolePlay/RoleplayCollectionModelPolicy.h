#ifndef RPS_COLLECTION_MODEL_POLICY_H
#define RPS_COLLECTION_MODEL_POLICY_H

#include "GameObjectData.h"
#include <algorithm>
#include <span>

namespace RpsCollection
{
    // Only the inert WMO template profile emitted by the custom GO importer.
    // SpawnMap has a signed -1 sentinel. Even an otherwise empty map 0 is active.
    // Eligibility for a specific display, spawn, owner or action is checked separately.
    inline bool IsPassiveWmo(GameObjectTemplate const& go)
    {
        return go.type == GAMEOBJECT_TYPE_PHASEABLE_MO && go.entry >= 9000000 && go.entry < 9380000
            && go.size == 1 && go.name.starts_with("world/") && go.name.ends_with(".wmo")
            && !go.ScriptId && go.AIName.empty() && go.StringId.empty()
            && go.raw.data[0] == uint32(-1)
            && std::ranges::all_of(std::span(go.raw.data).subspan(1), [](uint32 value) { return !value; });
    }
}

#endif
