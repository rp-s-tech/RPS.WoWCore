#include "RoleplayPropertyMarket.h"

#include "Chat.h"
#include "GameObjectNoteText.h"
#include "MapManager.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyWmo.h"
#include "StringConvert.h"
#include "WorldSession.h"
#include <algorithm>
#include <limits>

namespace RpsProperty::Market
{
    namespace
    {
        constexpr uint32 PageSize = 20;
        constexpr uint32 ValidActions = Enter | Preview | Buy | Renew | Sell;
        constexpr char UnknownAddress[] = "Адрес не найден. Возьмите ID адреса из ответа на .rps home draft или из .rps home routes. Номер дома из list может отличаться.";

        template<typename T>
        bool Number(Request const& request, std::string const& key, T& out, bool optional = false)
        {
            auto field = request.Args.find(key);
            if (field == request.Args.end())
                return optional;

            auto value = Trinity::StringTo<T>(field->second);
            if (!value)
                return false;
            out = *value;
            return true;
        }

        // A command has no transport request id, so it remains usable without the addon.
        void Respond(Player& player, Request const& request, std::string const& error, Response response = {})
        {
            if (!request.Id.empty())
                return Reply(player, request, std::move(response), error);

            ChatHandler chat(player.GetSession());
            if (!error.empty())
                return chat.SendSysMessage(error);
            if (request.Op != "staff")
            {
                char const* id = response.Data.at("unitId").c_str();
                rbac::RBACData const* permissions = player.GetSession()->GetRBACData();
                if (!request.UnitId && permissions && permissions->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_ROUTES))
                    return chat.PSendSysMessage("Создан закрытый адрес %s. Для привязки входа используйте .rps home bind %s <go или npc> <GUID спавна> <действия>.", id, id);
                return chat.PSendSysMessage("Адрес %s, версия %s. %s", id, response.Data.at("revision").c_str(), response.Data.at("message").c_str());
            }
            if (response.Rows.empty())
            {
                if (request.UnitId && !Store::Get(request.UnitId))
                    return chat.SendSysMessage(UnknownAddress);
                if (response.Data.at("page") != "1")
                    return chat.PSendSysMessage("На этой странице нет записей. Первая страница — .rps home routes %llu 1", request.UnitId);
                return chat.SendSysMessage("Адресов пока нет. Регистрация — .rps home draft <ID дома> <название> (RBAC 3105). Для routes возьмите ID адреса из ответа.");
            }
            for (Fields const& row : response.Rows)
            {
                auto value = [&](char const* key) { return row.at(key).c_str(); };
                if (row.at("kind") == "0")
                {
                    chat.PSendSysMessage("Адрес %s «%s», шаблон %s, версия %s, режим %s, договор %s. Входов нет. См. .help rps home bind",
                        value("unitId"), value("name"), value("templateId"), value("revision"), value("status"), value("contract"));
                    continue;
                }
                chat.PSendSysMessage("Адрес %s «%s», шаблон %s, версия %s, режим %s, договор %s. %s, GUID спавна %s, действия %s, порядок %s.",
                    value("unitId"), value("name"), value("templateId"), value("revision"), value("status"), value("contract"),
                    row.at("kind") == "1" ? "Объект (go)" : "НИП (npc)",
                    value("spawn"), value("flags"), value("sort"));
            }
            if (response.Data.at("hasMore") == "1")
                chat.PSendSysMessage("Следующая страница — .rps home routes %llu %u", request.UnitId,
                    Trinity::StringTo<uint32>(response.Data.at("page")).value_or(1) + 1);
        }

