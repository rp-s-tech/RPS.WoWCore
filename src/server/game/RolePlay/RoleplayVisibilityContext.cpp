#include "RoleplayVisibilityContext.h"

#include "Corpse.h"
#include "Creature.h"
#include "GameObject.h"
#include "MapManager.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionProjection.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecorRender.h"
#include "TemporarySummon.h"

namespace RoleplayVisibilityContext
{
static bool IsProperty(WorldObject const& object)
{
    // Keep the normal visibility path cheap. Native instance IDs may also have
    // the high bit set, so only a live property binding is authoritative.
    return object.GetInstanceId() >= MapManager::FirstPropertyInstanceId && MapManager::GetMapPropertyId(object.FindMap());
}

static RoleplayLayer::Context ResolveWorldContext(WorldObject const& object)
{
    if (Player const* player = object.ToPlayer())
        return sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());

    // Public furniture stays in its original phase and layers even offline.
    if (object.IsMeshObject() && object.HasHousingDecorData())
    {
        // The high bit of the 48-bit suffix denotes a private GO hit surface.
        // Never accept these GUIDs as placements in the housing write path.
        uint64 const low = object.m_housingDecorData->DecorGUID->GetRawValue(0);
        if (low >> 47 == 0xDFFF)
            return RpsWorldDecor::Render::ContextFor(low & 0xFFFFFFFFFFFFULL);
        if (uint64 id = RpsWorldDecor::Render::Id(object.m_housingDecorData->DecorGUID))
            return RpsWorldDecor::Render::ContextFor(id);
    }

    if (Creature const* creature = object.ToCreature(); creature && creature->GetSpawnId())
    {
        // A transport passenger is persisted on the transport's spawn map.
        CreatureData const* data = creature->GetCreatureData();
        return sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::Creature, creature->GetSpawnId(),
            creature->GetTransport() && data ? data->mapId : object.GetMapId());
    }

    if (GameObject const* gameObject = object.ToGameObject())
    {
        if (gameObject->GetSpawnId())
            return sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, gameObject->GetSpawnId(), object.GetMapId());
        if (auto context = RpsCollection::Projection::ContextFor(*gameObject))
            return *context;
    }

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

RoleplayLayer::Context ResolveContext(WorldObject const& object)
{
    // No persistent phase or layer in a property. A zero mask also prevents
    // callers from accidentally using this as a world spawn context.
    return IsProperty(object) ? RoleplayLayer::Context{ 0, 0 } : ResolveWorldContext(object);
}

uint64 Resolve(WorldObject const& object)
{
    return ResolveContext(object).PhaseId;
}

bool CanShare(WorldObject const& left, WorldObject const& right)
{
    if (&left == &right)
        return true;

    // Every object in the same property instance shares its logical space,
    // including summons and editor objects. Native PhaseShift still applies.
    if (IsProperty(left) || IsProperty(right))
        return left.FindMap() == right.FindMap();

    return ResolveWorldContext(left).Shares(ResolveWorldContext(right));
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
