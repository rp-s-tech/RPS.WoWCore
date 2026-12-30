#include "Chat.h"
#include "Config.h"
#include "HouseInteriorMap.h"
#include "ChatCommand.h"
#include "Housing.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionGuest.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayProperty.h"
#include "RoleplayPropertyEntry.h"
#include "RoleplayPropertyGrant.h"
#include "RoleplayPropertyMarket.h"
#include "RoleplayPropertyStore.h"
#include "RoleplayPropertyWmo.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "WorldSession.h"
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace Trinity::ChatCommands;

    namespace Market = RpsProperty::Market;

    class PropertyLogin final : public PlayerScript
    {
    public:
        PropertyLogin() : PlayerScript("noble_next_property_login") { }
        void OnLogin(Player* player, bool firstLogin) override
        {
            if (!firstLogin)
                RpsProperty::ResumeOnLogin(*player);
        }
        void OnLogout(Player* player) override { RpsProperty::CancelResume(*player); }
    };

    class PropertyMarketCommands final : public CommandScript
    {
    public:
        PropertyMarketCommands() : CommandScript("noble_next_property_market_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            constexpr auto routes = rbac::RBAC_PERM_RPS_PROPERTY_ROUTES;
            constexpr auto finance = rbac::RBAC_PERM_RPS_PROPERTY_FINANCE;
            static ChatCommandTable commands =
            {
                { "rps home grant",  Market::GrantTokens, rbac::RBAC_PERM_RPS_PROPERTY_GRANT, Console::No },
                { "rps home routes", Routes, routes,  Console::No },
                { "rps home bind",   Bind,   routes,  Console::No },
                { "rps home unbind", Unbind, routes,  Console::No },
                { "rps home draft",  Draft,  finance, Console::No },
                { "rps home open",   Open,   finance, Console::No },
                { "rps home close",  Close,  finance, Console::No },
                { "rps home offer",  Offer,  finance, Console::No }
            };
            return commands;
        }

    private:
        static bool Send(ChatHandler* handler, std::string op, uint64 id, Market::Fields args)
        {
            Market::Request request;
            request.Op = std::move(op);
            request.UnitId = id;
            request.Args = std::move(args);
            Market::Admin(*handler->GetPlayer(), request);
            return true;
        }

        static bool Routes(ChatHandler* handler, Optional<uint64> id, Optional<uint32> page)
        {
            return Send(handler, "staff", id.value_or(0), { { "page", std::to_string(page.value_or(1)) } });
        }

        static bool Route(ChatHandler* handler, uint64 id, std::string const& kind, uint64 spawn, uint32 flags, uint32 sort, bool remove)
        {
            if (kind != "go" && kind != "npc")
            {
                handler->SendSysMessage("Укажите go для объекта или npc для НИП, затем числовой GUID постоянного спавна.");
                Trinity::ChatCommands::SendCommandHelpFor(*handler, remove ? "rps home unbind" : "rps home bind");
                return true;
            }
            Market::Unit const* unit = Market::Store::Get(id);
            return Send(handler, remove ? "unbind" : "bind", id, {
                { "kind", kind == "go" ? "1" : "2" }, { "spawn", std::to_string(spawn) },
                { "flags", std::to_string(flags) }, { "sort", std::to_string(sort) },
                { "revision", std::to_string(unit ? unit->Revision : 0) }
            });
        }

        static bool Bind(ChatHandler* handler, uint64 id, std::string kind, uint64 spawn, uint32 flags, Optional<uint32> sort)
        {
            return Route(handler, id, kind, spawn, flags, sort.value_or(0), false);
        }

        static bool Unbind(ChatHandler* handler, uint64 id, std::string kind, uint64 spawn)
        {
            return Route(handler, id, kind, spawn, 0, 0, true);
        }

        static bool Publish(ChatHandler* handler, Market::Unit const& unit, Market::State status)
        {
            using std::to_string;
            return Send(handler, "publish", unit.Id, {
                { "templateId", to_string(unit.TemplateId) }, { "name", unit.Name }, { "status", to_string(status) },
                { "revision", to_string(unit.Revision) }, { "contract", to_string(unit.Contract) }, { "price", to_string(unit.Price) },
                { "rent", to_string(unit.Rent) }, { "refund", to_string(unit.Refund) },
                { "days", to_string(unit.Days) }, { "maxDays", to_string(unit.MaxDays) },
                { "graceDays", to_string(unit.GraceDays) }
            });
        }

        static bool Draft(ChatHandler* handler, uint64 id, Tail name)
        {
            Market::Unit unit;
            unit.TemplateId = id;
            unit.Name.assign(name.data(), name.size());
            return Publish(handler, unit, Market::Closed);
        }

        static bool MissingAddress(ChatHandler* handler)
        {
            handler->SendSysMessage("Адрес не найден. Возьмите ID адреса из ответа на .rps home draft. Номер дома из list может отличаться.");
            if (handler->HasPermission(rbac::RBAC_PERM_RPS_PROPERTY_ROUTES))
                handler->SendSysMessage("Сверьте адрес и шаблон через .rps home routes. Следующая страница — .rps home routes 0 2");
            return true;
        }

        static bool SetStatus(ChatHandler* handler, uint64 id, Market::State status)
        {
            if (auto* unit = Market::Store::Get(id))
            {
                if (status == Market::Public && unit->Contract)
                {
                    Market::Unit hall = *unit;
                    hall.Contract = 0;
                    hall.Price = hall.Rent = hall.Refund = 0;
                    hall.Days = 14;
                    hall.MaxDays = 28;
                    hall.GraceDays = 7;
                    return Publish(handler, hall, status);
                }
                return Publish(handler, *unit, status);
            }
            return MissingAddress(handler);
        }

        static bool Open(ChatHandler* handler, uint64 id)
        {
            return SetStatus(handler, id, Market::Public);
        }

        static bool Close(ChatHandler* handler, uint64 id, Optional<std::string> confirmation)
        {
            auto* unit = Market::Store::Get(id);
            if (!unit)
                return MissingAddress(handler);
            if (unit->Status == Market::Parked || unit->Status == Market::Owned)
            {
                handler->SendSysMessage("У помещения есть владелец. Закрытие недоступно.");
                return true;
            }
            if (confirmation != "confirm")
            {
                handler->PSendSysMessage("Закрытие отменит публикацию и отзовёт ключи. Для подтверждения — .rps home close %llu confirm", id);
                return true;
            }
            return SetStatus(handler, id, Market::Closed);
        }

        static bool ListOffer(ChatHandler* handler, uint64 id, uint8 contract, uint32 price, uint32 rent, uint32 refund,
            Optional<uint32> days, Optional<uint32> maxDays, Optional<uint32> graceDays)
        {
            auto* current = Market::Store::Get(id);
            if (!current)
                return MissingAddress(handler);
            if (current->Status == Market::Public)
            {
                handler->PSendSysMessage("Сначала закройте общий зал. Проверьте последствия через .rps home close %llu", id);
                return true;
            }
            Market::Unit unit = *current;
            unit.Contract = contract;
            unit.Price = price;
            unit.Rent = rent;
            unit.Refund = refund;
            Market::Unit const defaults;
            unit.Days = days.value_or(current->Contract ? defaults.Days : unit.Days);
            unit.MaxDays = maxDays.value_or(current->Contract ? defaults.MaxDays : unit.MaxDays);
            unit.GraceDays = graceDays.value_or(current->Contract ? defaults.GraceDays : unit.GraceDays);
            return Publish(handler, unit, Market::Listed);
        }

        static bool Offer(ChatHandler* handler, uint64 id, uint32 price, uint32 rent, uint32 refund,
            Optional<uint32> days, Optional<uint32> maxDays, Optional<uint32> graceDays)
        {
            return ListOffer(handler, id, 0, price, rent, refund, days, maxDays, graceDays);
        }

    public:
        static bool Flat(ChatHandler* handler, uint64 id, uint32 price)
        {
            return ListOffer(handler, id, 1, price, 0, 0, 0, 0, 0);
        }

        static bool Starter(ChatHandler* handler, uint64 id)
        {
            return ListOffer(handler, id, 2, 0, 0, 0, 0, 0, 0);
        }
    };

    class PropertyInteriorCommands final : public CommandScript
    {
    public:
        PropertyInteriorCommands() : CommandScript("noble_next_property_interior_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            constexpr auto finance = rbac::RBAC_PERM_RPS_PROPERTY_FINANCE;
            static ChatCommandTable commands =
            {
                { "rps home flat",    PropertyMarketCommands::Flat,    finance, Console::No },
                { "rps home starter", PropertyMarketCommands::Starter, finance, Console::No }
            };
            return commands;
        }
    };

    class PropertyCommands final : public CommandScript
    {
    public:
        PropertyCommands() : CommandScript("noble_next_property_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            constexpr auto permission = rbac::RBAC_PERM_COMMAND_RPS_HOME;
            auto const exitPermission = sConfigMgr->GetBoolDefault("Roleplay.Properties.Market.Enable", false, true)
                ? rbac::RBAC_PERM_RPS_PROPERTY_LEAVE : permission;
            static ChatCommandTable commands =
            {
                { "rps home",        Help,   permission, Console::No },
                { "rps home create", Create, permission, Console::No },
                { "rps home list",   List,   permission, Console::No },
                { "rps home enter",  Enter,  permission, Console::No },
                { "rps home leave",  Leave,  exitPermission, Console::No },
                { "rps home info",   Info,   permission, Console::No },
                { "rps home stock", Stock, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home place", Place, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home items", Items, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home return", ReturnItem, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home allowmove", AllowMove, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home denymove", DenyMove, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home moves", Moves, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home move", Move, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home edit", GuestEdit, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "rps home unwmo",  Unwmo,  permission, Console::No },
                { "rps home setentry", SetEntry, rbac::RBAC_PERM_RPS_PROPERTY_SET_ENTRY, Console::No },
                { "rps home help",   Help,   permission, Console::No }
            };
            return commands;
        }

        static bool Help(ChatHandler* handler, Tail topic)
        {
            // Use the registered, RBAC-filtered names. An unknown topic must not
            // fall back to prefix matching or list commands disabled at runtime.
            auto const commands = Trinity::ChatCommands::GetAutoCompletionsFor(*handler, "rps home");
            auto lookup = [&commands](std::string_view name) -> std::string_view
            {
                constexpr std::string_view prefix = "rps home ";
                for (std::string const& path : commands)
                {
                    if (!path.starts_with(prefix))
                        continue;
                    std::string_view const verb = std::string_view(path).substr(prefix.size());
                    if (!StringEqualI(name, verb))
                        continue;
                    if (verb == "help" || verb == "create" || verb == "list" || verb == "enter" || verb == "info" || verb == "leave")
                        return path;
                    if (verb == "setentry" || verb == "unwmo")
                        return RpsProperty::WmoEnabled() ? std::string_view(path) : std::string_view{};
                    if (verb == "stock" || verb == "place" || verb == "items" || verb == "return")
                        return RpsCollection::HomesEnabled() ? std::string_view(path) : std::string_view{};
                    if (verb == "allowmove" || verb == "denymove" || verb == "moves" || verb == "move")
                        return RpsCollection::GuestMoveEnabled() ? std::string_view(path) : std::string_view{};
                    if (verb == "edit")
                        return RpsCollection::GuestEditorEnabled() ? std::string_view(path) : std::string_view{};
                    if (!Market::Enabled())
                        return {};
                    if (verb == "grant" && !Market::GrantsEnabled())
                        return {};
                    if ((verb == "flat" || verb == "starter") && !Market::InteriorsEnabled())
                        return {};
                    return path;
                }
                return {};
            };

            if (!topic.empty())
            {
                if (std::string_view path = lookup(topic); !path.empty())
                    Trinity::ChatCommands::SendCommandHelpFor(*handler, path);
                else
                    handler->SendSysMessage("Неизвестная или недоступная тема. Укажите одно название, например .rps home help create. Все доступные команды — .rps home help");
                return true;
            }

            handler->SendSysMessage("Дома и адреса. Подробности — .rps home help <команда>. Например, .rps home help create");
            handler->SendSysMessage(".rps home list — свои дома и ID. Создать шаблон — .rps home create <профиль> [2783 или 5001]");
            handler->SendSysMessage(".rps home enter <ID дома> — войти до регистрации адреса. Внутри дома — .rps home info");
            if (!lookup("leave").empty())
                handler->SendSysMessage(".rps home leave — выйти из дома и вернуться к точке входа.");
            if (!lookup("stock").empty())
            {
                handler->SendSysMessage("В своём доме при выключенном режиме ГМ смотрите .rps home stock [страница]. Поставить вещь у ног - .rps home place <itemId>.");
                handler->SendSysMessage(".rps home items [страница] - вещи в доме. Вернуть на склад Battle.net - .rps home return <itemId>.");
                if (RpsCollection::HousingCatalogEnabled())
                    handler->SendSysMessage("В своём доме можно выбрать личный декор и в штатном каталоге редактора жилья.");
            }
            if (!lookup("allowmove").empty())
            {
                handler->SendSysMessage("Разрешить гостю двигать вещь - .rps home allowmove <itemId> <GUID персонажа> [минуты]. От 1 до 10080, по умолчанию 60.");
                handler->SendSysMessage("Для выдачи разрешения войдите вместе в дом с адресом. Гость узнает свой GUID через .rps home moves.");
                handler->SendSysMessage("Отозвать разрешение - .rps home denymove <itemId> <GUID персонажа>. Доступ в дом выдаётся отдельно.");
                handler->SendSysMessage(".rps home moves [страница] показывает владельцу выданные разрешения, гостю - доступные ему вещи.");
                handler->SendSysMessage("Гость может перенести разрешённую вещь к своим ногам через .rps home move <itemId>.");
            }
            if (!lookup("edit").empty())
                handler->SendSysMessage("В гостях запросите доступ через .rps home edit. Чтобы открыть редактор в аддоне, введите /nnhome edit.");
            if (!lookup("unwmo").empty())
                handler->SendSysMessage("На карте 5001 установите оболочку через .gobject add <entry>. Снять её до регистрации — .rps home unwmo [ID дома].");
            if (!lookup("setentry").empty())
                handler->SendSysMessage("В своём доме на 5001 встаньте лицом в нужную сторону. .rps home setentry сохранит вход, .rps home setentry reset вернёт исходный.");

            bool const finance = !lookup("draft").empty();
            if (finance)
                handler->SendSysMessage("Выйдите из дома. .rps home draft <ID дома из list> <название> создаст закрытый адрес. Запишите ID адреса из ответа.");
            if (!lookup("routes").empty())
            {
                handler->SendSysMessage(".rps home routes [ID адреса или 0] [страница] — адреса и входы. Сверьте ID адреса и ID шаблона, они могут различаться.");
                handler->SendSysMessage("Назначить вход — .rps home bind, снять — .rps home unbind. Действия и GUID спавна — .rps home help bind");
            }
            if (finance)
            {
                handler->SendSysMessage("После привязки входа — .rps home open <ID адреса> для общего зала. Продажа с содержанием — .rps home help offer");
                if (!lookup("flat").empty())
                    handler->SendSysMessage("Бессрочная квартира — .rps home flat <ID адреса> <цена>. Бесплатная стартовая — .rps home starter <ID адреса>.");
                if (!Market::TradeEnabled())
                    handler->SendSysMessage("Условия можно настроить, но покупки сейчас отключены.");
                handler->SendSysMessage(".rps home close <ID адреса> — проверить последствия. Добавьте confirm для закрытия и отзыва ключей. Адрес с владельцем закрыть нельзя.");
            }
            if (!lookup("grant").empty())
                handler->SendSysMessage(".rps home grant <GUID персонажа> <количество> <ID события> — выдать жетоны игроку в сети один раз за событие на Battle.net.");
            return true;
        }

        static Player* HomeOwner(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!RpsCollection::HomesEnabled())
                handler->SendSysMessage("Серверная коллекция для домов отключена.");
            else if (!player || RpsCollection::ResolveWorldMode(*player) != RpsCollection::WorldMode::Personal)
                handler->SendSysMessage("Нужен личный режим коллекции. Если включён режим ГМ, введите .gm off.");
            else if (auto const* home = RpsProperty::Lookup(player->GetActivePropertyId());
                !home || home->Owner != player->GetGUID().GetCounter()
                || home->Account != player->GetSession()->GetBattlenetAccountId() || !player->HasValidPropertyVisit()
                || player->IsPropertyGuest() || player->IsPropertyPreview() || player->IsBeingTeleported())
                handler->SendSysMessage("Для работы с обстановкой войдите в свой дом персонажем-владельцем.");
            else
                return player;
            return nullptr;
        }

        static bool ListItems(ChatHandler* handler, bool placed, Optional<uint32> page)
        {
            Player* player = HomeOwner(handler);
            if (!player)
                return true;
            std::vector<std::string> lines;
            std::string error;
            if (!RpsCollection::Home::List(*player, placed, page.value_or(1), lines, error))
                handler->SendSysMessage(error.empty() ? "Не удалось получить список вещей." : error);
            else
                for (auto const& line : lines)
                    handler->SendSysMessage(line);
            return true;
        }

        static bool Stock(ChatHandler* handler, Optional<uint32> page) { return ListItems(handler, false, page); }
        static bool Items(ChatHandler* handler, Optional<uint32> page) { return ListItems(handler, true, page); }

        static bool ChangeItem(ChatHandler* handler, uint64 item, bool place)
        {
            Player* player = HomeOwner(handler);
            if (!player)
                return true;
            if (!item)
            {
                handler->SendSysMessage(place ? "Возьмите itemId из .rps home stock." : "Возьмите itemId из .rps home items.");
                return true;
            }

            auto done = [guid = player->GetGUID(), login = player->GetInGameTime(), home = player->GetActivePropertyId(),
                account = player->GetSession()->GetBattlenetAccountId(), item, place](bool committed)
            {
                Player* current = ObjectAccessor::FindConnectedPlayer(guid);
                if (!current || !current->GetSession() || current->GetInGameTime() != login
                    || current->GetSession()->GetBattlenetAccountId() != account || !current->IsInWorld()
                    || current->IsBeingTeleported() || current->GetActivePropertyId() != home
                    || !current->HasValidPropertyVisit() || current->IsPropertyGuest() || current->IsPropertyPreview()
                    || RpsCollection::ResolveWorldMode(*current) != RpsCollection::WorldMode::Personal)
                    return;
                ChatHandler chat(current->GetSession());
                if (!committed)
                    chat.SendSysMessage("Изменение не подтверждено. Проверьте .rps home items и .rps home stock.");
                else
                    chat.PSendSysMessage(place ? "Вещь %llu установлена в доме." : "Вещь %llu возвращена на склад Battle.net.", item);
            };
            std::string error;
            bool const queued = place ? RpsCollection::Home::Place(*player, item, std::move(done), error)
                                      : RpsCollection::Home::ReturnItem(*player, item, std::move(done), error);
            if (!queued)
                handler->SendSysMessage(error.empty() ? "Не удалось начать изменение обстановки." : error);
            return true;
        }

        static bool Place(ChatHandler* handler, uint64 item) { return ChangeItem(handler, item, true); }
        static bool ReturnItem(ChatHandler* handler, uint64 item) { return ChangeItem(handler, item, false); }

        static bool ChangeMoveGrant(ChatHandler* handler, uint64 item, uint64 recipient, Optional<uint32> minutes)
        {
            if (!RpsCollection::GuestMoveEnabled())
            {
                handler->SendSysMessage("Перемещение вещей гостями отключено.");
                return true;
            }
            Player* player = HomeOwner(handler);
            if (!player)
                return true;
            if (!item || !recipient || recipient > ObjectGuid::GetMaxCounter(HighGuid::Player))
                handler->SendSysMessage("Укажите itemId из .rps home items и числовой GUID персонажа.");
            else if (minutes && (!*minutes || *minutes > 10080))
                handler->SendSysMessage("Срок разрешения должен быть от 1 до 10080 минут.");
            else
            {
                std::string error;
                bool const queued = minutes ? RpsCollection::Guest::Allow(*player, item, recipient, *minutes, error)
                                            : RpsCollection::Guest::Deny(*player, item, recipient, error);
                if (!queued)
                    handler->SendSysMessage(error.empty() ? "Не удалось изменить разрешение на перемещение." : error);
            }
            return true;
        }

        static bool AllowMove(ChatHandler* handler, uint64 item, uint64 recipient, Optional<uint32> minutes)
        {
            return ChangeMoveGrant(handler, item, recipient, minutes.value_or(60));
        }

        static bool DenyMove(ChatHandler* handler, uint64 item, uint64 recipient)
        {
            return ChangeMoveGrant(handler, item, recipient, {});
        }

        static Player* GuestMover(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!RpsCollection::GuestMoveEnabled())
                handler->SendSysMessage("Перемещение вещей гостями отключено.");
            else if (!player || RpsCollection::ResolveWorldMode(*player) != RpsCollection::WorldMode::Personal)
                handler->SendSysMessage("Нужен личный режим коллекции. Если включён режим ГМ, введите .gm off.");
            else
                return player;
            return nullptr;
        }

        static bool Moves(ChatHandler* handler, Optional<uint32> page)
        {
            Player* player = GuestMover(handler);
            if (!player)
                return true;
            std::string error;
            if (!page.value_or(1))
                handler->SendSysMessage("Нумерация страниц начинается с 1.");
            else if (!RpsCollection::Guest::List(*player, page.value_or(1), error))
                handler->SendSysMessage(error.empty() ? "Не удалось получить список доступных вещей." : error);
            return true;
        }

        static bool Move(ChatHandler* handler, uint64 item)
        {
            Player* player = GuestMover(handler);
            if (!player)
                return true;
            std::string error;
            if (!item)
                handler->SendSysMessage("Возьмите itemId из .rps home moves.");
            else if (!RpsCollection::Guest::Move(*player, item, error))
                handler->SendSysMessage(error.empty() ? "Не удалось начать перемещение вещи." : error);
            return true;
        }

        static bool GuestEdit(ChatHandler* handler, Optional<uint32> requestId)
        {
            // Request checks the feature and visit so even a denial reaches the addon's pending request.
            if (Player* player = handler->GetPlayer())
                RpsCollection::GuestEditor::Request(*player, requestId.value_or(0));
            return true;
        }

        static bool Create(ChatHandler* handler, uint32 profile, Optional<uint32> map)
        {
            handler->GetPlayer()->CreateProperty(profile, map.value_or(HOUSE_INTERIOR_MAP_ID));
            return true;
        }

        static bool List(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!RpsProperty::Enabled())
            {
                handler->SendSysMessage("Система домов RPS недоступна. Проверьте журнал запуска сервера.");
                return true;
            }
            auto records = RpsProperty::List(*player);
            if (records.empty())
            {
                if (uint32 profile = RpsProperty::FindProfile(*player))
                    handler->PSendSysMessage("У персонажа пока нет активных домов. Создать первый шаблон — .rps home create %u 2783", profile);
                else
                    handler->SendSysMessage("У персонажа нет активных домов. Свободный профиль для создания дома не найден.");
                return true;
            }
            for (auto const& record : records)
                handler->PSendSysMessage("Дом %llu, профиль %u, карта %u%s", record.Id, record.Profile, record.MapId,
                    player->GetActivePropertyId() == record.Id ? " (текущий)" : "");
            return true;
        }

        static bool Info(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (Housing* house = player->GetHousingByPropertyId(player->GetActivePropertyId()))
            {
                handler->PSendSysMessage("Дом %llu, профиль %u, карта %u, экземпляр %u. Комнат %u, предметов %u.",
                    house->GetPropertyId(), house->GetPropertyProfileId(), house->GetPropertyMapId(), player->GetInstanceId(),
                    uint32(house->GetRoomsMap().size()), uint32(house->GetPlacedDecorMap().size()));
                handler->PSendSysMessage("HouseGUID %s", house->GetHouseGuid().ToString().c_str());
                if (auto* interior = dynamic_cast<HouseInteriorMap*>(player->FindMap()); interior && house->IsCustomPropertyInterior())
                    handler->SendSysMessage(interior->GetPropertyWmoGuid().IsEmpty()
                        ? "WMO отсутствует. Установите её через .gobject add <entry>." : "Оболочка WMO загружена.");
            }
            else
                handler->SendSysMessage("Вы вне дополнительного дома. Список доступен через .rps home list");
            return true;
        }

        static bool Enter(ChatHandler* handler, uint64 id)
        {
            handler->GetPlayer()->EnterProperty(id);
            return true;
        }

        static bool Leave(ChatHandler* handler)
        {
            if (!handler->GetPlayer()->LeaveProperty())
                handler->SendSysMessage("Нет активного визита или перенос сейчас недоступен.");
            return true;
        }

        static bool SetEntry(ChatHandler* handler, Optional<std::string> action)
        {
            if (action && *action != "reset")
                handler->SendSysMessage("Используйте .rps home setentry или .rps home setentry reset.");
            else
                RpsProperty::Arrival::Set(*handler->GetPlayer(), action.has_value());
            return true;
        }

        static bool Unwmo(ChatHandler* handler, Optional<uint64> id)
        {
            RpsProperty::Wmo::Remove(*handler->GetPlayer(), id.value_or(0));
            return true;
        }
    };
}

void AddSC_NobleNextProperties()
{
    if (!sConfigMgr->GetBoolDefault("Roleplay.Properties.Enable", false, true))
        return;
    new PropertyCommands();
    new PropertyLogin();
    if (!sConfigMgr->GetBoolDefault("Roleplay.Properties.Market.Enable", false, true))
        return;
    new PropertyMarketCommands();
    if (sConfigMgr->GetBoolDefault("Roleplay.Properties.Interiors.Enable", false, true))
        new PropertyInteriorCommands();
}
