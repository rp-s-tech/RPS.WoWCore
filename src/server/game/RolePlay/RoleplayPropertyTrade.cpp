#include "RoleplayPropertyTrade.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayPropertyFurnishing.h"
#include "RoleplayPropertyHandover.h"
#include "RoleplayPropertyRecoveryRefund.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyTransfer.h"
#include "RoleplayPropertyWmo.h"
#include "AsyncCallbackProcessor.h"
#include "Chat.h"
#include "CryptoRandom.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Log.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <charconv>
#include <limits>
#include <utility>

namespace RpsProperty::Market
{
namespace
{
// WORLD owns all of the following state. A quote is short-lived and valid only
// at its original endpoint. Its receipt remains queryable after a reconnect.
constexpr uint64 Day = 86400;
constexpr uint64 ConfirmationSeconds = 30;
constexpr uint64 MaxBalance = 1'000'000'000'000;
bool StarterReady = false;
using Handover::Quote;

QueryCallbackProcessor Reads;
std::map<uint64, Quote> Quotes;
std::map<uint64, uint64> Pending; // character -> in-flight receipt
std::map<uint64, uint64> Quoting; // character -> outstanding wallet lookup

uint64 Now() { return uint64(GameTime::GetGameTime()); }

uint64 NewId()
{
    uint64 id;
    do
        Trinity::Crypto::GetRandomBytes(reinterpret_cast<uint8*>(&id), sizeof(id));
    while (!id);
    return id;
}

uint64 ReadId(Request const& request, char const* key)
{
    auto itr = request.Args.find(key);
    if (itr == request.Args.end() || itr->second.empty() || itr->second.front() == '0')
        return 0;
    std::string const& text = itr->second;
    uint64 value = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? value : 0;
}

Player* Online(uint64 owner, uint32 account)
{
    Player* actor = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(owner));
    return actor && actor->GetSession()->GetBattlenetAccountId() == account ? actor : nullptr;
}

char const* Operation(RouteFlag action)
{
    switch (action)
    {
        case Buy: return "buy";
        case Renew: return "renew";
        case Sell: return "sell";
        case Park: return "park";
        case Resume: return "resume";
        default: return "";
    }
}

bool ReserveOperation(RouteFlag action) { return action == Park || action == Resume; }
bool RetiresScene(RouteFlag action) { return action == Sell || action == Park; }
bool CreatesScene(RouteFlag action) { return action == Buy || action == Resume; }

std::string Validate(Player const& player, Unit const& unit, Quote const& quote)
{
    RouteFlag required = ReserveOperation(quote.Action) ? Enter : quote.Action;
    if (!TradeEnabled() || Store::Busy(unit.Id) || !quote.Session || quote.UnitId != unit.Id || quote.PropertyId != unit.PropertyId ||
        quote.TemplateId != unit.TemplateId || quote.MapId != unit.MapId || quote.Contract != unit.Contract || quote.Price != unit.Price ||
        quote.Revision != unit.Revision || quote.Generation != unit.Generation ||
        quote.Account != player.GetSession()->GetBattlenetAccountId() || quote.Owner != player.GetGUID().GetCounter() ||
        !HasService(player, unit, quote.Source, required))
        return "Маршрут или условия сделки изменились. Откройте карточку заново.";
    if (!player.IsAlive() || player.IsBeingTeleported() || player.IsInCombat() || player.GetTransport() ||
        player.IsInFlight() || player.GetActivePropertyId() || player.GetInstanceId())
        return "Для сделки подойдите к входу или распорядителю вне боя и транспорта.";
    if (!InteriorsEnabled() && (unit.Id != unit.TemplateId || unit.Contract || quote.InteriorId))
        return "Перенос интерьеров и новые виды владения пока отключены.";
    if (!Handover::Valid(player, unit, quote))
        return "Предложение или условия передачи изменились. Проверьте адрес и обоих участников у входа.";
    if ((RetiresScene(quote.Action) || quote.OfferId) && unit.PropertyId && RpsCollection::Home::Occupied(unit.PropertyId))
        return "Сначала верните все вещи из серверной коллекции на склад и дождитесь завершения сохранения.";
    if (unit.Contract > 2 || unit.Price > 1'000'000'000 || unit.Rent > 1'000'000'000 ||
        unit.Refund > unit.Price || unit.Generation == std::numeric_limits<uint32>::max() ||
        unit.Revision == std::numeric_limits<uint32>::max())
        return "Проверьте условия сделки у распорядителя.";
    if (unit.Contract)
    {
        if (quote.Action != Buy && !ReserveOperation(quote.Action))
            return "Бессрочный дом нельзя продлить или продать.";
        if (unit.Rent || unit.Refund || unit.Days || unit.MaxDays || unit.GraceDays || unit.PaidUntil ||
            (unit.Contract == 1 ? !unit.Price : unit.Price != 0))
            return "Неверные условия бессрочного владения.";
        if (unit.Contract == 2 && quote.Action == Buy && !StarterEnabled())
            return "Выдача стартового жилья сейчас недоступна.";
        if (ReserveOperation(quote.Action) && (unit.Owner != quote.Owner || quote.Amount))
            return "Переносить в резерв и восстанавливать дом может только его владелец.";
        if (quote.Action == Park && (unit.Generation + 1 == std::numeric_limits<uint32>::max() ||
            unit.Revision + 1 == std::numeric_limits<uint32>::max()))
            return "Исчерпан лимит версий для последующего восстановления дома.";
    }
    else
    {
        if (ReserveOperation(quote.Action))
            return "В резерв можно перенести только бессрочный дом.";
        if (!unit.Price || !unit.Rent || !unit.Days || unit.Days > 365 || unit.MaxDays < unit.Days ||
            unit.MaxDays > 3650 || unit.GraceDays > 365)
            return "Проверьте сроки и стоимость договора.";
        // Existing contracts retain their original price, refund and grace period.
        if (quote.Action == Buy && (unit.Price - unit.Refund < unit.Rent || unit.MaxDays == unit.Days || unit.GraceDays >= unit.Days))
            return "Для новой покупки распорядителю нужно обновить условия договора.";
    }
    Record const* source = Lookup(unit.TemplateId);
    bool release = RetiresScene(quote.Action) && InteriorsEnabled();
    if (!source || source->MapId != unit.MapId ||
        (!release && unit.MapId == MapManager::PropertyWmoMapId && (!WmoEnabled() || !Wmo::HasShell(unit.TemplateId))))
        return "Интерьер пока не готов.";
    if (quote.Action == Resume)
    {
        if (unit.Status != Parked || unit.PropertyId || !unit.Keys.empty() || unit.Access)
            return "Дом не находится в резерве.";
        if (!FindProfile(player))
            return "Для восстановления нужен свободный профиль дома на учётной записи.";
        return {};
    }
    if (quote.Action == Buy)
    {
        if (quote.Amount != unit.Price || (!quote.OfferId && (unit.Status != Listed || unit.Owner || unit.PropertyId)))
            return "Дом больше не продаётся.";
        uint32 reachable = 0;
        for (Route const& route : unit.Routes)
        {
            float x, y, z;
            if (CanBind(route.Source) && Locate(player, route.Source, x, y, z))
                reachable |= route.Flags;
        }
        if (!(reachable & Enter) || (!unit.Contract && (!(reachable & Renew) || !(reachable & Sell))))
            return "Не все места входа, продления и выкупа доступны. Жетоны не списаны.";
        if (!FindProfile(player))
            return "Нет свободного профиля дома на учётной записи.";
        return {};
    }

    Record const* owned = Lookup(unit.PropertyId);
    if (unit.Status != Owned || unit.Owner != quote.Owner || !owned || owned->Owner != quote.Owner ||
        owned->Account != quote.Account || owned->MapId != unit.MapId || (!unit.Contract && !unit.PaidUntil))
        return "У вас нет действующего договора на это помещение.";
    if (quote.Action == Park)
        return {};
    uint64 now = Now();
    if (quote.Action == Renew)
    {
        if (ExpiredForRelease(unit, now))
            return "Льготный срок продления истёк.";
        if ((quote.PaidUntil && quote.PaidUntil <= now) ||
            (unit.Id != unit.TemplateId && unit.PaidUntil <= now && now - unit.PaidUntil >= unit.Days * Day))
            return "После продления срок уже истёк бы. Обратитесь к распорядителю.";
        if (unit.Rent != quote.Amount || unit.PaidUntil > now + (unit.MaxDays - unit.Days) * Day)
            return "Продление превысит предел предоплаты или изменился тариф.";
    }
    else
    {
        if ((!release && unit.PaidUntil <= now) || unit.Refund != quote.Amount)
            return "Срок владения истёк или изменилась сумма выкупа.";
    }
    return {};
}

Response Status(uint64 id, std::string const& state, std::string const& message)
{
    Response result;
    result.Data = { { "quoteId", std::to_string(id) }, { "status", state }, { "message", message } };
    return result;
}

void ReadReceipts(Player& player, Request const& request, uint64 id)
{
    uint64 owner = player.GetGUID().GetCounter();
    uint32 account = player.GetSession()->GetBattlenetAccountId();
    if (id && Pending.contains(owner) && Pending.at(owner) == id)
        return Reply(player, request, Status(id, "pending", "Проверяем платёж."));
    Response invitation;
    if (id && Handover::Offered(player, id, invitation))
        return Reply(player, request, std::move(invitation));

    // Older databases have only the original receipt. Never name optional
    // tables in their queries, even when reading history after a rollback.
    char const* paid = Refund::Available() ? "(SELECT d.totalAmount-d.remaining FROM rps_property_refund d "
        "WHERE d.quoteId=r.quoteId AND d.propertyId=r.propertyId AND d.ownerGuid=r.ownerGuid "
        "AND d.bnetAccountId=r.bnetAccountId)" : "NULL";
    char const* remaining = Refund::Available() ? "(SELECT d.remaining FROM rps_property_refund d "
        "WHERE d.quoteId=r.quoteId AND d.propertyId=r.propertyId AND d.ownerGuid=r.ownerGuid "
        "AND d.bnetAccountId=r.bnetAccountId)" : "NULL";
    std::string query = Trinity::StringFormat(
        "SELECT r.quoteId,r.operation,r.amount,r.balanceAfter,r.unitId,r.paidUntil,r.createdAt,r.balanceBefore,"
        "{} AS refundPaid,{} AS refundRemaining FROM (SELECT 1) s LEFT JOIN rps_property_trade_receipt r "
        "ON r.ownerGuid={} AND r.bnetAccountId={}", paid, remaining, owner, account);
    if (id)
        query += " AND r.quoteId=" + std::to_string(id);
    if (request.UnitId)
        query += " AND r.unitId=" + std::to_string(request.UnitId);
    query += " ORDER BY r.createdAt DESC,r.quoteId DESC LIMIT 20";
    Reads.AddCallback(CharacterDatabase.AsyncQuery(query.c_str()).WithCallback([owner, account, request, id](QueryResult result)
    {
        Player* actor = Online(owner, account);
        if (!actor)
            return;
        if (!result)
        {
            if (id)
                return Reply(*actor, request, Status(id, "unknown", "Статус платежа пока неизвестен."));
            return Reply(*actor, request, {}, "Не удалось получить журнал платежей.");
        }
        Response response;
        do
        {
            Field* row = result->Fetch();
            if (row[0].IsNull())
                break;
            Fields entry{
                { "quoteId", std::to_string(row[0].GetUInt64()) }, { "action", row[1].GetString() },
                { "amount", std::to_string(row[2].GetUInt32()) }, { "balance", std::to_string(row[3].GetUInt64()) },
                { "unitId", std::to_string(row[4].GetUInt64()) }, { "paidUntil", std::to_string(row[5].GetUInt64()) },
                { "time", std::to_string(row[6].GetUInt64()) }, { "before", std::to_string(row[7].GetUInt64()) }
            };
            if (!row[8].IsNull() && !row[9].IsNull())
            {
                entry["refundPaid"] = std::to_string(row[8].GetUInt64());
                entry["refundRemaining"] = std::to_string(row[9].GetUInt32());
            }
            if (id)
            {
                response.Data = std::move(entry);
                response.Data["status"] = "done";
                response.Data["after"] = response.Data["balance"];
                response.Data["message"] = "Сделка подтверждена. Квитанция № " + std::to_string(id) + ".";
                return Reply(*actor, request, std::move(response));
            }
            response.Rows.emplace_back(std::move(entry));
        } while (result->NextRow());
        if (id)
        {
            if (Pending.contains(owner) && Pending.at(owner) == id)
                return Reply(*actor, request, Status(id, "pending", "Проверяем платёж."));
            return Reply(*actor, request, Status(id, "missing", "Подтверждённой сделки с таким номером нет."));
        }
        Reply(*actor, request, std::move(response));
    }));
}

void Wallet(Player& player, Request const& request, Quote quote)
{
    // One snapshot for the wallet and the selected interior. Repeat all
    // ownership and archive checks in the write transaction on confirmation.
    std::string allowed = "1", archive = "0", placed = "0", stored = "0", starter = "1";
    if (quote.Id && RetiresScene(quote.Action))
    {
        allowed = Transfer::CanArchiveSql(quote.PropertyId);
        if (quote.Furnished)
            allowed += Trinity::StringFormat(
                " AND NOT EXISTS (SELECT 1 FROM rps_property_decor WHERE propertyId={} "
                "AND (sourceType NOT IN (0,3) OR LENGTH(sourceValue)<>0)) "
                "AND NOT EXISTS (SELECT 1 FROM rps_property_fixtures WHERE propertyId={})",
                quote.PropertyId, quote.PropertyId);
        placed = Trinity::StringFormat("SELECT COUNT(*) FROM rps_property_decor WHERE propertyId={}", quote.PropertyId);
        stored = Trinity::StringFormat("SELECT COALESCE(SUM(quantity),0) FROM rps_property_catalog WHERE propertyId={}", quote.PropertyId);
    }
    if (quote.Action == Resume)
    {
        // A reserve belongs to one fixed address. The player supplies neither
        // the retired property ID nor the backing interior ID.
        archive = Transfer::ReservedArchiveSql(quote.Owner, quote.Account, quote.UnitId, quote.TemplateId, quote.MapId);
        starter = Trinity::StringFormat("SELECT interiorId FROM rps_property_interior WHERE propertyId=({})", archive);
    }
    else if (quote.InteriorId)
        archive = Transfer::AvailableArchiveSql(quote.Owner, quote.Account, quote.TemplateId, quote.MapId, quote.InteriorId);
    if (quote.Contract == 2 && quote.Action == Buy)
        starter = Trinity::StringFormat("SELECT COUNT(*)=0 FROM rps_property_starter WHERE bnetAccountId={}", quote.Account);
    std::string query = Trinity::StringFormat(
        "SELECT balance,revision,CAST(({}) AS UNSIGNED) AS canArchive,CAST(({}) AS UNSIGNED) AS archiveId,"
        "CAST(({}) AS UNSIGNED) AS placedCount,CAST(({}) AS UNSIGNED) AS storedCount,"
        "CAST(({}) AS UNSIGNED) AS starterValue FROM (SELECT 1) s LEFT JOIN rps_property_trade_wallet ON ownerGuid={}",
        allowed, archive, placed, stored, starter, quote.Owner);
    Reads.AddCallback(CharacterDatabase.AsyncQuery(query.c_str()).WithCallback([request, quote](QueryResult result) mutable
    {
        if (quote.Id)
        {
            auto it = Quoting.find(quote.Owner);
            if (it == Quoting.end() || it->second != quote.Id)
                return;
            Quoting.erase(it);
        }
        Player* actor = Online(quote.Owner, quote.Account);
        if (!actor)
            return;
        if (!result)
            return Reply(*actor, request, {}, "Не удалось узнать баланс жетонов.");
        quote.Balance = result->Fetch()[0].GetUInt64();
        quote.WalletRevision = result->Fetch()[1].GetUInt64();
        Response response;
        response.Data["balance"] = std::to_string(quote.Balance);
        if (!quote.Id)
            return Reply(*actor, request, std::move(response));

        Unit const* unit = Store::Get(quote.UnitId);
        if (!unit)
            return Reply(*actor, request, {}, "Помещение больше недоступно.");
        if (std::string error = Validate(*actor, *unit, quote); !error.empty())
            return Reply(*actor, request, {}, error);
        if (quote.Furnished && quote.Action == Sell && !result->Fetch()[2].GetUInt64())
            return Reply(*actor, request, {}, "Обстановку нельзя передать. Уберите привязанные предметы на склад или выберите «В архив».");
        if (RetiresScene(quote.Action) && !result->Fetch()[2].GetUInt64())
            return Reply(*actor, request, {}, InteriorsEnabled()
                ? "Нет данных для сохранения обстановки. Жильё и вещи остаются у вас."
                : "Дом связан с архивом или содержит личный декор, питомца либо изменённый комплект. Выкуп временно недоступен.");
        quote.ArchiveId = result->Fetch()[3].GetUInt64();
        if (quote.Action == Resume)
        {
            quote.InteriorId = result->Fetch()[6].GetUInt64();
            if (!quote.InteriorId || !quote.ArchiveId)
                return Reply(*actor, request, {}, "Не найден ваш резерв этого дома.");
        }
        if (quote.InteriorId && !quote.ArchiveId)
            return Reply(*actor, request, {}, "Выбранный интерьер недоступен для этой планировки или уже используется.");
        if (quote.Contract == 2 && quote.Action == Buy && !result->Fetch()[6].GetUInt64())
            return Reply(*actor, request, {}, "На этой учётной записи Battle.net уже получено стартовое жильё.");
        if (quote.Action != Sell && quote.Balance < quote.Amount)
            return Reply(*actor, request, {}, "Не хватает жетонов для сделки. Требуется " +
                std::to_string(quote.Amount) + ", на счёте " + std::to_string(quote.Balance) + ".");
        if (quote.Balance > MaxBalance || (quote.Action == Sell && quote.Balance > MaxBalance - quote.Amount))
            return Reply(*actor, request, {}, "Предел кошелька жетонов превышен.");
        quote.After = quote.Action == Sell ? quote.Balance + quote.Amount : quote.Balance - quote.Amount;
        uint64 now = Now();
        quote.Expires = now + ConfirmationSeconds;
        if (quote.OfferId)
        {
            auto sale = Handover::Find(unit->Id);
            if (!sale || sale->Expires <= now || sale->Id != quote.OfferId)
                return Reply(*actor, request, {}, "Предложение уже истекло.");
            quote.Expires = std::min({quote.Expires, sale->Expires, unit->PaidUntil});
        }
        bool const aligned = !unit->Contract && unit->Id != unit->TemplateId;
        if (quote.Action != Sell && !quote.Contract)
        {
            uint64 const from = quote.Action == Renew ? (aligned ? unit->PaidUntil : std::max(now, unit->PaidUntil)) : now;
            quote.PaidUntil = from + unit->Days * Day;
            if (quote.PaidUntil <= now)
                return Reply(*actor, request, {}, "После продления срок уже истёк бы. Обратитесь к распорядителю.");
        }
        if (RetiresScene(quote.Action))
            quote.Placed = result->Fetch()[4].GetUInt64();
        Quotes[quote.Owner] = quote;
        response.Data = {
            { "status", "quoted" }, { "action", Operation(quote.Action) }, { "amount", std::to_string(quote.Amount) },
            { "quoteId", std::to_string(quote.Id) }, { "unitId", std::to_string(quote.UnitId) },
            { "name", unit->Name }, { "interiorId", std::to_string(quote.Action == Buy ? quote.InteriorId : 0) },
            { "contract", std::to_string(unit->Contract) }, { "now", std::to_string(now) }, { "aligned", aligned ? "1" : "0" },
            { "price", std::to_string(unit->Price) }, { "rent", std::to_string(unit->Rent) },
            { "refund", std::to_string(unit->Refund) }, { "days", std::to_string(unit->Days) },
            { "maxDays", std::to_string(unit->MaxDays) }, { "graceDays", std::to_string(unit->GraceDays) },
            { "currentPaidUntil", std::to_string(unit->PaidUntil) },
            { "priorGraceUntil", std::to_string(unit->PaidUntil ? unit->PaidUntil + Day * unit->GraceDays : 0) },
            { "graceUntil", std::to_string(quote.PaidUntil ? quote.PaidUntil + Day * unit->GraceDays : 0) },
            { "balance", std::to_string(quote.Balance) }, { "after", std::to_string(quote.After) },
            { "paidUntil", std::to_string(quote.PaidUntil) }, { "expires", std::to_string(quote.Expires) },
            { "ttl", std::to_string(quote.Expires - now) }
        };
        if (quote.Give || quote.OfferId)
        {
            response.Data[quote.Give ? "give" : "accept"] = "1";
            response.Data["peer"] = quote.PeerName;
        }
        if (quote.Furnished)
        {
            response.Data["furnished"] = "1";
            response.Data["placed"] = std::to_string(quote.Placed);
            response.Data["stored"] = "0";
        }
        if (RetiresScene(quote.Action))
        {
            response.Data["keys"] = std::to_string(unit->Keys.size());
            response.Data["placed"] = std::to_string(result->Fetch()[4].GetUInt64());
            response.Data["stored"] = std::to_string(result->Fetch()[5].GetUInt64());
            response.Data["archive"] = InteriorsEnabled() ? "1" : "0";
        }
        else if (quote.Action == Resume)
            response.Data["archive"] = "1";
        Reply(*actor, request, std::move(response));
    }));
}

void RequirePurchase(CharacterDatabaseTransaction const& tx, Record const& scene, uint64 unit, uint32 generation, uint32 refund)
{
    tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        "WHERE NOT EXISTS (SELECT 1 FROM rps_property_trade_receipt WHERE propertyId={} AND unitId={} "
        "AND ownerGuid={} AND bnetAccountId={} AND generation={} AND operation='buy' AND amount>={})",
        scene.Id, unit, scene.Owner, scene.Account, generation, refund);
}

