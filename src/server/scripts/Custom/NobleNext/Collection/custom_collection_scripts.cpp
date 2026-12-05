/*
 * NobleNext — gameobject collection: config, the reticle spell, session cleanup and the bridge to Lua windows.
 */

#include "noble_next_collection.h"

#include "Config.h"
#include "GameObjectCollectionAdapter.h"
#include "GameObjectCollectionMgr.h"
#include "GameObjectData.h"
#include "GameTime.h"
#include "Log.h"
#include "Map.h"
#include "MapManager.h"
#include "MeshObject.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellScript.h"
#include "World.h"
#include "noble_next_gobgroup_hook.h"

#include <algorithm>
#include <unordered_map>

#ifdef ELUNA
#include "ElunaTemplate.h"
#include "LuaEngine.h"
extern "C"
{
#include "lua.h"
}
#endif

namespace RoleplayCore::NobleNext
{
    namespace
    {
        constexpr Minutes MeshProbeLifetime = 5min;

        struct MeshProbe
        {
            uint32 MapId = 0;
            uint32 InstanceId = 0;
            ObjectGuid Guid;
            TimePoint Expires;
        };

        // World thread only: the command and the world script both run there.
        std::unordered_map<ObjectGuid::LowType /*playerGuid*/, MeshProbe> MeshProbes;

        std::string FormatTypes(GameObjectCollectionPolicy::TypeSet const& types)
        {
            std::string text;
            for (std::size_t type = 0; type < types.size(); ++type)
            {
                if (!types.test(type))
                    continue;

                if (!text.empty())
                    text += ", ";
                text += std::to_string(type);
            }
            return text.empty() ? "none" : text;
        }

        void DespawnMeshProbe(MeshProbe const& probe)
        {
            Map* map = sMapMgr->FindMap(probe.MapId, probe.InstanceId);
            MeshObject* mesh = map ? map->GetMeshObject(probe.Guid) : nullptr;
            if (!mesh)
            {
                TC_LOG_WARN("roleplay", "Collection mesh probe {} is not on map {} (instance {}) any more: nothing to remove",
                    probe.Guid.ToString(), probe.MapId, probe.InstanceId);
                return;
            }

            mesh->AddObjectToRemoveList();
        }
    }

    bool NotifyCollectionLua([[maybe_unused]] Player* player, [[maybe_unused]] char const* kind, [[maybe_unused]] bool ok,
        [[maybe_unused]] char const* errorCode)
    {
#ifdef ELUNA
        Eluna* eluna = sWorld->GetEluna();
        if (!eluna)
            return false;

        lua_getglobal(eluna->L, "NobleNext");
        for (char const* field : { "Collection", "OnCoreEvent" })
        {
            if (!lua_istable(eluna->L, -1))
            {
                lua_pop(eluna->L, 1);
                return false;
            }

            lua_getfield(eluna->L, -1, field);
            lua_remove(eluna->L, -2);
        }

        if (!lua_isfunction(eluna->L, -1))
        {
            lua_pop(eluna->L, 1);
            return false;
        }

        eluna->Push(player);
        eluna->Push(kind);
        eluna->Push(ok);
        if (errorCode)
            eluna->Push(errorCode);
        else
            eluna->Push();
        eluna->ExecuteCall(4, 0);
        return true;
#else
        return false;
#endif
    }

    bool RemoveCollectionMeshProbe(Player const* player)
    {
        auto previous = MeshProbes.extract(player->GetGUID().GetCounter());
        if (!previous)
            return false;

        DespawnMeshProbe(previous.mapped());
        return true;
    }

    bool SpawnCollectionMeshProbe(Player* player, int32 fileDataId)
    {
        ObjectGuid::LowType const playerGuid = player->GetGUID().GetCounter();
        RemoveCollectionMeshProbe(player);

        Map* map = player->GetMap();
        MeshObject* mesh = MeshObject::CreateMeshObject(map, player->GetPosition(),
            QuaternionData::fromOrientation(player->GetOrientation()), 1.0f, fileDataId, false);
        if (!mesh)
            return false;

        if (!map->AddToMap(mesh))
        {
            delete mesh;
            return false;
        }

        MeshProbes[playerGuid] = { map->GetId(), map->GetInstanceId(), mesh->GetGUID(), GameTime::Now() + MeshProbeLifetime };
        return true;
    }

    // 1500021 "Указать место". The cast runs on a map thread and gameobjects are created from the world
    // thread, so the point is only queued here; the world script below does the rest.
    class spell_noble_next_collection_place : public SpellScript
    {
        void QueuePoint()
        {
            Player const* player = GetCaster()->ToPlayer();
            WorldLocation const* point = GetExplTargetDest();
            if (!player || !point)
                return;

            // The point the client clicked carries no map id (MAPID_INVALID): it is on the caster's map.
            sGameObjectCollectionMgr.QueueReticle({ player->GetGUID().GetCounter(), player->GetMapId(),
                { point->GetPositionX(), point->GetPositionY(), point->GetPositionZ() } });
        }

