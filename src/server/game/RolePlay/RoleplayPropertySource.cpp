#include "RoleplayPropertyMarket.h"
#include "Creature.h"
#include "CreatureData.h"
#include "GameObject.h"
#include "GameObjectData.h"
#include "GameObjectSettingsMgr.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayPhaseMgr.h"

namespace RpsProperty::Market
{
namespace
{
    constexpr uint8 GoSource = 1;
    constexpr uint8 NpcSource = 2;

    SpawnData const* SourceSpawn(Endpoint const& ep)
    {
        if (!ep.Spawn || !ep.Entry)
            return nullptr;

        SpawnData const* spawn = nullptr;
        if (ep.Kind == GoSource)
            spawn = sObjectMgr->GetGameObjectData(ep.Spawn);
        else if (ep.Kind == NpcSource)
            spawn = sObjectMgr->GetCreatureData(ep.Spawn);

        if (!spawn || !spawn->dbData || spawn->spawnId != ep.Spawn || spawn->id != ep.Entry || spawn->mapId != ep.Map)
            return nullptr;
        return spawn;
    }

    bool Outside(Player const& player)
    {
        return player.IsInWorld() && !player.IsBeingTeleported() && !player.GetActivePropertyId()
            && player.GetMap()->IsWorldMap() && !player.GetInstanceId() && !player.GetTransport()
            && player.IsAlive() && !player.IsInFlight() && !player.IsCharmed();
    }

    bool Visible(Player const& player, WorldObject const& object, LineOfSightChecks checks)
    {
        return object.IsInWorld() && !object.GetTransport() && player.HaveAtClient(&object)
            && player.CanSeeInPhaseContexts(&object) && player.CanSeeOrDetect(&object)
            && player.IsWithinLOSInMap(&object, checks);
    }

    bool Describe(Player const& player, GameObject const* go, Endpoint& out)
    {
        // The door itself may have collision. Testing the dynamic model against
        // a ray ending at its centre would exclude the very object being used.
        if (!go || !go->isSpawned() || go->HasFlag(GO_FLAG_NOT_SELECTABLE) || go->HasFlag(GO_FLAG_LOCKED)
            || !Visible(player, *go, LINEOFSIGHT_CHECK_VMAP))
            return false;
        out = { GoSource, go->GetSpawnId(), go->GetEntry(), go->GetMapId() };
        return CanBind(out);
    }

    bool Describe(Player const& player, Creature const* npc, Endpoint& out)
    {
        if (!npc || !npc->IsAlive() || npc->IsSummon() || !Visible(player, *npc, LINEOFSIGHT_ALL_CHECKS))
            return false;
        out = { NpcSource, npc->GetSpawnId(), npc->GetEntry(), npc->GetMapId() };
        return CanBind(out);
    }
}

bool CanBind(Endpoint const& ep)
{
    if (!SourceSpawn(ep))
        return false;
    if (ep.Kind == NpcSource)
        return true;
    if (RpsCollection::Spawn::Bound(ep.Spawn) || RpsCollection::GoLock::Busy(ep.Spawn))
        return false;

    GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(ep.Entry);
    if (!info || info->IconName == "Point")
        return false;

    // Generic decor uses the Goober client type supplied by WorldSettings.
    switch (info->GetTypeForClient())
    {
        case GAMEOBJECT_TYPE_DOOR:
        case GAMEOBJECT_TYPE_BUTTON:
        case GAMEOBJECT_TYPE_GOOBER:
        case GAMEOBJECT_TYPE_QUESTGIVER:
        case GAMEOBJECT_TYPE_SPELLCASTER:
            return !sGameObjectSettingsMgr.GetNote(ep.Spawn) && !sGameObjectSettingsMgr.GetTeleport(ep.Spawn);
        default:
            return false;
    }
}

bool ResolveForBinding(Player const& player, uint8 kind, uint64 spawnId, Endpoint& out)
{
    if (!spawnId || !Outside(player))
        return false;

    constexpr float EditRange = 20.0f;
    if (kind == GoSource)
    {
        if (RpsCollection::GoLock::Busy(spawnId))
            return false;
        GameObject const* go = player.GetMap()->GetGameObjectBySpawnId(spawnId);
        return go && player.IsWithinDistInMap(go, EditRange) && Describe(player, go, out);
    }
    if (kind == NpcSource)
    {
        Creature const* npc = player.GetMap()->GetCreatureBySpawnId(spawnId);
        return npc && player.IsWithinDistInMap(npc, EditRange) && Describe(player, npc, out);
    }
    return false;
}

bool Resolve(Player const& player, ObjectGuid source, Endpoint& out)
{
    if (!source || !Outside(player) || player.IsInCombat())
        return false;
    if (source.IsGameObject())
    {
        GameObject const* go = player.GetGameObjectIfCanInteractWith(source);
        return go && !go->HasFlag(GO_FLAG_IN_USE)
            && !(go->GetGOInfo()->GetNoDamageImmune() && player.HasUnitFlag(UNIT_FLAG_IMMUNE))
            && (!go->HasConditionalInteraction() || go->CanActivateForPlayer(&player)) && Describe(player, go, out);
    }
    if (source.IsCreatureOrVehicle())
    {
        // An explicitly bound NPC can expose gossip for this viewer only.
        Creature const* npc = player.GetNPCIfCanInteractWith(source, UNIT_NPC_FLAG_NONE, UNIT_NPC_FLAG_2_NONE);
        return Describe(player, npc, out);
    }
    return false;
}

bool Locate(Player const& player, Endpoint const& ep, float& x, float& y, float& z)
{
    SpawnData const* spawn = SourceSpawn(ep);
    if (!spawn || !spawn->spawnPoint.IsPositionValid() || !IsEntrance(ep.Kind, ep.Spawn))
        return false;

    // The target grid need not be loaded. Filter the saved location using the
    // character's exterior context on the destination map, including its layers.
    auto const type = ep.Kind == GoSource ? RoleplayPhaseSpawnType::GameObject : RoleplayPhaseSpawnType::Creature;
    auto const context = sRoleplayPhaseMgr.GetPlayerContext(player.GetGUID().GetCounter(), ep.Map);
    if (!context.Shares(sRoleplayPhaseMgr.GetSpawnContext(type, ep.Spawn, ep.Map)))
        return false;

    spawn->spawnPoint.GetPosition(x, y, z);
    return true;
}
}
