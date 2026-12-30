#include "RoleplayWorldPlot.h"

#include "AreaTrigger.h"
#include "AreaTriggerTemplate.h"
#include "DB2Stores.h"
#include "HousingDefines.h"
#include "HousingMap.h"
#include "HousingMgr.h"
#include "HousingRoomEntity.h"
#include "Log.h"
#include "MeshObject.h"
#include "Player.h"
#include "RoleplayRoomHotfix.h"
#include "RoleplayWorldDecorRender.h"
#include "SpellAuras.h"
#include "SpellDefines.h"
#include "SpellPackets.h"
#include "UpdateData.h"
#include "WorldPacket.h"
#include <array>
#include <bitset>
#include <map>
#include <memory>
#include <mutex>

namespace RpsWorldDecor::Plot
{
    namespace
    {
        // InvisibleStalker_VerticalHandR has neither render vertices nor
        // physics triangles. The generic invisible stalker has a solid box.
        constexpr int32 InvisibleModel = 1347127;
        constexpr uint32 PlotComponent = 196;
        constexpr uint32 PlotTrigger = 37358;
        bool Ready = false;

        struct Projection
        {
            uint32 MapId;
            ObjectGuid Room;
            ObjectGuid Mesh;
            ObjectGuid Trigger;
            std::array<uint16, 3> Slots{};
            bool Entered = false;
        };

        // Never keep a Player or Map pointer across a worldport. Only this
        // player's client receives these entities, outside grid visibility.
        std::mutex Lock;
        std::map<ObjectGuid, Projection> Projections;

        std::bitset<MAX_AURAS> OccupiedSlots(Player const& player)
        {
            std::bitset<MAX_AURAS> occupied;
            for (AuraApplication const* aura : player.GetVisibleAuras())
                if (aura->GetSlot() < MAX_AURAS)
                    occupied.set(aura->GetSlot());
            return occupied;
        }

        bool Send(Player& player, UpdateData& update)
        {
            WorldPacket packet;
            if (!update.BuildPacket(&packet))
                return false;
            player.SendDirectMessage(&packet);
            return true;
        }

        void SetPlotBounds(AreaTrigger& trigger)
        {
            AreaTriggerShapeInfo shape;
            auto& box = shape.Data.emplace<AreaTriggerShapeInfo::Box>();
            box.Extents = box.ExtentsTarget = TaggedPosition<Position::XYZ>(HalfSize, HalfSize, HalfSize);
            trigger.SetShape(shape);
            trigger.SetAreaTriggerFlag(AreaTriggerFieldFlags::HasPlayers);
            // Deliberately skip InitHousingPlotVisuals: it flattens the ground
            // and hides grass. This is a private hit volume, not a terrain edit.
            trigger.SetSpellVisual({});
            auto fields = trigger.m_values.ModifyValue(&AreaTrigger::m_areaTriggerData);
            auto radius = fields.ModifyValue(&UF::AreaTriggerData::BoundsRadius2D);
            auto visual = fields.ModifyValue(&UF::AreaTriggerData::SpellForVisuals);
            auto decal = fields.ModifyValue(&UF::AreaTriggerData::DecalPropertiesID);
            UF::SetUpdateFieldValue(radius, shape.GetMaxSearchRadius());
            UF::SetUpdateFieldValue(visual, int32(0));
            UF::SetUpdateFieldValue(decal, uint32(0));
        }
    }

    bool Initialize()
    {
        if (Ready)
            return true;
        auto const* base = sHouseRoomStore.LookupEntry(sHousingMgr.GetBaseRoomEntryId());
        auto const* floor = sRoomComponentStore.LookupEntry(PlotComponent);
        if (!base || !floor || floor->RoomWmoDataID != base->RoomWmoDataID
            || sHouseRoomStore.HasRecord(RoomId) || sRoomWmoDataStore.HasRecord(RoomId)
            || sRoomGridLineStore.HasRecord(RoomId) || sRoomComponentStore.HasRecord(RoomId))
        {
            TC_LOG_ERROR("housing", "RPS world plot disabled: missing base plot data or DB2 id {} in use", RoomId);
            return false;
        }

        constexpr float size = HalfSize * 2;
        RoomWmoDataEntry bounds{ RoomId, -HalfSize, -HalfSize, -HalfSize, HalfSize, HalfSize, HalfSize, size };
        RoomGridLineEntry grid{ {}, RoomId, size, size, RoomId };
        RoomComponentEntry component = *floor;
        component.ID = RoomId;
        component.RoomWmoDataID = RoomId;
        component.ModelFileDataID = 0; // the private component supplies its own invisible model
        HouseRoomEntry room = *base;
        room.ID = RoomId;
        room.RoomWmoDataID = RoomId;
        room.Flags = HOUSING_ROOM_FLAG_BASE_ROOM;
        using RpsProperty::RoomHotfix::PublishRoomRecord;
        PublishRoomRecord(sRoomWmoDataStore, bounds);
        PublishRoomRecord(sRoomGridLineStore, grid);
        PublishRoomRecord(sRoomComponentStore, component);
        PublishRoomRecord(sHouseRoomStore, room);
        Ready = true;
        TC_LOG_INFO("housing", "RPS world plot: published private room {} with half-size {}", RoomId, HalfSize);
        return true;
    }

