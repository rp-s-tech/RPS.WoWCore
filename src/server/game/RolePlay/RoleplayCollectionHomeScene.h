#ifndef RPS_COLLECTION_HOME_SCENE_H
#define RPS_COLLECTION_HOME_SCENE_H

#include "Housing.h"
#include "RoleplayPropertyGuestPolicy.h"

namespace WorldPackets::Housing
{
    class HousingDecorMove;
    class HousingDecorPlace;
}

namespace RpsCollection::HomeScene
{
    inline constexpr char Source[] = "RPS_COLLECTION";
    enum class Operation : uint8 { Place, Move, Remove, Dye };

    // Value snapshot only. The caller serializes changes per property and
    // resolves the owner and the house again after the transaction completes.
    struct Change
    {
        uint64 PropertyId = 0;
        uint64 DecorId = 0;
        Housing::PlacedDecor Decor;
        Operation Op = Operation::Place;
        uint32 MapId = 0;
        uint32 InstanceId = 0;
        ObjectGuid OwnerGuid;
        ObjectGuid HouseGuid;
        RpsProperty::InstanceKey<ObjectGuid> Admission;
        bool ChangedRoom = false;
        std::array<uint32, 3> PreviousDyes{};
    };

    uint64 DbId(Housing const& house, ObjectGuid guid);
    HousingResult Place(Player& player, Housing& house, uint64 itemId, uint32 entry, std::array<uint32, 3> const& dyes, Change& out);
    // The catalog resolves the exact offer and item before preparing its pose.
    HousingResult PlaceNative(Player& player, Housing& house, uint32 entry, std::array<uint32, 3> const& dyes,
        WorldPackets::Housing::HousingDecorPlace const& packet, Change& out);
    HousingResult Move(Player& player, Housing& house, WorldPackets::Housing::HousingDecorMove const& packet, Change& out);
    HousingResult PrepareDye(Player& player, Housing& house, ObjectGuid guid, Change& out);
    // The coordinator checks the grant. Guests can change XYZ only.
    HousingResult GuestMove(Player& guest, Housing const& house, ObjectGuid guid, Change& out);
    HousingResult GuestMoveNative(Player& guest, Housing const& house, WorldPackets::Housing::HousingDecorMove const& packet, Change& out);
    HousingResult Remove(Player& player, Housing& house, ObjectGuid guid, Change& out);

    // Append after the collection has locked and checked the previous scene row.
    // Discard the whole transaction on failure. Publish only after verification.
    bool Append(Housing const& house, CharacterDatabaseTransaction const& tx, Change const& change);
    // Hide the committed placement from its original instance before the
    // stock echo. Keep the scene and copy reserved until publication.
    bool HideRemoval(Player& player, Housing const& house, Change const& change);
    bool Publish(Player& player, Housing& house, Change const& change);
    void Mirror(Housing& snapshot, Change const& change);
    // A guest can keep the original map alive after its owner logs out.
    void PublishAbsent(Change const& change);
}

#endif
