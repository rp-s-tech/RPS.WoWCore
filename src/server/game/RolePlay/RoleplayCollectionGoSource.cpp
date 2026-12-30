#include "RoleplayCollectionGoSource.h"
#include "GameEventMgr.h"
#include "GameObject.h"
#include "GameObjectCollectionMgr.h"
#include "GameObjectSettingsMgr.h"
#include "GridDefines.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Map.h"
#include "MapManager.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PoolMgr.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionGoView.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayVisibilityContext.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlotMap.h"
#include "WorldSession.h"
#ifdef ELUNA
#include "LuaEngine.h"
#include "BindingMap.h"
#endif
#include <algorithm>
#include <cmath>

namespace RpsCollection::GoSource
{
    namespace
    {
        using RpsWorldDecor::Store::Record;

        GameObject* Reject(std::string& error, char const* message)
        {
            error = message;
            return nullptr;
        }

        bool Standalone(GameObjectData const& data, bool groupReserved)
        {
            if (!data.dbData || data.spawnGroupData != sObjectMgr->GetDefaultSpawnGroup()
                || data.spawnTrackingData || !data.spawnTrackingQuestObjectives.empty()
                || data.poolId || sPoolMgr->IsPartOfAPool<GameObject>(data.spawnId)
                || data.phaseUseFlags || data.phaseId || data.phaseGroup || data.terrainSwapMap != -1
                || data.spawntimesecs < 0 || data.goState != GO_STATE_READY || data.artKit
                || data.scriptId || !data.StringId.empty() || sObjectMgr->GetGameObjectAddon(data.spawnId)
                || sObjectMgr->GetGameObjectOverride(data.spawnId))
                return false;

            auto const guid = ObjectGuid::Create<HighGuid::GameObject>(data.mapId, data.id, data.spawnId);
            if (!sObjectMgr->GetLinkedRespawnGuid(guid).IsEmpty())
                return false;
            // Both the positive and negative event lists control spawns.
            for (auto const& ids : sGameEventMgr->mGameEventGameobjectGuids)
                if (std::ranges::find(ids, data.spawnId) != ids.end())
                    return false;
            return groupReserved || GoLock::Standalone(data.spawnId);
        }

        bool HasScript(GameObject const& object)
        {
            if (object.GetScriptId() || object.GetSpellId())
                return true;
#ifdef ELUNA
            // The global binding check in InertModelFile cannot see map-only scripts.
            if (Eluna* engine = object.GetEluna())
            {
                auto bound = [&]<class Event>(Hooks::RegisterTypes type, Event count)
                {
                    auto* bindings = engine->GetBinding<EntryKey<Event>>(type);
                    if (!bindings)
                        return true;
                    for (uint32 event = 1; event < uint32(count); ++event)
                        if (bindings->HasBindingsFor(EntryKey<Event>(Event(event), object.GetEntry())))
                            return true;
                    return false;
                };
                return bound(Hooks::REGTYPE_GAMEOBJECT, Hooks::GAMEOBJECT_EVENT_COUNT)
                    || bound(Hooks::REGTYPE_GAMEOBJECT_GOSSIP, Hooks::GOSSIP_EVENT_COUNT);
            }
#endif
            return false;
        }

        QuaternionData Rotation(Record const& row)
        {
            return { row.RotX, row.RotY, row.RotZ, row.RotW };
        }

        bool ValidPose(Record const& row)
        {
            return Trinity::IsValidMapCoord(row.X, row.Y, row.Z) && Rotation(row).isUnit()
                && row.Scale >= 0.1f && row.Scale <= 3.f;
        }

        bool AtPosition(Position const& position, Record const& row)
        {
            return position.GetPositionX() == row.X && position.GetPositionY() == row.Y && position.GetPositionZ() == row.Z;
        }

        float Scale(GameObjectData const& data, GameObjectTemplate const& info)
        {
            return data.size > 0.f ? data.size : info.size;
        }

        bool ResolveVisual(GameObject const& object, Record& source, uint32 pinnedDecor)
        {
            namespace Models = RpsWorldDecor::Models;
            auto const* info = object.GetGOInfo();
            if (!info || info->entry != object.GetEntry() || info->displayId != object.GetDisplayId())
                return false;

            bool const wmo = info->type == GAMEOBJECT_TYPE_PHASEABLE_MO;
            if (!wmo && info->type != GAMEOBJECT_TYPE_GENERIC)
                return false;
            if (!pinnedDecor && !wmo)
            {
                Pair const pair = World::FindPair(0, info->entry, 0);
                if (pair.Enabled && RpsWorldDecor::Plot::InCatalog(pair.Decor))
                {
                    source.Entry = pair.Decor;
                    source.GameObjectPairVersion = pair.Version;
                    return true;
                }
            }

            // A standalone service model can use its file-backed visual. A
            // bound copy must never fall back to a different decor entry.
            if (!pinnedDecor && !Models::Enabled())
                return false;
            uint32 const file = World::InertModelFile(*info);
            if (!file || file >= Models::FileBase)
                return false;
            uint32 const entry = pinnedDecor ? pinnedDecor : Models::FileBase + file;
            if (Models::IsReserved(entry) && (entry != Models::FileBase + file || !Models::IsModel(entry)))
                return false;
            auto const* model = Models::Lookup(entry);
            auto const expected = wmo ? HOUSING_DECOR_MODEL_TYPE_WMO : HOUSING_DECOR_MODEL_TYPE_M2;
            if (!model || model->ModelType != expected || model->ModelFileDataID != int32(file))
                return false;
            source.Entry = entry;
            source.GameObjectPairVersion = 0;
            return true;
        }
    }