        Fields StaffRow(Unit const& unit, Route const& route)
        {
            using std::to_string;
            return {
                { "unitId", to_string(unit.Id) }, { "templateId", to_string(unit.TemplateId) },
                { "mapId", to_string(unit.MapId) }, { "revision", to_string(unit.Revision) },
                { "name", unit.Name }, { "status", to_string(unit.Status) }, { "access", to_string(unit.Access) },
                { "contract", to_string(unit.Contract) },
                { "price", to_string(unit.Price) }, { "rent", to_string(unit.Rent) }, { "refund", to_string(unit.Refund) },
                { "days", to_string(unit.Days) }, { "maxDays", to_string(unit.MaxDays) },
                { "graceDays", to_string(unit.GraceDays) }, { "kind", to_string(route.Source.Kind) },
                { "spawn", to_string(route.Source.Spawn) }, { "entry", to_string(route.Source.Entry) },
                { "map", to_string(route.Source.Map) }, { "flags", to_string(route.Flags) }, { "sort", to_string(route.Sort) }
            };
        }

        void StaffList(Player& player, Request const& request, bool canFinance)
        {
            uint32 page = 1, kind = 0;
            uint64 spawn = 0;
            if (!Number(request, "page", page, true) || !page || !Number(request, "kind", kind, true)
                || !Number(request, "spawn", spawn, true) || kind > 2 || bool(kind) != bool(spawn))
                return Respond(player, request, "Страницы начинаются с 1. Все адреса — .rps home routes 0 1. Для поиска по входу нужны тип и GUID спавна.");

            Response result;
            result.Data["unitId"] = std::to_string(request.UnitId);
            result.Data["page"] = std::to_string(page);
            result.Data["hasMore"] = "0";
            result.Data["canFinance"] = canFinance ? "1" : "0";
            result.Data["interiors"] = InteriorsEnabled() ? "1" : "0";
            uint64 skip = uint64(page - 1) * PageSize;
            auto append = [&](Unit const& unit, Route const& route)
            {
                if (kind && (route.Source.Kind != kind || route.Source.Spawn != spawn))
                    return true;
                if (skip)
                {
                    --skip;
                    return true;
                }
                if (result.Rows.size() == PageSize)
                {
                    result.Data["hasMore"] = "1";
                    return false;
                }
                result.Rows.emplace_back(StaffRow(unit, route));
                return true;
            };
            auto const& units = Store::All();
            for (auto itr = request.UnitId ? units.find(request.UnitId) : units.begin(); itr != units.end(); ++itr)
            {
                Unit const& unit = itr->second;
                if (unit.Routes.empty() && !append(unit, Route{}))
                    break;
                for (Route const& route : unit.Routes)
                    if (!append(unit, route))
                        return Respond(player, request, {}, std::move(result));
                if (request.UnitId)
                    break;
            }
            Respond(player, request, {}, std::move(result));
        }

        uint32 MissingActions(Unit const& unit)
        {
            if (unit.Status == Closed)
                return 0;

            uint32 required = Enter;
            if (unit.Status == Listed)
                required |= Buy;
            if (!unit.Contract && (unit.Status == Listed || unit.Status == Owned))
                required |= Renew | Sell;
            uint32 flags = 0;
            for (Route const& route : unit.Routes)
                if (CanBind(route.Source))
                    flags |= route.Flags;
            return required & ~flags;
        }

        std::string CheckAccessPaths(Unit const& unit, uint32 alreadyMissing = 0)
        {
            // A deleted spawn can remove several capabilities at once. Allow
            // replacing them one by one without losing any existing capability.
            uint32 missing = MissingActions(unit) & ~alreadyMissing;
            if (missing & Enter)
                return unit.Status == Parked || unit.Status == Owned
                    ? "У адреса есть владелец. Сначала назначьте другой вход с действием 1 через .rps home bind."
                    : "Нужен хотя бы один вход. Добавьте действие 1 через .rps home bind или закройте адрес перед отвязкой.";
            if (missing & Buy)
                return "Для продажи добавьте действие «Покупка» (4) хотя бы одному входу или распорядителю через .rps home bind.";
            if (missing & Renew)
                return "Для дома с содержанием нужен хотя бы один вход или распорядитель с действием «Продление» (8).";
            if (missing & Sell)
                return "Для дома с содержанием нужен хотя бы один вход или распорядитель с действием «Выкуп» (16).";
            return {};
        }

