#include "RoleplayCollectionGuestOffers.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionGuestAccess.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeScene.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayProperty.h"
#include "StringFormat.h"
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <utility>

namespace RpsCollection::GuestOffers
{
    namespace
    {
        struct View
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            Scope Location;
            uint32 Instance;
            uint64 Source;
            ObjectGuid House;
            std::unordered_map<ObjectGuid, Offer> Offers;

            bool Matches(Player& guest) const
            {
                auto const* visit = guest.GetPropertyVisit();
                return Login.lock().get() == &guest && guest.GetInstanceId() == Instance
                    && visit && visit->Guest && !visit->Preview && visit->Source == Source
                    && visit->PropertyId == Location.Scene && visit->UnitId == Location.UnitId
                    && visit->Generation == Location.Generation;
            }
        };

        QueryCallbackProcessor Reads;
        std::unordered_map<ObjectGuid, std::shared_ptr<View>> Views;

        Housing const* Access(Player& guest, Scope& location)
        {
            if (!GuestEditorEnabled() || !RpsWorldDecor::Store::Writable())
                return nullptr;
            std::string error;
            return GuestAccess::Resolve(guest, location, error);
        }

        bool Active(Offer const& offer, uint64 now)
        {
            return offer.Revision && (!offer.Permission.Until || offer.Permission.Until > now);
        }

        // A return removes the grant. Placing the same copy again must not
        // resurrect the former object, even if its model and colors match.
        uint64 CurrentRevision(Housing const& house, ObjectGuid guid, Offer const& offer)
        {
            auto const* decor = house.GetPlacedDecor(guid);
            if (!decor || decor->SourceValue != HomeScene::Source || decor->Locked
                || !decor->ParentDecorGuid.IsEmpty() || !decor->PetGuid.IsEmpty() || decor->PetFlag)
                return 0;
            Grant const& grant = offer.Permission;
            uint64 const object = HomeScene::DbId(house, guid);
            auto const& inventory = World::Inventory();
            auto const* item = inventory.AtHouse(grant.Location.Scene, object);
            bool const current = item && item->Key == grant.ItemKey && !inventory.Pending(item->Key)
                && item->Status == State::Placed && item->Kind == Form::Decor && item->Placed
                && (item->Source == Origin::Personal || item->Source == Origin::Legacy)
                && item->Placed->Location == grant.Location && item->Placed->Object == object
                && item->Placed->Placer == house.GetOwnerGuid().GetCounter()
                && item->Account == house.GetPropertySnapshotAccount()
                && item->Decor == decor->DecorEntryId && item->Colors == decor->DyeSlots
                && Home::Managed(grant.Location.Scene, object);
            return current ? item->Revision : 0;
        }

