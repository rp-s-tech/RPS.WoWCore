#include "noble_next_gobblueprint_decor.h"
#include "noble_next_gobblueprint_go_snapshot.h"
#include "noble_next_gobblueprint_parse.h"
#include "noble_next_gobblueprint_report.h"
#include "../WorldSettings/WorldDecorCommandLinks.h"
#include "Chat.h"
#include "ChatPackets.h"
#include "Config.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "Random.h"
#include "RBAC.h"
#include "RoleplayCollectionBlueprint.h"
#include "RoleplayCollectionBlueprintModels.h"
#include "RoleplayCollectionBlueprintSnapshot.h"
#include "RoleplayCollectionBlueprintStorage.h"
#include "RoleplayCollectionBlueprintTickets.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayWorldDecor.h"
#include "StringFormat.h"
#include "WorldSession.h"
#include <algorithm>
#include <chrono>
#include <unordered_set>
#include <utility>

namespace RoleplayCore::NobleNext::DecorBlueprint
{
    namespace
    {
        namespace BP = RpsCollection::Blueprint;
        using Rows = std::vector<RpsWorldDecor::Store::Record>;
        using Parts = std::vector<BP::Part>;

        struct Preview
        {
            BP::Context Scope;
            Request Command;
            Rows SourceRows;
            Parts Layout;
            std::vector<uint64> Keys;
        };

        // WORLD only. A second request cannot race an asynchronous Read,
        // replace its preview out of order or confirm a write twice.
        BP::Tickets<Preview> Tickets;
        std::unordered_set<uint64> InFlight;

        uint64 Now()
        {
            using namespace std::chrono;
            return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        }

        bool Writes(Verb action)
        {
            return action != Verb::Tree && action != Verb::Check && action != Verb::List;
        }

        Player* Finish(BP::Context const& scope, bool write = false)
        {
            InFlight.erase(scope.Actor);
            Player* player = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(scope.Actor));
            if (!player || !player->GetSession() || player->GetSession()->PlayerLogout())
                return nullptr;
            std::string error;
            BP::Context current{};
            if (!BP::Resolve(*player, write, current, error) || current != scope)
                return nullptr;
            return player;
        }

        bool Queued(ChatHandler* handler, uint64 actor, bool ok)
        {
            if (ok)
                InFlight.insert(actor);
            else
                handler->SendSysMessage("Запрос отклонён. Проверьте доступность хранилища и параметры шаблона.");
            return true;
        }

        bool Snapshot(Player& player, Request const& request, Rows& rows, std::string& error)
        {
            if (request.Kind == Source::Go)
            {
                if (player.GetSession()->GetSecurity() < SEC_GAMEMASTER || !RpsCollection::CanConvert(player)
                    || (player.IsGameMaster() && !RpsCollection::CanEditPermanentGo(player)))
                {
                    error = "Для GO нужен ГМ уровня 2 или выше с правом конвертации. В служебном режиме также нужны права на библиотеку и правку GO.";
                    return false;
                }
                return SnapshotGo(player, request.Id, rows, error);
            }
            return request.Kind == Source::Decor && BP::Snapshot(player, request.Id, false, rows, error);
        }

        bool SameSource(Rows const& expected, Rows const& live)
        {
            // Moving a child need not change the root revision. A permanent
            // GO can also move while its decor revision remains frozen.
            return std::ranges::equal(expected, live, [](auto const& a, auto const& b)
            {
                return a.Id == b.Id && a.Entry == b.Entry && a.Revision == b.Revision && a.ParentId == b.ParentId
                    && a.SpawnGuid == b.SpawnGuid && a.GameObjectEntry == b.GameObjectEntry && a.Dyes == b.Dyes
                    && a.X == b.X && a.Y == b.Y && a.Z == b.Z && a.Scale == b.Scale
                    && a.RotX == b.RotX && a.RotY == b.RotY && a.RotZ == b.RotZ && a.RotW == b.RotW;
            });
        }

        void Stage(ChatHandler* handler, Preview pending)
        {
            auto const& request = pending.Command;
            char const* action = request.Action == Verb::Spawn ? "spawn" : request.Action == Verb::Copy ? "copy"
                : request.Action == Verb::Store ? "store" : "erase";
            char const* kind = request.Kind == Source::Plan ? "plan" : request.Kind == Source::Go ? "go" : "decor";
            uint64 token = (uint64(rand32()) << 32) | rand32();
            if (!token)
                return;
            auto const& scope = pending.Scope;
            Player* player = handler->GetPlayer();
            std::string body = Trinity::StringFormat("8|{}|{}|{}|{}|{}", scope.Serial, token, action, kind, request.Id);
            WorldPackets::Chat::Chat packet;
            packet.Initialize(CHAT_MSG_WHISPER, LANG_ADDON, player, player, body, 0, "", DEFAULT_LOCALE, "NN_WPLOT");
            Tickets.Put(scope.Actor, token, Now(), std::move(pending));
            player->SendDirectMessage(packet.Write());
            handler->PSendSysMessage("Подтверждение в течение 60 секунд — .gdecor bp confirm %llu", token);
        }

