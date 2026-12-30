#include "RoleplayPropertyMarket.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayPropertyGossip.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyAccessPolicy.h"
#include "RoleplayPropertyExpiry.h"
#include "RoleplayPropertyFurnishing.h"
#include "RoleplayPropertyGrant.h"
#include "RoleplayPropertyInteriors.h"
#include "RoleplayPropertyTrade.h"
#include "RoleplayPropertyTransfer.h"
#include "AccountMgr.h"
#include "Chat.h"
#include "Config.h"
#include "Creature.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "GameTime.h"
#include "Housing.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "Util.h"
#include "WorldSession.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <mutex>
#include <set>
#include <shared_mutex>

namespace RpsProperty::Market
{
namespace
{
    using Clock = std::chrono::steady_clock;
    using SourceKey = std::pair<uint8, uint64>;
    using Options = std::vector<std::pair<std::string, std::string>>;
    constexpr uint32 PageSize = 20;
    constexpr auto Timeout = std::chrono::seconds(120);
    constexpr auto WaitForAddon = std::chrono::seconds(2);
    constexpr char Expired[] = "Подойдите к двери или распорядителю и откройте меню заново.";

    struct Interaction
    {
        uint64 Id;
        uint32 Account;
        Endpoint Source;
        ObjectGuid Guid;
        Clock::time_point Start;
        bool Shown = false, Fallback = false;
        std::set<std::string> Actions;
        bool AdmissionUsed = false;
    };

    bool Active = false, Payments = false;
    bool Interiors = false, Expiry = false, Grants = false;
    // The WORLD thread owns interactions and the store. Only this small index
    // and the pending input queues are shared with map updates.
    std::shared_mutex IndexLock;
    std::set<SourceKey> Entrances;
    std::set<uint64> Templates;
    std::map<uint64, std::pair<uint64, uint64>> Owners;
    std::mutex QueueLock;
    std::map<ObjectGuid, ObjectGuid> Opens;
    std::set<SourceKey> Deleted;
    std::map<SourceKey, Clock::time_point> Retiring;
    std::map<ObjectGuid, Interaction> Sessions;

    uint64 NextInteraction()
    {
        static uint64 next = uint64(GameTime::GetGameTime()) * 1000;
        return ++next;
    }

    std::string const& FieldValue(Fields const& fields, std::string const& name)
    {
        static std::string const empty;
        auto found = fields.find(name);
        return found == fields.end() ? empty : found->second;
    }

    uint64 Number(std::string_view text)
    {
        uint64 n = 0;
        auto const end = text.data() + text.size();
        auto const result = std::from_chars(text.data(), end, n);
        return result.ec == std::errc{} && result.ptr == end ? n : 0;
    }

    // The optional steward may service a lease even after its last bound
    // source was deleted. It never grants entry or creates a new contract.
    Route Steward;

    Interaction* Current(Player const& player, uint64 session)
    {
        auto it = Sessions.find(player.GetGUID());
        if (!session || it == Sessions.end())
            return nullptr;

        Interaction& current = it->second;
        Endpoint live;
        if (current.Id != session || current.Account != player.GetSession()->GetAccountId()
            || Clock::now() - current.Start >= Timeout || !Resolve(player, current.Guid, live)
            || current.Source != live || !IsEntrance(live.Kind, live.Spawn))
            return nullptr;
        return &current;
    }

    bool IsOwner(Player const& player, Unit const& unit)
    {
        return (unit.Status == Owned || unit.Status == Parked) && unit.Owner == player.GetGUID().GetCounter();
    }

    Route const* FindRoute(Player const& player, Unit const& unit, Endpoint const& source)
    {
        auto it = std::ranges::find(unit.Routes, source, &Route::Source);
        if (it != unit.Routes.end())
            return &*it;
        if (Steward.Source.Spawn && source == Steward.Source && !unit.Contract && IsOwner(player, unit))
            return &Steward;
        return nullptr;
    }

    bool CanManageRoutes(Player const& player)
    {
        auto permissions = player.GetSession()->GetRBACData();
        return permissions && permissions->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_ROUTES);
    }

    bool Visible(Player const& player, Unit const& unit, Endpoint const* source = nullptr, bool purchaseOnly = false)
    {
        if (!AccessPolicy::Available(unit, Interiors, false))
            return false;
        if (unit.Status == Listed)
            return true;
        if (!purchaseOnly && (IsOwner(player, unit) || CanEnter(player, unit) || (unit.Status == Public && CanManageRoutes(player))))
            return true;

        // An offer reveals this address only to its recipient at this source.
        // It is neither a key nor an entry in the remote directory.
        return source && unit.Status == Owned && HandoverEnabled() && HasOffer(player, unit, *source);
    }

    bool HereOrVisibleOutside(Player const& player, Unit const& unit)
    {
        return std::ranges::any_of(unit.Routes, [&](Route const& route)
        {
            float x, y, z;
            return Locate(player, route.Source, x, y, z);
        });
    }

    bool Available(Unit const& unit)
    {
        return !Store::Busy(unit.Id) && AccessPolicy::Available(unit, Interiors, IsClosing(unit.PropertyId))
            && (unit.MapId == 2783 || RpsProperty::WmoEnabled());
    }

