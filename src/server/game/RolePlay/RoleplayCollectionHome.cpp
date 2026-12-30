#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionGuestAccess.h"
#include "GameTime.h"
#include "HousingPackets.h"
#include "RoleplayCollectionHomeAccess.h"
#include "RoleplayCollectionHomeScene.h"
#include "RoleplayCollectionHomeWrite.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayProperty.h"
#include "RoleplayWorldDecor.h"
#include "Random.h"
#include "StringFormat.h"
#include "AsyncCallbackProcessor.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <map>
#include <optional>
#include <set>
#include <shared_mutex>
#include <utility>

namespace RpsCollection::Home
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        // Only this small index is visible to MAP. A pending removal must still
        // block transfer and a pending placement must already protect its room.
        std::shared_mutex IndexMutex;
        std::map<uint64, std::set<uint64>> Objects;
        std::map<uint64, uint64> Reservations;
        bool Loaded = false;

        struct Removal
        {
            std::string Marker;
            Clock::time_point Deadline{};
        };

        // A UI reload can restore the old placement GUID even minutes later.
        // Keep only verified deletions, bounded per login and property visit.
        struct RetiredKey
        {
            ObjectGuid Guid;
            bool Retried = false;
        };
        struct RetiredVisit
        {
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            Scope Location;
            uint32 Instance;
            std::deque<RetiredKey> Keys;

            bool Matches(Player& player) const
            {
                auto const* visit = player.GetPropertyVisit();
                return visit && Login.lock().get() == &player && !player.IsBeingTeleported()
                    && Instance == player.GetInstanceId() && Location.Scene == player.GetActivePropertyId()
                    && Location.UnitId == visit->UnitId && Location.Generation == visit->Generation;
            }
        };
        std::map<ObjectGuid, RetiredVisit> Retired;

        RetiredVisit* CurrentRetired(Player& player)
        {
            if (!IsWorldThread() || Retired.empty() || !HousingCatalogEnabled()
                || !sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true))
                return nullptr;
            auto it = Retired.find(player.GetGUID());
            return it != Retired.end() && it->second.Matches(player) ? &it->second : nullptr;
        }

        struct Write
        {
            ObjectGuid ActorGuid;
            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            Item Before;
            HomeScene::Change Scene;
            uint64 Nonce;
            Callback Done;
            std::shared_ptr<RpsProperty::SceneWrite> Guard;
            bool NativePacket = false;
            Clock::time_point Retry = Clock::time_point::max();
            bool Warned = false;
            bool Acknowledged = false;
            bool DyeSettled = false;
            std::optional<Removal> Waiting = {};
        };

        std::map<uint64, Write> Writes;
        AsyncCallbackProcessor<TransactionCallback> Commits;
        QueryCallbackProcessor Checks;

        bool Refuse(std::string& error, char const* message)
        {
            error = message;
            return false;
        }

        Housing* Access(Player& player, Scope& location, std::string& error)
        {
            if (!HomeAccess::Resolve(player, location, error))
                return nullptr;
            Housing* house = player.GetHousingByPropertyId(location.Scene);
            if (!Loaded || !RpsWorldDecor::Store::Writable() || !house || player.GetHousing() != house)
                error = "Склад недоступен. Проверьте загрузку дома и коллекции.";
            else if (Pending(location.Scene))
                error = "Сохраняется предыдущее изменение дома.";
            else
                return house;
            return nullptr;
        }

        void Finish(uint64 property, bool applied)
        {
            Write& pending = Writes.at(property);
            // Both the INSTANCE mesh destroy and the REALM native response
            // can affect the old storage key. Send them before the marker,
            // including the destroy for a command return. Keep the reservation
            // until the first Deleted and fresh offer. No SQL is in flight.
            if (applied && !pending.Waiting && pending.Scene.Op == HomeScene::Operation::Remove
                && HousingCatalogEnabled()
                && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.StockSync", false, true))
            {
                Player* owner = ObjectAccessor::FindConnectedPlayer(pending.Scene.OwnerGuid);
                Housing* house = owner ? owner->GetHousingByPropertyId(property) : nullptr;
                if (house && pending.Login.lock().get() == owner && HomeScene::HideRemoval(*owner, *house, pending.Scene))
                {
                    pending.Waiting.emplace();
                    if (pending.NativePacket && pending.Done)
                        std::exchange(pending.Done, {})(true);
                    else
                        RemovalReplied(*owner, pending.Scene.Decor.Guid);
                    // A stale native request sends neither reply nor marker.
                    if (!pending.Waiting->Marker.empty())
                        return;
                    pending.Waiting.reset();
                }
            }
            Write write = std::move(pending);
            Writes.erase(property);
            World::Finish({ write.Before.Key }, applied);
            bool published = applied;
            if (applied)
            {
                // Native PLACE expects the receipt before the mesh CREATE packet.
                // Only the original session can receive this acknowledgement.
                if (write.NativePacket && write.Scene.Op == HomeScene::Operation::Place && write.Done)
                {
                    write.Done(true);
                    write.Done = {};
                }
                Player* owner = ObjectAccessor::FindConnectedPlayer(write.Scene.OwnerGuid);
                if (Housing* house = owner ? owner->GetHousingByPropertyId(property) : nullptr)
                {
                    published = HomeScene::Publish(*owner, *house, write.Scene);
                    if (published && write.Waiting && write.Before.Placed && write.Login.lock().get() == owner)
                    {
                        RetiredVisit visit{ write.Login, write.Before.Placed->Location, write.Scene.InstanceId, {} };
                        if (visit.Matches(*owner))
                        {
                            auto& history = Retired.try_emplace(owner->GetGUID(), std::move(visit)).first->second;
                            if (!history.Matches(*owner))
                                history = std::move(visit);
                            if (history.Keys.size() >= 256)
                                history.Keys.pop_front();
                            history.Keys.push_back({ write.Scene.Decor.Guid });
                        }
                    }
                    if (!published)
                        TC_LOG_ERROR("housing", "Collection item {} saved in property {}. Scene needs a reload", write.Before.Key, property);
                }
                else
                    HomeScene::PublishAbsent(write.Scene);
            }
            {
                std::unique_lock lock(IndexMutex);
                if (applied)
                {
                    if (write.Scene.Op == HomeScene::Operation::Remove)
                    {
                        if (auto it = Objects.find(property); it != Objects.end() && it->second.erase(write.Scene.DecorId)
                            && it->second.empty())
                            Objects.erase(it);
                    }
                    else
                        Objects[property].insert(write.Scene.DecorId);
                }
                Reservations.erase(property);
            }
            write.Guard.reset();
            if (HousingCatalogEnabled())
                if (Player* owner = ObjectAccessor::FindConnectedPlayer(write.Scene.OwnerGuid);
                    owner && owner->GetHousing() && owner->GetHousing() == owner->GetHousingByPropertyId(property))
                    Catalog::Refresh(*owner);
            if (write.Done)
                // A failed visual refresh after a durable dye write is never a refund.
                write.Done(write.Scene.Op == HomeScene::Operation::Dye ? applied : published);
        }

        // A dropped acknowledgement is not proof of rollback. Read the receipt,
        // placement and physical house row together on the primary. Retain the
        // reservation when the outcome is ambiguous. Never replay a debit.
        void Verify(uint64 property)
        {
            Write& write = Writes.at(property);
            write.Retry = Clock::time_point::max();
            if (write.Scene.Op == HomeScene::Operation::Dye && !write.Acknowledged && !write.DyeSettled)
            {
                // MariaDB may ignore FOR UPDATE in an autocommit query.
                // Wait in an explicit worker transaction before compensating.
                auto fence = CharacterDatabase.BeginTransaction();
                fence->RequireSession();
                fence->PAppend("DO (SELECT revision FROM rps_collection_item WHERE itemId={} FOR UPDATE)", write.Before.Key);
                Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(fence)).AfterComplete([property](bool settled)
                {
                    if (!settled)
                    {
                        Writes.at(property).Retry = Clock::now() + std::chrono::seconds(2);
                        return;
                    }
                    Writes.at(property).DyeSettled = true;
                    Verify(property);
                });
                return;
            }
            std::string sql = Trinity::StringFormat(
                "SELECT i.revision,i.state,CAST(r.result AS CHAR) AS receipt,p.scopeId,p.objectId,"
                "IF(d.sourceValue IS NULL OR (i.dye0=d.dyeSlot0 AND i.dye1=d.dyeSlot1 AND i.dye2=d.dyeSlot2),"
                "d.sourceValue,'mismatch') AS sourceValue "
                "FROM rps_collection_item i LEFT JOIN rps_collection_receipt r ON r.actorGuid={} AND r.requestId={} "
                "LEFT JOIN rps_collection_placement p ON p.itemId=i.itemId "
                "LEFT JOIN rps_property_decor d ON d.propertyId={} AND d.id={} "
                "WHERE i.itemId={} AND i.bnetAccountId={} FOR UPDATE",
                write.ActorGuid.GetCounter(), write.Nonce, property, write.Scene.DecorId, write.Before.Key, write.Before.Account);
            Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([property](QueryResult result)
            {
                Write& pending = Writes.at(property);
                if (result)
                {
                    Field const* row = result->Fetch();
                    auto const& old = pending.Before;
                    bool const removed = pending.Scene.Op == HomeScene::Operation::Remove;
                    bool const present = !row[3].IsNull() && row[3].GetUInt64() == property
                        && row[4].GetUInt64() == pending.Scene.DecorId && !row[5].IsNull()
                        && row[5].GetStringView() == HomeScene::Source;
                    bool const absent = row[3].IsNull() && row[5].IsNull();
                    if ((removed ? absent : present) && row[0].GetUInt64() == old.Revision + 1
                        && row[1].GetUInt8() == uint8(removed ? State::Stored : State::Placed) && !row[2].IsNull()
                        && row[2].GetStringView() == Trinity::StringFormat("ok:{}:{}:{}", old.Key, old.Revision + 1, pending.Scene.DecorId))
                        return Finish(property, true);
                    if (!pending.Acknowledged && row[2].IsNull() && row[0].GetUInt64() == old.Revision && row[1].GetUInt8() == uint8(old.Status)
                        && (old.Placed ? present : row[3].IsNull()))
                        return Finish(property, false);
                }
                if (!pending.Warned)
                    TC_LOG_ERROR("housing", "Unconfirmed collection write {} in property {} for item {}, keeping reservation",
                        pending.Nonce, property, pending.Before.Key);
                pending.Warned = true;
                pending.Retry = Clock::now() + std::chrono::seconds(5);
            }));
        }

        struct Submission
        {
            bool NativePacket = false;
            Grant const* Permission = nullptr;
            uint64 Revision = 0;
            DyePayment const* Charge = nullptr;
        };

        bool Submit(Player& player, Housing const& house, Scope const& location, Item const& item, HomeScene::Change const& scene,
            Callback done, std::string& error, Submission options = {})
        {
            auto const& decor = scene.Decor;
            Actor actor;
            actor.Character = player.GetGUID().GetCounter();
            actor.Account = player.GetSession()->GetBattlenetAccountId();
            actor.CanBuild = actor.CanDecorateHouse = true;
            bool const delegated = options.Permission != nullptr;
            bool const dye = scene.Op == HomeScene::Operation::Dye;
            if (dye != bool(options.Charge) || (dye && (delegated || !*options.Charge || !item.Placed
                || item.Placed->Placer != actor.Character || item.Placed->Location != location
                || scene.OwnerGuid != player.GetGUID() || scene.ChangedRoom)))
                return Refuse(error, "Окраска доступна только владельцу установленной вещи.");
            if (delegated && (!options.Revision || scene.Op != HomeScene::Operation::Move || !item.Placed
                || scene.OwnerGuid.GetCounter() != item.Placed->Placer || actor.Character == item.Placed->Placer))
                return Refuse(error, "Разрешение не относится к этой вещи.");
            if (scene.PropertyId != location.Scene || !scene.DecorId || item.Decor != decor.DecorEntryId
                || item.Colors != (dye ? scene.PreviousDyes : decor.DyeSlots) || decor.SourceValue != HomeScene::Source
                || (!delegated && item.Account != actor.Account) || (item.Placed && item.Placed->Object != scene.DecorId)
                || World::Inventory().Pending(item.Key) || Pending(location.Scene))
                return Refuse(error, "Экземпляр недоступен. Проверьте список вещей в доме.");

            Request request;
            request.Op = scene.Op == HomeScene::Operation::Place ? Action::Place :
                (scene.Op == HomeScene::Operation::Move || dye ? Action::Move : Action::Return);
            request.Location = location;
            request.ExpectedRevision = item.Revision;
            request.ScopeAllowed = request.Capacity = true; // validated scene budget, return reuses an existing copy
            request.NewObject = scene.DecorId;
            request.Destination = { decor.PosX, decor.PosY, decor.PosZ };
            if (delegated)
            {
                request.ExistingGrant = *options.Permission;
                request.Now = GameTime::GetGameTime();
            }
            Change plan = Plan(actor, item, request);
            if (!plan)
                return Refuse(error, "У вас нет права на это действие с предметом.");
            if (delegated && (item.Placed->Scale != decor.Scale || item.Placed->Rotation !=
                std::array<float, 4>{ decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW }))
                return Refuse(error, "Гостю доступен только перенос предмета.");
            if (dye)
            {
                if (item.Placed->Position != request.Destination || item.Placed->Scale != decor.Scale
                    || item.Placed->Rotation != std::array<float, 4>{ decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW })
                    return Refuse(error, "Положение предмета изменилось. Обновите список вещей.");
                if (item.Colors == decor.DyeSlots)
                {
                    if (done)
                        done(true);
                    return true;
                }
                plan.Next.Colors = decor.DyeSlots;
            }
            else if (plan.Next.Placed && !delegated)
            {
                plan.Next.Placed->Rotation = { decor.RotationX, decor.RotationY, decor.RotationZ, decor.RotationW };
                plan.Next.Placed->Scale = decor.Scale;
            }

            // Do not race a queued room snapshot or a transfer. Hold the scene
            // ticket until both persistence and publication have completed.
            auto ticket = RpsProperty::TrackWrite(location.Scene);
            if (ticket.use_count() != 1)
                return Refuse(error, "Дом ещё сохраняется. Повторите действие через несколько секунд.");
            uint64 const nonce = (uint64(rand32()) << 32) | rand32();
            auto tx = CharacterDatabase.BeginTransaction();
            tx->RequireSession();
            if (delegated)
                HomeWrite::AppendGuest(tx, item, plan.Next, actor.Character, nonce, options.Revision);
            else if (dye)
                HomeWrite::AppendDye(tx, item, plan.Next, actor.Character, nonce);
            else
                HomeWrite::Append(tx, item, plan.Next, actor.Character, nonce);
            if (!nonce || !HomeScene::Append(house, tx, scene) || !World::ReserveHome(plan.Next, item.Revision))
                return Refuse(error, "Предмет или комната изменились. Обновите список вещей.");
            {
                std::unique_lock lock(IndexMutex);
                Reservations.emplace(location.Scene, scene.DecorId);
            }
            Writes.emplace(location.Scene, Write{ player.GetGUID(), player.GetWeakPtr(), item, scene, nonce,
                std::move(done), std::move(ticket), options.NativePacket });
            if (dye)
                (*options.Charge)(tx, nonce);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(
                [property = location.Scene](bool acknowledged)
                {
                    Writes.at(property).Acknowledged = acknowledged;
                    Verify(property);
                });
            return true;
        }

        bool Take(Player& player, Housing& house, Scope const& location, ObjectGuid guid, Callback done, std::string& error,
            bool nativePacket = false)
        {
            auto const* item = World::Inventory().AtHouse(location.Scene, HomeScene::DbId(house, guid));
            HomeScene::Change scene;
            if (!item || HomeScene::Remove(player, house, guid, scene) != HOUSING_RESULT_SUCCESS)
                return Refuse(error, "Этот предмет нельзя вернуть на личный склад.");
            return Submit(player, house, location, *item, scene, std::move(done), error, { .NativePacket = nativePacket });
        }
    }

    void Initialize()
    {
        if (!RpsProperty::Enabled())
            return;

        // Protect existing scenes even after rolling back the editor flags.
        // Property support already requires these columns for the native loader.
        QueryResult rows = CharacterDatabase.Query(
            "SELECT d.propertyId,d.id FROM (SELECT 1) seed LEFT JOIN rps_property_decor d "
            "ON CAST(d.sourceValue AS BINARY)='RPS_COLLECTION'");
        if (!rows)
        {
            TC_LOG_ERROR("housing", "Cannot read collection markers. Property transfers suspended");
            return;
        }
        do
        {
            Field const* row = rows->Fetch();
            if (!row[0].IsNull())
                Objects[row[0].GetUInt64()].insert(row[1].GetUInt64());
        } while (rows->NextRow());
        Loaded = true;
    }

    bool Managed(uint64 property, uint64 object)
    {
        std::shared_lock lock(IndexMutex);
        auto const found = Objects.find(property);
        auto const pending = Reservations.find(property);
        return (found != Objects.end() && found->second.contains(object))
            || (pending != Reservations.end() && pending->second == object);
    }

    bool Pending(uint64 property)
    {
        std::shared_lock lock(IndexMutex);
        return Reservations.contains(property);
    }

    bool Occupied(uint64 property)
    {
        std::shared_lock lock(IndexMutex);
        return property && ((!Loaded && RpsProperty::Enabled()) || Objects.contains(property) || Reservations.contains(property));
    }

    bool ReserveRecovery(uint64 property, std::vector<uint64>& objects)
    {
        std::unique_lock lock(IndexMutex);
        auto it = Objects.find(property);
        // Object zero is never a placement. It reserves all objects together.
        if (!Loaded || it == Objects.end() || it->second.empty() || !Reservations.emplace(property, 0).second)
            return false;
        objects.assign(it->second.begin(), it->second.end());
        return true;
    }

    void FinishRecovery(uint64 property, bool committed)
    {
        std::unique_lock lock(IndexMutex);
        auto it = Reservations.find(property);
        if (it == Reservations.end() || it->second)
            return;
        if (committed)
            Objects.erase(property);
        Reservations.erase(it);
    }

    bool ReserveGrant(uint64 property, uint64 object)
    {
        std::unique_lock lock(IndexMutex);
        auto it = Objects.find(property);
        return Loaded && it != Objects.end() && it->second.contains(object) && Reservations.emplace(property, object).second;
    }

    void FinishGrant(uint64 property, uint64 object)
    {
        std::unique_lock lock(IndexMutex);
        auto it = Reservations.find(property);
        if (it != Reservations.end() && it->second == object)
            Reservations.erase(it);
    }

    void RemovalReplied(Player& player, ObjectGuid guid)
    {
        if (!IsWorldThread())
            return;
        auto it = Writes.find(player.GetActivePropertyId());
        if (it == Writes.end())
            return;
        Write& write = it->second;
        if (!write.Waiting || !write.Waiting->Marker.empty()
            || write.ActorGuid != player.GetGUID() || write.Scene.Decor.Guid != guid
            || write.Scene.InstanceId != player.GetInstanceId() || write.Login.lock().get() != &player)
            return;
        write.Waiting->Marker = RpsWorldDecor::SendStockMarker(player, it->first);
        write.Waiting->Deadline = Clock::now() + std::chrono::milliseconds(750);
        TC_LOG_DEBUG("housing", "RPS home stock: awaiting {} decor={} item={} native={}",
            write.Waiting->Marker, write.Scene.DecorId, write.Before.Key, write.NativePacket);
    }

    bool AcknowledgeRemoval(Player& player, std::string_view message)
    {
        if (!IsWorldThread())
            return false;
        auto it = Writes.find(player.GetActivePropertyId());
        if (it == Writes.end())
            return false;
        Write& write = it->second;
        if (!write.Waiting || write.Waiting->Marker != message || write.Waiting->Deadline <= Clock::now()
            || write.ActorGuid != player.GetGUID() || player.IsBeingTeleported()
            || write.Scene.InstanceId != player.GetInstanceId() || write.Login.lock().get() != &player)
            return false;
        auto const* visit = player.GetPropertyVisit();
        if (!visit || visit->UnitId != write.Scene.Admission.UnitId || visit->Generation != write.Scene.Admission.Generation)
            return false;
        // Only wake the existing WORLD completion. An echo cannot authorize
        // a write, identify an item or affect the outcome of the transaction.
        write.Waiting->Deadline = Clock::time_point::min();
        return true;
    }

    std::vector<ObjectGuid> RetiredFor(Player& player)
    {
        std::vector<ObjectGuid> guids;
        if (auto* visit = CurrentRetired(player))
        {
            guids.reserve(visit->Keys.size());
            for (auto const& key : visit->Keys)
                guids.push_back(key.Guid);
        }
        return guids;
    }

    bool ConsumeRetired(Player& player, ObjectGuid guid)
    {
        auto* visit = CurrentRetired(player);
        if (!visit)
            return false;
        auto it = std::ranges::find(visit->Keys, guid, &RetiredKey::Guid);
        return it != visit->Keys.end() && !std::exchange(it->Retried, true);
    }

    void Update()
    {
        static Clock::time_point nextSweep{};
        if (!Retired.empty() && Clock::now() >= nextSweep)
        {
            std::erase_if(Retired, [](auto const& row) { return row.second.Login.expired(); });
            nextSweep = Clock::now() + std::chrono::minutes(1);
        }
        if (Writes.empty())
            return;
        Commits.ProcessReadyCallbacks();
        Checks.ProcessReadyCallbacks();
        auto const now = Clock::now();
        for (auto it = Writes.begin(); it != Writes.end();)
        {
            auto const& [property, write] = *it++;
            if (write.Waiting)
            {
                if (write.Waiting->Deadline <= now || write.Login.expired())
                {
                    TC_LOG_DEBUG("housing", "RPS home stock: {} {} decor={}",
                        write.Waiting->Deadline == Clock::time_point::min() ? "echo" : "fallback",
                        write.Waiting->Marker, write.Scene.DecorId);
                    Finish(property, true);
                }
            }
            else if (write.Retry <= now)
                Verify(property);
        }
    }

    bool List(Player& player, bool placed, uint32 page, std::vector<std::string>& lines, std::string& error)
    {
        lines.clear();
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house)
            return false;
        auto const& inventory = World::Inventory();
        uint32 const account = player.GetSession()->GetBattlenetAccountId();
        std::vector<Id> keys;
        if (!placed)
            keys = inventory.Available(account);
        else
        {
            for (auto const& [guid, decor] : house->GetPlacedDecorMap())
                if (decor.SourceValue == HomeScene::Source)
                    if (auto const* item = inventory.AtHouse(location.Scene, HomeScene::DbId(*house, guid));
                        item && item->Account == account && item->Placed->Location == location
                        && item->Placed->Placer == player.GetGUID().GetCounter())
                        keys.push_back(item->Key);
            std::sort(keys.begin(), keys.end());
        }

        constexpr size_t PerPage = 15;
        size_t const pages = std::max<size_t>(1, (keys.size() + PerPage - 1) / PerPage);
        if (!page || page > pages)
            return Refuse(error, "Такой страницы нет. Начните со страницы 1.");
        lines.push_back(Trinity::StringFormat("{} — {} шт. Страница {}/{}.",
            placed ? "Личные предметы в доме" : "Свободный декор Battle.net", keys.size(), page, pages));
        size_t const first = (page - 1) * PerPage;
        for (size_t i = first; i < std::min(first + PerPage, keys.size()); ++i)
        {
            auto const& item = *inventory.Find(keys[i]);
            lines.push_back(Trinity::StringFormat("ID {} — декор {}, цвета {} / {} / {}",
                item.Key, item.Decor, item.Colors[0], item.Colors[1], item.Colors[2]));
        }
        if (!keys.empty())
            lines.emplace_back(placed ? "Вернуть на склад — /nnhome return ID" : "Поставить у ног — /nnhome place ID");
        return true;
    }

    bool Place(Player& player, uint64 key, Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house)
            return false;
        auto const* item = World::Inventory().Find(key);
        if (!item || item->Status != State::Stored || item->Account != player.GetSession()->GetBattlenetAccountId()
            || World::Inventory().Pending(key))
            return Refuse(error, "Нет такого свободного экземпляра. Проверьте /nnhome stock.");
        if (!player.GetSession()->CheckHousingDecorThrottle())
            return Refuse(error, "Слишком много действий с декором. Повторите чуть позже.");
        HomeScene::Change scene;
        auto result = HomeScene::Place(player, *house, item->Key, item->Decor, item->Colors, scene);
        if (result == HOUSING_RESULT_MAX_PLACED_DECOR_REACHED)
            return Refuse(error, "Достигнут лимит декора в доме.");
        if (result != HOUSING_RESULT_SUCCESS)
            return Refuse(error, "Здесь нельзя поставить этот декор. Проверьте модель и положение в комнате.");
        return Submit(player, *house, location, *item, scene, std::move(done), error);
    }

    bool PlaceNative(Player& player, uint64 key, WorldPackets::Housing::HousingDecorPlace const& packet,
        Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house || !HousingCatalogEnabled())
            return false;
        auto const* item = World::Inventory().Find(key);
        if (!item || item->Status != State::Stored || item->Account != player.GetSession()->GetBattlenetAccountId()
            || World::Inventory().Pending(key))
            return Refuse(error, "Этот экземпляр больше недоступен. Обновите склад.");
        HomeScene::Change scene;
        if (HomeScene::PlaceNative(player, *house, item->Decor, item->Colors, packet, scene) != HOUSING_RESULT_SUCCESS)
            return Refuse(error, "Проверьте границы комнаты и лимит декора.");
        if (Catalog::Resolve(player, *house, scene.Decor.Guid) != key)
            return Refuse(error, "Список декора изменился. Выберите предмет заново.");
        return Submit(player, *house, location, *item, scene, std::move(done), error, { .NativePacket = true });
    }

    static bool SubmitGuestMove(Player& guest, uint64 key, Grant const& grant, uint64 revision,
        WorldPackets::Housing::HousingDecorMove const* packet, Callback done, std::string& error)
    {
        Scope location;
        Housing const* house = GuestAccess::Resolve(guest, location, error);
        if (!house)
            return false;
        auto const* item = World::Inventory().Find(key);
        if (!Loaded || !RpsWorldDecor::Store::Writable() || !item || !item->Placed
            || item->Placed->Location != location || item->Account != house->GetPropertySnapshotAccount()
            || item->Placed->Placer != house->GetOwnerGuid().GetCounter() || World::Inventory().Pending(key)
            || !Managed(location.Scene, item->Placed->Object) || !revision || grant.ItemKey != key
            || grant.Character != guest.GetGUID().GetCounter() || grant.Location != location)
            return Refuse(error, "У этого персонажа нет разрешения на перенос предмета.");

        // A native request must name the exact GUID in this visitor's scene.
        // Only the command resolves a GUID from the stored object number.
        auto const& objects = house->GetPlacedDecorMap();
        auto const it = packet ? objects.find(packet->DecorGuid) : std::ranges::find_if(objects, [&](auto const& pair)
            { return HomeScene::DbId(*house, pair.first) == item->Placed->Object; });
        if (it == objects.end() || it->second.Guid != it->first || it->second.SourceValue != HomeScene::Source
            || HomeScene::DbId(*house, it->first) != item->Placed->Object)
            return Refuse(error, "Обстановка изменилась. Войдите в дом заново.");

        HomeScene::Change scene;
        auto result = packet ? HomeScene::GuestMoveNative(guest, *house, *packet, scene)
            : HomeScene::GuestMove(guest, *house, it->first, scene);
        if (result != HOUSING_RESULT_SUCCESS || scene.Decor.Guid != it->first || scene.OwnerGuid != house->GetOwnerGuid()
            || scene.MapId != location.Map || scene.Admission != RpsProperty::InstanceKey<ObjectGuid>{ location.UnitId, location.Generation, {} })
            return Refuse(error, "Не удалось перенести предмет. Проверьте комнату или войдите в дом заново.");
        return Submit(guest, *house, location, *item, scene, std::move(done), error,
            { .Permission = &grant, .Revision = revision });
    }

    bool GuestMove(Player& guest, uint64 key, Grant const& grant, uint64 revision, Callback done, std::string& error)
    {
        return SubmitGuestMove(guest, key, grant, revision, nullptr, std::move(done), error);
    }

    bool GuestMoveNative(Player& guest, uint64 key, Grant const& grant, uint64 revision,
        WorldPackets::Housing::HousingDecorMove const& packet, Callback done, std::string& error)
    {
        if (!GuestEditorEnabled())
            return Refuse(error, "Гостевой редактор сейчас недоступен.");
        return SubmitGuestMove(guest, key, grant, revision, &packet, std::move(done), error);
    }

    bool ReturnItem(Player& player, uint64 key, Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house)
            return false;
        if (!player.GetSession()->CheckHousingDecorThrottle())
            return Refuse(error, "Слишком много действий с декором. Повторите чуть позже.");
        auto const* item = World::Inventory().Find(key);
        if (item && item->Placed && item->Placed->Location == location
            && item->Placed->Placer == player.GetGUID().GetCounter())
            for (auto const& [guid, decor] : house->GetPlacedDecorMap())
                if (decor.SourceValue == HomeScene::Source && HomeScene::DbId(*house, guid) == item->Placed->Object)
                    return Take(player, *house, location, guid, std::move(done), error);
        return Refuse(error, "В доме нет такого личного предмета. Проверьте /nnhome items.");
    }

    bool Move(Player& player, ObjectGuid guid, HomeScene::Change const& next, Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house || next.Op != HomeScene::Operation::Move || next.Decor.Guid != guid)
            return false;
        auto const* item = World::Inventory().AtHouse(location.Scene, HomeScene::DbId(*house, guid));
        return item && Submit(player, *house, location, *item, next, std::move(done), error);
    }

    bool Dye(Player& player, HomeScene::Change const& next, DyePayment const& charge, Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        if (!house || next.Op != HomeScene::Operation::Dye || next.DecorId != HomeScene::DbId(*house, next.Decor.Guid))
            return false;
        auto const* item = World::Inventory().AtHouse(location.Scene, next.DecorId);
        return item && Submit(player, *house, location, *item, next, std::move(done), error, { .Charge = &charge });
    }

    bool Return(Player& player, ObjectGuid guid, Callback done, std::string& error)
    {
        Scope location;
        Housing* house = Access(player, location, error);
        return house && Take(player, *house, location, guid, std::move(done), error, true);
    }
}
