#include "RoleplayCollectionWorld.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionLoad.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionStaffPair.h"
#include "RoleplayCollectionTrade.h"
#include "RoleplayCollectionTradeRequest.h"
#include "RoleplayCollectionWrite.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlotMap.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <unordered_map>
#include <utility>

namespace RpsCollection::World
{
    namespace
    {
        namespace Models = RpsWorldDecor::Models;
        Ledger Items;
        std::unordered_map<uint32, uint64> Versions;
        constexpr uint64 StaffItemBase = uint64(1) << 63;
        uint64 NextTradeItemId = 0;
        uint64 IssuedTradeItemId = 0;
        std::unordered_map<uint32, uint64> UnloadedStock;

        void InvalidateStock(uint32 before, uint32 after)
        {
            if (before)
                ++Versions[before];
            if (after && after != before)
                ++Versions[after];
        }

        struct Preview
        {
            uint64 Owner, Session, Key, Revision;
            uint32 Account, Decor;
            RpsWorldDecor::Dyes::Slots StaffColors{};
        };
        std::unordered_map<uint64, Preview> Previews;

        bool CanOffer(uint32 entry, bool service)
        {
            // A native catalog collision must not turn a reserved ID into personal stock.
            if (Models::IsReserved(entry))
                return service && Models::Enabled() && Models::IsModel(entry);
            return RpsWorldDecor::Plot::InCatalog(entry);
        }

        Scope Location(Row const& row)
        {
            return { Area::World, row.Map, row.Map, 0, row.Phase, row.Layers, 0 };
        }

        bool MatchesForm(Item const& item, Row const& row)
        {
            return item.Kind == Form::GameObject
                ? row.GameObjectEntry == item.Go && row.GameObjectPairVersion == item.PairVersion
                : !row.GameObjectEntry && !row.GameObjectPairVersion && !row.SpawnGuid;
        }

        Pair CurrentPair(Item const& item)
        {
            if (item.Source != Origin::Staff)
                return FindPair(item.Decor, item.Go, item.PairVersion);

            // Only a new staff projection may discover an unpinned template.
            // Every subsequent lookup must identify the same GO and file.
            bool const projected = item.Kind == Form::GameObject;
            if (!item.Placed || item.Placed->Location.Type != Area::World || item.Author != item.Placed->Placer
                || item.Placed->Object >= (Id(1) << 63) || item.Key != (Id(1) << 63) + item.Placed->Object
                || (Models::IsReserved(item.Decor) && item.Colors != RpsWorldDecor::Dyes::Slots{})
                || bool(item.Go) != projected || bool(item.PairVersion) != projected)
                return {};
            Pair const pair = FindStaffPair(item.Decor, item.Go, item.PairVersion);
            if (!pair.Enabled || !pair.Go || pair.Decor != item.Decor || !pair.Version || pair.Version != StaffPairVersion(pair.File)
                || (projected && (pair.Go != item.Go || pair.Version != item.PairVersion)))
                return {};
            return pair;
        }

        bool Matches(Item const& item, Row const& row)
        {
            Placement const& pose = *item.Placed;
            return MatchesForm(item, row) && item.Decor == row.Entry && pose.Placer == row.Owner && pose.Location == Location(row)
                && (item.Source == Origin::Staff || item.Account == row.BnetAccountId)
                && item.Colors == row.Dyes && pose.Position == Point{ row.X, row.Y, row.Z }
                && pose.Rotation == std::array{ row.RotX, row.RotY, row.RotZ, row.RotW } && pose.Scale == row.Scale;
        }

        bool CheckDetach(Player const& player, Item const& item, Row const& old, Row const& row, Batch const& batch)
        {
            namespace Store = RpsWorldDecor::Store;
            // Only the link may change. Matches checks the committed pose, colors and form.
            if (item.Kind != Form::Decor || !Matches(item, row)
                || old.GameAccountId != row.GameAccountId || old.BnetAccountId != row.BnetAccountId)
                return false;
            if (batch.empty())
            {
                if (!Store::CanDetach(old))
                    return false;
                if (!old.ParentId)
                    return true;
                auto const* support = Store::Lookup(old.ParentId);
                return support && !support->GameObjectEntry && Location(*support) == Location(old)
                    && Store::CanUsePlacement(player, *support);
            }

            // AtObject still names the committed parent while its removal or
            // unlink is staged. A different pending batch grants no rights.
            Item const* removed = Items.Find(batch.front());
            if (!removed || !removed->Placed || !Items.Pending(removed->Key) || Items.StagedObject(removed->Placed->Object))
                return false;
            Item const* parent = Items.AtObject(old.ParentId);
            if (!parent || !Items.Pending(parent->Key) || parent->Placed->Placer != row.Owner || parent->Placed->Location != Location(row)
                || (parent->Source == Origin::Staff) != row.Service
                || std::find(batch.begin(), batch.end(), parent->Key) == batch.end())
                return false;
            if (parent == removed)
                return true;
            auto const* target = Store::Lookup(removed->Placed->Object);
            return target && !target->ParentId && Store::DissolveRootEnabled();
        }