    Fields Card(Player const& player, Unit const& unit, Route const* route)
    {
        uint32 flags = route && Available(unit) ? route->Flags : 0;
        bool owner = IsOwner(player, unit);
        bool manage = (owner && unit.Status == Owned) || (unit.Status == Public && CanManageRoutes(player));
        uint64 const now = uint64(GameTime::GetGameTime());
        bool const noProfile = (unit.Status == Listed || unit.Status == Parked) && Payments && !FindProfile(player);
        bool const apartment = owner && Payments && Interiors && unit.Contract && !Store::Busy(unit.Id)
            && route && (route->Flags & Enter) && AccessPolicy::Available(unit, Interiors, false);
        bool const service = owner && Payments && route && !unit.Contract && !Store::Busy(unit.Id)
            && AccessPolicy::Available(unit, Interiors, false);
        auto flag = [](bool yes) { return yes ? "1" : "0"; };
        Fields card{
            { "unitId", std::to_string(unit.Id) }, { "name", unit.Name }, { "mapId", std::to_string(unit.MapId) },
            { "status", std::to_string(unit.Status) }, { "revision", std::to_string(unit.Revision) },
            { "owner", flag(owner) }, { "reason", AccessReason(player, unit) }, { "canManage", flag(manage) },
            { "price", std::to_string(unit.Price) }, { "rent", std::to_string(unit.Rent) },
            { "refund", std::to_string(unit.Refund) }, { "days", std::to_string(unit.Days) },
            { "maxDays", std::to_string(unit.MaxDays) }, { "paidUntil", std::to_string(unit.PaidUntil) },
            { "contract", std::to_string(unit.Contract) }, { "templateId", std::to_string(unit.TemplateId) },
            { "aligned", flag(!unit.Contract && unit.Id != unit.TemplateId) },
            { "interiors", flag(Interiors) }, { "noProfile", flag(noProfile) }, { "now", std::to_string(now) },
            { "graceDays", std::to_string(unit.GraceDays) },
            { "graceUntil", std::to_string(unit.PaidUntil ? unit.PaidUntil + uint64(unit.GraceDays) * 86400 : 0) },
            { "canEnter", flag((flags & Enter) && CanEnter(player, unit)) },
            { "canPark", flag(apartment && unit.Status == Owned) },
            { "canResume", flag(apartment && unit.Status == Parked && !noProfile && Available(unit)) },
            { "canPreview", flag((flags & Preview) && unit.Status == Listed) },
            { "canBuy", flag(Payments && (flags & Buy) && unit.Status == Listed && !noProfile && (unit.Contract != 2 || StarterEnabled())) },
            { "canRenew", flag(service && (route->Flags & Renew) && !ExpiredForRelease(unit, now)) },
            { "canSell", flag(service && (route->Flags & Sell) && (Interiors || now < unit.PaidUntil)) }
        };
        AddTradeOptions(card, player, unit, route);
        return card;
    }

    std::string SourceLabel(Player const& player, Interaction const& session)
    {
        if (session.Source.Kind == 1)
        {
            if (GameObject const* go = ObjectAccessor::GetGameObject(player, session.Guid))
                return go->GetName();
        }
        else if (Creature const* npc = ObjectAccessor::GetCreature(player, session.Guid))
            return npc->GetName();
        return "Помещения";
    }

    void ListUnits(Player& player, Request const& request, Interaction const* session)
    {
        std::string const& filter = FieldValue(request.Args, "filter");
        std::string const& search = FieldValue(request.Args, "search");
        std::wstring find;
        if (search.size() > 128 || (!search.empty() && !Utf8toWStr(search, find)))
            return Reply(player, request, {}, "Проверьте строку поиска.");
        wstrToLower(find);

        std::vector<std::pair<uint32, uint64>> sorted;
        bool personal = request.Op == "mine" || filter == "mine";
        for (auto const& [id, unit] : Store::All())
        {
            Route const* route = session ? FindRoute(player, unit, session->Source) : nullptr;
            if ((session && !route) || (filter == "buy" && route && !(route->Flags & Buy))
                || (!find.empty() && !Utf8FitTo(unit.Name, find))
                || !Visible(player, unit, session ? &session->Source : nullptr, filter == "buy"))
                continue;
            if (personal)
            {
                auto key = unit.Keys.find(player.GetGUID().GetCounter());
                if (!IsOwner(player, unit) && (key == unit.Keys.end() || (key->second && key->second <= uint64(GameTime::GetGameTime()))))
                    continue;
            }
            else if (!session && !HereOrVisibleOutside(player, unit))
                continue;
            sorted.emplace_back(route ? route->Sort : 0, id);
        }
        std::ranges::sort(sorted);
        size_t pages = std::max<size_t>(1, (sorted.size() + PageSize - 1) / PageSize);
        size_t page = std::clamp<size_t>(Number(FieldValue(request.Args, "page")), 1, pages);
        Response result;
        result.Data = {
            { "page", std::to_string(page) }, { "pages", std::to_string(pages) }, { "total", std::to_string(sorted.size()) },
            { "sourceName", session ? SourceLabel(player, *session) : (personal ? "Мои дома" : "Найти жильё") },
            { "trade", Payments ? "1" : "0" }, { "interiors", Interiors ? "1" : "0" }
        };
        for (size_t i = (page - 1) * PageSize; i < std::min(sorted.size(), page * PageSize); ++i)
        {
            Unit const& unit = *Store::Get(sorted[i].second);
            result.Rows.push_back(Card(player, unit, session ? FindRoute(player, unit, session->Source) : nullptr));
        }
        Reply(player, request, std::move(result));
    }

    void ShowGossip(Player& player, Interaction& session, Options options)
    {
        session.Actions.clear();
        for (auto const& option : options)
            session.Actions.insert(option.second);
        Gossip(player, session.Guid, session.Id, options);
    }

