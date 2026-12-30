#pragma once

#include "Define.h"
#include <optional>

namespace RpsCollection::GoLock
{
    // Reserve a permanent world spawn for one plot editor through write completion.
    // Only the successful caller releases it. Temporary objects have no spawn ID.
    [[nodiscard]] TC_GAME_API bool Acquire(uint64 spawn);
    TC_GAME_API bool Busy(uint64 spawn);
    TC_GAME_API void Release(uint64 spawn);

    // The scripts library owns group membership. Recheck after acquiring the
    // reservation and before committing. A missing group snapshot denies edits.
    using GroupCheck = bool (*)(uint64);
    using GroupProbe = std::optional<bool> (*)(uint64);
    TC_GAME_API void BindGroupCheck(GroupCheck check, GroupProbe probe = nullptr);
    TC_GAME_API bool Standalone(uint64 spawn);
    // UI hint only. A blocked or stale snapshot cannot prove membership.
    TC_GAME_API std::optional<bool> Grouped(uint64 spawn);
}