        Item const* StoredCopy(uint64 key, uint32 account, uint32 entry)
        {
            auto const* item = Items.Find(key);
            return item && item->Status == State::Stored && item->Account == account
                && item->Decor == entry && !Items.Pending(key) ? item : nullptr;
        }
    }

    bool Load(std::vector<Row>& rows)
    {
        std::vector<Item> items;
        if (!LoadWorldItems(items) || !LoadPairs())
            return false;
        // Only the world staff writer mints these keys. A home, a personal
        // copy or an unrelated world row must never claim a service model.
        for (auto const& item : items)
            if (Models::IsReserved(item.Decor) && (!Models::IsModel(item.Decor) || item.Source != Origin::Staff || !item.Placed
                || item.Placed->Location.Type != Area::World || item.Author != item.Placed->Placer
                || item.Colors != RpsWorldDecor::Dyes::Slots{} || (item.Kind == Form::Decor && (item.Go || item.PairVersion))
                || item.Key != (Id(1) << 63) + item.Placed->Object))
            {
                TC_LOG_ERROR("housing", "RPS collection: invalid service model owner or key for copy {}", item.Key);
                return false;
            }
        size_t remaining = std::count_if(items.begin(), items.end(), [](Item const& item)
            { return item.Placed && item.Placed->Location.Type == Area::World; });
        if (!Items.Load(std::move(items)))
            return false;
        // Store still publishes the original scene read-only on a failed check.
        // Never leak just the first few GO projections into that fallback.
        std::vector<Row> reconciled = rows;
        for (auto& row : reconciled)
            if (Item const* item = Items.AtObject(row.Id))
            {
                if (item->Kind == Form::GameObject)
                {
                    bool const safe = item->Source == Origin::Staff ? CurrentPair(*item).Enabled
                        : CanProject(item->Decor, item->Go, item->PairVersion);
                    if (!(row.Scale >= 0.1f && row.Scale <= 3.f) || !safe)
                    {
                        TC_LOG_ERROR("housing", "RPS collection: unsafe GO projection for placement {}, copy {}", row.Id, item->Key);
                        return false;
                    }
                    row.GameObjectEntry = item->Go;
                    row.GameObjectPairVersion = item->PairVersion;
                }
                if (!Matches(*item, row))
                {
                    TC_LOG_ERROR("housing", "RPS collection: world placement {} disagrees with copy {}", row.Id, item->Key);
                    return false;
                }
                row.Service = item->Source == Origin::Staff;
                --remaining;
            }
            else if (Models::IsReserved(row.Entry))
            {
                TC_LOG_ERROR("housing", "RPS collection: missing service copy for model placement {}", row.Id);
                return false;
            }
            else
                row.Unmanaged = true;
        if (remaining)
        {
            TC_LOG_ERROR("housing", "RPS collection: missing {} world placements", remaining);
            return false;
        }
        rows.swap(reconciled);
        return true;
    }

    uint64 Version(uint32 account)
    {
        auto it = Versions.find(account);
        return it == Versions.end() ? 0 : it->second;
    }

    bool Busy(uint32 account) { return account && Items.Busy(account); }

    Ledger const& Inventory() { return Items; }

    void InitializeTradeStock(uint64 maximum, std::unordered_map<uint32, uint64> unloaded)
    {
        if (!IsWorldThread())
            return;
        IssuedTradeItemId = 0;
        NextTradeItemId = maximum < StaffItemBase ? std::max(NextTradeItemId, maximum + 1) : 0;
        UnloadedStock = std::move(unloaded);
    }

    bool HasTradeCapacity(uint32 account)
    {
        if (!IsWorldThread() || !Enabled() || !RpsWorldDecor::Store::Writable() || !NextTradeItemId)
            return false;
        auto it = UnloadedStock.find(account);
        return Items.HasTradeCapacity(account, it == UnloadedStock.end() ? 0 : it->second);
    }