    void ShowDetail(Player& player, Interaction& session, Unit const& unit, Route const& route)
    {
        Fields data = Card(player, unit, &route);
        ChatHandler chat(player.GetSession());
        Options options;
        std::string id = std::to_string(unit.Id);
        uint64 now = Number(data["now"]);
        uint64 grace = Number(data["graceUntil"]);
        bool overdue = unit.PaidUntil && unit.PaidUntil <= now;
        bool const invited = data["canAccept"] == "1";
        bool const furnished = data["furnished"] == "1";
        if (invited || unit.Status == Listed || IsOwner(player, unit))
        {
            std::string terms = unit.Name + " — ";
            if (invited)
                terms += "предложение от " + data["sender"] + ". " + GossipOffer(unit);
            else if (unit.Status == Listed)
                terms += GossipOffer(unit);
            else if (unit.Status == Parked)
                terms += "ваш дом в архиве. Адрес закреплён за вами. Обстановка восстановится здесь без оплаты";
            else if (unit.Contract)
                terms += "ваш бессрочный дом";
            else
                terms += std::string(overdue ? "срок истёк " : "оплачено до ") + GossipDate(unit.PaidUntil);
            if (unit.Contract)
                terms += ". Без продления и обратного выкупа.";
            else
            {
                terms += ". Продление на " + data["days"] + " дн. за " + data["rent"] + " жет. Предел предоплаты " +
                    data["maxDays"] + " дн. Льготный срок " + data["graceDays"] + " дн.";
                terms += unit.Refund ? " Выкуп " + data["refund"] + " жет." : " Возврат без возмещения.";
                if (!invited && overdue)
                    terms += now < grace ? "\nВход приостановлен. Можно продлить до " + GossipDate(grace) + "."
                                         : "\nЛьготный срок истёк. Продление недоступно.";
            }
            if (furnished)
                terms += "\nМебель прежнего владельца заменяет стартовый комплект. Если откажетесь от неё, она вернётся в его архив.";
            chat.SendSysMessage(terms);
        }

        if (data["canEnter"] == "1")
            options.emplace_back(unit.Name + " — войти", "enter:" + id);
        if (data["canPark"] == "1")
            options.emplace_back("Перенести дом в архив и освободить профиль", "park:" + id);
        if (data["canResume"] == "1")
            options.emplace_back("Восстановить этот дом из архива без оплаты", "resume:" + id);
        if (data["canPreview"] == "1")
            options.emplace_back(unit.Name + " — осмотреть бесплатно", "preview:" + id);
        if (data["canBuy"] == "1")
        {
            std::string title = unit.Contract == 2 ? "Получить дом" : "Купить дом";
            if (invited)
                title = "Купить у " + data["sender"];
            std::string const buy = "buy:" + id;
            options.emplace_back(title + (furnished || invited ? " без мебели владельца — " : " — ") + GossipOffer(unit),
                invited ? buy + ":accept" : buy);
            if (furnished)
                options.emplace_back(title + " с мебелью — " + GossipOffer(unit),
                    invited ? buy + ":accept-furnished" : buy + ":furnished");
            if (!invited && InteriorsEnabled())
                options.emplace_back("Выбрать обстановку из моего архива", "interiors:" + id + ":1");
        }
        else if (data["noProfile"] == "1")
            chat.SendSysMessage(unit.Status == Parked
                ? "Для восстановления нужен свободный профиль дома. Ваш адрес и обстановка сохранены."
                : "На учётной записи нет свободного профиля для покупки дома.");
        if (data["canRenew"] == "1")
            options.emplace_back("Продлить на " + data["days"] + " дн. за " + data["rent"] + " жет.", "renew:" + id);
        if (data["canSell"] == "1")
        {
            std::string title = unit.Refund ? "Вернуть дом за " + data["refund"] + " жет." : "Отказаться от дома без возмещения";
            if (data["canLeave"] == "1")
            {
                options.emplace_back(title + " и забрать обстановку в архив", "sell:" + id);
                options.emplace_back(title + " и оставить мебель покупателю", "sell:" + id + ":furnished");
            }
            else
                options.emplace_back(std::move(title), "sell:" + id);
        }
        if (data["canGive"] == "1")
        {
            chat.SendSysMessage("Выберите игрока рядом с этим входом. На покупку будет до 2 минут. Оставайтесь у входа до ответа.");
            options.emplace_back("Предложить выбранному игроку дом без мебели", "sell:" + id + ":give");
            if (data["canLeave"] == "1")
                options.emplace_back("Предложить выбранному игроку дом с мебелью", "sell:" + id + ":give-furnished");
        }
        if (options.empty())
            chat.SendSysMessage("У этого входа сейчас нет доступных действий.");
        if (std::ranges::any_of(Store::All(), [&](auto const& row)
            { return row.first != unit.Id && FindRoute(player, row.second, session.Source) && Visible(player, row.second, &session.Source); }))
            options.emplace_back("К списку помещений", "back");
        ShowGossip(player, session, std::move(options));
    }

    void ShowDestinations(Player& player, Interaction& session)
    {
        std::vector<std::pair<uint32, uint64>> sorted;
        for (auto const& [id, unit] : Store::All())
            if (Route const* route = FindRoute(player, unit, session.Source); route && Visible(player, unit, &session.Source))
                sorted.emplace_back(route->Sort, id);
        if (sorted.empty())
            return ChatHandler(player.GetSession()).SendSysMessage("Доступных помещений нет.");
        if (sorted.size() == 1)
        {
            Unit const& unit = *Store::Get(sorted.front().second);
            return ShowDetail(player, session, unit, *FindRoute(player, unit, session.Source));
        }

        std::ranges::sort(sorted);
        Options options;
        for (auto const& entry : sorted)
        {
            Unit const& unit = *Store::Get(entry.second);
            std::string label = unit.Name;
            if (unit.Status == Listed)
                label += " — " + GossipOffer(unit);
            else if (unit.Status == Parked)
                label += " — ваш дом в архиве";
            else if (IsOwner(player, unit))
                label += unit.PaidUntil && unit.PaidUntil <= uint64(GameTime::GetGameTime()) ? " — срок истёк" : " — ваш дом";
            else if (unit.Status == Owned && HandoverEnabled() && HasOffer(player, unit, session.Source))
            {
                Fields data;
                AddTradeOptions(data, player, unit, FindRoute(player, unit, session.Source));
                label += data["sender"].empty() ? " — предложение покупки" : " — предложение от " + data["sender"];
            }
            else if (AccessReason(player, unit) == "key")
                label += " — личный ключ";
            else if (unit.Status == Public)
                label += " — городское помещение";
            options.emplace_back(std::move(label), "detail:" + std::to_string(unit.Id));
        }
        ShowGossip(player, session, std::move(options));
    }
}

