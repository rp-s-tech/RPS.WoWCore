#include "RoleplayDecorDyeJournal.h"
#include "RoleplayWorldDecorLinks.h"
#include "AsyncCallbackProcessor.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "Log.h"
#include "Mail.h"
#include "StringFormat.h"
#include <memory>

namespace RpsWorldDecor::Dyes::Journal
{
    namespace
    {
        QueryCallbackProcessor Checks;
        AsyncCallbackProcessor<TransactionCallback> Transfers;

        void Append(CharacterDatabaseTransaction const& tx, Entry const& entry, bool applied, bool allowExisting = false)
        {
            // The first committed writer owns the payment. If an inventory
            // save wins, the duplicate key must roll back the scene transaction
            // BEFORE its absolute stack writes. Later saves are always no-ops.
            tx->RequireSession();
            tx->PAppend("INSERT INTO rps_decor_dye_payment(actorGuid,nonce,item0,item1,item2,state,createdAt) "
                "VALUES ({},{},{},{},{},{},UNIX_TIMESTAMP()){}", entry.Id.first, entry.Id.second,
                entry.Items[0], entry.Items[1], entry.Items[2], applied ? 1 : 0,
                allowExisting ? " ON DUPLICATE KEY UPDATE nonce=nonce" : "");
        }
    }

    bool Installed()
    {
        auto result = CharacterDatabase.Query(
            "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
            "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
            "WHERE c.table_schema=DATABASE() AND c.table_name='rps_decor_dye_payment' AND t.engine='InnoDB' "
            "AND (SELECT COUNT(*) FROM information_schema.tables WHERE table_schema=DATABASE() AND engine='InnoDB' "
            "AND table_name IN ('rps_world_decor_guard','item_instance','character_inventory','mail','mail_items'))=5 AND "
            "(SELECT GROUP_CONCAT(column_name ORDER BY seq_in_index) FROM information_schema.statistics "
            "WHERE table_schema=DATABASE() AND table_name='rps_world_decor_guard' AND index_name='PRIMARY')='id' "
            "AND c.is_nullable='NO' AND c.column_type LIKE '%unsigned' AND "
            "((c.column_name IN ('actorGuid','nonce','createdAt') AND c.data_type='bigint') OR "
            "(c.column_name IN ('item0','item1','item2') AND c.data_type='int') OR "
            "(c.column_name='state' AND c.data_type='tinyint')) AND "
            "(SELECT GROUP_CONCAT(column_name ORDER BY seq_in_index) FROM information_schema.statistics "
            "WHERE table_schema=DATABASE() AND table_name='rps_decor_dye_payment' AND index_name='PRIMARY')='actorGuid,nonce' "
            "AND (SELECT GROUP_CONCAT(column_name ORDER BY seq_in_index) FROM information_schema.statistics "
            "WHERE table_schema=DATABASE() AND table_name='rps_decor_dye_payment' AND index_name='idx_dye_recovery')='state,actorGuid,nonce'");
        return result && result->Fetch()[0].GetUInt64() == 7;
    }

    void Applied(CharacterDatabaseTransaction const& tx, Entry const& entry)
    {
        Append(tx, entry, true);
    }

    void Saved(CharacterDatabaseTransaction const& tx, Entry const& entry)
    {
        Append(tx, entry, false, true);
    }

    void Debit(CharacterDatabaseTransaction const& tx, uint64 owner, Stack const& stack)
    {
        auto const& [guid, item, before, amount] = stack;
        tx->PAppend("INSERT INTO rps_world_decor_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
            "WHERE NOT EXISTS (SELECT 1 FROM item_instance i JOIN character_inventory c ON c.item=i.guid "
            "WHERE i.guid={} AND i.owner_guid={} AND c.guid=i.owner_guid AND i.itemEntry={} "
            "AND i.count={} FOR UPDATE)", guid, owner, item, before);
        if (before > amount)
            tx->PAppend("UPDATE item_instance SET count={} WHERE guid={} AND itemEntry={} AND owner_guid={}",
                before - amount, guid, item, owner);
        else
        {
            Item::DeleteFromInventoryDB(tx, guid);
            Item::DeleteFromDB(tx, guid);
        }
    }

