/*
 * NobleNext — world settings mode command.
 */

#include "AccountMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Config.h"
#include "DB2Stores.h"
#include "GameObject.h"
#include "GameObjectSettingsAdapter.h"
#include "GameObjectSettingsMgr.h"
#include "GameTime.h"
#include "HousingDefines.h"
#include "HousingMgr.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionGoEdit.h"
#include "RoleplayCollectionGoView.h"
#include "RoleplayCollectionGoLock.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayCollectionPairs.h"
#include "RoleplayCollectionSpawn.h"
#include "RoleplayCollectionSpawnRegistry.h"
#include "RoleplayCollectionTrade.h"
#include "RoleplayCollectionWorld.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorGraph.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlotMap.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "WorldDecorCommandLinks.h"
#include "WorldSession.h"
#include "noble_next_gdecor_group.h"
#include "../GobBlueprint/noble_next_gobblueprint_decor.h"
#include "../GobGroup/noble_next_gobgroup_mgr.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;
    using RpsCollection::WorldMode;
    namespace Decor = RpsWorldDecor::Store;
    namespace Render = RpsWorldDecor::Render;
    namespace Models = RpsWorldDecor::Models;
    namespace Spawn = RpsCollection::Spawn;

    class WorldSettingsCommands : public CommandScript
    {
    public:
        WorldSettingsCommands() : CommandScript("noble_next_worldsettings_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable commandTable =
            {
                { "worldsettings", HandleWorldSettings, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor", HandleDecorHelp, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor help", HandleDecorTopic, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor bp", HandleDecorBlueprint, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor edit", HandleDecorEdit, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor editgo", HandleDecorEditGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO, Console::No },
                { "gdecor pickgo", HandlePickGo, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor filter", HandleFilter, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor endgo", HandleDecorEndGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO, Console::No },
                { "gdecor near", HandleDecorNear, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor target", HandleDecorTarget, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor info", HandleDecorInfo, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor match", HandleDecorMatch, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor stock", HandleDecorStock, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor trade", HandleDecorTrade, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor convert", HandleDecorConvert, rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT, Console::No },
                { "gdecor fromgo", HandleDecorFromGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT, Console::No },
                { "gdecor return", HandleDecorReturn, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor bring", HandleDecorBring, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor group", HandleDecorGroup, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor attach", HandleDecorAttach, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor detach", HandleDecorDetach, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "gdecor transfer", HandleDecorTransfer, rbac::RBAC_PERM_COMMAND_WORLDDECOR_TRANSFER, Console::No },
                // Compatibility paths share the handlers and RBAC gates. The command parser resolves unique prefixes.
                { "worlddecor", HandleDecorHelp, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor help", HandleDecorTopic, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor bp", HandleDecorBlueprint, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor edit", HandleDecorEdit, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor editgo", HandleDecorEditGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO, Console::No },
                { "worlddecor pickgo", HandlePickGo, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor filter", HandleFilter, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor endgo", HandleDecorEndGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO, Console::No },
                { "worlddecor near", HandleDecorNear, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor target", HandleDecorTarget, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor info", HandleDecorInfo, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor match", HandleDecorMatch, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor stock", HandleDecorStock, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor trade", HandleDecorTrade, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor convert", HandleDecorConvert, rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT, Console::No },
                { "worlddecor fromgo", HandleDecorFromGo, rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT, Console::No },
                { "worlddecor return", HandleDecorReturn, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor bring", HandleDecorBring, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor group", HandleDecorGroup, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor attach", HandleDecorAttach, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor detach", HandleDecorDetach, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
                { "worlddecor transfer", HandleDecorTransfer, rbac::RBAC_PERM_COMMAND_WORLDDECOR_TRANSFER, Console::No },
            };
            return commandTable;
        }

        static constexpr uint32 MaxRadius = 100;

        static bool CommandsEnabled()
        {
            return sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Commands.Enable", true, true);
        }

        static bool BuildPermission(ChatHandler* handler)
        {
            auto const* permission = sAccountMgr->GetRBACPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD);
            return handler->GetSession() && handler->GetSession()->GetSecurity() >= SEC_GAMEMASTER
                && permission && permission->GetName() == "Command: worlddecor build"
                && handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS)
                && handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD);
        }

        // Controls action hints only. The spawn bridge repeats all authorization at execution time.
        static bool SpawnPermission(ChatHandler* handler, WorldMode mode, bool toGo)
        {
            Player const& player = *handler->GetPlayer();
            WorldSession const* session = player.GetSession();
            auto const* permissions = session ? session->GetRBACData() : nullptr;
            // A live demotion updates RBAC before session security. Match SpawnPermissions in the bridge.
            return permissions && session->GetSecurity() >= SEC_GAMEMASTER && permissions->GetSecurityLevel() >= SEC_GAMEMASTER
                && Spawn::Enabled() && (!toGo || RpsCollection::ConversionEnabled()) && RpsCollection::CanConvert(player)
                && (mode == WorldMode::Personal || (mode == WorldMode::Service && RpsCollection::CanEditPermanentGo(player)))
                && permissions->HasPermission(toGo ? rbac::RBAC_PERM_COMMAND_GOBJECT_ADD : rbac::RBAC_PERM_COMMAND_GOBJECT_DELETE);
        }

        static bool GroupPermission(ChatHandler* handler, WorldMode mode, bool toGo)
        {
            return DecorGroup::Enabled() && SpawnPermission(handler, mode, toGo)
                && (toGo ? handler->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_CREATE)
                    && handler->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_ADD)
                    : handler->HasPermission(rbac::RBAC_PERM_COMMAND_GOBJECT_GROUP_DELETE));
        }

        static bool HandleDecorTrade(ChatHandler* handler, Tail args)
        {
            if (!handler->GetPlayer())
                return false;
            RpsCollection::Trade::Execute(*handler->GetPlayer(), args);
            return true;
        }

        static bool HandleDecorBlueprint(ChatHandler* handler, Tail args)
        {
            return DecorBlueprint::Execute(handler, args);
        }

        static bool HandleDecorTopic(ChatHandler* handler, Tail topic)
        {
            if (topic.empty())
                return HandleDecorHelp(handler);
            if (topic.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string_view::npos)
                handler->SendSysMessage("Укажите одну подкоманду, например .gdecor help target.");
            else
                // The normal dispatcher filters by RBAC, resolves unique prefixes and reports ambiguity.
                Trinity::ChatCommands::SendCommandHelpFor(*handler, "gdecor " + std::string(topic));
            return true;
        }

        static bool HandleDecorHelp(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;
            WorldMode const mode = RpsCollection::ResolveWorldMode(*player);
            handler->SendSysMessage("Мировой декор. Справка — .gdecor help <команда>. Пример сокращения — .gdec tar.");
            handler->SendSysMessage("Прежнее имя .worlddecor тоже работает.");
            if (mode == WorldMode::Personal && sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Trade", false, true))
                handler->SendSysMessage("Подарки и продажа личного декора — /nntrade. Товары выбранного НИП — /nntrade shop. Справка — .gdecor help trade.");
            handler->SendSysMessage(".gdecor filter [0–3] — выбор в мире и редакторе. 0 — отключён, 1 — M2, 2 — WMO, 3 — оба.");
            if (DecorBlueprint::Enabled())
            {
                handler->SendSysMessage("Группы и шаблоны с покраской — /nngroup. Команды — .gdecor help bp.");
                if (mode == WorldMode::Personal || mode == WorldMode::Service)
                    handler->SendSysMessage(mode == WorldMode::Service
                        ? ".gdecor bp store <ID> — списать всю служебную группу после подтверждения."
                        : ".gdecor bp store <ID> — вернуть всю группу на склад после подтверждения.");
            }
            handler->SendSysMessage(".gdecor near [радиус] — ближайшие размещения в пределах 1–100 м. По умолчанию 15 м.");
            if (!CommandsEnabled())
                handler->SendSysMessage("Команды осмотра, склада и строительства выключены на сервере.");
            else
            {
                handler->SendSysMessage(".gdecor target — ближайший предмет до 100 м. .gdecor info <ID> — осмотр по ID.");
                handler->SendSysMessage(".gdecor match <entry GO> — найти декор по модели. Укажите номер шаблона GO из .gobject target.");
                handler->SendSysMessage("ID — размещение, entry — модель. Текущую ревизию покажет .gdecor info <ID>.");
                if (mode == WorldMode::Service)
                {
                    handler->SendSysMessage("Служебный каталог. .gdecor stock <entry> — проверить модель. Для личного склада введите .gm off.");
                    if (RpsCollection::CanEditPermanentGo(*player))
                    {
                        handler->SendSysMessage("Постоянный GO — .worldsettings, .gdecor editgo <GUID спавна>, /nnplot. Отмена — .gdecor endgo.");
                        handler->SendSysMessage("После переноса, поворота или смены масштаба правка постоянного GO завершится.");
                    }
                }
                else if (mode == WorldMode::Personal)
                {
                    handler->SendSysMessage(".gdecor stock [entry] [страница] — склад Battle.net. 0 — все модели. Страницы с 1.");
                    handler->SendSysMessage(".gdecor return <ID> <ревизия> — вернуть один предмет на склад. Для спавна сначала используйте .gdecor fromgo.");
                    handler->SendSysMessage(".gdecor bring <ID> <ревизия> — перенести к ногам старый GO без GUID спавна.");
                }
                else if (mode == WorldMode::Legacy)
                    handler->SendSysMessage(".gdecor stock [entry] [страница] — свои окрашенные копии. 0 — все модели. Нумерация страниц с 1.");
                else
                    CollectionDenied(handler, mode);

                if (mode != WorldMode::Denied)
                {
                    handler->SendSysMessage("Для изменения командами включите .worldsettings и закройте редактор через /nnplot off.");
                    if (RpsCollection::CanConvert(*player))
                    {
                        if (SpawnPermission(handler, mode, true))
                        {
                            handler->SendSysMessage(".gdecor convert <ID> go <ревизия> — создать постоянный GO со своим GUID.");
                            if (GroupPermission(handler, mode, true))
                                handler->SendSysMessage(".gdecor convert <ID> go <ревизия> group — перенести всю группу вместе со связями. Подойдёт ID любого участника.");
                        }
                        if (SpawnPermission(handler, mode, false))
                        {
                            handler->SendSysMessage(".gdecor fromgo <GUID спавна> — заменить свой GO декором на месте. GUID покажет .gobject target.");
                            if (GroupPermission(handler, mode, false))
                                handler->SendSysMessage(".gdecor fromgo <GUID спавна> group — вся группа GO в декор. По ID размещения — .gdecor convert <ID> decor <ревизия> group.");
                            handler->SendSysMessage(mode == WorldMode::Service
                                ? "Можно выбрать и свой отдельный GO без действий и сценариев. Полученный декор останется служебным."
                                : "В личном режиме можно вернуть только GO, созданный из своего личного декора.");
                        }
                        handler->SendSysMessage(".gdecor convert <ID> decor <ревизия> — вернуть форму декора по ID размещения.");
                    }
                    if (BuildPermission(handler))
                    {
                        if (mode == WorldMode::Service)
                            handler->SendSysMessage(".gdecor add <entry> — поставить служебный декор. .gdecor store <ID> — списать один предмет.");
                        else
                            handler->SendSysMessage(".gdecor add <entry> [ID со склада] — поставить у ног. .gdecor store <ID> — снять один предмет.");
                        handler->SendSysMessage(".gdecor duplicate <ID> <ревизия> — копия у ног с поворотом и масштабом, без связей и краски.");
                        if (mode == WorldMode::Personal)
                            handler->SendSysMessage("Для дубля и установки без ID со склада нужен свободный неокрашенный экземпляр этой модели.");
                        handler->SendSysMessage(".gdecor move <ID> [X Y Z] — перенести в точку или к себе.");
                        handler->SendSysMessage(".gdecor turn <ID> <градусы> — повернуть вокруг оси Z.");
                        handler->SendSysMessage(".gdecor scale <ID> <0.01..5> — изменить масштаб.");
                    }
                }
            }
            if (mode == WorldMode::Personal && RpsCollection::HomesEnabled())
                handler->SendSysMessage("В доме — .rps home stock, .rps home place <itemId>, .rps home items и .rps home return <itemId>.");
            handler->SendSysMessage("Связи в /nnplot. .gdecor edit — обновить участок. .gdecor group <ID> — проверить группу.");
            handler->SendSysMessage(".gdecor attach <ID предмета> <ID опоры> — прикрепить. .gdecor detach <ID предмета> — отделить.");
            if ((mode == WorldMode::Personal || mode == WorldMode::Service) && Decor::GroupingEnabled())
            {
                if (!Decor::AutoDetachEnabled())
                    handler->SendSysMessage("Перед снятием одного предмета отделите его от опоры и отделите прикреплённые к нему предметы.");
                else
                    handler->SendSysMessage(Decor::DissolveRootEnabled()
                        ? "Снятие предмета разрывает его связи. Снятие главной опоры разрывает все связи группы. Остальные предметы остаются на месте."
                        : "Снятие предмета разрывает его связи. Перед снятием главной опоры отделите от неё прикреплённые предметы.");
            }
            if (mode == WorldMode::Legacy && handler->GetSession()->GetSecurity() >= SEC_GAMEMASTER
                && handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_TRANSFER))
                handler->SendSysMessage(".gdecor transfer <ID> <GUID персонажа> — проверка. В течение 60 с повторите с confirm.");
            return true;
        }

        static bool CollectionDenied(ChatHandler* handler, WorldMode mode)
        {
            if (mode != WorldMode::Denied)
                return false;
            handler->SendSysMessage(handler->GetPlayer()->IsGameMaster()
                ? "Служебная библиотека недоступна. Для личной коллекции выключите режим ГМ через .gm off."
                : "Коллекция недоступна. Проверьте права на настройку мира и привязку учётной записи Battle.net.");
            return true;
        }

        static bool HandleDecorEdit(ChatHandler* handler)
        {
            if (!handler->GetPlayer())
                return false;
            if (CollectionDenied(handler, RpsCollection::ResolveWorldMode(*handler->GetPlayer())))
                return true;
            RpsWorldDecor::RequestEditor(*handler->GetPlayer());
            return true;
        }

        static Player* GoEditor(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player || !RpsCollection::CanEditPermanentGo(*player))
            {
                handler->SendSysMessage("Для правки постоянного GO включите .gm on. Нужны служебная библиотека и право 3116.");
                return nullptr;
            }
            return player;
        }

        static bool HandleFilter(ChatHandler* handler, Optional<uint32> mask)
        {
            Player* player = handler->GetPlayer();
            if (!player || !RpsCollection::IsWorldThread() || !player->IsInWorld() || player->IsBeingTeleported()
                || !GameObjectSettingsAdapter::IsModeActive(player))
            {
                handler->SendSysMessage("Для выбора моделей включите .worldsettings.");
                return true;
            }
            if (mask && *mask > 3)
                handler->SendSysMessage(".gdecor filter [0–3] — 0 выключает выбор, 1 — M2, 2 — WMO, 3 — оба.");
            else if (mask && *mask != player->GetWorldSelectionMask() && !player->GetSession()->CheckHousingDecorThrottle())
                handler->SendSysMessage("Подождите немного и повторите выбор моделей.");
            else if (mask && *mask != player->GetWorldSelectionMask())
            {
                player->SetWorldSelectionMask(uint8(*mask));
                GameObjectSettingsAdapter::RefreshSelection(player);
                return true;
            }
            GameObjectSettingsAdapter::SendSelection(player);
            return true;
        }

        static bool HandlePickGo(ChatHandler* handler, uint64 spawn)
        {
            if (!CommandsEnabled() || !RpsCollection::GoView::Pick(*handler->GetPlayer(), spawn))
                handler->SendSysMessage("Объект больше не доступен. Наведите курсор на стену ещё раз.");
            return true;
        }

        static bool HandleDecorEditGo(ChatHandler* handler, uint64 spawn)
        {
            Player* player = GoEditor(handler);
            if (!player)
                return true;
            std::string error;
            if (!CommandsEnabled())
                handler->SendSysMessage("Команды мирового декора отключены.");
            else if (!spawn)
                handler->SendSysMessage("Укажите числовой GUID постоянного спавна из .gobject target.");
            else if (!RpsWorldDecor::SessionId(*player) || !RpsWorldDecor::CanEdit(*player, player->GetPosition()))
                handler->SendSysMessage("Рядом с объектом включите .worldsettings на доступном участке открытого мира.");
            else if (RpsWorldDecor::Editing(*player))
                handler->SendSysMessage("Сначала закройте редактор через /nnplot off, оставив .worldsettings включённым.");
            else if (!RpsCollection::GoEdit::Open(*player, spawn, error))
                handler->SendSysMessage(error.empty() ? "Не удалось открыть постоянный объект для правки." : error);
            else
            {
                handler->PSendSysMessage("Выбран постоянный GO, GUID %llu. В /nnplot доступна одна правка.", spawn);
                handler->SendSysMessage("Перенесите GO, поверните или измените масштаб (0,1–3). Отмена — .gdecor endgo.");
            }
            return true;
        }

        static bool HandleDecorEndGo(ChatHandler* handler)
        {
            if (Player* player = GoEditor(handler))
                handler->SendSysMessage(RpsCollection::GoEdit::Close(*player)
                    ? "Правка постоянного GO завершена."
                    : "Нет активной правки GO или изменение уже отправлено на сохранение.");
            return true;
        }

        static bool Visible(Player const& player, Decor::Record const& item, RoleplayLayer::Context context)
        {
            return !item.SpawnGuid && player.GetMapId() == item.Map && !player.GetInstanceId()
                && context.Shares({ item.Phase, item.Layers });
        }

        static bool OwnPlacement(Player const& player, Decor::Record const& item, RoleplayLayer::Context context)
        {
            return item.Owner == player.GetGUID().GetCounter() && item.Map == player.GetMapId()
                && item.Phase == context.PhaseId && item.Layers == context.LayerMask
                && RpsWorldDecor::CanEdit(player, Position(item.X, item.Y, item.Z));
        }

        // The addon can send the selected Housing GUID. Its full low word is not a spawn ID.
        static Decor::Record const* FindPlacement(std::string_view token)
        {
            if (auto id = Trinity::StringTo<uint64>(token))
                return Decor::Lookup(*id);
            if (!token.starts_with("Housing-1-"))
                return nullptr;
            ObjectGuid const guid = ObjectGuid::FromString(token);
            auto const* row = Decor::Lookup(Render::Id(guid));
            return row && Render::DecorGuid(row->Id, row->Entry) == guid && StringEqualI(guid.ToString(), token)
                ? row : nullptr;
        }

        static Decor::Record const* SelectedPlacement(ChatHandler* handler, std::string_view token)
        {
            Player const* player = handler->GetPlayer();
            if (!Decor::Ready() || !Decor::GroupingEnabled())
                handler->SendSysMessage("Группировка мирового декора недоступна.");
            else if (!player || !RpsWorldDecor::Editing(*player) || !RpsWorldDecor::SessionId(*player))
                handler->SendSysMessage("Включите .worldsettings и откройте редактор через /nnplot.");
            else
            {
                auto context = sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());
                if (auto const* item = FindPlacement(token); item && !item->GameObjectEntry && OwnPlacement(*player, *item, context)
                    && Decor::CanUsePlacement(*player, *item))
                    return item;
                handler->SendSysMessage("Укажите ID своего декора на текущем участке. Посмотреть ID — .gdecor near.");
            }
            return nullptr;
        }

        static bool HandleDecorGroup(ChatHandler* handler, std::string_view token)
        {
            auto const* item = SelectedPlacement(handler, token);
            if (!item)
                return true;

            auto const* root = item;
            std::unordered_set<uint64> seen;
            while (root->ParentId)
            {
                auto const* parent = Decor::Lookup(root->ParentId);
                if (!parent || !RpsWorldDecor::Graph::SameScope(*item, *parent) || !seen.insert(root->Id).second)
                {
                    handler->SendSysMessage("Не удалось определить опору. Обновите данные участка.");
                    return true;
                }
                root = parent;
            }
            auto const children = Decor::Children(item->Id);
            seen.clear();
            seen.insert(item->Id);
            auto branch = children;
            for (size_t i = 0; i < branch.size(); ++i)
            {
                auto const* row = Decor::Lookup(branch[i]);
                if (!row || !RpsWorldDecor::Graph::SameScope(*item, *row) || !seen.insert(row->Id).second)
                {
                    handler->SendSysMessage("Не удалось определить состав группы.");
                    return true;
                }
                for (uint64 child : Decor::Children(row->Id))
                    branch.push_back(child);
            }
            handler->PSendSysMessage("Декор ID %llu. Опора — %s. Корень — %llu.",
                item->Id, item->ParentId ? std::to_string(item->ParentId) : "нет", root->Id);
            handler->PSendSysMessage("Прикреплено напрямую — %u. Всего в ветви — %u.", uint32(children.size()), uint32(seen.size()));
            if (!children.empty())
            {
                std::string list;
                for (uint64 child : children)
                {
                    if (list.size() > 56)
                    {
                        handler->PSendSysMessage("Прикреплены ID %s.", list);
                        list.clear();
                    }
                    if (!list.empty())
                        list += ", ";
                    list += std::to_string(child);
                }
                handler->PSendSysMessage("Прикреплены ID %s.", list);
            }
            handler->PSendSysMessage("Назначить опору — /nnplot attach %llu <ID опоры>.", item->Id);
            handler->PSendSysMessage("Снять с опоры — /nnplot detach %llu.", item->Id);
            return true;
        }

        static bool ChangeSupport(ChatHandler* handler, std::string_view token, std::string_view support)
        {
            auto const* item = SelectedPlacement(handler, token);
            if (!item)
                return true;
            Player& player = *handler->GetPlayer();
            // Validate manual attachment against the normal, selectable models.
            RpsWorldDecor::ReleaseSupport(player);
            ObjectGuid const actor = player.GetGUID();
            uint64 const session = RpsWorldDecor::SessionId(player);
            auto context = sRoleplayPhaseMgr.GetPlayerContext(actor.GetCounter(), player.GetMapId());
            auto allowed = [&](Decor::Record const& row)
            {
                auto const* live = Decor::Lookup(row.Id);
                return live && !live->GameObjectEntry && OwnPlacement(player, row, context) && Decor::CanUsePlacement(player, *live)
                    && Render::VisibleTo(player, *live);
            };
            auto const* parent = support.empty() ? nullptr : FindPlacement(support);
            if (!allowed(*item) || (!support.empty() && (!parent || !allowed(*parent))))
            {
                handler->SendSysMessage("Выберите видимые предметы своего персонажа на текущем участке.");
                return true;
            }
            if (Decor::Pending(item->Id) || (parent && Decor::Pending(parent->Id)))
            {
                handler->SendSysMessage("Дождитесь сохранения декора.");
                return true;
            }
            Decor::Record next = *item;
            next.ParentId = parent ? parent->Id : 0;
            if (next.ParentId == item->ParentId)
            {
                handler->SendSysMessage(parent ? "Эта опора уже выбрана." : "У этого предмета нет опоры.");
                return true;
            }
            if (!player.GetSession()->CheckHousingDecorThrottle())
            {
                handler->SendSysMessage("Слишком много действий с декором. Повторите через секунду.");
                return true;
            }
            if (next.ParentId == next.Id || !Decor::CheckMove(next, allowed))
            {
                handler->SendSysMessage("Проверьте видимость и границы группы. Нельзя выбрать опорой сам предмет или его часть.");
                return true;
            }

            WorldMode const mode = RpsCollection::ResolveWorldMode(player);
            if (!Decor::Move(next.Owner, next, [actor, session, mode](bool committed, Decor::Record const& row)
            {
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (!current || !current->GetSession() || RpsWorldDecor::SessionId(*current) != session
                    || !RpsWorldDecor::Editing(*current) || RpsCollection::ResolveWorldMode(*current) != mode)
                    return;
                ChatHandler chat(current->GetSession());
                if (!committed)
                    chat.SendSysMessage("Не удалось сохранить связь. Проверьте группу и повторите действие.");
                else if (row.ParentId)
                    chat.PSendSysMessage("Декор ID %llu прикреплён к опоре ID %llu.", row.Id, row.ParentId);
                else
                    chat.PSendSysMessage("Декор ID %llu снят с опоры вместе с прикреплёнными предметами.", row.Id);
            }))
                handler->SendSysMessage("Группа сейчас недоступна. Проверьте её состояние и повторите действие.");
            return true;
        }

        static bool HandleDecorAttach(ChatHandler* handler, std::string_view token, std::string_view support)
        {
            return ChangeSupport(handler, token, support);
        }

        static bool HandleDecorDetach(ChatHandler* handler, std::string_view token)
        {
            return ChangeSupport(handler, token, {});
        }

        static bool CanInspect(ChatHandler* handler)
        {
            if (RpsCollection::Enabled() && !RpsCollection::IsWorldThread())
                handler->SendSysMessage("Повторите команду в игровом чате.");
            else if (!CommandsEnabled())
                handler->SendSysMessage("Команды осмотра и склада мирового декора отключены.");
            else if (!RpsWorldDecor::EnabledForWorld() || !Decor::Ready())
                handler->SendSysMessage("Мировой декор недоступен.");
            else
                return handler->GetPlayer() != nullptr;
            return false;
        }

        // Count UTF-8 code points for wrapping. Link markup counts towards bytes, only its label is visible.
        static size_t Characters(std::string_view text)
        {
            return std::count_if(text.begin(), text.end(), [](unsigned char ch) { return (ch & 0xC0) != 0x80; });
        }

        struct Line
        {
            explicit Line(ChatHandler* handler) : Handler(handler) { }

            void Add(std::string field, size_t width = 0)
            {
                if (!width)
                    width = Characters(field);
                if (Text.size() + 1 + field.size() > 255 || VisibleChars + 1 + width > 96)
                    Send();
                if (!Text.empty())
                {
                    Text += ' ';
                    ++VisibleChars;
                }
                Text += field;
                VisibleChars += width;
            }

            void Link(std::string_view action, std::string_view label, uint64 id, uint64 extra = 0)
            {
                Add(DecorActionLink(action, label, id, extra), Characters(label) + 2);
            }

            void Send()
            {
                if (!Text.empty())
                    Handler->SendSysMessage(Text);
                Text.clear();
                VisibleChars = 0;
            }

            ChatHandler* Handler;
            std::string Text;
            size_t VisibleChars = 0;
        };

        static std::string DisplayName(std::string_view name)
        {
            if (name.empty())
                return "без названия";
            // Preserve the basename when shortening paths and never emit chat markup from a DB field.
            size_t start = name.size();
            for (size_t chars = 0; start && chars < 52; ++chars)
            {
                size_t next = start - 1;
                while (next && (static_cast<unsigned char>(name[next]) & 0xC0) == 0x80)
                    --next;
                if (name.size() - next > 137)
                    break;
                start = next;
            }
            std::string text = start ? "…" : "";
            name.remove_prefix(start);
            for (char c : name)
                text += (c == '|' || static_cast<unsigned char>(c) < 32) ? ' ' : c;
            return text;
        }

        static std::string DecorName(ChatHandler* handler, uint32 entry)
        {
            if (!Models::IsReserved(entry))
                if (auto const* model = sHouseDecorStore.LookupEntry(entry))
                    if (char const* localized = model->Name[handler->GetSessionDbcLocale()]; localized && *localized)
                        return DisplayName(localized);
            auto const* model = Models::Lookup(entry);
            return model ? DisplayName(model->Name) : "модель недоступна";
        }

        static std::string GoName(ChatHandler* handler, GameObjectTemplate const& object)
        {
            std::string name = object.name;
            if (auto const* localized = sObjectMgr->GetGameObjectLocale(object.entry))
                ObjectMgr::GetLocaleString(localized->Name, handler->GetSessionDbLocaleIndex(), name);
            return DisplayName(name);
        }

        static char const* Source(Decor::Record const& item)
        {
            if (item.Unmanaged)
                return "без экземпляра коллекции";
            if (!RpsCollection::Enabled())
                return "прежний режим";
            if (item.Service)
                return Models::IsReserved(item.Entry) ? "служебная модель" : "служебный каталог";
            return "личная коллекция";
        }

        // Snapshot only the caller's available copies once for a whole list. Links never reserve an item.
        struct Actions
        {
            explicit Actions(ChatHandler* handler, bool loadBlank = true)
            {
                Player const& player = *handler->GetPlayer();
                Mode = RpsCollection::ResolveWorldMode(player);
                Inspect = CommandsEnabled() && RpsWorldDecor::EnabledForWorld()
                    && handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS);
                Build = Inspect && Mode != WorldMode::Denied && BuildPermission(handler);
                Ready = Inspect && Mode != WorldMode::Denied && Decor::Writable()
                    && RpsWorldDecor::SessionId(player) && !RpsWorldDecor::Editing(player)
                    && RpsWorldDecor::CanEdit(player, player.GetPosition());
                if (loadBlank && Build && Mode == WorldMode::Personal)
                    for (auto const& copy : Decor::AccountStock(player))
                        if (copy.Colors == RpsWorldDecor::Dyes::Slots{})
                            Blank.insert(copy.Entry);
            }

            bool CanAdd(uint32 entry, uint64 copy = 0) const
            {
                if (!Ready || !Build || !Render::Supports(entry))
                    return false;
                if (Models::IsReserved(entry))
                    return Mode == WorldMode::Service && Models::IsModel(entry);
                return Mode == WorldMode::Legacy || (RpsWorldDecor::Plot::InCatalog(entry)
                    && (Mode == WorldMode::Service || copy || Blank.contains(entry)));
            }

            void ModelLinks(Line& line, uint32 entry) const
            {
                if (!Inspect)
                    return;
                if ((Mode == WorldMode::Personal || Mode == WorldMode::Legacy) && !Models::IsReserved(entry))
                    line.Link("stock", "Склад", entry);
                if (CanAdd(entry))
                    line.Link("add", "Поставить", entry);
            }

            WorldMode Mode;
            bool Inspect;
            bool Build;
            bool Ready;
            std::unordered_set<uint32> Blank;
        };

        static void Summary(Line& line, Decor::Record const& item, float distance)
        {
            line.Add(Trinity::StringFormat("ID {} • ревизия {} • {:.1f} м", item.Id, item.Revision, distance));
            line.Add(Trinity::StringFormat("Декор entry {} «{}»", item.Entry, DecorName(line.Handler, item.Entry)));
            if (item.GameObjectEntry)
                line.Add(Trinity::StringFormat("Форма GO • entry {}", item.GameObjectEntry));
            auto const* owner = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(item.Owner));
            line.Add(Trinity::StringFormat("Владелец {} (GUID {})", owner && !owner->IsDeleted ? owner->Name.c_str() : "не найден", item.Owner));
            line.Add(Source(item));
        }

        static bool CheckPlacementRemoval(Player const& player, Decor::Record const& item, RoleplayLayer::Context context, bool linked)
        {
            return Decor::CheckRemove(item.Id, [&](Decor::Record const& row)
            {
                // Only an isolated personal legacy GO may return via its validated model pair.
                return (!row.GameObjectEntry || (!item.Service && !linked && row.Id == item.Id))
                    && row.Service == item.Service && !row.Unmanaged
                    && Visible(player, row, context) && OwnPlacement(player, row, context)
                    && (item.Service || player.GetExactDist(row.X, row.Y, row.Z) <= MaxRadius)
                    && Decor::CanUsePlacement(player, row) && Render::VisibleTo(player, row);
            });
        }

        static void PlacementLinks(Line& line, Actions const& actions, Decor::Record const& item,
            RoleplayLayer::Context context, bool linked, bool detailed)
        {
            if (!actions.Inspect)
                return;
            line.Link("info", "Инфо", item.Id);
            if (item.Owner != line.Handler->GetPlayer()->GetGUID().GetCounter())
                return;
            if (detailed)
            {
                actions.ModelLinks(line, item.Entry);
                if (item.GameObjectEntry)
                    line.Link("match", "Совпадения", item.GameObjectEntry);
            }
            Player const& player = *line.Handler->GetPlayer();
            if (!actions.Ready || Decor::Pending(item.Id) || !OwnPlacement(player, item, context)
                || !Decor::CanUsePlacement(player, item))
                return;
            if (!item.GameObjectEntry && actions.CanAdd(item.Entry))
                line.Link("duplicate", "Дубль", item.Id, item.Revision);
            if (!detailed || item.Unmanaged || actions.Mode == WorldMode::Legacy)
                return;
            if (actions.Build && actions.Mode == WorldMode::Service && item.Service && !item.GameObjectEntry && item.Revision
                && (!linked || Decor::CanDetach(item)) && CheckPlacementRemoval(player, item, context, linked))
                line.Link("store", "Списать", item.Id, item.Revision);
            bool const personal = actions.Mode == WorldMode::Personal && !item.Service;
            if (linked)
            {
                if (personal && !item.GameObjectEntry && Decor::CanDetach(item) && InFormCatalog(item)
                    && CheckPlacementRemoval(player, item, context, true))
                    line.Link("return", item.ParentId ? "Вернуть один предмет" : "Вернуть опору и разорвать все связи", item.Id, item.Revision);
                return;
            }
            if (personal && item.GameObjectEntry)
                line.Link("bring", "К ногам", item.Id, item.Revision);
            if (!InFormCatalog(item))
                return;
            bool const paired = RpsCollection::World::InspectPair(item).Status == RpsCollection::World::PairStatus::Ready;
            if (paired && (item.GameObjectEntry ? RpsCollection::CanConvert(player) : SpawnPermission(line.Handler, actions.Mode, true)))
                line.Link(item.GameObjectEntry ? "convertdecor" : "convertgo", item.GameObjectEntry ? "В декор" : "В GO", item.Id, item.Revision);
            if (personal && (!item.GameObjectEntry || paired))
                line.Link("return", "Вернуть", item.Id, item.Revision);
        }

        static bool InFormCatalog(Decor::Record const& item)
        {
            if (Models::IsReserved(item.Entry))
                return item.Service && Models::IsModel(item.Entry);
            return RpsWorldDecor::Plot::InCatalog(item.Entry);
        }

        static void ExplainLinks(ChatHandler* handler, Decor::Record const& item, std::vector<uint64> const& children, bool offerGroup)
        {
            if (!item.ParentId && children.empty())
                return;
            Player const& player = *handler->GetPlayer();
            if (DecorBlueprint::Enabled() && !item.GameObjectEntry && Decor::CanUsePlacement(player, item))
                handler->SendSysMessage(DecorActionLink("tools", "Группа", item.Id, item.Revision));
            if (offerGroup && !item.GameObjectEntry && DecorGroup::Enabled())
            {
                Actions const actions(handler, false);
                if (!GroupPermission(handler, actions.Mode, true))
                {
                    handler->SendSysMessage("Для всей группы нужны права на конвертацию, .gobject add, .gobject group create (3010) и add (3012).");
                    return;
                }
                handler->PSendSysMessage("Для всей группы вместе с опорой — .gdecor convert %llu go %llu group.", item.Id, item.Revision);
                auto const context = sRoleplayPhaseMgr.GetPlayerContext(player.GetGUID().GetCounter(), player.GetMapId());
                if (actions.Ready && !Decor::Pending(item.Id) && OwnPlacement(player, item, context)
                    && InFormCatalog(item) && RpsCollection::World::InspectPair(item).Status == RpsCollection::World::PairStatus::Ready)
                    handler->SendSysMessage(DecorActionLink("convertgogroup", "Всю группу в GO", item.Id, item.Revision));
                else if (!RpsWorldDecor::SessionId(player) || RpsWorldDecor::Editing(player))
                    handler->SendSysMessage("Включите .worldsettings и закройте редактор через /nnplot off.");
                return;
            }
            handler->PSendSysMessage("Для ручного отделения в /nnplot проверьте группу через .gdecor group %llu.", item.Id);
            if (item.ParentId)
                handler->PSendSysMessage("Отделите предмет от опоры %llu — .gdecor detach %llu.", item.ParentId, item.Id);
            if (!children.empty())
                handler->PSendSysMessage("Отделите каждый прикреплённый предмет. Начните с .gdecor detach %llu.", children.front());
            handler->SendSysMessage("Затем введите /nnplot off и заново проверьте ревизию.");
        }

        static void ExplainSource(ChatHandler* handler, Decor::Record const& row, WorldMode mode)
        {
            if (row.Service && mode != WorldMode::Service)
                handler->SendSysMessage("Нужны служебная библиотека, .gm on и новый участок .worldsettings владельца.");
            else if (!row.Service && mode != WorldMode::Personal)
                handler->SendSysMessage("Это личное размещение. Выключите режим ГМ через .gm off и снова откройте участок .worldsettings.");
            else
                handler->SendSysMessage("Размещение не удалось связать с доступным экземпляром коллекции. Изменения заблокированы.");
        }

        static bool ExplainPair(ChatHandler* handler, Decor::Record const& row, bool verbose)
        {
            using RpsCollection::World::PairStatus;
            auto const option = RpsCollection::World::InspectPair(row);
            switch (option.Status)
            {
                case PairStatus::Legacy:
                    handler->SendSysMessage("Предмет из прежней коллекции можно перемещать и возвращать на склад. Смена формы закрыта.");
                    break;
                case PairStatus::Scale:
                    handler->SendSysMessage("Для смены формы задайте в редакторе масштаб от 0,1 до 3.");
                    break;
                case PairStatus::NoPair:
                    handler->SendSysMessage(row.GameObjectEntry
                        ? "Совместимая пара GO и декора недоступна. До её восстановления предмет останется на месте."
                        : "Для этой модели нет однозначной разрешённой пары GO. Совпадения по файлу недостаточно.");
                    break;
                case PairStatus::Ready:
                    if (verbose)
                        handler->PSendSysMessage("Совместимая модель GO %u, версия пары %u. Цвета видны только в форме декора.", option.Go, option.Version);
                    return true;
                case PairStatus::Unavailable:
                    handler->SendSysMessage("Не удалось сверить предмет с коллекцией. Обратитесь к администратору.");
                    break;
            }
            return false;
        }

        // This is a two-step removal, never a direct delete of a projected GameObject.
        static void ServiceRemovalHint(ChatHandler* handler, Decor::Record const& item)
        {
            if (item.GameObjectEntry)
            {
                if (!RpsCollection::CanConvert(*handler->GetPlayer()))
                    return;
                handler->PSendSysMessage("Сначала — .gdecor convert %llu decor %llu", item.Id, item.Revision);
            }
            if (!BuildPermission(handler))
                handler->SendSysMessage("Снять служебный декор командой может ГМ с правом 3112.");
            else if (item.GameObjectEntry)
                handler->PSendSysMessage("Дождитесь смены формы, затем снимите и спишите предмет — .gdecor store %llu", item.Id);
            else
                handler->PSendSysMessage("Для снятия и списания служебного декора — .gdecor store %llu", item.Id);
        }

        static bool OwnSpawn(Player const& player, Decor::Record const& item)
        {
            return item.Owner == player.GetGUID().GetCounter() && item.GameAccountId == player.GetSession()->GetAccountId()
                && item.BnetAccountId == player.GetSession()->GetBattlenetAccountId()
                && Spawn::PlacementId(item.SpawnGuid) == item.Id;
        }

        static bool VisibleSpawn(Player const& player, uint64 guid, uint32 entry)
        {
            auto [it, end] = player.GetMap()->GetGameObjectBySpawnIdStore().equal_range(guid);
            GameObject* go = it == end ? nullptr : it->second;
            return go && ++it == end && go->IsInWorld() && (!entry || go->GetEntry() == entry)
                && player.HaveAtClient(go) && player.CanSeeOrDetect(go, { .DistanceCheck = true })
                && RpsWorldDecor::CanEdit(player, go->GetPosition());
        }

        // A single-object command must never expand to a group implicitly.
        // Keep the selected placement and revision in links opened by ID.
        static bool ExplainSpawnGroup(ChatHandler* handler, uint64 guid, bool byPlacement)
        {
            if (!GobGroupMgr::Instance().FindRootGuid(guid))
                return false;

            Player& player = *handler->GetPlayer();
            auto const author = sGameObjectSettingsMgr.GetAuthor(guid);
            uint64 const id = Spawn::PlacementId(guid);
            auto const* item = id ? Decor::Lookup(id) : nullptr;
            Actions const actions(handler, false);
            if (author.PlayerGuid != player.GetGUID().GetCounter() || author.BnetAccountId != player.GetSession()->GetBattlenetAccountId()
                || (id && (!item || item->SpawnGuid != guid || !OwnSpawn(player, *item))) || (byPlacement && !item))
                handler->SendSysMessage("Укажите GUID своего спавна из .gobject target.");
            else if (!DecorGroup::Enabled())
                handler->SendSysMessage("Спавн состоит в группе. Обмен групп отключён.");
            else if (!GroupPermission(handler, actions.Mode, false))
                handler->SendSysMessage("Для обмена группы нужны права на конвертацию, .gobject delete и .gobject group delete (3017).");
            else if (item && !Decor::CanUsePlacement(player, *item))
                ExplainSource(handler, *item, actions.Mode);
            else if (!item && actions.Mode != WorldMode::Service)
                handler->SendSysMessage("Обычная группа GO требует служебного режима. Включите .gm on.");
            else if (RpsCollection::GoLock::Busy(guid) || GobGroupMgr::Instance().IsBusy(guid) || (item && Decor::Pending(id)))
                handler->SendSysMessage("Дождитесь сохранения группы GO.");
            else if (!actions.Ready || !VisibleSpawn(player, guid, item ? item->GameObjectEntry : 0))
                handler->SendSysMessage("Рядом с группой GO включите .worldsettings и закройте редактор через /nnplot off.");
            else
            {
                handler->PSendSysMessage("Спавн состоит в группе. Для всей группы — .gdecor fromgo %llu group.", guid);
                if (DecorBlueprint::Enabled())
                    handler->SendSysMessage(DecorActionLink("gotools", "Группа GO", guid));
                handler->SendSysMessage(byPlacement
                    ? DecorActionLink("convertdecorgroup", "Всю группу в декор", id, item->Revision)
                    : DecorActionLink("fromgogroup", "Всю группу в декор", guid));
            }
            return true;
        }

        static bool InspectSpawn(ChatHandler* handler, Decor::Record const& item)
        {
            Player& player = *handler->GetPlayer();
            if (!OwnSpawn(player, item))
            {
                handler->PSendSysMessage("Видимый предмет в радиусе %u м не найден.", MaxRadius);
                return true;
            }

            // The old decor pose is only a snapshot. All spatial checks use the real, loaded spawn.
            handler->PSendSysMessage("Декор ID %llu, ревизия %llu. Постоянный GO, GUID спавна %llu, entry %u.",
                item.Id, item.Revision, item.SpawnGuid, item.GameObjectEntry);
            if (ExplainSpawnGroup(handler, item.SpawnGuid, true))
                return true;
            handler->PSendSysMessage("Спавн перемещается через .gobject. Для замены декором — .gdecor fromgo %llu.", item.SpawnGuid);
            Actions const actions(handler, false);
            if (!Spawn::Enabled())
                handler->SendSysMessage("Преобразование постоянных GO отключено на сервере.");
            else if (!Decor::CanUsePlacement(player, item))
                ExplainSource(handler, item, actions.Mode);
            else if (!SpawnPermission(handler, actions.Mode, false))
                handler->SendSysMessage("Нужны уровень ГМ, право 3115 и доступ к .gobject delete. Для служебного GO также нужно право 3116.");
            else if (Decor::Pending(item.Id) || RpsCollection::GoLock::Busy(item.SpawnGuid))
                handler->SendSysMessage("Дождитесь сохранения или завершите правку GO.");
            else if (!actions.Ready)
                handler->SendSysMessage("Рядом с GO включите .worldsettings и закройте редактор через /nnplot off.");
            else if (VisibleSpawn(player, item.SpawnGuid, item.GameObjectEntry))
                handler->SendSysMessage(DecorActionLink("fromgo", "В декор", item.SpawnGuid));
            else
                handler->SendSysMessage("Подойдите к объекту на своём участке. Проверьте текущую фазу и слои.");
            return true;
        }

        static bool InspectDecor(ChatHandler* handler, Optional<uint64> requested)
        {
            if (!CanInspect(handler))
                return true;

            if (requested)
                if (auto const* item = Decor::Lookup(*requested); item && item->SpawnGuid && RpsWorldDecor::Selectable(*handler->GetPlayer(), *item))
                    return InspectSpawn(handler, *item);

            Player const& player = *handler->GetPlayer();
            auto const context = sRoleplayPhaseMgr.GetPlayerContext(player.GetGUID().GetCounter(), player.GetMapId());
            Decor::Record const* match = nullptr;
            float distance = MaxRadius;
            auto consider = [&](uint64 id)
            {
                auto const* item = Decor::Lookup(id);
                if (!item || !Visible(player, *item, context) || !RpsWorldDecor::Selectable(player, *item))
                    return;
                float const d = player.GetExactDist(item->X, item->Y, item->Z);
                if (!std::isfinite(d) || d > distance || (match && d == distance && id >= match->Id))
                    return;
                if (!Render::VisibleTo(player, *item))
                    return;
                match = item;
                distance = d;
            };
            if (requested)
                consider(*requested);
            else
                for (uint64 id : Decor::Nearby(player.GetMapId(), player.GetPositionX(), player.GetPositionY(), MaxRadius))
                    consider(id);

            if (!match)
            {
                handler->PSendSysMessage("Видимый предмет в радиусе %u м не найден.", MaxRadius);
                return true;
            }

            Actions const actions(handler);
            Line line(handler);
            Summary(line, *match, distance);
            line.Send();
            if (auto const* model = Models::Lookup(match->Entry))
                line.Add(Trinity::StringFormat("{} • FileDataID {}", model->ModelType == HOUSING_DECOR_MODEL_TYPE_WMO ? "WMO" : "M2", model->ModelFileDataID));
            if (match->GameObjectEntry)
            {
                if (auto const* go = sObjectMgr->GetGameObjectTemplate(match->GameObjectEntry))
                    line.Add(Trinity::StringFormat("GO «{}» • displayId {}", GoName(handler, *go), go->displayId));
                line.Add(Trinity::StringFormat("Старый GO без GUID спавна • версия пары {}", match->GameObjectPairVersion));
            }
            else
                line.Add("Форма декора");
            line.Add(Trinity::StringFormat("Красители по каналам {} / {} / {}", match->Dyes[0], match->Dyes[1], match->Dyes[2]));
            line.Send();
            line.Add(Trinity::StringFormat("Карта {} • фаза {}", match->Map, match->Phase));
            line.Add("Слои " + RoleplayLayer::Format(match->Layers));
            line.Send();
            handler->PSendSysMessage("X %.3f Y %.3f Z %.3f. Масштаб %.3f.", match->X, match->Y, match->Z, match->Scale);
            handler->PSendSysMessage("Поворот, кватернион X %.5f Y %.5f Z %.5f W %.5f.", match->RotX, match->RotY, match->RotZ, match->RotW);
            auto const children = Decor::Children(match->Id);
            bool const linked = match->ParentId || !children.empty();
            handler->PSendSysMessage("Опора %s. Прикреплено напрямую %u.", match->ParentId ? std::to_string(match->ParentId) : "нет", uint32(children.size()));
            if (match->Owner != player.GetGUID().GetCounter())
                handler->SendSysMessage("Чужое размещение. Изменять его может только персонаж-владелец.");
            else if (match->Unmanaged)
                handler->SendSysMessage("У размещения нет экземпляра коллекции. Изменить его командами коллекции нельзя.");
            else if (actions.Mode == WorldMode::Denied)
                CollectionDenied(handler, actions.Mode);
            else if (!Decor::CanUsePlacement(player, *match))
                ExplainSource(handler, *match, actions.Mode);
            else
            {
                if (Decor::Pending(match->Id))
                    handler->SendSysMessage("Идёт сохранение. После него сверьте ревизию.");
                if (actions.Mode != WorldMode::Legacy)
                {
                    if (!InFormCatalog(*match))
                        handler->SendSysMessage("Модель недоступна для смены формы и возврата.");
                    else if (ExplainPair(handler, *match, true) && match->Service && match->GameObjectEntry
                        && !linked && !Decor::Pending(match->Id))
                        ServiceRemovalHint(handler, *match);
                    if (!match->GameObjectEntry && !Spawn::Enabled())
                        handler->SendSysMessage("Преобразование постоянных GO отключено на сервере.");
                    else if (!match->GameObjectEntry && !SpawnPermission(handler, actions.Mode, true))
                        handler->SendSysMessage("Нужны уровень ГМ, право 3115 и доступ к .gobject add. Для служебного декора также нужно право 3116.");
                    else if (!RpsCollection::CanConvert(player))
                        handler->SendSysMessage("Для смены формы требуется право 3115.");
                    bool const detach = linked && !match->GameObjectEntry && Decor::CanDetach(*match);
                    if (detach)
                        handler->SendSysMessage(match->ParentId
                            ? "Снятие одного предмета разорвёт только его связи. Остальные предметы останутся на месте."
                            : "Снятие главной опоры разорвёт все связи группы. Остальные предметы останутся на месте.");
                    else if (linked && !match->GameObjectEntry)
                        handler->SendSysMessage("Перед снятием этого предмета вручную отделите его от опоры и отделите прикреплённые к нему предметы.");
                    if (match->Service)
                    {
                        handler->SendSysMessage("Для служебных размещений команды return и bring недоступны.");
                        if (!match->GameObjectEntry && (!linked || detach) && !Decor::Pending(match->Id))
                            ServiceRemovalHint(handler, *match);
                    }
                }
                if (linked)
                    ExplainLinks(handler, *match, children, true);
                else if (!Decor::Writable())
                    handler->SendSysMessage("Изменения временно недоступны. Хранилище работает только для чтения.");
                else if (RpsWorldDecor::Editing(player))
                    handler->SendSysMessage("Для изменения командами закройте редактор через /nnplot off.");
                else if (!OwnPlacement(player, *match, context))
                    handler->SendSysMessage("Нужен свой участок .worldsettings в той же фазе и тех же слоях рядом с предметом.");
                if (!actions.Build && !match->GameObjectEntry)
                    handler->SendSysMessage("Для установки и дублирования командами нужны права ГМ и 3112.");
                else if (!match->GameObjectEntry && actions.Mode == WorldMode::Personal && !actions.Blank.contains(match->Entry))
                    handler->SendSysMessage("Для дубля на складе нужен свободный неокрашенный экземпляр этой модели.");
            }
            PlacementLinks(line, actions, *match, context, linked, true);
            line.Send();
            return true;
        }

        static bool HandleDecorTarget(ChatHandler* handler)
        {
            return InspectDecor(handler, {});
        }

        static bool HandleDecorInfo(ChatHandler* handler, uint64 id)
        {
            return InspectDecor(handler, id);
        }

        enum class PersonalAction { ToGo, ToDecor, Return, Bring };

        static Decor::Callback PersonalCompletion(Player const& player, PersonalAction action, bool linked)
        {
            return [actor = player.GetGUID(), serial = RpsWorldDecor::SessionId(player),
                mode = RpsCollection::ResolveWorldMode(player), action, linked](bool committed, Decor::Record const& row)
            {
                // With grouping enabled the store publishes the whole batch.
                if (committed && !Decor::GroupingEnabled())
                    Render::Refresh(row.Id);
                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (!current || !current->GetSession() || current->GetSession()->PlayerLogout()
                    || !current->IsInWorld() || current->IsBeingTeleportedFar() || current->GetActivePropertyId())
                    return;
                if (committed)
                    RpsWorldDecor::RefreshStorage(*current);
                if (RpsWorldDecor::SessionId(*current) != serial || RpsCollection::ResolveWorldMode(*current) != mode)
                    return;

                ChatHandler chat(current->GetSession());
                if (!committed)
                    chat.PSendSysMessage("Изменение не подтверждено. Проверьте .gdecor info %llu и склад.", row.Id);
                else if (action == PersonalAction::Return)
                {
                    chat.PSendSysMessage("ID %llu снят. Вещь вернулась на склад как декор. См. .gdecor stock %u.", row.Id, row.Entry);
                    if (linked)
                        chat.SendSysMessage(row.ParentId
                            ? "Сняты только связи этого предмета. Остальные предметы остались на месте."
                            : "Группа расформирована. Остальные предметы остались на месте без связей.");
                }
                else
                {
                    chat.PSendSysMessage("ID %llu, %s %u, ревизия %llu. %s", row.Id, row.GameObjectEntry ? "GO" : "декор",
                        row.GameObjectEntry ? row.GameObjectEntry : row.Entry, row.Revision,
                        action == PersonalAction::Bring ? "Предмет перенесён." : "Форма изменена.");
                    if (mode == WorldMode::Service && row.Service && Decor::CanUsePlacement(*current, row))
                        ServiceRemovalHint(&chat, row);
                }
            };
        }

        static bool ImportSpawn(ChatHandler* handler, uint64 guid, uint64 expectedId = 0, uint64 expectedRevision = 0)
        {
            std::string error;
            if (!guid)
                handler->SendSysMessage("Укажите числовой GUID спавна из .gobject target.");
            else if (ExplainSpawnGroup(handler, guid, expectedId != 0))
                return true;
            else if (!Spawn::Import(*handler->GetPlayer(), guid, error, expectedId, expectedRevision))
                handler->SendSysMessage(error.empty() ? "Не удалось начать замену GO декором." : error);
            return true;
        }

        static bool ImportGroup(ChatHandler* handler, uint64 guid, uint64 expectedId = 0, uint64 expectedRevision = 0)
        {
            std::string error;
            if (!guid)
                handler->SendSysMessage("Укажите числовой GUID спавна из .gobject target.");
            else if (!DecorGroup::Import(*handler->GetPlayer(), guid, error, expectedId, expectedRevision))
                handler->SendSysMessage(error.empty() ? "Не удалось начать замену группы GO декором." : error);
            return true;
        }

        static bool HandleDecorFromGo(ChatHandler* handler, uint64 guid, Optional<std::string_view> scope)
        {
            if (scope && *scope != "group")
                return false;
            if (!CanInspect(handler))
                return true;
            return scope ? ImportGroup(handler, guid) : ImportSpawn(handler, guid);
        }

        static bool ChangePersonalPlacement(ChatHandler* handler, uint64 id, uint64 revision, PersonalAction action, bool group = false)
        {
            if (!CanInspect(handler))
                return true;
            Player& player = *handler->GetPlayer();
            WorldMode const mode = RpsCollection::ResolveWorldMode(player);
            if (mode == WorldMode::Legacy)
            {
                handler->SendSysMessage("Эта команда требует серверной коллекции.");
                return true;
            }

            uint64 const owner = player.GetGUID().GetCounter();
            auto const context = sRoleplayPhaseMgr.GetPlayerContext(owner, player.GetMapId());
            auto const* item = Decor::Lookup(id);
            if (item && item->SpawnGuid)
            {
                if (!OwnSpawn(player, *item))
                    handler->SendSysMessage("Укажите ID своего размещения.");
                else if (action != PersonalAction::ToDecor)
                {
                    if (!ExplainSpawnGroup(handler, item->SpawnGuid, true))
                        handler->PSendSysMessage("Это постоянный GO. Чтобы снова работать с декором, введите .gdecor fromgo %llu.", item->SpawnGuid);
                }
                else if (!revision || item->Revision != revision)
                    handler->PSendSysMessage("Ревизия устарела. Сверьте .gdecor info %llu.", id);
                else if (group)
                    return ImportGroup(handler, item->SpawnGuid, id, revision);
                else
                    return ImportSpawn(handler, item->SpawnGuid, id, revision);
                return true;
            }
            if (!item || !Visible(player, *item, context) || !RpsWorldDecor::Selectable(player, *item)
                || !(player.GetExactDist(item->X, item->Y, item->Z) <= MaxRadius)
                || !Render::VisibleTo(player, *item))
            {
                handler->SendSysMessage("Укажите ID видимого размещения в радиусе 100 м. Список — .gdecor near 100.");
                return true;
            }

            // The same scope as info applies even to a rejected request. Never disclose a hidden row's revision.
            auto const children = Decor::Children(id);
            bool const linked = item->ParentId || !children.empty();
            bool const convert = action == PersonalAction::ToGo || action == PersonalAction::ToDecor;
            Line status(handler);
            status.Add(Trinity::StringFormat("ID {} • текущая ревизия {} • {}", id, item->Revision, Source(*item)));
            if (linked)
                status.Add(Trinity::StringFormat("Опора {}. Прикреплено {}.", item->ParentId ? std::to_string(item->ParentId) : "нет", children.size()));
            if (handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS))
                status.Link("info", "Инфо", id);
            status.Send();

            if (item->Owner != owner)
                handler->SendSysMessage("Изменить размещение может только тот персонаж, который его поставил.");
            else if (item->Unmanaged)
                handler->SendSysMessage("У размещения нет экземпляра коллекции. Изменения заблокированы.");
            else if (CollectionDenied(handler, mode))
                return true;
            else if (!convert && (mode != WorldMode::Personal || item->Service))
                handler->SendSysMessage("Возврат и перенос к ногам доступны только для своих личных предметов в режиме .gm off.");
            else if (mode != (item->Service ? WorldMode::Service : WorldMode::Personal) || !Decor::CanUsePlacement(player, *item))
                ExplainSource(handler, *item, mode);
            else if (convert && !RpsCollection::CanConvert(player))
                handler->SendSysMessage("Для смены формы предмета нужно право 3115.");
            else if (action == PersonalAction::ToGo && !RpsCollection::ConversionEnabled())
                handler->SendSysMessage("Создание GO из декора отключено.");
            else if (!Decor::Writable())
                handler->SendSysMessage("Сейчас нельзя изменять размещения. Обратитесь к администратору.");
            else if (Decor::Pending(id))
                handler->SendSysMessage("Дождитесь сохранения предыдущего изменения и снова проверьте ревизию.");
            else if (!revision || item->Revision != revision)
                handler->PSendSysMessage("Сверьте .gdecor info %llu. Текущая ревизия %llu.", id, item->Revision);
            else if (group && (!linked || action != PersonalAction::ToGo || item->GameObjectEntry))
                handler->SendSysMessage("Укажите участника группы декора для перевода в GO. Для группы GO используйте .gdecor fromgo <GUID> group.");
            else if (linked && !group && (action != PersonalAction::Return || item->GameObjectEntry || !Decor::CanDetach(*item)))
                ExplainLinks(handler, *item, children, action == PersonalAction::ToGo);
            else if (!RpsWorldDecor::SessionId(player) || !RpsWorldDecor::CanEdit(player, player.GetPosition()))
                handler->SendSysMessage("На доступном участке открытого мира включите .worldsettings.");
            else if (!OwnPlacement(player, *item, context))
                handler->SendSysMessage("Проверьте границы участка, фазу и набор слоёв. Нужен тот же участок, что у размещения.");
            else if (RpsWorldDecor::Editing(player))
                handler->SendSysMessage("Закройте редактор через /nnplot off и оставьте .worldsettings включённым.");
            else if (convert && bool(item->GameObjectEntry) == (action == PersonalAction::ToGo))
                handler->SendSysMessage("Предмет уже в указанной форме.");
            else if (action == PersonalAction::Bring && !item->GameObjectEntry)
                handler->SendSysMessage("Перенос к ногам доступен для GO. Перемещайте декор в редакторе /nnplot.");
            else if (action != PersonalAction::Bring && !InFormCatalog(*item))
                handler->SendSysMessage("Модель недоступна в каталоге смены формы и возврата. Предмет останется на месте.");
            else if ((convert || (action == PersonalAction::Return && item->GameObjectEntry)) && !ExplainPair(handler, *item, false))
                return true;
            else if (action == PersonalAction::ToGo)
            {
                // Both bridge operations handle their own throttle and completion messages.
                std::string error;
                bool const queued = group ? DecorGroup::Export(player, id, revision, error) : Spawn::Export(player, id, revision, error);
                if (!queued)
                    handler->SendSysMessage(error.empty() ? "Не удалось начать преобразование декора в GO." : error);
            }
            else if (!player.GetSession()->CheckHousingDecorThrottle())
                handler->SendSysMessage("Слишком много действий с декором. Повторите через секунду.");
            else
            {
                auto done = PersonalCompletion(player, action, linked);
                bool queued;
                if (action == PersonalAction::ToDecor)
                    queued = Decor::Convert(owner, id, revision, false, std::move(done)); // Legacy, unbound GO only.
                else if (action == PersonalAction::Return)
                {
                    if (!CheckPlacementRemoval(player, *item, context, linked))
                    {
                        handler->SendSysMessage("Проверьте доступ, видимость и границы участка для всех затронутых предметов. Дождитесь окончания других операций.");
                        return true;
                    }
                    queued = Decor::Remove(owner, id, revision, std::move(done));
                }
                else
                {
                    Decor::Record next = *item;
                    next.X = player.GetPositionX();
                    next.Y = player.GetPositionY();
                    next.Z = player.GetPositionZ();
                    queued = player.GetMap()->IsGridLoaded(next.X, next.Y) && Decor::Move(owner, next, std::move(done));
                }
                if (!queued)
                    handler->SendSysMessage(convert
                        ? "Смена формы недоступна. Проверьте совместимость модели, масштаб и лимит размещений."
                        : "Не удалось начать изменение. Проверьте размещение через .gdecor info.");
            }
            return true;
        }

        static bool HandleDecorConvert(ChatHandler* handler, uint64 id, std::string_view form, uint64 revision, Optional<std::string_view> scope)
        {
            if ((scope && *scope != "group") || (form != "go" && form != "decor"))
                return false;
            return ChangePersonalPlacement(handler, id, revision, form == "go" ? PersonalAction::ToGo : PersonalAction::ToDecor,
                scope.has_value());
        }

        static bool HandleDecorReturn(ChatHandler* handler, uint64 id, uint64 revision)
        {
            return ChangePersonalPlacement(handler, id, revision, PersonalAction::Return);
        }

        static bool HandleDecorBring(ChatHandler* handler, uint64 id, uint64 revision)
        {
            return ChangePersonalPlacement(handler, id, revision, PersonalAction::Bring);
        }

        // A model lookup is not an ownership transfer or a conversion. In particular
        // a door, note, or scripted GO can never be replaced by a decorative mesh.
        static bool HandleDecorMatch(ChatHandler* handler, uint32 goEntry)
        {
            if (!CanInspect(handler))
                return true;
            auto const* object = sObjectMgr->GetGameObjectTemplate(goEntry);
            if (!object)
            {
                handler->SendSysMessage("Шаблон GO не найден. Укажите entry объекта из .gobject target, а не GUID спавна.");
                return true;
            }
            auto const* display = sGameObjectDisplayInfoStore.LookupEntry(object->displayId);
            if (!display || display->FileDataID <= 0 || display->AlternateDisplayType
                || display->ClientCreatureDisplayInfoID || display->ClientItemID)
            {
                handler->SendSysMessage("Модель неоднозначна. Для GO из коллекции используйте .worldsettings и «Переместить».");
                return true;
            }
            auto const candidates = RpsWorldDecor::Plot::ModelsForFile(display->FileDataID);
            Actions const actions(handler);
            Line line(handler);
            line.Add(Trinity::StringFormat("GO entry {} «{}»", goEntry, GoName(handler, *object)));
            line.Add(Trinity::StringFormat("Тип {} • displayId {} • FileDataID {}", uint32(object->type), object->displayId, display->FileDataID));
            line.Send();
            if (RpsCollection::Enabled())
            {
                auto const pair = RpsCollection::World::FindPair(0, goEntry, 0);
                if (pair.Enabled)
                    handler->PSendSysMessage("Пара личной коллекции — декор %u, версия %u.", pair.Decor, pair.Version);
                else
                    handler->SendSysMessage("Для личной коллекции нет подтверждённой пары. Служебные модели проверяются отдельно.");
                if (actions.Mode == WorldMode::Service && SpawnPermission(handler, actions.Mode, false))
                    handler->SendSysMessage("Для замены своего GO декором укажите GUID спавна из .gobject target в команде .gdecor fromgo <GUID>.");
            }
            handler->PSendSysMessage("Моделей в каталоге декора — %u. Исходный объект и запасы не изменены.", uint32(candidates.size()));
            uint32 shown = 0;
            for (uint32 id : candidates)
            {
                auto const* model = sHouseDecorStore.LookupEntry(id);
                if (!model)
                    continue;
                line.Add(Trinity::StringFormat("Декор entry {} «{}»", id, DecorName(handler, id)));
                line.Add(model->ModelType == HOUSING_DECOR_MODEL_TYPE_WMO ? "WMO" : "M2");
                line.Add(model->GameObjectID > 0 && uint32(model->GameObjectID) == goEntry
                    ? "Шаблон указан в HouseDecor." : "Совпадает файл модели.");
                actions.ModelLinks(line, id);
                line.Send();
                if (++shown == 10 && candidates.size() > shown)
                {
                    handler->SendSysMessage("Показаны первые 10 вариантов.");
                    break;
                }
            }

            // File-backed service models are outside the normal housing catalog.
            if (actions.Mode == WorldMode::Service && uint32(display->FileDataID) < Models::FileBase)
            {
                uint32 const entry = Models::FileBase + uint32(display->FileDataID);
                if (Models::IsModel(entry))
                {
                    line.Add(Trinity::StringFormat("Служебный декор entry {} «{}»", entry, DecorName(handler, entry)));
                    actions.ModelLinks(line, entry);
                    line.Send();
                    if (actions.Build && !actions.Ready)
                        handler->PSendSysMessage("Для установки включите .worldsettings, закройте /nnplot off и введите .gdecor add %u.", entry);
                }
                else
                    handler->SendSysMessage("В служебном каталоге нет доступной модели с этим FileDataID.");
            }
            if (actions.Mode == WorldMode::Personal && !candidates.empty())
                handler->SendSysMessage("Для установки нужна свободная копия на складе Battle.net. В редакторе используйте /nnplot.");
            return true;
        }

        static bool HandleDecorStock(ChatHandler* handler, Optional<uint32> entry, Optional<uint32> page)
        {
            if (!CanInspect(handler))
                return true;

            Player const& player = *handler->GetPlayer();
            WorldMode const mode = RpsCollection::ResolveWorldMode(player);
            if (CollectionDenied(handler, mode))
                return true;
            if (mode != WorldMode::Legacy && (!RpsWorldDecor::EnabledForWorld() || !Decor::Writable()))
            {
                handler->SendSysMessage("Склад недоступен. Администратору нужно проверить журнал housing и настройки мирового декора.");
                return true;
            }
            Actions const actions(handler, false);
            Line line(handler);
            if (mode == WorldMode::Service)
            {
                handler->SendSysMessage("Служебный каталог. Личные вещи не расходуются. Для склада Battle.net введите .gm off.");
                uint32 const id = entry.value_or(0);
                if (!id)
                    handler->SendSysMessage(".gdecor stock <entry> — проверить модель. .gdecor match <entry GO> — поиск по файлу.");
                else if (page.value_or(1) != 1)
                    handler->SendSysMessage("Для проверки одной служебной модели используйте первую страницу.");
                else if (auto const* model = Models::Lookup(id); model && Render::Supports(id))
                {
                    line.Add(Trinity::StringFormat("Служебный декор entry {} «{}»", id, DecorName(handler, id)));
                    line.Add(Trinity::StringFormat("FileDataID {} • GO в HouseDecor {}", model->ModelFileDataID, model->GameObjectID));
                    actions.ModelLinks(line, id);
                    line.Send();
                    if (!actions.Build)
                        handler->SendSysMessage("Установка командой требует прав ГМ и 3112.");
                    else if (!actions.Ready)
                        handler->SendSysMessage("Для установки включите .worldsettings и закройте редактор через /nnplot off.");
                    else if (!actions.CanAdd(id))
                        handler->SendSysMessage("Модель недоступна для установки на участке.");
                }
                else
                    handler->SendSysMessage("Модель не найдена в служебном каталоге или не поддерживается редактором.");
                return true;
            }

            auto items = mode == WorldMode::Legacy ? Decor::Stored(player.GetGUID().GetCounter()) : Decor::AccountStock(player);
            if (uint32 filter = entry.value_or(0))
                std::erase_if(items, [filter](auto const& item) { return item.Entry != filter; });
            if (items.empty())
            {
                handler->SendSysMessage(mode == WorldMode::Legacy
                    ? "На вашем складе нет подходящих окрашенных копий."
                    : "На складе Battle.net нет свободных экземпляров по этому запросу.");
                return true;
            }

            constexpr size_t PageSize = 20;
            uint32 const number = page.value_or(1);
            size_t const pages = 1 + (items.size() - 1) / PageSize;
            if (!number || number > pages)
            {
                handler->PSendSysMessage("Укажите номер страницы от 1 до %u.", uint32(pages));
                return true;
            }
            std::sort(items.begin(), items.end(), [](auto const& a, auto const& b)
            {
                return a.Entry == b.Entry ? a.Id < b.Id : a.Entry < b.Entry;
            });
            size_t const start = size_t(number - 1) * PageSize;
            size_t const end = std::min(start + PageSize, items.size());
            handler->PSendSysMessage(mode == WorldMode::Legacy
                ? "Окрашенных копий на вашем складе по запросу — %u. Страница %u из %u."
                : "На складе Battle.net по запросу %u шт. Страница %u из %u.",
                uint32(items.size()), number, uint32(pages));
            for (size_t i = start; i < end; ++i)
            {
                auto const& item = items[i];
                line.Add(Trinity::StringFormat("ID склада {} • entry {}", item.Id, item.Entry));
                line.Add(Trinity::StringFormat("«{}»", DecorName(handler, item.Entry)));
                line.Add(Trinity::StringFormat("Красители {} / {} / {}", item.Colors[0], item.Colors[1], item.Colors[2]));
                if (mode != WorldMode::Legacy && !RpsWorldDecor::Plot::InCatalog(item.Entry))
                    line.Add("Нет в каталоге установки.");
                else if (actions.CanAdd(item.Entry, item.Id))
                    line.Link("add", "Поставить", item.Entry, item.Id);
                // Workshop reads per-copy grants over the addon command channel only.
                if (item.CanTrade && !handler->IsHumanReadable())
                    line.Link("trade", "Передать", item.Entry, item.Id);
                line.Send();
            }
            if (number > 1)
                line.Link("stock", "Назад", entry.value_or(0), number - 1);
            if (number < pages)
                line.Link("stock", "Далее", entry.value_or(0), number + 1);
            line.Send();
            if (!actions.Build)
                handler->SendSysMessage("Установка командой требует прав ГМ и 3112. Для работы со складом на участке откройте /nnplot.");
            else if (!actions.Ready)
                handler->SendSysMessage("Для установки командой включите .worldsettings и закройте редактор через /nnplot off.");
            return true;
        }

        static bool HandleDecorNear(ChatHandler* handler, Optional<uint32> radius)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;
            if ((RpsCollection::Enabled() && !RpsCollection::IsWorldThread()) || !Decor::Ready())
            {
                handler->SendSysMessage("Мировой декор недоступен.");
                return true;
            }
            uint32 range = radius.value_or(15);
            if (!range || range > MaxRadius)
            {
                handler->PSendSysMessage("Укажите радиус от 1 до %u.", MaxRadius);
                return true;
            }

            auto context = sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());
            std::vector<std::pair<float, uint64>> results;
            for (uint64 id : Decor::Nearby(player->GetMapId(), player->GetPositionX(), player->GetPositionY(), float(range)))
            {
                auto const* item = Decor::Lookup(id);
                if (!item || !Visible(*player, *item, context) || !RpsWorldDecor::Selectable(*player, *item))
                    continue;
                float distance = player->GetExactDist(item->X, item->Y, item->Z);
                if (distance <= float(range) && (!RpsCollection::Enabled() || Render::VisibleTo(*player, *item)))
                    results.emplace_back(distance, id);
            }

            size_t count = std::min<size_t>(20, results.size());
            std::partial_sort(results.begin(), results.begin() + count, results.end());
            handler->PSendSysMessage("Мировой декор в радиусе %u м. Показано %u из %u.", range, uint32(count), uint32(results.size()));
            Actions const actions(handler);
            Line line(handler);
            for (size_t i = 0; i < count; ++i)
            {
                auto [distance, id] = results[i];
                auto const& item = *Decor::Lookup(id);
                Summary(line, item, distance);
                line.Add("Слои " + RoleplayLayer::Format(item.Layers));
                bool linked = false;
                if (!item.GameObjectEntry && Decor::GroupingEnabled() && item.Owner == player->GetGUID().GetCounter())
                {
                    auto const children = Decor::Children(id);
                    linked = item.ParentId || !children.empty();
                    if (linked)
                        line.Add(Trinity::StringFormat("Опора {} • прикреплено {}", item.ParentId, children.size()));
                }
                PlacementLinks(line, actions, item, context, linked, false);
                line.Send();
            }
            return true;
        }

        // A GM can work without a plot. Bind one short-lived preview to the character login.
        struct TransferPreview
        {
            uint32 Login;
            uint64 Id, Owner, Revision, Recipient, Parent;
            uint32 RecipientAccount;
            uint32 Map;
            uint64 Phase;
            uint32 Layers, ViewerLayers;
            std::string RecipientName;
            std::vector<uint64> Children;
            bool operator==(TransferPreview const&) const = default;
        };

        static bool HandleDecorTransfer(ChatHandler* handler, uint64 id, uint64 recipient, Optional<std::string> confirmation)
        {
            Player* player = handler->GetPlayer();
            if (!player || !handler->GetSession() || handler->GetSession()->GetSecurity() < SEC_GAMEMASTER
                || !handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_TRANSFER))
                return false;
            if (RpsCollection::Enabled())
            {
                handler->SendSysMessage("Передача мирового декора через .gdecor transfer отключена для серверной коллекции.");
                return true;
            }

            static std::unordered_map<uint64, std::pair<TimePoint, TransferPreview>> previews;
            auto const now = GameTime::Now();
            std::erase_if(previews, [now](auto const& entry) { return entry.second.first <= now; });
            uint64 const actor = player->GetGUID().GetCounter();
            auto preview = previews.extract(actor);
            if (!RpsWorldDecor::EnabledForWorld() || !Decor::Writable())
            {
                handler->SendSysMessage("Передача отключена. Проверьте инициализацию мирового редактора в журнале housing.");
                return true;
            }
            auto context = sRoleplayPhaseMgr.GetPlayerContext(actor, player->GetMapId());
            auto const* item = Decor::Ready() ? Decor::Lookup(id) : nullptr;
            if (!item || !Visible(*player, *item, context) || player->GetExactDist(item->X, item->Y, item->Z) > MaxRadius)
            {
                handler->PSendSysMessage("Декор не найден в ваших слоях в радиусе %u м. Проверьте .gdecor near %u.", MaxRadius, MaxRadius);
                return true;
            }
            auto const* target = recipient && recipient <= ObjectGuid::GetMaxCounter(HighGuid::Player)
                ? sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(recipient)) : nullptr;
            if (!target || target->IsDeleted)
            {
                handler->SendSysMessage("Укажите GUID существующего персонажа.");
                return true;
            }
            if (item->Owner == recipient)
            {
                handler->SendSysMessage("Этот персонаж уже владеет предметом.");
                return true;
            }
            if (Decor::Pending(id))
            {
                handler->SendSysMessage("Дождитесь сохранения декора и заново проверьте передачу.");
                return true;
            }
            TransferPreview current{ player->GetInGameTime(), id, item->Owner, item->Revision, recipient,
                item->ParentId, target->AccountId, item->Map, item->Phase, item->Layers, context.LayerMask,
                target->Name, Decor::Children(id) };
            std::ranges::sort(current.Children);
            if (!Decor::GroupingEnabled() && (current.Parent || !current.Children.empty()))
            {
                handler->SendSysMessage("Передача связанного предмета недоступна, пока группировка выключена.");
                return true;
            }
            if (confirmation != "confirm")
            {
                if (current.Parent || !current.Children.empty())
                {
                    handler->PSendSysMessage("Передаётся один предмет. Опора — %s. Прикреплено напрямую — %u.",
                        current.Parent ? std::to_string(current.Parent) : "нет", uint32(current.Children.size()));
                    handler->SendSysMessage("Связи будут сняты. Все предметы останутся на месте.");
                }
                handler->PSendSysMessage("Передать ID %llu от GUID %llu персонажу %s?", id, item->Owner, target->Name.c_str());
                handler->PSendSysMessage("Подтвердите за 60 с — .gdecor transfer %llu %llu confirm", id, recipient);
                previews.emplace(actor, std::make_pair(now + std::chrono::seconds(60), std::move(current)));
                return true;
            }
            if (!preview || preview.mapped().second != current)
            {
                handler->PSendSysMessage("Данные устарели. Повторите .gdecor transfer %llu %llu", id, recipient);
                return true;
            }

            uint64 const previous = item->Owner;
            ObjectGuid const gm = player->GetGUID();
            if (!Decor::Transfer(previous, recipient, id, item->Revision,
                [gm, login = current.Login, previous, recipient, id](bool committed, Decor::Record const&)
                {
                    TC_LOG_INFO("commands.gm", "World decor transfer: gm={} id={} from={} to={} committed={}",
                        gm.ToString(), id, previous, recipient, committed);
                    if (committed)
                    {
                        if (!Decor::GroupingEnabled())
                            Render::Refresh(id);
                        RpsWorldDecor::InvalidateOwner(previous);
                        RpsWorldDecor::InvalidateOwner(recipient);
                        for (uint64 guid : {previous, recipient})
                            if (Player* owner = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid)); owner && owner->GetSession())
                                ChatHandler(owner->GetSession()).PSendSysMessage(guid == recipient
                                    ? "ГМ передал вам мировой декор ID %llu."
                                    : "ГМ передал ваш мировой декор ID %llu другому персонажу.", id);
                    }
                    if (Player* staff = ObjectAccessor::FindConnectedPlayer(gm); staff && staff->GetSession() && staff->GetInGameTime() == login)
                        ChatHandler(staff->GetSession()).PSendSysMessage(committed
                            ? "Декор ID %llu передан персонажу GUID %llu."
                            : "Передача ID %llu персонажу GUID %llu не подтверждена.", id, recipient);
                }))
                handler->SendSysMessage("Передача недоступна. Проверьте декор через .gdecor near и лимит предметов у получателя.");
            else
                handler->SendSysMessage("Передача декора отправлена на сохранение.");
            return true;
        }

        static bool HandleWorldSettings(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;

            // Closing a plot also mutates the WORLD session and offer cache.
            if (RpsCollection::Enabled() && !RpsCollection::IsWorldThread())
            {
                handler->SendSysMessage("Сейчас нельзя переключить настройку мира. Повторите команду в игровом чате.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (!sGameObjectSettingsMgr.AllowModeToggle(player->GetGUID().GetCounter(), GameTime::Now()))
            {
                handler->SendSysMessage("Режим настройки мира можно переключать не чаще раза в 2 секунды.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            bool const enable = !GameObjectSettingsAdapter::IsModeActive(player);
            if (enable && CollectionDenied(handler, RpsCollection::ResolveWorldMode(*player)))
                return true;
            GameObjectSettingsAdapter::SetModeActive(player, enable);

            // The aura is refused on a dead player; a missing spell is reported once at startup.
            if (enable && !GameObjectSettingsAdapter::IsModeActive(player))
            {
                handler->SendSysMessage("Режим настройки мира сейчас недоступен.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            handler->SendSysMessage(enable
                ? "Режим настройки мира включён. Кликните правой кнопкой по своему объекту."
                : "Режим настройки мира выключен.");
            return true;
        }
    };
}

void AddSC_NobleNextWorldDecorBuild();

void AddSC_NobleNextWorldSettingsCommands()
{
    new RoleplayCore::NobleNext::WorldSettingsCommands();
    AddSC_NobleNextWorldDecorBuild();
}
