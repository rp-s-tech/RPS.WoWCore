#include "RoleplayCollectionCatalog.h"
#include "Account.h"
#include "Chat.h"
#include "Config.h"
#include "Housing.h"
#include "HousingMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RoleplayCollectionHomeAccess.h"
#include "RoleplayCollectionHomeScene.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayNativeDecorStorage.h"
#include "RoleplayWorldPlotMap.h"
#include "WorldSession.h"
#include <algorithm>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace RpsCollection::Catalog
{
    bool IsStorageEntry(Battlenet::Account const& account, ObjectGuid guid)
    {
        if (!IsOffer(guid))
            return false;
        auto const* entry = account.m_housingStorageData->Decor.Get(guid);
        return entry && *entry->SourceValue == HomeScene::Source;
    }

    namespace
    {
        struct Offer
        {
            Id Key;
            Id Revision;
            Entry Decor;
        };

        struct View
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            uint32 Account;
            uint32 Instance;
            ObjectGuid House;
            Scope Location;
            uint64 Version;
            std::map<ObjectGuid, Offer> Offers;
            bool Partial = false;

            bool Matches(Player& player, Housing const& house, Scope const& location) const
            {
                return Login.lock().get() == &player && Account == player.GetSession()->GetBattlenetAccountId()
                    && Instance == player.GetInstanceId() && House == house.GetHouseGuid() && Location == location;
            }
        };

        std::unordered_map<ObjectGuid, View> Views;

        bool Access(Player& player, Housing const* house, Scope& location)
        {
            if (!HousingCatalogEnabled() || !RpsWorldDecor::Store::Writable() || !house
                || !house->GetPropertyId() || house->GetHouseGuid().IsEmpty() || player.GetHousing() != house
                || house->GetOwner() != &player || house->GetOwnerGuid() != player.GetGUID()
                || (house->GetEditorMode() != HOUSING_EDITOR_MODE_BASIC_DECOR
                    && house->GetEditorMode() != HOUSING_EDITOR_MODE_EXPERT_DECOR))
                return false;

            std::string error;
            return HomeAccess::Resolve(player, location, error) && location.Type == Area::House
                && location.Scene == house->GetPropertyId() && player.GetActivePropertyId() == location.Scene
                && player.GetHousingByPropertyId(location.Scene) == house && location.Map == house->GetPropertyMapId()
                && (location.Map == HOUSE_INTERIOR_MAP_ID || location.Map == Housing::CUSTOM_INTERIOR_MAP_ID);
        }

        bool Stored(Item const* item, uint32 account)
        {
            return item && item->Key && item->Revision && item->Account == account
                && (item->Source == Origin::Personal || item->Source == Origin::Legacy)
                && item->Status == State::Stored && item->Kind == Form::Decor && item->Decor && !item->Placed;
        }

        bool Current(Item const* item, View const& view, Offer const& offer)
        {
            return Stored(item, view.Account) && item->Key == offer.Key && item->Revision == offer.Revision
                && item->Decor == offer.Decor;
        }

        ObjectGuid NewKey(Battlenet::Account const& account, Housing const& house, uint32 clientEntry)
        {
            // A native record may occupy the next numeric offer id. Keep
            // its identity, and never recycle a key pending deletion.
            ObjectGuid guid = Allocate(clientEntry);
            while (!guid.IsEmpty() && (account.m_housingStorageData->Decor.Get(guid) || house.GetPlacedDecor(guid)))
                guid = Allocate(clientEntry);
            return guid;
        }

        bool FreeEntry(Battlenet::Account const& account, ObjectGuid guid)
        {
            auto const* entry = account.m_housingStorageData->Decor.Get(guid);
            return entry && (*entry->HouseGUID).IsEmpty() && *entry->SourceValue == HomeScene::Source;
        }

        bool Remove(Battlenet::Account& account, Housing const* house, ObjectGuid guid)
        {
            // A successful PLACE keeps the offer GUID. Either view of the
            // committed placement is sufficient to protect it during cleanup.
            if (!FreeEntry(account, guid) || (house && house->GetPlacedDecor(guid)))
                return false;
            account.RemoveHousingDecorStorageEntry(guid);
            return true;
        }

        bool Drop(Player& player, View const& view)
        {
            WorldSession* session = player.GetSession();
            if (!session || session->GetBattlenetAccountId() != view.Account)
                return false;

            Housing const* house = player.GetHousingByPropertyId(view.Location.Scene);
            bool changed = false;
            for (auto const& [guid, offer] : view.Offers)
                changed |= Remove(session->GetBattlenetAccount(), house, guid);
            return changed;
        }

        void Publish(Battlenet::Account& account, ObjectGuid guid, Item const& item)
        {
            account.SetHousingDecorStorageEntry(guid, ObjectGuid::Empty, DECOR_SOURCE_DEFERRED, HomeScene::Source);
            account.SetHousingDecorDyeSlots(guid, item.Colors);
        }

        uint32 Limit(Battlenet::Account const& account)
        {
            return std::min<uint32>(5000, *account.m_housingStorageData->DecorMaxOwnedCount);
        }

        // The client counts any unredeemed DB2 StartingQuantity even without
        // a storage GUID. Hiding one of those copies would recreate its credit.
        struct StarterCredits
        {
            std::unordered_map<uint32, uint32> Needed;
            uint32 Remaining = 0;

            bool Cover(ObjectGuid guid, uint8 source)
            {
                if (!Remaining || source != DECOR_SOURCE_DEFERRED)
                    return false;
                auto it = Needed.find(uint32(guid.GetRawValue(1)));
                if (it == Needed.end() || !it->second)
                    return false;
                --it->second;
                --Remaining;
                return true;
            }
        };

        StarterCredits const& StartingStock()
        {
            // HouseDecor is loaded at startup. The client grants both factions' sets.
            static StarterCredits const initial = []
            {
                StarterCredits result;
                for (auto const& [entry, count] : sHousingMgr.GetStarterDecorWithQuantities(0))
                {
                    result.Needed.emplace(entry, uint32(count));
                    result.Remaining += uint32(count);
                }
                return result;
            }();
            return initial;
        }

        // MAP-safe. Work only with this account and its physical house.
        // Never debit the catalog or remove an installed decoration to make
        // space. Free native stock takes precedence over transient offers.
        void BoundStorage(Battlenet::Account& account, Housing const& house)
        {
            std::size_t const limit = Limit(account);
            auto const& entries = account.m_housingStorageData->Decor;
            if (entries.size() + StartingStock().Remaining <= limit)
                return;
            StarterCredits credits = StartingStock();
            std::size_t live = 0;
            std::vector<std::pair<bool, ObjectGuid>> free;
            for (auto const& [guid, field] : entries)
            {
                if (field.state == UF::MapUpdateFieldState::Deleted)
                    continue;
                ++live;
                if ((*field.value.HouseGUID).IsEmpty() && !house.GetPlacedDecor(guid))
                    free.emplace_back(IsStorageEntry(account, guid), guid);
                else
                    credits.Cover(guid, *field.value.SourceType);
            }
            if (live + credits.Remaining <= limit)
                return;
            // Count installed DEFERRED copies first, then keep the lowest
            // free GUIDs of each starter model. The remainder is expendable.
            std::sort(free.begin(), free.end());
            std::vector<ObjectGuid> required, surplus;
            for (auto const& [offer, guid] : free)
                if (!offer && credits.Cover(guid, *entries.Get(guid)->SourceType))
                    required.push_back(guid);
                else
                    surplus.push_back(guid);
            while (live + credits.Remaining > limit && !surplus.empty())
            {
                account.RemoveHousingDecorStorageEntry(surplus.back());
                surplus.pop_back();
                --live;
            }
            // Even if a reduced wire limit cannot fit the starter set, never
            // evict a placement or resend a key that is already being deleted.
            while (live > limit && !required.empty())
            {
                account.RemoveHousingDecorStorageEntry(required.back());
                required.pop_back();
                --live;
            }
        }

        uint32 Capacity(Battlenet::Account& account, Housing const& house, View const& view, bool& changed)
        {
            uint32 slots = Limit(account);
            StarterCredits credits = StartingStock();
            std::vector<ObjectGuid> stale;
            for (auto const& [guid, field] : account.m_housingStorageData->Decor)
            {
                // RemoveMapUpdateFieldValue marks a deletion until the delta
                // is flushed. That slot can already be reused in this update.
                if (field.state == UF::MapUpdateFieldState::Deleted)
                    continue;
                if (!(*field.value.HouseGUID).IsEmpty() || !IsStorageEntry(account, guid) || house.GetPlacedDecor(guid))
                {
                    credits.Cover(guid, *field.value.SourceType);
                    if (slots)
                        --slots;
                }
                else if (!view.Offers.contains(guid))
                    stale.push_back(guid);
            }
            for (ObjectGuid guid : stale)
                account.RemoveHousingDecorStorageEntry(guid);
            changed |= !stale.empty();
            return slots > credits.Remaining ? slots - credits.Remaining : 0;
        }

        bool Sync(Player& player, Housing const* house, bool populate)
        {
            // A delayed refresh from the previous login must not retire the
            // replacement character's offers, even if the player GUID matches.
            if (ObjectAccessor::FindConnectedPlayer(player.GetGUID()) != &player)
                return false;
            Scope location;
            auto it = Views.find(player.GetGUID());
            bool const allowed = Access(player, house, location);
            bool changed = false;
            if (it != Views.end() && (!allowed || !it->second.Matches(player, *house, location)))
            {
                changed = Drop(player, it->second);
                Views.erase(it);
                it = Views.end();
            }
            if (!allowed)
                return changed;

            uint32 const accountId = player.GetSession()->GetBattlenetAccountId();
            if (it == Views.end())
                it = Views.emplace(player.GetGUID(), View{ player.GetWeakPtr(), accountId, player.GetInstanceId(),
                    house->GetHouseGuid(), location, 0, {} }).first;

            View& view = it->second;
            Battlenet::Account& account = player.GetSession()->GetBattlenetAccount();
            Ledger const& inventory = World::Inventory();
            uint32 const slots = Capacity(account, *house, view, changed);
            std::unordered_set<Id> retained;
            for (auto offer = view.Offers.begin(); offer != view.Offers.end();)
            {
                auto const& [guid, copy] = *offer;
                Item const* item = inventory.Find(copy.Key);
                bool const present = account.m_housingStorageData->Decor.Get(guid) != nullptr;
                if (retained.size() >= slots || !Current(item, view, copy)
                    || house->GetPlacedDecor(guid) || (present && !FreeEntry(account, guid)))
                {
                    changed |= Remove(account, house, guid);
                    offer = view.Offers.erase(offer);
                    continue;
                }

                // A reservation does not change the stored revision until
                // commit. Retain its identity, but Resolve blocks a second use.
                retained.insert(copy.Key);
                if (populate || !present)
                {
                    Publish(account, guid, *item);
                    changed = true;
                }
                ++offer;
            }

            bool partial = false;
            // Keep existing GUIDs first. Available is sorted by copy ID.
            for (Id key : inventory.Available(accountId))
            {
                if (retained.contains(key))
                    continue;
                Item const* item = inventory.Find(key);
                if (!Stored(item, view.Account))
                    continue;
                if (view.Offers.size() >= slots)
                {
                    partial = true;
                    break;
                }

                ObjectGuid guid = NewKey(account, *house, RpsWorldDecor::Plot::HomeDecor(item->Decor));
                if (guid.IsEmpty())
                {
                    changed |= Drop(player, view);
                    Views.erase(it);
                    return changed;
                }
                view.Offers.emplace(guid, Offer{ key, item->Revision, item->Decor });
                Publish(account, guid, *item);
                changed = true;
            }
            if (partial && !view.Partial)
                ChatHandler(player.GetSession()).SendSysMessage("В каталоге видны не все вещи. Найдите ID через .rps home stock "
                    "и поставьте нужную вещь командой .rps home place <itemId>.");
            view.Partial = partial;
            view.Version = World::Version(accountId);
            if ((changed || populate) && sLog->ShouldLog("housing", LOG_LEVEL_DEBUG))
            {
                std::unordered_set<Id> unique;
                std::size_t free = 0, plain = 0, unmatched = 0;
                for (auto const& [guid, field] : account.m_housingStorageData->Decor)
                {
                    if (field.state == UF::MapUpdateFieldState::Deleted || !(*field.value.HouseGUID).IsEmpty()
                        || *field.value.SourceValue != HomeScene::Source)
                        continue;
                    ++free;
                    auto const itOffer = view.Offers.find(guid);
                    Item const* item = itOffer != view.Offers.end() ? inventory.Find(itOffer->second.Key) : nullptr;
                    if (!item || !Current(item, view, itOffer->second))
                    {
                        ++unmatched;
                        continue;
                    }
                    unique.insert(item->Key);
                    if (std::ranges::none_of(item->Colors, [](Entry color) { return color != 0; }))
                        ++plain;
                }
                TC_LOG_DEBUG("housing", "RPS home offers: scene={} free={} plain={} registered={} duplicate={} unmatched={}",
                    location.Scene, free, plain, view.Offers.size(), free - unmatched - unique.size(), unmatched);
            }
            return changed;
        }

        View const* ActiveView(Player& player, Housing const& house)
        {
            if (!IsWorldThread() || ObjectAccessor::FindConnectedPlayer(player.GetGUID()) != &player)
                return nullptr;
            auto it = Views.find(player.GetGUID());
            Scope location;
            if (it == Views.end() || !Access(player, &house, location) || !it->second.Matches(player, house, location))
                return nullptr;
            return &it->second;
        }

        bool Available(Player& player, Housing const& house, View const& view, ObjectGuid guid, Offer const& offer,
            bool baseOnly = false)
        {
            Ledger const& inventory = World::Inventory();
            Item const* item = inventory.Find(offer.Key);
            return !house.GetPlacedDecor(guid) && FreeEntry(player.GetSession()->GetBattlenetAccount(), guid)
                && !inventory.Pending(offer.Key) && Current(item, view, offer)
                && (!baseOnly || std::ranges::none_of(item->Colors, [](Entry color) { return color != 0; }));
        }

        void PrepareSend(Player& player, Battlenet::Account& account)
        {
            bool const create = !player.IsInWorld() || !account.IsInWorld() || !player.HaveAtClient(&account);
            auto const& entries = account.m_housingStorageData->Decor;
            if (entries.size() + StartingStock().Remaining + 1 >= Limit(account) && sLog->ShouldLog("housing", LOG_LEVEL_DEBUG))
            {
                std::size_t live = 0, offers = 0, placed = 0;
                StarterCredits credits = StartingStock();
                for (auto const& [guid, field] : entries)
                {
                    if (field.state == UF::MapUpdateFieldState::Deleted)
                        continue;
                    ++live;
                    if (!(*field.value.HouseGUID).IsEmpty())
                        ++placed;
                    else if (IsStorageEntry(account, guid))
                    {
                        ++offers;
                        continue;
                    }
                    credits.Cover(guid, *field.value.SourceType);
                }
                if (entries.size() + credits.Remaining + 1 >= Limit(account))
                    TC_LOG_DEBUG("housing", "RPS home catalog: scene={} {} live={} deleted={} placed={} offers={} redeemable={} limit={}",
                        player.GetActivePropertyId(), create ? "CREATE" : "VALUES", live, entries.size() - live,
                        placed, offers, credits.Remaining, Limit(account));
            }
            // WriteMapFieldCreate serializes every key, including Deleted.
            // A direct send can also fall back to CREATE for an unknown account.
            // Keep deletions intact for an existing client's incremental update.
            if (create)
                account.ClearUpdateMask(true);
        }

        bool Send(Player& player)
        {
            WorldSession* session = player.GetSession();
            if (!session || session->GetPlayer() != &player || session->PlayerLogout() || !player.IsInWorld())
                return false;
            // Close can retire offers while the account is between maps.
            if (Battlenet::Account& account = session->GetBattlenetAccount(); account.IsInWorld())
            {
                PrepareSend(player, account);
                account.SendUpdateToPlayer(&player);
                return true;
            }
            return false;
        }
    }

    void Populate(Player& player, Housing& house)
    {
        if (!HousingCatalogEnabled() || !house.GetPropertyId() || player.GetHousing() != &house || !player.GetSession())
            return;
        if (IsWorldThread())
            Sync(player, &house, true);
        auto& account = player.GetSession()->GetBattlenetAccount();
        BoundStorage(account, house);
        PrepareSend(player, account);
    }

    void SendPlacementUpdate(Player& player, Housing& house, bool removed)
    {
        if (!IsWorldThread() || !player.GetSession())
            return;
        auto& account = player.GetSession()->GetBattlenetAccount();
        // Check the previous capacity before flushing the pending deletion.
        // A single map update has no defined key order. After the REMOVE
        // acknowledgement, retire the old GUID before publishing a different
        // one for the same copy. A first CREATE has no previous shelf.
        bool const rebuild = removed && account.m_housingStorageData->Decor.size() + StartingStock().Remaining >= Limit(account);
        bool const retired = removed && player.HaveAtClient(&account)
            && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true) && Send(player);
        if (rebuild)
        {
            // Missing starter credits may have capped the catalog below
            // the GUID limit. Restore hidden native stock before making offers.
            house.PopulateCatalogStorageEntries();
            return;
        }
        bool const changed = Sync(player, &house, false);
        if (retired && !changed)
            return;
        BoundStorage(account, house);
        Send(player);
    }

    void Refresh(Player& player)
    {
        if (IsWorldThread() && Sync(player, player.GetHousing(), false))
            Send(player);
    }

    void Close(Player& player)
    {
        if (!IsWorldThread())
            return;
        auto it = Views.find(player.GetGUID());
        if (it == Views.end() || it->second.Login.lock().get() != &player)
            return;
        bool const changed = Drop(player, it->second);
        Views.erase(it);
        if (changed)
            Send(player);
    }

    void Update()
    {
        if (!IsWorldThread())
            return;
        for (auto it = Views.begin(); it != Views.end();)
        {
            auto current = it++;
            Player* player = ObjectAccessor::FindConnectedPlayer(current->first);
            View const& view = current->second;
            if (!player || view.Login.lock().get() != player)
            {
                Views.erase(current);
                continue;
            }
            Scope location;
            Housing const* house = player->GetHousing();
            if (!Access(*player, house, location) || !view.Matches(*player, *house, location))
                Close(*player);
            else if (view.Version != World::Version(view.Account))
                Refresh(*player);
        }
    }

    uint64 Resolve(Player& player, Housing const& house, ObjectGuid guid)
    {
        View const* view = IsOffer(guid) ? ActiveView(player, house) : nullptr;
        if (!view)
            return 0;
        auto offer = view->Offers.find(guid);
        return offer != view->Offers.end() && Available(player, house, *view, guid, offer->second)
            ? offer->second.Key : 0;
    }

    ObjectGuid PlacementKey(Player& player, Housing const& house, uint64 itemId, uint32 clientEntry)
    {
        if (!IsWorldThread() || !HousingCatalogEnabled() || !itemId || !clientEntry || !player.GetSession()
            || !house.GetPropertyId() || player.GetActivePropertyId() != house.GetPropertyId()
            || player.GetHousing() != &house || house.GetOwner() != &player || house.GetOwnerGuid() != player.GetGUID())
            return ObjectGuid::Empty;
        Ledger const& inventory = World::Inventory();
        Item const* item = inventory.Find(itemId);
        if (!Stored(item, player.GetSession()->GetBattlenetAccountId()) || inventory.Pending(itemId)
            || RpsWorldDecor::Plot::HomeDecor(item->Decor) != clientEntry)
            return ObjectGuid::Empty;
        if (View const* view = ActiveView(player, house))
            for (auto const& [guid, offer] : view->Offers)
                if (offer.Key == itemId && uint32(guid.GetRawValue(1)) == clientEntry && Available(player, house, *view, guid, offer))
                    return guid;
        return NewKey(player.GetSession()->GetBattlenetAccount(), house, clientEntry);
    }

    ObjectGuid Redeem(Player& player, Housing const& house, uint32 decorEntry)
    {
        ObjectGuid selected;
        Id first = 0;
        if (View const* view = ActiveView(player, house))
        {
            // Blizzard counts remainingRedeemable only for variant 0. An
            // entry-only poll cannot identify any of the dyed stacks.
            bool const baseOnly = NativeDyes::Enabled();
            for (auto const& [guid, offer] : view->Offers)
                if (uint32(guid.GetRawValue(1)) == decorEntry && (!first || offer.Key < first)
                    && Available(player, house, *view, guid, offer, baseOnly))
                {
                    selected = guid;
                    first = offer.Key;
                }
        }
        return selected;
    }
}
