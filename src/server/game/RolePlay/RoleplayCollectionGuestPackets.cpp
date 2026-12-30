#include "RoleplayCollectionGuestPackets.h"
#include "RoleplayHousingResult.h"
#include "Chat.h"
#include "HousingDefines.h"
#include "HousingPackets.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionGuestOffers.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionMode.h"
#include "WorldSession.h"
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GuestPackets
{
    namespace
    {
        using LockResponse = WorldPackets::Housing::HousingDecorLockResponse;
        using MoveResponse = WorldPackets::Housing::HousingDecorMoveResponse;

        struct PendingMove
        {
            bool Unlock = false;
        };

        // A selection belongs to one visitor. It does not block the owner or
        // another visitor. Their edit invalidates the revision seen at LOCK.
        struct Selection
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            uint32 Instance;
            ObjectGuid Guid;
            GuestOffers::Offer Offer;
            std::shared_ptr<PendingMove> Pending;

            bool Matches(Player& player) const
            {
                return Login.lock().get() == &player && Instance == player.GetInstanceId()
                    && Offer.Permission.Location.Scene == player.GetActivePropertyId();
            }

            bool SameGrant(GuestOffers::Offer const& current) const
            {
                Grant const& before = Offer.Permission;
                Grant const& after = current.Permission;
                return Offer.Revision == current.Revision && before.ItemKey == after.ItemKey
                    && before.Character == after.Character && before.Location == after.Location
                    && before.Until == after.Until && before.Actions == after.Actions;
            }
        };

        std::unordered_map<ObjectGuid, Selection> Selections;

        bool Editing(Player& player)
        {
            WorldSession* session = player.GetSession();
            return IsWorldThread() && GuestEditorEnabled() && player.IsPropertyGuest() && !player.IsPropertyPreview()
                && session && session->GetPlayer() == &player && !session->PlayerLogout() && GuestEditor::Active(player);
        }

        std::optional<GuestOffers::Offer> Permission(Player& player, ObjectGuid guid)
        {
            auto offer = GuestOffers::Resolve(player, guid);
            if (!offer || !offer->Revision || !offer->ItemRevision)
                return {};
            Grant const& grant = offer->Permission;
            if (!grant.ItemKey || grant.Character != player.GetGUID().GetCounter() || grant.Actions != 1
                || grant.Location.Type != Area::House || grant.Location.Scene != player.GetActivePropertyId())
                return {};
            return offer;
        }

        template<class Response>
        bool Reply(Player& player, ObjectGuid guid, HousingResult result, bool locked = false)
        {
            WorldSession* session = player.GetSession();
            if (!session || session->GetPlayer() != &player || session->PlayerLogout())
                return true;
            Response response;
            response.PlayerGuid = player.GetGUID();
            response.DecorGuid = guid;
            response.Result = RpsHousing::WireResult(result);
            if constexpr (requires { response.Locked; })
                response.Locked = locked && result == HOUSING_RESULT_SUCCESS;
            session->SendPacket(response.Write());
            return true;
        }

        void Complete(ObjectGuid actor, std::shared_ptr<PendingMove> const& request, bool committed)
        {
            auto it = Selections.find(actor);
            if (it == Selections.end() || it->second.Pending != request)
                return;

            Selection& selected = it->second;
            Player* current = ObjectAccessor::FindConnectedPlayer(actor);
            auto offer = current && selected.Matches(*current) && Editing(*current)
                ? Permission(*current, selected.Guid) : std::nullopt;
            if (!offer || !selected.SameGrant(*offer))
            {
                Selections.erase(it);
                return;
            }

            // Expert can send several MOVE packets under one LOCK. Advance
            // only over our own verified write. A rollback leaves the pose intact.
            ObjectGuid const guid = selected.Guid;
            if (request->Unlock || offer->ItemRevision != selected.Offer.ItemRevision + uint64(committed))
                Selections.erase(it);
            else
            {
                selected.Offer = *offer;
                selected.Pending.reset();
            }
            Reply<MoveResponse>(*current, guid, committed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
            if (request->Unlock)
                Reply<LockResponse>(*current, guid, HOUSING_RESULT_SUCCESS);
        }
    }

    void Clear(ObjectGuid player)
    {
        if (IsWorldThread())
            Selections.erase(player);
    }

    bool Handle(Player& player, WorldPackets::Housing::HousingDecorMove const& packet)
    {
        if (!GuestEditorEnabled() || !player.IsPropertyGuest())
            return false;
        ObjectGuid const actor = player.GetGUID(), guid = packet.DecorGuid;
        if (!Editing(player))
            return Reply<MoveResponse>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        auto it = Selections.find(actor);
        if (!player.GetSession()->CheckHousingDecorThrottle() || (it != Selections.end() && it->second.Pending))
            return Reply<MoveResponse>(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
        if (it == Selections.end() || it->second.Guid != guid)
            return Reply<MoveResponse>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);

        Selection& selected = it->second;
        auto offer = Permission(player, guid);
        bool const authorized = offer && selected.Matches(player) && selected.SameGrant(*offer);
        if (!authorized || offer->ItemRevision != selected.Offer.ItemRevision)
        {
            Selections.erase(it);
            if (authorized)
                ChatHandler(player.GetSession()).SendSysMessage("Выбор устарел. Снимите выделение и выберите предмет заново.");
            return Reply<MoveResponse>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        }

        // The request instance is the correlation token. Reopening the editor
        // can produce the same player, decor GUID and grant revision.
        auto request = std::make_shared<PendingMove>();
        selected.Pending = request;
        std::string error;
        if (Home::GuestMoveNative(player, offer->Permission.ItemKey, offer->Permission, offer->Revision, packet,
            [actor, request](bool committed) { Complete(actor, request, committed); }, error))
            return true;

        selected.Pending.reset();
        if (!error.empty())
            ChatHandler(player.GetSession()).SendSysMessage(error);
        return Reply<MoveResponse>(player, guid, HOUSING_RESULT_TRANSACTION_FAILURE);
    }

    bool Handle(Player& player, WorldPackets::Housing::HousingDecorLock const& packet)
    {
        if (!GuestEditorEnabled() || !player.IsPropertyGuest())
            return false;
        ObjectGuid const guid = packet.DecorGuid;
        if (!Editing(player))
            return Reply<LockResponse>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        auto const actor = player.GetGUID();
        auto it = Selections.find(actor);
        if (it != Selections.end() && it->second.Pending)
        {
            // The house is reserved until the write finishes. An early UNLOCK
            // queues a reply only for this exact MOVE. Complete rechecks access.
            if (!packet.Locked && it->second.Guid == guid && it->second.Matches(player))
            {
                it->second.Pending->Unlock = true;
                return true;
            }
            return Reply<LockResponse>(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
        }
        if (!packet.Locked && it != Selections.end() && it->second.Guid == guid)
            Selections.erase(it);
        auto offer = Permission(player, guid);
        if (!offer)
            return Reply<LockResponse>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        if (packet.Locked)
            Selections.insert_or_assign(actor, Selection{ player.GetWeakPtr(), player.GetInstanceId(), guid, *offer, {} });
        return Reply<LockResponse>(player, guid, HOUSING_RESULT_SUCCESS, packet.Locked);
    }
}