        std::string ChangeRoute(Player& player, Request const& request, Unit& unit, std::string& action)
        {
            uint32 kind = 0;
            uint64 spawn = 0;
            if (!Number(request, "kind", kind) || (kind != 1 && kind != 2)
                || !Number(request, "spawn", spawn) || !spawn)
                return "Укажите go для объекта или npc для НИП и GUID постоянного спавна. GUID можно проверить через .gobject target или .npc info.";

            // A parked apartment has one required capability. The first repair
            // must restore that entrance before any other route changes.
            uint32 const alreadyMissing = unit.Status == Parked ? 0 : MissingActions(unit);
            auto route = std::ranges::find_if(unit.Routes, [kind, spawn](Route const& row)
            {
                return row.Source.Kind == kind && row.Source.Spawn == spawn;
            });
            action = request.Op + ":" + std::to_string(kind) + ":" + std::to_string(spawn);
            if (request.Op == "unbind")
            {
                // A missing physical source must still be removable from the catalogue.
                if (route == unit.Routes.end())
                    return "Такой привязки нет. Сверьте тип и GUID спавна в .rps home routes " + std::to_string(unit.Id);
                unit.Routes.erase(route);
            }
            else
            {
                Route desired;
                if (!Number(request, "flags", desired.Flags) || !desired.Flags || (desired.Flags & ~ValidActions)
                    || !Number(request, "sort", desired.Sort) || desired.Sort > 65535)
                    return "Сложите нужные действия. Вход 1, осмотр 2, покупка 4, продление 8, выкуп 16. Сумма от 1 до 31, порядок от 0 до 65535.";
                if (!ResolveForBinding(player, uint8(kind), spawn, desired.Source))
                    return "Подойдите на 20 м к видимому объекту или НИП в открытом мире. Проверьте GUID постоянного спавна. Объект с заметкой или телепортом не подходит.";
                if (route != unit.Routes.end())
                {
                    if (route->Source != desired.Source && (unit.Status != Parked || CanBind(route->Source)))
                        return "Спавн изменился. Удалите прежнюю привязку перед добавлением.";
                    *route = desired;
                }
                else
                {
                    if (unit.Routes.size() >= 256)
                        return "У помещения уже 256 привязок.";
                    unit.Routes.push_back(desired);
                }
                action += ":" + std::to_string(desired.Flags) + ":" + std::to_string(desired.Sort);
            }
            return CheckAccessPaths(unit, alreadyMissing);
        }

        constexpr bool ValidTerm(uint32 days, uint32 maxDays, uint32 graceDays)
        {
            return days && days <= 365 && maxDays > days && maxDays <= 3650 && graceDays < days;
        }

        constexpr bool ValidPrice(uint32 price, uint32 rent, uint32 refund)
        {
            return price && rent && refund <= price && price - refund >= rent;
        }

        static_assert(!ValidTerm(14, 14, 0));
        static_assert(ValidTerm(14, 28, 0));
        static_assert(!ValidTerm(14, 28, 14));
        static_assert(ValidPrice(5, 1, 4));
        static_assert(!ValidPrice(5, 2, 4));
        static_assert(!ValidPrice(5, 1, 6));

        std::string ReadTerms(Request const& request, Unit& unit, uint32 status)
        {
            uint32 contract = 0;
            if (!Number(request, "contract", contract, !unit.Contract) || contract > 2
                || (contract && (!InteriorsEnabled() || status == Public)))
                return "Проверьте тип договора. Квартиры требуют включённых интерьеров и не могут быть общим залом.";
            if (!Number(request, "price", unit.Price) || unit.Price > 1'000'000'000
                || !Number(request, "rent", unit.Rent) || unit.Rent > 1'000'000'000
                || !Number(request, "refund", unit.Refund) || unit.Refund > unit.Price)
                return "Укажите целые суммы до 1 000 000 000 жетонов. Выкуп не может превышать цену покупки.";
            if (!Number(request, "days", unit.Days) || !Number(request, "maxDays", unit.MaxDays)
                || !Number(request, "graceDays", unit.GraceDays))
                return "Укажите срок, предел предоплаты и льготный период в днях.";

            if (contract)
            {
                if (unit.Rent || unit.Refund || unit.Days || unit.MaxDays || unit.GraceDays)
                    return "Для бессрочной квартиры содержание, выкуп и все сроки должны быть нулевыми.";
                if ((contract == 1) != bool(unit.Price))
                    return "Цена бессрочной квартиры — от 1 до 1 000 000 000 жетонов. Стартовая квартира бесплатна.";
            }
            else
            {
                if (status == Listed && !ValidPrice(unit.Price, unit.Rent, unit.Refund))
                    return "Цена и продление — от 1 до 1 000 000 000 жетонов. Выкуп — от 0 до цены за вычетом одного продления.";
                if (!ValidTerm(unit.Days, unit.MaxDays, unit.GraceDays))
                    return "Срок от 1 до 365 дней. Предел предоплаты больше срока и не выше 3650 дней. Льгота от 0 дней и короче срока.";
            }
            unit.Contract = uint8(contract);
            return {};
        }

