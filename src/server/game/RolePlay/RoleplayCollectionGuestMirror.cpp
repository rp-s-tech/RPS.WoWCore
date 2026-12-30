#include "RoleplayCollectionGuestMirror.h"
#include "ChatPackets.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "HousingPackets.h"
#include "Player.h"
#include "StringFormat.h"

namespace RpsCollection::GuestMirror
{
    uint8 Flags(bool allowed)
    {
        // Client 71423 distinguishes interior and exterior visitors. The
        // interior editor needs bits 3 and 6, never the owner's bit 7.
        // Keep these wire bits local until verified on 70575. They confer
        // no server permissions, in particular no blueprint access.
        constexpr uint8 InteriorVisitor = 0x08;
        constexpr uint8 HouseEditingPermitted = 0x40;
        return allowed ? (InteriorVisitor | HouseEditingPermitted) : HOUSING_PERMISSIONS_VISITOR;
    }

    void Permissions(Player& player, ObjectGuid house, bool allowed)
    {
        WorldPackets::Housing::HousingGetPlayerPermissionsResponse response;
        response.HouseGuid = house;
        response.PermissionFlags = Flags(allowed);
        player.SendDirectMessage(response.Write());
    }

    void Send(Player& player, std::string const& body)
    {
        WorldPackets::Chat::Chat packet;
        packet.Initialize(CHAT_MSG_WHISPER, LANG_ADDON, &player, &player, body, 0, "", DEFAULT_LOCALE, "NN_HGEDIT");
        player.SendDirectMessage(packet.Write());
    }

    void Reply(Player& player, uint32 requestId, Housing const* house, bool selectionList)
    {
        if (!requestId)
            return;

        std::string body = house
            ? Trinity::StringFormat("1|{}|1|{}|{}", requestId, house->GetPropertyMapId(), house->GetHouseGuid().ToString())
            : Trinity::StringFormat("1|{}|0|0|0", requestId);
        if (house && selectionList)
            body += "|1"; // Deny selection until the matching list is complete.
        Send(player, body);
    }
}
