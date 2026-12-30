#include "RoleplayPropertyHandover.h"
#include "RoleplayPropertyFurnishing.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyTrade.h"
#include "Chat.h"
#include "Config.h"
#include "GameTime.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "WorldSession.h"
#include <algorithm>
#include <limits>

namespace RpsProperty::Market
{
namespace
{
    constexpr uint64 Lifetime = 120;
    bool AllowHandover = false;
    std::map<uint64, Handover::Quote> Offers; // WORLD, one invitation per address

    bool CanExchange(Unit const& unit, Endpoint const& source)
    {
        if (unit.Contract || unit.Status != Owned || unit.PaidUntil <= uint64(GameTime::GetGameTime()) ||
            unit.Revision >= std::numeric_limits<uint32>::max() - 1 || unit.Price < unit.Refund ||
            unit.Price - unit.Refund < unit.Rent || unit.MaxDays <= unit.Days || unit.GraceDays >= unit.Days)
            return false;
        auto route = std::ranges::find(unit.Routes, source, &Route::Source);
        return route != unit.Routes.end() && (route->Flags & (Buy | Sell)) == (Buy | Sell);
    }

    Player* Connected(uint64 guid, uint32 account)
    {
        Player* player = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
        return player && player->GetSession() && player->GetSession()->GetBattlenetAccountId() == account ? player : nullptr;
    }

    bool CurrentSeller(Unit const& unit, Handover::Quote const& sale, uint64 now)
    {
        if (!HandoverEnabled() || sale.Expires <= now || sale.Revision != unit.Revision ||
            sale.Generation != unit.Generation || sale.Owner != unit.Owner || sale.PropertyId != unit.PropertyId ||
            Store::Busy(unit.Id) || !CanExchange(unit, sale.Source))
            return false;
        Player* seller = Connected(sale.Owner, sale.Account);
        return seller && AtService(*seller, sale.Session, sale.Source);
    }

    bool Beside(Player const& actor, Player const& peer)
    {
        return actor.GetGUID() != peer.GetGUID() && actor.IsWithinDistInMap(&peer, 15.0f)
            && actor.CanSeeOrDetect(&peer) && peer.CanSeeOrDetect(&actor);
    }

