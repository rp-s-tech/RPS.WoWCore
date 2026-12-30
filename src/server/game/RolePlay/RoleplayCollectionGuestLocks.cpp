#include "RoleplayCollectionGuestLocks.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "Player.h"
#include "RoleplayCollectionGuestMirror.h"
#include "RoleplayCollectionGuestOffers.h"
#include "RoleplayCollectionMode.h"
#include "WorldSession.h"
#include <algorithm>
#include <string>
#include <utility>

namespace RpsCollection::GuestLocks
{
    namespace
    {
        constexpr std::size_t MaxBody = 240;
        constexpr std::size_t MaxItems = MAX_HOUSING_DECOR_PER_ROOM * MAX_HOUSING_ROOMS_PER_HOUSE;
        uint64 Generation = 0; // WORLD only. Never reuse a previous visit's sequence.

        bool ValidDecor(ObjectGuid const& guid)
        {
            // ObjectGuid's generic GetEntry/GetSubType accessors use the world object layout.
            uint64 const high = guid.GetRawValue(1);
            return guid.GetHigh() == HighGuid::Housing && ((high >> 53) & 0x1F) == 1
                && uint32(high) && guid.GetRawValue(0);
        }

        void Publish(Player& guest, ObjectGuid house, uint32 request, GuidUnorderedSet const& allowed)
        {
            // The header revokes the previous list immediately. A partial batch
            // never grants a selection. Every row carries its first 1-based index.
            std::string const key = std::to_string(request) + "|" + std::to_string(++Generation) + "|";
            GuestMirror::Send(guest, "2|" + key + std::to_string(allowed.size()) + "|" + house.ToString());

            std::string body;
            std::size_t index = 1;
            for (ObjectGuid const& guid : allowed)
            {
                // Keep the entire Housing-1 GUID, including the unpadded hexadecimal low word.
                std::string const token = guid.ToString();
                if (body.size() + 1 + token.size() > MaxBody)
                {
                    GuestMirror::Send(guest, body);
                    body.clear();
                }
                if (body.empty())
                    body = "3|" + key + std::to_string(index);
                body += '|';
                body += token;
                ++index;
            }
            if (!body.empty())
                GuestMirror::Send(guest, body);
        }
    }

    void Refresh(View& view, Player& guest, ObjectGuid house, bool revoke)
    {
        if (!IsWorldThread() || !GuestEditorLocksEnabled() || !view.RequestId || !guest.IsInWorld()
            || guest.IsBeingTeleported() || !guest.IsPropertyGuest() || guest.IsPropertyPreview()
            || !guest.GetSession() || guest.GetSession()->GetPlayer() != &guest || guest.GetSession()->PlayerLogout())
            return;

        auto const* scene = guest.GetGuestPropertyScene(guest.GetActivePropertyId());
        if (!scene || house.IsEmpty() || scene->GetHouseGuid() != house)
            return;

        view.NextCheck = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        GuidUnorderedSet allowed = revoke ? GuidUnorderedSet{} : GuestOffers::Movable(guest);
        if (allowed.size() > MaxItems || !std::ranges::all_of(allowed, ValidDecor))
            allowed.clear();
        if (view.Sent && view.Allowed == allowed)
            return;

        Publish(guest, house, view.RequestId, allowed);
        view.Allowed = std::move(allowed);
        view.Sent = true;
    }
}