bool Enabled() { return Active; }
bool TradeEnabled() { return Active && Payments; }
bool InteriorsEnabled() { return Interiors; }
bool ExpiryEnabled() { return TradeEnabled() && Interiors && Expiry; }
bool GrantsEnabled() { return TradeEnabled() && Grants; }

bool AtService(Player const& player, uint64 session, Endpoint const& source)
{
    if (!Active || !player.GetSession() || Retiring.contains({ source.Kind, source.Spawn }))
        return false;

    // Current resolves the original live GUID and rechecks the account,
    // interaction lifetime, distance, visibility and registered spawn.
    Interaction const* current = Current(player, session);
    return current && (current->Shown || current->Fallback) && current->Source == source;
}

bool ExtendService(Player const& player, uint64 session, Endpoint const& source)
{
    if (!AtService(player, session, source))
        return false;

    // On the world thread the validated interaction cannot change between
    // these calls. Restart the seller's wait only after an offer is confirmed.
    Sessions.at(player.GetGUID()).Start = Clock::now();
    return true;
}

bool HasService(Player const& player, Unit const& unit, Endpoint const& source, RouteFlag required)
{
    Route const* route = FindRoute(player, unit, source);
    return route && (route->Flags & required) && CanBind(source) && !Retiring.contains({source.Kind, source.Spawn});
}

bool ServiceAvailable(Unit const& unit)
{
    uint32 flags = 0;
    bool steward = Steward.Source.Spawn && !Retiring.contains({ Steward.Source.Kind, Steward.Source.Spawn })
        && CanBind(Steward.Source)
        && std::ranges::find(unit.Routes, Steward.Source, &Route::Source) == unit.Routes.end();
    for (Route const& route : unit.Routes)
    {
        if (Retiring.contains({ route.Source.Kind, route.Source.Spawn }) || !CanBind(route.Source))
            continue;
        flags |= route.Flags;
        // A registered GO can serve the entire contract at its own entrance.
        // A finance-only GO must not authorize eviction through another door.
        if ((route.Source.Kind == 2 && (route.Flags & (Renew | Sell)) == (Renew | Sell))
            || (route.Source.Kind == 1 && (route.Flags & (Enter | Renew | Sell)) == (Enter | Renew | Sell)))
            steward = true;
    }
    return (flags & Enter) && steward;
}

void Initialize()
{
    if (!RpsProperty::Enabled() || !sConfigMgr->GetBoolDefault("Roleplay.Properties.Market.Enable", false, true))
        return;

    for (auto const& [id, name] : std::initializer_list<std::pair<uint32, char const*>>{
        { rbac::RBAC_PERM_RPS_PROPERTY_ROUTES, "RPS: Manage property entrances" },
        { rbac::RBAC_PERM_RPS_PROPERTY_FINANCE, "RPS: Manage property offers" },
        { rbac::RBAC_PERM_RPS_PROPERTY_VISIT, "RPS: Staff property visit" },
        { rbac::RBAC_PERM_RPS_PROPERTY_LEAVE, "Command: rps home leave" } })
    {
        auto permission = sAccountMgr->GetRBACPermission(id);
        if (!permission || permission->GetName() != name)
        {
            TC_LOG_ERROR("housing", "RPS property market disabled: missing or mismatched permission {}", id);
            return;
        }
    }

    Interiors = sConfigMgr->GetBoolDefault("Roleplay.Properties.Interiors.Enable", false, true);
    if (!Store::Initialize())
    {
        Interiors = false;
        TC_LOG_ERROR("housing", "RPS property market disabled: cannot load unit registry");
        return;
    }

    if ((Interiors && !Transfer::InitializeInteriors()) || !Furnishing::Initialize())
    {
        Interiors = false;
        TC_LOG_ERROR("housing", "RPS property market disabled: incomplete interior archive schema");
        return;
    }
    if (Interiors)
    {
        uint64 const spawn = Number(sConfigMgr->GetStringDefault("Roleplay.Properties.Steward.Spawn", "0", true));
        if (spawn)
        {
            int32 const entry = sConfigMgr->GetIntDefault("Roleplay.Properties.Steward.Entry", 0, true);
            int32 const map = sConfigMgr->GetIntDefault("Roleplay.Properties.Steward.Map", -1, true);
            Endpoint ep{ 2, spawn, uint32(entry), uint32(map) };
            if (entry > 0 && map >= 0 && CanBind(ep))
                Steward = { ep, Renew | Sell, 0 };
            else
                TC_LOG_ERROR("housing", "RPS fallback steward disabled: verify NPC spawn {}, entry {} and map {}", spawn, entry, map);
        }
    }
    Active = true;
    Refresh();
    Payments = sConfigMgr->GetBoolDefault("Roleplay.Properties.Trade.Enable", false, true) && InitializeTrade();
    Expiry = Payments && Interiors && sConfigMgr->GetBoolDefault("Roleplay.Properties.Expiry.Enable", false, true);
    Grants = Payments && sConfigMgr->GetBoolDefault("Roleplay.Properties.Grants.Enable", false, true) && InitializeGrants();
    TC_LOG_INFO("housing", "RPS property market: {} units, trade {}, interiors {}, expiry {}, grants {}",
        Store::All().size(), Payments, Interiors, Expiry, Grants);
}