    std::string InvitationMessage(Handover::Quote const& sale)
    {
        return "Предложение отправлено игроку " + sale.PeerName +
            ". Оставайтесь у входа и не открывайте его повторно до ответа. Срок — 2 минуты. Жетоны пока не переведены.";
    }
}

bool HandoverEnabled()
{
    return AllowHandover && TradeEnabled() && InteriorsEnabled();
}

bool HasOffer(Player const& player, Unit const& unit, Endpoint const& source)
{
    auto sale = Handover::Find(unit.Id);
    if (!sale || sale->Source != source || sale->Peer != player.GetGUID().GetCounter() ||
        sale->PeerAccount != player.GetSession()->GetBattlenetAccountId() ||
        !CurrentSeller(unit, *sale, uint64(GameTime::GetGameTime())))
        return false;
    Player* seller = Connected(sale->Owner, sale->Account);
    return seller && Beside(player, *seller);
}

void AddTradeOptions(Fields& fields, Player const& player, Unit const& unit, Route const* route)
{
    if (!route || !HandoverEnabled() || Store::Busy(unit.Id))
        return;
    if (HasOffer(player, unit, route->Source))
    {
        auto sale = Handover::Find(unit.Id);
        Player* seller = Connected(sale->Owner, sale->Account);
        if (!seller)
            return;
        fields["canAccept"] = "1";
        fields["canBuy"] = FindProfile(player) ? "1" : "0";
        fields["noProfile"] = fields["canBuy"] == "1" ? "0" : "1";
        fields["sender"] = seller->GetName();
        fields["offerExpires"] = std::to_string(std::min(sale->Expires, unit.PaidUntil));
        if (sale->Furnished)
            fields["furnished"] = "1";
    }
    else if (unit.Status == Listed && (route->Flags & Buy) && Furnishing::Pending(unit.Id))
        fields["furnished"] = "1";
    else if (unit.Status == Owned && !unit.Contract && unit.Owner == player.GetGUID().GetCounter() && (route->Flags & Sell))
    {
        fields["canLeave"] = "1";
        if (CanExchange(unit, route->Source))
            fields["canGive"] = "1";
    }
}

namespace Handover
{
void Initialize()
{
    bool const requested = sConfigMgr->GetBoolDefault("Roleplay.Properties.Handover.Enable", false, true);
    AllowHandover = requested && InteriorsEnabled() && Furnishing::Installed();
    if (requested && !AllowHandover)
        TC_LOG_ERROR("housing", "RPS property handover disabled: enable Interiors and check characters/2026_12_27_00_rps_housing.sql (property_furnishing)");
}

Quote const* Find(uint64 unitId)
{
    auto it = Offers.find(unitId);
    return it != Offers.end() ? &it->second : nullptr;
}

void Remove(uint64 unitId)
{
    Offers.erase(unitId);
}

void Update(uint64 now)
{
    std::erase_if(Offers, [now](auto const& entry)
    {
        auto const& sale = entry.second;
        Unit const* unit = Store::Get(entry.first);
        return !unit || !CurrentSeller(*unit, sale, now) || !Connected(sale.Peer, sale.PeerAccount);
    });
}

bool Offered(Player const& player, uint64 quoteId, Response& result)
{
    for (auto const& [unitId, sale] : Offers)
        if (sale.Id == quoteId && sale.Owner == player.GetGUID().GetCounter() &&
            sale.Account == player.GetSession()->GetBattlenetAccountId())
        {
            Unit const* unit = Store::Get(unitId);
            if (!unit || !CurrentSeller(*unit, sale, uint64(GameTime::GetGameTime())) || !Connected(sale.Peer, sale.PeerAccount))
                return false;
            result.Data = { { "quoteId", std::to_string(sale.Id) }, { "status", "offered" },
                { "peer", sale.PeerName }, { "offerExpires", std::to_string(std::min(sale.Expires, unit->PaidUntil)) },
                { "unitId", std::to_string(unitId) }, { "message", InvitationMessage(sale) } };
            return true;
        }
    return false;
}

std::string Prepare(Player& actor, Request const& request, Unit const& unit, Quote& quote)
{
    for (char const* key : { "furnished", "give", "accept" })
        if (auto it = request.Args.find(key); it != request.Args.end() && it->second != "1")
            return "Проверьте выбранные условия сделки.";
    quote.Give = request.Args.contains("give");
    quote.Furnished = request.Args.contains("furnished");
    bool const accept = request.Args.contains("accept");
    if (quote.Action == Buy)
        quote.From = Furnishing::Pending(unit.Id);
    if (!quote.Give && !quote.Furnished && !accept)
        return {};
    if (!HandoverEnabled() || quote.InteriorId || (quote.Give && quote.Action != Sell) ||
        (accept && quote.Action != Buy) || (quote.Action != Buy && quote.Action != Sell))
        return "Выбранный способ передачи сейчас недоступен.";

    if (quote.Give)
    {
        Player* peer = actor.GetSelectedPlayer();
        if (!peer || !peer->GetSession() || !Beside(actor, *peer))
            return "Выберите другого персонажа рядом с этим входом.";
        quote.Peer = peer->GetGUID().GetCounter();
        quote.PeerAccount = peer->GetSession()->GetBattlenetAccountId();
        quote.PeerName = peer->GetName();
    }
    else if (accept)
    {
        if (!HasOffer(actor, unit, quote.Source))
            return "Предложение истекло или адресовано другому персонажу.";
        auto sale = Find(unit.Id);
        Player* seller = Connected(sale->Owner, sale->Account);
        if (!seller)
            return "Владелец уже ушёл.";
        quote.OfferId = sale->Id;
        quote.Peer = sale->Owner;
        quote.PeerAccount = sale->Account;
        quote.PeerName = seller->GetName();
        quote.From = sale->Furnished ? sale->PropertyId : 0;
        quote.Placed = sale->Placed;
    }
    else if (quote.Action == Buy && quote.From)
        quote.Placed = Furnishing::Count(unit.Id);
    if (quote.Action == Buy && quote.Furnished && !quote.From)
        return "Для этого адреса мебель не предложена.";
    return {};
}

bool Valid(Player const& actor, Unit const& unit, Quote const& quote)
{
    if (quote.Action == Buy && !quote.OfferId && quote.From != Furnishing::Pending(unit.Id))
        return false;
    if (!quote.Give && !quote.OfferId && !quote.Furnished)
        return true;
    if (!HandoverEnabled() || !AtService(actor, quote.Session, quote.Source))
        return false;
    if (!quote.OfferId && !quote.Give)
        return quote.Action == Buy ? quote.From != 0 : quote.Action == Sell;
    Player* peer = Connected(quote.Peer, quote.PeerAccount);
    if (!peer || !Beside(actor, *peer) || !CanExchange(unit, quote.Source))
        return false;
    if (quote.Give)
        return HasService(actor, unit, quote.Source, Buy);
    auto sale = Find(unit.Id);
    return sale && sale->Id == quote.OfferId && HasOffer(actor, unit, quote.Source)
        && (!quote.Furnished || (sale->Furnished && sale->PropertyId == quote.From));
}

bool Invite(Player& actor, Quote quote)
{
    Player* peer = Connected(quote.Peer, quote.PeerAccount);
    if (!peer || !ExtendService(actor, quote.Session, quote.Source))
        return false;
    quote.Expires = uint64(GameTime::GetGameTime()) + Lifetime;
    Offers.insert_or_assign(quote.UnitId, quote);
    ChatHandler(peer->GetSession()).SendSysMessage(actor.GetName() +
        " предлагает вам переоформить жильё. Подойдите к тому же входу и откройте его в течение двух минут. "
        "Без вашего подтверждения списаний не будет.");
    return true;
}
}
}
