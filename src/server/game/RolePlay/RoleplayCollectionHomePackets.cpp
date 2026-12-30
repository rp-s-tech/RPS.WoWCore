#include "RoleplayCollectionHomePackets.h"
#include "RoleplayHousingResult.h"
#include "Account.h"
#include "Chat.h"
#include "HousingPackets.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionHomeGuard.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayDecorDyePayment.h"
#include "RoleplayProperty.h"
#include "RoleplayWorldDecorStore.h"
#include "WorldSession.h"
#include <algorithm>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace RpsCollection::HomePackets
{
    namespace
    {
        namespace Packets = WorldPackets::Housing;

        template<class Response>
        bool Reply(Player& player, ObjectGuid guid, HousingResult result)
        {
            if constexpr (std::is_same_v<Response, Packets::HousingDecorPlaceResponse>)
                TC_LOG_DEBUG("housing", "RPS home PLACE reply: player={} property={} entry={} id={} result={}",
                    player.GetGUID().GetCounter(), player.GetActivePropertyId(), uint32(guid.GetRawValue(1)), guid.GetRawValue(0), uint32(result));
            Response response;
            if constexpr (requires { response.PlayerGuid; })
                response.PlayerGuid = player.GetGUID();
            if constexpr (requires { response.DecorGuid; })
                response.DecorGuid = guid;
            response.Result = RpsHousing::WireResult(result);
            player.GetSession()->SendPacket(response.Write());
            return true;
        }

        bool LockReply(Player& player, ObjectGuid guid, HousingResult result, bool locked)
        {
            Packets::HousingDecorLockResponse response;
            response.PlayerGuid = player.GetGUID();
            response.DecorGuid = guid;
            response.Locked = locked && result == HOUSING_RESULT_SUCCESS;
            response.Result = RpsHousing::WireResult(result);
            player.GetSession()->SendPacket(response.Write());
            return true;
        }

        bool Editing(Player const& player, Housing const& house, bool painting = false)
        {
            return HomesEnabled() && IsWorldThread() && house.GetPropertyId() && player.GetActivePropertyId() == house.GetPropertyId()
                && house.GetOwner() == &player && house.GetOwnerGuid() == player.GetGUID() && player.GetHousing() == &house
                && player.IsInWorld() && !player.IsBeingTeleported() && player.HasValidPropertyVisit()
                && !player.IsPropertyGuest() && !player.IsPropertyPreview() && player.GetSession()
                && !player.GetSession()->PlayerLogout() && player.GetSession()->GetPlayer() == &player
                && (house.GetEditorMode() == HOUSING_EDITOR_MODE_BASIC_DECOR
                    || house.GetEditorMode() == HOUSING_EDITOR_MODE_EXPERT_DECOR
                    || house.GetEditorMode() == (painting ? HOUSING_EDITOR_MODE_CUSTOMIZE : HOUSING_EDITOR_MODE_CLEANUP));
        }

        bool ManagedParent(Housing const& house, ObjectGuid parent)
        {
            // Room and house GUIDs can share the low word with a placement.
            return house.GetPropertyId() && !parent.IsEmpty() && house.GetPlacedDecor(parent) && HomeGuard::Managed(house, parent);
        }

        bool CatalogEditor(Player const& player, Housing const& house)
        {
            return HousingCatalogEnabled() && Editing(player, house) && house.GetEditorMode() != HOUSING_EDITOR_MODE_CLEANUP;
        }

        bool Bound(Housing const& house, ObjectGuid guid)
        {
            auto const* decor = house.GetPlacedDecor(guid);
            return decor && decor->SourceValue == HomeScene::Source
                && Home::Managed(house.GetPropertyId(), HomeScene::DbId(house, guid));
        }

        // A regular house can have a native catalog band overlapping the
        // reserved range. Its own exact placed item stays editable.
        bool Reserved(Housing const& house, ObjectGuid guid)
        {
            if (!Catalog::IsOffer(guid))
                return false;
            if (house.GetPropertyId())
                return true;
            auto const* placed = house.GetPlacedDecor(guid);
            return !placed || placed->SourceValue == HomeScene::Source;
        }

        // A placed copy keeps its offer GUID. Only the exact committed scene
        // binding can turn that identifier into a MOVE, REMOVE or LOCK target.
        bool UnplacedOffer(Housing const& house, ObjectGuid guid)
        {
            return Reserved(house, guid) && (!house.GetPropertyId() || !HomesEnabled() || !Bound(house, guid));
        }

        // MOVE contains an absolute pose, not a delta. A guest can move the mesh
        // while the owner's gizmo still describes the pose selected at LOCK.
        struct Selection
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            uint32 Instance;
            ObjectGuid Guid;
            Scope Location;
            uint64 Key;
            uint64 Revision;
        };
        std::unordered_map<ObjectGuid, Selection> Selections;

        Item const* SelectedItem(Player& player, Housing const& house, ObjectGuid guid)
        {
            auto const* visit = player.GetPropertyVisit();
            auto const& inventory = World::Inventory();
            auto const* item = inventory.AtHouse(house.GetPropertyId(), HomeScene::DbId(house, guid));
            if (!visit || !item || !item->Placed || inventory.Pending(item->Key))
                return nullptr;
            Scope const& location = item->Placed->Location;
            return location.UnitId == visit->UnitId && location.Generation == visit->Generation ? item : nullptr;
        }

        bool Select(Player& player, Housing const& house, ObjectGuid guid)
        {
            auto const* item = SelectedItem(player, house, guid);
            if (!item)
                return false;
            Selections.insert_or_assign(player.GetGUID(), Selection{ player.GetWeakPtr(), player.GetInstanceId(),
                guid, item->Placed->Location, item->Key, item->Revision });
            return true;
        }

        // Only our own verified MOVE can advance a continuing Expert selection.
        bool CheckSelection(Player& player, Housing const& house, ObjectGuid guid, bool advance)
        {
            auto it = Selections.find(player.GetGUID());
            if (it == Selections.end() || it->second.Guid != guid)
                return false;
            auto& selected = it->second;
            auto const* item = SelectedItem(player, house, guid);
            if (!item || selected.Login.lock().get() != &player || selected.Instance != player.GetInstanceId()
                || item->Placed->Location != selected.Location || item->Key != selected.Key
                || item->Revision != selected.Revision + uint64(advance))
            {
                Selections.erase(it);
                return false;
            }
            selected.Revision = item->Revision;
            return true;
        }

        void Deselect(ObjectGuid actor, ObjectGuid guid)
        {
            if (auto it = Selections.find(actor); it != Selections.end() && it->second.Guid == guid)
                Selections.erase(it);
        }

        // The client may send UNLOCK immediately after MOVE. Keep the two
        // acknowledgements ordered without persisting a selection in Housing.
        struct Request
        {
            ObjectGuid Guid;
            bool Moving;
            bool Unlock = false;
        };
        std::unordered_map<ObjectGuid, std::shared_ptr<Request>> Requests;

        template<class Response, class Submit>
        bool Write(Player& player, Housing const& house, ObjectGuid guid, Submit submit)
        {
            constexpr bool placing = std::is_same_v<Response, Packets::HousingDecorPlaceResponse>;
            constexpr bool moving = std::is_same_v<Response, Packets::HousingDecorMoveResponse>;
            constexpr bool painting = std::is_same_v<Response, Packets::HousingDecorSystemSetDyeSlotsResponse>;
            auto const* visit = player.GetPropertyVisit();
            if (!visit || !Editing(player, house, painting) || (!placing && !Bound(house, guid)))
                return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
            if (HomeGuard::Pending(house))
                return Reply<Response>(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
            if constexpr (moving)
                if (!CheckSelection(player, house, guid, false))
                {
                    ChatHandler(player.GetSession()).SendSysMessage("Выбор устарел. Снимите выделение и выберите предмет заново.");
                    return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
                }

            auto const actor = player.GetGUID();
            auto request = std::make_shared<Request>(Request{ guid, moving });
            Requests.insert_or_assign(actor, request);
            std::string error;
            auto done = [actor, request, ref = player.GetWeakPtr(), property = house.GetPropertyId(), instance = player.GetInstanceId(),
                unit = visit->UnitId, generation = visit->Generation](bool committed)
            {
                auto it = Requests.find(actor);
                if (it == Requests.end() || it->second != request)
                    return;
                Requests.erase(it);
                // RemoveFromWorld invalidates the reference even for a return
                // to the very same property on the same connection.
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (!current || ref.lock().get() != current || current->GetActivePropertyId() != property
                    || current->GetInstanceId() != instance)
                    return;
                Housing* active = current->GetHousing();
                auto const* admission = current->GetPropertyVisit();
                if (!active || !Editing(*current, *active, painting) || !admission || admission->UnitId != unit
                    || admission->Generation != generation)
                    return;
                if constexpr (placing)
                {
                    // PLACE is acknowledged after ledger commit, before mesh creation.
                    // The client may keep editing this exact copy without another LOCK.
                    if (committed)
                        Select(*current, *active, request->Guid);
                }
                else if constexpr (moving)
                    CheckSelection(*current, *active, request->Guid, committed);
                else if (committed)
                    Deselect(actor, request->Guid);
                Reply<Response>(*current, request->Guid, committed ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
                if constexpr (std::is_same_v<Response, Packets::HousingDecorRemoveResponse>)
                    if (committed)
                        Home::RemovalReplied(*current, request->Guid);
                if (request->Unlock)
                    LockReply(*current, request->Guid, HOUSING_RESULT_SUCCESS, false);
            };
            if (submit(std::move(done), error))
                return true;
            Requests.erase(actor);
            if (!error.empty())
                ChatHandler(player.GetSession()).SendSysMessage(error);
            return Reply<Response>(player, guid, HOUSING_RESULT_TRANSACTION_FAILURE);
        }

        bool Issued(Player& player, Housing const& house, ObjectGuid guid)
        {
            if (house.GetPendingPlacementEntryId(guid))
                return true;
            // Undo can replay a returned instance GUID. Only unplaced catalog
            // copies are valid here. Housing also checks the property's GUID band.
            auto const* stock = player.GetSession()->GetBattlenetAccount().m_housingStorageData->Decor.Get(guid);
            return stock && (*stock->HouseGUID).IsEmpty() && *stock->SourceValue != HomeScene::Source;
        }

        bool Absent(Player& player, Housing const& house, ObjectGuid guid)
        {
            return !house.GetPlacedDecor(guid) && !HomeGuard::Managed(house, guid)
                && !house.GetPendingPlacementEntryId(guid)
                && !player.GetSession()->GetBattlenetAccount().m_housingStorageData->Decor.Get(guid);
        }

        void DeleteKey(Battlenet::Account& delta, ObjectGuid guid)
        {
            delta.SetHousingDecorStorageEntry(guid, {}, DECOR_SOURCE_DEFERRED);
            delta.RemoveHousingDecorStorageEntry(guid);
        }

        bool RejectMissing(Player& player, Housing const& house, ObjectGuid guid, HousingResult reason)
        {
            Reply<Packets::HousingDecorPlaceResponse>(player, guid, reason);
            if (!CatalogEditor(player, house) || !Absent(player, house, guid))
                return true;
            auto* client = player.GetSession();
            if (!player.HaveAtClient(&client->GetBattlenetAccount()) || !Home::ConsumeRetired(player, guid))
                return true;
            // Repeat only the confirmed deletion after the rejected PLACE.
            // Never replace a stale offer with a different copy by entry.
            Battlenet::Account delta(client, client->GetBattlenetAccountGUID(), {});
            DeleteKey(delta, guid);
            delta.SendUpdateToPlayer(&player);
            TC_LOG_DEBUG("housing", "RPS home stock: retired retry property={} entry={} id={}",
                house.GetPropertyId(), uint32(guid.GetRawValue(1)), guid.GetRawValue(0));
            return true;
        }
    }

    void RefreshCatalog(Player& player, Housing const& house)
    {
        if (HomesEnabled() && IsWorldThread())
            std::erase_if(Selections, [](auto const& entry) { return entry.second.Login.expired(); });
        if (!CatalogEditor(player, house))
            return;
        Catalog::Refresh(player);
        // Editor entry reissues account CREATE on the same GUID. Missing keys
        // do not evict an old placement restored by the client on /reload.
        // Keep tombstones on a separate VALUES object, never in the CREATE.
        auto* client = player.GetSession();
        if (!player.HaveAtClient(&client->GetBattlenetAccount()) || HomeGuard::Pending(house))
            return;
        auto retired = Home::RetiredFor(player);
        std::erase_if(retired, [&](ObjectGuid guid) { return !Absent(player, house, guid); });
        if (retired.empty())
            return;
        Battlenet::Account delta(client, client->GetBattlenetAccountGUID(), {});
        for (auto guid : retired)
            DeleteKey(delta, guid);
        delta.SendUpdateToPlayer(&player);
        TC_LOG_DEBUG("housing", "RPS home stock: editor cleanup property={} retired={}", house.GetPropertyId(), retired.size());
    }

    void EndEditor(Player& player)
    {
        if (!HomesEnabled() || !IsWorldThread())
            return;
        Requests.erase(player.GetGUID());
        Selections.erase(player.GetGUID());
        if (HousingCatalogEnabled())
            Catalog::Close(player);
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorPlace const& packet)
    {
        using Response = Packets::HousingDecorPlaceResponse;
        auto const guid = packet.DecorGuid;
        if (Reserved(house, packet.AttachParentGuid) || Catalog::IsOffer(packet.RoomGuid)
            || Catalog::IsOffer(packet.AnchorMeshObjectGuid) || ManagedParent(house, packet.AttachParentGuid))
            return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        if (HomeGuard::Pending(house))
            return Reply<Response>(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
        // Recognize a stale offer even outside its source property. Never let
        // a rejected collection request fall through to native EntryId lookup.
        if (Catalog::IsOffer(guid))
        {
            if (!house.GetPropertyId() && Issued(player, house, guid))
                return false;
            if (!CatalogEditor(player, house) || house.GetPlacedDecor(guid) || HomeGuard::Managed(house, guid))
                return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
            uint64 const item = Catalog::Resolve(player, house, guid);
            if (!item)
                return RejectMissing(player, house, guid, HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE);
            return Write<Response>(player, house, guid, [&](auto done, std::string& error)
            {
                return Home::PlaceNative(player, item, packet, std::move(done), error);
            });
        }
        if (house.GetPropertyId() && (HomeGuard::Managed(house, guid) || (HomesEnabled() && !Issued(player, house, guid))))
            return RejectMissing(player, house, guid, HOUSING_RESULT_INVALID_INTERACTION);
        return false;
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorMove const& packet)
    {
        using Response = Packets::HousingDecorMoveResponse;
        if (UnplacedOffer(house, packet.DecorGuid) || Reserved(house, packet.AttachParentGuid)
            || Catalog::IsOffer(packet.RoomGuid) || ManagedParent(house, packet.AttachParentGuid))
            return Reply<Response>(player, packet.DecorGuid, HOUSING_RESULT_INVALID_INTERACTION);
        if (!HomeGuard::Managed(house, packet.DecorGuid))
            return false;
        if (HomeGuard::Pending(house))
            return Reply<Response>(player, packet.DecorGuid, HOUSING_RESULT_TOO_MANY_REQUESTS);
        HomeScene::Change next;
        auto result = HomeScene::Move(player, house, packet, next);
        if (result != HOUSING_RESULT_SUCCESS)
            return Reply<Response>(player, packet.DecorGuid, result);
        return Write<Response>(player, house, packet.DecorGuid, [&](auto done, std::string& error)
        {
            return Home::Move(player, packet.DecorGuid, next, std::move(done), error);
        });
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorRemove const& packet)
    {
        if (UnplacedOffer(house, packet.DecorGuid))
            return Reply<Packets::HousingDecorRemoveResponse>(player, packet.DecorGuid, HOUSING_RESULT_INVALID_INTERACTION);
        if (!HomeGuard::Managed(house, packet.DecorGuid))
            return false;
        return Write<Packets::HousingDecorRemoveResponse>(player, house, packet.DecorGuid,
            [&](auto done, std::string& error)
            {
                return Home::Return(player, packet.DecorGuid, std::move(done), error);
            });
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorLock const& packet)
    {
        if (UnplacedOffer(house, packet.DecorGuid))
            return LockReply(player, packet.DecorGuid, HOUSING_RESULT_INVALID_INTERACTION, false);
        if (!HomeGuard::Managed(house, packet.DecorGuid))
            return false;
        auto const guid = packet.DecorGuid;
        if (!Editing(player, house) || !Bound(house, guid))
            return LockReply(player, guid, HOUSING_RESULT_INVALID_INTERACTION, false);
        if (!packet.Locked)
        {
            Deselect(player.GetGUID(), guid);
            auto it = Requests.find(player.GetGUID());
            if (it != Requests.end() && it->second->Moving && it->second->Guid == guid)
            {
                it->second->Unlock = true;
                return true;
            }
        }
        else if (HomeGuard::Pending(house))
            return LockReply(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS, false);
        else if (!Select(player, house, guid))
            return LockReply(player, guid, HOUSING_RESULT_INVALID_INTERACTION, false);
        return LockReply(player, guid, HOUSING_RESULT_SUCCESS, packet.Locked);
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorSetDyeSlots const& packet)
    {
        using Response = Packets::HousingDecorSystemSetDyeSlotsResponse;
        auto const guid = packet.DecorGuid;
        if (!Reserved(house, guid) && !HomeGuard::Managed(house, guid))
            return false;
        if (!Editing(player, house, true) || !Bound(house, guid) || ResolveWorldMode(player) != WorldMode::Personal)
            return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        if (!RpsWorldDecor::Store::DyesEnabled())
            return Reply<Response>(player, guid, HOUSING_RESULT_DB_ERROR);
        if (HomeGuard::Pending(house))
            return Reply<Response>(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);

        HomeScene::Change change;
        if (auto result = HomeScene::PrepareDye(player, house, guid, change); result != HOUSING_RESULT_SUCCESS)
            return Reply<Response>(player, guid, result);
        auto payment = std::make_shared<RpsWorldDecor::Dyes::Payment>();
        if (auto result = payment->Prepare(player, change.Decor.DecorEntryId, change.PreviousDyes, packet.DyeColorID);
            result != HOUSING_RESULT_SUCCESS)
            return Reply<Response>(player, guid, result);
        change.Decor.DyeSlots = payment->Colors();
        auto const* original = World::Inventory().AtHouse(change.PropertyId, change.DecorId);
        if (!original)
            return Reply<Response>(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        return Write<Response>(player, house, guid, [&](auto done, std::string& error)
        {
            auto const actor = player.GetGUID();
            auto submit = [payment, actor, change, done, key = original->Key, revision = original->Revision]
                (Player& owner, std::string& reason)
            {
                auto const* item = World::Inventory().AtHouse(change.PropertyId, change.DecorId);
                if (!item || item->Key != key || item->Revision != revision)
                    return false;
                return Home::Dye(owner, change,
                    [&](CharacterDatabaseTransaction const& tx, uint64 nonce) { payment->Charge(owner, tx, nonce); },
                    [payment, actor, id = change.DecorId, done](bool applied)
                    {
                        // Closing the editor suppresses the response, not the settlement.
                        payment->Finish(ObjectAccessor::FindConnectedPlayer(actor), id, applied);
                        done(applied);
                    }, reason);
            };
            auto const* visit = player.GetPropertyVisit();
            auto resume = [payment, submit, actor, guid, ref = player.GetWeakPtr(), property = house.GetPropertyId(),
                generation = visit->Generation, unit = visit->UnitId, request = Requests.at(actor), done](bool saved)
            {
                auto* current = ObjectAccessor::FindConnectedPlayer(actor);
                auto const* admission = current ? current->GetPropertyVisit() : nullptr;
                auto* active = current ? current->GetHousing() : nullptr;
                auto it = Requests.find(actor);
                if (it == Requests.end() || it->second != request)
                    return;
                std::string reason;
                if (!saved || !current || ref.lock().get() != current || !active || active->GetPropertyId() != property
                    || !admission || admission->Generation != generation || admission->UnitId != unit
                    || !Editing(*current, *active, true) || !Bound(*active, guid)
                    || ResolveWorldMode(*current) != WorldMode::Personal || !payment->Recheck(*current)
                    || !submit(*current, reason))
                    done(false);
            };
            return payment->FlushDirty(player, std::move(resume)) || submit(player, error);
        });
    }

    bool Handle(Player& player, Housing& house, Packets::HousingDecorDeleteFromStorage const& packet)
    {
        // The native handler removes GUIDs one by one. Reject a mixed batch
        // before any ordinary decor or descendants have been refunded.
        if (std::ranges::any_of(packet.DecorGuids, [&](ObjectGuid guid)
            { return Reserved(house, guid) || HomeGuard::BlocksStack(house, guid); }))
            return Reply<Packets::HousingDecorDeleteFromStorageResponse>(player, ObjectGuid::Empty, HOUSING_RESULT_INVALID_INTERACTION);
        return false;
    }

    bool BlockRoomRemoval(Housing const& house, ObjectGuid room, std::vector<ObjectGuid> const& column)
    {
        if (!house.GetPropertyId())
            return false;
        if (HomeGuard::Pending(house))
            return true;
        for (auto const& [guid, decor] : house.GetPlacedDecorMap())
            if ((decor.RoomGuid == room || std::ranges::find(column, decor.RoomGuid) != column.end())
                && HomeGuard::Managed(house, guid))
                return true;
        return false;
    }
}
