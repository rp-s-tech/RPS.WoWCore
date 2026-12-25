#include "RoleplayVisibilityContext.h"

#include "Corpse.h"
#include "Creature.h"
#include "GameObject.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayPhaseMgr.h"
#include "TemporarySummon.h"

namespace RoleplayVisibilityContext
{
RoleplayLayer::Context ResolveContext(WorldObject const& object)
{
    if (Player const* player = object.ToPlayer())
        return sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());

    if (Creature const* creature = object.ToCreature(); creature && creature->GetSpawnId())
    {
        // A transport passenger is persisted on the transport's spawn map.
        CreatureData const* data = creature->GetCreatureData();
        return sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::Creature, creature->GetSpawnId(),
            creature->GetTransport() && data ? data->mapId : object.GetMapId());
    }

    if (GameObject const* gameObject = object.ToGameObject(); gameObject && gameObject->GetSpawnId())
        return sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, gameObject->GetSpawnId(), object.GetMapId());

    // Transient owner-derived objects (pets, summons, traps and corpses) do
    // not have persistent rp_phase_spawn rows. Resolve them through the
    // owner at visibility time so a context transition cannot leak them.
    if (Corpse const* corpse = object.ToCorpse())
        if (Player* owner = ObjectAccessor::FindConnectedPlayer(corpse->GetOwnerGUID()))
            return sRoleplayPhaseMgr.GetPlayerContext(owner->GetGUID().GetCounter(), object.GetMapId());

    if (Player* owner = object.GetCharmerOrOwnerPlayerOrPlayerItself())
        return sRoleplayPhaseMgr.GetPlayerContext(owner->GetGUID().GetCounter(), object.GetMapId());

    // Plain TempSummon stores the summoner separately from Unit::Owner.
    if (Creature const* creature = object.ToCreature())
    {
        TempSummon const* summon = creature->ToTempSummon();
        ObjectGuid const creator = summon ? summon->GetSummonerGUID() : creature->GetCreatorGUID();
        if (creator.IsPlayer())
            return sRoleplayPhaseMgr.GetPlayerContext(creator.GetCounter(), object.GetMapId());
    }

    return {};
}

uint64 Resolve(WorldObject const& object)
{
    return ResolveContext(object).PhaseId;
}

bool CanShare(WorldObject const& left, WorldObject const& right)
{
    if (&left == &right)
        return true;

    return ResolveContext(left).Shares(ResolveContext(right));
}

bool CanSeeInPhaseContexts(WorldObject const& viewer, WorldObject const& target, bool ignoreNative /*= false*/)
{
    if (!CanShare(viewer, target))
        return false;

    if (ignoreNative)
        return true;

    return viewer.GetPhaseShift().CanSee(target.GetPhaseShift());
}
}