void RequireOne(CharacterDatabaseTransaction const& tx)
{
    tx->Append("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g WHERE ROW_COUNT()<>1");
}

// The most recent issue or park must belong to this address, account and
// generation. A different house in the same archive is never a substitute.
void RequireReserveHistory(CharacterDatabaseTransaction const& tx, Quote const& quote)
{
    uint64 property = quote.Action == Resume ? quote.ArchiveId : quote.PropertyId;
    tx->PAppend("INSERT INTO rps_property_guard(id) SELECT 1 FROM (SELECT 1 n UNION ALL SELECT 1) g "
        "WHERE NOT (EXISTS (SELECT 1 FROM rps_property_trade_receipt WHERE propertyId={} AND unitId={} "
        "AND ownerGuid={} AND bnetAccountId={} AND generation={} AND "
        "((operation='{}' AND amount=0) OR ({}=1 AND operation='buy' AND amount={}))) "
        "AND EXISTS (SELECT 1 FROM rps_property_trade_receipt WHERE unitId={} AND ownerGuid={} "
        "AND bnetAccountId={} AND operation='buy' AND amount={} AND generation<={}) "
        "AND EXISTS (SELECT 1 FROM (SELECT 1) s LEFT JOIN rps_property_trade_wallet w ON w.ownerGuid={} "
        "WHERE COALESCE(w.balance,0)={} AND COALESCE(w.revision,0)={}))",
        property, quote.UnitId, quote.Owner, quote.Account, quote.Generation, quote.Action == Resume ? "park" : "resume",
        quote.Action == Park ? 1 : 0, quote.Price, quote.UnitId, quote.Owner, quote.Account, quote.Price, quote.Generation,
        quote.Owner, quote.Balance, quote.WalletRevision);
}