    uint64 AllocateTradeItemId()
    {
        if (!IsWorldThread() || !Enabled() || !RpsWorldDecor::Store::Writable()
            || !NextTradeItemId || NextTradeItemId >= StaffItemBase)
            return 0;
        IssuedTradeItemId = NextTradeItemId++;
        return IssuedTradeItemId;
    }

    bool ReserveTrade(Item const& next, uint64 revision, uint32 priorAccount)
    {
        if (!IsWorldThread() || !Enabled() || !RpsWorldDecor::Store::Writable())
            return false;
        if (!revision && (!next.Key || next.Key != std::exchange(IssuedTradeItemId, 0)))
            return false;
        if ((next.Status == State::Stored && !HasTradeCapacity(next.Account))
            || Models::IsReserved(next.Decor) || (!revision && !CanOffer(next.Decor, false))
            || !Items.BeginTrade(next, revision, priorAccount))
            return false;
        InvalidateStock(priorAccount, next.Account);
        return true;
    }

    bool ReserveHome(Item const& next, uint64 revision)
    {
        if (!IsWorldThread() || !revision || Models::IsReserved(next.Decor))
            return false;
        // Homes only edit existing account copies. A return has no next placement.
        Item const* current = Items.Find(next.Key);
        if (!current || (current->Source != Origin::Personal && current->Source != Origin::Legacy)
            || (!current->Placed && !next.Placed)
            || (current->Placed && current->Placed->Location.Type != Area::House)
            || (next.Placed && next.Placed->Location.Type != Area::House)
            || !Items.Begin(next, revision))
            return false;
        if (!current->Placed)
            ++Versions[next.Account];
        return true;
    }

    void Forget(uint64 owner, uint64 id)
    {
        auto it = Previews.find(id);
        if (it != Previews.end() && it->second.Owner == owner)
            Previews.erase(it);
    }

    bool ResolveOffer(Row& data)
    {
        auto it = Previews.find(data.Id);
        if (it == Previews.end())
            return false;
        auto const& offer = it->second;
        if (offer.Owner != data.Owner || offer.Decor != data.Entry || offer.Account != data.BnetAccountId
            || !CanOffer(data.Entry, !offer.Key))
            return false;
        data.Service = !offer.Key;
        data.Dyes = offer.StaffColors;
        if (offer.Key)
        {
            auto const* item = StoredCopy(offer.Key, offer.Account, offer.Decor);
            if (!item || offer.Revision != item->Revision)
                return false;
            data.Dyes = item->Colors;
        }
        return true;
    }

    FormOption InspectPair(Row const& row)
    {
        if (!IsWorldThread() || row.Unmanaged || (row.Service && (!Models::Enabled() || !ConversionEnabled()))
            || (Models::IsReserved(row.Entry) && (!row.Service || !Models::IsModel(row.Entry))))
            return { PairStatus::Unavailable };
        auto const* item = Items.AtObject(row.Id);
        if (!item || row.Service != (item->Source == Origin::Staff) || !Matches(*item, row))
            return { PairStatus::Unavailable };
        if (!row.Service && item->Source != Origin::Personal)
            return { PairStatus::Legacy };
        if (!(row.Scale >= 0.1f && row.Scale <= 3.f))
            return { PairStatus::Scale };
        Pair const pair = CurrentPair(*item);
        if (!pair.Enabled)
            return { PairStatus::NoPair };
        return { PairStatus::Ready, pair.Go, pair.Version };
    }

    bool PrepareConversion(Row& row, bool toGo)
    {
        if (bool(row.GameObjectEntry) == toGo || (toGo && !ConversionEnabled()))
            return false;
        FormOption const pair = InspectPair(row);
        if (pair.Status != PairStatus::Ready)
            return false;
        row.GameObjectEntry = toGo ? pair.Go : 0;
        row.GameObjectPairVersion = toGo ? pair.Version : 0;
        return true;
    }