void Refresh()
{
    decltype(Entrances) next, changed;
    decltype(Templates) templates;
    decltype(Owners) owners;
    if (Steward.Source.Spawn && CanBind(Steward.Source))
        next.emplace(Steward.Source.Kind, Steward.Source.Spawn);
    for (auto const& [id, unit] : Store::All())
    {
        templates.insert(unit.TemplateId);
        bool const enabled = AccessPolicy::Available(unit, Interiors, false);
        if (unit.PropertyId)
            owners[unit.PropertyId] = { enabled ? unit.Owner : 0, unit.PaidUntil };
        if (!enabled)
            continue;
        for (Route const& route : unit.Routes)
            if (CanBind(route.Source))
                next.emplace(route.Source.Kind, route.Source.Spawn);
    }
    {
        std::unique_lock lock(IndexLock);
        std::set_symmetric_difference(next.begin(), next.end(), Entrances.begin(), Entrances.end(), std::inserter(changed, changed.end()));
        Entrances.swap(next);
        Templates.swap(templates);
        Owners.swap(owners);
    }
    for (auto const& [kind, spawn] : changed)
        if (kind == 1)
            GameObjectSettingsAdapter::RefreshSpawn(spawn);
        else
            RefreshNpc(spawn);
}

bool IsEntrance(uint8 kind, uint64 spawnId)
{
    if (!Active || !spawnId)
        return false;
    {
        std::shared_lock lock(IndexLock);
        if (Entrances.contains({ kind, spawnId }))
            return true;
    }
    return Store::PendingRoute(kind, spawnId);
}

bool IsTemplate(uint64 propertyId)
{
    if (!Active || !propertyId)
        return false;
    std::shared_lock lock(IndexLock);
    return Templates.contains(propertyId);
}

bool CanEdit(Player const& player, uint64 propertyId)
{
    if (!propertyId || propertyId != player.GetActivePropertyId() || player.IsPropertyGuest() || !player.HasValidPropertyVisit())
        return false;
    if (!Active)
        return true;
    if (Store::PendingTemplate(propertyId) || IsClosing(propertyId))
        return false;
    std::shared_lock lock(IndexLock);
    if (Templates.contains(propertyId))
        return false;
    auto it = Owners.find(propertyId);
    if (it == Owners.end())
        return !player.GetPropertyVisit()->UnitId;
    auto const& [owner, until] = it->second;
    return player.GetGUID().GetCounter() == owner && (!until || until > uint64(GameTime::GetGameTime()));
}

void QueueOpen(ObjectGuid player, ObjectGuid source)
{
    if (!Active || !player || !source)
        return;
    std::lock_guard lock(QueueLock);
    Opens[player] = source;
}

void OnDeleted(uint8 kind, uint64 spawnId)
{
    if (!IsEntrance(kind, spawnId))
        return;
    std::lock_guard lock(QueueLock);
    Deleted.emplace(kind, spawnId);
}

void Update()
{
    if (!Active)
        return;

    Store::Update();
    if (Payments)
        UpdateTrade();
    if (Interiors)
        UpdateInteriors();
    if (Grants)
        UpdateGrants();
    decltype(Opens) requests;
    decltype(Deleted) removed;
    {
        std::lock_guard lock(QueueLock);
        requests.swap(Opens);
        removed.swap(Deleted);
    }

    auto now = Clock::now();
    for (auto const& key : removed)
        Retiring[key] = now;
    for (auto const& [key, retry] : Retiring)
        if (now >= retry)
            removed.insert(key);

    // Removing a source retires its routes. It never removes the template,
    // a personal scene or the return point already held by a visitor.
    if (!removed.empty())
    {
        if (Steward.Source.Spawn && removed.contains({ Steward.Source.Kind, Steward.Source.Spawn }))
        {
            Steward = {};
            Refresh();
            TC_LOG_ERROR("housing", "RPS fallback steward removed. Check property service routes before resuming expiry.");
        }
        std::erase_if(Sessions, [&](auto const& entry)
        {
            Endpoint const& ep = entry.second.Source;
            return removed.contains({ ep.Kind, ep.Spawn });
        });
        for (auto const& [id, unit] : Store::All())
        {
            auto match = [&](Route const& route) { return removed.contains({ route.Source.Kind, route.Source.Spawn }); };
            if (!AccessPolicy::Available(unit, Interiors, false) || !std::ranges::any_of(unit.Routes, match))
                continue;
            if (Store::Busy(id))
                continue;
            Unit next = unit;
            std::erase_if(next.Routes, match);
            Store::Save(std::move(next), 0, "source_deleted", [id](bool ok)
            {
                if (!ok)
                    TC_LOG_ERROR("housing", "Unable to detach deleted entrance for unit {}", id);
            });
        }
        // A pending first binding is absent from All() until readback. Keep the
        // deleted key until that write, and any subsequent detach, have settled.
        for (auto const& key : removed)
        {
            bool linked = std::ranges::any_of(Store::All(), [&](auto const& row)
            {
                return AccessPolicy::Available(row.second, Interiors, false) && std::ranges::any_of(row.second.Routes, [&](Route const& route)
                {
                    return route.Source.Kind == key.first && route.Source.Spawn == key.second;
                });
            });
            if (linked || Store::PendingRoute(key.first, key.second))
                Retiring[key] = now + std::chrono::seconds(2);
            else
                Retiring.erase(key);
        }
    }

    if (ExpiryEnabled())
        UpdateExpiry();

    for (auto const& [guid, source] : requests)
    {
        auto old = Sessions.find(guid);
        if (old != Sessions.end() && old->second.Guid == source && now - old->second.Start < std::chrono::milliseconds(250))
            continue;

        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        Endpoint endpoint;
        if (!player || !Resolve(*player, source, endpoint) || !IsEntrance(endpoint.Kind, endpoint.Spawn)
            || Retiring.contains({ endpoint.Kind, endpoint.Spawn }))
            continue;
        Interaction& session = Sessions.insert_or_assign(guid, Interaction{
            NextInteraction(), player->GetSession()->GetAccountId(), endpoint, source, now, false, false, {} }).first->second;
        ListUnits(*player, { "open", std::to_string(session.Id), session.Id, 0, {} }, &session);
    }

    for (auto it = Sessions.begin(); it != Sessions.end();)
    {
        Interaction& session = it->second;
        Player* player = ObjectAccessor::FindConnectedPlayer(it->first);
        if (!player || player->GetActivePropertyId() || now - session.Start >= Timeout)
        {
            it = Sessions.erase(it);
            continue;
        }

        if (!session.Shown && !session.Fallback && now - session.Start >= WaitForAddon)
        {
            // Invalidate all AIO responses from the first surface before
            // issuing any actions on the second one.
            session.Fallback = true;
            session.Id = NextInteraction();
            if (Current(*player, session.Id))
                ShowDestinations(*player, session);
        }
        ++it;
    }
}

