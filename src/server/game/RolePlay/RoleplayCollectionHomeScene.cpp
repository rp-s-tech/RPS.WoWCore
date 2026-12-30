#include "RoleplayCollectionHomeScene.h"

#include "Account.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameObject.h"
#include "GameTime.h"
#include "HouseInteriorMap.h"
#include "HousingMgr.h"
#include "HousingPackets.h"
#include "HousingRoomEntity.h"
#include "MapManager.h"
#include "MeshObject.h"
#include "Player.h"
#include "RealmList.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionGuestAccess.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPropertyGuest.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldPlotMap.h"
#include "WorldSession.h"
#include <algorithm>
#include <cmath>

namespace RpsCollection::HomeScene
{
    // Keep Housing's statement mapping, property write tracking and GUID encoding.
    // The native catalog is independent of collection inventory.
    struct Access
    {
        static uint64 Id(Housing const& house, ObjectGuid guid) { return house.GetDecorDbId(guid); }

        static void Write(Housing const& house, CharacterDatabaseTransaction const& tx, Change const& change)
        {
            if (change.Op == Operation::Dye)
            {
                // LockPlacement already checked the exact old pose, colors and
                // active room. Do not replace the row or alter any other field.
                auto const& colors = change.Decor.DyeSlots;
                tx->PAppend("UPDATE rps_property_decor SET dyeSlot0={},dyeSlot1={},dyeSlot2={} "
                    "WHERE propertyId={} AND id={} AND roomGuid={} AND CAST(sourceValue AS BINARY)='RPS_COLLECTION'",
                    colors[0], colors[1], colors[2], change.PropertyId, change.DecorId, change.Decor.RoomGuid.GetCounter());
                RpsWorldDecor::Links::Guard(tx);
                return;
            }
            // A newly placed room may still exist only in memory. An orphaned
            // room key would prevent the entire property from loading on login.
            if (change.Op != Operation::Remove)
            {
                auto const& room = *house.GetRoom(change.Decor.RoomGuid);
                tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM rps_property_rooms WHERE propertyId={} AND id={} "
                    "AND gridX={} AND gridY={} AND floorIndex={} AND orientation={} FOR UPDATE)",
                    change.PropertyId, room.Guid.GetCounter(), room.GridX, room.GridY, room.FloorIndex, room.Orientation);
                // Recheck the destination under the room lock before adding an
                // occupant. A guest snapshot can be stale even on a same-room
                // move. Exclude the moving copy so a full room allows a move.
                if (house.GetPropertySnapshotAccount() || change.Op == Operation::Place || change.ChangedRoom)
                    tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                        "WHERE (SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={} AND roomGuid={} AND id<>{} FOR UPDATE)>={}",
                        change.PropertyId, room.Guid.GetCounter(), change.DecorId, MAX_HOUSING_DECOR_PER_ROOM);
            }
            // MOVE also replaces the room key. A guarded delete plus insert keeps
            // the same identity and works for a repeated pose (zero changed rows).
            if (change.Op != Operation::Place)
            {
                auto* stmt = house.PrepareHousingStatement(CHAR_DEL_CHARACTER_HOUSING_DECOR_SINGLE);
                stmt->setUInt64(0, change.PropertyId);
                stmt->setUInt64(1, change.DecorId);
                tx->Append(stmt);
                RpsWorldDecor::Links::Guard(tx);
            }
            if (change.Op != Operation::Remove)
            {
                auto* stmt = house.PrepareHousingStatement(CHAR_INS_CHARACTER_HOUSING_DECOR);
                house.BindDecorInsert(stmt, change.Decor.Guid, change.Decor);
                tx->Append(stmt);
                RpsWorldDecor::Links::Guard(tx);
            }
        }

        static void Apply(Housing& house, Change const& change)
        {
            if (change.Op == Operation::Dye)
            {
                house._placedDecor.at(change.Decor.Guid).DyeSlots = change.Decor.DyeSlots;
                return;
            }
            if (change.Op == Operation::Remove)
                house._placedDecor.erase(change.Decor.Guid);
            else
                house._placedDecor.insert_or_assign(change.Decor.Guid, change.Decor);
            house.RecalculateBudgets();
        }
    };

    namespace
    {
        bool Property(Housing const& house)
        {
            return HomesEnabled() && house.GetPropertyId() && !house.GetHouseGuid().IsEmpty()
                && (house.GetPropertyMapId() == HOUSE_INTERIOR_MAP_ID || house.IsCustomPropertyInterior());
        }

        HouseInteriorMap* Interior(Player& player, Housing const& house)
        {
            if (!Property(house) || !IsWorldThread() || !player.GetSession() || player.GetSession()->PlayerLogout()
                || !player.IsInWorld() || player.IsBeingTeleported() || player.IsPropertyGuest() || !player.HasValidPropertyVisit()
                || player.GetActivePropertyId() != house.GetPropertyId() || player.GetHousing() != &house
                || house.GetOwner() != &player || house.GetOwnerGuid() != player.GetGUID())
                return nullptr;
            auto* map = dynamic_cast<HouseInteriorMap*>(player.FindMap());
            return map && map->GetId() == house.GetPropertyMapId() && map->GetPropertyId() == house.GetPropertyId()
                && map->GetOwnerGuid() == player.GetGUID() && map->GetOwnerHousing() == &house ? map : nullptr;
        }

        bool Independent(Housing const& house, Housing::PlacedDecor const& decor)
        {
            return decor.SourceType == DECOR_SOURCE_STANDARD && decor.SourceValue == Source && !decor.Locked
                && decor.ParentDecorGuid.IsEmpty() && decor.PetGuid.IsEmpty() && !decor.PetFlag
                && std::ranges::none_of(house.GetPlacedDecorMap(), [&](auto const& pair)
                    { return pair.second.ParentDecorGuid == decor.Guid; });
        }

        Change Snapshot(Housing const& house, HouseInteriorMap const& map, Housing::PlacedDecor const& decor,
            Operation op, bool changedRoom = false)
        {
            return { house.GetPropertyId(), DbId(house, decor.Guid), decor, op, map.GetId(), map.GetInstanceId(),
                house.GetOwnerGuid(), house.GetHouseGuid(), map.GetPropertyKey(), changedRoom };
        }

        HousingResult PositionInRoom(Housing const& house, HouseInteriorMap const& map, Housing::PlacedDecor& decor,
            Position const& target, QuaternionData const& rotation)
        {
            if (!target.IsPositionValid() || !std::isfinite(rotation.x) || !std::isfinite(rotation.y)
                || !std::isfinite(rotation.z) || !std::isfinite(rotation.w))
                return HOUSING_RESULT_BOUNDS_FAILURE_ROOM;

            float const x = target.GetPositionX(), y = target.GetPositionY(), z = target.GetPositionZ();
            ObjectGuid const room = house.FindRoomGuidAtPosition(x, y, z);
            if (Housing::IsExteriorDecorPlacement(room) || !house.GetRoom(room)
                || std::ranges::none_of(map.GetRoomEntities(), [&](HousingRoomEntity const* entity)
                    { return entity && entity->IsInWorld() && entity->GetGUID() == room; }))
                return HOUSING_RESULT_ROOM_NOT_FOUND;
            if (auto result = house.CheckInteriorDecorBounds(room, x, y, z); result != HOUSING_RESULT_SUCCESS)
                return result;
            // Map 5001 has a single logical room whose WMO can extend beyond
            // the generic placement radius. Its bounds have already been checked.
            Position const anchor = house.IsCustomPropertyInterior() ? target : house.GetDecorPlacementAnchor(room);
            if (auto result = sHousingMgr.ValidateDecorPlacement(decor.DecorEntryId, target, anchor, house.GetLevel());
                result != HOUSING_RESULT_SUCCESS)
                return result;
            if (room != decor.RoomGuid && !house.GetPropertySnapshotAccount()
                && std::ranges::count_if(house.GetPlacedDecorMap(), [&](auto const& pair)
                { return pair.second.RoomGuid == room; }) >= MAX_HOUSING_DECOR_PER_ROOM)
                return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;

            decor.RoomGuid = room;
            decor.PosX = x;
            decor.PosY = y;
            decor.PosZ = z;
            decor.RotationX = rotation.x;
            decor.RotationY = rotation.y;
            decor.RotationZ = rotation.z;
            decor.RotationW = rotation.w;
            return HOUSING_RESULT_SUCCESS;
        }

        bool AssignPlacementGuid(Player& player, Housing& house, Housing::PlacedDecor& decor, uint32 clientEntry,
            uint64 itemId, WorldPackets::Housing::HousingDecorPlace const* packet)
        {
            // A command consumes the same copy as a drag. Preserve the published
            // key through its transition from the shelf into the room.
            bool const useOffer = packet || (HousingCatalogEnabled()
                && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true));
            if (packet)
                decor.Guid = packet->DecorGuid;
            else if (useOffer)
                decor.Guid = Catalog::PlacementKey(player, house, itemId, clientEntry);
            else
                decor.Guid = house.GenerateDecorGuid(clientEntry);
            uint64 const id = DbId(house, decor.Guid);
            return id && (useOffer ? Catalog::IsOffer(decor.Guid) : id < (uint64(1) << 63))
                && !house.GetPlacedDecor(decor.Guid)
                && decor.Guid == ObjectGuid::Create<HighGuid::Housing>(1, sRealmList->GetCurrentRealmId().Realm, clientEntry, id);
        }

        // The editor round-trips the orientation through Euler angles. A sign
        // change of the whole quaternion represents the same rotation.
        bool SameRotation(std::array<float, 4> const& actual, std::array<float, 4> const& expected)
        {
            auto matches = [&](float sign)
            {
                for (size_t i = 0; i < actual.size(); ++i)
                    if (!(std::abs(actual[i] - sign * expected[i]) <= 0.0001f))
                        return false;
                return true;
            };
            return matches(1.f) || matches(-1.f);
        }

        template<class Packet>
        HousingResult PacketPose(Housing const& house, HouseInteriorMap const& map, Housing::PlacedDecor& decor, Packet const& packet,
            Placement const* fixedPose = nullptr)
        {
            auto const& euler = packet.Rotation.Pos;
            if (!std::isfinite(packet.Scale) || packet.Scale < 0.f || !std::isfinite(euler.GetPositionX())
                || !std::isfinite(euler.GetPositionY()) || !std::isfinite(euler.GetPositionZ()))
                return HOUSING_RESULT_INVALID_INTERACTION;
            ObjectGuid const previous = decor.RoomGuid;
            auto rotation = QuaternionData::fromEulerAnglesZYX(euler.GetPositionX(), euler.GetPositionY(), euler.GetPositionZ());
            if (fixedPose)
            {
                auto const& q = fixedPose->Rotation;
                if ((packet.Scale != 0.f && std::abs(packet.Scale - fixedPose->Scale) > 0.0001f)
                    || !SameRotation({ rotation.x, rotation.y, rotation.z, rotation.w }, q)
                    || (packet.Quaternion != std::array<float, 4>{} && !SameRotation(packet.Quaternion, q)))
                    return HOUSING_RESULT_INVALID_INTERACTION;
                // Never accumulate rounding error across repeated guest moves.
                rotation = QuaternionData(q[0], q[1], q[2], q[3]);
            }
            if (auto result = PositionInRoom(house, map, decor, packet.Position.Pos, rotation); result != HOUSING_RESULT_SUCCESS)
                return result;
            // The room can be omitted or name the previous frame on a cross-room drop.
            auto room = [&](ObjectGuid guid) { return guid.IsEmpty() || guid == previous || guid == decor.RoomGuid; };
            if (!room(packet.RoomGuid) || (!room(packet.AttachParentGuid) && packet.AttachParentGuid != house.GetHouseGuid()))
                return HOUSING_RESULT_INVALID_INTERACTION;
            if (!fixedPose && packet.Scale >= 0.01f)
                decor.Scale = std::min(packet.Scale, 5.0f);
            return HOUSING_RESULT_SUCCESS;
        }

        HousingResult PreparePlace(Player& player, Housing& house, uint32 entry, std::array<uint32, 3> const& dyes,
            WorldPackets::Housing::HousingDecorPlace const* packet, uint64 itemId, Change& out)
        {
            auto* map = Interior(player, house);
            if (!map)
                return HOUSING_RESULT_NOT_ON_OWNED_PLOT;
            auto const* model = sHousingMgr.GetHouseDecorData(entry);
            if (!model || IsStarterDoorDecor(entry) || !RpsWorldDecor::Render::Supports(entry))
                return HOUSING_RESULT_INVALID_DECOR_ITEM;
            if (uint64(house.GetInteriorDecorWeightUsed()) + sHousingMgr.GetDecorWeightCost(entry) > house.GetMaxInteriorDecorBudget())
                return HOUSING_RESULT_MAX_PLACED_DECOR_REACHED;

            Housing::PlacedDecor decor;
            decor.DecorEntryId = entry;
            decor.SourceType = DECOR_SOURCE_STANDARD;
            decor.SourceValue = Source;
            decor.DyeSlots = dyes;
            if (std::isfinite(model->InitialScale) && model->InitialScale >= 0.01f)
                decor.Scale = std::min(model->InitialScale, 5.0f);
            auto result = packet ? PacketPose(house, *map, decor, *packet)
                : PositionInRoom(house, *map, decor, player.GetPosition(),
                    QuaternionData::fromEulerAnglesZYX(player.GetOrientation(), 0.0f, 0.0f));
            if (result != HOUSING_RESULT_SUCCESS)
                return result;
            uint32 const clientEntry = RpsWorldDecor::Plot::HomeDecor(entry);
            if (!AssignPlacementGuid(player, house, decor, clientEntry, itemId, packet))
                return HOUSING_RESULT_INVALID_DECOR_ITEM;
            decor.PlacementTime = GameTime::GetGameTime();
            out = Snapshot(house, *map, decor, Operation::Place);
            return HOUSING_RESULT_SUCCESS;
        }

        bool Matches(Housing const& house, Change const& change)
        {
            auto const& decor = change.Decor;
            if (!IsWorldThread() || !change.DecorId || change.PropertyId != house.GetPropertyId()
                || change.HouseGuid != house.GetHouseGuid() || change.OwnerGuid != house.GetOwnerGuid()
                || change.MapId != house.GetPropertyMapId() || !change.Admission.Valid() || !change.Admission.Previewer.IsEmpty()
                || DbId(house, decor.Guid) != change.DecorId || !house.GetRoom(decor.RoomGuid) || !Independent(house, decor))
                return false;
            auto const* old = house.GetPlacedDecor(decor.Guid);
            if (change.Op == Operation::Place)
                return !old;
            return old && old->DecorEntryId == decor.DecorEntryId && Independent(house, *old)
                && (old->DyeSlots == decor.DyeSlots || (change.Op == Operation::Dye && old->DyeSlots == change.PreviousDyes));
        }

        bool SameInstance(HouseInteriorMap const& map, Change const& change)
        {
            return map.GetId() == change.MapId && map.GetInstanceId() == change.InstanceId
                && map.GetPropertyId() == change.PropertyId && map.GetOwnerGuid() == change.OwnerGuid
                && map.GetPropertyKey() == change.Admission;
        }

        void PublishObjects(HouseInteriorMap& map, Change const& change, bool ownerPresent)
        {
            auto const& decor = change.Decor;
            if (change.Op == Operation::Dye && map.GetDecorGuidMap().contains(decor.Guid))
            {
                map.UpdateDecorDyes(decor.Guid, decor.DyeSlots);
                return;
            }
            // The room identity is baked into the decor fragment at CREATE.
            if (change.Op == Operation::Remove || change.ChangedRoom)
                map.DespawnDecorItem(decor.Guid);
            if (change.Op == Operation::Remove)
                return;
            if (map.GetDecorGuidMap().contains(decor.Guid))
                map.UpdateDecorPosition(decor.Guid, Position(decor.PosX, decor.PosY, decor.PosZ),
                    QuaternionData(decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW), decor.Scale);
            else if (ownerPresent)
                map.SpawnSingleInteriorDecor(decor, change.HouseGuid);
            else
                // The normal single-object spawner requires an active owner.
                map.SpawnInteriorDecorFromList({ decor }, change.HouseGuid);
        }
    }

    uint64 DbId(Housing const& house, ObjectGuid guid)
    {
        return Property(house) ? Access::Id(house, guid) : 0;
    }

    HousingResult Place(Player& player, Housing& house, uint64 itemId, uint32 entry, std::array<uint32, 3> const& dyes, Change& out)
    {
        return PreparePlace(player, house, entry, dyes, nullptr, itemId, out);
    }

    HousingResult PlaceNative(Player& player, Housing& house, uint32 entry, std::array<uint32, 3> const& dyes,
        WorldPackets::Housing::HousingDecorPlace const& packet, Change& out)
    {
        if (!HousingCatalogEnabled())
            return HOUSING_RESULT_INVALID_INTERACTION;
        return PreparePlace(player, house, entry, dyes, &packet, 0, out);
    }

    HousingResult Move(Player& player, Housing& house, WorldPackets::Housing::HousingDecorMove const& packet, Change& out)
    {
        auto* map = Interior(player, house);
        if (!map)
            return HOUSING_RESULT_NOT_ON_OWNED_PLOT;
        auto const* previous = house.GetPlacedDecor(packet.DecorGuid);
        if (!previous)
            return HOUSING_RESULT_DECOR_NOT_FOUND;
        if (!Independent(house, *previous))
            return HOUSING_RESULT_INVALID_INTERACTION;
        Housing::PlacedDecor decor = *previous;
        if (auto result = PacketPose(house, *map, decor, packet); result != HOUSING_RESULT_SUCCESS)
            return result;
        out = Snapshot(house, *map, decor, Operation::Move, previous->RoomGuid != decor.RoomGuid);
        return HOUSING_RESULT_SUCCESS;
    }

    HousingResult PrepareDye(Player& player, Housing& house, ObjectGuid guid, Change& out)
    {
        auto* map = Interior(player, house);
        auto const* old = house.GetPlacedDecor(guid);
        if (!map || !old || !map->GetDecorGuidMap().contains(guid) || !Independent(house, *old))
            return HOUSING_RESULT_INVALID_INTERACTION;
        out = Snapshot(house, *map, *old, Operation::Dye);
        out.PreviousDyes = old->DyeSlots;
        return HOUSING_RESULT_SUCCESS;
    }

    static HousingResult PrepareGuestMove(Player& guest, Housing const& house, ObjectGuid guid,
        WorldPackets::Housing::HousingDecorMove const* packet, Change& out)
    {
        Scope location;
        std::string error;
        if (GuestAccess::Resolve(guest, location, error) != &house || !Property(house)
            || house.GetOwner() || !house.GetPropertySnapshotAccount())
            return HOUSING_RESULT_NOT_ON_OWNED_PLOT;
        auto* map = dynamic_cast<HouseInteriorMap*>(guest.FindMap());
        auto const* previous = house.GetPlacedDecor(guid);
        auto const* item = World::Inventory().AtHouse(location.Scene, DbId(house, guid));
        if (!map || !previous || !item || !item->Placed)
            return HOUSING_RESULT_DECOR_NOT_FOUND;
        auto const& placement = *item->Placed;
        if (placement.Location != location || placement.Placer != house.GetOwnerGuid().GetCounter()
            || item->Account != house.GetPropertySnapshotAccount() || item->Decor != previous->DecorEntryId
            || item->Colors != previous->DyeSlots || World::Inventory().Pending(item->Key) || !Independent(house, *previous))
            return HOUSING_RESULT_INVALID_INTERACTION;

        // A guest's read-only snapshot dates from entry. A previous move may
        // already have changed the room, rotation or scale on the shared map.
        auto const it = map->GetDecorGuidMap().find(guid);
        if (it == map->GetDecorGuidMap().end())
            return HOUSING_RESULT_DECOR_NOT_FOUND;
        WorldObject const* live = it->second.IsGameObject()
            ? static_cast<WorldObject*>(map->GetGameObject(it->second)) : map->GetMeshObject(it->second);
        if (!live || !live->IsInWorld() || !live->HasHousingDecorData() || *live->m_housingDecorData->DecorGUID != guid)
            return HOUSING_RESULT_DECOR_NOT_FOUND;
        auto const& data = live->m_housingDecorData->PersistedData;
        ObjectGuid const room = *live->m_housingDecorData->AttachParentGUID;
        if (!data.has_value() || *data->HouseGUID != house.GetHouseGuid() || *data->SourceValue != Source || !house.GetRoom(room))
            return HOUSING_RESULT_INVALID_INTERACTION;

        Housing::PlacedDecor decor = *previous;
        decor.RoomGuid = room;
        decor.Scale = placement.Scale;
        auto const& q = placement.Rotation;
        auto result = packet ? PacketPose(house, *map, decor, *packet, &placement)
            : PositionInRoom(house, *map, decor, guest.GetPosition(), QuaternionData(q[0], q[1], q[2], q[3]));
        if (result != HOUSING_RESULT_SUCCESS)
            return result;
        out = Snapshot(house, *map, decor, Operation::Move, room != decor.RoomGuid);
        return HOUSING_RESULT_SUCCESS;
    }

    HousingResult GuestMove(Player& guest, Housing const& house, ObjectGuid guid, Change& out)
    {
        return PrepareGuestMove(guest, house, guid, nullptr, out);
    }

    HousingResult GuestMoveNative(Player& guest, Housing const& house, WorldPackets::Housing::HousingDecorMove const& packet, Change& out)
    {
        if (!GuestEditorEnabled())
            return HOUSING_RESULT_INVALID_INTERACTION;
        return PrepareGuestMove(guest, house, packet.DecorGuid, &packet, out);
    }

    HousingResult Remove(Player& player, Housing& house, ObjectGuid guid, Change& out)
    {
        auto* map = Interior(player, house);
        if (!map)
            return HOUSING_RESULT_NOT_ON_OWNED_PLOT;
        auto const* decor = house.GetPlacedDecor(guid);
        if (!decor)
            return HOUSING_RESULT_DECOR_NOT_FOUND;
        if (!Independent(house, *decor))
            return HOUSING_RESULT_INVALID_INTERACTION;
        out = Snapshot(house, *map, *decor, Operation::Remove);
        return HOUSING_RESULT_SUCCESS;
    }

    bool Append(Housing const& house, CharacterDatabaseTransaction const& tx, Change const& change)
    {
        if (!tx || !Matches(house, change) || (house.GetPropertySnapshotAccount()
            && (!GuestMoveEnabled() || change.Op != Operation::Move || house.GetOwner())))
            return false;
        if (change.Op == Operation::Dye && (change.PreviousDyes == change.Decor.DyeSlots
            || house.GetPlacedDecor(change.Decor.Guid)->DyeSlots != change.PreviousDyes))
            return false;
        Access::Write(house, tx, change);
        return true;
    }

    void Mirror(Housing& snapshot, Change const& change)
    {
        if (!snapshot.GetOwner() && snapshot.GetPropertySnapshotAccount() && Matches(snapshot, change))
            Access::Apply(snapshot, change);
    }

    void PublishAbsent(Change const& change)
    {
        if (!HomesEnabled() || !IsWorldThread() || !change.PropertyId || !change.InstanceId
            || !change.Admission.Valid() || !change.Admission.Previewer.IsEmpty())
            return;
        RpsProperty::Guest::SyncDecor(change);
        // Never create a replacement map. An empty instance rebuilds from the
        // committed layout on entry, while guests keep using their live one.
        auto* map = dynamic_cast<HouseInteriorMap*>(sMapMgr->FindMap(change.MapId, change.InstanceId));
        if (map && SameInstance(*map, change) && RpsProperty::HasInteriorOccupant(map->GetPlayers()))
            PublishObjects(*map, change, false);
    }

    bool HideRemoval(Player& player, Housing const& house, Change const& change)
    {
        if (change.Op != Operation::Remove || !Matches(house, change))
            return false;
        auto* map = Interior(player, house);
        if (!map || !SameInstance(*map, change))
            return false;
        // Despawn sends the mesh destroy now. It can itself reconcile the
        // client shelf, even for a chat command without a REMOVE response.
        map->DespawnDecorItem(change.Decor.Guid);
        return true;
    }

    static void RetireStorage(Player& player, Battlenet::Account& account, Housing const& house, Housing::PlacedDecor const& decor)
    {
        if (HousingCatalogEnabled() && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true))
        {
            auto const* old = account.m_housingStorageData->Decor.Get(decor.Guid);
            if (!old)
            {
                // Seed a missing key only to serialize Deleted, never a CREATE.
                account.SetHousingDecorStorageEntry(decor.Guid, house.GetHouseGuid(), decor.SourceType, decor.SourceValue);
            }
            else if (*old->HouseGUID == house.GetHouseGuid() && *old->SourceValue == decor.SourceValue
                && account.IsInWorld() && player.HaveAtClient(&account)
                && (house.GetEditorMode() == HOUSING_EDITOR_MODE_BASIC_DECOR || house.GetEditorMode() == HOUSING_EDITOR_MODE_EXPERT_DECOR))
            {
                // A placement loaded with the house also lives in the client's
                // placed index. Clear its house and preserve the actual variant
                // before retiring the key. It occupies the same slot and cannot
                // be resolved as an offer at the committed storage revision.
                account.SetHousingDecorStorageEntry(decor.Guid, ObjectGuid::Empty, DECOR_SOURCE_DEFERRED, decor.SourceValue);
                account.SetHousingDecorDyeSlots(decor.Guid, decor.DyeSlots);
                account.SendUpdateToPlayer(&player);
            }
        }
        account.RemoveHousingDecorStorageEntry(decor.Guid);
    }

    bool Publish(Player& player, Housing& house, Change const& change)
    {
        if (!Matches(house, change) || house.GetOwner() != &player || house.GetOwnerGuid() != player.GetGUID())
            return false;

        auto const& decor = change.Decor;
        Access::Apply(house, change);
        // A completed write still belongs to the loaded property after exit.
        // Never send its catalog entries into the player's next house or plot.
        auto* map = Interior(player, house);
        if (!map || !SameInstance(*map, change))
        {
            PublishAbsent(change);
            return true;
        }
        RpsProperty::Guest::SyncDecor(change);
        PublishObjects(*map, change, true);
        house.SyncUpdateFields();
        auto& account = player.GetSession()->GetBattlenetAccount();
        if (change.Op == Operation::Remove)
            RetireStorage(player, account, house, decor);
        else
        {
            account.SetHousingDecorStorageEntry(decor.Guid, house.GetHouseGuid(), decor.SourceType, decor.SourceValue);
            account.SetHousingDecorDyeSlots(decor.Guid, decor.DyeSlots);
        }
        if (HousingCatalogEnabled() && (change.Op == Operation::Place || change.Op == Operation::Remove))
            Catalog::SendPlacementUpdate(player, house, change.Op == Operation::Remove);
        else
            account.SendUpdateToPlayer(&player);
        return true;
    }
}
