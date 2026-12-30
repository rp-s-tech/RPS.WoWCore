#include "RoleplayDecorDyeRecovery.h"
#include "RoleplayDecorDyeJournal.h"
#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

namespace RpsWorldDecor::Dyes::Recovery
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        struct WatchEntry
        {
            uint32 Login;
            Journal::Entry Payment;
            std::vector<Journal::Stack> Stacks;
            bool Saving = false;
        };

        std::atomic<bool> Active{false};
        std::mutex Mutex;
        std::map<uint64, WatchEntry> Watching;
        std::multimap<Clock::time_point, WatchEntry> Retries;
        AsyncCallbackProcessor<TransactionCallback> Saves;
        bool Enabled = false;
        bool Scanning = false;
        Journal::Key Cursor{};
        Clock::time_point Next{};

        void Reconcile(WatchEntry watch)
        {
            auto const key = watch.Payment.Id;
            Journal::Check(key, [watch = std::move(watch), key](bool read, bool recorded)
            {
                if (recorded)
                {
                    Release(key.first, false);
                    return;
                }
                if (!read)
                {
                    Retries.emplace(Clock::now() + std::chrono::seconds(5), watch);
                    return;
                }
                // If the player left, only a durable save may authorize a
                // refund. An unsaved debit is already gone on the next login.
                Player* current = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(key.first));
                if (!current || current->GetInGameTime() != watch.Login || !current->GetSession()
                    || current->GetSession()->PlayerLogout())
                    return Release(key.first, false);
                Journal::Repair(watch.Payment, watch.Stacks, [key](bool saved)
                {
                    Release(key.first, false);
                    if (!saved)
                        TC_LOG_ERROR("housing", "Unconfirmed dye debit repair owner={} nonce={}: check journal and inventory",
                            key.first, key.second);
                });
            });
        }

        void Recover(std::vector<Journal::Entry> rows)
        {
            Scanning = false;
            Cursor = rows.size() == Journal::BatchSize ? rows.back().Id : Journal::Key{};
            if (Cursor.first)
                Next = {};
            for (auto const& row : rows)
            {
                auto const& [first, second, third] = row.Items;
                if (!row.Id.first || !row.Id.second || !first || (second && second < first)
                    || (third && (!second || third < second)))
                {
                    TC_LOG_ERROR("housing", "Malformed dye payment owner={} nonce={}", row.Id.first, row.Id.second);
                    continue;
                }
                Cost refund;
                for (uint32 item : row.Items)
                    if (item)
                        ++refund[item];
                Journal::Deliver(row, refund, [owner = row.Id.first]
                {
                    Player* current = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(owner));
                    if (current && current->GetSession() && !current->GetSession()->PlayerLogout())
                        ChatHandler(current->GetSession()).SendSysMessage("Красители за отменённую покраску отправлены по почте. "
                            "Если письмо ещё не отображается, перезайдите на персонажа.");
                });
            }
        }
    }

    void Initialize()
    {
        Enabled = Journal::Installed();
        Next = {};
    }

    bool Ready() { return Enabled; }

    void Flush(Player& player, std::function<void(bool)> done)
    {
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        player.SaveInventoryAndGoldToDB(tx);
        Saves.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(std::move(done));
    }

    void Watch(Player const& player, Cost const& cost, uint64 nonce, CharacterDatabaseTransaction const& tx,
        std::vector<Journal::Stack> stacks)
    {
        // Price contains at most one unit per changed, non-zero channel.
        Journal::Entry entry{ {player.GetGUID().GetCounter(), nonce} };
        std::size_t channel = 0;
        for (auto const& [item, amount] : cost)
            for (uint32 i = 0; i < amount; ++i)
                entry.Items.at(channel++) = item;
        Journal::Applied(tx, entry);
        for (auto const& stack : stacks)
            Journal::Debit(tx, entry.Id.first, stack);
        std::lock_guard lock(Mutex);
        Watching.emplace(entry.Id.first, WatchEntry{player.GetInGameTime(), entry, std::move(stacks)});
        Active.store(true, std::memory_order_release);
    }

    void RecordSave(Player const& player, CharacterDatabaseTransaction const& tx)
    {
        if (!Active.load(std::memory_order_acquire))
            return;
        std::lock_guard lock(Mutex);
        auto it = Watching.find(player.GetGUID().GetCounter());
        if (it == Watching.end() || it->second.Login != player.GetInGameTime())
            return;
        // A later save only proves the same debit when it persists each
        // charged stack again. Never issue credit for an empty queue.
        if (it->second.Saving && !std::ranges::all_of(it->second.Stacks, [&](Journal::Stack const& stack)
        {
            auto const* item = player.GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(stack.Guid));
            return item && item->GetEntry() == stack.ItemId && item->GetState() == ITEM_CHANGED;
        }))
            return;
        Journal::Saved(tx, it->second.Payment);
        it->second.Saving = true;
    }

    bool Saving(uint64 owner)
    {
        std::lock_guard lock(Mutex);
        auto it = Watching.find(owner);
        return it != Watching.end() && it->second.Saving;
    }

    bool Pending(uint64 owner)
    {
        if (!Active.load(std::memory_order_acquire))
            return false;
        std::lock_guard lock(Mutex);
        return Watching.contains(owner);
    }

    bool RestoreInBags(uint64 owner, std::function<bool()> restore)
    {
        std::unique_lock lock(Mutex);
        auto it = Watching.find(owner);
        if (it == Watching.end() || it->second.Saving)
            return false;
        // A script may save during AddItem. Detach first, so that a save
        // containing both the charge and the refund never records a debit.
        auto watch = Watching.extract(it);
        lock.unlock();
        bool const restored = restore();
        lock.lock();
        if (!restored)
            Watching.insert(std::move(watch));
        Active.store(!Watching.empty(), std::memory_order_release);
        return restored;
    }

    void Release(uint64 owner, bool applied, bool reconcile)
    {
        std::unique_lock lock(Mutex);
        auto it = Watching.find(owner);
        if (!applied && reconcile && it != Watching.end() && it->second.Saving)
        {
            auto watch = it->second;
            lock.unlock();
            Reconcile(std::move(watch));
            return;
        }
        Watching.erase(owner);
        Active.store(!Watching.empty(), std::memory_order_release);
        lock.unlock();
        if (!applied)
            Next = {};
    }

    void Update()
    {
        if (!Enabled)
            return;
        Saves.ProcessReadyCallbacks();
        Journal::Update();
        auto const now = Clock::now();
        while (!Retries.empty() && Retries.begin()->first <= now)
            Reconcile(std::move(Retries.extract(Retries.begin()).mapped()));
        if (Scanning || Next > now || Journal::Busy())
            return;
        Scanning = true;
        Next = now + std::chrono::seconds(30);
        Journal::Scan(Cursor, Recover);
    }
}
