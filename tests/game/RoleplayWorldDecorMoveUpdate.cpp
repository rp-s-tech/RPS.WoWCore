#include "RoleplayWorldDecorMoveUpdate.h"
#include "UpdateData.h"
#include "WorldPacket.h"
#include "catch2/catch_test_macros.hpp"
#include <array>

TEST_CASE("A world decor move sends one delta per mesh without detaching followers", "[WorldDecor]")
{
    using RpsWorldDecor::Render::MoveUpdate;
    MeshObject mesh;
    ObjectGuid const anchor = ObjectGuid::Create<HighGuid::MeshObject>(0, 0, 45);
    mesh.InitHousingDecorData(ObjectGuid::Empty, ObjectGuid::Empty, 0);
    mesh.SetAttachParentGUID(anchor);
    mesh.UpdateLocalTransform(Position(3.f, 1.5f, -3.f), QuaternionData(0.f, 0.f, 0.6f, 0.8f), 0.78f);
    mesh.ClearUpdateMask(false);

    // VALUES fragment masks from grouped retail moves. Inspect serialized
    // bytes, not just the object fields used to construct the update.
    auto verify = [&](bool transform, bool reparent, bool resize, uint8 mask)
    {
        UpdateData data(0);
        MoveUpdate(mesh, transform, reparent, resize).BuildValuesUpdateBlockForPlayer(&data, nullptr);
        ByteBuffer& bytes = data.GetBuffer();
        REQUIRE(bytes.read<uint8>() == UPDATETYPE_VALUES);
        ObjectGuid guid;
        bytes >> guid;
        REQUIRE(guid == mesh.GetGUID());
        uint32 const size = bytes.read<uint32>();
        REQUIRE(size == bytes.size() - bytes.rpos());
        REQUIRE(bytes.read<uint8>() == 0);
        REQUIRE(bytes.read<uint8>() == 0);
        REQUIRE(bytes.read<uint8>() == (transform ? 0x19 : 0x09));
        REQUIRE(bytes.read<uint8>() == 0x02);
        REQUIRE(bytes.read<uint8>() == 0x80);
        if (transform)
        {
            REQUIRE(bytes.read<uint8>() == 0xC0);
            REQUIRE(bytes.read<uint8>() == mask);
            if (reparent)
            {
                bytes >> guid;
                REQUIRE(guid == anchor);
            }
            for (float value : { 3.f, 1.5f, -3.f, 0.f, 0.f, 0.6f, 0.8f })
                REQUIRE(bytes.read<float>() == value);
            if (resize)
                REQUIRE(bytes.read<float>() == 0.78f);
        }
        REQUIRE(bytes.rpos() == bytes.size());
        REQUIRE(mesh.GetAttachParentGUID() == anchor);
    };

    verify(false, false, false, 0); // unchanged follower
    verify(true, false, false, 0x34);
    verify(true, true, false, 0x3C);
    verify(true, false, true, 0x74);
    verify(true, true, true, 0x7C);
}