    static GameObject* ResolveSource(Player& player, uint64 spawn, Record& row, std::string& error,
        bool editing, uint32 pinnedDecor, bool service, bool groupReserved = false)
    {
        error.clear();
        if (!spawn || !player.IsInWorld()
            || player.IsBeingTeleported() || player.GetInstanceId() || player.GetActivePropertyId())
            return Reject(error, "Редактирование постоянных GO сейчас недоступно.");

        Map* map = player.FindMap();
        GameObjectData const* data = sObjectMgr->GetGameObjectData(spawn);
        if (!map || !map->IsWorldMap() || !data || data->spawnId != spawn || data->mapId != map->GetId()
            || data->spawnDifficulties.size() != 1 || data->spawnDifficulties.front() != map->GetDifficultyID()
            || !std::isfinite(data->size) || !data->spawnPoint.IsPositionValid() || !map->IsGridLoaded(data->spawnPoint))
            return Reject(error, "Укажите постоянный GO на текущей карте.");

        WorldSession const* session = player.GetSession();
        GameObjectAuthor const author = sGameObjectSettingsMgr.GetAuthor(spawn);
        if (!author.PlayerGuid || author.PlayerGuid != player.GetGUID().GetCounter()
            || !author.BnetAccountId || author.BnetAccountId != session->GetBattlenetAccountId())
            return Reject(error, "Редактировать GO может только создавший его персонаж.");
        if (sGameObjectCollectionMgr.IsProtectedSpawn(spawn) || RpsProperty::Market::IsEntrance(1, spawn)
            || sGameObjectSettingsMgr.GetClickFacts(spawn, GAMEOBJECT_TYPE_GENERIC).HasBehavior)
            return Reject(error, "Этот GO связан с коллекцией, входом в дом, телепортом или запиской.");

        if (!editing)
            GoView::Reveal(player, spawn);
        // Never load a grid on behalf of a selection. Reject overlapping
        // instances during a respawn rather than choosing an arbitrary GUID.
        auto [first, end] = map->GetGameObjectBySpawnIdStore().equal_range(spawn);
        GameObject* object = first != end ? first->second : nullptr;
        if (!object || ++first != end || !object->IsInWorld() || object->IsDestroyedObject()
            || object->GetGameObjectData() != data || object->GetEntry() != data->id || !object->isSpawned()
            || !object->isSpawnedByDefault() || object->GetRespawnTime() || map->GetGORespawnTime(spawn)
            || object->GetTransport() || !object->GetOwnerGUID().IsEmpty() || object->GetGoState() != GO_STATE_READY)
            return Reject(error, "Объект недоступен или меняет состояние. Повторите выбор.");
        if (!Standalone(*data, groupReserved) || HasScript(*object))
            return Reject(error, "Выберите отдельный GO без группы, события, сценария и особых настроек.");

        auto const scope = sRoleplayPhaseMgr.GetSpawnContext(RoleplayPhaseSpawnType::GameObject, spawn, data->mapId);
        if (!RoleplayVisibilityContext::CanSeeInPhaseContexts(player, *object)
            || !RpsWorldDecor::CanEdit(player, data->spawnPoint)
            || !RpsWorldDecor::ViewForPlacement(author.PlayerGuid, data->mapId, scope.PhaseId, scope.LayerMask, data->spawnPoint).Serial
            || (!editing && (!player.HaveAtClient(object) || !player.CanSeeOrDetect(object, { .DistanceCheck = true }))))
            return Reject(error, "GO должен быть видим на вашем участке в текущей фазе и слоях.");

        Record source;
        if (!ResolveVisual(*object, source, pinnedDecor))
            return Reject(error, pinnedDecor ? "Модель GO больше не совпадает с исходным декором. Объект оставлен на месте."
                : "Нужен GO без действий и сценариев с подходящей моделью M2 или WMO.");
        source.Id = row.Id;
        source.Revision = row.Revision;
        source.Owner = author.PlayerGuid;
        source.GameAccountId = session->GetAccountId();
        source.BnetAccountId = author.BnetAccountId;
        source.Map = data->mapId;
        source.Phase = scope.PhaseId;
        source.Layers = scope.LayerMask;
        source.GameObjectEntry = data->id;
        source.Service = service;
        source.X = data->spawnPoint.GetPositionX();
        source.Y = data->spawnPoint.GetPositionY();
        source.Z = data->spawnPoint.GetPositionZ();
        source.RotX = data->rotation.x;
        source.RotY = data->rotation.y;
        source.RotZ = data->rotation.z;
        source.RotW = data->rotation.w;
        source.Scale = Scale(*data, *object->GetGOInfo());

        // GameObject normalizes its runtime quaternion. Preserve the original
        // floats in the snapshot for the conditional database update.
        QuaternionData const& q = object->GetLocalRotation();
        float const dot = q.x * source.RotX + q.y * source.RotY + q.z * source.RotZ + q.w * source.RotW;
        if (!ValidPose(source) || !AtPosition(*object, source) || object->GetObjectScale() != source.Scale
            || !(std::abs(std::abs(dot) - 1.f) < 1e-5f))
            return Reject(error, "Проверьте положение, поворот и масштаб GO. Допустимый масштаб от 0,1 до 3.");
        row = source;
        return object;
    }