    bool Stage(CharacterDatabaseTransaction const& tx, Row const& row, bool removing, uint64 nonce, Batch& batch, BatchKind kind)
    {
        namespace Store = RpsWorldDecor::Store;
        bool const spawnGroup = kind == BatchKind::SpawnGroup;
        bool const wholeTree = spawnGroup || kind == BatchKind::DecorGroup;
        bool const detach = kind == BatchKind::Detach;
        bool const painting = kind == BatchKind::Dye;
        if (!IsWorldThread() || !nonce || row.Unmanaged
            || (painting && (!row.Revision || removing || row.GameObjectEntry || !batch.empty()))
            || (detach && (!Store::AutoDetachEnabled() || !row.Revision || row.ParentId || row.GameObjectEntry
                || row.SpawnGuid || removing != batch.empty()))
            || (Models::IsReserved(row.Entry) && (!row.Service || !Models::IsModel(row.Entry)
                || painting || row.Dyes != RpsWorldDecor::Dyes::Slots{}))
            || bool(row.GameObjectEntry) != bool(row.GameObjectPairVersion)
            || (row.SpawnGuid && (!row.GameObjectEntry || removing))
            || (row.GameObjectEntry && row.ParentId && !spawnGroup)
            || ((row.GameObjectEntry || spawnGroup) && !(row.Scale >= 0.1f && row.Scale <= 3.f)))
            return false;
        Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(row.Owner));
        if (!player || player->GetGUID().GetCounter() != row.Owner
            || ResolveWorldMode(*player) != (row.Service ? WorldMode::Service : WorldMode::Personal)
            || !RpsWorldDecor::CanEdit(*player, Position(row.X, row.Y, row.Z))
            || !RpsWorldDecor::ViewForPlacement(row.Owner, row.Map, row.Phase, row.Layers, Position(row.X, row.Y, row.Z)).Serial)
            return false;
        WorldSession const* session = player->GetSession();
        if (session->GetBattlenetAccountId() != row.BnetAccountId || session->GetAccountId() != row.GameAccountId)
            return false;
        if (wholeTree)
        {
            if (batch.empty() != !row.ParentId)
                return false;
            if (spawnGroup && (removing || !CanConvert(*player) || ((row.GameObjectEntry || row.Service) && !ConversionEnabled())
                || bool(row.SpawnGuid) != bool(row.GameObjectEntry) || (!row.Revision && !row.Service)))
                return false;
            // Decor batches either place a complete new tree from offers or
            // retire/return an existing one. Never use them for GO conversion.
            if (!spawnGroup && (row.SpawnGuid || row.GameObjectEntry || removing != bool(row.Revision)))
                return false;
            if (row.ParentId)
            {
                // A staged return no longer has a placement. In that case
                // use the still committed parent, restricted to this batch.
                Item const* parent = removing ? Items.AtObject(row.ParentId) : Items.StagedObject(row.ParentId);
                if (!parent || std::find(batch.begin(), batch.end(), parent->Key) == batch.end()
                    || parent->Placed->Placer != row.Owner || parent->Placed->Location != Location(row)
                    || (parent->Source == Origin::Staff) != row.Service
                    || (parent->Kind == Form::GameObject) != bool(row.GameObjectEntry))
                    return false;
            }
        }
        else if (row.ParentId)
        {
            auto const* parent = Store::Lookup(row.ParentId);
            if (!parent || parent->GameObjectEntry || !Store::CanUsePlacement(*player, *parent))
                return false;
        }

