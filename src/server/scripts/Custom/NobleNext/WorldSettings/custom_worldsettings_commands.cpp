/*
 * NobleNext — world settings mode command.
 */

#include "Chat.h"
#include "ChatCommand.h"
#include "GameObjectSettingsAdapter.h"
#include "GameObjectSettingsMgr.h"
#include "GameTime.h"
#include "Player.h"
#include "RBAC.h"

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;

    class WorldSettingsCommands : public CommandScript
    {
    public:
        WorldSettingsCommands() : CommandScript("noble_next_worldsettings_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable commandTable =
            {
                { "worldsettings", HandleWorldSettings, rbac::RBAC_PERM_COMMAND_WORLDSETTINGS, Console::No },
            };
            return commandTable;
        }

        static bool HandleWorldSettings(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player)
                return false;

            if (!sGameObjectSettingsMgr.AllowModeToggle(player->GetGUID().GetCounter(), GameTime::Now()))
            {
                handler->SendSysMessage("Режим настройки мира можно переключать не чаще раза в 2 секунды.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            bool const enable = !GameObjectSettingsAdapter::IsModeActive(player);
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

void AddSC_NobleNextWorldSettingsCommands()
{
    new RoleplayCore::NobleNext::WorldSettingsCommands();
}