    GameObject* Resolve(Player& player, uint64 spawn, Record& row, std::string& error, bool editing)
    {
        if (!IsWorldThread() || !CanEditPermanentGo(player))
            return Reject(error, "Редактирование постоянных GO сейчас недоступно.");
        return ResolveSource(player, spawn, row, error, editing, 0, true);
    }

    GameObject* ResolveImport(Player& player, uint64 spawn, Record& row, std::string& error, uint32 pinnedDecor, bool groupReserved)
    {
        if (!IsWorldThread() || !Spawn::Enabled() || !GoLock::Busy(spawn) || !CanConvert(player))
            return Reject(error, "Преобразование GO в декор сейчас недоступно.");
        if (Spawn::Bound(spawn) != bool(pinnedDecor))
            return Reject(error, "Связь GO с декором изменилась. Выберите объект заново.");
        WorldMode const mode = ResolveWorldMode(player);
        bool const service = mode == WorldMode::Service;
        if (service ? !CanEditPermanentGo(player) : mode != WorldMode::Personal || !pinnedDecor
            || RpsWorldDecor::Models::IsReserved(pinnedDecor))
            return Reject(error, "Для отдельного GO нужен служебный режим ГМ. В личном режиме можно вернуть только свой декор.");
        return ResolveSource(player, spawn, row, error, false, pinnedDecor, service, groupReserved);
    }

    bool ApplyCommitted(uint64 spawn, uint32 goEntry, Record const& from, Record const& to)
    {
        if (!IsWorldThread() || !GoLock::Busy(spawn) || !goEntry || from.Map != to.Map || !from.Owner || from.Owner != to.Owner
            || from.Phase != to.Phase || from.Layers != to.Layers
            || from.GameObjectEntry != goEntry || to.GameObjectEntry != goEntry || !ValidPose(from) || !ValidPose(to))
            return false;
        GameObjectData const* current = sObjectMgr->GetGameObjectData(spawn);
        GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(goEntry);
        if (!current || !info || current->id != goEntry || current->mapId != from.Map || current->spawnId != spawn
            || !AtPosition(current->spawnPoint, from) || current->rotation != Rotation(from) || Scale(*current, *info) != from.Scale)
            return false;

        QuaternionData const rotation = Rotation(to);
        float yaw = current->spawnPoint.GetOrientation();
        if (rotation != current->rotation)
        {
            float pitch, roll;
            rotation.toEulerAnglesZYX(yaw, pitch, roll);
            yaw = Position::NormalizeOrientation(yaw);
        }
        if (!std::isfinite(yaw))
            return false;

        // RemoveFromActive reads the spawn point to release the original grid.
        // Do this before changing ObjectMgr, including moves across grid edges.
        Map* map = sMapMgr->FindMap(to.Map, 0);
        if (map)
        {
            auto [first, end] = map->GetGameObjectBySpawnIdStore().equal_range(spawn);
            if (first != end)
            {
                GameObject* old = first->second;
                if (!old || ++first != end || !old->IsInWorld() || old->IsDestroyedObject() || old->GetGameObjectData() != current)
                    return false;
                map->RemoveFromMap(old, true);
            }
        }

        // Keep the new grid index even when no player remains on this map.
        GameObjectData& data = sObjectMgr->NewOrExistGameObjectData(spawn);
        sObjectMgr->RemoveGameobjectFromGrid(&data);
        data.spawnPoint.Relocate(to.X, to.Y, to.Z, yaw);
        data.rotation = rotation;
        if (from.Scale != to.Scale)
            data.size = to.Scale;
        sObjectMgr->AddGameobjectToGrid(&data);

        // Despite its name this factory reads ObjectMgr's cached spawn.
        return !map || !map->IsGridLoaded(to.X, to.Y) || GameObject::CreateGameObjectFromDB(spawn, map);
    }
}