        Actor actor;
        actor.Character = row.Owner;
        actor.Account = row.BnetAccountId;
        actor.CanBuild = true;
        actor.Security = uint8(session->GetSecurity());
        actor.GmOn = actor.Library = row.Service;
        Request request;
        request.Location = Location(row);
        request.ScopeAllowed = true;
        // Creation has a quota reservation in Store. A return reuses an existing
        // account copy, so it never needs another inventory slot.
        request.Capacity = true;
        request.AuditId = nonce;
        request.Destination = { row.X, row.Y, row.Z };
        Change change;
        Item const* previous = nullptr;
        bool fromSpawn = false;
        if (!row.Revision)
        {
            auto it = Previews.find(row.Id);
            if (removing || row.GameObjectEntry || it == Previews.end() || it->second.Session != RpsWorldDecor::SessionId(*player)
                || it->second.Owner != row.Owner || it->second.Account != row.BnetAccountId || it->second.Decor != row.Entry
                || (row.Service && (it->second.StaffColors != row.Dyes
                    || (kind != BatchKind::DecorGroup && row.Dyes != RpsWorldDecor::Dyes::Slots{})))
                || bool(it->second.Key) == row.Service || !CanOffer(row.Entry, row.Service))
                return false;
            request.Op = Action::Place;
            request.NewObject = row.Id;
            if (row.Service)
                change = PlaceStaff(actor, (Id(1) << 63) + row.Id, row.Entry, request);
            else
            {
                auto const* copy = StoredCopy(it->second.Key, actor.Account, row.Entry);
                if (!copy || copy->Revision != it->second.Revision || copy->Colors != row.Dyes)
                    return false;
                request.ExpectedRevision = copy->Revision;
                change = Plan(actor, *copy, request);
            }
        }
        else
        {
            auto const* item = Items.AtObject(row.Id);
            auto const* old = Store::Lookup(row.Id);
            if (!item || !old || old->Revision != row.Revision || !Matches(*item, *old) || !Store::CanUsePlacement(*player, *old)
                || old->Entry != row.Entry || old->Owner != row.Owner || old->Service != row.Service || Location(*old) != Location(row))
                return false;
            if (detach && !CheckDetach(*player, *item, *old, row, batch))
                return false;
            previous = item;
            bool const converting = !removing && old->GameObjectEntry != row.GameObjectEntry;
            // A bound spawn is edited through .gobject. Its only transition
            // here imports the current pose and releases the binding.
            fromSpawn = old->SpawnGuid != 0;
            if (spawnGroup && (!converting || (!fromSpawn && !row.SpawnGuid) || old->ParentId != row.ParentId))
                return false;
            if (fromSpawn && (!converting || !old->GameObjectEntry || row.GameObjectEntry || row.SpawnGuid
                || row.GameAccountId != old->GameAccountId || row.BnetAccountId != old->BnetAccountId))
                return false;
            if (row.SpawnGuid && (!converting || old->GameObjectEntry))
                return false;
            if (removing && row.Service && old->GameObjectEntry)
                return false;
            // Don't remove an instance if the current client's catalog cannot
            // offer it again, including after a hotfix changes an exterior alias.
            if ((converting || (removing && !row.Service)) && !CanOffer(row.Entry, row.Service))
                return false;
            if (converting && (!CanConvert(*player) || ((row.GameObjectEntry || row.Service) && !ConversionEnabled())))
                return false;
            if (converting && !fromSpawn && (row.X != old->X || row.Y != old->Y || row.Z != old->Z || row.Scale != old->Scale
                || row.RotX != old->RotX || row.RotY != old->RotY || row.RotZ != old->RotZ || row.RotW != old->RotW))
                return false;
            // Only the payment-checked dye transaction may change colors.
            // Moves, group operations and form switches keep the exact copy.
            if (painting != (row.Dyes != old->Dyes) || (painting && (old->GameObjectEntry
                || row.ParentId != old->ParentId || row.X != old->X || row.Y != old->Y || row.Z != old->Z
                || row.Scale != old->Scale || row.RotX != old->RotX || row.RotY != old->RotY
                || row.RotZ != old->RotZ || row.RotW != old->RotW)))
                return false;
            if (converting || ((removing || row.Service) && old->GameObjectEntry))
            {
                request.Mapping = CurrentPair(*item);
                if (!request.Mapping.Enabled)
                    return false;
                request.NewObject = row.Id;
            }
            request.ExpectedRevision = item->Revision;
            request.Op = converting ? Action::Convert : !removing ? Action::Move : row.Service ? Action::DeleteObject : Action::Return;
            request.Attached = !wholeTree && !detach && (removing || converting || old->GameObjectEntry)
                && (old->ParentId || row.ParentId || !Store::Children(row.Id).empty());
            change = Plan(actor, *item, request);
        }
        if (!change)
            return false;
        Item& next = change.Next;
        if (next.Placed)
        {
            if (fromSpawn)
                next.Placed->Position = request.Destination;
            next.Placed->Rotation = { row.RotX, row.RotY, row.RotZ, row.RotW };
            next.Placed->Scale = row.Scale;
            next.Colors = row.Dyes;
        }
        if (!MatchesForm(next, row) || !Items.Begin(next, request.ExpectedRevision, fromSpawn))
            return false;
        AppendCollectionWrite(tx, row, next, request.ExpectedRevision, nonce, batch.empty(), previous, request.Mapping.File, spawnGroup);
        batch.push_back(next.Key);
        if (next.Account && !row.Revision)
            ++Versions[next.Account];
        return true;
    }

    // On a failed commit the world row alone cannot distinguish a rollback
    // from a stale collection. Run only on the failure path, while still locked.
    std::string CheckPreviousCopies(Batch const& batch, std::string const& query)
    {
        std::string tuples;
        for (auto key : batch)
            if (auto const* item = Items.Find(key))
            {
                if (!tuples.empty())
                    tuples += ',';
                tuples += Trinity::StringFormat("({},{},{},{},{},{},{},{},{},{},{})", key, item->Revision, uint32(item->Status),
                    item->Account, item->Decor, item->Colors[0], item->Colors[1], item->Colors[2],
                    uint32(item->Kind), item->Go, item->PairVersion);
            }
        if (tuples.empty())
        {
            // A fresh service group expects no pre-existing key, including
            // members other than the root. A single collision invalidates it.
            std::string keys;
            for (auto key : batch)
            {
                if (!keys.empty())
                    keys += ',';
                keys += std::to_string(key);
            }
            return Trinity::StringFormat("SELECT w.*, (SELECT COUNT(*) FROM rps_collection_item WHERE itemId IN ({})) AS priorCopies FROM ({}) w",
                keys.empty() ? "0" : keys, query);
        }
        return Trinity::StringFormat("SELECT w.*, (SELECT COUNT(*) FROM rps_collection_item WHERE "
            "(itemId,revision,state,bnetAccountId,decorEntry,dye0,dye1,dye2,form,goEntry,pairVersion) IN ({})) AS priorCopies FROM ({}) w", tuples, query);
    }

    void Finish(Batch const& batch, bool applied)
    {
        for (uint64 key : batch)
        {
            auto const [before, after] = Items.Finish(key, applied);
            InvalidateStock(before, after);
        }
    }
}

