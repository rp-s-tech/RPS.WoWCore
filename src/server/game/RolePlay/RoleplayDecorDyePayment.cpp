#include "RoleplayDecorDyePayment.h"
#include "RoleplayDecorDyeRecovery.h"
#include "DatabaseEnv.h"
#include "DB2Stores.h"
#include "HousingMgr.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "TradeData.h"
#include "WorldSession.h"
#include <algorithm>
#include <unordered_set>

namespace RpsWorldDecor::Dyes
{
    namespace
    {
        // A character draws from the same inventory across houses and plots.
        std::unordered_set<uint64> Charging;
    }

    HousingResult Payment::Prepare(Player& player, uint32 entry, Slots const& before,
        std::array<int32, 3> const& requested, bool service)
    {
        static_assert(MAX_HOUSING_DYE_SLOTS == 3);
        if (Charging.contains(player.GetGUID().GetCounter()) || Recovery::Pending(player.GetGUID().GetCounter())
            || !player.GetSession()->CheckHousingDecorThrottle())
            return HOUSING_RESULT_TOO_MANY_REQUESTS;
        for (std::size_t i = 0; i < _colors.size(); ++i)
        {
            if (requested[i] < 0)
                return HOUSING_RESULT_INVALID_INTERACTION;
            _colors[i] = uint32(requested[i]);
        }
        if (_colors == before)
            return HOUSING_RESULT_SUCCESS;

        auto const channels = sHousingMgr.GetDyeSlotsForDecor(entry);
        auto cost = Price(before, _colors, [&](std::size_t channel, uint32 colorId) -> uint32
        {
            // DyeColorCategoryID labels the slot. The client accepts every
            // palette on it, including two identical colors on sparse channels.
            auto const* color = sDyeColorStore.LookupEntry(colorId);
            if (!color || color->ItemID <= 0 || !std::ranges::any_of(channels, [channel](auto slot)
                { return slot && slot->Channel == int32(channel); }))
                return 0;
            return uint32(color->ItemID);
        });
        if (!cost)
            return HOUSING_RESULT_INVALID_INTERACTION;
        if (service || cost->empty())
            return HOUSING_RESULT_SUCCESS;
        if (!Recovery::Ready())
            return HOUSING_RESULT_DB_ERROR;

        _cost = *cost;
        return Collect(player) ? HOUSING_RESULT_SUCCESS : HOUSING_RESULT_MISSING_DYE;
    }

    bool Payment::Collect(Player& player)
    {
        _debits.clear();
        Cost cost = _cost;
        // IsInTrade covers acceptance only. An open trade already reserves
        // the offered GUID, including when it was added during a save.
        TradeData const* trade = player.GetTradeData();
        player.ForEachItem(ItemSearchLocation::Inventory | ItemSearchLocation::ReagentBank, [&](Item* item)
        {
            auto it = cost.find(item->GetEntry());
            if (it != cost.end() && !item->IsInTrade() && (!trade || !trade->HasItem(item->GetGUID())) && item->GetCount())
            {
                uint32 const amount = std::min(it->second, item->GetCount());
                _debits.push_back({ item, amount });
                if (!(it->second -= amount))
                    cost.erase(it);
            }
            return cost.empty() ? ItemSearchCallbackResult::Stop : ItemSearchCallbackResult::Continue;
        });
        return cost.empty();
    }

    bool Payment::FlushDirty(Player& player, std::function<void(bool)> done)
    {
        if (std::ranges::all_of(_debits, [](Debit const& debit) { return debit.Stack->GetState() == ITEM_UNCHANGED; }))
            return false;
        // A newly acquired stack has no durable preimage. Checkpoint the
        // native acquisition before reserving a scene or removing anything.
        std::map<uint64, ItemUpdateState> dirty;
        for (auto const& [item, amount] : _debits)
            if (item->GetState() != ITEM_UNCHANGED)
                dirty.emplace(item->GetGUID().GetCounter(), item->GetState());
        _debits.clear();
        auto const actor = player.GetGUID();
        Charging.insert(actor.GetCounter());
        Recovery::Flush(player, [actor, login = player.GetInGameTime(), dirty = std::move(dirty), done = std::move(done)](bool saved)
        {
            Charging.erase(actor.GetCounter());
            if (!saved)
            {
                // Native SaveToDB drains the queue before COMMIT. Requeue a
                // surviving acquisition by GUID, including a lost ACK. The
                // native REPLACE is idempotent on this exact item GUID.
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (current && current->GetInGameTime() == login)
                    current->ForEachItem(ItemSearchLocation::Inventory | ItemSearchLocation::ReagentBank, [&](Item* item)
                    {
                        auto it = dirty.find(item->GetGUID().GetCounter());
                        if (it != dirty.end() && (item->GetState() == ITEM_UNCHANGED || it->second == ITEM_NEW))
                            item->SetState(it->second, current);
                        return ItemSearchCallbackResult::Continue;
                    });
            }
            done(saved);
        });
        return true;
    }

    bool Payment::Recheck(Player& player)
    {
        return Collect(player) && std::ranges::all_of(_debits, [](Debit const& debit)
        {
            return debit.Stack->GetState() == ITEM_UNCHANGED;
        });
    }

    void Payment::Charge(Player& player, CharacterDatabaseTransaction const& tx, uint64 nonce)
    {
        if (_debits.empty())
            return;
        _owner = player.GetGUID().GetCounter();
        _login = player.GetInGameTime();
        Charging.insert(_owner);
        std::vector<Journal::Stack> stacks;
        for (auto const& [item, amount] : _debits)
            stacks.push_back({ item->GetGUID().GetCounter(), item->GetEntry(), item->GetCount(), amount });
        Recovery::Watch(player, _cost, nonce, tx, std::move(stacks));
        // Check the whole price before changing any stack. Saved counts are
        // absolute, allowing the normal inventory queue to retain its updates.
        for (auto const& [item, amount] : _debits)
        {
            uint32 take = amount;
            player.DestroyItemCount(item, take, true);
        }
        _debits.clear();
    }

    void Payment::Finish(Player* current, uint64 placement, bool applied, bool confirmedRollback)
    {
        if (!_owner || !Charging.erase(_owner))
            return;
        uint64 const actor = _owner;
        _owner = 0;
        bool const active = current && current->GetSession()
            && current->GetGUID().GetCounter() == actor && current->GetInGameTime() == _login
            && !current->GetSession()->PlayerLogout();
        if (!applied && active && !Recovery::Saving(actor))
        {
            // Until the first save, both the debit and its reversal still live
            // in the same inventory queue. Never mix partial bag and mail grants.
            if (confirmedRollback && _cost.size() == 1)
            {
                auto const [entry, amount] = *_cost.begin();
                ItemPosCountVec dest;
                if (current->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry, amount) == EQUIP_ERR_OK
                    && Recovery::RestoreInBags(actor, [&] { return current->AddItem(entry, amount); }))
                    return;
            }
            // A full bag or an indeterminate scene write goes through the
            // journal. Only a committed save can authorize the entire refund.
            Recovery::Flush(*current, [actor, placement](bool saved)
            {
                if (!saved)
                    TC_LOG_ERROR("housing", "Unconfirmed dye inventory save owner={} placement={}", actor, placement);
            });
        }
        Recovery::Release(actor, applied, active);
    }
}