void Reply(Player& player, Request const& request, Response result, std::string const& error)
{
    if (request.Id.empty())
    {
        ChatHandler chat(player.GetSession());
        if (!error.empty())
            return chat.SendSysMessage(error);
        std::string const& message = FieldValue(result.Data, "message");
        if (!message.empty())
            chat.SendSysMessage(message);

        std::string const& status = FieldValue(result.Data, "status");
        std::string const& quote = FieldValue(result.Data, "quoteId");
        std::string id = std::to_string(request.UnitId);
        if (request.Op == "confirm" || request.Op == "status")
        {
            if (status == "done")
            {
                std::string receipt = "Дом № " + id + ". Баланс " + FieldValue(result.Data, "before") + " → " +
                    FieldValue(result.Data, "after") + " жет.";
                std::string const& action = FieldValue(result.Data, "action");
                if (action == "park")
                    receipt += " Дом в архиве. Профиль свободен, договор и обстановка сохранены. Доступ гостей сброшен.";
                else if (action == "resume")
                    receipt += " Дом восстановлен без повторной оплаты. Заново выдайте ключи и привяжите питомцев.";
                else if (action == "expired" && !FieldValue(result.Data, "refundRemaining").empty())
                {
                    receipt += " Всего возвращено " + FieldValue(result.Data, "refundPaid") + " жет.";
                    if (uint64 remaining = Number(FieldValue(result.Data, "refundRemaining")))
                        receipt += " Ещё " + std::to_string(remaining) + " жет. поступит, когда в кошельке освободится место.";
                }
                if (uint64 until = Number(FieldValue(result.Data, "paidUntil")))
                    receipt += " Оплачено до " + GossipDate(until) + ".";
                return chat.SendSysMessage(receipt);
            }
            if ((status == "pending" || status == "unknown") && Number(quote))
                if (Interaction* session = Current(player, request.Session); session && session->Fallback)
                    ShowGossip(player, *session, { { "Проверить операцию № " + quote, "status:" + id + ":" + quote } });
            return;
        }

        if (request.Op == "quote" || request.Op == "interiors")
        {
            Interaction* session = Current(player, request.Session);
            Unit const* unit = Store::Get(request.UnitId);
            if (!session || !session->Fallback || !unit || !FindRoute(player, *unit, session->Source)
                || !Visible(player, *unit, &session->Source))
                return chat.SendSysMessage(Expired);
            Options options;
            if (request.Op == "interiors")
            {
                if (!InteriorsEnabled() || unit->Status != Listed)
                    return chat.SendSysMessage("Архив обстановки сейчас недоступен.");
                for (Fields const& row : result.Rows)
                {
                    std::string const& interior = FieldValue(row, "interiorId");
                    if (!Number(interior))
                        continue;
                    std::string label = "Архив № " + interior + " — " + FieldValue(row, "name") + ", " +
                        GossipDate(Number(FieldValue(row, "archivedAt"))) + ".";
                    if (FieldValue(row, "storageOnly") == "1")
                        label += " Обстановка передана следующему владельцу. Вы можете забрать оставшиеся вещи со склада.";
                    else
                        label += " Комнат " + FieldValue(row, "roomCount") + ", предметов " + FieldValue(row, "decorCount") + ".";
                    options.emplace_back(std::move(label), "buy:" + id + ":" + interior);
                }
                chat.SendSysMessage(options.empty() ? "Подходящих архивов обстановки пока нет." :
                    "Выберите архив для расчёта. Восстановление обстановки произойдёт при подтверждении покупки.");
                uint64 page = Number(FieldValue(result.Data, "page"));
                if (page > 1)
                    options.emplace_back("Предыдущие архивы", "interiors:" + id + ":" + std::to_string(page - 1));
                if (page && page < Number(FieldValue(result.Data, "pages")))
                    options.emplace_back("Ещё архивы", "interiors:" + id + ":" + std::to_string(page + 1));
            }
            else
            {
                // A late quote cannot outlive its original interaction at the source.
                auto remaining = std::chrono::duration_cast<std::chrono::seconds>(session->Start + Timeout - Clock::now()).count();
                uint64 now = uint64(GameTime::GetGameTime());
                auto optionChanged = [&](char const* name)
                {
                    return (FieldValue(request.Args, name) == "1") != (FieldValue(result.Data, name) == "1");
                };
                if (status != "quoted" || !Number(quote) || FieldValue(result.Data, "unitId") != id ||
                    FieldValue(request.Args, "action") != FieldValue(result.Data, "action") ||
                    optionChanged("furnished") || optionChanged("give") || optionChanged("accept") ||
                    remaining <= 0 || Number(FieldValue(result.Data, "expires")) <= now ||
                    Number(FieldValue(result.Data, "interiorId")) != Number(FieldValue(request.Args, "interiorId")))
                    return chat.SendSysMessage("Расчёт недоступен. Запросите условия ещё раз.");
                result.Data["expires"] = std::to_string(std::min(now + uint64(remaining), Number(FieldValue(result.Data, "expires"))));
                std::string prompt = GossipEstimate(result);
                if (prompt.empty() || prompt.size() >= 4096)
                    return chat.SendSysMessage("Расчёт недоступен. Запросите условия ещё раз.");
                chat.SendSysMessage(prompt);
                options.emplace_back(std::move(prompt), "confirm:" + id + ":" + quote);
            }
            options.emplace_back("Вернуться к условиям", "detail:" + id);
            ShowGossip(player, *session, std::move(options));
        }
        return;
    }
    result.Data["ok"] = error.empty() ? "1" : "0";
    if (!error.empty())
        result.Data["error"] = error;
    Send(player, request, result);
}