        void Inspect(ChatHandler* handler, Preview pending)
        {
            Request const& request = pending.Command;
            auto const& scope = pending.Scope;
            auto const& parts = pending.Layout;
            Player& player = *handler->GetPlayer();
            std::string error;
            if (request.Action == Verb::Tree)
                return ReportTree(handler, parts, pending.SourceRows);
            if (request.Action == Verb::Erase)
            {
                handler->PSendSysMessage("Удалить только шаблон D%llu? Размещённые группы останутся на месте.", request.Id);
                return Stage(handler, std::move(pending));
            }
            if (request.Action == Verb::Store)
            {
                handler->PSendSysMessage("Корень ID %llu. Предметов — %u. %s", pending.SourceRows.front().Id,
                    uint32(pending.SourceRows.size()), scope.Service ? "Списать всю служебную группу без возврата на склад?"
                        : "Вернуть всю группу на личный склад с сохранением цветов? Для сохранения связей сначала запишите шаблон.");
                return Stage(handler, std::move(pending));
            }
            std::vector<BP::GoIssue> issues;
            if (!BP::CheckModels(parts, scope.Service, error, request.Action == Verb::Check ? &issues : nullptr))
            {
                handler->SendSysMessage(error);
                return;
            }
            auto plan = BP::InventoryPlan(player, parts, scope.Service);
            if (request.Action == Verb::Check)
                ReportCompatibility(handler, parts.size(), issues);
            ReportStock(handler, plan, scope.Service);
            Rows placed;
            if (!BP::Prepare(player, scope, parts, placed, error))
            {
                handler->SendSysMessage(error);
                return;
            }
            if (!plan || request.Action == Verb::Check)
                return;
            pending.Keys = std::move(plan.Keys);
            handler->PSendSysMessage("Поставить группу у персонажа по направлению взгляда? Предметов — %u. %s",
                uint32(parts.size()), scope.Service ? "Служебное размещение." : "Со склада будут взяты указанные экземпляры.");
            Stage(handler, std::move(pending));
        }

