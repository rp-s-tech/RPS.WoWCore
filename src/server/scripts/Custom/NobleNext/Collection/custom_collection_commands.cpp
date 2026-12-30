/*
 * NobleNext — gameobject collection commands.
 */

#include "noble_next_collection.h"

#include "BattlenetAccountMgr.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "GameObjectCollectionAdapter.h"
#include "GameObjectSettingsPolicy.h"
#include "Map.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionMode.h"
#include "ScriptMgr.h"
#include "WorldSession.h"

#include <fmt/format.h>

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;
    using GameObjectCollectionPolicy::Result;

    class CollectionCommands : public CommandScript
    {
    public:
        CollectionCommands() : CommandScript("noble_next_collection_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable collectionTable =
            {
                { "",          HandleCollection,          rbac::RBAC_PERM_COMMAND_COLLECTION,        Console::No },
                { "add",       HandleCollectionAdd,       rbac::RBAC_PERM_COMMAND_COLLECTION_MANAGE, Console::Yes },
                { "remove",    HandleCollectionRemove,    rbac::RBAC_PERM_COMMAND_COLLECTION_MANAGE, Console::Yes },
                { "list",      HandleCollectionList,      rbac::RBAC_PERM_COMMAND_COLLECTION_MANAGE, Console::Yes },
                { "meshprobe", HandleCollectionMeshProbe, rbac::RBAC_PERM_COMMAND_COLLECTION_MANAGE, Console::No },
            };

            static ChatCommandTable commandTable =
            {
                { "collection", collectionTable },
            };
            return commandTable;
        }

        // Whose collection a staff command works on: the named character's account (offline ones too),
        // else the selected player's, else the caller's own.
        struct Target
        {
            uint32 BnetAccountId = 0;
            std::string CharacterName;
        };

        static Optional<Target> ResolveTarget(ChatHandler* handler, Optional<PlayerIdentifier> character)
        {
            // All legacy stock commands, including offline targets, stop before account lookup.
            if (RpsCollection::Enabled())
            {
                handler->SendSysMessage("Команды старой коллекции объектов отключены. Откройте коллекцию декора через .worldsettings.");
                handler->SetSentErrorMessage(true);
                return {};
            }

            if (!character)
                character = PlayerIdentifier::FromTargetOrSelf(handler);

            if (!character)
            {
                handler->SendSysMessage("Укажите имя персонажа: .collection add|remove <entry> [count] <имя>, .collection list <имя>.");
                handler->SetSentErrorMessage(true);
                return {};
            }

            Target target;
            target.CharacterName = character->GetName();
            if (Player const* player = character->GetConnectedPlayer())
                target.BnetAccountId = player->GetSession()->GetBattlenetAccountId();
            else if (uint32 const accountId = sCharacterCache->GetCharacterAccountIdByGuid(character->GetGUID()))
                target.BnetAccountId = Battlenet::AccountMgr::GetIdByGameAccount(accountId);

            if (!target.BnetAccountId)
            {
                handler->SendSysMessage(fmt::format("У персонажа {} не найден Battle.net аккаунт.", target.CharacterName));
                handler->SetSentErrorMessage(true);
                return {};
            }

            return target;
        }

        static bool ReportFailure(ChatHandler* handler, Result result)
        {
            switch (result)
            {
                case Result::TypeNotAllowed:
                    handler->SendSysMessage("Этот тип объектов нельзя держать в коллекции (Roleplay.Collection.GameObjectTypes).");
                    break;
                case Result::NoModel:
                    handler->SendSysMessage("У шаблона нет модели в данных клиента: такой объект в коллекцию не кладётся.");
                    break;
                case Result::NotOwned:
                    handler->SendSysMessage("Такого объекта в коллекции нет.");
                    break;
                case Result::BadValue:
                    handler->SendSysMessage("Нет такого шаблона объекта, или количество вне пределов (от 1 до 1000000).");
                    break;
                case Result::DbError:
                    handler->SendSysMessage("База не подтвердила запись: коллекция не изменилась.");
                    break;
                default:
                    handler->SendSysMessage(fmt::format("Не получилось: {}.", GameObjectCollectionPolicy::GetErrorCode(result)));
                    break;
            }

            handler->SetSentErrorMessage(true);
            return false;
        }

        static std::string GetTemplateName(uint32 entry)
        {
            GameObjectTemplate const* info = sObjectMgr->GetGameObjectTemplate(entry);
            return info ? info->name : "?";
        }

        static bool HandleCollection(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;

            // The window is a Lua one; it asks the core for the collection itself.
            if (!NotifyCollectionLua(player, "open", true, nullptr))
            {
                handler->SendSysMessage("Окно коллекции сейчас недоступно.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            return true;
        }

        static bool HandleCollectionAdd(ChatHandler* handler, uint32 entry, Optional<uint32> count, Optional<PlayerIdentifier> character)
        {
            Optional<Target> const target = ResolveTarget(handler, character);
            if (!target)
                return false;

            uint32 const added = count.value_or(1);
            Result const result = GameObjectCollectionAdapter::Grant(target->BnetAccountId, entry, added);
            if (result != Result::Ok)
                return ReportFailure(handler, result);

            handler->SendSysMessage(fmt::format("В коллекцию аккаунта персонажа {} добавлено {} шт. объекта {} ({}).",
                target->CharacterName, added, entry, GetTemplateName(entry)));
            return true;
        }

        static bool HandleCollectionRemove(ChatHandler* handler, uint32 entry, Optional<uint32> count, Optional<PlayerIdentifier> character)
        {
            Optional<Target> const target = ResolveTarget(handler, character);
            if (!target)
                return false;

            uint32 taken = 0;
            Result const result = GameObjectCollectionAdapter::Take(target->BnetAccountId, entry, count.value_or(1), &taken);
            if (result != Result::Ok)
                return ReportFailure(handler, result);

            handler->SendSysMessage(fmt::format("Из коллекции аккаунта персонажа {} убрано {} шт. объекта {} ({}).",
                target->CharacterName, taken, entry, GetTemplateName(entry)));
            return true;
        }

        static bool HandleCollectionList(ChatHandler* handler, Optional<PlayerIdentifier> character)
        {
            Optional<Target> const target = ResolveTarget(handler, character);
            if (!target)
                return false;

            GameObjectCollectionAdapter::StateView const state = GameObjectCollectionAdapter::GetState(target->BnetAccountId,
                handler->GetSessionDbLocaleIndex());

            handler->SendSysMessage(fmt::format("Коллекция аккаунта персонажа {} (Battle.net {}): видов объектов {}, в мире {} из {}.",
                target->CharacterName, target->BnetAccountId, state.Items.size(), state.PlacedTotal, state.PlacedLimit));
            for (GameObjectCollectionAdapter::ItemView const& item : state.Items)
                handler->SendSysMessage(fmt::format("{} ({}): в коллекции {}, в мире {}", item.Entry, item.Name, item.Stored, item.Placed));
            return true;
        }

        // Research probe: does the client draw a MeshObject outside Housing maps? Without a model, or
        // with 0, the command only removes the probe the player placed before.
        static bool HandleCollectionMeshProbe(ChatHandler* handler, Optional<int32> fileDataId)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;

            if (fileDataId.value_or(0) == 0)
            {
                handler->SendSysMessage(RemoveCollectionMeshProbe(player)
                    ? "Пробный MeshObject убран."
                    : "Пробного MeshObject нет: убирать нечего.");
                return true;
            }

            Map const* map = player->GetMap();
            if (*fileDataId < 0 || map->GetId() == GameObjectSettingsPolicy::HousingMapId || map->IsHouseInterior()
                || (map->GetEntry() && map->GetEntry()->IsNeighborhood()))
            {
                handler->SendSysMessage("Нужен FileDataID модели, и не на карте Housing.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (!SpawnCollectionMeshProbe(player, *fileDataId))
            {
                handler->SendSysMessage("MeshObject создать не удалось.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            handler->SendSysMessage(fmt::format("MeshObject модели {} стоит на вашем месте, прежний пробный объект убран. "
                "Исчезнет через 5 минут, при следующем вызове команды или по .collection meshprobe 0.", *fileDataId));
            return true;
        }
    };
}

void AddSC_NobleNextCollectionCommands()
{
    new RoleplayCore::NobleNext::CollectionCommands();
}