// All values except the constant operation names are server-side integers.
// An optimistic wallet update that touched no row must fail the entire transaction.
void AppendPayment(CharacterDatabaseTransaction const& tx, Quote const& quote, Record const& scene)
{
    if (ReserveOperation(quote.Action))
        RequireReserveHistory(tx, quote);
    else if (quote.Contract == 2)
    {
        // The account PK arbitrates simultaneous claims by two characters.
        // A missing wallet is valid. Neither create it nor charge it for a starter.
        tx->PAppend("INSERT INTO rps_property_starter(bnetAccountId,ownerGuid,unitId,propertyId,quoteId,createdAt) "
            "SELECT {},{},{},{},{},UNIX_TIMESTAMP() FROM (SELECT 1) s LEFT JOIN rps_property_trade_wallet w "
            "ON w.ownerGuid={} WHERE COALESCE(w.balance,0)={} AND COALESCE(w.revision,0)={}",
            quote.Account, quote.Owner, quote.UnitId, scene.Id, quote.Id, quote.Owner, quote.Balance, quote.WalletRevision);
    }
    else
        tx->PAppend("UPDATE rps_property_trade_wallet SET balance={},revision=revision+1 "
            "WHERE ownerGuid={} AND balance={} AND revision={}",
            quote.After, quote.Owner, quote.Balance, quote.WalletRevision);
    if (!ReserveOperation(quote.Action))
        RequireOne(tx);
    if (quote.Action == Sell)
        RequirePurchase(tx, scene, quote.UnitId, quote.Generation, quote.Amount);
    tx->PAppend("INSERT INTO rps_property_trade_receipt "
        "(quoteId,ownerGuid,bnetAccountId,unitId,revision,generation,propertyId,profileId,kind,spawnId,entry,mapId,"
        "operation,amount,balanceBefore,balanceAfter,paidUntil,createdAt) "
        "VALUES ({},{},{},{},{},{},{},{},{},{},{},{},'{}',{},{},{},{},UNIX_TIMESTAMP())",
        quote.Id, quote.Owner, quote.Account, quote.UnitId, quote.Revision + (quote.OfferId ? 2 : 1),
        quote.Action == Buy || ReserveOperation(quote.Action) ? quote.Generation + 1 : quote.Generation, scene.Id, uint32(scene.Profile),
        uint32(quote.Source.Kind), quote.Source.Spawn, quote.Source.Entry, quote.Source.Map, Operation(quote.Action),
        quote.Amount, quote.Balance, quote.After, quote.PaidUntil);
}

