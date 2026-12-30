/*
 * NobleNext — .gobject tele / .gobject teleport (set GO teleport destination).
 *
 * Nested under vanilla `gobject` so `.gob …` is no longer ambiguous with a
 * top-level `.gobtele` (both names start with "gob").
 *
 * The teleport itself lives in GameObjectSettingsMgr and runs from GameObject::Use.
 * This command is the staff way to set it: staff rights, the RP phase of the gameobject
 * and the list of gameobject types are checked here, the author of the gameobject is not.
 */

#include "noble_next_staff.h"

#include "Chat.h"
#include "ChatCommand.h"
#include "GameObjectData.h"
#include "GameObjectSettingsAdapter.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCommandPhaseGuard.h"

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;

    class GobTeleCommands : public CommandScript
    {
    public:
        GobTeleCommands() : CommandScript("noble_next_gobtele_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            // Merges into cs_gobject.cpp's `gobject` node (LoadFromBuilder appends subcommands).
            static ChatCommandTable gobjectTeleTable =
            {
                { "tele",     HandleGobTele, rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
                { "teleport", HandleGobTele, rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
            };

            static ChatCommandTable commandTable =
            {
                { "gobject", gobjectTeleTable },
            };
            return commandTable;
        }

        static bool HandleGobTele(ChatHandler* handler, ObjectGuid::LowType spawnId)
        {
            Player* player = handler->GetPlayer();
            if (!player || !HasStaffPermission(player))
                return false;

            if (player->GetMapId() == GameObjectSettingsPolicy::HousingMapId)
            {
                handler->SendSysMessage(
                    "Нельзя создать общий GobTele в Housing Map 2783: нужен PrivateHome record.");
                return false;
            }

            auto fail = [handler](char const* text)
            {
                handler->SendSysMessage(text);
                handler->SetSentErrorMessage(true);
                return false;
            };

            GameObjectData const* spawn = sObjectMgr->GetGameObjectData(spawnId);
            GameObjectTemplate const* info = spawn ? sObjectMgr->GetGameObjectTemplate(spawn->id) : nullptr;
            if (!info)
                return fail("Серверный объект с таким GUID не найден.");

            // The guard reports its refusal itself.
            if (!RoleplayCommandPhaseGuard::AllowsViewerSpawnMutation(player, handler,
                RoleplayPhaseSpawnType::GameObject, spawnId, false, "gobject_teleport_set"))
            {
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (info->type != GAMEOBJECT_TYPE_DOOR && info->type != GAMEOBJECT_TYPE_BUTTON
                && info->type != GAMEOBJECT_TYPE_GOOBER && info->type != GAMEOBJECT_TYPE_QUESTGIVER)
                return fail("Нужен объект с взаимодействием: дверь, кнопка, активируемый объект или источник заданий.");

            switch (GameObjectSettingsAdapter::SetTeleportAsStaff(player, spawnId))
            {
                case GameObjectSettingsPolicy::ActionResult::Ok:
                    handler->SendSysMessage("Телепорт сохранён.");
                    return true;
                case GameObjectSettingsPolicy::ActionResult::BadPlace:
                    return fail("Для этой карты нельзя создать общий телепорт.");
                case GameObjectSettingsPolicy::ActionResult::Busy:
                    return fail("Объект открыт в редакторе участка.");
                case GameObjectSettingsPolicy::ActionResult::PropertyEntrance:
                    return fail("Объект служит входом в дом. Сначала отвяжите его от всех помещений.");
                case GameObjectSettingsPolicy::ActionResult::HasNote:
                    return fail("На объекте записка автора, телепорт её не заменяет. Автор может убрать записку в режиме настройки мира.");
                default:
                    return fail("Ошибка БД: телепорт не сохранён.");
            }
        }
    };
}

void AddSC_NobleNextGobTeleCommands()
{
    new RoleplayCore::NobleNext::GobTeleCommands();
}
