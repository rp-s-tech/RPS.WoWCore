#include "RoleplayCollectionTrade.h"
#include "RoleplayCollectionTradeRequest.h"
#include "RoleplayCollectionLedger.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlotMap.h"
#include "Chat.h"
#include "ChatPackets.h"
#include "Config.h"
#include "Creature.h"
#include "DB2Stores.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace RpsCollection::Trade
{
namespace
{
    using Clock = std::chrono::steady_clock;
    using Trinity::StringFormat;
    constexpr uint32 PageSize = 8;
    constexpr auto Lifetime = std::chrono::seconds(60);
    constexpr char Usage[] = "Откройте /nntrade. Команды .gdecor trade list [страница], item <ID>, shop [страница], "
        "give <ID> <ревизия> <GUID получателя> <цена в жетонах, 0 для подарка>, buy <модель> <версия> <НИП>, "
        "sell <ID> <ревизия> <НИП>, accept <номер>, cancel <номер>.";
    constexpr char PersonalOnly[] = "Торговля доступна на личном складе вне боя. Выйдите из служебного режима и проверьте доступ.";
    constexpr char Stale[] = "Нужна свободная личная копия с актуальной ревизией. Обновите склад в /nntrade.";
    constexpr char TooFar[] = "Нужен игрок другого Battle.net в той же фазе и общих слоях в пределах 15 м. Оба должны быть в личном режиме.";
    constexpr char NoMerchant[] = "Выберите доступного торговца декором рядом с персонажем.";
    constexpr char Conflict[] = "Участник уже занят сделкой. Дождитесь ответа или отмените текущее предложение.";

    struct Offer
    {
        Deal Data;
        ObjectGuid Merchant;
        Clock::time_point Deadline;
        bool Writing = false;
        bool Checking = false;
        bool Uncertain = false;
    };

    // Reservations are transient until accept. A crash before accept is cancellation.
    // Once submitted, a transaction owns the reservation until its outcome is known.
    std::unordered_map<uint64, Offer> Offers;
    std::unordered_map<uint64, uint64> Active; // character -> ticket
    struct Lookup
    {
        uint64 Token;
        Clock::time_point Deadline;
    };
    std::unordered_map<uint64, Lookup> Reading; // NPC lookup, fenced on timeout and logout
    bool Ready = false;

    bool Configured()
    {
        static bool const enabled = sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Trade", false, true);
        static bool const world = sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Enable", false, true);
        return enabled && world && Enabled();
    }

    uint64 NewToken()
    {
        uint64 token;
        do
            token = (uint64(rand32()) << 32) | rand32();
        while (!token || Offers.contains(token));
        return token;
    }

    bool Personal(Player const& p)
    {
        return p.IsInWorld() && p.IsAlive() && !p.IsInCombat() && !p.IsBeingTeleported() &&
            ResolveWorldMode(p) == WorldMode::Personal && !p.GetSession()->isLogingOut() &&
            !p.GetSession()->PlayerDisconnected();
    }

    Player* Connected(uint64 guid, uint32 account, uint32 game)
    {
        if (!guid)
            return nullptr;
        Player* player = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
        WorldSession* session = player ? player->GetSession() : nullptr;
        return session && session->GetBattlenetAccountId() == account && session->GetAccountId() == game ? player : nullptr;
    }

    bool Together(Player const& p, Player const& peer)
    {
        return Personal(p) && Personal(peer) && p.GetSession()->GetBattlenetAccountId() != peer.GetSession()->GetBattlenetAccountId()
            && p.IsWithinDistInMap(&peer, 15.f) && p.CanSeeOrDetect(&peer) && peer.CanSeeOrDetect(&p)
            && sRoleplayPhaseMgr.GetPlayerContext(p.GetGUID().GetCounter(), p.GetMapId()).Shares(
                sRoleplayPhaseMgr.GetPlayerContext(peer.GetGUID().GetCounter(), peer.GetMapId()));
    }

    Creature* Merchant(Player& p, ObjectGuid guid)
    {
        if (!Personal(p) || !guid.IsCreature() || p.GetTarget() != guid)
            return nullptr;
        Creature* npc = p.GetNPCIfCanInteractWith(guid, UNIT_NPC_FLAG_NONE, UNIT_NPC_FLAG_2_NONE);
        return npc && npc->IsAlive() && p.CanSeeOrDetect(npc) ? npc : nullptr;
    }

    bool Valid(Offer const& offer)
    {
        if (!Ready || !RpsWorldDecor::Store::Writable() || offer.Deadline <= Clock::now())
            return false;
        Deal const& d = offer.Data;
        Player* seller = Connected(d.Seller, d.SellerAccount, d.SellerGameAccount);
        Player* buyer = Connected(d.Buyer, d.BuyerAccount, d.BuyerGameAccount);
        if (!d.Vendor)
            return seller && buyer && Together(*seller, *buyer);
        Player* player = seller ? seller : buyer;
        Creature* npc = player ? Merchant(*player, offer.Merchant) : nullptr;
        return npc && npc->GetEntry() == d.Vendor;
    }

    void Send(Player& p, std::string const& body)
    {
        WorldPackets::Chat::Chat packet;
        packet.Initialize(CHAT_MSG_WHISPER, LANG_ADDON, &p, &p, body, 0, "", DEFAULT_LOCALE, "NN_DTRADE");
        p.SendDirectMessage(packet.Write());
    }

    void ErrorMessage(Player& p, char const* message, uint64 token = 0)
    {
        Send(p, token ? StringFormat("ERR|{}", token) : "ERR");
        ChatHandler(p.GetSession()).SendSysMessage(message);
    }

    template<class F>
    void Participants(Deal const& d, F&& notify)
    {
        if (Player* seller = Connected(d.Seller, d.SellerAccount, d.SellerGameAccount))
            notify(*seller);
        if (Player* buyer = Connected(d.Buyer, d.BuyerAccount, d.BuyerGameAccount))
            notify(*buyer);
    }

    enum class End { Success, Rejected, Funds, Cancelled, Declined, Unavailable };

    void Complete(uint64 token, End result)
    {
        auto slot = Offers.extract(token);
        if (slot.empty())
            return;
        Deal const& d = slot.mapped().Data;
        bool const committed = result == End::Success;
        World::Finish({d.Next.Key}, committed);
        Active.erase(d.Seller);
        Active.erase(d.Buyer);
        Participants(d, [&](Player& p)
        {
            // Only the buyer may see a wallet failure. Expiry no longer applies once submitted.
            char const* reason = "REJECTED";
            std::string message;
            if (committed)
                message = StringFormat("Сделка завершена. Экземпляр №{}.", d.Next.Key);
            else if (result == End::Funds && p.GetGUID().GetCounter() == d.Buyer)
            {
                reason = "FUNDS";
                message = "Недостаточно жетонов для покупки.";
            }
            else if (result == End::Unavailable && slot.mapped().Deadline <= Clock::now())
            {
                reason = "EXPIRED";
                message = "Время предложения истекло. Резерв снят.";
            }
            else if (result == End::Unavailable)
            {
                reason = "UNAVAILABLE";
                message = "Условия обмена изменились. Резерв снят.";
            }
            else if (result == End::Cancelled || result == End::Declined)
            {
                reason = result == End::Cancelled ? "CANCELLED" : "DECLINED";
                message = result == End::Cancelled ? "Предложение отменено." : "Получатель отказался от предложения.";
            }
            else if (d.Type == Kind::BuyNpc)
                message = "Покупка не состоялась. Снова откройте «Товары НИП» и проверьте остаток и цену.";
            else
                message = "Сделка отклонена. Проверьте условия обмена.";
            Send(p, committed ? StringFormat("DONE|{}|1", token) : StringFormat("DONE|{}|0|{}", token, reason));
            ChatHandler(p.GetSession()).SendSysMessage(message);
        });
    }

    void Result(uint64 token, Outcome status)
    {
        auto it = Offers.find(token);
        if (it == Offers.end() || !it->second.Writing)
            return;
        if (status == Outcome::Unknown)
        {
            if (!it->second.Uncertain)
                TC_LOG_ERROR("housing", "Collection trade {} awaiting authoritative receipt, item {}", token, it->second.Data.Next.Key);
            it->second.Uncertain = true;
            it->second.Checking = false;
            it->second.Deadline = Clock::now() + std::chrono::seconds(5);
            return;
        }
        Complete(token, status == Outcome::Committed ? End::Success :
            status == Outcome::InsufficientFunds ? End::Funds : End::Rejected);
    }

    void Respond(Player& p, Request const& request)
    {
        uint64 id = p.GetGUID().GetCounter();
        auto it = Offers.find(request.Key);
        if (it == Offers.end() || !Active.contains(id) || Active.at(id) != request.Key)
            return ErrorMessage(p, "Предложение уже закрыто или недоступно.", request.Key);
        Offer& offer = it->second;
        Deal const& d = offer.Data;
        if (offer.Writing)
            return Send(p, StringFormat("PENDING|{}", request.Key));
        if (request.Action == Verb::Cancel)
            return Complete(request.Key, !d.Vendor && id == d.Buyer ? End::Declined : End::Cancelled);
        if (!d.Vendor && id != d.Buyer)
            return ErrorMessage(p, "Принять предложение может только получатель.", request.Key);
        if (!Valid(offer))
            return Complete(request.Key, End::Unavailable);
        offer.Writing = true;
        offer.Checking = true; // No parallel resolve while the original commit is in flight.
        Participants(d, [&](Player& actor) { Send(actor, StringFormat("PENDING|{}", request.Key)); });
        Store::Commit(d, [token = request.Key](Outcome outcome) { Result(token, outcome); });
    }

    void Invite(Player& p, Deal const& d, bool confirm, std::string const& peer, int64 seconds = Lifetime.count())
    {
        auto const& i = d.Next;
        Send(p, StringFormat("OFFER|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", d.Token, uint32(d.Type),
            confirm ? 1 : 0, peer, d.Type == Kind::BuyNpc ? 0 : i.Key, i.Decor,
            i.Colors[0], i.Colors[1], i.Colors[2], d.Price, d.Fee, seconds));
        std::string name = StringFormat("Декор {}", i.Decor);
        if (auto model = sHouseDecorStore.LookupEntry(i.Decor))
            if (char const* localized = model->Name[p.GetSession()->GetSessionDbcLocale()]; localized && *localized)
                name = localized;
        char const* operation = d.Type == Kind::Gift ? "Подарок" : (d.Type == Kind::SellNpc || !confirm ? "Продажа" : "Покупка");
        ChatHandler(p.GetSession()).SendSysMessage(StringFormat(
            "{} · {} · {} · цвета {}/{}/{} · {} жет. · комиссия {}. {}. Отмена — .gdecor trade cancel {}. Срок {} с.",
            operation, peer, name, i.Colors[0], i.Colors[1], i.Colors[2], d.Price, d.Fee,
            confirm ? StringFormat("Принять — .gdecor trade accept {}", d.Token) : "Ожидается ответ получателя", d.Token, seconds));
    }

    // Reopen the current deal after /reload. Never resubmit the transaction.
    void Resume(Player& p, Offer const& offer)
    {
        Deal const& d = offer.Data;
        if (offer.Writing)
            return Send(p, StringFormat("PENDING|{}", d.Token));
        if (!Valid(offer))
            return Complete(d.Token, End::Unavailable);
        bool confirm = d.Vendor || p.GetGUID().GetCounter() == d.Buyer;
        std::string name = StringFormat("НИП {}", d.Vendor);
        if (!d.Vendor)
        {
            Player* peer = confirm ? Connected(d.Seller, d.SellerAccount, d.SellerGameAccount)
                                   : Connected(d.Buyer, d.BuyerAccount, d.BuyerGameAccount);
            if (!peer)
                return Complete(d.Token, End::Unavailable);
            name = peer->GetName();
        }
        Invite(p, d, confirm, name, std::max<int64>(1, std::chrono::ceil<std::chrono::seconds>(offer.Deadline - Clock::now()).count()));
    }

    bool Idle(uint64 id) { return !Active.contains(id) && !Reading.contains(id); }

    void Propose(Player& p, Player* peer, Creature* npc, Deal d)
    {
        if (peer && !Together(p, *peer))
            return ErrorMessage(p, TooFar);
        if (!Idle(p.GetGUID().GetCounter()) || (peer && !Idle(peer->GetGUID().GetCounter())))
            return ErrorMessage(p, Conflict);
        Player* buyer = peer ? peer : d.Type == Kind::BuyNpc ? &p : nullptr;
        if (d.Type != Kind::BuyNpc)
        {
            d.Seller = p.GetGUID().GetCounter();
            d.SellerAccount = p.GetSession()->GetBattlenetAccountId();
            d.SellerGameAccount = p.GetSession()->GetAccountId();
        }
        if (buyer)
        {
            d.Buyer = buyer->GetGUID().GetCounter();
            d.BuyerAccount = buyer->GetSession()->GetBattlenetAccountId();
            d.BuyerGameAccount = buyer->GetSession()->GetAccountId();
            if (!World::HasTradeCapacity(d.BuyerAccount))
                return ErrorMessage(p, "У получателя нет свободного места для покупки или подарка.");
            d.Next.Account = d.BuyerAccount;
        }
        d.Token = NewToken();
        if (d.Type == Kind::BuyNpc)
        {
            d.Next.Author = d.Buyer;
            d.Next.Key = World::AllocateTradeItemId();
        }
        ++d.Next.Revision;
        if (!World::ReserveTrade(d.Next, d.Next.Revision - 1, d.SellerAccount))
            return ErrorMessage(p, Stale);
        Offers.emplace(d.Token, Offer{d, npc ? npc->GetGUID() : ObjectGuid::Empty, Clock::now() + Lifetime});
        Active.emplace(p.GetGUID().GetCounter(), d.Token);
        if (peer)
        {
            Active.emplace(d.Buyer, d.Token);
            Invite(*peer, d, true, p.GetName());
        }
        Invite(p, d, !peer, peer ? peer->GetName() : StringFormat("НИП {}", d.Vendor));
    }

    Item const* Stored(Player const& p, Request const& request)
    {
        Ledger const& items = World::Inventory();
        auto const* item = items.Find(request.Key);
        if (!item || !CanOffer(*item, p.GetSession()->GetBattlenetAccountId(), request.Revision)
            || items.Pending(request.Key) || RpsWorldDecor::Models::IsReserved(item->Decor))
            return nullptr;
        return item;
    }

    template<class Row, class Format>
    void Page(Player& p, std::vector<Row> const& rows, uint32 page, uint32 vendor, Format format)
    {
        uint32 pages = std::max(1u, uint32((rows.size() + PageSize - 1) / PageSize));
        if (page > pages)
            return ErrorMessage(p, "Список изменился. Откройте первую страницу.");
        Send(p, StringFormat("LIST|{}|{}|{}", page, pages, vendor));
        for (size_t i = size_t(page - 1) * PageSize; i < rows.size() && i < size_t(page) * PageSize; ++i)
            Send(p, format(rows[i]));
        Send(p, "END");
    }

    void List(Player& p, Request const& request)
    {
        Ledger const& ledger = World::Inventory();
        uint32 const account = p.GetSession()->GetBattlenetAccountId();
        auto items = ledger.Available(account);
        std::erase_if(items, [&](Id id)
        {
            auto const* item = ledger.Find(id);
            return !item || !CanOffer(*item, account, item->Revision) || RpsWorldDecor::Models::IsReserved(item->Decor);
        });
        uint32 page = request.Page;
        if (request.Action == Verb::ItemPage)
        {
            auto it = std::ranges::find(items, request.Key);
            if (it == items.end())
                return ErrorMessage(p, Stale);
            page = 1 + uint32(it - items.begin()) / PageSize;
        }
        Page(p, items, page, 0, [&](Id key)
        {
            Item const& i = *ledger.Find(key);
            return StringFormat("ITEM|{}|{}|{}|{}|{}|{}", i.Key, i.Revision, i.Decor, i.Colors[0], i.Colors[1], i.Colors[2]);
        });
    }

    void VendorRequest(Player& p, Request const& request)
    {
        ObjectGuid const source = p.GetTarget();
        Creature* npc = Merchant(p, source);
        if (!npc || (request.Vendor && request.Vendor != npc->GetEntry()))
            return ErrorMessage(p, NoMerchant);
        Item const* selling = request.Action == Verb::Sell ? Stored(p, request) : nullptr;
        if (request.Action == Verb::Sell && !selling)
            return ErrorMessage(p, Stale);
        uint64 const id = p.GetGUID().GetCounter();
        uint32 const entry = npc->GetEntry();
        uint32 const account = p.GetSession()->GetBattlenetAccountId();
        uint32 const game = p.GetSession()->GetAccountId();
        uint64 const read = NewToken();
        Reading.emplace(id, Lookup{read, Clock::now() + std::chrono::seconds(12)});
        Store::Products(entry, selling, [request, source, entry, id, account, game, read](std::vector<Product> products)
        {
            auto it = Reading.find(id);
            if (it == Reading.end() || it->second.Token != read)
                return;
            bool expired = it->second.Deadline <= Clock::now();
            Reading.erase(it);
            if (expired)
                return;
            Player* actor = Connected(id, account, game);
            if (!actor)
                return;
            Creature* current = Merchant(*actor, source);
            if (!current || current->GetEntry() != entry || !RpsWorldDecor::Store::Writable())
                return ErrorMessage(*actor, NoMerchant);

            std::erase_if(products, [](Product const& item)
            {
                return RpsWorldDecor::Models::IsReserved(item.Decor) || !RpsWorldDecor::Plot::InCatalog(item.Decor);
            });
            if (products.empty())
                return ErrorMessage(*actor, request.Action == Verb::Sell
                    ? "Торговец не выкупает этот экземпляр. Нужна подтверждённая покупка у НИП дороже цены выкупа."
                    : "Здесь нет предложений декора.");
            if (request.Action == Verb::Shop)
                return Page(*actor, products, request.Page, entry, [](Product const& product)
                {
                    return StringFormat("PRODUCT|{}|{}|{}|{}|{}", product.Decor, product.Version,
                        product.Price, product.Buyback, product.Stock);
                });

            Deal d;
            d.Vendor = entry;
            if (request.Action == Verb::Buy)
            {
                d.Type = Kind::BuyNpc;
                d.Next.Decor = request.Decor;
            }
            else
            {
                Item const* stored = Stored(*actor, request);
                if (!stored)
                    return ErrorMessage(*actor, Stale);
                d.Type = Kind::SellNpc;
                d.Next = *stored;
                d.Next.Status = State::Retired;
            }
            auto product = std::ranges::find(products, d.Next.Decor, &Product::Decor);
            if (product == products.end() || (d.Type == Kind::BuyNpc ? !product->Stock || product->Version != request.Version :
                !product->Buyback || product->Stock == std::numeric_limits<uint32>::max()))
                return ErrorMessage(*actor, "У торговца нет такого предложения. Обновите товары.");
            d.Price = d.Type == Kind::BuyNpc ? product->Price : product->Buyback;
            d.Version = product->Version;
            Propose(*actor, nullptr, current, d);
        });
    }
}

bool Available()
{
    return IsWorldThread() && Configured() && Ready && RpsWorldDecor::Store::Writable();
}

bool CanStart(Player const& p)
{
    return Available() && Personal(p) && Idle(p.GetGUID().GetCounter());
}

void Execute(Player& p, std::string_view args)
{
    if (!IsWorldThread() || !Configured() || !Ready)
        return ErrorMessage(p, "Обмен декором временно недоступен.");
    if (!p.GetSession() || p.GetSession()->PlayerDisconnected() || p.GetSession()->isLogingOut()
        || Connected(p.GetGUID().GetCounter(), p.GetSession()->GetBattlenetAccountId(), p.GetSession()->GetAccountId()) != &p)
        return;
    auto request = Parse(args);
    if (!request)
        return ErrorMessage(p, Usage);
    if (request->Action == Verb::Cancel || request->Action == Verb::Accept)
        return Respond(p, *request);
    if (request->Action == Verb::List)
    {
        auto active = Active.find(p.GetGUID().GetCounter());
        // Correlate an explicit status check with this character's active deal.
        // An unsolicited invitation is otherwise indistinguishable from Resume.
        if (request->Check)
            Send(p, StringFormat("STATE|{}|{}", request->Check, active == Active.end() ? 0 : active->second));
        if (active != Active.end())
            return Resume(p, Offers.at(active->second));
    }
    if (!Available())
        return ErrorMessage(p, "Хранилище декора временно недоступно для обмена.");
    if (!Personal(p))
        return ErrorMessage(p, PersonalOnly);
    if (!Idle(p.GetGUID().GetCounter()))
        return ErrorMessage(p, Conflict);
    if (request->Action == Verb::List || request->Action == Verb::ItemPage)
        return List(p, *request);
    if (request->Action != Verb::Give)
        return VendorRequest(p, *request);

    Item const* item = Stored(p, *request);
    if (!item)
        return ErrorMessage(p, Stale);
    Player* peer = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(request->Peer));
    if (!peer || peer->GetGUID().GetCounter() != request->Peer || !Together(p, *peer))
        return ErrorMessage(p, TooFar);
    Deal d;
    d.Next = *item;
    d.Type = request->Price ? Kind::Sale : Kind::Gift;
    d.Price = request->Price;
    d.Fee = Commission(request->Price);
    Propose(p, peer, nullptr, d);
}

void Logout(Player const& p)
{
    uint64 id = p.GetGUID().GetCounter();
    Reading.erase(id);
    auto it = Active.find(id);
    if (it != Active.end() && !Offers.at(it->second).Writing)
        Complete(it->second, End::Unavailable);
}

void Update()
{
    if (!Configured())
        return;
    bool const available = Store::Update();
    if (available && !Ready)
        TC_LOG_INFO("housing", "RPS collection trade ready");
    Ready = available;
    if (Offers.empty() && Reading.empty())
        return;
    static Clock::time_point next;
    auto now = Clock::now();
    if (now < next)
        return;
    next = now + std::chrono::milliseconds(500);
    std::erase_if(Reading, [now](auto const& pair) { return pair.second.Deadline <= now; });
    for (auto it = Offers.begin(); it != Offers.end(); )
    {
        auto& [token, offer] = *it++;
        if (!offer.Writing)
        {
            if (!Valid(offer))
                Complete(token, End::Unavailable);
        }
        else if (!offer.Checking && offer.Deadline <= now)
        {
            offer.Checking = true;
            Store::Resolve(offer.Data, [ticket = token](Outcome result) { Result(ticket, result); });
        }
    }
}
}