void CancelManualClosure(Quote const& quote)
{
    if (!RetiresScene(quote.Action) || !quote.PropertyId || Store::Busy(quote.UnitId))
        return;
    Unit const* unit = Store::Get(quote.UnitId);
    if (unit && unit->PropertyId == quote.PropertyId && unit->Owner == quote.Owner &&
        unit->Generation == quote.Generation && !ExpiredForRelease(*unit, Now()))
        CancelClose(quote.PropertyId);
}

void Confirm(Player& player, Request const& request, Unit const& unit, Endpoint const& source, uint64 id)
{
    uint64 owner = player.GetGUID().GetCounter();
    auto itr = Quotes.find(owner);
    // Duplicate confirms and reconnects may arrive after the unit changed owner.
    // They never run payment logic or substitute a fresh quote.
    if (itr == Quotes.end() || itr->second.Id != id)
        return ReadReceipts(player, request, id);
    Quote quote = itr->second;
    if (quote.Source != source || quote.Session != request.Session || unit.Id != request.UnitId ||
        request.Args.contains("furnished") || request.Args.contains("give") || request.Args.contains("accept") ||
        (request.Args.contains("interiorId") && (ReserveOperation(quote.Action) || request.Args.at("interiorId") != std::to_string(quote.InteriorId))) ||
        (request.Args.contains("action") && request.Args.at("action") != Operation(quote.Action)))
        return Reply(player, request, {}, "Подтвердите сделку у того же входа и на прежних условиях.");
    Quotes.erase(itr);
    if (quote.Expires <= Now())
    {
        CancelManualClosure(quote);
        return Reply(player, request, {}, "Время подтверждения истекло. Запросите расчёт ещё раз.");
    }
    if (std::string error = Validate(player, unit, quote); !error.empty())
    {
        CancelManualClosure(quote);
        return Reply(player, request, {}, error);
    }
    if (Pending.contains(owner))
        return Reply(player, request, {}, "Дождитесь проверки предыдущего платежа.");

    if (quote.Give)
    {
        Response invitation;
        if (!Handover::Invite(player, quote) || !Handover::Offered(player, id, invitation))
            return Reply(player, request, {}, "Не удалось передать приглашение. Проверьте, что оба персонажа у входа.");
        return Reply(player, request, std::move(invitation));
    }

    Record original = *Lookup(unit.TemplateId);
    Quote sale;
    Record previous{};
    if (quote.OfferId)
    {
        auto proposal = Handover::Find(unit.Id);
        Player* seller = Online(quote.Peer, quote.PeerAccount);
        if (!proposal || !seller || proposal->Id != quote.OfferId || proposal->Owner != quote.Peer ||
            proposal->Account != quote.PeerAccount || Pending.contains(quote.Peer) ||
            !Validate(*seller, unit, *proposal).empty())
            return Reply(player, request, {}, "Владелец или договор больше недоступны. Попросите новое предложение.");
        sale = *proposal;
        previous = *Lookup(unit.PropertyId);
        if (!LockForSale(previous.Id))
        {
            CloseVisits(previous.Id);
            return Reply(player, request, {}, "Завершаем визиты и сохранение дома. Повторите покупку после выхода гостей.");
        }
    }
    Record scene{};
    Unit desired = unit;
    if (CreatesScene(quote.Action))
    {
        if (!Reserve(player, unit.MapId, scene))
        {
            if (previous.Id)
                FinishSale(previous.Id, false);
            return Reply(player, request, {}, "Не удалось зарезервировать профиль или карту дома.");
        }
        desired.Owner = owner;
        desired.PropertyId = scene.Id;
        desired.Status = Owned;
    }
    else
    {
        scene = *Lookup(unit.PropertyId);
        if (RetiresScene(quote.Action))
        {
            if (!LockForSale(scene.Id))
            {
                CloseVisits(scene.Id);
                return Reply(player, request, {}, "Завершаем визиты и сохранение дома. Повторите действие после выхода гостей.");
            }
            desired.Owner = quote.Action == Park ? owner : 0;
            desired.PropertyId = 0;
            desired.Status = quote.Action == Park ? Parked : Closed;
        }
    }
    if (quote.Action != Renew)
    {
        ++desired.Generation;
        desired.Access = 0;
        desired.Keys.clear();
    }
    desired.PaidUntil = quote.PaidUntil;
    Pending.emplace(owner, id);
    if (sale.Id)
        Pending.emplace(sale.Owner, sale.Id);
    Handover::Remove(unit.Id);
    Store::Save(std::move(desired), owner, sale.Id ? "handover" : Operation(quote.Action),
        [quote, original, scene, request, sale, previous](bool committed)
        {
            // Store holds its per-unit reservation until the exact transaction
            // nonce is read back. Publish even if the player disconnected.
            if (sale.Id)
            {
                if (committed)
                    Transfer::PublishSale(previous);
                FinishSale(previous.Id, committed);
                Pending.erase(sale.Owner);
                if (Player* seller = Online(sale.Owner, sale.Account))
                    ChatHandler(seller->GetSession()).SendSysMessage(!committed ? "Переоформление отменено. Дом остался у вас." :
                        quote.Furnished ? "Дом передан с мебелью. Склад доступен в архиве. Возврат зачислен." :
                        "Дом передан без мебели. Обстановка сохранена в вашем архиве. Возврат зачислен.");
            }
            if (committed && quote.Action == Sell && quote.Furnished)
                Furnishing::Publish(quote.UnitId, scene.Id, quote.Placed, quote.Owner, quote.Account);
            if (committed && quote.From && !sale.Id)
                Furnishing::Publish(quote.UnitId, 0);
            if (CreatesScene(quote.Action))
            {
                if (committed)
                    Transfer::PublishPurchase(scene, original);
                FinishReserve(scene, committed);
            }
            else if (RetiresScene(quote.Action))
            {
                if (committed)
                    Transfer::PublishSale(scene);
                FinishSale(scene.Id, committed);
            }
            else if (committed)
                CancelClose(scene.Id);
            Pending.erase(quote.Owner);
            if (Player* actor = Online(quote.Owner, quote.Account))
            {
                if (committed)
                    ReadReceipts(*actor, request, quote.Id);
                else if (ReserveOperation(quote.Action))
                    Reply(*actor, request, {}, "Перенос не состоялся. Право на дом сохранено. Обновите список домов.");
                else if (quote.Furnished)
                    Reply(*actor, request, {}, "Обстановка или условия сделки изменились. Дом и жетоны остались у владельцев. Запросите новый расчёт.");
                else if (quote.Action == Sell && InteriorsEnabled())
                    Reply(*actor, request, {}, "Адрес остался за вами. Проверьте баланс и повторите расчёт после сохранения дома.");
                else if (quote.Action == Sell)
                    Reply(*actor, request, {}, "Выкуп не состоялся. Проверьте баланс и обстановку дома. Личный декор, питомец или изменённый комплект блокируют продажу.");
                else
                    Reply(*actor, request, {}, "Сделка не прошла. Проверьте баланс и запросите новый расчёт.");
            }
        },
        [quote, scene, original, sale, previous](CharacterDatabaseTransaction const& tx)
        {
            Player* actor = Online(quote.Owner, quote.Account);
            if (!actor)
                return false;
            // Both wallets and scenes share the guarded address mutation.
            // Lock in character order even if two addresses are exchanged.
            if (sale.Id && sale.Owner < quote.Owner)
                AppendPayment(tx, sale, previous);
            AppendPayment(tx, quote, scene);
            if (sale.Id)
            {
                if (sale.Owner > quote.Owner)
                    AppendPayment(tx, sale, previous);
                Player* seller = Online(sale.Owner, sale.Account);
                if (!seller || !Transfer::AppendSale(tx, seller, previous, original, sale.UnitId, false, false, &scene))
                    return false;
                if (quote.Furnished)
                    Furnishing::AppendOffer(tx, sale.UnitId, previous.Id, sale.Placed);
            }
            if (quote.From && (!sale.Id || quote.Furnished))
                Furnishing::AppendDecision(tx, quote.UnitId, quote.From, quote.Furnished ? scene.Id : 0);
            if (CreatesScene(quote.Action))
                return Transfer::AppendPurchase(tx, *actor, scene, original, quote.UnitId, quote.InteriorId, quote.ArchiveId,
                    quote.Action == Resume, quote.Furnished ? quote.From : 0);
            if (RetiresScene(quote.Action))
            {
                if (!Transfer::AppendSale(tx, actor, scene, original, quote.UnitId, false, quote.Action == Park))
                    return false;
                if (quote.Furnished)
                    Furnishing::AppendOffer(tx, quote.UnitId, scene.Id, quote.Placed);
            }
            return true;
        });
}
}

