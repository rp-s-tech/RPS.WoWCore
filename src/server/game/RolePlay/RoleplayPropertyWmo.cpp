#include "RoleplayPropertyWmo.h"

#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectModel.h"
#include "GridDefines.h"
#include "GridNotifiers.h"
#include "HouseInteriorMap.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "HousingRoomEntity.h"
#include "MeshObject.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PhasingHandler.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayRoomHotfix.h"
#include "TerrainMgr.h"
#include "WorldSession.h"
#include <algorithm>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace RpsProperty::Wmo
{
    namespace
    {
        struct Placement
        {
            uint32 Entry;
            Position Pos;
        };

        // Only committed placements are visible to map creation. Pending writes and their
        // callbacks belong to the world thread, not to the session that issued the command.
        std::mutex ShellLock;
        std::unordered_map<uint64, Placement> Shells;
        std::unordered_set<uint64> Pending;
        AsyncCallbackProcessor<TransactionCallback> Writes;

        HouseInteriorMap* CurrentMap(Player& owner, uint64 id)
        {
            if (!id || !owner.IsInWorld() || owner.IsBeingTeleported() || owner.GetActivePropertyId() != id
                || owner.GetMapId() != MapManager::PropertyWmoMapId || MapManager::GetMapPropertyId(owner.FindMap()) != id)
                return nullptr;

            HouseInteriorMap* map = dynamic_cast<HouseInteriorMap*>(owner.GetMap());
            if (!map || !MapManager::CanEnterPropertyMap(map, &owner) || map->GetOwnerGuid() != owner.GetGUID())
                return nullptr;

            return map;
        }

        bool CanManage(Player& owner)
        {
            return WmoEnabled() && owner.IsInWorld() && !owner.IsBeingTeleported() && !owner.IsPropertyGuest() && owner.GetSession()
                && owner.GetSession()->HasPermission(rbac::RBAC_PERM_COMMAND_RPS_HOME);
        }

        // Check the actual collision model, not the name of the template. Linked objects
        // would spawn as a side effect of CreateGameObject, even during validation.
        bool Construct(HouseInteriorMap& map, Placement const& data, bool validateOnly)
        {
            Housing const* housing = map.GetLayoutForSpawn();
            GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(data.Entry);
            if (!housing || !housing->IsInsidePropertyInterior(data.Pos) || !info || !info->displayId
                || !sGameObjectDisplayInfoStore.LookupEntry(info->displayId) || info->GetLinkedGameObjectEntry()
                || info->ScriptId || !info->AIName.empty()
                || (info->type != GAMEOBJECT_TYPE_GENERIC && info->type != GAMEOBJECT_TYPE_PHASEABLE_MO
                    && !(info->type == GAMEOBJECT_TYPE_GOOBER && info->IsEmptyForWorldSettings)))
                return false;

            std::unique_ptr<GameObject> object(GameObject::CreateGameObject(data.Entry, &map, data.Pos,
                QuaternionData::fromOrientation(data.Pos.GetOrientation()), InitialPhaseShift(), 255, GO_STATE_READY));
            if (!object)
                return false;

            bool const valid = object->GetEntry() == data.Entry && object->m_model && object->m_model->IsMapObject();
            if (validateOnly || !valid)
            {
                // CreateGameObject registers the GUID before AddToMap.
                map.RemoveInfiniteGameObject(object->GetGUID());
                return valid;
            }

            PhasingHandler::InitDbPhaseShift(object->GetPhaseShift(), PHASE_USE_FLAGS_ALWAYS_VISIBLE, 0, 0);
            object->SetFlag(GO_FLAG_NOT_SELECTABLE);
            // Keep the GO for server collision only. Clients see its model once,
            // through the room component that the native editor can hit-test.
            object->m_serverSideVisibility.SetValue(SERVERSIDE_VISIBILITY_GM, SEC_CONSOLE);
            object->setActive(true);
            if (!map.AddToMap(object.get()))
            {
                map.RemoveInfiniteGameObject(object->GetGUID());
                return false;
            }

            object->EnableCollision(true);
            map.SetPropertyWmoGuid(object->GetGUID());
            object.release(); // ownership passed to the instance, no gameobject spawnId
            return true;
        }

        void Write(Player& owner, uint64 id, Placement data)
        {
            if (RpsCollection::Home::Occupied(id))
            {
                ChatHandler(owner.GetSession()).SendSysMessage("Перед заменой оболочки верните вещи из серверной коллекции на склад.");
                return;
            }
            if (Market::Enabled() && (Market::IsTemplate(id) || Market::Store::PendingTemplate(id)
                || std::ranges::any_of(Market::Store::All(), [id](auto const& pair) { return pair.second.PropertyId == id; })))
            {
                ChatHandler(owner.GetSession()).SendSysMessage("Оболочка уже привязана к помещению. Изменять её в действующем доме нельзя.");
                return;
            }

            if (Pending.contains(id))
            {
                ChatHandler(owner.GetSession()).SendSysMessage("Предыдущая операция с WMO ещё сохраняется.");
                return;
            }

            {
                std::lock_guard lock(ShellLock);
                if (Shells.contains(id) == bool(data.Entry))
                {
                    ChatHandler(owner.GetSession()).SendSysMessage(data.Entry
                        ? "У дома уже есть WMO. Для замены сначала выполните .rps home unwmo."
                        : "У дома нет установленной WMO.");
                    return;
                }
            }

            auto* stmt = CharacterDatabase.GetPreparedStatement(data.Entry ? CHAR_INS_PROPERTY_WMO : CHAR_DEL_PROPERTY_WMO);
            stmt->setUInt64(0, id);
            if (data.Entry)
            {
                stmt->setUInt32(1, data.Entry);
                stmt->setFloat(2, data.Pos.GetPositionX());
                stmt->setFloat(3, data.Pos.GetPositionY());
                stmt->setFloat(4, data.Pos.GetPositionZ());
                stmt->setFloat(5, data.Pos.GetOrientation());
            }
            CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
            if (!data.Entry)
            {
                // Standalone houses do not require the market guard table.
                // A duplicate shell key aborts removal even if the collection
                // snapshot was unavailable when the server started.
                trans->RequireSession();
                trans->PAppend("INSERT INTO rps_property_wmo SELECT w.* FROM rps_property_wmo w "
                    "WHERE w.propertyId={} AND EXISTS (SELECT 1 FROM rps_property_decor d "
                    "WHERE d.propertyId=w.propertyId AND CAST(d.sourceValue AS BINARY)='RPS_COLLECTION' FOR UPDATE)", id);
            }
            trans->Append(stmt);
            {
                std::lock_guard lock(ShellLock);
                Pending.insert(id);
            }
            Writes.AddCallback(CharacterDatabase.AsyncCommitTransaction(trans)).AfterComplete(
                [id, data, guid = owner.GetGUID()](bool success)
                {
                    {
                        std::lock_guard lock(ShellLock);
                        Pending.erase(id);
                        if (success && data.Entry)
                            Shells.insert_or_assign(id, data);
                        else if (success)
                            Shells.erase(id);
                    }

                    Player* player = ObjectAccessor::FindPlayer(guid);
                    if (!player || !player->GetSession())
                        return;

                    ChatHandler chat(player->GetSession());
                    if (!success)
                    {
                        chat.SendSysMessage("База данных отклонила изменение WMO. Помещение сохранено в прежнем виде.");
                        return;
                    }

                    if (HouseInteriorMap* map = CurrentMap(*player, id))
                    {
                        if (!data.Entry)
                            Despawn(*map);
                        else if (!Spawn(*map))
                        {
                            chat.SendSysMessage("WMO сохранена, но не создана. Проверьте модель или выполните .rps home unwmo.");
                            return;
                        }
                        if (!map->RefreshPropertyRoomMesh())
                        {
                            chat.SendSysMessage("Изменение сохранено, но комната не обновилась. Выйдите и войдите в дом снова.");
                            return;
                        }
                    }
                    chat.PSendSysMessage(data.Entry ? "WMO дома %llu установлена." : "WMO дома %llu удалена. Декор сохранён.",
                        static_cast<unsigned long long>(id));
                });
        }
    }

    bool DiscoverBounds(Position const& origin, float minZ, float maxZ, Position& lower, Position& upper)
    {
        if (!origin.IsPositionValid() || !(minZ < maxZ && minZ <= origin.GetPositionZ() && origin.GetPositionZ() <= maxZ))
            return false;

        // Map 5001 is one rectangular island. Follow its central tile row and
        // column at startup, then reject holes before publishing a single room.
        auto exists = [](int32 x, int32 y)
        {
            return TerrainInfo::ExistMap(MapManager::PropertyWmoMapId, x, y, false);
        };
        GridCoord const grid = Trinity::ComputeGridCoord(origin.GetPositionX(), origin.GetPositionY());
        int32 const x0 = MAX_NUMBER_OF_GRIDS - 1 - int32(grid.x_coord);
        int32 const y0 = MAX_NUMBER_OF_GRIDS - 1 - int32(grid.y_coord);
        int32 firstX = x0, firstY = y0, lastX = x0, lastY = y0;
        while (firstX > 0 && exists(firstX - 1, y0))
            --firstX;
        while (firstY > 0 && exists(x0, firstY - 1))
            --firstY;
        while (lastX + 1 < MAX_NUMBER_OF_GRIDS && exists(lastX + 1, y0))
            ++lastX;
        while (lastY + 1 < MAX_NUMBER_OF_GRIDS && exists(x0, lastY + 1))
            ++lastY;
        for (int32 x = firstX; x <= lastX; ++x)
            for (int32 y = firstY; y <= lastY; ++y)
                if (!exists(x, y))
                {
                    TC_LOG_ERROR("housing", "RPS WMO: missing or invalid map tile 5001 ({}, {})", x, y);
                    return false;
                }

        // Tile numbers decrease along world axes. Stay just inside shared edges
        // so neither grid rounding nor a DB float round trip selects a void tile.
        constexpr float inset = 0.01f;
        lower = Position((CENTER_GRID_ID - lastX - 1) * SIZE_OF_GRIDS + inset,
            (CENTER_GRID_ID - lastY - 1) * SIZE_OF_GRIDS + inset, minZ);
        upper = Position((CENTER_GRID_ID - firstX) * SIZE_OF_GRIDS - inset,
            (CENTER_GRID_ID - firstY) * SIZE_OF_GRIDS - inset, maxZ);
        return lower.IsPositionValid() && upper.IsPositionValid()
            && origin.GetPositionX() >= lower.GetPositionX() && origin.GetPositionX() <= upper.GetPositionX()
            && origin.GetPositionY() >= lower.GetPositionY() && origin.GetPositionY() <= upper.GetPositionY();
    }

    bool PublishRoom(Position const& origin, Position const& lower, Position const& upper)
    {
        // The editor looks up HouseRoom -> RoomWmoData and RoomGridLine
        // before sending CMSG_HOUSING_DECOR_PLACE. A mesh geobox alone
        // leaves it picking against the entry hall's 5 x 11 footprint.
        auto const* hall = sHouseRoomStore.LookupEntry(sHousingMgr.GetEntryHallRoomEntryId());
        if (!hall || sHouseRoomStore.HasRecord(RoomId) || sRoomGridLineStore.HasRecord(RoomId)
            || sRoomComponentStore.HasRecord(RoomId) || sRoomWmoDataStore.HasRecord(RoomId))
            return false;
        auto const* slots = sHousingMgr.GetRoomComponents(hall->RoomWmoDataID);
        if (!slots)
            return false;
        auto floor = std::find_if(slots->begin(), slots->end(), [](RoomComponentData const& slot)
        {
            return slot.Type == HOUSING_ROOM_COMPONENT_FLOOR;
        });
        auto const* source = floor != slots->end() ? sRoomComponentStore.LookupEntry(floor->ID) : nullptr;
        if (!source)
            return false;

        // The entity and all saved transforms keep the original anchor. Only
        // the picking rectangle is offset when the island is asymmetric.
        RoomWmoDataEntry bounds{ RoomId,
            lower.GetPositionX() - origin.GetPositionX(), lower.GetPositionY() - origin.GetPositionY(), lower.GetPositionZ() - origin.GetPositionZ(),
            upper.GetPositionX() - origin.GetPositionX(), upper.GetPositionY() - origin.GetPositionY(), upper.GetPositionZ() - origin.GetPositionZ(),
            upper.GetPositionZ() - lower.GetPositionZ() };
        RoomGridLineEntry grid{ {}, RoomId, upper.GetPositionX() - lower.GetPositionX(), upper.GetPositionY() - lower.GetPositionY(), RoomId };
        grid.Offset.X = (bounds.BoundingBoxMinX + bounds.BoundingBoxMaxX) * 0.5f;
        grid.Offset.Y = (bounds.BoundingBoxMinY + bounds.BoundingBoxMaxY) * 0.5f;
        RoomComponentEntry component = *source;
        component.ID = RoomId;
        component.RoomWmoDataID = RoomId;
        HouseRoomEntry room = *hall;
        room.ID = RoomId;
        room.RoomWmoDataID = RoomId;
        room.Flags &= ~HOUSING_ROOM_FLAG_UNLOCKED_BY_DEFAULT;
        RoomHotfix::PublishRoomRecord(sRoomWmoDataStore, bounds);
        RoomHotfix::PublishRoomRecord(sRoomGridLineStore, grid);
        RoomHotfix::PublishRoomRecord(sRoomComponentStore, component);
        RoomHotfix::PublishRoomRecord(sHouseRoomStore, room);
        TC_LOG_INFO("housing", "RPS WMO: published HouseRoom {} grid {} x {}, origin {}, world bounds {} to {}, floor source {}",
            RoomId, grid.SizeX, grid.SizeY, origin.ToString(), lower.ToString(), upper.ToString(), source->ID);
        return true;
    }

    // The grid visitor is capped at one terrain tile. Visit only the logical
    // parent and its shell first, even on a login far from the room origin.
    // Furniture and players continue to use normal spatial visibility.
    void VisitRoom(Trinity::VisibleNotifier& notifier)
    {
        Player& player = notifier.i_player;
        if (player.GetMapId() != MapManager::PropertyWmoMapId || !WmoEnabled())
            return;
        auto* map = dynamic_cast<HouseInteriorMap*>(player.FindMap());
        if (!map || map->GetPropertyId() != player.GetActivePropertyId() || map->GetRoomEntities().size() != 1)
            return;

        HousingRoomEntity* room = map->GetRoomEntities().front();
        if (!room || !room->IsInWorld())
            return;
        notifier.vis_guids.erase(room->GetGUID());
        player.UpdateVisibilityOf(room, notifier.i_data, notifier.i_visibleNow);
        auto const& meshes = map->GetRoomMeshObjects();
        if (auto it = meshes.find(room->GetGUID()); it != meshes.end() && it->second.size() == 1)
            if (MeshObject* mesh = map->GetMeshObject(it->second.front()))
            {
                notifier.vis_guids.erase(mesh->GetGUID());
                player.UpdateVisibilityOf(mesh, notifier.i_data, notifier.i_visibleNow);
            }
    }

    bool Initialize()
    {
        PreparedQueryResult result = CharacterDatabase.Query(CharacterDatabase.GetPreparedStatement(CHAR_SEL_PROPERTY_WMO));
        if (!result)
        {
            TC_LOG_ERROR("housing", "RPS map 5001 disabled: cannot read the WMO registry.");
            return false;
        }
        do
        {
            Field* row = result->Fetch();
            if (!row[0].IsNull())
                Shells.emplace(row[0].GetUInt64(), Placement{ row[1].GetUInt32(),
                    Position(row[2].GetFloat(), row[3].GetFloat(), row[4].GetFloat(), row[5].GetFloat()) });
        }
        while (result->NextRow());
        return true;
    }

    void Update()
    {
        Writes.ProcessReadyCallbacks();
    }

    bool HasShell(uint64 propertyId)
    {
        std::lock_guard lock(ShellLock);
        return WmoEnabled() && !Pending.contains(propertyId) && Shells.contains(propertyId);
    }

    bool IsPending(uint64 propertyId)
    {
        std::lock_guard lock(ShellLock);
        return Pending.contains(propertyId);
    }

    void PublishCopy(uint64 source, uint64 target)
    {
        std::lock_guard lock(ShellLock);
        if (auto it = Shells.find(source); it != Shells.end())
            Shells.emplace(target, it->second);
        else
            TC_LOG_ERROR("housing", "RPS property {} has no committed source shell {}", target, source);
    }

    void Forget(uint64 propertyId)
    {
        std::lock_guard lock(ShellLock);
        Shells.erase(propertyId);
    }

    void Add(Player& owner, uint32 entry)
    {
        uint64 const id = owner.GetActivePropertyId();
        HouseInteriorMap* map = CurrentMap(owner, id);
        if (!map || !CanManage(owner))
        {
            ChatHandler(owner.GetSession()).SendSysMessage("Установить WMO можно только в своём помещении на 5001 с правом управления домами.");
            return;
        }

        Placement const data{ entry, owner.GetPosition() };
        if (!Construct(*map, data, true))
        {
            ChatHandler(owner.GetSession()).SendSysMessage("Нужна статичная WMO с серверной моделью коллизий. Проверьте entry и границы помещения.");
            return;
        }

        Write(owner, id, data);
    }

    void Remove(Player& owner, uint64 propertyId)
    {
        // Outside removal recovers a house whose collision asset became unavailable.
        uint64 const id = propertyId ? propertyId : owner.GetActivePropertyId();
        if (!id || !CanManage(owner) || (owner.GetActivePropertyId() && !CurrentMap(owner, id))
            || !std::ranges::any_of(List(owner), [id](Record const& house)
                { return house.Id == id && house.MapId == MapManager::PropertyWmoMapId; }))
        {
            ChatHandler(owner.GetSession()).SendSysMessage("Войдите в своё помещение на 5001 или укажите его ID в .rps home unwmo <ID>.");
            return;
        }

        Write(owner, id, {});
    }

    bool Spawn(HouseInteriorMap& map)
    {
        if (!WmoEnabled() || map.GetId() != MapManager::PropertyWmoMapId || !map.GetPropertyId())
            return false;
        Placement data{};
        {
            std::lock_guard lock(ShellLock);
            if (auto itr = Shells.find(map.GetPropertyId()); itr != Shells.end())
                data = itr->second;
        }

        // A commit can finish after the owner has left, while the instance still exists.
        // Reconcile against the current row even if a previous GUID is still live.
        if (!map.GetPropertyWmoGuid().IsEmpty())
        {
            if (GameObject* existing = map.GetGameObject(map.GetPropertyWmoGuid()))
                if (existing->GetEntry() == data.Entry && existing->GetPosition() == data.Pos)
                    return true;
            Despawn(map);
        }
        if (!data.Entry)
            return true; // empty room for the first .gobject add
        if (Construct(map, data, false))
            return true;

        TC_LOG_ERROR("housing", "WMO {} unavailable for property {}. Check collision data, template and interior bounds.",
            data.Entry, map.GetPropertyId());
        return false;
    }

    void Despawn(HouseInteriorMap& map)
    {
        ObjectGuid const guid = map.GetPropertyWmoGuid();
        if (guid.IsEmpty())
            return;
        map.SetPropertyWmoGuid(ObjectGuid::Empty);
        if (GameObject* object = map.GetGameObject(guid))
            map.RemoveFromMap(object, true);
    }
}