        bool Load(Player& guest, View& view, QueryResult const& rows)
        {
            Scope location;
            auto const* house = Access(guest, location);
            if (!rows || !house || location != view.Location || house->GetHouseGuid() != view.House)
                return false;

            uint64 const now = GameTime::GetGameTime();
            std::unordered_map<uint64, Offer> objects;
            do
            {
                auto const* row = rows->Fetch();
                uint64 const key = row[0].GetUInt64(), object = row[3].GetUInt64();
                Offer const offer{ { key, guest.GetGUID().GetCounter(), location, row[1].GetUInt64() }, row[2].GetUInt64() };
                if (key && object && Active(offer, now) && !objects.emplace(object, offer).second)
                    return false;
            } while (rows->NextRow());

            for (auto const& [guid, decor] : house->GetPlacedDecorMap())
            {
                if (decor.SourceValue != HomeScene::Source)
                    continue;
                auto it = objects.find(HomeScene::DbId(*house, guid));
                if (it != objects.end() && CurrentRevision(*house, guid, it->second))
                    view.Offers.emplace(guid, it->second);
            }
            return !view.Offers.empty();
        }
    }

    bool Request(Player& guest, std::function<void(bool)> done)
    {
        if (!IsWorldThread() || ObjectAccessor::FindConnectedPlayer(guest.GetGUID()) != &guest)
            return false;
        Scope location;
        auto const* house = Access(guest, location);
        auto const* visit = guest.GetPropertyVisit();
        if (!house || !visit || !visit->Source)
            return false;

        ObjectGuid const guid = guest.GetGUID();
        auto view = std::make_shared<View>(View{ guest.GetWeakPtr(), location, guest.GetInstanceId(),
            visit->Source, house->GetHouseGuid(), {} });
        Views.insert_or_assign(guid, view);
        auto sql = Trinity::StringFormat(
            "SELECT g.itemId,g.expiresAt,g.revision,p.objectId FROM rps_collection_grant g "
            "JOIN rps_collection_placement p ON p.itemId=g.itemId AND p.scopeType=g.scopeType AND p.scopeId=g.scopeId "
            "AND p.unitId=g.unitId AND p.generation=g.generation "
            "WHERE g.characterGuid={} AND g.scopeType=1 AND g.scopeId={} AND g.unitId={} AND g.generation={} "
            "AND g.actions=1 AND g.revision>0 AND (g.expiresAt=0 OR g.expiresAt>UNIX_TIMESTAMP()) "
            "AND p.objectType=1 AND p.mapId={} AND p.phaseId=0 AND p.layerMask=1 AND p.placerGuid={}",
            guid.GetCounter(), location.Scene, location.UnitId, location.Generation, location.Map, house->GetOwnerGuid().GetCounter());
        // Only the current registration owns the view. A late read cannot
        // populate a replacement, even on a second visit by the same login.
        Reads.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback(
            [guid, weak = std::weak_ptr<View>(view), done = std::move(done)](QueryResult result)
            {
                auto current = weak.lock();
                Player* player = ObjectAccessor::FindConnectedPlayer(guid);
                if (!current || !player || !current->Matches(*player))
                    return;
                bool const ready = Load(*player, *current, result);
                if (!ready)
                    Views.erase(guid);
                if (done)
                    done(ready);
            }));
        return true;
    }

    bool Ready(Player& guest)
    {
        if (!IsWorldThread())
            return false;
        auto it = Views.find(guest.GetGUID());
        if (it == Views.end() || !it->second->Matches(guest))
            return false;
        View const& view = *it->second;
        uint64 const now = GameTime::GetGameTime();
        // Preserve the editor during its own write. Only Resolve authorizes a
        // specific action, and it always requires a fresh, unblocked visit.
        if (Home::Pending(view.Location.Scene))
            return std::ranges::any_of(view.Offers, [now](auto const& pair) { return Active(pair.second, now); });
        Scope location;
        auto const* house = Access(guest, location);
        return house && location == view.Location && house->GetHouseGuid() == view.House
            && std::ranges::any_of(view.Offers, [&](auto const& pair)
                { return Active(pair.second, now) && CurrentRevision(*house, pair.first, pair.second); });
    }

    GuidUnorderedSet Movable(Player& guest)
    {
        GuidUnorderedSet allowed;
        if (!IsWorldThread())
            return allowed;
        auto it = Views.find(guest.GetGUID());
        if (it == Views.end() || !it->second->Matches(guest))
            return allowed;
        View const& view = *it->second;
        Scope location;
        auto const* house = Access(guest, location);
        if (!house || location != view.Location || house->GetHouseGuid() != view.House)
            return allowed;
        uint64 const now = GameTime::GetGameTime();
        for (auto const& [guid, offer] : view.Offers)
            if (Active(offer, now) && CurrentRevision(*house, guid, offer))
                allowed.insert(guid);
        return allowed;
    }

    std::optional<Offer> Resolve(Player& guest, ObjectGuid guid)
    {
        if (!IsWorldThread())
            return std::nullopt;
        auto it = Views.find(guest.GetGUID());
        if (it == Views.end() || !it->second->Matches(guest))
            return std::nullopt;
        View const& view = *it->second;
        auto offer = view.Offers.find(guid);
        if (offer == view.Offers.end() || !Active(offer->second, GameTime::GetGameTime()))
            return std::nullopt;
        Scope location;
        auto const* house = Access(guest, location);
        if (!house || location != view.Location || house->GetHouseGuid() != view.House)
            return std::nullopt;
        Offer resolved = offer->second;
        resolved.ItemRevision = CurrentRevision(*house, guid, resolved);
        if (!resolved.ItemRevision)
            return std::nullopt;
        return resolved;
    }

    void Drop(ObjectGuid player)
    {
        if (IsWorldThread())
            Views.erase(player);
    }

    void Update()
    {
        if (!IsWorldThread())
            return;
        Reads.ProcessReadyCallbacks();
        std::erase_if(Views, [](auto const& pair)
        {
            auto* player = ObjectAccessor::FindConnectedPlayer(pair.first);
            return !player || !pair.second->Matches(*player);
        });
    }
}