namespace RpsWorldDecor::Store
{
    namespace Collection = RpsCollection::World;
    using RpsCollection::WorldMode;

    bool CanUsePlacement(Player const& player, Record const& row)
    {
        if (Models::IsReserved(row.Entry) && (!RpsCollection::Enabled() || !row.Service || !Models::IsModel(row.Entry)))
            return false;
        if (!RpsCollection::Enabled())
            return true;
        if (RpsCollection::ResolveWorldMode(player) != (row.Service ? WorldMode::Service : WorldMode::Personal)
            || row.Owner != player.GetGUID().GetCounter())
            return false;
        auto const* item = Collection::Items.AtObject(row.Id);
        return item && Collection::MatchesForm(*item, row) && item->Placed->Placer == row.Owner && item->Decor == row.Entry
            && item->Placed->Location == Collection::Location(row)
            && (row.Service ? item->Source == RpsCollection::Origin::Staff
                : item->Account == player.GetSession()->GetBattlenetAccountId());
    }

    std::vector<StoredItem> AccountStock(Player const& player)
    {
        std::vector<StoredItem> result;
        if (RpsCollection::ResolveWorldMode(player) != WorldMode::Personal || !Writable())
            return result;
        uint32 const account = player.GetSession()->GetBattlenetAccountId();
        bool const trade = RpsCollection::Trade::CanStart(player);
        for (auto key : Collection::Items.Available(account))
        {
            auto const& item = *Collection::Items.Find(key);
            bool const canTrade = trade && RpsCollection::Trade::CanOffer(item, account, item.Revision)
                && !Models::IsReserved(item.Decor);
            result.push_back({ key, item.Decor, item.Colors, canTrade });
        }
        return result;
    }

    uint64 Offer(Player const& player, uint32 entry, uint64 key, Dyes::Slots staffColors)
    {
        if (RpsCollection::ResolveWorldMode(player) != (key ? WorldMode::Personal : WorldMode::Service)
            || (staffColors != Dyes::Slots{} && (key || RpsWorldDecor::Models::IsReserved(entry)))
            || !SessionId(player) || !Collection::CanOffer(entry, !key))
            return 0;
        uint64 const owner = player.GetGUID().GetCounter();
        uint32 const account = player.GetSession()->GetBattlenetAccountId();
        auto const* item = Collection::StoredCopy(key, account, entry);
        if (key && !item)
            return 0;
        uint64 const id = Reserve(owner);
        if (id)
            Collection::Previews.emplace(id, Collection::Preview{ owner, SessionId(player), key, item ? item->Revision : 0,
                account, entry, staffColors });
        return id;
    }

    bool MatchesOffer(uint64 owner, uint64 id, uint64 key)
    {
        auto it = Collection::Previews.find(id);
        if (it == Collection::Previews.end() || it->second.Owner != owner || it->second.Key != key)
            return false;
        auto const* item = Collection::StoredCopy(key, it->second.Account, it->second.Decor);
        return !key || (item && it->second.Revision == item->Revision);
    }
}
