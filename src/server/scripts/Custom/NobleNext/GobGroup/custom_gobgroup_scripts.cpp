/*
 * NobleNext — GameObject soft groups WorldScript + post-save hook impl.
 */

#include "noble_next_gobgroup_hook.h"
#include "noble_next_gobgroup_mgr.h"

#include "RoleplayCollectionGoLock.h"
#include "ScriptMgr.h"

namespace RoleplayCore::NobleNext
{
    class noble_next_gobgroup_world_script : public WorldScript
    {
    public:
        noble_next_gobgroup_world_script() : WorldScript("noble_next_gobgroup_world_script") { }

        void OnStartup() override
        {
            sGobGroupMgr.LoadAndValidate();
            RpsCollection::GoLock::BindGroupCheck([](uint64 spawn) { return sGobGroupMgr.IsStandalone(spawn); },
                [](uint64 spawn) { return sGobGroupMgr.TryIsGrouped(spawn); });
        }

        void OnShutdown() override
        {
            RpsCollection::GoLock::BindGroupCheck(nullptr);
        }

        void OnUpdate(uint32 diff) override
        {
            sGobGroupMgr.Update(diff);
        }
    };
}

void AddSC_NobleNextGobGroupScripts()
{
    NobleNext_RegisterGameObjectTransformSavedHook([](ObjectGuid::LowType spawnId)
    {
        RoleplayCore::NobleNext::GobGroupMgr::Instance().OnSingleObjectTransformSaved(spawnId);
    });
    NobleNext_RegisterGameObjectMutationHooks(
        [](ObjectGuid::LowType spawnId, std::string& error)
        {
            return RoleplayCore::NobleNext::GobGroupMgr::Instance().CanEditGameObject(spawnId, error);
        },
        [](ObjectGuid::LowType spawnId)
        {
            RoleplayCore::NobleNext::GobGroupMgr::Instance().OnGameObjectDeleted(spawnId);
        },
        [](ObjectGuid::LowType spawnId, std::vector<uint64>& members)
        {
            return RoleplayCore::NobleNext::GobGroupMgr::Instance().TryGetGroupSpawnIds(spawnId, members);
        });
    new RoleplayCore::NobleNext::noble_next_gobgroup_world_script();
}
