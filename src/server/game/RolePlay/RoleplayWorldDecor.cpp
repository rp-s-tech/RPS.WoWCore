#include "RoleplayWorldDecor.h"
#include "RoleplayCollectionBlueprint.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionGuest.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionSpawnGroup.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionTrade.h"
#include "RoleplayDecorDyeRecovery.h"
#include "RoleplayNativeDyePayment.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldStock.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlot.h"
#include "RoleplayWorldPlotMap.h"
#include "RoleplayWorldPlotMirror.h"
#include "RoleplayWorldView.h"
#include "StringFormat.h"
#include "Account.h"
#include "Chat.h"
#include "ChatPackets.h"
#include "Config.h"
#include "DB2Stores.h"
#include "GameObjectSettingsAdapter.h"
#include "Housing.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "HousingPackets.h"
#include "HousingPlayerHouseEntity.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayPhaseMgr.h"
#include "UpdateData.h"
#include "WorldSession.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RpsWorldDecor
{
    namespace
    {
        namespace Packets = WorldPackets::Housing;
        using RpsCollection::WorldMode;
        namespace Collection = RpsCollection::World;
        // One free catalog preview per entry. Accept a late click on a previous
        // preview during this login. Dyed items have their own durable IDs.
        using Offers = std::map<uint32, std::vector<ObjectGuid>>;
        struct StockEntry
        {
            bool Placed = false;
            RpsWorldDecor::Dyes::Slots Dyes{};
            bool operator==(StockEntry const&) const = default;
        };
        using Stock = std::unordered_map<ObjectGuid, StockEntry>;
        using Clock = std::chrono::steady_clock;

        struct LoginStock
        {
            uint64 FirstSession;
            Offers Previews;
        };

        struct ModelSearch
        {
            std::optional<std::string> Query;
            Clock::time_point NextQuery{};
            uint64 Ticket = 0;
            std::vector<uint32> Pending;
            std::vector<uint32> Offered;
        };

        // Only WORLD owns editor sessions. The public meshes use immutable
        // placement contexts and survive the private plot that created them.
        struct Session
        {
            uint64 Serial;
            uint32 Map;
            Position Center;
            RoleplayLayer::Context Context;
            ObjectGuid PreviousEntity;
            ObjectGuid House;
            bool Editor = false;
            LoginStock Inventory{ Serial, {} };
            Stock Published;
            std::set<ObjectGuid> DeferredDeletes;
            bool RetryStock = false;
            bool RefreshAfterTeleport = false;
            std::optional<uint32> SentCount;
            bool SentGrouping = false;
            RpsCollection::Spawn::ConversionAccess SentGroupAccess;
            uint64 EditorEpoch = 0;
            HousingEditorMode Mode = HOUSING_EDITOR_MODE_NONE;
            uint64 SelectedSupport = 0;
            uint64 Ticket = 0;
            uint64 GestureSeq = 0;
            // An END without a BEGIN only retires a sequence. It cannot
            // identify a gesture for the Expert scale control.
            uint64 PendingGesture = 0;
            // Advances on new input only. END and UNLOCK reset the wire
            // sequence but must not invalidate an outstanding correction.
            uint64 Input = 0;
            std::optional<Clock::time_point> GestureDeadline;
            WorldMode Source = WorldMode::Legacy;
            uint64 StockVersion = 0;
            std::unordered_map<uint64, ObjectGuid> Copies;
            Stock Shelf;
            bool SentBusy = false;
            ModelSearch Models;
            uint64 CatalogGeneration = 0;
            std::vector<std::string> CatalogPages;
            std::size_t NextPage = 0;
            std::unordered_set<uint64> Pickable;
            struct EditorSelection
            {
                ObjectGuid Guid;
                uint64 Serial;
                uint64 Epoch;
                bool ReplyBit;
            };
            std::optional<EditorSelection> Selected;
            struct Correction
            {
                uint64 Revision;
                uint64 Epoch;
                uint64 Input;
                uint64 ScaleGesture;
                Clock::time_point Deadline;
            };
            std::map<uint64, Correction> Corrections;
        };

        std::map<uint64, Session> Sessions;
        // A transfer can close the plot before the account entity exists again.
        // Carry only private world keys across that gap, never a plot or Player*.
        std::map<ObjectGuid, std::set<ObjectGuid>> ClosingKeys;
        // REMOVE_RESPONSE and the self-whisper run on REALM. The account delta
        // runs on INSTANCE. Keep the key alive until the client has processed
        // the reply, even if it closes the plot or starts a different one.
        struct StockRemoval
        {
            ObjectGuid Decor;
            Clock::time_point Deadline;
        };
        std::map<ObjectGuid, std::map<std::string, StockRemoval, std::less<>>> PendingRemovals;
        uint64 NextRemovalTicket = 0;
        // The client keeps its catalog across editor toggles and worldports.
        // Only unused reservations survive until the character logs out.
        std::map<uint64, LoginStock> Parked;
        uint64 NextSerial = 0;
        uint64 NextEditorEpoch = 0;
        bool Enabled = false;
        bool WorldCatalog = false;
        bool ResyncOnReject = false;

        bool Allowed(Player const& p)
        {
            if (!Enabled || !Store::Writable() || !p.IsInWorld() || p.IsBeingTeleported() || !p.IsAlive() || p.IsInCombat()
                || p.IsInFlight() || p.GetTransport() || p.GetInstanceId() || p.GetActivePropertyId()
                || !p.GetMap()->IsWorldMap() || p.GetMap()->IsHouseInterior() || p.GetMap()->GetEntry()->IsNeighborhood()
                || !GameObjectSettingsAdapter::IsModeActive(&p))
                return false;
            if (RpsCollection::ResolveWorldMode(p) == WorldMode::Denied)
                return false;
            auto* session = p.GetSession();
            if (!session || session->PlayerLogout() || !session->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS))
                return false;
            uint64 guid = p.GetGUID().GetCounter();
            auto context = sRoleplayPhaseMgr.GetPlayerContext(guid, p.GetMapId());
            return context.LayerMask && (!context.PhaseId || sRoleplayPhaseMgr.CanEdit(context.PhaseId,
                guid, session->GetAccountId(), session->HasPermission(rbac::RBAC_PERM_COMMAND_RP_PHASE_ALL_PHASES),
                sRoleplayPhaseMgr.CanMutateCommonWorld(session->GetSecurity())));
        }

        bool Inside(Position const& center, Position const& pos)
        {
            return pos.IsPositionValid() && std::abs(pos.GetPositionX()-center.GetPositionX()) <= Plot::HalfSize
                && std::abs(pos.GetPositionY()-center.GetPositionY()) <= Plot::HalfSize
                && std::abs(pos.GetPositionZ()-center.GetPositionZ()) <= Plot::HalfSize;
        }

        void SyncHouse(Player& p)
        {
            auto* session = p.GetSession();
            auto& entity = session->GetHousingPlayerHouseEntity();
            ObjectGuid house = Render::HouseGuid(p.GetGUID().GetCounter());
            entity.SetGuid(house);
            entity.SetEntityGUID(house);
            entity.SetCosmeticOwner(p.GetGUID());
            entity.SetBnetAccount(session->GetBattlenetAccountGUID());
            entity.SetPlotIndex(Plot::MovingIndex);
            entity.SetLevel(1);
            entity.SetFavor(0);
            entity.SetBudgets(0, 100000, 0, 0);
        }

        void SendStorage(Player& p)
        {
            auto* session = p.GetSession();
            UpdateData data(p.GetMapId());
            WorldPacket packet;
            session->BuildHousingAccountEntitiesUpdate(&data, &p, true);
            data.BuildPacket(&packet);
            p.SendDirectMessage(&packet);
            if (!Active(p))
                session->GetBattlenetAccount().ClearUpdateMask(true);
            session->GetHousingPlayerHouseEntity().ClearUpdateMask(true);
        }

        void Release(uint64 owner, Offers const& offers)
        {
            for (auto const& [entry, keys] : offers)
                for (ObjectGuid guid : keys)
                    Store::Release(owner, Render::Id(guid));
        }

        // Keep the GUID of each unchanged copy. A second login on the same
        // account can spend a copy before this client receives the next delta.
        void SyncCopies(Player const& p, Session& state)
        {
            uint64 const owner = p.GetGUID().GetCounter();
            auto previous = std::move(state.Copies);
            state.Copies.clear();
            state.Shelf.clear();
            state.Inventory.Previews.clear();
            for (auto const& copy : Store::AccountStock(p))
            {
                if (!Plot::InCatalog(copy.Entry))
                    continue;
                ObjectGuid guid;
                auto it = previous.find(copy.Id);
                if (it != previous.end() && Store::MatchesOffer(owner, Render::Id(it->second), copy.Id))
                {
                    guid = it->second;
                    previous.erase(it);
                }
                else
                {
                    uint64 const id = Store::Offer(p, copy.Entry, copy.Id);
                    guid = Render::DecorGuid(id, copy.Entry);
                    if (!id || guid.IsEmpty())
                    {
                        Store::Release(owner, id);
                        continue;
                    }
                }
                state.Copies.emplace(copy.Id, guid);
                state.Inventory.Previews[copy.Entry].push_back(guid);
                state.Shelf.emplace(guid, StockEntry{ false, copy.Colors });
            }
            for (auto const& [key, guid] : previous)
                Store::Release(owner, Render::Id(guid));
            state.StockVersion = Collection::Version(p.GetSession()->GetBattlenetAccountId());
        }

        void FillPreviews(Player const& p, Session& state)
        {
            if (state.Source == WorldMode::Personal)
                return SyncCopies(p, state);
            auto& previews = state.Inventory.Previews;
            uint64 const owner = p.GetGUID().GetCounter();
            auto const& extra = state.Models.Offered;
            if (previews.size() >= Plot::Catalog().size() + extra.size())
                return;
            auto offer = [&](uint32 entry)
            {
                if (!previews.contains(entry))
                {
                    uint64 const id = state.Source == WorldMode::Service ? Store::Offer(p, entry, 0) : Store::Reserve(owner);
                    if (ObjectGuid guid = Render::DecorGuid(id, entry); id && !guid.IsEmpty())
                        previews[entry].push_back(guid);
                    else
                        Store::Release(owner, id);
                }
            };
            for (uint32 entry : Plot::Catalog())
                offer(entry);
            if (state.Source == WorldMode::Service)
                for (uint32 entry : extra)
                    offer(entry);
        }

        bool Consume(Offers& offers, ObjectGuid decor, uint32& entry)
        {
            if (!Render::Id(decor))
                return false;
            auto offer = offers.find(Plot::OriginalDecor(uint32(decor.GetRawValue(1))));
            if (offer == offers.end())
                return false;
            auto& keys = offer->second;
            auto key = std::find(keys.begin(), keys.end(), decor);
            if (key == keys.end())
                return false;
            entry = offer->first;
            keys.erase(key);
            if (keys.empty())
                offers.erase(offer);
            return true;
        }

        void SendPlotMessage(Player& p, std::string const& body)
        {
            WorldPackets::Chat::Chat packet;
            packet.Initialize(CHAT_MSG_WHISPER, LANG_ADDON, &p, &p, body, 0, "", DEFAULT_LOCALE, "NN_WPLOT");
            p.SendDirectMessage(packet.Write());
        }

        void SendCatalogPages(Player& p, Session& state)
        {
            // Bound chat traffic per WORLD pass. A newer stock replaces any unfinished pages.
            constexpr std::size_t BatchSize = 8;
            std::size_t const end = std::min(state.CatalogPages.size(), state.NextPage + BatchSize);
            while (state.NextPage < end)
                SendPlotMessage(p, state.CatalogPages[state.NextPage++]);
            if (state.NextPage == state.CatalogPages.size())
            {
                state.CatalogPages.clear();
                state.NextPage = 0;
            }
        }

        void SendCatalog(Player& p, Session& state, Stock const& stock)
        {
            if (!WorldCatalog || state.Source != WorldMode::Personal)
                return;
            // Only a spendable shelf copy contributes to "free". A native PLACE in
            // flight can still be present in the client fragment until its reply.
            std::vector<WorldStock::Row> rows;
            rows.reserve(stock.size());
            for (auto const& [guid, item] : stock)
            {
                if (item.Placed)
                {
                    Store::Record const* row = Store::Lookup(Render::Id(guid));
                    if (!row || row->Service || row->Unmanaged || row->GameObjectEntry || row->SpawnGuid)
                        continue;
                }
                else if (!state.Shelf.contains(guid))
                    continue;
                uint32 const client = uint32(guid.GetRawValue(1));
                rows.push_back({ Plot::OriginalDecor(client), client, item.Dyes, item.Placed });
            }
            state.NextPage = 0;
            state.CatalogPages = WorldStock::Pages(state.Serial, ++state.CatalogGeneration, rows);
            if (state.CatalogPages.empty())
            {
                TC_LOG_ERROR("housing", "RPS world stock: invalid snapshot session={} rows={}", state.Serial, rows.size());
                SendPlotMessage(p, Trinity::StringFormat("S|{}|{}|0|0|", state.Serial, state.CatalogGeneration));
                return;
            }
            SendCatalogPages(p, state);
        }

        void ChangeModels(Player& p, Session& state, std::vector<uint32> entries)
        {
            auto& current = state.Models.Offered;
            std::ranges::sort(entries);
            if (entries == current)
                return;
            // Only retire unused previews. A consumed GUID can already be in
            // a DB transaction. It is owned by Store until the PLACE response.
            for (uint32 entry : current)
                if (!std::ranges::binary_search(entries, entry))
                    if (auto old = state.Inventory.Previews.extract(entry); !old.empty())
                        for (auto const& guid : old.mapped())
                            Store::Release(p.GetGUID().GetCounter(), Render::Id(guid));
            current = std::move(entries);
            RefreshStorage(p);
        }

        void RunSearch(Player& p, Session& state)
        {
            auto& search = state.Models;
            if (!search.Query || Clock::now() < search.NextQuery)
                return;
            auto query = std::move(*search.Query);
            search.Query.reset();
            if (!state.Editor || state.Source != WorldMode::Service || !Models::Enabled() || !CanEdit(p, p.GetPosition()))
                return;
            search.NextQuery = Clock::now() + std::chrono::milliseconds(250);
            auto matches = Models::Search(query);
            TC_LOG_INFO("housing", "RPS world models: owner {} session {} hits {} sent {} first client ID {}",
                p.GetGUID().GetCounter(), state.Serial, matches.Total, matches.Entries.size(),
                matches.Entries.empty() ? 0u : Models::ClientId(matches.Entries.front()));
            if (matches.Entries.empty())
                return ChangeModels(p, state, {});
            if (matches.Total > Models::Limit)
                ChatHandler(p.GetSession()).PSendSysMessage("Моделей GO найдено %u. Показаны первые %u. Уточните имя модели.",
                    uint32(matches.Total), uint32(Models::Limit));
            search.Pending = std::move(matches.Entries);
            // A refinement such as 6hu -> 6hu_ usually needs no new hotfixes.
            // Keep the marker so diagnostics also cover overlapping searches.
            std::vector<uint32> added;
            for (uint32 entry : search.Pending)
                if (!std::ranges::binary_search(search.Offered, entry))
                    added.push_back(entry);
            Models::Send(*p.GetSession(), added);
            // REALM carries both metadata and this marker. Wait for the
            // owning client before posting the storage delta on INSTANCE.
            SendPlotMessage(p, Trinity::StringFormat("6|{}|{}|{}|{}", state.Serial, ++search.Ticket,
                Models::ClientId(search.Pending.front()), search.Pending.size()));
        }

        void HandleSearch(Player& p, Session& state, std::string_view message)
        {
            if (!state.Editor || state.Source != WorldMode::Service || !Models::Enabled() || !CanEdit(p, p.GetPosition()))
                return;
            auto& search = state.Models;
            if (message.starts_with("6|"))
            {
                if (search.Pending.empty() || message != Trinity::StringFormat("6|{}|{}", state.Serial, search.Ticket))
                    return;
                TC_LOG_INFO("housing", "RPS world models: owner {} acknowledged batch {} ({} records)",
                    p.GetGUID().GetCounter(), search.Ticket, search.Pending.size());
                ChangeModels(p, state, std::exchange(search.Pending, {}));
                return;
            }
            std::string const prefix = Trinity::StringFormat("5|{}|", state.Serial);
            if (!message.starts_with(prefix))
                return;
            message.remove_prefix(prefix.size());
            if ((!message.empty() && message.size() < 3) || message.size() > 100
                || !std::ranges::all_of(message, [](unsigned char ch) { return ch >= 32 && ch < 127 && ch != '|'; }))
                return;
            search.Pending.clear();
            search.Query.emplace(message);
            RunSearch(p, state);
        }

        bool AcceptsMode(Session const& state)
        {
            return state.Editor && state.EditorEpoch && Store::GroupingEnabled();
        }

        std::string ModeCapability(Session const& state)
        {
            return Trinity::StringFormat("3|{}|{}", state.Serial, state.EditorEpoch);
        }

        bool PreviewEnabled()
        {
            return sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Grouping.Preview", true, true);
        }

        std::string GestureTicket(Session const& state)
        {
            return Trinity::StringFormat("4|{}|{}|{}|{}", state.Serial, state.EditorEpoch, state.SelectedSupport, state.Ticket);
        }

        bool OwnsSupport(uint64 owner, Session const& state)
        {
            auto const* row = Store::Lookup(state.SelectedSupport);
            return row && !row->GameObjectEntry && row->Owner == owner && row->Map == state.Map && row->Phase == state.Context.PhaseId
                && row->Layers == state.Context.LayerMask;
        }

        void SendGroupAccess(Player& p, Session& state, bool force)
        {
            if (state.Source != WorldMode::Personal && state.Source != WorldMode::Service)
                return;
            auto const access = RpsCollection::Spawn::GetGroupAccess(p);
            if (!force && access == state.SentGroupAccess)
                return;
            state.SentGroupAccess = access;
            SendPlotMessage(p, Trinity::StringFormat("X|{}|{}|{}|{}", state.Serial,
                state.Source == WorldMode::Service ? "service" : "personal", access.ToGo ? 1 : 0, access.FromGo ? 1 : 0));
        }

        void SendCount(Player& p, Session* state, bool force)
        {
            if (!state)
                return SendPlotMessage(p, "1|0|0|0|0|0");

            WorldSession const* client = p.GetSession();
            uint32 const account = client->GetBattlenetAccountId();
            bool const busy = state->Source == WorldMode::Personal && Collection::Busy(account);
            uint32 const used = state->Source == WorldMode::Service ? Store::ServiceCount(account, state->Map)
                : Store::Count(account, client->GetAccountId(), state->Map);
            bool const grouping = Store::GroupingEnabled();
            // A live RBAC change can leave both the quota and the player's shelf intact.
            if (!force && state->SentCount == used && state->SentGrouping == grouping && state->SentBusy == busy)
                return SendGroupAccess(p, *state, false);
            state->SentBusy = busy;
            state->SentCount = used;
            state->SentGrouping = grouping;
            uint32 const alias = Plot::ClientMap(state->Map);
            // Older addons match the entire quota message. Send capabilities separately.
            SendPlotMessage(p, Trinity::StringFormat("1|{}|{}|{}|{}|{}", state->Serial, state->Map, alias, used, Store::Limit()));
            if (state->Source != WorldMode::Legacy)
                SendPlotMessage(p, Trinity::StringFormat("5|{}|{}|{}|{}", state->Serial,
                    state->Source == WorldMode::Service ? "service" : "personal",
                    state->Source == WorldMode::Service ? state->Inventory.Previews.size() : state->Shelf.size(), busy ? 1 : 0));
            SendGroupAccess(p, *state, true);
            if (state->Source == WorldMode::Personal)
                SendPlotMessage(p, Trinity::StringFormat("C|{}|personal|{}", state->Serial, WorldCatalog ? 1 : 0));
            SendPlotMessage(p, Trinity::StringFormat("2|{}|{}|{}|{}", state->Serial, state->Map, alias, grouping ? 1 : 0));
            // Both quota senders have just checked CanEdit (RBAC, phase and current collection mode).
            // Keep the new capability separate: older clients match each complete packet.
            if (state->Source == WorldMode::Personal || state->Source == WorldMode::Service)
                SendPlotMessage(p, Trinity::StringFormat("7|{}|{}", state->Serial,
                    grouping && RpsCollection::Blueprint::Enabled() ? 1 : 0));
            if (AcceptsMode(*state))
                SendPlotMessage(p, ModeCapability(*state));
        }

        bool SyncStockEnabled(Session const& state)
        {
            return (state.Source == WorldMode::Service || state.Source == WorldMode::Personal)
                && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true);
        }

        void DeleteKey(Battlenet::Account& delta, ObjectGuid guid)
        {
            // A new delta has no keys. Seed this one so Remove marks it Deleted.
            delta.SetHousingDecorStorageEntry(guid, ObjectGuid::Empty, DECOR_SOURCE_DEFERRED);
            delta.RemoveHousingDecorStorageEntry(guid);
        }

        // A new CREATE on the same Battle.net GUID does not delete missing
        // keys on the client. Send explicit removals before replacing a view.
        void RemoveKeys(Battlenet::Account& delta, Session const& state, Stock const& current)
        {
            for (auto const& [guid, entry] : state.Published)
                if (!current.contains(guid))
                    DeleteKey(delta, guid);
            for (ObjectGuid guid : state.DeferredDeletes)
                if (!current.contains(guid) && !state.Published.contains(guid))
                    DeleteKey(delta, guid);
        }

        void Put(Battlenet::Account& account, ObjectGuid guid, ObjectGuid house, StockEntry const& entry)
        {
            account.SetHousingDecorStorageEntry(guid, entry.Placed ? house : ObjectGuid::Empty, DECOR_SOURCE_DEFERRED, {},
                entry.Placed ? HOUSING_DECOR_PLACED_PLOT : HOUSING_DECOR_IN_STORAGE);
            // Write all three slots after inserting the key. All zero clears the optional field.
            account.SetHousingDecorDyeSlots(guid, entry.Dyes);
        }

        void PublishStock(Player& p, Session& state, Stock current, UpdateData* create)
        {
            WorldSession* client = p.GetSession();
            if (create && state.Published.empty() && state.Source == WorldMode::Service)
            {
                // Reopen previously placed models even with an empty filter.
                std::set<uint32> models;
                for (auto const& [guid, item] : current)
                    if (item.Placed)
                        if (uint32 entry = Models::OriginalId(uint32(guid.GetRawValue(1))))
                            models.insert(entry);
                if (!models.empty())
                    Models::Send(*client, std::vector<uint32>(models.begin(), models.end()));
            }
            if (create && state.Published.empty())
                for (auto const& [guid, value] : client->GetBattlenetAccount().m_housingStorageData->Decor)
                    state.Published.try_emplace(guid);

            bool const haveAccount = p.HaveAtClient(&client->GetBattlenetAccount());
            if (!haveAccount && SyncStockEnabled(state))
            {
                // Without a CREATE nothing was published. Keep the last sent
                // view for the next diff, including a retry during plot close.
                if (create)
                {
                    for (auto const& [guid, entry] : state.Published)
                        if (!current.contains(guid))
                            state.DeferredDeletes.insert(guid);
                    std::erase_if(state.DeferredDeletes, [&](ObjectGuid guid) { return current.contains(guid); });
                }
                state.RetryStock = !create || !state.DeferredDeletes.empty();
                TC_LOG_DEBUG("housing", "RPS world stock: account absent session={} create={} previous={} pending={}",
                    state.Serial, bool(create), state.Published.size(), state.DeferredDeletes.size());
                if (!create)
                    return;
            }
            else
            {
                Battlenet::Account delta(client, client->GetBattlenetAccountGUID(), {});
                RemoveKeys(delta, state, current);
                for (auto const& [guid, entry] : current)
                    if (auto old = state.Published.find(guid); create || old == state.Published.end() || old->second != entry)
                        Put(delta, guid, state.House, entry);

                // Never serialize tombstones in CREATE. On an ordinary placement
                // the delta updates just the consumed offer and its replacement.
                std::size_t const changed = delta.m_housingStorageData->Decor.size();
                if (changed && haveAccount)
                    delta.SendUpdateToPlayer(&p);
                if (state.RetryStock)
                    TC_LOG_DEBUG("housing", "RPS world stock: retry session={} pending={} changed={}",
                        state.Serial, state.DeferredDeletes.size(), changed);
                state.DeferredDeletes.clear();
                state.RetryStock = false;
            }
            if (create)
            {
                Battlenet::Account snapshot(client, client->GetBattlenetAccountGUID(), {});
                for (auto const& [guid, entry] : current)
                    Put(snapshot, guid, state.House, entry);
                snapshot.BuildUpdateChangesMask();
                snapshot.BuildCreateUpdateBlockForPlayer(create, &p);
                p.m_clientGUIDs.insert(snapshot.GetGUID());
                snapshot.ClearUpdateMask(true);
            }
            state.Published = std::move(current);
        }

        void RetryAfterStop(Player& p, Session& state)
        {
            // SendStorage just restored the native account. An earlier missed
            // CREATE delta can still mention keys belonging to that account.
            auto const& restored = p.GetSession()->GetBattlenetAccount().m_housingStorageData->Decor;
            std::erase_if(state.Published, [&](auto const& pair) { return restored.Get(pair.first) != nullptr; });
            std::erase_if(state.DeferredDeletes, [&](ObjectGuid guid) { return restored.Get(guid) != nullptr; });
            PublishStock(p, state, {}, nullptr);
        }

        void DeferClose(Player& p, Session const& state)
        {
            if (!SyncStockEnabled(state) || p.GetSession()->PlayerLogout())
                return;
            auto remember = [&](ObjectGuid guid)
            {
                if (Render::Id(guid))
                    ClosingKeys[p.GetGUID()].insert(guid);
            };
            for (auto const& [guid, entry] : state.Published)
                remember(guid);
            for (ObjectGuid guid : state.DeferredDeletes)
                remember(guid);
        }

        void HandleStockAck(Player& p, std::string_view message)
        {
            auto owner = PendingRemovals.find(p.GetGUID());
            if (owner == PendingRemovals.end())
                return;
            // A client can only release a server-recorded tombstone. No item
            // identity, inventory decision or placement is taken from the echo.
            if (auto key = owner->second.find(message); key != owner->second.end())
            {
                TC_LOG_DEBUG("housing", "RPS world stock: echo {} decor={}", message, key->second.Decor.ToString());
                ClosingKeys[owner->first].insert(key->second.Decor);
                owner->second.erase(key);
                if (owner->second.empty())
                    PendingRemovals.erase(owner);
            }
        }

        void DrainStockRemovals()
        {
            auto const now = Clock::now();
            for (auto owner = PendingRemovals.begin(); owner != PendingRemovals.end();)
            {
                std::erase_if(owner->second, [&](auto const& key)
                {
                    if (now < key.second.Deadline)
                        return false;
                    TC_LOG_DEBUG("housing", "RPS world stock: fallback {} decor={}", key.first, key.second.Decor.ToString());
                    ClosingKeys[owner->first].insert(key.second.Decor);
                    return true;
                });
                if (owner->second.empty())
                    owner = PendingRemovals.erase(owner);
                else
                    ++owner;
            }
        }

        void FlushClosedPlots()
        {
            DrainStockRemovals();
            std::erase_if(ClosingKeys, [](auto const& entry)
            {
                Player* p = ObjectAccessor::FindConnectedPlayer(entry.first);
                if (!p || !p->GetSession() || p->GetSession()->PlayerLogout())
                    return true;
                WorldSession* client = p->GetSession();
                if (!p->IsInWorld() || p->IsBeingTeleported() || !p->HaveAtClient(&client->GetBattlenetAccount()))
                    return false;
                auto const& native = client->GetBattlenetAccount().m_housingStorageData->Decor;
                auto current = Sessions.find(entry.first.GetCounter());
                Battlenet::Account delta(client, client->GetBattlenetAccountGUID(), {});
                for (ObjectGuid guid : entry.second)
                {
                    if (native.Get(guid) || (current != Sessions.end()
                        && (current->second.Published.contains(guid) || current->second.Shelf.contains(guid))))
                        continue;
                    DeleteKey(delta, guid);
                }
                if (delta.m_housingStorageData->Decor.size())
                    delta.SendUpdateToPlayer(p);
                return true;
            });
        }

        Stock CollectStock(Player const& p, Session const& state)
        {
            uint64 const owner = p.GetGUID().GetCounter();
            Stock stock = state.Shelf;
            // A reservation drops out of all account offers immediately. Keep
            // the issuing client's fragment until its PLACE reply precedes CREATE.
            if (state.Source != WorldMode::Legacy)
                for (auto const& [guid, value] : state.Published)
                    if (!value.Placed && Store::Pending(Render::Id(guid)))
                        stock.emplace(guid, value);
            if (state.Source != WorldMode::Personal)
            {
                stock.reserve(state.Inventory.Previews.size());
                for (auto const& [entry, keys] : state.Inventory.Previews)
                    stock.emplace(keys.back(), StockEntry{ false, Store::ReturnedDyes(owner, Render::Id(keys.back())) });
            }
            // The client groups these by dye variant. Do not collapse by entry,
            // or by color: two identical red chairs are still two distinct GUIDs.
            for (auto const& item : Store::Stored(owner))
                if (Plot::InCatalog(item.Entry))
                    stock.emplace(Render::DecorGuid(item.Id, item.Entry), StockEntry{ false, item.Colors });
            float const radius = std::ceil(std::hypot(Plot::HalfSize, Plot::HalfSize));
            for (uint64 id : Store::Nearby(state.Map, state.Center.GetPositionX(), state.Center.GetPositionY(), radius))
            {
                auto const* r = Store::Lookup(id);
                if (r && !r->GameObjectEntry && r->Owner == owner && Store::CanUsePlacement(p, *r)
                    && r->Phase == state.Context.PhaseId && r->Layers == state.Context.LayerMask
                    && Inside(state.Center, Position(r->X, r->Y, r->Z)))
                    stock.emplace(Render::DecorGuid(id, r->Entry), StockEntry{ true, r->Dyes });
            }
            if (auto const* go = RpsCollection::GoEdit::View(p))
                stock.emplace(Render::DecorGuid(go->Id, go->Entry), StockEntry{ true, {} });
            return stock;
        }
    }

    void Initialize()
    {
        RpsCollection::BindWorldThread();
        // A disabled editor must not strand refunds from the previous boot.
        Dyes::Recovery::Initialize();
        if (sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Enable", false, true))
        {
            WorldCatalog = sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.WorldCatalog", false, true);
            ResyncOnReject = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.ResyncOnReject", false, true);
            // Reconcile service placements only after their file IDs are known.
            bool const plotReady = Plot::Initialize() && Plot::InitializeMaps();
            Enabled = Store::Load() && plotReady;
            if (Enabled && RpsCollection::PermanentGoEnabled())
                RpsCollection::GoEdit::Initialize();
            if (!Enabled)
                TC_LOG_ERROR("housing", "RPS world editor disabled: verify world decor storage and DB2 plot data");
        }
        RpsCollection::Spawn::EnsureBindingsProtected();
        RpsCollection::Home::Initialize();
        if (RpsCollection::HousingCatalogEnabled() && Store::Writable())
            RpsCollection::Catalog::InitializeKeys();
    }

    bool EnabledForWorld() { return Enabled; }

    uint64 SessionId(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it != Sessions.end() ? it->second.Serial : 0;
    }

    bool Active(Player const& p) { return SessionId(p) != 0; }

    ObjectGuid CurrentHouse(uint64 owner)
    {
        auto it = Sessions.find(owner);
        return it == Sessions.end() ? ObjectGuid::Empty : it->second.House;
    }

    PlacementView ViewForPlacement(uint64 owner, uint32 map, uint64 phase, uint32 layers, Position const& target)
    {
        auto it = Sessions.find(owner);
        if (it == Sessions.end())
            return {};
        Session const& s = it->second;
        if (s.Map != map || s.Context.PhaseId != phase || s.Context.LayerMask != layers || !Inside(s.Center, target))
            return {};
        return { s.Serial, s.House, HousingWorldToRoomLocal(s.Center, target) };
    }

    bool Editing(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it != Sessions.end() && it->second.Editor;
    }

    static HousingEditorMode ConfirmedMode(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it != Sessions.end() && AcceptsMode(it->second) ? it->second.Mode : HOUSING_EDITOR_MODE_NONE;
    }

    uint64 EditorEpoch(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it == Sessions.end() ? 0 : it->second.EditorEpoch;
    }

    uint64 EditorInput(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it == Sessions.end() ? 0 : it->second.Input;
    }

    bool ExpertEditing(Player const& p) { return ConfirmedMode(p) == HOUSING_EDITOR_MODE_EXPERT_DECOR; }

    bool SelectSupport(Player& p, uint64 id, bool clientFollows)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it == Sessions.end())
            return false;
        Session& state = it->second;
        // A second LOCK, even for the same object, invalidates the first ticket.
        ReleaseSupport(p);
        if (state.Ticket == std::numeric_limits<uint64>::max())
            return false;
        ++state.Ticket;
        ++state.Input;
        if (!id || clientFollows || !AcceptsMode(state) || !PreviewEnabled() || Store::Children(id).empty())
            return false;
        state.SelectedSupport = id;
        if (!OwnsSupport(it->first, state))
        {
            state.SelectedSupport = 0;
            return false;
        }
        SendPlotMessage(p, GestureTicket(state));
        return true;
    }

    void ReleaseSupport(Player& p, uint64 id)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it != Sessions.end() && (!id || it->second.SelectedSupport == id))
        {
            Session const& state = it->second;
            if (ResyncOnReject && state.SelectedSupport && p.IsInWorld() && !p.IsBeingTeleportedFar())
                SendPlotMessage(p, Trinity::StringFormat("J|{}|{}|{}|{}", state.Serial, state.EditorEpoch, state.SelectedSupport, state.Ticket));
            it->second.SelectedSupport = 0;
            it->second.GestureSeq = 0;
            it->second.PendingGesture = 0;
            it->second.GestureDeadline.reset();
            Render::EndPreview(p, id);
        }
    }

    bool GestureActive(Player const& p, uint64 id)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it == Sessions.end() || !id)
            return false;
        Session const& state = it->second;
        return state.SelectedSupport == id && state.GestureDeadline && Clock::now() < *state.GestureDeadline
            && state.Mode == HOUSING_EDITOR_MODE_EXPERT_DECOR && AcceptsMode(state) && PreviewEnabled()
            && OwnsSupport(it->first, state);
    }

    void FinishGesture(Player& p, uint64 id)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it == Sessions.end() || !id || it->second.SelectedSupport != id || !it->second.GestureDeadline)
            return;
        Session& state = it->second;
        // Keep the high-water mark. A duplicated BEGIN cannot reopen this drag.
        state.GestureDeadline.reset();
        Render::EndPreview(p, id);
        TC_LOG_DEBUG("housing", "RPS world decor: gesture end epoch={} object={} ticket={} seq={}",
            state.EditorEpoch, id, state.Ticket, state.GestureSeq);
    }

    void ResumeGesture(Player& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it == Sessions.end())
            return;
        uint64 const id = it->second.SelectedSupport;
        if (GestureActive(p, id) && !Store::Pending(id))
            Render::BeginPreview(p, id);
    }

    static void HandleGesture(Player& p, Session& state, std::string_view message)
    {
        if (!state.SelectedSupport || !PreviewEnabled())
            return;
        std::string const ticket = GestureTicket(state);
        if (!message.starts_with(ticket) || message.size() < ticket.size() + 4 || message[ticket.size()] != '|'
            || message[message.size() - 2] != '|' || (message.back() != '0' && message.back() != '1'))
            return;
        bool const begin = message.back() == '1';
        message.remove_prefix(ticket.size() + 1);
        message.remove_suffix(2);
        uint64 seq = 0;
        auto const end = message.data() + message.size();
        auto const parsed = std::from_chars(message.data(), end, seq);
        if (message.front() == '0' || parsed.ec != std::errc{} || parsed.ptr != end || seq < state.GestureSeq)
            return;
        if (!begin)
        {
            // A release can precede its BEGIN. Retire that sequence too so a
            // delayed packet cannot hide the models after the mouse is up.
            FinishGesture(p, state.SelectedSupport);
            state.GestureSeq = seq;
            return;
        }
        if (seq == state.GestureSeq)
            return;
        FinishGesture(p, state.SelectedSupport);
        state.GestureSeq = seq;
        state.PendingGesture = seq;
        ++state.Input;
        // A lost cancellation must not leave the private models hidden forever.
        state.GestureDeadline = Clock::now() + std::chrono::seconds(120);
        TC_LOG_DEBUG("housing", "RPS world decor: gesture begin epoch={} object={} ticket={} seq={} mode={}",
            state.EditorEpoch, state.SelectedSupport, state.Ticket, seq, uint32(state.Mode));
        // The first mode report or a previous MOVE confirmation can arrive later.
        ResumeGesture(p);
    }

    void HandleEditorMode(Player& p, std::string_view message)
    {
        if (message.starts_with("W|"))
        {
            if (!RpsCollection::Home::AcknowledgeRemoval(p, message))
                HandleStockAck(p, message);
            return;
        }
        // Match the exact current capability. Reopening the editor on the same
        // plot retains its serial but must reject a delayed hint from the old UI.
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it != Sessions.end() && (message.starts_with("5|") || message.starts_with("6|")))
            return HandleSearch(p, it->second, message);
        if (it == Sessions.end() || !AcceptsMode(it->second))
            return;
        Session& state = it->second;
        if (message.starts_with("4|"))
            return HandleGesture(p, state, message);
        if (message.size() < 7 || message[message.size() - 2] != '|' || message.back() < '0' || message.back() > '2'
            || message.substr(0, message.size() - 2) != ModeCapability(state))
            return;
        HousingEditorMode const mode = HousingEditorMode(message.back() - '0');
        if (mode == HOUSING_EDITOR_MODE_NONE)
            ReleaseSupport(p);
        else if (mode == HOUSING_EDITOR_MODE_BASIC_DECOR)
            FinishGesture(p, state.SelectedSupport);
        if (mode == state.Mode)
            return;
        state.Mode = mode;
        TC_LOG_DEBUG("housing", "RPS world decor: editor session={} epoch={} mode={} selected={}",
            state.Serial, state.EditorEpoch, uint32(mode), state.SelectedSupport);
        if (mode == HOUSING_EDITOR_MODE_EXPERT_DECOR)
            ResumeGesture(p);
    }

    bool CanEdit(Player const& p, Position const& target)
    {
        uint64 guid = p.GetGUID().GetCounter();
        auto it = Sessions.find(guid);
        if (it == Sessions.end() || it->second.Map != p.GetMapId() || !Allowed(p)
            || it->second.Source != RpsCollection::ResolveWorldMode(p))
            return false;
        Session const& s = it->second;
        auto now = sRoleplayPhaseMgr.GetPlayerContext(guid, s.Map);
        return now.PhaseId == s.Context.PhaseId && now.LayerMask == s.Context.LayerMask
            && Inside(s.Center, p.GetPosition()) && Inside(s.Center, target);
    }

    bool Status(Player& p)
    {
        if (!Active(p))
            return false;
        auto* session = p.GetSession();
        Packets::HousingHouseStatusResponse status;
        Packets::HousingGetPlayerPermissionsResponse permissions;
        if (CanEdit(p, p.GetPosition()))
        {
            status.HouseGuid = Render::HouseGuid(p.GetGUID().GetCounter());
            status.AccountGuid = session->GetBattlenetAccountGUID();
            status.OwnerPlayerGuid = p.GetGUID();
            status.EditModeFlags = Editing(p) ? 0x80 : 0;
            permissions.HouseGuid = status.HouseGuid;
            permissions.PermissionFlags = HOUSING_PERMISSIONS_OWNER;
        }
        session->SendPacket(status.Write());
        session->SendPacket(permissions.Write());
        return true;
    }

    uint64 TakeScaleGesture(Player const& p, uint64 id, float requestedScale)
    {
        if (!ResyncOnReject || !id || !Editing(p))
            return 0;
        Session& state = Sessions.at(p.GetGUID().GetCounter());
        if (state.SelectedSupport != id || !state.Ticket)
            return 0;
        // The native MOVE may precede or follow END. Only one MOVE can
        // claim this BEGIN, even if a subsequent edit keeps the same lock.
        uint64 const seq = std::exchange(state.PendingGesture, 0);
        if (!seq || seq != state.GestureSeq || !ExpertEditing(p) || !std::isfinite(requestedScale) || requestedScale < 0.01f)
            return 0;
        // MOVE also carries the existing scale on translations and rotations.
        auto const* row = Store::Lookup(id);
        return row && std::min(requestedScale, 5.0f) != row->Scale ? seq : 0;
    }

    // Keep retries inside the issuing plot. A new lock or gesture supersedes
    // a correction even when it targets the same placement and revision.
    static bool CorrectionDone(Player& p, Session const& state, uint64 id, Session::Correction const& correction)
    {
        auto const* row = Store::Lookup(id);
        if (!row || row->Revision != correction.Revision || state.EditorEpoch != correction.Epoch
            || state.Input != correction.Input
            || !state.Editor || Clock::now() >= correction.Deadline)
            return true;
        if (p.IsBeingTeleportedNear() || state.GestureDeadline || Store::Pending(id) || Render::HasPreview(p.GetGUID().GetCounter()))
            return false;
        if (!Render::ResyncRejected(p, id))
            return false;
        // Only the matching selection may update the slider. An UNLOCK can
        // retire its ticket while the private pose still needs correction.
        if (ResyncOnReject && correction.ScaleGesture && state.SelectedSupport == id
            && state.GestureSeq == correction.ScaleGesture && ExpertEditing(p))
            SendPlotMessage(p, Trinity::StringFormat("R|{}|{}|{}|{}|{}|{:.8f}", state.Serial, state.EditorEpoch,
                id, state.Ticket, correction.ScaleGesture, row->Scale));
        return true;
    }

    void CorrectAfterReject(Player& p, ObjectGuid decor, uint64 input, uint64 scaleGesture)
    {
        if (!ResyncOnReject || !Editing(p) || p.IsBeingTeleportedFar())
            return;
        uint64 const id = Render::Id(decor);
        auto const* row = Store::Lookup(id);
        if (!row || row->Owner != p.GetGUID().GetCounter() || row->Map != p.GetMapId()
            || row->GameObjectEntry || row->SpawnGuid || Render::DecorGuid(id, row->Entry) != decor)
            return;
        Session& state = Sessions.at(row->Owner);
        if (state.Input != input || state.Context.PhaseId != row->Phase || state.Context.LayerMask != row->Layers
            || !Inside(state.Center, Position(row->X, row->Y, row->Z)))
            return;
        Session::Correction correction{ row->Revision, state.EditorEpoch, input, scaleGesture,
            Clock::now() + std::chrono::seconds(5) };
        if (CorrectionDone(p, state, id, correction))
            state.Corrections.erase(id);
        else
            state.Corrections.insert_or_assign(id, correction);
    }

    std::string SendStockMarker(Player& p, uint64 serial)
    {
        std::string marker = Trinity::StringFormat("W|{}|{}", serial, ++NextRemovalTicket);
        SendPlotMessage(p, marker);
        return marker;
    }

    void RetireAfterAck(Player& p, ObjectGuid decor)
    {
        uint64 const owner = p.GetGUID().GetCounter();
        auto it = Sessions.find(owner);
        if (it == Sessions.end() || !SyncStockEnabled(it->second))
            return;
        uint64 const id = Render::Id(decor);
        if (!id || Store::Lookup(id) || Store::Pending(id) || Store::MatchesOffer(owner, id, 0)
            || it->second.Shelf.contains(decor))
            return;

        // A second Deleted for an already missing key cannot invalidate the
        // native catalog. Transfer responsibility for the *first* delete to
        // the reply barrier before RefreshStorage computes the replacement.
        Session& state = it->second;
        std::string marker = SendStockMarker(p, state.Serial);
        PendingRemovals[p.GetGUID()].emplace(marker, StockRemoval{ decor, Clock::now() + std::chrono::milliseconds(750) });
        // A previous plot may still have queued this GUID while the account
        // was unavailable. It must not bypass the new REMOVE reply.
        if (auto closing = ClosingKeys.find(p.GetGUID()); closing != ClosingKeys.end())
        {
            closing->second.erase(decor);
            if (closing->second.empty())
                ClosingKeys.erase(closing);
        }
        state.Published.erase(decor);
        state.DeferredDeletes.erase(decor);
        TC_LOG_DEBUG("housing", "RPS world stock: awaiting {} decor={}", marker, decor.ToString());
    }

    bool SyncRemoval(Player const& p)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        return it != Sessions.end() && SyncStockEnabled(it->second);
    }

    // The projected catalog never consumes native Housing inventory.
    void RefreshStorage(Player& p, bool send)
    {
        uint64 owner = p.GetGUID().GetCounter();
        auto it = Sessions.find(owner);
        if (it == Sessions.end())
            return;
        Session& state = it->second;
        // A commit can finish during a short teleport while the same plot lives.
        // Send its delta once the destination and current scope are confirmed.
        if (p.IsBeingTeleportedNear())
        {
            state.RefreshAfterTeleport = true;
            return;
        }
        if (!CanEdit(p, p.GetPosition()))
            return;
        state.RefreshAfterTeleport = false;
        FillPreviews(p, state);
        SyncHouse(p);
        SendCount(p, &state, true);
        if (send)
        {
            Stock stock = CollectStock(p, state);
            SendCatalog(p, state, stock);
            PublishStock(p, state, std::move(stock), nullptr);
        }
    }

    bool BuildStorage(Player& p, UpdateData& data)
    {
        uint64 const owner = p.GetGUID().GetCounter();
        auto it = Sessions.find(owner);
        if (it == Sessions.end())
            return false;
        // Only the outgoing snapshot contains world previews. Mixing them with
        // retail stock lets the client select a real item with the same entry.
        if (it->second.Source == WorldMode::Service && !CanEdit(p, p.GetPosition()))
            return false;
        Stock stock = CollectStock(p, it->second);
        SendCatalog(p, it->second, stock);
        PublishStock(p, it->second, std::move(stock), &data);
        return true;
    }

    void ReturnToStorage(uint64 owner, ObjectGuid decor, uint32 entry, uint64 issuingSerial)
    {
        if (RpsCollection::Enabled())
            return; // Finish already published the real copy or retired the service placement.
        uint64 const id = Render::Id(decor);
        if (!Store::HasReturn(owner, id, entry) || Render::DecorGuid(id, entry) != decor)
            return;
        // Verify() has already indexed this return, including a late callback
        // after logout. Never mix it into the free preview / deferred redeem.
        if (Store::IsStored(owner, id, entry))
            return;

        // A write can outlive a plot or even a logout and a new login. Only
        // plots sharing the original inventory can accept the returned GUID.
        LoginStock* inventory = nullptr;
        if (auto active = Sessions.find(owner); active != Sessions.end())
            inventory = &active->second.Inventory;
        else if (auto parked = Parked.find(owner); parked != Parked.end())
            inventory = &parked->second;
        if (!inventory || issuingSerial < inventory->FirstSession)
            return Store::Release(owner, id);

        auto& keys = inventory->Previews[entry];
        if (std::find(keys.begin(), keys.end(), decor) == keys.end())
            keys.push_back(decor);
    }

    static bool OfferedReturn(Player& p, Session const& state, ObjectGuid decor, uint32 entry)
    {
        uint64 const id = Render::Id(decor);
        auto published = state.Published.find(decor);
        return id && Render::DecorGuid(id, entry) == decor && Plot::InCatalog(entry)
            && published != state.Published.end() && !published->second.Placed
            && Store::IsStored(p.GetGUID().GetCounter(), id, entry) && !Store::Pending(id);
    }

    bool TakeForCommand(Player& p, uint32 entry, uint64 storedId, ObjectGuid& decor)
    {
        if (!entry || !Active(p) || Editing(p) || !CanEdit(p, p.GetPosition()))
            return false;
        Session& state = Sessions.at(p.GetGUID().GetCounter());
        if (state.Source == WorldMode::Personal)
        {
            for (auto const& [key, guid] : state.Copies)
            {
                if ((storedId && key != storedId) || Plot::OriginalDecor(uint32(guid.GetRawValue(1))) != entry
                    || (!storedId && state.Shelf.at(guid).Dyes != Dyes::Slots{})
                    || !Store::MatchesOffer(p.GetGUID().GetCounter(), Render::Id(guid), key))
                    continue;
                decor = guid;
                return Consume(state.Inventory.Previews, decor, entry);
            }
            return false;
        }
        if (storedId)
        {
            decor = Render::DecorGuid(storedId, entry);
            return OfferedReturn(p, state, decor, entry);
        }
        auto offer = state.Inventory.Previews.find(entry);
        if (offer == state.Inventory.Previews.end())
        {
            // A service model can outlive the search page that offered it. A
            // command needs one reservation, not a new page in the editor.
            if (state.Source == WorldMode::Service && Models::Enabled() && Models::IsReserved(entry)
                && Models::IsModel(entry))
            {
                uint64 const id = Store::Offer(p, entry, 0);
                if (!id)
                    return false;
                decor = Render::DecorGuid(id, entry);
                if (!decor.IsEmpty())
                {
                    Models::Send(*p.GetSession(), std::span<uint32 const>(&entry, 1));
                    return true;
                }
                Store::Release(p.GetGUID().GetCounter(), id);
            }
            return false;
        }
        // Even when persistence is disabled, never spend a tinted return
        // implicitly. An unlimited, unpainted preview may still be available.
        auto const& keys = offer->second;
        auto key = std::find_if(keys.rbegin(), keys.rend(), [&](ObjectGuid guid)
        {
            return Store::ReturnedDyes(p.GetGUID().GetCounter(), Render::Id(guid)) == Dyes::Slots{};
        });
        if (key == keys.rend())
            return false;
        decor = *key;
        return Consume(state.Inventory.Previews, decor, entry);
    }

    void CancelCommandOffer(Player& p, ObjectGuid decor, uint32 entry)
    {
        uint64 const owner = p.GetGUID().GetCounter();
        uint64 const id = Render::Id(decor);
        if (Store::HasReturn(owner, id, entry))
            ReturnToStorage(owner, decor, entry, SessionId(p));
        else
            Store::Release(owner, id);
        RefreshStorage(p);
    }

    bool TakePending(Player& p, ObjectGuid decor, uint32& entry)
    {
        if (!Editing(p) || !CanEdit(p, p.GetPosition()))
            return false;
        auto& state = Sessions.at(p.GetGUID().GetCounter());
        entry = Plot::OriginalDecor(uint32(decor.GetRawValue(1)));
        if (OfferedReturn(p, state, decor, entry))
            return true;
        auto& offers = state.Inventory.Previews;
        if (Consume(offers, decor, entry))
            return true;
        auto offer = offers.find(Plot::OriginalDecor(uint32(decor.GetRawValue(1))));
        TC_LOG_DEBUG("housing", "RPS world decor: {} stale offer {} expected {} session {}", p.GetGUID().ToString(),
            decor.ToString(), offer != offers.end() ? offer->second.back().ToString() : "none", SessionId(p));
        return false;
    }

    bool Redeem(Player& p, uint32 entry, uint32 token)
    {
        if (!Active(p))
            return false;
        Packets::HousingRedeemDeferredDecorResponse response;
        response.SequenceIndex = token;
        response.Result = HOUSING_RESULT_DECOR_NOT_FOUND_IN_STORAGE;
        Session& state = Sessions.at(p.GetGUID().GetCounter());
        if (state.Source == WorldMode::Personal && state.StockVersion != Collection::Version(p.GetSession()->GetBattlenetAccountId()))
            RefreshStorage(p);
        auto const& offers = state.Inventory.Previews;
        if (auto it = offers.find(Plot::OriginalDecor(entry)); it != offers.end() && CanEdit(p, p.GetPosition()))
        {
            // REDEEM carries only an entry. A dyed personal copy requires an
            // explicit GUID in PLACE, which also consumes the offer.
            for (auto key = it->second.rbegin(); key != it->second.rend(); ++key)
            {
                if (state.Source == WorldMode::Personal)
                {
                    auto const published = state.Published.find(*key);
                    auto const shelf = state.Shelf.find(*key);
                    if (published == state.Published.end() || published->second != StockEntry{}
                        || shelf == state.Shelf.end() || shelf->second != StockEntry{})
                        continue;

                    Store::Record copy;
                    copy.Id = Render::Id(*key);
                    copy.Owner = p.GetGUID().GetCounter();
                    copy.BnetAccountId = p.GetSession()->GetBattlenetAccountId();
                    copy.Entry = it->first;
                    if (!Collection::ResolveOffer(copy) || copy.Service || copy.Dyes != Dyes::Slots{})
                        continue;
                }
                response.Result = HOUSING_RESULT_SUCCESS;
                response.DecorGuid = *key;
                break;
            }
        }
        p.GetSession()->SendPacket(response.Write());
        return true;
    }

    bool Storage(Player& p, ObjectGuid requested)
    {
        if (!Active(p))
            return false;
        Packets::HousingDecorRequestStorageResponse ack;
        ack.BNetAccountGuid = p.GetSession()->GetBattlenetAccountGUID();
        bool ok = CanEdit(p, p.GetPosition()) && (requested.IsEmpty() || requested == Render::HouseGuid(p.GetGUID().GetCounter()));
        ack.ResultCode = ok ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_HOUSE_NOT_FOUND;
        if (ok)
        {
            RefreshStorage(p, false);
            SendStorage(p);
            // The account fragment is already present. Read it now instead
            // of waiting for another storage update after this response.
            ack.Flags = 0;
        }
        p.GetSession()->SendPacket(ack.Write());
        return true;
    }

    bool SetEditor(Player& p, bool active)
    {
        if (!Active(p) || Editing(p) == active || !p.m_playerHouseInfoComponentData.has_value())
            return false;
        if (active && (!CanEdit(p, p.GetPosition()) || p.HasUnitFlag(UNIT_FLAG_PACIFIED)
            || p.HasUnitFlag2(UNIT_FLAG2_NO_ACTIONS) || p.IsSilenced(SPELL_SCHOOL_MASK_ALL)))
            return false;
        Session& state = Sessions.at(p.GetGUID().GetCounter());
        if (!active)
        {
            state.Models.Query.reset();
            state.Models.Pending.clear();
            Render::EndPreview(p);
        }
        if (active && ++NextEditorEpoch == 0)
            ++NextEditorEpoch;
        state.Editor = active;
        state.Selected.reset();
        state.Corrections.clear();
        state.EditorEpoch = active ? NextEditorEpoch : 0;
        state.SelectedSupport = 0;
        state.Ticket = 0;
        state.GestureSeq = 0;
        state.PendingGesture = 0;
        state.GestureDeadline.reset();
        state.Mode = HOUSING_EDITOR_MODE_NONE;
        p.SetHousingEditorModeUpdateField(active ? HOUSE_EDITING_CONTEXT_DECOR : HOUSE_EDITING_CONTEXT_NONE);
        return true;
    }

    void RequestEditor(Player& p)
    {
        ChatHandler chat(p.GetSession());
        if (!Enabled || !Plot::ClientMap(p.GetMapId()))
            return chat.SendSysMessage("Для этой карты нет технического района. Проверьте конфигурацию мирового декора.");
        if (!Store::Writable())
            return chat.SendSysMessage("Мировой декор доступен только для просмотра. Администратору нужно проверить журнал housing.");
        if (!View::Ready(p))
            return chat.SendSysMessage("Технический район не подключён. После изменения прав зайдите в игру заново.");
        if (!Allowed(p))
            return chat.SendSysMessage("Включите .worldsettings в открытом мире, вне боя и транспорта, с правом редактирования фазы.");
        if (!Active(p))
            return Start(p);
        if (!CanEdit(p, p.GetPosition()))
            return chat.SendSysMessage("Изменились границы или фаза. Заново включите .worldsettings.");
        Plot::SendMirror(p);
        Storage(p, CurrentHouse(p.GetGUID().GetCounter()));
        Status(p);
        chat.SendSysMessage("Данные участка обновлены. Открыть редактор — /nnplot.");
    }

    void Start(Player& p)
    {
        if (!Enabled || Active(p) || !View::Ready(p))
            return;
        if (!Store::Writable())
            return ChatHandler(p.GetSession()).SendSysMessage("Изменения мирового декора временно отключены. Обратитесь к администратору.");
        if (!Allowed(p) || !p.m_playerHouseInfoComponentData.has_value()
            || !p.GetSession()->HasHousingPlayerHouseEntity() || !(*p.m_playerHouseInfoComponentData->CurrentHouse).IsEmpty())
        {
            if (p.IsInWorld() && p.GetSession() && !p.GetActivePropertyId())
                ChatHandler(p.GetSession()).SendSysMessage("Участок декора не создан. Включите настройку мира на земле, вне боя, в открытом мире с правом редактирования фазы.");
            return;
        }
        auto* session = p.GetSession();
        auto& entity = session->GetHousingPlayerHouseEntity();
        uint64 owner = p.GetGUID().GetCounter();
        ObjectGuid house = Housing::MakeHouseGuid(Plot::Profile(p.GetMapId()), session->GetBattlenetAccountId());
        // The private room and all its children share one axis-aligned frame.
        Position origin = p.GetPosition();
        origin.SetOrientation(0.0f);
        Sessions.emplace(owner, Session{ ++NextSerial, p.GetMapId(), origin,
            sRoleplayPhaseMgr.GetPlayerContext(owner, p.GetMapId()), entity.GetGUID(), house });
        Sessions.at(owner).Source = RpsCollection::ResolveWorldMode(p);
        if (!Plot::Spawn(p, origin))
        {
            Sessions.erase(owner);
            TC_LOG_ERROR("housing", "RPS world plot: failed to create private objects for {} map {}", owner, p.GetMapId());
            ChatHandler(session).SendSysMessage("Сервер не смог создать участок декора. Сообщите ГМ номер карты.");
            return;
        }
        if (auto stock = Parked.extract(owner); !stock.empty())
            Sessions.at(owner).Inventory = std::move(stock.mapped());
        Plot::SendMirror(p);
        auto houses = p.m_values.ModifyValue(&Player::m_playerHouseInfoComponentData, 0)
            .ModifyValue(&UF::PlayerHouseInfoComponentData::Houses);
        auto& mirror = UF::AddDynamicUpdateFieldValue(houses);
        mirror.HouseGUID = house;
        mirror.NeighborhoodGUID = Plot::NeighborhoodGuid(p);
        mirror.Level = 1;
        mirror.MapID = Plot::ClientMap(p.GetMapId());
        mirror.PlotID = Plot::MovingIndex;
        mirror.Favor = 0;
        // CurrentHouse is resolved through the account's Housing/3 object.
        // Publish that object first. SendUpdateToPlayer does not build masks.
        Storage(p, house);
        p.SetCurrentHouse(house);
        p.BuildUpdateChangesMask();
        p.SendUpdateToPlayer(&p);
        Packets::HousingGetCurrentHouseInfoResponse current;
        current.House = { house, p.GetGUID(), Plot::NeighborhoodGuid(p), Plot::MovingIndex };
        current.Result = HOUSING_RESULT_SUCCESS;
        session->SendPacket(current.Write());
        Plot::Enter(p);
        Status(p);
        Render::RefreshOwner(owner);
        TC_LOG_INFO("housing", "RPS world view: {} district {} house {} moving plot {} on client map {}",
            p.GetGUID().ToString(), Plot::NeighborhoodGuid(p).ToString(), house.ToString(), Plot::MovingIndex, Plot::ClientMap(p.GetMapId()));
        auto const& state = Sessions.at(owner);
        if (state.Source == WorldMode::Personal)
            ChatHandler(session).PSendSysMessage("Открыт личный склад Battle.net. Свободных экземпляров %u. Список — /nnplot stock. Редактор — /nnplot.",
                uint32(state.Shelf.size()));
        else if (state.Source == WorldMode::Service)
        {
            ChatHandler(session).SendSysMessage("Открыта служебная библиотека ГМ. Удалённый декор не зачисляется на склад. Редактор — /nnplot.");
            if (Models::Enabled())
                ChatHandler(session).SendSysMessage("Для поиска моделей GO введите от 3 символов на вкладке «Склад», например 6hu_.");
        }
        else
            ChatHandler(session).PSendSysMessage("Личный участок создан. От центра по %u м в каждую сторону. Моделей в каталоге %u. Редактор — /nnplot, проверка — /nnplot status.",
                uint32(Plot::HalfSize), uint32(state.Inventory.Previews.size()));
        TC_LOG_INFO("housing", "RPS world plot: owner {} map {} center {} offers {}", owner,
            p.GetMapId(), p.GetPosition().ToString(), Sessions.at(owner).Inventory.Previews.size());
    }

    void TrackSelection(Player const& p, ObjectGuid decor, bool locked, bool replyBit)
    {
        auto it = Sessions.find(p.GetGUID().GetCounter());
        if (it == Sessions.end() || !it->second.Editor || !it->second.EditorEpoch)
            return;
        Session& state = it->second;
        if (locked && !decor.IsEmpty())
            state.Selected = Session::EditorSelection{ decor, state.Serial, state.EditorEpoch, replyBit };
        else if (decor.IsEmpty() || (state.Selected && state.Selected->Guid == decor))
            state.Selected.reset();
    }

    static void ReleaseEditorSelection(Player& p, Session& state)
    {
        // A forced exit bypasses Escape. Release exactly the acknowledged
        // selection while its mesh and the old house are still on the client.
        auto selected = std::exchange(state.Selected, std::nullopt);
        if (!selected || !state.Editor || !state.EditorEpoch || selected->Serial != state.Serial
            || selected->Epoch != state.EditorEpoch || !p.GetSession() || p.GetSession()->PlayerLogout()
            || !p.IsInWorld() || p.IsBeingTeleported() || p.GetActivePropertyId() || p.GetMapId() != state.Map
            || !p.m_playerHouseInfoComponentData.has_value() || *p.m_playerHouseInfoComponentData->CurrentHouse != state.House
            || *p.m_playerHouseInfoComponentData->EditorMode != HOUSE_EDITING_CONTEXT_DECOR)
            return;

        // A release grants no permission to edit or write, even if the
        // settings aura is still present or a MOVE is pending.
        uint64 const id = Render::Id(selected->Guid);
        auto const* row = id ? Store::Lookup(id) : nullptr;
        if (!row || row->GameObjectEntry || row->Owner != p.GetGUID().GetCounter() || row->Map != state.Map
            || Render::DecorGuid(id, row->Entry) != selected->Guid || !Render::VisibleTo(p, *row))
            return;

        // Give the matching world palette a chance to cancel its local colour
        // preview before the native client loses the selection. This is a
        // one-way hint. Never depend on an add-on reply to release the lock.
        SendPlotMessage(p, Trinity::StringFormat("Y|{}|{}", state.Serial, state.EditorEpoch));
        Packets::HousingDecorLockResponse release;
        release.PlayerGuid = p.GetGUID();
        release.DecorGuid = selected->Guid;
        release.Result = HOUSING_RESULT_SUCCESS;
        release.Locked = false;
        release.Field_17 = selected->ReplyBit;
        p.GetSession()->SendPacket(release.Write());
        TC_LOG_DEBUG("housing", "RPS world decor: forced unselect object {} session {} epoch {}", id, state.Serial, state.EditorEpoch);
    }

    void Stop(Player& p)
    {
        uint64 owner = p.GetGUID().GetCounter();
        auto it = Sessions.find(owner);
        if (it == Sessions.end())
            return;
        ReleaseEditorSelection(p, it->second);
        RpsCollection::GoEdit::Close(p);
        if (it->second.Editor)
            Render::EndPreview(p);
        Session state = std::move(it->second);
        auto* session = p.GetSession();
        ObjectGuid house = state.House;
        if (state.Editor)
            session->ForceExitHousingEditorModes(house);
        if (p.IsInWorld() && !session->PlayerLogout())
        {
            SendCount(p, nullptr, true);
            if (!p.IsBeingTeleported() || !SyncStockEnabled(state))
                PublishStock(p, state, {}, nullptr);
        }
        if (state.Source == WorldMode::Legacy)
            Parked.emplace(owner, std::move(state.Inventory));
        else
            Release(owner, state.Inventory.Previews);
        Sessions.erase(it);
        // Remove the owner's attached decor before destroying its room.
        Render::RefreshOwner(owner);
        Plot::Despawn(p);
        if (p.m_playerHouseInfoComponentData.has_value())
        {
            auto const& mirrors = p.m_playerHouseInfoComponentData->Houses;
            for (size_t i = 0; i < mirrors.size(); ++i)
                if (mirrors[i].HouseGUID == house)
                {
                    auto houses = p.m_values.ModifyValue(&Player::m_playerHouseInfoComponentData, 0)
                        .ModifyValue(&UF::PlayerHouseInfoComponentData::Houses);
                    UF::RemoveDynamicUpdateFieldValue(houses, i);
                    break;
                }
            if (*p.m_playerHouseInfoComponentData->CurrentHouse == house)
                session->ClearHousingHouseContext(house);
        }
        if (p.m_clientGUIDs.erase(house))
        {
            UpdateData updates(state.Map);
            updates.AddOutOfRangeGUID(house);
            WorldPacket packet;
            updates.BuildPacket(&packet);
            p.SendDirectMessage(&packet);
        }
        auto& entity = session->GetHousingPlayerHouseEntity();
        if (entity.GetGUID() == house)
        {
            if (Housing* ordinary = p.GetHousing())
            {
                ordinary->SyncUpdateFields();
                ordinary->PopulateCatalogStorageEntries();
            }
            else
            {
                entity.SetGuid(state.PreviousEntity);
                entity.SetEntityGUID(ObjectGuid::Empty);
                entity.SetBnetAccount(ObjectGuid::Empty);
                entity.SetPlotIndex(INVALID_PLOT_INDEX);
                entity.SetCosmeticOwner(ObjectGuid::Empty);
                entity.SetLevel(0);
                entity.SetFavor(0);
                entity.SetBudgets(0, 0, 0, 0);
            }
        }
        if (p.IsInWorld() && !session->PlayerLogout() && !p.IsBeingTeleported())
        {
            SendStorage(p);
            if (state.RetryStock)
                RetryAfterStop(p, state);
            if (View::Ready(p))
                Plot::SendMirror(p);
        }
        if (!state.Published.empty() || !state.DeferredDeletes.empty())
            DeferClose(p, state);
        TC_LOG_INFO("housing", "RPS world plot closed for {}", owner);
    }

    void Logout(Player& p)
    {
        RpsCollection::Trade::Logout(p);
        Stop(p);
        PendingRemovals.erase(p.GetGUID());
        ClosingKeys.erase(p.GetGUID());
        uint64 const owner = p.GetGUID().GetCounter();
        if (auto stock = Parked.extract(owner); !stock.empty())
            Release(owner, stock.mapped().Previews);
    }

    void InvalidateOwner(uint64 guid)
    {
        if (Player* p = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid)); p && Active(*p))
        {
            Stop(*p);
            GameObjectSettingsAdapter::SetModeActive(p, false);
        }
    }

    bool Selectable(Player const& player, Store::Record const& row)
    {
        if (!GameObjectSettingsAdapter::AcceptDecor(player, row.Entry))
            return false;
        if (player.CanInspectWorldObjects())
            return true;
        // The library grants access only to the owner's live service placements.
        // CanUsePlacement is permissive in legacy mode.
        return row.Owner == player.GetGUID().GetCounter()
            && (!row.Service || (RpsCollection::Enabled() && Store::CanUsePlacement(player, row)));
    }

    void ResetPickList(Player const& player)
    {
        if (auto it = Sessions.find(player.GetGUID().GetCounter()); it != Sessions.end())
            it->second.Pickable.clear();
    }

    // Hover hints are scoped to this viewer. A click always revalidates the live row.
    void PublishPickList(Player& player, std::unordered_set<uint64> current)
    {
        auto it = Sessions.find(player.GetGUID().GetCounter());
        if (it == Sessions.end())
            return;
        auto& previous = it->second.Pickable;
        auto sendDelta = [&](char op, auto const& from, auto const& exclude)
        {
            std::string prefix = std::string("PICK|") + op + "|";
            std::string body = prefix;
            for (uint64 id : from)
                if (!exclude.contains(id))
                {
                    if (body.size() > 215)
                    {
                        SendPlotMessage(player, body);
                        body = prefix;
                    }
                    if (body.size() > prefix.size())
                        body += ',';
                    body += std::to_string(id);
                }
            if (body.size() > prefix.size())
                SendPlotMessage(player, body);
        };
        sendDelta('-', previous, current);
        sendDelta('+', current, previous);
        previous.swap(current);
    }

    void Update(uint32 diff)
    {
        RpsCollection::BindWorldThread();
        Dyes::Recovery::Update();
        RpsCollection::NativeDyes::Update();
        // A loaded store can have callbacks even when the plot is unavailable.
        if (Store::Ready())
            Store::Update();
        RpsCollection::Home::Update();
        RpsCollection::Trade::Update();
        if (RpsCollection::GuestMoveEnabled())
            RpsCollection::Guest::Update();
        if (RpsCollection::GuestEditorEnabled())
            RpsCollection::GuestEditor::Update();
        if (RpsCollection::HousingCatalogEnabled())
            RpsCollection::Catalog::Update();
        RpsCollection::GoEdit::Update();
        if (!Enabled)
            return;
        FlushClosedPlots();
        Render::Update(diff);
        for (auto it = Sessions.begin(); it != Sessions.end();)
        {
            auto here = it++;
            auto* p = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(here->first));
            if (!p)
            {
                Plot::Forget(here->first);
                Release(here->first, here->second.Inventory.Previews);
                Sessions.erase(here);
            }
            else if (p->IsBeingTeleportedNear())
            {
                if (here->second.GestureDeadline)
                    FinishGesture(*p, here->second.SelectedSupport);
            }
            else if (!CanEdit(*p, p->GetPosition()))
                GameObjectSettingsAdapter::SetModeActive(p, false);
            else if (p->IsInWorld() && p->GetSession())
            {
                Session& state = here->second;
                if (state.Models.Query)
                    RunSearch(*p, state);
                if (state.RefreshAfterTeleport || (state.RetryStock && p->HaveAtClient(&p->GetSession()->GetBattlenetAccount()))
                    || (state.Source == WorldMode::Personal
                    && state.StockVersion != Collection::Version(p->GetSession()->GetBattlenetAccountId())))
                    RefreshStorage(*p);
                else if (!state.CatalogPages.empty())
                    SendCatalogPages(*p, state);
                if (state.SelectedSupport && (!OwnsSupport(here->first, state) || !AcceptsMode(state) || !PreviewEnabled()))
                    ReleaseSupport(*p);
                else if (state.GestureDeadline && Clock::now() >= *state.GestureDeadline)
                    FinishGesture(*p, state.SelectedSupport);
                std::erase_if(state.Corrections, [&](auto const& entry)
                {
                    return CorrectionDone(*p, state, entry.first, entry.second);
                });
                SendCount(*p, &state, false);
            }
        }
    }
}
