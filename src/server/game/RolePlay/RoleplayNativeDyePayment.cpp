#include "RoleplayNativeDyePayment.h"
#include "RoleplayHousingResult.h"
#include "Account.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "DBCEnums.h"
#include "HouseInteriorMap.h"
#include "Housing.h"
#include "HousingMap.h"
#include "HousingPackets.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "RoleplayCollectionHomeGuard.h"
#include "RoleplayCollectionHomeWrite.h"
#include "RoleplayDecorDyePayment.h"
#include "RoleplayDecorDyeRecovery.h"
#include "RoleplayNativeDecorStorage.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyGuestPolicy.h"
#include "RoleplayServerCollection.h"
#include "RoleplayWorldDecorLinks.h"
#include "RoleplayWorldPlotMirror.h"
#include "ScriptMgr.h"
#include "StringFormat.h"
#include "Util.h"
#include "WorldSession.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace RpsCollection::NativeDyes
{
    namespace
    {
        namespace Dyes = RpsWorldDecor::Dyes;
        using Clock = std::chrono::steady_clock;
        using Key = std::pair<bool, uint64>;
        Key Storage(Housing const& house) { return { house.GetPropertyId() != 0, house.GetNativeStorageKey() }; }

        struct Reward
        {
            uint32 Entry;
            uint8 Source;
            std::string Value;
        };

        struct Target
        {
            Target(Player& player, Housing const& house, ObjectGuid guid, bool missing)
                : Login(player.GetWeakPtr()), House(house.GetHouseGuid()), Owner(house.GetOwnerGuid()), Guid(guid),
                  MapId(player.GetMapId()), Instance(player.GetInstanceId()), Missing(missing)
            {
                if (auto const* item = house.GetPlacedDecor(guid))
                {
                    Entry = item->DecorEntryId;
                    PlacedAt = item->PlacementTime;
                }
                if (auto const* visit = player.GetPropertyVisit())
                {
                    Admission = { visit->UnitId, visit->Generation, {} };
                    Source = visit->Source;
                }
            }

            bool Expired(Clock::time_point now) const { return now >= Until || Login.expired(); }
            bool Matches(Player& player, Housing const& house, ObjectGuid guid, bool missing) const
            {
                if (Expired(Clock::now()) || Login.lock().get() != &player || Owner != house.GetOwnerGuid()
                    || House != house.GetHouseGuid() || guid != Guid || Missing != missing
                    || MapId != player.GetMapId() || Instance != player.GetInstanceId())
                    return false;
                if (auto const* item = house.GetPlacedDecor(guid); item
                    && (item->DecorEntryId != Entry || item->PlacementTime != PlacedAt))
                    return false;
                auto const* visit = player.GetPropertyVisit();
                return !house.GetPropertyId() || (visit && visit->Source == Source && visit->UnitId == Admission.UnitId
                    && visit->Generation == Admission.Generation);
            }

            decltype(std::declval<Player&>().GetWeakPtr()) Login;
            ObjectGuid House, Owner, Guid;
            uint32 MapId, Instance;
            uint32 Entry = 0;
            time_t PlacedAt = 0;
            bool Missing;
            RpsProperty::InstanceKey<ObjectGuid> Admission;
            uint64 Source = 0;
            Clock::time_point Until = Clock::time_point::max();
        };

        // External saves supply no acknowledgement here. Their weak handles
        // are only an ordering barrier. We never infer success from expiry.
        struct Gate
        {
            uint64 Reserved = 0;
            std::vector<std::weak_ptr<CharacterDatabaseTransaction::element_type>> Saves;
            bool Writing = false;
            std::vector<Reward> Rewards;
            std::map<uint32, uint32> Unconfirmed;
            std::shared_ptr<Housing> Base;
            ObjectGuid Recipient;
            std::optional<Target> Editor;

            void Settled(bool missing)
            {
                if (Editor)
                {
                    // The client may unselect just after the operation reply.
                    // A late packet never authorizes selecting or editing again.
                    Editor->Missing = missing;
                    Editor->Until = Clock::now() + std::chrono::seconds(3);
                }
            }

            bool InFlight(CharacterDatabaseTransaction const& except = {})
            {
                std::erase_if(Saves, [](auto const& tx) { return tx.expired(); });
                return std::ranges::any_of(Saves, [&](auto const& tx) { return tx.lock() != except; });
            }

            bool Saving(CharacterDatabaseTransaction const& except = {})
            {
                return Writing || !Rewards.empty() || InFlight(except);
            }
        };
        std::mutex GateLock;
        std::map<Key, Gate> Gates;
        std::set<Key> Waiting;

        struct Edit
        {
            Key StorageKey;
            ObjectGuid Actor, Owner, House;
            Housing::PlacedDecor Before;
            RpsCollection::Scope Location;
            uint32 Instance = 0, Login = 0, Attempts = 0;
            uint64 Source = 0, Id = 0, Parent = 0, Nonce = 0;
            bool Paid = false;
            Dyes::Payment Payment;
            std::shared_ptr<RpsProperty::SceneWrite> Ticket;

            char const* Table() const { return StorageKey.first ? "rps_property_decor" : "character_housing_decor"; }
            std::string Row() const
            {
                return Trinity::StringFormat("{}={} AND id={}", StorageKey.first ? "propertyId" : "ownerGuid", StorageKey.second, Id);
            }
        };
        using Job = std::shared_ptr<Edit>;
        AsyncCallbackProcessor<TransactionCallback> Commits;
        QueryCallbackProcessor Checks;
        std::multimap<Clock::time_point, Job> Retries;

        bool Reply(Player& player, ObjectGuid guid, HousingResult result)
        {
            WorldPackets::Housing::HousingDecorSystemSetDyeSlotsResponse response;
            response.DecorGuid = guid;
            response.Result = RpsHousing::WireResult(result);
            player.GetSession()->SendPacket(response.Write());
            return true;
        }

        bool Editing(Player& player, Housing const& house, ObjectGuid guid, CanEdit canEdit)
        {
            return player.GetSession() && !player.GetSession()->PlayerLogout() && player.GetSession()->GetPlayer() == &player
                && player.IsInWorld() && !player.IsBeingTeleported() && player.GetHousing() == &house
                && house.GetOwner() == &player && !house.GetPropertySnapshotAccount() && !player.IsPropertyGuest()
                && !player.IsPropertyPreview() && canEdit && canEdit(&player, &house)
                && (!house.GetPropertyId() || (player.GetPropertyVisit() && player.HasValidPropertyVisit()
                    && house.GetOwnerGuid() == player.GetGUID() && !RpsProperty::IsClosing(house.GetPropertyId())))
                && !HomeGuard::Managed(house, guid) && !HomeGuard::Pending(house) && !Housing::PaymentPending(house.GetOwnerGuid())
                && (house.GetEditorMode() == HOUSING_EDITOR_MODE_CUSTOMIZE
                    || house.GetEditorMode() == HOUSING_EDITOR_MODE_BASIC_DECOR
                    || house.GetEditorMode() == HOUSING_EDITOR_MODE_EXPERT_DECOR);
        }

        bool SameCopy(Edit const& edit, Housing const& house)
        {
            auto const& old = edit.Before;
            auto const* now = house.GetPlacedDecor(old.Guid);
            // The transient selection lock is independent of the saved placement.
            return now && Storage(house) == edit.StorageKey && house.GetHouseGuid() == edit.House
                && house.GetOwnerGuid() == edit.Owner && now->Guid == old.Guid && now->DecorEntryId == old.DecorEntryId
                && now->PlacementTime == old.PlacementTime && now->SourceType == old.SourceType && now->SourceValue == old.SourceValue
                && now->RoomGuid == old.RoomGuid && now->ParentDecorGuid == old.ParentDecorGuid
                && now->PetGuid == old.PetGuid && now->PetFlag == old.PetFlag
                && now->PosX == old.PosX && now->PosY == old.PosY && now->PosZ == old.PosZ && now->Scale == old.Scale
                && now->RotationX == old.RotationX && now->RotationY == old.RotationY
                && now->RotationZ == old.RotationZ && now->RotationW == old.RotationW && now->DyeSlots == old.DyeSlots;
        }

        // No revision column exists on native furniture. Match the complete
        // persisted placement and previous palette in the guarded UPDATE.
        std::string Placement(Edit const& edit)
        {
            auto const& d = edit.Before;
            return Trinity::StringFormat("{} AND houseDecorId={} AND placementTime={} AND sourceType={} "
                "AND CAST(sourceValue AS BINARY)=X'{}' AND roomGuid={} AND parentDecorGuid={} AND petGuid={} AND petFlag={} "
                "AND (posX,posY,posZ,rotX,rotY,rotZ,rotW,scale)=(CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),"
                "CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT),CAST({} AS FLOAT))",
                edit.Row(), d.DecorEntryId, uint64(d.PlacementTime), d.SourceType,
                Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(d.SourceValue.data()), d.SourceValue.size()),
                d.RoomGuid.IsEmpty() || Housing::IsExteriorDecorPlacement(d.RoomGuid) ? 0 : d.RoomGuid.GetCounter(),
                edit.Parent, d.PetGuid.IsEmpty() ? 0 : d.PetGuid.GetCounter(), d.PetFlag,
                d.PosX, d.PosY, d.PosZ, d.RotationX, d.RotationY, d.RotationZ, d.RotationW, d.Scale);
        }

        void Finish(Job const& job, bool applied)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(job->Actor);
            Housing* house = player ? (job->StorageKey.first ? player->GetHousingByPropertyId(job->StorageKey.second)
                : player->GetHousingByOwner(job->Owner)) : nullptr;
            bool const active = house && player->GetSession() && !player->GetSession()->PlayerLogout()
                && player->IsInWorld() && !player->IsBeingTeleported() && player->GetHousing() == house
                && player->GetMapId() == job->Location.Map && player->GetInstanceId() == job->Instance;
            ObjectGuid const guid = job->Before.Guid;
            if (applied && house && SameCopy(*job, *house))
            {
                auto const& colors = job->Payment.Colors();
                house->PublishNativeDyes(guid, colors);
                if (active)
                {
                    if (auto* exterior = dynamic_cast<HousingMap*>(player->GetMap()))
                        exterior->UpdateDecorDyes(guid, colors);
                    else if (auto* interior = dynamic_cast<HouseInteriorMap*>(player->GetMap()))
                        interior->UpdateDecorDyes(guid, colors);
                    player->GetSession()->GetBattlenetAccount().SendUpdateToPlayer(player);
                }
            }
            if (applied && !active && job->StorageKey.first)
            {
                // Guests can outlive the editor. Only touch the original,
                // still occupied instance. A preview has a different key.
                auto* map = dynamic_cast<HouseInteriorMap*>(sMapMgr->FindMap(job->Location.Map, job->Instance));
                RpsProperty::InstanceKey<ObjectGuid> const admission{ job->Location.UnitId, job->Location.Generation, {} };
                if (map && map->GetOwnerGuid() == job->Owner && map->GetPropertyId() == job->StorageKey.second
                    && admission.Valid() && map->GetPropertyKey() == admission && RpsProperty::HasInteriorOccupant(map->GetPlayers()))
                    map->UpdateDecorDyes(guid, job->Payment.Colors());
            }
            job->Payment.Finish(player, job->Id, applied);
            {
                std::lock_guard lock(GateLock);
                Gate& gate = Gates.at(job->StorageKey);
                gate.Reserved = 0;
                gate.Settled(false);
            }
            if (active && player->GetInGameTime() == job->Login)
                Reply(*player, guid, applied ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
        }

        void Retry(Job const& job)
        {
            job->Attempts = std::min(job->Attempts + 1, 5u);
            Retries.emplace(Clock::now() + std::chrono::seconds(1u << job->Attempts), job);
        }

        // A failed ACK can hide a committed debit. Fence the original writer
        // on the primary before reading its receipt. Never replay a payment.
        void Verify(Job const& job)
        {
            auto fence = CharacterDatabase.BeginTransaction();
            fence->RequireSession();
            fence->PAppend("DO (SELECT id FROM {} WHERE {} FOR UPDATE)", job->Table(), job->Row());
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(fence)).AfterComplete([job](bool settled)
            {
                if (!settled)
                    return Retry(job);
                auto const& colors = job->Payment.Colors();
                std::string sql = Trinity::StringFormat(
                    "SELECT CAST(EXISTS(SELECT 1 FROM {} WHERE {} AND (dyeSlot0,dyeSlot1,dyeSlot2)=({},{},{})) AS UNSIGNED),"
                    "CAST(COALESCE((SELECT state FROM rps_decor_dye_payment WHERE actorGuid={} AND nonce={}),3) AS UNSIGNED)",
                    job->Table(), Placement(*job), colors[0], colors[1], colors[2], job->Actor.GetCounter(), job->Nonce);
                Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([job](QueryResult result)
                {
                    if (!result)
                        return Retry(job);
                    auto const* fields = result->Fetch();
                    bool const changed = fields[0].GetUInt64() == 1;
                    uint64 const state = fields[1].GetUInt64();
                    if (job->Paid && (state > 3 || (state == 1) != changed))
                    {
                        if (!job->Attempts)
                            TC_LOG_ERROR("housing", "Native dye receipt disagrees with placement owner={} id={}",
                                job->Actor.GetCounter(), job->Id);
                        return Retry(job);
                    }
                    Finish(job, changed);
                }));
            });
        }

        void Submit(Job const& job, Player& player)
        {
            auto tx = CharacterDatabase.BeginTransaction();
            tx->RequireSession();
            if (job->StorageKey.first)
                HomeWrite::LockHome(tx, job->Location, job->Actor.GetCounter(), player.GetSession()->GetBattlenetAccountId());
            else
                tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                    "WHERE NOT EXISTS (SELECT 1 FROM character_housing h JOIN characters c ON c.guid=h.guid "
                    "WHERE h.guid={} AND c.account={} FOR UPDATE)", job->StorageKey.second, player.GetSession()->GetAccountId());
            auto const& old = job->Before.DyeSlots;
            auto const& colors = job->Payment.Colors();
            tx->PAppend("UPDATE {} SET dyeSlot0={},dyeSlot1={},dyeSlot2={} WHERE {} AND (dyeSlot0,dyeSlot1,dyeSlot2)=({},{},{})",
                job->Table(), colors[0], colors[1], colors[2], Placement(*job), old[0], old[1], old[2]);
            RpsWorldDecor::Links::Guard(tx);
            job->Paid = job->Payment.Stacks() != 0;
            do
                job->Nonce = (uint64(rand32()) << 32) | rand32();
            while (!job->Nonce);
            job->Payment.Charge(player, tx, job->Nonce);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([job](bool applied)
            {
                if (applied)
                    Finish(job, true);
                else
                    Verify(job);
            });
        }
    }

    uint64 TrackSave(Housing const& house, CharacterDatabaseTransaction const& tx, bool* skipStock)
    {
        if (!house.TracksNativeDyes() || !tx || !house.GetNativeStorageKey())
            return 0;
        std::lock_guard lock(GateLock);
        Gate& gate = Gates[Storage(house)];
        if (skipStock)
            *skipStock = gate.Writing || !gate.Rewards.empty();
        if (std::ranges::none_of(gate.Saves, [&](auto const& prior) { return prior.lock() == tx; }))
            gate.Saves.emplace_back(tx);
        return gate.Reserved;
    }

    bool Saving(Housing const& house, CharacterDatabaseTransaction const& except)
    {
        if (!Ready())
            return false;
        std::lock_guard lock(GateLock);
        auto it = Gates.find(Storage(house));
        return it != Gates.end() && it->second.Saving(except);
    }

    bool Pending(Housing const& house)
    {
        if (!Requested())
            return false;
        std::lock_guard lock(GateLock);
        auto it = Gates.find(Storage(house));
        return it != Gates.end() && it->second.Reserved;
    }

    bool BusyCharacter(uint64 owner)
    {
        std::lock_guard lock(GateLock);
        auto it = Gates.find({ false, owner });
        return it != Gates.end() && (it->second.Reserved || it->second.Saving());
    }

    bool Selection(Housing const& house, ObjectGuid guid, bool locked)
    {
        Player* player = house.GetOwner();
        if (!IsWorldThread() || !player || !player->GetSession() || player->GetSession()->PlayerLogout()
            || player->GetSession()->GetPlayer() != player || !player->IsInWorld() || player->IsBeingTeleported()
            || player->GetHousing() != &house || !house.TracksNativeDyes() || !house.NativeStockReady()
            || house.GetPropertySnapshotAccount() || player->IsPropertyGuest() || player->IsPropertyPreview()
            || (house.GetPropertyId() && (!player->HasValidPropertyVisit() || player->GetGUID() != house.GetOwnerGuid()))
            || guid.IsEmpty() || HomeGuard::Pending(house) || HomeGuard::Managed(house, guid))
            return false;
        auto const* decor = house.GetPlacedDecor(guid);
        if (decor && (decor->Guid != guid || decor->SourceValue == HomeScene::Source))
            return false;
        {
            std::lock_guard lock(GateLock);
            Key const key = Storage(house);
            if (!decor && !Gates.contains(key))
                return false;
            auto& gate = Gates[key];
            bool const busy = gate.Reserved || gate.Saving();
            if (locked)
            {
                if (!decor || busy)
                    return false;
                gate.Editor.emplace(*player, house, guid, false);
                return true;
            }
            if (gate.Editor && gate.Editor->Matches(*player, house, guid, !decor))
            {
                if (!busy)
                    gate.Editor.reset();
            }
            else if (!decor || busy || (gate.Editor && !gate.Editor->Expired(Clock::now())))
                return false;
        }
        // A pre-upgrade selection may still be set in the saved placement.
        // A recycled GUID must not clear a different copy. Never touch colors.
        if (decor && decor->Locked)
        {
            Edit previous;
            previous.StorageKey = Storage(house);
            previous.Id = house.GetNativeDecorDbId(guid);
            previous.Before = *decor;
            previous.Parent = decor->ParentDecorGuid.IsEmpty() ? 0 : house.GetNativeDecorDbId(decor->ParentDecorGuid);
            std::string sql = Trinity::StringFormat("UPDATE {} SET locked=0 WHERE locked=1 AND {}",
                previous.Table(), Placement(previous));
            CharacterDatabase.Execute(sql.c_str());
        }
        return true;
    }

    namespace
    {
        enum class Change { Place, Remove, Grant };
        struct StockWrite
        {
            Change Action = Change::Grant;
            Key StorageKey;
            ObjectGuid Actor, Guid;
            uint32 Login = 0, MapId = 0, Instance = 0, Attempts = 0;
            std::vector<Reward> Rewards;
            std::set<uint32> Entries;
            std::vector<ObjectGuid> Objects;
            std::shared_ptr<Housing> Before, After;
            std::shared_ptr<RpsProperty::SceneWrite> Ticket;
            std::string Verify;
            RpsProperty::InstanceKey<ObjectGuid> Admission;
        };
        using Write = std::shared_ptr<StockWrite>;
        std::multimap<Clock::time_point, Write> StockRetries;

        std::string Hex(std::string const& value)
        {
            return Trinity::Impl::ByteArrayToHexStr(reinterpret_cast<uint8 const*>(value.data()), value.size());
        }

        void ReplyStock(Player& player, Change action, ObjectGuid guid, HousingResult result)
        {
            if (action == Change::Place)
            {
                WorldPackets::Housing::HousingDecorPlaceResponse response;
                response.PlayerGuid = player.GetGUID();
                response.Field_09 = 0;
                response.DecorGuid = guid;
                response.Result = RpsHousing::WireResult(result);
                player.GetSession()->SendPacket(response.Write());
            }
            else if (action == Change::Remove)
            {
                WorldPackets::Housing::HousingDecorRemoveResponse response;
                response.DecorGuid = guid;
                response.Result = RpsHousing::WireResult(result);
                player.GetSession()->SendPacket(response.Write());
            }
        }
    }

    // Only the draft consumes free slots, changes budget or prepares statements.
    // No Player, Map or Session pointer crosses a database callback.
    struct StorageAccess
    {
        static bool Fits(Housing const& house, uint32 entry, uint32 incoming)
        {
            auto const it = house._catalog.find(entry);
            uint32 const count = it == house._catalog.end() ? 0 : it->second.Count;
            auto const placed = house.NativePlacedSlots(entry);
            return house._nativeStock.Valid(entry, count, placed) && incoming <= Stock::SlotLimit - count - placed.size();
        }

        static std::shared_ptr<Housing> Snapshot(Housing const& house)
        {
            auto copy = std::make_shared<Housing>(house);
            copy->_owner = nullptr;
            copy->_nativeDraft = true;
            copy->_nativeBatch.reset();
            copy->_nativeEntries.clear();
            return copy;
        }

        static std::string Matches(StockWrite const& write, Housing const& image)
        {
            auto const [property, id] = write.StorageKey;
            char const* catalog = property ? "rps_property_catalog" : "character_housing_catalog";
            char const* column = property ? "propertyId" : "ownerGuid";
            std::string match = "1";
            for (uint32 entry : write.Entries)
            {
                auto it = image._catalog.find(entry);
                if (it == image._catalog.end() || !it->second.Count)
                    match += Trinity::StringFormat(" AND NOT EXISTS(SELECT 1 FROM {} WHERE {}={} AND houseDecorId={} AND quantity<>0)",
                        catalog, column, id, entry);
                else
                    match += Trinity::StringFormat(" AND EXISTS(SELECT 1 FROM {} WHERE {}={} AND houseDecorId={} AND quantity={} "
                        "AND COALESCE(sourceType,0)={} AND CAST(COALESCE(sourceValue,'') AS BINARY)=X'{}')",
                        catalog, column, id, entry, it->second.Count, it->second.SourceType, Hex(it->second.SourceValue));
                auto const& slots = image._nativeStock.Get(entry);
                std::string const where = Trinity::StringFormat("scopeType={} AND scopeId={} AND houseDecorId={}", uint32(property), id, entry);
                match += Trinity::StringFormat(" AND (SELECT COUNT(*) FROM rps_native_decor_stock WHERE {})={}", where, slots.size());
                for (auto const& [slot, copy] : slots)
                    match += Trinity::StringFormat(" AND EXISTS(SELECT 1 FROM rps_native_decor_stock WHERE {} AND slotIndex={} "
                        "AND sourceType={} AND CAST(sourceValue AS BINARY)=X'{}' AND (dyeSlot0,dyeSlot1,dyeSlot2)=({},{},{}))",
                        where, slot, copy.SourceType, Hex(copy.SourceValue), copy.Dyes[0], copy.Dyes[1], copy.Dyes[2]);
            }
            for (auto guid : write.Objects)
            {
                Edit item;
                item.StorageKey = write.StorageKey;
                item.Id = image.GetNativeDecorDbId(guid);
                if (auto const* decor = image.GetPlacedDecor(guid))
                {
                    item.Before = *decor;
                    item.Parent = decor->ParentDecorGuid.IsEmpty() ? 0 : image.GetNativeDecorDbId(decor->ParentDecorGuid);
                    match += Trinity::StringFormat(" AND EXISTS(SELECT 1 FROM {} WHERE {} AND (dyeSlot0,dyeSlot1,dyeSlot2)=({},{},{}))",
                        item.Table(), Placement(item), decor->DyeSlots[0], decor->DyeSlots[1], decor->DyeSlots[2]);
                }
                else
                    match += Trinity::StringFormat(" AND NOT EXISTS(SELECT 1 FROM {} WHERE {})", item.Table(), item.Row());
            }
            return match;
        }

        static void Publish(StockWrite const& write, Housing& house)
        {
            auto const& next = *write.After;
            for (uint32 entry : write.Entries)
            {
                if (auto it = next._catalog.find(entry); it != next._catalog.end())
                    house._catalog.insert_or_assign(entry, it->second);
                else
                    house._catalog.erase(entry);
                auto const old = house._nativeStock.Get(entry);
                for (auto const& [slot, copy] : old)
                    house._nativeStock.Take(entry, slot);
                for (auto const& [slot, copy] : next._nativeStock.Get(entry))
                    house._nativeStock.Put(entry, slot, copy);
            }
            house._nativeDyeHistory |= next._nativeDyeHistory;
            for (auto guid : write.Objects)
            {
                if (write.Action == Change::Place)
                {
                    house._pendingPlacements.erase(guid);
                    house._placedDecor.insert_or_assign(guid, next._placedDecor.at(guid));
                }
                else
                    house._placedDecor.erase(guid);
            }
            if (!write.Objects.empty())
            {
                house._interiorDecorWeightUsed = next._interiorDecorWeightUsed;
                house._exteriorDecorWeightUsed = next._exteriorDecorWeightUsed;
            }
        }

        static void Complete(Write const& write, bool applied)
        {
            Player* player = ObjectAccessor::FindConnectedPlayer(write->Actor);
            Housing* house = player ? (write->StorageKey.first ? player->GetHousingByPropertyId(write->StorageKey.second)
                : player->GetHousingByOwner(write->Before->GetOwnerGuid())) : nullptr;
            if (house && (Storage(*house) != write->StorageKey || house->GetHouseGuid() != write->Before->GetHouseGuid()
                || house->GetOwnerGuid() != write->Before->GetOwnerGuid()))
                house = nullptr;
            {
                std::lock_guard lock(GateLock);
                auto& gate = Gates.at(write->StorageKey);
                // QueueGrant may snapshot this same house from MAP. Keep the
                // inventory replacement and the release of its gate together.
                if (house && applied)
                    Publish(*write, *house);
                gate.Writing = false;
                if (write->Action == Change::Place && !applied)
                    gate.Editor.reset();
                else if (write->Action != Change::Grant)
                    gate.Settled(write->Action == Change::Remove && applied);
                for (auto const& reward : write->Rewards)
                    if (--gate.Unconfirmed.at(reward.Entry) == 0)
                        gate.Unconfirmed.erase(reward.Entry);
                if (gate.Rewards.empty())
                    gate.Base.reset();
                else if (applied)
                    gate.Base = write->After;
            }
            write->Ticket.reset();
            bool const online = house && player->GetSession() && !player->GetSession()->PlayerLogout() && player->IsInWorld();
            bool const active = online && player->GetHousing() == house && !player->IsBeingTeleported()
                && (write->Action == Change::Grant || (player->GetMapId() == write->MapId && player->GetInstanceId() == write->Instance));
            // The placement ACK must precede the MeshObject CREATE.
            if (active && write->Action != Change::Grant && player->GetInGameTime() == write->Login)
                ReplyStock(*player, write->Action, write->Guid, applied ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_DB_ERROR);
            if (!applied)
                return;
            HousingMap* exterior = active ? dynamic_cast<HousingMap*>(player->GetMap()) : nullptr;
            HouseInteriorMap* interior = active ? dynamic_cast<HouseInteriorMap*>(player->GetMap()) : nullptr;
            if (!active && write->StorageKey.first && !write->Objects.empty())
            {
                auto* map = dynamic_cast<HouseInteriorMap*>(sMapMgr->FindMap(write->MapId, write->Instance));
                if (map && map->GetPropertyId() == write->StorageKey.second && map->GetOwnerGuid() == write->Before->GetOwnerGuid()
                    && write->Admission.Valid() && map->GetPropertyKey() == write->Admission && RpsProperty::HasInteriorOccupant(map->GetPlayers()))
                    interior = map;
            }
            for (auto guid : write->Objects)
            {
                bool const placed = write->Action == Change::Place;
                auto const& item = (placed ? write->After : write->Before)->_placedDecor.at(guid);
                if (placed)
                {
                    if (exterior)
                        exterior->SpawnDecorItem(house->GetPlotIndex(), item, house->GetHouseGuid());
                    if (interior)
                        interior->SpawnSingleInteriorDecor(item, write->After->GetHouseGuid());
                }
                else
                {
                    if (exterior)
                        exterior->DespawnDecorItem(house->GetPlotIndex(), guid);
                    if (interior)
                        interior->DespawnDecorItem(guid);
                }
                if (online && !write->StorageKey.first)
                {
                    player->UpdateCriteria(placed ? CriteriaType::PlaceDecor : CriteriaType::RemoveDecor, item.DecorEntryId);
                    if (placed)
                        sScriptMgr->OnPlayerHousingDecorAdd(player, item.DecorEntryId);
                    else
                        sScriptMgr->OnPlayerHousingDecorRemove(player, item.DecorEntryId);
                }
            }
            if (online && write->Action == Change::Grant)
                for (uint32 entry : write->Entries)
                    if (!write->Before->_catalog.contains(entry))
                        player->UpdateCriteria(CriteriaType::CollectUniqueDecor, entry);
            if (active && (!player->m_playerHouseInfoComponentData.has_value()
                || !RpsWorldDecor::Plot::IsSynthetic(*player->m_playerHouseInfoComponentData->CurrentHouse)))
            {
                house->SyncUpdateFields();
                if (write->Action != Change::Grant || house->IsStoragePopulated())
                {
                    if (write->Action == Change::Remove)
                        for (auto guid : write->Objects)
                            player->GetSession()->GetBattlenetAccount().RemoveHousingDecorStorageEntry(guid);
                    house->PopulateCatalogStorageEntries();
                }
            }
        }

        static void Retry(Write const& write)
        {
            if (write->Attempts == 4)
                TC_LOG_ERROR("housing", "Unconfirmed native stock write property={} id={} entries={} rewards={}",
                    write->StorageKey.first, write->StorageKey.second, write->Entries.size(), write->Rewards.size());
            write->Attempts = std::min(write->Attempts + 1, 5u);
            StockRetries.emplace(Clock::now() + std::chrono::seconds(1u << write->Attempts), write);
        }

        static void Verify(Write const& write)
        {
            if (write->Verify.empty())
                write->Verify = Trinity::StringFormat("SELECT CAST(({}) AS UNSIGNED), CAST(({}) AS UNSIGNED)",
                    Matches(*write, *write->After), Matches(*write, *write->Before));
            auto fence = CharacterDatabase.BeginTransaction();
            fence->RequireSession();
            auto const [property, id] = write->StorageKey;
            fence->PAppend("DO (SELECT {} FROM {} WHERE {}={} FOR UPDATE)", property ? "propertyId" : "guid",
                property ? "rps_property" : "character_housing", property ? "propertyId" : "guid", id);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(fence)).AfterComplete([write](bool settled)
            {
                if (!settled)
                    return Retry(write);
                Checks.AddCallback(CharacterDatabase.AsyncQuery(write->Verify.c_str()).WithCallback([write](QueryResult result)
                {
                    if (!result)
                        return Retry(write);
                    auto const* row = result->Fetch();
                    if (row[0].GetUInt64() == 1)
                        return Complete(write, true);
                    if (row[1].GetUInt64() != 1)
                        return Retry(write);
                    if (write->Action != Change::Grant)
                        return Complete(write, false);
                    // An already consumed reward must not disappear. Only a
                    // proven preimage permits rebuilding its absolute snapshot.
                    write->Verify.clear();
                    Retry(write);
                }));
            });
        }

        static void Submit(Write const& write)
        {
            auto& draft = *write->After;
            auto tx = std::move(draft._nativeBatch);
            write->Entries = std::move(draft._nativeEntries);
            for (auto entry : write->Entries)
                Save(tx, { write->StorageKey.first, write->StorageKey.second }, draft._nativeStock, entry);
            Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([write](bool success)
            {
                if (success)
                    Complete(write, true);
                else
                    Verify(write);
            });
        }

        static void Start(Write const& write)
        {
            write->After = Snapshot(*write->Before);
            auto& tx = write->After->_nativeBatch;
            tx = CharacterDatabase.BeginTransaction();
            tx->RequireSession();
            auto const [property, id] = write->StorageKey;
            tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
                "WHERE NOT EXISTS (SELECT 1 FROM {} WHERE {}={} AND {}={} FOR UPDATE)",
                property ? "rps_property" : "character_housing", property ? "propertyId" : "guid", id,
                property ? "ownerGuid" : "guid", write->Before->GetOwnerGuid().GetCounter());
        }

        static void Grant(Write const& write)
        {
            Start(write);
            for (auto const& reward : write->Rewards)
                if (write->After->AddToCatalog(reward.Entry, reward.Source, reward.Value) != HOUSING_RESULT_SUCCESS)
                {
                    write->After.reset();
                    return Retry(write);
                }
            Submit(write);
        }

        static void Dispatch()
        {
            std::vector<Write> ready;
            {
                std::lock_guard lock(GateLock);
                for (auto it = Waiting.begin(); it != Waiting.end();)
                {
                    Gate& gate = Gates.at(*it);
                    if (gate.Writing || gate.Reserved || gate.InFlight())
                    {
                        ++it;
                        continue;
                    }
                    auto write = std::make_shared<StockWrite>();
                    write->Actor = gate.Recipient;
                    write->StorageKey = *it;
                    write->Before = std::move(gate.Base);
                    write->Rewards.swap(gate.Rewards);
                    gate.Writing = true;
                    ready.push_back(std::move(write));
                    it = Waiting.erase(it);
                }
            }
            for (auto const& write : ready)
            {
                if (write->StorageKey.first)
                    write->Ticket = RpsProperty::TrackWrite(write->StorageKey.second);
                Grant(write);
            }
            auto const now = Clock::now();
            while (!StockRetries.empty() && StockRetries.begin()->first <= now)
            {
                auto write = std::move(StockRetries.extract(StockRetries.begin()).mapped());
                if (write->Verify.empty())
                    Grant(write);
                else
                    Verify(write);
            }
        }

        static void Request(Player& player, Housing& house, ObjectGuid guid,
            std::function<HousingResult(Housing&)> const& place)
        {
            Change const action = place ? Change::Place : Change::Remove;
            if (!IsWorldThread() || house.GetOwner() != &player || !house.NativeStockReady() || !house.TracksNativeDyes()
                || house.GetPropertySnapshotAccount() || player.IsPropertyGuest() || player.IsPropertyPreview()
                || player.GetHousing() != &house || !player.IsInWorld() || player.IsBeingTeleported()
                || house.NativeMutationBlocked() || Housing::PaymentPending(house.GetOwnerGuid()))
                return ReplyStock(player, action, guid, HOUSING_RESULT_INVALID_INTERACTION);

            auto write = std::make_shared<StockWrite>();
            write->StorageKey = Storage(house);
            write->Action = action;
            write->Actor = player.GetGUID();
            write->Guid = guid;
            write->MapId = player.GetMapId();
            write->Instance = player.GetInstanceId();
            write->Login = player.GetInGameTime();
            write->Before = Snapshot(house);
            write->Objects.push_back(guid);
            if (house.GetPropertyId())
            {
                auto const* visit = player.GetPropertyVisit();
                if (!visit || !player.HasValidPropertyVisit())
                    return ReplyStock(player, action, guid, HOUSING_RESULT_INVALID_INTERACTION);
                write->Admission = { visit->UnitId, visit->Generation, {} };
                write->Ticket = RpsProperty::TrackWrite(house.GetPropertyId());
                if (write->Ticket.use_count() != 1 || RpsProperty::IsClosing(house.GetPropertyId()))
                    return ReplyStock(player, action, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
            }
            Start(write);
            Housing& draft = *write->After;
            draft._owner = &player;
            std::vector<Housing::RemovedDecor> children;
            HousingResult const result = place ? place(draft) : draft.RemoveDecor(guid, &children);
            draft._owner = nullptr;
            if (result != HOUSING_RESULT_SUCCESS)
                return ReplyStock(player, action, guid, result);
            for (auto const& child : children)
                write->Objects.push_back(child.Guid);
            bool accepted = false;
            {
                std::lock_guard lock(GateLock);
                auto& gate = Gates[write->StorageKey];
                if (!gate.Reserved && !gate.Saving())
                {
                    gate.Editor.emplace(player, action == Change::Place ? draft : house, guid, action == Change::Place);
                    accepted = gate.Writing = true;
                }
            }
            if (!accepted)
                return ReplyStock(player, action, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
            Submit(write);
        }
    };

    HousingResult QueueGrant(Housing const& house, uint32 entry, uint8 source, std::string value)
    {
        Stock validation;
        if (!house.GetOwner() || !house.GetNativeStorageKey() || !validation.Put(entry, 0, { source, value, {} }))
            return HOUSING_RESULT_INVALID_DECOR_ITEM;
        auto const key = Storage(house);
        std::lock_guard lock(GateLock);
        auto& gate = Gates[key];
        uint32 const outstanding = gate.Unconfirmed.contains(entry) ? gate.Unconfirmed.at(entry) : 0;
        if (!StorageAccess::Fits(house, entry, outstanding + 1))
            return HOUSING_RESULT_INVALID_DECOR_ITEM;
        if (!gate.Base)
        {
            gate.Base = StorageAccess::Snapshot(house);
            gate.Recipient = house.GetOwner()->GetGUID();
        }
        gate.Rewards.push_back({ entry, source, std::move(value) });
        ++gate.Unconfirmed[entry];
        Waiting.insert(key);
        return HOUSING_RESULT_SUCCESS;
    }

    void Place(Player& player, Housing& house, ObjectGuid guid, std::function<HousingResult(Housing&)> const& stage)
    {
        StorageAccess::Request(player, house, guid, stage);
    }

    void Remove(Player& player, Housing& house, ObjectGuid guid)
    {
        StorageAccess::Request(player, house, guid, {});
    }

    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorSetDyeSlots const& packet, CanEdit canEdit)
    {
        if (!Requested())
            return false;
        if (!player.GetSession())
            return true;
        ObjectGuid const guid = packet.DecorGuid;
        if (!IsWorldThread() || !Enabled() || !house.NativeStockReady() || !Dyes::Recovery::Ready())
            return Reply(player, guid, HOUSING_RESULT_DB_ERROR);
        auto const* decor = house.GetPlacedDecor(guid);
        if (!decor || guid.IsEmpty() || decor->Guid != guid || !decor->DecorEntryId || !house.GetNativeDecorDbId(guid)
            || !house.GetNativeStorageKey() || decor->SourceValue == HomeScene::Source || !Editing(player, house, guid, canEdit))
            return Reply(player, guid, HOUSING_RESULT_INVALID_INTERACTION);
        if (Pending(house))
            return Reply(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);

        auto job = std::make_shared<Edit>();
        job->StorageKey = Storage(house);
        job->Actor = player.GetGUID();
        job->Owner = house.GetOwnerGuid();
        job->House = house.GetHouseGuid();
        job->Before = *decor;
        job->Id = house.GetNativeDecorDbId(guid);
        job->Parent = decor->ParentDecorGuid.IsEmpty() ? 0 : house.GetNativeDecorDbId(decor->ParentDecorGuid);
        job->Instance = player.GetInstanceId();
        job->Login = player.GetInGameTime();
        job->Location = { Area::House, house.GetPropertyId(), player.GetMapId() };
        if (house.GetPropertyId())
        {
            auto const* visit = player.GetPropertyVisit();
            job->Location.UnitId = visit->UnitId;
            job->Location.Generation = visit->Generation;
            job->Source = visit->Source;
            job->Ticket = RpsProperty::TrackWrite(house.GetPropertyId());
            if (job->Ticket.use_count() != 1)
                return Reply(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);
        }

        // All native copies are personal, even when the editor has GM rights.
        HousingResult const result = job->Payment.Prepare(player, decor->DecorEntryId, decor->DyeSlots, packet.DyeColorID);
        if (result != HOUSING_RESULT_SUCCESS || job->Payment.Colors() == decor->DyeSlots)
            return Reply(player, guid, result);
        bool reserved = false;
        {
            std::lock_guard lock(GateLock);
            Gate& gate = Gates[job->StorageKey];
            if (!gate.Reserved && !gate.Saving())
            {
                gate.Reserved = job->Id;
                gate.Editor.emplace(player, house, guid, false);
                reserved = true;
            }
        }
        if (!reserved)
            return Reply(player, guid, HOUSING_RESULT_TOO_MANY_REQUESTS);

        if (!job->Payment.FlushDirty(player, [job, canEdit, ref = player.GetWeakPtr()](bool saved)
        {
            Player* current = ObjectAccessor::FindConnectedPlayer(job->Actor);
            Housing* active = current ? current->GetHousing() : nullptr;
            auto const* visit = current ? current->GetPropertyVisit() : nullptr;
            if (!saved || !active || ref.lock().get() != current || !Enabled() || !active->NativeStockReady()
                || !Dyes::Recovery::Ready() || current->GetInstanceId() != job->Instance || current->GetMapId() != job->Location.Map
                || !SameCopy(*job, *active) || !Editing(*current, *active, job->Before.Guid, canEdit)
                || (job->StorageKey.first && (!visit || visit->UnitId != job->Location.UnitId
                    || visit->Generation != job->Location.Generation || visit->Source != job->Source))
                || !job->Payment.Recheck(*current))
                return Finish(job, false);
            Submit(job, *current);
        }))
            Submit(job, player);
        return true;
    }

    void Update()
    {
        if (!Ready())
            return;
        Commits.ProcessReadyCallbacks();
        Checks.ProcessReadyCallbacks();
        StorageAccess::Dispatch();
        auto const now = Clock::now();
        while (!Retries.empty() && Retries.begin()->first <= now)
            Verify(Retries.extract(Retries.begin()).mapped());
        static auto next = now;
        if (now >= next)
        {
            next = now + std::chrono::seconds(5);
            std::lock_guard lock(GateLock);
            for (auto it = Gates.begin(); it != Gates.end();)
                if (!it->second.Reserved && !it->second.Saving() && (!it->second.Editor || it->second.Editor->Expired(now)))
                    it = Gates.erase(it);
                else
                    ++it;
        }
    }
}