    bool Spawn(Player& player, Position const& origin)
    {
        if (!Ready || !player.IsInWorld() || player.IsBeingTeleported() || !player.GetMap()->IsWorldMap()
            || player.GetInstanceId() || !player.IsPositionValid())
            return false;

        auto const owner = player.GetGUID();
        Map* map = player.GetMap();
        ObjectGuid const roomGuid = Render::RoomGuid(owner.GetCounter());
        auto const rotation = QuaternionData::fromOrientation(0.0f);

        // Serialize a snapshot without AddToMap. A real trigger this large
        // would search units across dozens of grids every update per editor.
        HousingRoomEntity room;
        if (!room.Create(roomGuid, map, origin, false))
            return false;
        room.SetHouseGUID(Render::HouseGuid(owner.GetCounter()));
        room.SetHouseRoomID(RoomId);
        room.SetFlags(HOUSING_ROOM_FLAG_BASE_ROOM);
        room.SetFloorIndex(0);
        room.SetMirroredPosition(origin, rotation, 1.0f, ObjectGuid::Empty, 3);

        std::unique_ptr<MeshObject> mesh(MeshObject::CreateMeshObject(map, Position(), rotation, 1.0f,
            InvisibleModel, false, roomGuid, 3, &origin));
        std::unique_ptr<AreaTrigger> trigger(AreaTrigger::CreateStaticAreaTrigger(
            { .Id = PlotTrigger, .IsCustom = false }, map, origin, -1, false));
        if (!mesh || !trigger)
            return false;

        mesh->InitHousingRoomComponentData(roomGuid, 0, RoomId, HOUSING_ROOM_COMPONENT_FLOOR,
            0, 0, 0, 0, 0, -HalfSize, -HalfSize, -HalfSize, HalfSize, HalfSize, HalfSize);
        room.AddMeshObject(mesh->GetGUID());
        SetPlotBounds(*trigger);

        UpdateData update(player.GetMapId());
        room.BuildCreateUpdateBlockForPlayer(&update, &player);
        mesh->BuildCreateUpdateBlockForPlayer(&update, &player);
        trigger->BuildCreateUpdateBlockForPlayer(&update, &player);
        Projection projection{ player.GetMapId(), roomGuid, mesh->GetGUID(), trigger->GetGUID() };
        {
            std::lock_guard guard(Lock);
            if (!Projections.emplace(owner, projection).second)
                return false;
        }
        if (!Send(player, update))
        {
            std::lock_guard guard(Lock);
            Projections.erase(owner);
            return false;
        }
        TC_LOG_DEBUG("housing", "RPS world plot: {} on map {} at {} for {}", roomGuid.ToString(),
            player.GetMapId(), origin.ToString(), owner.ToString());
        return true;
    }

    void Enter(Player& player)
    {
        if (!player.IsInWorld() || player.IsBeingTeleported())
            return;
        // Reserve only empty client slots at the far end of the aura list.
        // The normal neighborhood sequence replaces a fixed slot on entry.
        auto const occupied = OccupiedSlots(player);
        std::array<uint16, 3> slots{};
        std::size_t count = 0;
        for (uint16 slot = MAX_AURAS; slot > 0 && count < slots.size(); --slot)
            if (!occupied.test(slot - 1))
                slots[count++] = slot - 1;
        if (count != slots.size())
            return;
        {
            std::lock_guard guard(Lock);
            auto itr = Projections.find(player.GetGUID());
            if (itr == Projections.end() || itr->second.Entered || itr->second.MapId != player.GetMapId())
                return;
            itr->second.Slots = slots;
            itr->second.Entered = true;
        }
        HousingMap::SendPlotEnterSpellPackets(&player, nullptr, slots, false);
    }

    bool HasProjection(Player const& player)
    {
        std::lock_guard guard(Lock);
        return Projections.contains(player.GetGUID());
    }

    void Forget(uint64 owner)
    {
        std::lock_guard guard(Lock);
        Projections.erase(ObjectGuid::Create<HighGuid::Player>(owner));
    }

    void Despawn(Player& player)
    {
        Projection projection;
        {
            std::lock_guard guard(Lock);
            auto itr = Projections.find(player.GetGUID());
            if (itr == Projections.end())
                return;
            projection = itr->second;
            Projections.erase(itr);
        }
        if (!player.GetSession())
            return;
        if (projection.Entered)
        {
            auto const occupied = OccupiedSlots(player);
            WorldPackets::Spells::AuraUpdate remove;
            remove.UpdateAll = false;
            remove.UnitGUID = player.GetGUID();
            for (uint16 slot : projection.Slots)
                if (!occupied.test(slot)) // a real aura may have replaced our client-only one
                    remove.Auras.emplace_back().Slot = slot;
            if (!remove.Auras.empty())
                player.SendDirectMessage(remove.Write());
        }
        if (player.IsInWorld() && projection.MapId == player.GetMapId())
        {
            UpdateData update(projection.MapId);
            update.AddDestroyObject(projection.Trigger);
            update.AddDestroyObject(projection.Mesh);
            update.AddDestroyObject(projection.Room);
            Send(player, update);
        }
    }
}
