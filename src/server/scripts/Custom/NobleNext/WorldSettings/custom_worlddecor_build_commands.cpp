#include "AccountMgr.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Config.h"
#include "HousingMgr.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionMode.h"
#include "RoleplayPhaseMgr.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldDecorRender.h"
#include "RoleplayWorldDecorStore.h"
#include "RoleplayWorldModels.h"
#include "ScriptMgr.h"
#include "WorldSession.h"
#include "WorldDecorCommandLinks.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace RoleplayCore::NobleNext::WorldDecorBuild
{
    using namespace Trinity::ChatCommands;
    using RpsCollection::WorldMode;
    namespace Store = RpsWorldDecor::Store;
    namespace Render = RpsWorldDecor::Render;

    class Commands final : public CommandScript
    {
    public:
        Commands() : CommandScript("noble_next_worlddecor_build_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable commands =
            {
                { "gdecor add",       HandleAdd,       rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "gdecor duplicate", HandleDuplicate, rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "gdecor move",      HandleMove,      rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "gdecor turn",      HandleTurn,      rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "gdecor scale",     HandleScale,     rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "gdecor store",     HandleStore,     rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor add",   HandleAdd,   rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor duplicate", HandleDuplicate, rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor move",  HandleMove,  rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor turn",  HandleTurn,  rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor scale", HandleScale, rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
                { "worlddecor store", HandleStore, rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD, Console::No },
            };
            return commands;
        }

    private:
        enum class Action { Add, Move, Turn, Scale, Store };

        static Player* Builder(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            auto const* permission = sAccountMgr->GetRBACPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD);
            if (!permission || permission->GetName() != "Command: worlddecor build")
                handler->SendSysMessage("Право 3112 для строительства декора отсутствует или занято другой командой.");
            else if (!player || !handler->GetSession() || handler->GetSession()->GetSecurity() < SEC_GAMEMASTER
                || !handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDDECOR_BUILD)
                || !handler->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS))
                handler->SendSysMessage("Для строительства нужны права ГМ на настройку мира и работу с декором.");
            else if (RpsCollection::ResolveWorldMode(*player) == WorldMode::Denied)
                handler->SendSysMessage(player->IsGameMaster()
                    ? "Служебная библиотека недоступна. Для работы с личной коллекцией выключите режим ГМ через .gm off."
                    : "Личная коллекция недоступна. Проверьте права и привязку учётной записи Battle.net.");
            else if (!sConfigMgr->GetBoolDefault("Roleplay.WorldDecor.Commands.Enable", true, true)
                || !RpsWorldDecor::EnabledForWorld() || !Store::Writable())
                handler->SendSysMessage("Команды строительства мирового декора отключены или хранилище недоступно.");
            else if (RpsWorldDecor::Editing(*player))
                handler->SendSysMessage("Закройте редактор через /nnplot off и оставьте .worldsettings включённым.");
            else if (!RpsWorldDecor::SessionId(*player) || !RpsWorldDecor::CanEdit(*player, player->GetPosition()))
                handler->SendSysMessage("Включите .worldsettings на доступном участке открытого мира вне боя и транспорта.");
            else if (!handler->GetSession()->CheckHousingDecorThrottle())
                handler->SendSysMessage("Слишком много действий с декором. Повторите через секунду.");
            else
                return player;
            return nullptr;
        }

        // Check the original mesh at its published position. The destination
        // and each transformed child must also stay inside the visible grid.
        static bool InScope(Player const& player, RoleplayLayer::Context context, Store::Record const& row)
        {
            return !row.SpawnGuid && !row.GameObjectEntry && row.Owner == player.GetGUID().GetCounter() && row.Map == player.GetMapId()
                && row.Phase == context.PhaseId && row.Layers == context.LayerMask
                && RpsWorldDecor::CanEdit(player, Position(row.X, row.Y, row.Z))
                && player.GetExactDist(row.X, row.Y, row.Z) <= player.GetMap()->GetVisibilityRange()
                && player.GetMap()->IsGridLoaded(row.X, row.Y);
        }

        static std::string PlacementActions(Player const& player, WorldMode mode, Store::Record const& row)
        {
            std::string info = DecorActionLink("info", "Инфо", row.Id);
            // Both shortcuts request a fresh, undyed copy. The committed placement
            // may have consumed the last one, even if painted copies are available.
            if (mode == WorldMode::Personal && !std::ranges::any_of(Store::AccountStock(player),
                [&](Store::StoredItem const& copy) { return copy.Entry == row.Entry && copy.Colors == RpsWorldDecor::Dyes::Slots{}; }))
                return info + " " + DecorActionLink("stock", "Склад", row.Entry);
            return info + " " + DecorActionLink("add", "Поставить", row.Entry) + " "
                + DecorActionLink("duplicate", "Дубль", row.Id, row.Revision);
        }

        static Store::Callback Completion(Player const& player, Action action, Store::Record const& item, bool linked = false)
        {
            return [actor = player.GetGUID(), serial = RpsWorldDecor::SessionId(player), action, mode = RpsCollection::ResolveWorldMode(player),
                decor = Render::DecorGuid(item.Id, item.Entry), entry = item.Entry, linked](bool committed, Store::Record const& row)
            {
                // Group publication already refreshes the entire branch. Chat
                // commands never acknowledge native editor requests.
                if (committed && !Store::GroupingEnabled())
                    Render::Refresh(row.Id);
                bool const stored = action == Action::Store && committed;
                if (stored || (action == Action::Add && !committed))
                    RpsWorldDecor::ReturnToStorage(actor.GetCounter(), decor, entry, serial);

                Player* current = ObjectAccessor::FindConnectedPlayer(actor);
                if (!current || !current->GetSession() || current->GetSession()->PlayerLogout()
                    || !current->IsInWorld() || current->IsBeingTeleportedFar() || current->GetActivePropertyId())
                    return;
                if (stored || action == Action::Add)
                    RpsWorldDecor::RefreshStorage(*current);
                if (RpsWorldDecor::SessionId(*current) != serial || RpsCollection::ResolveWorldMode(*current) != mode)
                    return;

                ChatHandler chat(current->GetSession());
                if (!committed)
                    chat.SendSysMessage("Изменения декора не сохранены. Проверьте .gdecor near и повторите команду.");
                else if (stored && mode == WorldMode::Service)
                    chat.PSendSysMessage("Служебный декор ID %llu снят и списан.", row.Id);
                else if (stored && mode == WorldMode::Personal)
                    chat.PSendSysMessage("Размещение ID %llu снято. ID вещи на складе Battle.net покажет .gdecor stock %u.", row.Id, entry);
                else if (stored && Store::IsStored(actor.GetCounter(), row.Id, entry))
                    chat.PSendSysMessage("Декор ID %llu убран на склад. Вернуть его можно командой .gdecor add %u %llu.",
                        row.Id, entry, row.Id);
                else if (stored)
                    chat.PSendSysMessage("Декор ID %llu снят. Поставить модель без окраски — .gdecor add %u.", row.Id, entry);
                else
                {
                    chat.PSendSysMessage("Декор ID %llu, модель %u, ревизия %llu. Позиция %.3f %.3f %.3f, масштаб %.3f.",
                        row.Id, entry, row.Revision, row.X, row.Y, row.Z, row.Scale);
                    chat.SendSysMessage(PlacementActions(*current, mode, row));
                }
                if (stored && linked)
                    chat.SendSysMessage(row.ParentId
                        ? "Сняты только связи этого предмета. Остальные предметы остались на месте."
                        : "Группа расформирована. Остальные предметы остались на месте без связей.");
            };
        }

        static bool HandleAdd(ChatHandler* handler, uint32 entry, Optional<uint64> storedId)
        {
            Player* player = Builder(handler);
            if (!player)
                return true;
            return Place(handler, player, entry, storedId, nullptr);
        }

        static bool HandleDuplicate(ChatHandler* handler, uint64 id, uint64 revision)
        {
            Player* player = Builder(handler);
            if (!player)
                return true;
            auto const context = sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());
            auto const* source = Store::Lookup(id);
            if (!source || !InScope(*player, context, *source) || !Store::CanUsePlacement(*player, *source)
                || !Render::VisibleTo(*player, *source))
                handler->SendSysMessage("Выберите свой видимый декор на текущем участке через .gdecor target.");
            else if (Store::Pending(id))
                handler->SendSysMessage("Дождитесь сохранения предыдущего изменения.");
            else if (!revision || source->Revision != revision)
                handler->PSendSysMessage("Ревизия устарела. Проверьте .gdecor info %llu и нажмите [Дубль] в новом сообщении.", id);
            else
                return Place(handler, player, source->Entry, {}, source);
            return true;
        }

        // Always reserve a fresh offer. A duplicate inherits only the model and pose,
        // never the original's identity, dye channels, ownership or attachment tree.
        static bool Place(ChatHandler* handler, Player* player, uint32 entry, Optional<uint64> storedId,
            Store::Record const* source)
        {
            WorldMode const mode = RpsCollection::ResolveWorldMode(*player);
            if (mode == WorldMode::Service && storedId)
            {
                handler->SendSysMessage("В служебном каталоге укажите только entry. Для выбора вещи со склада Battle.net выключите режим ГМ через .gm off.");
                return true;
            }
            if (mode != WorldMode::Service && RpsWorldDecor::Models::IsReserved(entry))
            {
                handler->SendSysMessage("Для установки этой модели нужна служебная библиотека ГМ.");
                return true;
            }
            auto const* model = RpsWorldDecor::Models::Lookup(entry);
            if (!model || !Render::Supports(entry) || (storedId && !*storedId))
            {
                handler->SendSysMessage("Укажите номер модели из каталога мирового декора и, при необходимости, ID со склада.");
                return true;
            }

            Store::Record row;
            row.Owner = player->GetGUID().GetCounter();
            row.GameAccountId = player->GetSession()->GetAccountId();
            row.BnetAccountId = player->GetSession()->GetBattlenetAccountId();
            row.Map = player->GetMapId();
            auto const context = sRoleplayPhaseMgr.GetPlayerContext(row.Owner, row.Map);
            row.Phase = context.PhaseId;
            row.Layers = context.LayerMask;
            row.Entry = entry;
            row.X = player->GetPositionX();
            row.Y = player->GetPositionY();
            row.Z = player->GetPositionZ();
            if (source)
            {
                row.RotX = source->RotX;
                row.RotY = source->RotY;
                row.RotZ = source->RotZ;
                row.RotW = source->RotW;
                row.Scale = source->Scale;
            }
            else
            {
                row.RotZ = std::sin(player->GetOrientation() * 0.5f);
                row.RotW = std::cos(player->GetOrientation() * 0.5f);
                if (std::isfinite(model->InitialScale) && model->InitialScale >= 0.01f)
                    row.Scale = std::min(model->InitialScale, 5.0f);
            }

            ObjectGuid decor;
            if (!InScope(*player, context, row))
                handler->SendSysMessage("Место установки сейчас недоступно.");
            else if (!Store::HasCapacity(row.BnetAccountId, row.GameAccountId, row.Map, mode == WorldMode::Service))
                handler->SendSysMessage(mode == WorldMode::Service ? "Достигнут лимит служебных размещений на этой карте."
                    : "Достигнут лимит декора аккаунта на этой карте.");
            else if (!RpsWorldDecor::TakeForCommand(*player, entry, storedId.value_or(0), decor))
            {
                if (mode == WorldMode::Service)
                    handler->SendSysMessage("Модель сейчас недоступна в служебном каталоге. Проверьте entry и обновите участок через .gdecor edit.");
                else if (mode == WorldMode::Personal && !storedId)
                    handler->PSendSysMessage("Нет свободного экземпляра модели %u без окраски. Для выбора окрашенной вещи проверьте .gdecor stock %u.", entry, entry);
                else
                    handler->PSendSysMessage("Модель или указанный экземпляр недоступны на вашем складе. Проверьте .gdecor stock %u.", entry);
            }
            else
            {
                row.Id = Render::Id(decor);
                // Only legacy returns reuse the placement ID. In the account
                // collection TakeForCommand resolves the exact item separately.
                if (!row.Id || decor != Render::DecorGuid(row.Id, entry)
                    || (mode == WorldMode::Legacy && storedId && *storedId != row.Id)
                    || !Store::Create(row, Completion(*player, Action::Add, row)))
                {
                    RpsWorldDecor::CancelCommandOffer(*player, decor, entry);
                    handler->SendSysMessage("Установка декора отклонена. Проверьте доступность модели и лимит размещений на карте.");
                }
            }
            return true;
        }

        // Left multiply by a world-Z yaw so the existing pitch and roll survive.
        static void Turn(Store::Record& row, float degrees)
        {
            double const half = std::remainder(double(degrees), 360.0) * std::numbers::pi / 360.0;
            double const s = std::sin(half), c = std::cos(half);
            double const x = row.RotX, y = row.RotY, z = row.RotZ, w = row.RotW;
            double const norm = std::sqrt(x * x + y * y + z * z + w * w);
            row.RotX = float((c * x - s * y) / norm);
            row.RotY = float((s * x + c * y) / norm);
            row.RotZ = float((c * z + s * w) / norm);
            row.RotW = float((c * w - s * z) / norm);
        }

        static bool Change(ChatHandler* handler, uint64 id, Action action, float value = 0,
            Optional<std::array<float, 3>> xyz = {}, Optional<uint64> revision = {})
        {
            Player* player = Builder(handler);
            if (!player)
                return true;
            // A revision identifies a service-only action, even if the player has switched modes since inspection.
            if (revision && RpsCollection::ResolveWorldMode(*player) != WorldMode::Service)
            {
                handler->SendSysMessage("Списать служебный декор можно только в режиме ГМ со служебной библиотекой.");
                return true;
            }
            auto const context = sRoleplayPhaseMgr.GetPlayerContext(player->GetGUID().GetCounter(), player->GetMapId());
            auto allowed = [&](Store::Record const& row)
            {
                auto const* live = Store::Lookup(row.Id);
                return live && (!revision || (live->Service && !live->Unmanaged)) && InScope(*player, context, row)
                    && Store::CanUsePlacement(*player, *live) && Render::VisibleTo(*player, *live);
            };
            auto const* item = Store::Lookup(id);
            if (!item || !allowed(*item))
            {
                handler->SendSysMessage("Укажите ID своего видимого декора в текущей фазе и слоях. Найти ID можно через .gdecor near.");
                return true;
            }
            if (Store::Pending(id))
            {
                handler->SendSysMessage("Дождитесь сохранения предыдущего изменения.");
                return true;
            }
            if (revision && (!*revision || *revision != item->Revision))
            {
                handler->PSendSysMessage("Ревизия устарела. Проверьте .gdecor info %llu и нажмите [Списать] в новом сообщении.", id);
                return true;
            }

            Store::Record next = *item;
            if (action == Action::Move)
            {
                next.X = xyz ? (*xyz)[0] : player->GetPositionX();
                next.Y = xyz ? (*xyz)[1] : player->GetPositionY();
                next.Z = xyz ? (*xyz)[2] : player->GetPositionZ();
            }
            else if (action == Action::Turn)
                Turn(next, value);
            else if (action == Action::Scale)
                next.Scale = value;

            bool const remove = action == Action::Store;
            bool const linked = remove && RpsCollection::Enabled() && (item->ParentId || !Store::Children(id).empty());
            if (linked && !Store::CanDetach(*item))
                handler->PSendSysMessage("Автоматическое снятие недоступно. В /nnplot проверьте .gdecor group %llu и отделите предметы через .gdecor detach <ID>.", id);
            else if (!(remove ? Store::CheckRemove(id, allowed) : Store::CheckMove(next, allowed)))
                handler->SendSysMessage("Проверьте границы участка и видимость предметов группы. Дождитесь окончания других операций.");
            else if (!(remove ? Store::Remove(item->Owner, id, revision.value_or(item->Revision), Completion(*player, action, next, linked))
                               : Store::Move(item->Owner, next, Completion(*player, action, next))))
                handler->SendSysMessage("Не удалось начать изменение декора. Проверьте .gdecor near и повторите команду.");
            return true;
        }

        static bool HandleMove(ChatHandler* handler, uint64 id, Optional<std::array<float, 3>> xyz)
        {
            if (xyz && !std::all_of(xyz->begin(), xyz->end(), [](float v) { return std::isfinite(v); }))
                return false;
            return Change(handler, id, Action::Move, 0, xyz);
        }

        static bool HandleTurn(ChatHandler* handler, uint64 id, float degrees)
        {
            return std::isfinite(degrees) && Change(handler, id, Action::Turn, degrees);
        }

        static bool HandleScale(ChatHandler* handler, uint64 id, float scale)
        {
            if (!std::isfinite(scale) || scale < 0.01f || scale > 5.0f)
            {
                handler->SendSysMessage("Масштаб должен быть от 0.01 до 5.");
                return true;
            }
            return Change(handler, id, Action::Scale, scale);
        }

        static bool HandleStore(ChatHandler* handler, uint64 id, Optional<uint64> revision)
        {
            return Change(handler, id, Action::Store, 0, {}, revision);
        }
    };
}

void AddSC_NobleNextWorldDecorBuild()
{
    new RoleplayCore::NobleNext::WorldDecorBuild::Commands();
}
