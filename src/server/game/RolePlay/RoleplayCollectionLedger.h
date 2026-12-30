#ifndef RPS_ROLEPLAY_COLLECTION_LEDGER_H
#define RPS_ROLEPLAY_COLLECTION_LEDGER_H

#include "RoleplayServerCollection.h"
#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RpsCollection
{
    // Applies to incoming trades only. A placement or return never creates a copy.
    constexpr Entry TradeOwnershipLimit = 5000;

    // WORLD only. Call Begin after planning and Finish once per accepted write.
    // Keep keys across callbacks, never pointers into a previous snapshot.
    class Ledger
    {
    public:
        bool Load(std::vector<Item> items)
        {
            if (!_pending.empty())
                return false;

            Ledger snapshot;
            snapshot._items.reserve(items.size());
            for (Item const& item : items)
            {
                if (!Supported(item) || !snapshot._items.emplace(item.Key, item).second)
                    return false;
                if (item.Placed && !snapshot.Reserve(*item.Placed, item.Key))
                    return false;
                if (item.Account)
                    snapshot._accounts[item.Account].push_back(item.Key);
            }

            // Catalog truncation and automatic selection rely on stable key order.
            for (auto& [account, keys] : snapshot._accounts)
                std::sort(keys.begin(), keys.end());
            *this = std::move(snapshot);
            return true;
        }

        Item const* Find(Id key) const
        {
            auto it = _items.find(key);
            return it == _items.end() ? nullptr : &it->second;
        }

        Item const* AtObject(Id object) const { return Lookup(0, object); }

        // A group import can attach to a parent that is being created in
        // this transaction. Never expose that reservation through AtObject.
        Item const* StagedObject(Id object) const
        {
            auto scene = _objects.find(0);
            if (scene == _objects.end())
                return nullptr;
            auto entry = scene->second.find(object);
            if (entry == scene->second.end())
                return nullptr;
            auto it = _pending.find(entry->second);
            return it != _pending.end() && it->second.Placed ? &it->second : nullptr;
        }

        Item const* AtHouse(Id property, Id object) const
        {
            return property ? Lookup(property, object) : nullptr;
        }

        std::vector<Id> Available(Entry account) const
        {
            std::vector<Id> keys;
            if (auto it = _accounts.find(account); it != _accounts.end())
                for (Id key : it->second)
                    if (_items.at(key).Status == State::Stored && !Pending(key))
                        keys.push_back(key);
            return keys;
        }

        bool Busy(Entry account) const
        {
            return std::any_of(_pending.begin(), _pending.end(), [this, account](auto const& pair)
            {
                if (pair.second.Account == account)
                    return true;
                // A trade keeps the seller in the committed snapshot until Finish.
                if (pair.second.Status != State::Stored)
                    return false;
                Item const* current = Find(pair.first);
                return current && current->Account == account;
            });
        }

        bool Pending(Id key) const { return _pending.contains(key); }

        bool HasTradeCapacity(Entry account, Id unloaded = 0) const
        {
            if (!account || unloaded >= TradeOwnershipLimit)
                return false;
            Id owned = unloaded;
            if (auto it = _accounts.find(account); it != _accounts.end())
                owned += it->second.size();
            if (owned >= TradeOwnershipLimit)
                return false;
            // Count incoming reservations, but never spend an outgoing slot
            // until its commit. A return already belongs to this account.
            for (auto const& [key, next] : _pending)
                if (next.Account == account && next.Status == State::Stored)
                    if (Item const* current = Find(key); !current || current->Account != account)
                        if (++owned >= TradeOwnershipLimit)
                            return false;
            return true;
        }

        bool Begin(Item const& next, Id expectedRevision, bool fromSpawn = false)
        {
            if (Pending(next.Key) || next.Revision != expectedRevision + 1)
                return false;

            Item const* current = Find(next.Key);
            if (!expectedRevision)
            {
                if (fromSpawn || current || next.Source != Origin::Staff || next.Account || next.Status != State::Placed || next.Kind != Form::Decor
                    || !Supported(next) || next.Author != next.Placed->Placer)
                    return false;
            }
            else if (!current || current->Revision != expectedRevision || !Transition(*current, next, fromSpawn))
                return false;

            if (next.Placed && (!current || !current->Placed) && !Reserve(*next.Placed, next.Key))
                return false;
            _pending.emplace(next.Key, next);
            return true;
        }

        // The ordinary scene writer cannot change ownership. Only a personal,
        // unplaced copy can move between accounts or be sold to a merchant.
        bool BeginTrade(Item const& next, Id expectedRevision, Entry priorAccount)
        {
            bool const retiring = next.Status == State::Retired;
            if (next.Source != Origin::Personal || (!retiring && next.Status != State::Stored)
                || next.Key >= (Id(1) << 63) || Pending(next.Key) || next.Revision != expectedRevision + 1)
                return false;

            // Retired rows keep the last owner and all stored-copy fields for audit.
            Item shelf = next;
            shelf.Status = State::Stored;
            if (!IsValidItem(shelf))
                return false;

            Item const* current = Find(next.Key);
            if (!expectedRevision)
            {
                // Merchant purchases create a clean copy without GO metadata.
                if (priorAccount || current || retiring
                    || next.Go || next.PairVersion || next.Colors != decltype(next.Colors){})
                    return false;
            }
            else
            {
                if (!current || current->Source != Origin::Personal || current->Status != State::Stored
                    || current->Account != priorAccount || current->Revision != expectedRevision
                    || next.Author != current->Author || next.Decor != current->Decor || next.Go != current->Go
                    || next.PairVersion != current->PairVersion || next.Colors != current->Colors)
                    return false;
                if (retiring != (next.Account == priorAccount))
                    return false;
            }
            _pending.emplace(next.Key, next);
            return true;
        }

        // Report both affected shelves even on rollback. Pending reservations
        // are invisible in Available, so ending one also invalidates offers.
        std::pair<Entry, Entry> Finish(Id key, bool success)
        {
            auto it = _pending.find(key);
            if (it == _pending.end())
                return {};

            Item const& next = it->second;
            Item const* current = Find(key);
            Entry const before = current ? current->Account : 0;
            Entry const after = next.Status == State::Retired ? 0 : next.Account;
            bool const shelf = (current && !current->Placed) || (!next.Placed && (success || !current));
            if (!success)
            {
                if (next.Placed && (!current || !current->Placed))
                    Release(*next.Placed);
            }
            else
            {
                if (current && current->Placed && !next.Placed)
                    Release(*current->Placed);
                if (before != after)
                {
                    if (before)
                    {
                        auto& keys = _accounts.at(before);
                        std::erase(keys, key);
                        if (keys.empty())
                            _accounts.erase(before);
                    }
                    if (after)
                    {
                        auto& keys = _accounts[after];
                        keys.insert(std::lower_bound(keys.begin(), keys.end(), key), key);
                    }
                }
                if (next.Status == State::Retired)
                    _items.erase(key);
                else
                    _items.insert_or_assign(key, next);
            }
            _pending.erase(it);
            return shelf ? std::pair{ before, after } : std::pair<Entry, Entry>{};
        }

    private:
        // World IDs are global across maps and forms. Interior IDs are local
        // to a nonzero property, even if several properties share a map.
        static Id Property(Placement const& placement)
        {
            return placement.Location.Type == Area::House ? placement.Location.Scene : 0;
        }

        bool Reserve(Placement const& placement, Id key)
        {
            return _objects[Property(placement)].emplace(placement.Object, key).second;
        }

        void Release(Placement const& placement)
        {
            auto scene = _objects.find(Property(placement));
            scene->second.erase(placement.Object);
            if (scene->second.empty())
                _objects.erase(scene);
        }

        Item const* Lookup(Id property, Id object) const
        {
            auto scene = _objects.find(property);
            if (scene == _objects.end())
                return nullptr;
            auto it = scene->second.find(object);
            if (it == scene->second.end())
                return nullptr;
            // A reserved object has no committed placement yet.
            Item const* item = Find(it->second);
            return item && item->Placed ? item : nullptr;
        }

        static bool Supported(Item const& item)
        {
            if (!IsValidItem(item) || item.Source == Origin::Bound)
                return false;
            if (item.Placed && item.Placed->Location.Type == Area::House)
                return item.Kind == Form::Decor && (item.Source == Origin::Personal || item.Source == Origin::Legacy);
            if (item.Source == Origin::Staff)
                return item.Decor != 0; // IsValidItem checks the projection. Real GO spawns stay outside this ledger.
            return item.Kind == Form::Decor || (item.Source == Origin::Personal && item.Placed && item.PairVersion);
        }

        static bool Transition(Item const& current, Item const& next, bool fromSpawn)
        {
            if (next.Author != current.Author || next.Account != current.Account || next.Source != current.Source
                || next.Decor != current.Decor)
                return false;

            // Staff projections pin their file only while in GO form. Personal
            // copies retain their mapping even when returned to storage.
            bool const convert = next.Kind != current.Kind;
            bool const staffConvert = convert && current.Source == Origin::Staff;
            // Only a bound world GO can bring a different pose back into the
            // same placement. Storage returns, home writes and new GOs cannot.
            if (fromSpawn && (current.Kind != Form::GameObject || next.Kind != Form::Decor
                || !current.Placed || current.Placed->Location.Type != Area::World || !next.Placed
                || next.Status != State::Placed || !(next.Placed->Scale >= 0.1f && next.Placed->Scale <= 3.f)))
                return false;
            // A GO preserves the decor palette, but cannot be painted in
            // that form. Only decor-to-decor edits may replace the colors.
            if ((current.Kind == Form::GameObject || next.Kind == Form::GameObject) && next.Colors != current.Colors)
                return false;
            if (convert && (!current.Placed
                || (staffConvert ? next.Status != State::Placed : current.Source != Origin::Personal)))
                return false;
            if (!staffConvert && ((next.Go != current.Go && (!convert || current.Go))
                || (next.PairVersion != current.PairVersion && (!convert || current.PairVersion))))
                return false;

            if (next.Status == State::Retired)
                return current.Source == Origin::Staff && current.Placed && !next.Placed && next.Colors == current.Colors;
            if (!Supported(next))
                return false;
            if (!current.Placed)
                return next.Placed && next.Colors == current.Colors;
            if (!next.Placed)
                return next.Colors == current.Colors;
            Placement const& from = *current.Placed;
            Placement const& to = *next.Placed;
            return from.Object == to.Object && from.Location == to.Location && from.Placer == to.Placer
                && (!convert || fromSpawn || (from.Position == to.Position && from.Rotation == to.Rotation && from.Scale == to.Scale));
        }

        std::unordered_map<Id, Item> _items;
        std::unordered_map<Id, std::unordered_map<Id, Id>> _objects; // property (0 for world) -> object -> key
        std::unordered_map<Entry, std::vector<Id>> _accounts;
        std::unordered_map<Id, Item> _pending;
    };
}

#endif
