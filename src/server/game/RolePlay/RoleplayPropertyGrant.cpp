#include "RoleplayPropertyGrant.h"
#include "RoleplayPropertyMarket.h"
#include "AccountMgr.h"
#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "Config.h"
#include "CryptoRandom.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <set>
#include <utility>

namespace RpsProperty::Market
{
namespace
{
    constexpr uint64 MaxBalance = 1'000'000'000'000;
    constexpr uint64 Day = 86400;
    uint32 WeeklyCap = 0;
    AsyncCallbackProcessor<TransactionCallback> Commits;
    QueryCallbackProcessor Checks;
    std::set<uint32> PendingAccounts;

    struct Reward
    {
        uint64 Owner, Issuer;
        uint32 Account, IssuerAccount, Amount;
        std::string Event;
        uint64 Week, Nonce;
    };

    bool ValidPermission()
    {
        auto permission = sAccountMgr->GetRBACPermission(rbac::RBAC_PERM_RPS_PROPERTY_GRANT);
        return permission && permission->GetName() == "Command: rps home grant";
    }

    // Restrict the only non-numeric SQL input and use the same key for all
    // spellings of a confirmed event, including retries after a reconnect.
    bool NormalizeEvent(std::string& event)
    {
        if (event.empty() || event.size() > 64)
            return false;
        for (char& ch : event)
        {
            if (ch >= 'A' && ch <= 'Z')
                ch = char(ch - 'A' + 'a');
            else if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '-' && ch != '_')
                return false;
        }
        return true;
    }

    Player* Connected(uint64 guid, uint32 account)
    {
        Player* player = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
        return player && player->GetSession()->GetBattlenetAccountId() == account ? player : nullptr;
    }

    void Verify(Reward const& reward)
    {
        // A lost commit acknowledgement is not proof of failure. Always look up
        // the immutable receipt, even if a different week has already begun.
        std::string query = Trinity::StringFormat(
            "SELECT g.ownerGuid,g.amount,g.nonce,g.balanceAfter,q.granted,w.balance FROM (SELECT 1) s "
            "LEFT JOIN rps_property_grant g ON g.bnetAccountId={} AND g.eventId='{}' "
            "LEFT JOIN rps_property_grant_week q ON q.bnetAccountId={} AND q.weekStart={} "
            "LEFT JOIN rps_property_trade_wallet w ON w.ownerGuid={}",
            reward.Account, reward.Event, reward.Account, reward.Week, reward.Owner);
        Checks.AddCallback(CharacterDatabase.AsyncQuery(query.c_str()).WithCallback([reward](QueryResult result)
        {
            PendingAccounts.erase(reward.Account);
            Player* issuer = Connected(reward.Issuer, reward.IssuerAccount);
            Field* row = result ? result->Fetch() : nullptr;
            bool const recorded = row && !row[0].IsNull();
            bool const same = recorded && row[0].GetUInt64() == reward.Owner && row[1].GetUInt32() == reward.Amount;
            bool const fresh = same && row[2].GetUInt64() == reward.Nonce;
            if (fresh)
                if (Player* recipient = Connected(reward.Owner, reward.Account))
                    ChatHandler(recipient->GetSession()).PSendSysMessage("Начислено %u жет. на жильё за событие %s. Баланс после выдачи — %llu жет.",
                        reward.Amount, reward.Event.c_str(), row[3].GetUInt64());
            if (!issuer)
                return;
            ChatHandler chat(issuer->GetSession());
            if (same)
                chat.PSendSysMessage("%s Событие %s, GUID персонажа %llu, сумма %u жет. Баланс после выдачи — %llu жет.",
                    fresh ? "Выдача подтверждена." : "Уже выдано. Повторного начисления нет.",
                    reward.Event.c_str(), reward.Owner, reward.Amount, row[3].GetUInt64());
            else if (recorded)
                chat.PSendSysMessage("За событие %s на этой учётной записи Battle.net уже выданы жетоны другому персонажу или в другой сумме. Повтор отклонён.", reward.Event.c_str());
            else if (row && !row[4].IsNull() && row[4].GetUInt32() > WeeklyCap - reward.Amount)
                chat.PSendSysMessage("Недельный лимит общий для всех персонажей Battle.net. Выдано %u из %u жет. Лимит обновится в понедельник в 00:00 UTC.", row[4].GetUInt32(), WeeklyCap);
            else if (row && !row[5].IsNull() && row[5].GetUInt64() > MaxBalance - reward.Amount)
                chat.SendSysMessage("Недостаточно места в кошельке получателя.");
            else
                chat.PSendSysMessage("Выдача не подтверждена. Для безопасного повтора сохраните GUID, сумму и ID события. Повторите .rps home grant %llu %u %s",
                    reward.Owner, reward.Amount, reward.Event.c_str());
        }));
    }