    void Check(Key key, std::function<void(bool, bool)> done)
    {
        auto sql = Trinity::StringFormat("SELECT COUNT(*) FROM rps_decor_dye_payment WHERE actorGuid={} AND nonce={}",
            key.first, key.second);
        Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([done = std::move(done)](QueryResult result)
        {
            done(bool(result), result && result->Fetch()[0].GetUInt64() != 0);
        }));
    }

    void Repair(Entry const& entry, std::vector<Stack> const& stacks, std::function<void(bool)> done)
    {
        // A failed native save might already have drained its update queue.
        // Claim the same unique key before applying exactly the original debit.
        // A late save, scene commit or mail makes this transaction roll back.
        auto tx = CharacterDatabase.BeginTransaction();
        Append(tx, entry, false);
        for (auto const& stack : stacks)
            Debit(tx, entry.Id.first, stack);
        Transfers.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete(std::move(done));
    }

    void Scan(Key after, std::function<void(std::vector<Entry>)> receive)
    {
        auto sql = Trinity::StringFormat("SELECT actorGuid,nonce,item0,item1,item2 FROM rps_decor_dye_payment "
            "WHERE state=0 AND (actorGuid>{} OR (actorGuid={} AND nonce>{})) ORDER BY actorGuid,nonce LIMIT {}",
            after.first, after.first, after.second, BatchSize);
        Checks.AddCallback(CharacterDatabase.AsyncQuery(sql.c_str()).WithCallback([receive = std::move(receive)](QueryResult result)
        {
            std::vector<Entry> rows;
            if (result)
            {
                do
                {
                    Field const* row = result->Fetch();
                    rows.push_back({ {row[0].GetUInt64(), row[1].GetUInt64()},
                        {row[2].GetUInt32(), row[3].GetUInt32(), row[4].GetUInt32()} });
                } while (result->NextRow());
            }
            receive(std::move(rows));
        }));
    }

    void Deliver(Entry const& entry, Cost const& cost, std::function<void()> delivered)
    {
        std::vector<std::unique_ptr<Item>> items;
        for (auto const& [id, amount] : cost)
        {
            auto& item = items.emplace_back(Item::CreateItem(id, amount, ItemContext::NONE));
            if (!item || item->GetCount() != amount)
            {
                TC_LOG_ERROR("housing", "Pending dye refund owner={} nonce={}: cannot create {}x{}", entry.Id.first, entry.Id.second, id, amount);
                return;
            }
        }

        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        tx->PAppend("UPDATE rps_decor_dye_payment SET state=2 WHERE actorGuid={} AND nonce={} "
            "AND item0={} AND item1={} AND item2={} AND state=0", entry.Id.first, entry.Id.second,
            entry.Items[0], entry.Items[1], entry.Items[2]);
        Links::Guard(tx);
        MailDraft mail("Возврат красителей", "Не удалось сохранить окраску декора. Мы вернули потраченные красители.");
        for (auto& item : items)
        {
            item->SaveToDB(tx);
            mail.AddItem(item.release());
        }
        // Do not change a later session's mail cache ahead of the commit.
        mail.SendMailTo(tx, MailReceiver(entry.Id.first), MailSender(MAIL_CREATURE, 34337));
        Transfers.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([id = entry.Id, delivered = std::move(delivered)](bool acknowledged)
        {
            if (!acknowledged)
                TC_LOG_ERROR("housing", "Unconfirmed dye refund owner={} nonce={}: journal will be rechecked", id.first, id.second);
            else
                delivered();
        });
    }

    bool Busy() { return !Transfers.Empty(); }

    void Update()
    {
        Transfers.ProcessReadyCallbacks();
        Checks.ProcessReadyCallbacks();
    }
}