        // The effect summons the reticle proxy only so that the client shows a model at the cursor.
        void PreventSummon(SpellEffIndex effIndex)
        {
            PreventHitDefaultEffect(effIndex);
        }

        void Register() override
        {
            OnCast += SpellCastFn(spell_noble_next_collection_place::QueuePoint);
            // The summon runs at launch. Any effect: the hotfix may still be the old DUMMY one.
            OnEffectLaunch += SpellEffectFn(spell_noble_next_collection_place::PreventSummon, EFFECT_0, SPELL_EFFECT_ANY);
        }
    };

    class CollectionPlayerScript : public PlayerScript
    {
    public:
        CollectionPlayerScript() : PlayerScript("noble_next_collection_player_script") { }

        void OnLogin(Player* player, bool /*firstLogin*/) override
        {
            GameObjectCollectionAdapter::OnLogin(player);
        }

        void OnLogout(Player* player) override
        {
            sGameObjectCollectionMgr.OnPlayerLogout(player->GetGUID().GetCounter());
        }
    };

    class CollectionWorldScript : public WorldScript
    {
    public:
        CollectionWorldScript() : WorldScript("noble_next_collection_world_script") { }

        void OnStartup() override
        {
            GameObjectCollectionAdapter::ValidatePlaceSpell();
        }

        void OnConfigLoad(bool /*reload*/) override
        {
            GameObjectCollectionPolicy::TypeSet const types = GameObjectSettingsPolicy::ParseAllowedTypes(
                sConfigMgr->GetStringDefault("Roleplay.Collection.GameObjectTypes", "5,7,10,19"));
            uint32 const maxPlaced = uint32(std::max(sConfigMgr->GetIntDefault("Roleplay.Collection.MaxPlacedPerAccount", 300), 0));
            std::vector<std::pair<uint32, uint32>> starterSet = GameObjectCollectionPolicy::ParseStarterSet(
                sConfigMgr->GetStringDefault("Roleplay.Collection.StarterSet", ""));

            TC_LOG_INFO("server.loading", ">> Gameobject collection: gameobject types: {}; at most {} placed per account; starter set of {} templates",
                FormatTypes(types), maxPlaced, starterSet.size());

            GameObjectCollectionAdapter::Configure(types, maxPlaced, std::move(starterSet));
        }

        // Reticle clicks are queued on map threads; gameobjects and the Lua windows belong to the world thread.
        void OnUpdate(uint32 /*diff*/) override
        {
            for (GameObjectCollectionMgr::ReticleRequest const& request : sGameObjectCollectionMgr.DrainReticleRequests())
            {
                Player* player = ObjectAccessor::FindPlayerByLowGUID(request.PlayerGuid);
                if (!player)
                    continue;

                // A click the player prepared nothing for does nothing and tells nothing.
                Optional<GameObjectCollectionAdapter::ReticleOutcome> const outcome = GameObjectCollectionAdapter::HandleReticle(player, request);
                if (!outcome)
                    continue;

                NotifyCollectionLua(player, outcome->Kind == GameObjectCollectionMgr::IntentKind::PlaceNew ? "placed" : "moved",
                    outcome->Outcome == GameObjectCollectionPolicy::Result::Ok, GameObjectCollectionPolicy::GetErrorCode(outcome->Outcome));
            }

            if (!MeshProbes.empty())
            {
                TimePoint const now = GameTime::Now();
                std::erase_if(MeshProbes, [now](auto const& probe)
                {
                    if (now < probe.second.Expires)
                        return false;

                    DespawnMeshProbe(probe.second);
                    return true;
                });
            }
        }
    };
}

void AddSC_NobleNextCollectionScripts()
{
    // A gameobject group keeps track of its members: it is asked before a member is touched and told afterwards.
    GameObjectCollectionAdapter::SetSpawnHooks({
        [](ObjectGuid::LowType spawnId)
        {
            std::string error;
            return NobleNext_CanGameObjectBeEdited(spawnId, error);
        },
        &NobleNext_OnGameObjectTransformSaved,
        &NobleNext_OnGameObjectDeleted });

    using RoleplayCore::NobleNext::spell_noble_next_collection_place;
    RegisterSpellScript(spell_noble_next_collection_place);
    new RoleplayCore::NobleNext::CollectionPlayerScript();
    new RoleplayCore::NobleNext::CollectionWorldScript();
}