TEST_CASE("A full world decor correction restores the immediate support and local pose of every mesh", "[WorldDecor]")
{
    using RpsWorldDecor::Render::MoveUpdate;
    // Assign distinct identities without creating a live map or spawning a mesh.
    struct EntityFixture : BaseEntity { using BaseEntity::_Create; };
    ObjectGuid const room = ObjectGuid::Create<HighGuid::Housing>(2, 0, 5002, 2);
    MeshObject root, child, grandchild;
    auto init = [&](MeshObject& mesh, uint64 id, ObjectGuid parent, Position const& local, QuaternionData const& rotation, float scale)
    {
        (mesh.*&EntityFixture::_Create)(ObjectGuid::Create<HighGuid::MeshObject>(0, 0, id));
        mesh.InitHousingDecorData(ObjectGuid::Empty, ObjectGuid::Empty, 0, room);
        mesh.SetAttachParentGUID(parent);
        mesh.UpdateLocalTransform(local, rotation, scale);
        mesh.ClearUpdateMask(false);
    };
    init(root, 41, room, Position(0.f, 0.f, 0.f), QuaternionData(), 1.f);
    init(child, 42, root.GetGUID(), Position(-2.f, 1.25f, 4.f), QuaternionData(0.f, 0.f, 0.6f, 0.8f), 0.5f);
    init(grandchild, 43, child.GetGUID(), Position(0.f, 3.f, -1.5f), QuaternionData(0.8f, 0.6f, 0.f, 0.f), 1.25f);

    UpdateData data(0);
    for (MeshObject const* mesh : { &root, &child, &grandchild })
        MoveUpdate(*mesh, true, true, true).BuildValuesUpdateBlockForPlayer(&data, nullptr);

    WorldPacket packet;
    REQUIRE(data.BuildPacket(&packet));
    REQUIRE(packet.read<uint16>() == 0);
    REQUIRE(packet.read<uint32>() == 3);
    REQUIRE(packet.ReadBit());
    REQUIRE_FALSE(packet.ReadBit()); // no removed or out-of-range objects
    uint32 const payloadSize = packet.read<uint32>();
    REQUIRE(payloadSize == packet.size() - packet.rpos());

    auto verify = [&](MeshObject const& mesh, ObjectGuid parent)
    {
        REQUIRE(packet.read<uint8>() == UPDATETYPE_VALUES);
        ObjectGuid guid;
        packet >> guid;
        REQUIRE(guid == mesh.GetGUID());
        uint32 const size = packet.read<uint32>();
        auto const end = packet.rpos() + size;
        REQUIRE(packet.read<uint8>() == 0);
        REQUIRE(packet.read<uint8>() == 0);
        REQUIRE(packet.read<uint8>() == 0x19);
        REQUIRE(packet.read<uint8>() == 0x02);
        REQUIRE(packet.read<uint8>() == 0x80);
        REQUIRE(packet.read<uint8>() == 0xC0);
        REQUIRE(packet.read<uint8>() == 0x7C);
        packet >> guid;
        REQUIRE(guid == parent);
        Position const& p = mesh.GetLocalPosition();
        QuaternionData const& q = mesh.GetLocalRotation();
        for (float value : { p.GetPositionX(), p.GetPositionY(), p.GetPositionZ(), q.x, q.y, q.z, q.w, mesh.GetLocalScale() })
            REQUIRE(packet.read<float>() == value);
        REQUIRE(packet.rpos() == end);
    };
    // Even the default zero vector and identity rotation must be serialized.
    verify(root, room);
    verify(child, root.GetGUID());
    verify(grandchild, child.GetGUID());
    REQUIRE(packet.rpos() == packet.size());
}

TEST_CASE("A rejected move correction carries a queued dye change or reset without consuming it", "[WorldDecor]")
{
    using RpsWorldDecor::Render::MoveUpdate;
    MeshObject mesh;
    ObjectGuid const room = ObjectGuid::Create<HighGuid::Housing>(2, 0, 5002, 2);
    mesh.InitHousingDecorData(ObjectGuid::Empty, ObjectGuid::Empty, 0, room);
    mesh.SetAttachParentGUID(room);
    mesh.UpdateLocalTransform(Position(1.f, -2.f, 3.f), QuaternionData(), 0.75f);
    mesh.ClearUpdateMask(false);

    for (bool reset : { false, true })
    {
        CAPTURE(reset);
        std::array<uint32, 3> const colors{ 13, 0, 57 };
        mesh.SetHousingDecorDyeSlots(reset ? std::array<uint32, 3>{} : colors);
        UpdateData data(0);
        MoveUpdate(mesh, true, true, true).BuildValuesUpdateBlockForPlayer(&data, nullptr);
        ByteBuffer& bytes = data.GetBuffer();
        REQUIRE(bytes.read<uint8>() == UPDATETYPE_VALUES);
        ObjectGuid guid;
        bytes >> guid;
        REQUIRE(guid == mesh.GetGUID());
        uint32 const size = bytes.read<uint32>();
        REQUIRE(size == bytes.size() - bytes.rpos());
        REQUIRE(bytes.read<uint8>() == 0);
        REQUIRE(bytes.read<uint8>() == 0);
        REQUIRE(bytes.read<uint8>() == 0x19);
        REQUIRE(bytes.read<uint8>() == 0x22); // FHousingDecor_C includes PersistedData
        REQUIRE(bytes.read<uint8>() == 0x80);
        REQUIRE(bytes.read<uint8>() == 0x20); // only DyeSlots changed
        REQUIRE(bytes.read<uint8>() == (reset ? 0x00 : 0x80));
        if (!reset)
            for (uint32 color : colors)
                REQUIRE(bytes.read<int32>() == int32(color));
        REQUIRE(bytes.read<uint8>() == 0xC0);
        REQUIRE(bytes.read<uint8>() == 0x7C);
        bytes >> guid;
        REQUIRE(guid == room);
        for (float value : { 1.f, -2.f, 3.f, 0.f, 0.f, 0.f, 1.f, 0.75f })
            REQUIRE(bytes.read<float>() == value);
        REQUIRE(bytes.rpos() == bytes.size());
        // The normal map pass must still see the nested change, including removal.
        REQUIRE(mesh.m_housingDecorData->GetChangesMask()[4]);
        REQUIRE(mesh.m_housingDecorData->PersistedData->GetChangesMask()[2]);
        mesh.ClearUpdateMask(false);
    }
}