void Select(Player& player, uint64 sessionId, std::string const& action)
{
    Interaction* session = Current(player, sessionId);
    if (!session || !session->Fallback || !session->Actions.contains(action))
        return ChatHandler(player.GetSession()).SendSysMessage(Expired);
    session->Actions.clear();
    if (action == "back")
        return ShowDestinations(player, *session);

    size_t separator = action.find(':');
    if (separator == std::string::npos)
        return;
    size_t suffix = action.find(':', separator + 1);
    Request request{ action.substr(0, separator), {}, sessionId, Number(action.substr(separator + 1, suffix - separator - 1)), {} };
    std::string extra = suffix == std::string::npos ? std::string() : action.substr(suffix + 1);
    if (request.Op == "status" && Number(extra))
    {
        // A successful sale can make this address disappear from the original list.
        request.Args["quoteId"] = extra;
        return Handle(player, request);
    }
    Unit const* unit = Store::Get(request.UnitId);
    Route const* route = unit ? FindRoute(player, *unit, session->Source) : nullptr;
    if (!route || !Visible(player, *unit, &session->Source))
        return ChatHandler(player.GetSession()).SendSysMessage(Expired);
    if (request.Op == "detail")
        return ShowDetail(player, *session, *unit, *route);
    if (request.Op == "confirm" && Number(extra))
        request.Args["quoteId"] = extra;
    else if (request.Op == "interiors" && InteriorsEnabled() && Number(extra))
        request.Args["page"] = extra;
    else if (request.Op == "buy" || request.Op == "renew" || request.Op == "sell" || request.Op == "park" || request.Op == "resume")
    {
        if (!extra.empty())
        {
            // These suffixes are disjoint from the numeric personal archive ID.
            if (request.Op == "buy" && InteriorsEnabled() && Number(extra))
                request.Args["interiorId"] = extra;
            else if (request.Op == "buy" && (extra == "accept" || extra == "accept-furnished"))
                request.Args["accept"] = "1";
            else if (request.Op == "sell" && (extra == "give" || extra == "give-furnished"))
                request.Args["give"] = "1";
            else if (extra != "furnished" || (request.Op != "sell" && request.Op != "buy"))
                return ChatHandler(player.GetSession()).SendSysMessage(Expired);
            if (extra == "furnished" || extra == "accept-furnished" || extra == "give-furnished")
                request.Args["furnished"] = "1";
        }
        request.Args["action"] = request.Op;
        request.Op = "quote";
    }
    else if (request.Op != "enter" && request.Op != "preview")
        return ChatHandler(player.GetSession()).SendSysMessage(Expired);
    Handle(player, request);
}

