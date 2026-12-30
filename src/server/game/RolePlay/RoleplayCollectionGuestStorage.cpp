#include "RoleplayCollectionGuestStorage.h"
#include "Housing.h"
#include "HousingPackets.h"
#include "Player.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionMode.h"
#include "WorldSession.h"

namespace RpsCollection::GuestStorage
{
    bool Handle(Player& player, ObjectGuid requested)
    {
        if (!GuestEditorEnabled() || !player.IsPropertyGuest())
            return false;

        WorldSession* session = player.GetSession();
        if (!session || session->GetPlayer() != &player || session->PlayerLogout())
            return true;

        // Native housing accepts the current house or an empty request. WPP
        // also identifies this field as the requesting Battle.net account.
        ObjectGuid const account = session->GetBattlenetAccountGUID();
        uint64 const property = player.GetActivePropertyId();
        Housing const* scene = IsWorldThread() && property && player.HasValidPropertyVisit()
            && player.IsInWorld() && !player.IsBeingTeleported() && !player.IsPropertyPreview()
            ? player.GetGuestPropertyScene(property) : nullptr;
        bool const allowed = scene && scene->GetPropertyId() == property && scene->GetPropertyMapId() == player.GetMapId()
            && !scene->GetHouseGuid().IsEmpty() && !account.IsEmpty()
            && (requested.IsEmpty() || requested == scene->GetHouseGuid() || requested == account)
            && GuestEditor::Allowed(player);

        // MOVE targets an existing scene object. NewDataPulled is false so
        // the client need not wait for a storage fragment from either account.
        WorldPackets::Housing::HousingDecorRequestStorageResponse response;
        response.BNetAccountGuid = account;
        response.ResultCode = allowed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_HOUSE_NOT_FOUND;
        response.Flags = 0;
        session->SendPacket(response.Write());
        return true;
    }
}