    void Credit(Reward const& reward)
    {
        auto tx = CharacterDatabase.BeginTransaction();
        tx->RequireSession();
        // Lock the allowance first (shared across alts), then the wallet.
        // Trading compares that wallet's revision at commit time.
        tx->PAppend("INSERT INTO rps_property_grant_week (bnetAccountId,weekStart) VALUES ({},{}) "
            "ON DUPLICATE KEY UPDATE granted=granted", reward.Account, reward.Week);
        tx->PAppend("INSERT INTO rps_property_trade_wallet (ownerGuid) VALUES ({}) "
            "ON DUPLICATE KEY UPDATE revision=revision", reward.Owner);
        tx->PAppend("INSERT INTO rps_property_grant "
            "(bnetAccountId,eventId,ownerGuid,issuerGuid,issuerAccountId,weekStart,amount,balanceBefore,balanceAfter,walletRevision,createdAt,nonce) "
            "SELECT q.bnetAccountId,'{}',w.ownerGuid,{},{},q.weekStart,{},w.balance,w.balance+{},w.revision+1,UNIX_TIMESTAMP(),{} "
            "FROM rps_property_grant_week q JOIN rps_property_trade_wallet w ON w.ownerGuid={} "
            "LEFT JOIN rps_property_grant g ON g.bnetAccountId=q.bnetAccountId AND g.eventId='{}' "
            "WHERE q.bnetAccountId={} AND q.weekStart={} AND g.eventId IS NULL "
            "AND q.granted<={} AND w.balance<={} AND w.revision<18446744073709551615",
            reward.Event, reward.Issuer, reward.IssuerAccount, reward.Amount, reward.Amount, reward.Nonce,
            reward.Owner, reward.Event, reward.Account, reward.Week, WeeklyCap - reward.Amount, MaxBalance - reward.Amount);
        // Only a new receipt changes the two locked rows. Both successful
        // updates always modify their row since the reward is strictly positive.
        tx->PAppend("UPDATE rps_property_trade_wallet SET balance=balance+{},revision=revision+1 "
            "WHERE ownerGuid={} AND ROW_COUNT()=1", reward.Amount, reward.Owner);
        tx->PAppend("UPDATE rps_property_grant_week SET granted=granted+{} "
            "WHERE bnetAccountId={} AND weekStart={} AND ROW_COUNT()=1", reward.Amount, reward.Account, reward.Week);
        Commits.AddCallback(CharacterDatabase.AsyncCommitTransaction(tx)).AfterComplete([reward](bool) { Verify(reward); });
    }
}

bool InitializeGrants()
{
    int32 const cap = sConfigMgr->GetIntDefault("Roleplay.Properties.Grants.WeeklyCap", 2, true);
    if (!ValidPermission() || cap <= 0)
    {
        TC_LOG_ERROR("housing", "RPS property grants disabled: check permission 3108 and weekly cap");
        return false;
    }
    QueryResult check = CharacterDatabase.Query(
        "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
        "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND "
        "((c.table_name='rps_property_grant_week' AND c.column_name IN ('bnetAccountId','weekStart','granted') "
        "AND (c.column_key='PRI')=(c.column_name IN ('bnetAccountId','weekStart'))) OR "
        "(c.table_name='rps_property_grant' AND c.column_name IN ('bnetAccountId','eventId','ownerGuid','issuerGuid',"
        "'issuerAccountId','weekStart','amount','balanceBefore','balanceAfter','walletRevision','createdAt','nonce') "
        "AND (c.column_key='PRI')=(c.column_name IN ('bnetAccountId','eventId'))))");
    if (!check || check->Fetch()[0].GetUInt64() != 15)
    {
        TC_LOG_ERROR("housing", "RPS property grants disabled: missing or invalid event grant migration");
        return false;
    }
    WeeklyCap = uint32(cap);
    return true;
}

void UpdateGrants()
{
    Commits.ProcessReadyCallbacks();
    Checks.ProcessReadyCallbacks();
}

bool GrantTokens(ChatHandler* handler, uint64 owner, uint32 amount, std::string eventId)
{
    if (!handler->GetPlayer() || !handler->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_GRANT) || !ValidPermission())
        return false;
    if (!GrantsEnabled() || !TradeEnabled() || !WeeklyCap)
        handler->SendSysMessage("Выдача жетонов на жильё отключена. Проверьте настройки Trade, Grants и недельный лимит.");
    else if (!owner || !amount || amount > WeeklyCap || !NormalizeEvent(eventId))
    {
        handler->PSendSysMessage(".rps home grant <GUID персонажа> <1–%u> <ID события> — выдать жетоны на жильё игроку в сети с другой учётной записи Battle.net.", WeeklyCap);
        handler->SendSysMessage("ID события — 1–64 символа без пробелов. Допустимы латинские буквы, цифры, дефис и подчёркивание. Регистр не учитывается.");
        handler->PSendSysMessage("Одна выдача за событие на Battle.net. Лимит — %u жет. в неделю с понедельника 00:00 UTC. Команда выполняется сразу.", WeeklyCap);
    }
    else
    {
        Player* target = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(owner));
        uint32 const account = target ? target->GetSession()->GetBattlenetAccountId() : 0;
        uint32 const issuerAccount = handler->GetSession()->GetBattlenetAccountId();
        if (!target || !account || !issuerAccount || target->GetGUID().GetCounter() != owner
            || target->GetSession()->PlayerDisconnected() || target->GetSession()->isLogingOut())
            handler->SendSysMessage("Проверьте числовой GUID персонажа. Получатель должен быть в игре. Обоим участникам нужны учётные записи Battle.net.");
        else if (account == issuerAccount)
            handler->SendSysMessage("Нельзя выдавать жетоны себе или другому персонажу своей учётной записи Battle.net.");
        else if (!PendingAccounts.insert(account).second)
            handler->SendSysMessage("По этой учётной записи ещё проверяется предыдущая выдача. Дождитесь результата.");
        else
        {
            // Unix epoch began on Thursday. Shift the boundary to Monday UTC.
            uint64 const week = (uint64(GameTime::GetGameTime()) + 3 * Day) / (7 * Day) * (7 * Day) - 3 * Day;
            uint64 nonce;
            Trinity::Crypto::GetRandomBytes(reinterpret_cast<uint8*>(&nonce), sizeof(nonce));
            Credit({owner, handler->GetPlayer()->GetGUID().GetCounter(), account, issuerAccount, amount, std::move(eventId), week, nonce});
            handler->PSendSysMessage("Проверяю выдачу %u жет. персонажу с GUID %llu. Дождитесь подтверждения.", amount, owner);
        }
    }
    return true;
}
}