void Handle(Player& player, Request const& request)
{
    if (!Active || !player.IsInWorld())
        return Reply(player, request, {}, "Управление домами отключено.");

    auto const& op = request.Op;
    if (op == "nativePrice")
        return NativePrice(player, request);
    if (op == "shown")
    {
        if (Interaction* session = Current(player, request.Session); session && !session->Fallback)
            session->Shown = true;
        return;
    }
    if (op == "staff" || op == "bind" || op == "unbind" || op == "publish")
        return Admin(player, request);
    if (op == "history" || op == "balance" || op == "status")
        return Trade(player, request, nullptr, nullptr);
    if (op == "interiors" && !request.UnitId)
        return ListInteriors(player, request, nullptr);
    if (op == "recall")
        return Recall(player, request);
    if (op == "leave")
    {
        if (!player.GetActivePropertyId() || !player.LeaveProperty())
            return Reply(player, request, {}, "Сейчас нельзя выйти из дома.");
        return Reply(player, request);
    }
    if (op == "visit")
    {
        Visit const* visit = player.GetPropertyVisit();
        if (!visit || !player.HasValidPropertyVisit() || player.IsBeingTeleported() || !CanVisit(player, *visit, false))
            return Reply(player, request, {}, "Сначала войдите в дом и дождитесь подтверждения визита.");
        Housing const* scene = visit->Guest ? player.GetGuestPropertyScene(visit->PropertyId) : player.GetHousingByPropertyId(visit->PropertyId);
        if (!scene || scene->GetPropertyMapId() != player.GetMapId())
            return Reply(player, request, {}, "Интерьер ещё загружается.");
        Response result;
        result.Data = {
            { "unitId", std::to_string(visit->UnitId) }, { "propertyId", std::to_string(visit->PropertyId) },
            { "visitId", std::to_string(visit->Source ? visit->Source : player.GetInstanceId()) },
            { "mapId", std::to_string(player.GetMapId()) }, { "houseGuid", scene->GetHouseGuid().ToString() },
            { "preview", visit->Preview ? "1" : "0" }, { "canEdit", CanEdit(player, visit->PropertyId) ? "1" : "0" },
            { "canMove", visit->Guest && !visit->Preview && RpsCollection::GuestEditor::Allowed(player) ? "1" : "0" }
        };
        if (Unit const* address = Store::Get(visit->UnitId))
            result.Data["name"] = address->Name;
        if (WorldLocation const* outside = ReturnPoint(player))
        {
            result.Data["returnMapId"] = std::to_string(outside->GetMapId());
            result.Data["returnX"] = std::to_string(outside->GetPositionX());
            result.Data["returnY"] = std::to_string(outside->GetPositionY());
            result.Data["returnZ"] = std::to_string(outside->GetPositionZ());
        }
        return Reply(player, request, std::move(result));
    }

    if (op == "mine" || (op == "list" && !request.Session))
        return ListUnits(player, request, nullptr);
    Unit const* unit = Store::Get(request.UnitId);
    if (op == "access" || op == "grant" || op == "revoke" || op == "rules")
    {
        if (!unit)
            return Reply(player, request, {}, "Помещение недоступно.");
        return AccessRequest(player, request, *unit);
    }
    if (op == "where")
    {
        if (!unit || !Visible(player, *unit))
            return Reply(player, request, {}, "Помещение недоступно.");
        Response result;
        auto addLocation = [&](Route const& route)
        {
            float x, y, z;
            if (Locate(player, route.Source, x, y, z))
                result.Rows.push_back({ { "kind", std::to_string(route.Source.Kind) }, { "spawn", std::to_string(route.Source.Spawn) },
                    { "mapId", std::to_string(route.Source.Map) }, { "flags", std::to_string(route.Flags) },
                    { "x", std::to_string(x) }, { "y", std::to_string(y) }, { "z", std::to_string(z) } });
        };
        if (Steward.Source.Spawn && FindRoute(player, *unit, Steward.Source) == &Steward)
            addLocation(Steward);
        for (auto const& route : unit->Routes)
        {
            addLocation(route);
            if (result.Rows.size() == PageSize)
                break;
        }
        return Reply(player, request, std::move(result));
    }

    Interaction* session = Current(player, request.Session);
    if (!session || session->Fallback != request.Id.empty() || !(session->Shown || session->Fallback))
        return Reply(player, request, {}, Expired);
    if (op == "list")
        return ListUnits(player, request, session);
    Route const* route = unit ? FindRoute(player, *unit, session->Source) : nullptr;
    // A repeat confirmation may refer to a house no longer visible after sale.
    // Trade resolves that receipt by actor and quote before checking new state.
    if (!route || !AccessPolicy::Available(*unit, Interiors, false)
        || (op != "confirm" && !Visible(player, *unit, &session->Source)))
        return Reply(player, request, {}, Expired);
    if (op == "interiors" && unit->Status == Listed && (route->Flags & Buy))
        return ListInteriors(player, request, unit);
    if (op == "quote" || op == "confirm")
        return Trade(player, request, unit, &session->Source);
    if (session->AdmissionUsed)
        return Reply(player, request, {}, Expired);
    if ((op != "enter" && op != "preview") || !Available(*unit))
        return Reply(player, request, {}, "Помещение сейчас недоступно.");
    bool preview = op == "preview";
    Visit visit{ unit->Id, unit->Status == Owned ? unit->PropertyId : unit->TemplateId, unit->Generation,
        session->Id, preview, !IsOwner(player, *unit), session->Source.Kind, session->Source.Spawn, session->Source.Entry };
    visit.StaffEntry = visit.Guest && !preview && AccessReason(player, *unit) == "staff";
    if (!CanVisit(player, visit, true))
        return Reply(player, request, {}, "Проверьте доступ и состояние входа.");
    // One admission per physical interaction, even if a committed visit later
    // fails validation. Keep Current() available for the in-flight rechecks.
    session->AdmissionUsed = true;
    player.VisitProperty(visit);
    // Admission may require an asynchronous scene read. Only a later visit
    // request can grant the editor access to an active interior.
    Response result;
    result.Data["message"] = "Запрос входа передан.";
    Reply(player, request, std::move(result));
}

bool CheckVisit(Player const& player, Visit const& visit, bool atSource)
{
    if (!visit.UnitId)
    {
        if (!Active)
            return true;
        if (Store::PendingTemplate(visit.PropertyId))
            return false;
        std::shared_lock lock(IndexLock);
        return !Owners.contains(visit.PropertyId) && !Templates.contains(visit.PropertyId);
    }
    if (!Active || !visit.Source)
        return false;
    Unit const* unit = Store::Get(visit.UnitId);
    if (!unit || !AccessPolicy::Available(*unit, Interiors, IsClosing(visit.PropertyId))
        || visit.Generation != unit->Generation || visit.Guest == IsOwner(player, *unit)
        || (unit->Status == Owned ? unit->PropertyId : unit->TemplateId) != visit.PropertyId)
        return false;

    if (atSource)
    {
        if (player.GetSession()->isLogingOut() || player.GetSession()->PlayerDisconnected())
            return false;
        Interaction* session = Current(player, visit.Source);
        Route const* route = session ? FindRoute(player, *unit, session->Source) : nullptr;
        if (!route || !(route->Flags & (visit.Preview ? Preview : Enter)) || !Available(*unit)
            || session->Source.Kind != visit.Kind || session->Source.Spawn != visit.Spawn || session->Source.Entry != visit.Entry)
            return false;
    }
    // A guest may remain inside after the outside door is removed. Ownership
    // and access continue to be checked independently for the whole visit.
    if (visit.Preview)
        return unit->Status == Listed && visit.Guest;
    // A lost key must not silently turn a guest visit or login into a staff visit.
    return CanEnter(player, *unit, visit.StaffEntry || player.IsGameMaster());
}
}

bool RpsProperty::CanVisit(Player const& player, Visit const& visit, bool atSource)
{
    return Market::CheckVisit(player, visit, atSource);
}
