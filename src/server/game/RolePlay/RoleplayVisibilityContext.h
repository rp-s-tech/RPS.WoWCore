#pragma once

#include "Define.h"
#include "RoleplayLayer.h"

class WorldObject;

// Read-only logical RP visibility policy. Native PhaseShift is never mutated here.
// WorldObject::InSamePhase remains the upstream PhaseShift::CanSee predicate;
// spatial/interaction code that must honour both layers uses CanSeeInPhaseContexts.
namespace RoleplayVisibilityContext
{
    // Map-aware logical context for a world object. Persistent creature/GO use
    // rp_phase_spawn; players use active character context; owner-derived
    // transient objects (pets, summons, traps, corpses) inherit the owner.
    // Objects without a phase mapping resolve to common (0), which has its own layers.
    // Property interiors return {0, 0}. Use CanShare for visibility, never compare these masks directly.
    TC_GAME_API RoleplayLayer::Context ResolveContext(WorldObject const& object);
    TC_GAME_API uint64 Resolve(WorldObject const& object);

    // Same property instance, or same world RP phase with at least one shared layer.
    TC_GAME_API bool CanShare(WorldObject const& left, WorldObject const& right);

    // Composite gate: native PhaseShift::CanSee AND logical exclusive match.
    // ignoreNative=true bypasses only PhaseShift (SPELL_ATTR6_IGNORE_PHASE_SHIFT);
    // logical isolation always remains enforced.
    TC_GAME_API bool CanSeeInPhaseContexts(WorldObject const& viewer, WorldObject const& target,
        bool ignoreNative = false);
}