        bool Confirm(ChatHandler* handler, BP::Context const& scope, uint64 token)
        {
            auto pending = Tickets.Take(scope.Actor, token, Now());
            if (!pending || pending->Scope != scope)
            {
                handler->SendSysMessage("Код уже использован, устарел или участок изменился. Запросите проверку заново.");
                return true;
            }
            Request const& request = pending->Command;
            if (request.Action == Verb::Erase)
                return Queued(handler, scope.Actor, BP::Erase(scope.Bnet, scope.Service, request.Id,
                    [scope](bool ok, BP::Header result)
                    {
                        if (auto* p = Finish(scope))
                            ChatHandler(p->GetSession()).PSendSysMessage(ok ? "Шаблон D%llu удалён." : "Не удалось удалить D%llu.", result.Key);
                    }));
            Player& player = *handler->GetPlayer();
            std::string error;
            Rows live;
            if (request.Kind != Source::Plan && (!Snapshot(player, request, live, error)
                || !SameSource(pending->SourceRows, live)))
            {
                handler->SendSysMessage(error.empty() ? "Состав или положение группы изменились. Проверьте ещё раз." : error);
                return true;
            }
            bool const removing = request.Action == Verb::Store;
            auto done = [scope, removing, count = uint32(removing ? live.size() : pending->Layout.size())]
                (bool ok, RpsWorldDecor::Store::Record const& root)
            {
                TC_LOG_INFO("housing", "RPS decor blueprint {} owner={} root={} count={} service={} committed={}",
                    removing ? "store" : "place", scope.Actor, root.Id, count, scope.Service, ok);
                if (Player* current = Finish(scope))
                {
                    ChatHandler chat(current->GetSession());
                    if (!ok)
                    {
                        chat.SendSysMessage("Запись группы не подтверждена. Проверьте участок и склад перед повтором.");
                        return;
                    }
                    RpsWorldDecor::RefreshStorage(*current);
                    if (removing)
                        chat.PSendSysMessage(scope.Service ? "Служебная группа списана. Предметов — %u."
                            : "Группа возвращена на личный склад. Предметов — %u.", count);
                    else
                        chat.PSendSysMessage("Группа установлена. Корень ID %llu, предметов — %u. Проверка — .gdecor bp tree decor %llu %s",
                            root.Id, count, root.Id, DecorActionLink("tools", "Группа", root.Id, root.Revision));
                }
            };
            bool const ok = removing ? BP::ReturnGroup(player, scope, token, live, done, error)
                : BP::Place(player, scope, token, request.Kind == Source::Plan ? request.Id : 0,
                    pending->Layout, pending->Keys, done, error);
            if (ok)
                InFlight.insert(scope.Actor);
            else
                handler->SendSysMessage(error);
            return true;
        }
    }

    bool Configured() { return sConfigMgr->GetBoolDefault("Roleplay.GobBlueprint.Decor.Enable", false, true); }
    bool Enabled() { return BP::Enabled(); }

    void Update()
    {
        if (!RpsCollection::IsWorldThread())
            return;
        BP::Update();
        Tickets.Expire(Now());
    }

    bool Execute(ChatHandler* handler, std::string_view args)
    {
        auto* player = handler->GetPlayer();
        if (!player || !handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS))
            return false;
        auto parsed = Parse(args);
        if (!parsed)
        {
            handler->SendSysMessage(".gdecor bp list | save | tree | check | copy | store | spawn | erase | confirm. Справка — .gdecor help bp.");
            return true;
        }
        auto const& request = *parsed;
        BP::Context scope{};
        std::string error;
        if (!BP::Resolve(*player, Writes(request.Action), scope, error))
        {
            handler->SendSysMessage(error);
            return true;
        }
        if (InFlight.contains(scope.Actor) || !player->GetSession()->CheckHousingDecorThrottle())
        {
            handler->SendSysMessage("Дождитесь завершения операции и повторите через секунду.");
            return true;
        }
        if (request.Action == Verb::Confirm)
            return Confirm(handler, scope, request.Id);
        if (Writes(request.Action))
            Tickets.Drop(scope.Actor);
        if (request.Action == Verb::List)
            return Queued(handler, scope.Actor, BP::List(scope.Bnet, scope.Service,
                [scope, page = request.Id](bool ok, std::vector<BP::Header> rows)
                {
                    if (Player* current = Finish(scope))
                    {
                        ChatHandler chat(current->GetSession());
                        if (!ok || rows.empty())
                        {
                            chat.SendSysMessage(ok ? "На этой странице нет шаблонов." : "Не удалось получить шаблоны.");
                            return;
                        }
                        chat.PSendSysMessage("%s шаблоны, страница %llu.", scope.Service ? "Служебные" : "Личные", page);
                        for (auto const& row : rows)
                            chat.PSendSysMessage("D%llu — %s. Предметов — %u. %s", row.Key, row.Name, row.Count,
                                DecorActionLink("layout", "Открыть", row.Key));
                    }
                }, uint32(request.Id)));
        if (request.Kind == Source::Plan)
            return Queued(handler, scope.Actor, BP::Read(scope.Bnet, scope.Service, request.Id,
                [scope, request](bool ok, BP::Header header, Parts parts)
                {
                    if (Player* current = Finish(scope, Writes(request.Action)))
                    {
                        ChatHandler chat(current->GetSession());
                        if (!ok || header.Key != request.Id)
                        {
                            chat.SendSysMessage("Шаблон недоступен. Проверьте ключ и текущую коллекцию.");
                            return;
                        }
                        chat.PSendSysMessage("D%llu — %s. Предметов — %u.", header.Key, header.Name, header.Count);
                        Inspect(&chat, { scope, request, {}, std::move(parts), {} });
                    }
                }));
        Rows rows;
        Parts parts;
        if (!Snapshot(*player, request, rows, error) || (request.Action != Verb::Store && !BP::Capture(rows, parts)))
        {
            handler->SendSysMessage(error.empty() ? "Не удалось сохранить геометрию группы." : error);
            return true;
        }
        if (request.Action == Verb::Save)
        {
            if (!BP::ValidName(request.Name))
            {
                handler->SendSysMessage("Укажите название от 1 до 64 символов без символов управления и вертикальной черты.");
                return true;
            }
            return Queued(handler, scope.Actor, BP::Save(scope.Bnet, scope.Service, request.Name, parts,
                [scope](bool ok, BP::Header header)
                {
                    if (Player* current = Finish(scope))
                    {
                        ChatHandler chat(current->GetSession());
                        if (!ok)
                            chat.SendSysMessage("Шаблон не сохранён. Проверьте имя и журнал housing.");
                        else
                            chat.PSendSysMessage("Сохранён D%llu — %s. Предметов — %u. Проверка — .gdecor bp check plan D%llu %s",
                                header.Key, header.Name, header.Count, header.Key, DecorActionLink("layout", "Открыть", header.Key));
                    }
                }));
        }
        Inspect(handler, { scope, request, std::move(rows), std::move(parts), {} });
        return true;
    }
}