MeshObject* HouseInteriorMap::CreatePropertyRoomMesh(Housing::Room const& room, int32 factionThemeID)
{
    GameObject* shell = GetGameObject(GetPropertyWmoGuid());
    if (!IsCustomPropertyInterior() || !shell)
        return nullptr;

    auto const* display = sGameObjectDisplayInfoStore.LookupEntry(shell->GetDisplayId());
    auto const* data = sHousingMgr.GetHouseRoomData(room.RoomEntryId);
    auto const* components = data ? sHousingMgr.GetRoomComponents(data->RoomWmoDataID) : nullptr;
    Position lower, upper;
    if (!display || display->FileDataID <= 0 || !components || !RpsProperty::Wmo::GetBounds(lower, upper))
        return nullptr;

    // Use a real floor slot and its theme for editor picking, without creating
    // any stock walls, doors or floor geometry. The room remains the decor anchor.
    for (RoomComponentData const& component : *components)
    {
        if (component.Type != HOUSING_ROOM_COMPONENT_FLOOR)
            continue;
        auto options = SelectComponentOptions(room, component, factionThemeID, nullptr);
        if (options.empty())
            continue;
        auto const* option = options.front();
        Position const origin = GetRoomWorldPosition(room);
        Position const world = shell->GetPosition();
        Position const local = origin.GetPositionOffsetTo(world);
        MeshObject* mesh = MeshObject::CreateMeshObject(this, local, QuaternionData::fromOrientation(local.GetOrientation()),
            shell->GetObjectScale(), display->FileDataID, true, room.Guid, 3, &world);
        if (!mesh)
            return nullptr;
        PhasingHandler::InitDbPhaseShift(mesh->GetPhaseShift(), PHASE_USE_FLAGS_ALWAYS_VISIBLE, 0, 0);
        mesh->SetVisibilityDistanceOverride(lower.GetExactDist(upper) + 1.0f);
        mesh->InitHousingRoomComponentData(room.Guid, option->ID, RpsProperty::Wmo::RoomId, component.Type,
            option->SubType, option->Type, GetComponentHouseThemeID(room, component, option), 0, option->RoomComponentID,
            lower.GetPositionX() - origin.GetPositionX(), lower.GetPositionY() - origin.GetPositionY(), lower.GetPositionZ() - origin.GetPositionZ(),
            upper.GetPositionX() - origin.GetPositionX(), upper.GetPositionY() - origin.GetPositionY(), upper.GetPositionZ() - origin.GetPositionZ());
        TC_LOG_INFO("housing", "RPS WMO: property {} room {} GO {} FileDataID {} mesh {}", GetPropertyId(),
            room.Guid.ToString(), shell->GetEntry(), display->FileDataID, mesh->GetGUID().ToString());
        return mesh;
    }
    return nullptr;
}

bool HouseInteriorMap::RefreshPropertyRoomMesh()
{
    if (!IsCustomPropertyInterior())
        return false;
    Housing const* layout = GetLayoutForSpawn();
    if (!layout)
        return false;
    auto rooms = layout->GetRooms();
    if (rooms.size() != 1)
        return false;
    Housing::Room const& room = *rooms.front();
    HousingRoomEntity* entity = FindRoomEntity(room.Guid);
    if (!entity)
        return false;
    auto& meshes = _roomMeshObjects[room.Guid];
    for (ObjectGuid guid : meshes)
        if (MeshObject* mesh = GetMeshObject(guid))
            RemoveFromMap(mesh, true);
    meshes.clear();
    if (!GetPropertyWmoGuid().IsEmpty())
        if (MeshObject* mesh = CreatePropertyRoomMesh(room, sHousingMgr.GetFactionDefaultThemeID(layout->GetNeighborhoodFaction())))
        {
            if (AddToMap(mesh))
                meshes.push_back(mesh->GetGUID());
            else
                delete mesh;
        }
    entity->ReplaceMeshObjects(meshes);
    return GetPropertyWmoGuid().IsEmpty() || !meshes.empty();
}