bool StarterEnabled()
{
    return StarterReady && TradeEnabled() && InteriorsEnabled();
}

bool ExpiredForRelease(Unit const& unit, uint64 now)
{
    return unit.Status == Owned && !unit.Contract && unit.PaidUntil && unit.PaidUntil <= now &&
        now - unit.PaidUntil >= unit.GraceDays * Day;
}

bool AppendExpiryReceipt(CharacterDatabaseTransaction const& tx, Unit const& oldUnit, Record const& scene)
{
    if (!TradeEnabled() || !InteriorsEnabled() || !ExpiryEnabled() || !ExpiredForRelease(oldUnit, Now()) ||
        oldUnit.PropertyId != scene.Id || !scene.Id || oldUnit.Owner != scene.Owner || !scene.Owner ||
        oldUnit.MapId != scene.MapId || !scene.Account || !oldUnit.Generation ||
        oldUnit.Revision == std::numeric_limits<uint32>::max() || oldUnit.Refund > oldUnit.Price)
        return false;

    // The automatic operation has no player session or quote. Lock the wallet
    // and record the actual balance on this transaction's connection.
    RequirePurchase(tx, scene, oldUnit.Id, oldUnit.Generation, oldUnit.Refund);
    Refund::LockWallet(tx, scene.Owner);
    if (Refund::Available() && oldUnit.Refund)
    {
        Refund::Append(tx, oldUnit, scene, NewId());
        return true;
    }
    tx->PAppend("UPDATE `rps_property_trade_wallet` SET balance=balance+{},revision=revision+1 "
        "WHERE ownerGuid={} AND balance<={}", oldUnit.Refund, scene.Owner, MaxBalance - oldUnit.Refund);
    RequireOne(tx);
    tx->PAppend("INSERT INTO `rps_property_trade_receipt` "
        "(quoteId,ownerGuid,bnetAccountId,unitId,revision,generation,propertyId,profileId,kind,spawnId,entry,mapId,"
        "operation,amount,balanceBefore,balanceAfter,paidUntil,createdAt) "
        "SELECT {},ownerGuid,{},{},{},{},{},{},0,0,0,0,'expired',{},balance-{},balance,0,UNIX_TIMESTAMP() "
        "FROM rps_property_trade_wallet WHERE ownerGuid={}",
        NewId(), scene.Account, oldUnit.Id, oldUnit.Revision + 1, oldUnit.Generation, scene.Id, scene.Profile,
        oldUnit.Refund, oldUnit.Refund, scene.Owner);
    RequireOne(tx);
    return true;
}