        std::string Publish(Player& player, Request const& request, Unit& unit, std::string& action)
        {
            uint64 templateId = 0;
            uint32 status = 0;
            if (!Number(request, "templateId", templateId) || !templateId
                || !Number(request, "status", status) || status > Listed)
                return "Нужны номер шаблона и режим 0 (закрыто), 1 (общий зал) или 2 (продажа).";
            if (unit.Status == Parked)
                return "У квартиры на хранении сохраняется владелец. Разрешено только управление входами.";
            if (unit.Status == Owned || unit.PropertyId || unit.Owner)
                return "У помещения есть владелец. Менять условия действующего договора нельзя.";
            if (unit.Id && unit.TemplateId != templateId)
                return "У помещения другой шаблон. Обновите список.";
            if (!unit.Id && status != Closed)
                return "Сначала создайте закрытый черновик, затем добавьте вход и опубликуйте.";

            Record const* record = Lookup(templateId);
            if (!record || (!unit.Id && record->Owner != player.GetGUID().GetCounter()))
                return "Для .rps home draft укажите ID своего дома из .rps home list. После регистрации используйте ID адреса из ответа.";
            auto name = request.Args.find("name");
            if (name == request.Args.end() || name->second.size() > 128 || name->second.find('|') != std::string::npos
                || GameObjectNoteText::NormalizeTitle(name->second, unit.Name) != GameObjectNoteText::Verdict::Ok || unit.Name.empty())
                return "Нужно название до 64 символов и 128 байт без управляющих кодов WoW.";

            bool shared = false;
            for (auto const& [id, other] : Store::All())
            {
                if (other.PropertyId == templateId)
                    return "Личный дом нельзя назначить шаблоном.";
                if (other.TemplateId != templateId)
                    continue;
                shared = true;
                if (id != unit.Id && other.Name == unit.Name)
                    return "Такой адрес уже существует. Проверьте .rps home routes " + std::to_string(id) + " или выберите другое название.";
            }
            if (!unit.Id && shared && !InteriorsEnabled())
                return "Для нескольких адресов на одном шаблоне включите поддержку интерьеров.";
            // A published template is immutable. Occupants of other addresses
            // must not prevent registration of another address on the same template.
            if (!shared && (IsInUse(templateId) || Store::PendingTemplate(templateId)))
                return "Дождитесь, пока все покинут помещение и завершат работу с ним.";
            if ((!unit.Id || status != Closed) && record->MapId == MapManager::PropertyWmoMapId
                && (!WmoEnabled() || !Wmo::HasShell(templateId)))
                return "В доме на карте 5001 установите оболочку WMO через .gobject add <entry>. После сохранения выйдите через .rps home leave.";

            uint8 const previousContract = unit.Contract;
            if (std::string error = ReadTerms(request, unit, status); !error.empty())
                return error;
            if (unit.Id && (unit.Status != status || previousContract != unit.Contract))
            {
                if (unit.Generation == std::numeric_limits<uint32>::max())
                    return "Исчерпан номер поколения помещения.";
                ++unit.Generation;
                unit.Keys.clear();
                unit.Access = 0;
            }
            if (!unit.Id)
            {
                unit.Id = InteriorsEnabled() ? Store::AllocateId() : templateId;
                if (!unit.Id)
                    return "Не удалось выделить номер адреса.";
            }
            unit.TemplateId = templateId;
            unit.MapId = record->MapId;
            unit.Status = uint8(status);
            if (!request.UnitId && !request.Id.empty())
                action = "draft:" + request.Id;
            else
                action = "publish:" + std::to_string(status) + ":" + std::to_string(unit.Contract) + ":" + std::to_string(unit.Price)
                    + ":" + std::to_string(unit.Rent) + ":" + std::to_string(unit.Refund) + ":" + std::to_string(unit.Days)
                    + ":" + std::to_string(unit.MaxDays) + ":" + std::to_string(unit.GraceDays);
            return CheckAccessPaths(unit);
        }
    }

    void Admin(Player& player, Request const& request)
    {
        if (!player.GetSession())
            return;
        if (!Enabled())
            return Respond(player, request, "Управление помещениями отключено.");
        bool const publish = request.Op == "publish";
        rbac::RBACData const* permissions = player.GetSession()->GetRBACData();
        if (!permissions || !permissions->HasPermission(publish ? rbac::RBAC_PERM_RPS_PROPERTY_FINANCE : rbac::RBAC_PERM_RPS_PROPERTY_ROUTES))
            return Respond(player, request, publish ? "Для публикации и изменения условий адреса нужно право RBAC 3105."
                : "Для просмотра адресов и настройки входов нужно право RBAC 3104.");
        if (request.Op == "staff")
            return StaffList(player, request, permissions->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_FINANCE));
        if (!publish && request.Op != "bind" && request.Op != "unbind")
            return Respond(player, request, "Неизвестное действие с помещением.");

        Unit const* current = Store::Get(request.UnitId);
        if (!current && (!publish || request.UnitId))
            return Respond(player, request, UnknownAddress);
        if (current && !InteriorsEnabled() && (current->Contract || current->Id != current->TemplateId))
            return Respond(player, request, "Управление дополнительными адресами отключено.");
        uint32 revision = 0;
        if (!Number(request, "revision", revision) || revision != (current ? current->Revision : 0))
            return Respond(player, request, "Адрес изменился. Обновите список и проверьте условия перед повтором.");
        Unit desired = current ? *current : Unit{};
        std::string action;
        std::string const error = publish ? Publish(player, request, desired, action) : ChangeRoute(player, request, desired, action);
        if (!error.empty())
            return Respond(player, request, error);
        uint64 const id = desired.Id;
        if (Store::Busy(id))
            return Respond(player, request, "Предыдущие изменения ещё сохраняются.");

        ObjectGuid const actor = player.GetGUID();
        uint8 const status = desired.Status;
        Store::Save(std::move(desired), actor.GetCounter(), std::move(action), [actor, request, id, revision, status](bool success)
        {
            Player* issuer = ObjectAccessor::FindPlayer(actor);
            if (!issuer || !issuer->GetSession())
                return;
            if (!success)
                return Respond(*issuer, request, !request.UnitId
                    ? "Создание адреса не подтверждено. Перед повтором проверьте название в .rps home routes."
                    : "Сохранение не подтверждено. Перед повтором проверьте .rps home routes " + std::to_string(id));

            Response result;
            result.Data["unitId"] = std::to_string(id);
            result.Data["interiors"] = InteriorsEnabled() ? "1" : "0";
            result.Data["revision"] = std::to_string(revision + 1);
            if (!request.UnitId)
                result.Data["message"] = "Создан закрытый адрес. Назначьте вход перед публикацией.";
            else if (request.Op == "bind")
                result.Data["message"] = "Привязка входа сохранена.";
            else if (request.Op == "unbind")
                result.Data["message"] = "Привязка удалена. Остальные адреса этого входа сохранены.";
            else
                result.Data["message"] = status == Public ? "Общий зал открыт. Проверьте правила входа в разделе «Доступ»."
                    : status == Listed ? "Предложение о продаже опубликовано."
                    : "Адрес закрыт. Публикация снята, ключи отозваны.";
            Respond(*issuer, request, {}, std::move(result));
        });
    }
}