bool InitializeTrade()
{
    // Do not issue a query against a missing optional table. Some builds of
    // the database driver treat unknown tables and columns as fatal errors.
    QueryResult check = CharacterDatabase.Query(
        "SELECT COUNT(*) FROM information_schema.columns c JOIN information_schema.tables t "
        "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE c.table_schema=DATABASE() AND t.engine='InnoDB' AND "
        "((c.table_name='rps_property_trade_wallet' AND (c.column_name<>'ownerGuid' OR c.column_key='PRI') "
        "AND c.column_name IN ('ownerGuid','balance','revision')) "
        "OR (c.table_name='rps_property_trade_receipt' AND (c.column_name<>'quoteId' OR c.column_key='PRI') AND c.column_name IN "
        "('quoteId','ownerGuid','bnetAccountId','unitId','revision','generation','propertyId','profileId',"
        "'kind','spawnId','entry','mapId','operation','amount','balanceBefore','balanceAfter','paidUntil','createdAt')))");
    if (!check || check->Fetch()[0].GetUInt64() != 21)
    {
        TC_LOG_ERROR("housing", "RPS property trade disabled: missing wallet or receipt migration");
        return false;
    }
    QueryResult starter = CharacterDatabase.Query(
        "SELECT COUNT(c.column_name) FROM information_schema.columns c JOIN information_schema.tables t "
        "ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE c.table_schema=DATABASE() AND c.table_name='rps_property_starter' AND t.engine='InnoDB' "
        "AND ((c.column_name='bnetAccountId' AND c.column_key='PRI') OR (c.column_key<>'PRI' "
        "AND c.column_name IN ('ownerGuid','unitId','propertyId','quoteId','createdAt')))");
    StarterReady = starter && starter->Fetch()[0].GetUInt64() == 6;
    if (!StarterReady && InteriorsEnabled())
        TC_LOG_WARN("housing", "RPS property starters disabled: missing account claim migration");
    Refund::Initialize();
    Handover::Initialize();
    return Transfer::Initialize();
}

void UpdateTrade()
{
    Reads.ProcessReadyCallbacks();
    Refund::Update();
    static uint64 next = 0;
    uint64 now = Now();
    if (now >= next)
    {
        Handover::Update(now);
        std::erase_if(Quotes, [now](auto const& pair)
        {
            if (pair.second.Expires > now)
                return false;
            CancelManualClosure(pair.second);
            return true;
        });
        next = now + 1;
    }
}

void Trade(Player& player, Request const& request, Unit const* unit, Endpoint const* source)
{
    if (!TradeEnabled())
        return Reply(player, request, {}, "Сделки с домами отключены.");
    Quote quote;
    quote.Account = player.GetSession()->GetBattlenetAccountId();
    quote.Owner = player.GetGUID().GetCounter();
    if (!quote.Account || !quote.Owner)
        return Reply(player, request, {}, "Не удалось определить владельца кошелька.");
    if (request.Op == "balance")
        return Wallet(player, request, quote);
    if (request.Op == "history")
        return ReadReceipts(player, request, 0);
    uint64 id = ReadId(request, "quoteId");
    if ((request.Op == "status" || request.Op == "confirm") && !id)
        return Reply(player, request, {}, "Укажите номер расчёта.");
    if (request.Op == "status")
        return ReadReceipts(player, request, id);
    if (!unit || !source || !request.Session || unit->Id != request.UnitId)
        return Reply(player, request, {}, "Для сделки выберите помещение у двери или распорядителя.");
    if (request.Op == "confirm")
        return Confirm(player, request, *unit, *source, id);
    auto action = request.Args.find("action");
    if (request.Op != "quote" || action == request.Args.end() ||
        (action->second != "buy" && action->second != "renew" && action->second != "sell" &&
            action->second != "park" && action->second != "resume"))
        return Reply(player, request, {}, "Выберите доступное действие с домом.");
    if (Pending.contains(quote.Owner))
        return Reply(player, request, {}, "Сначала дождитесь проверки предыдущего платежа.");
    quote.Session = request.Session;
    quote.UnitId = unit->Id;
    quote.PropertyId = unit->PropertyId;
    quote.TemplateId = unit->TemplateId;
    quote.MapId = unit->MapId;
    quote.Contract = unit->Contract;
    quote.Price = unit->Price;
    quote.Revision = unit->Revision;
    quote.Generation = unit->Generation;
    quote.Source = *source;
    quote.Action = action->second == "buy" ? Buy : action->second == "renew" ? Renew :
        action->second == "park" ? Park : action->second == "resume" ? Resume : Sell;
    if (ReserveOperation(quote.Action) && request.Args.contains("interiorId"))
        return Reply(player, request, {}, "Резерв связан с этим домом. Выбор другого интерьера невозможен.");
    if (auto interior = request.Args.find("interiorId"); interior != request.Args.end() && interior->second != "0")
    {
        quote.InteriorId = ReadId(request, "interiorId");
        if (!quote.InteriorId || quote.Action != Buy || !InteriorsEnabled())
            return Reply(player, request, {}, "Для покупки выберите доступный интерьер из своего архива.");
    }
    quote.Amount = quote.Action == Buy ? unit->Price : quote.Action == Renew ? unit->Rent : quote.Action == Sell ? unit->Refund : 0;
    if (std::string error = Handover::Prepare(player, request, *unit, quote); !error.empty())
        return Reply(player, request, {}, error);
    if (std::string error = Validate(player, *unit, quote); !error.empty())
        return Reply(player, request, {}, error);
    quote.Id = NewId();
    Quotes.erase(quote.Owner);
    Quoting[quote.Owner] = quote.Id;
    Wallet(player, request, quote);
}
}
