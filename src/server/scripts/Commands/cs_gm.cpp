/*
 * This file is part of the TrinityCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/* ScriptData
Name: gm_commandscript
%Complete: 100
Comment: All gm related commands
Category: commandscripts
EndScriptData */

#include "ScriptMgr.h"
#include "AccountMgr.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "Language.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "RealmList.h"
#include "RoleplayCollectionMode.h"
#include "World.h"
#include "WorldSession.h"

#include <algorithm>
#include <bitset>
#include <charconv>

using namespace Trinity::ChatCommands;

namespace
{
    using StaffLevels = std::bitset<256>;

    // A MAP script can invoke these commands through Player:RunCommand.
    // Refuse before the cosmetic aura or a success notification is sent.
    bool AllowGameMasterChange(ChatHandler* handler, bool on)
    {
        if (!RpsCollection::Enabled() || RpsCollection::IsWorldThread()
            || RpsCollection::PrepareGameMasterChange(*handler->GetPlayer(), on))
            return true;

        handler->SendSysMessage("Закройте редактор дома или участок и повторите смену режима ГМ.");
        handler->SetSentErrorMessage(true);
        return false;
    }

    bool ParseStaffLevels(std::string_view input, StaffLevels& levels)
    {
        auto skipSpace = [&] { input.remove_prefix(std::min(input.size(), input.find_first_not_of(" \t"))); };
        auto readLevel = [&](unsigned& value)
        {
            skipSpace();
            if (input.empty())
                return false;
            auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), value);
            if (error != std::errc{} || value >= levels.size())
                return false;
            input.remove_prefix(end - input.data());
            skipSpace();
            return true;
        };

        do
        {
            unsigned low;
            if (!readLevel(low))
                return false;
            unsigned high = low;
            if (input.starts_with('-'))
            {
                input.remove_prefix(1);
                if (!readLevel(high) || high < low)
                    return false;
            }
            for (unsigned level = low; level <= high; ++level)
                levels.set(level);
            if (input.empty())
                return true;
            if (!input.starts_with(','))
                return false;
            input.remove_prefix(1);
        } while (!input.empty());
        return false;
    }

    std::string StaffRole(std::string role)
    {
        // Keep the public label on one line and disallow client chat markup.
        for (char& ch : role)
            if (static_cast<unsigned char>(ch) < 32 || ch == '|')
                ch = ' ';
        role.erase(0, role.find_first_not_of(' '));
        role.erase(role.find_last_not_of(' ') + 1);
        return role.empty() ? "Расширенный доступ" : role;
    }
}

class gm_commandscript : public CommandScript
{
public:
    gm_commandscript() : CommandScript("gm_commandscript") { }

    std::span<ChatCommandBuilder const> GetCommands() const override
    {
        static ChatCommandTable gmCommandTable =
        {
            { "chat",       HandleGMChatCommand,        rbac::RBAC_PERM_COMMAND_GM_CHAT,        Console::No },
            { "fly",        HandleGMFlyCommand,         rbac::RBAC_PERM_COMMAND_GM_FLY,         Console::No },
            { "ingame",     HandleGMListIngameCommand,  rbac::RBAC_PERM_COMMAND_GM_INGAME,      Console::Yes },
            { "list",       HandleGMListFullCommand,    rbac::RBAC_PERM_COMMAND_GM_LIST,        Console::Yes },
            { "visible",    HandleGMVisibleCommand,     rbac::RBAC_PERM_COMMAND_GM_VISIBLE,     Console::No },
            { "on",         HandleGMOnCommand,          rbac::RBAC_PERM_COMMAND_GM,             Console::No },
            { "off",        HandleGMOffCommand,         rbac::RBAC_PERM_COMMAND_GM,             Console::No },
            { "world",      HandleGMWorldCommand,       rbac::RBAC_PERM_COMMAND_GM,             Console::No },
            { "commentator",HandleGMCommentatorCommand, rbac::RBAC_PERM_COMMAND_GM,             Console::Yes },
            { "camera",     HandleGMCameraCommand,      rbac::RBAC_PERM_COMMAND_GM,             Console::Yes },
        };
        static ChatCommandTable commandTable =
        {
            { "gm", gmCommandTable },
        };
        return commandTable;
    }

    // Enables or disables the staff badge
    static bool HandleGMChatCommand(ChatHandler* handler, Optional<bool> enableArg)
    {
        if (WorldSession* session = handler->GetSession())
        {
            if (!enableArg)
            {
                if (session->HasPermission(rbac::RBAC_PERM_CHAT_USE_STAFF_BADGE) && session->GetPlayer()->isGMChat())
                    session->SendNotification(LANG_GM_CHAT_ON);
                else
                    session->SendNotification(LANG_GM_CHAT_OFF);
                return true;
            }

            if (*enableArg)
            {
                session->GetPlayer()->SetGMChat(true);
                session->SendNotification(LANG_GM_CHAT_ON);
                return true;
            }
            else
            {
                session->GetPlayer()->SetGMChat(false);
                session->SendNotification(LANG_GM_CHAT_OFF);
                return true;
            }
        }

        handler->SendSysMessage(LANG_USE_BOL);
        handler->SetSentErrorMessage(true);
        return false;
    }

    static bool HandleGMFlyCommand(ChatHandler* handler, bool enable)
    {
        Player* target = handler->getSelectedPlayer();
        if (!target)
            target = handler->GetSession()->GetPlayer();

        if (enable)
        {
            target->SetCanFly(true);
            target->SetCanTransitionBetweenSwimAndFly(true);
        }
        else
        {
            target->SetCanFly(false);
            target->SetCanTransitionBetweenSwimAndFly(false);
        }

        handler->PSendSysMessage(LANG_COMMAND_FLYMODE_STATUS, handler->GetNameLink(target).c_str(), enable ? "on" : "off");
        return true;
    }

    static bool HandleGMListIngameCommand(ChatHandler* handler)
    {
        StaffLevels levels;
        std::string const configured = sConfigMgr->GetStringDefault("GM.InGMList.Levels", "", true);
        if (configured.empty())
        {
            int32 const maximum = sWorld->getIntConfig(CONFIG_GM_LEVEL_IN_GM_LIST);
            for (int32 level = 1; level <= maximum && level < SEC_CONSOLE; ++level)
                levels.set(level);
        }
        else if (!ParseStaffLevels(configured, levels))
        {
            handler->SendSysMessage("Ошибка настройки GM.InGMList.Levels.");
            return true;
        }

        bool found = false;
        std::shared_lock<std::shared_mutex> lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [playerGuid, player] : ObjectAccessor::GetPlayers())
        {
            WorldSession* session = player->GetSession();
            if (!session || !player->IsInWorld() || !player->isGMVisible())
                continue;

            unsigned const level = session->GetSecurity();
            if (level >= levels.size() || !levels[level] ||
                (!player->IsGameMaster() && !session->HasPermission(rbac::RBAC_PERM_COMMANDS_APPEAR_IN_GM_LIST)) ||
                (handler->GetSession() && !player->IsVisibleGloballyFor(handler->GetSession()->GetPlayer())))
                continue;

            if (!found)
            {
                handler->SendSysMessage("Команда в игре:");
                handler->SendSysMessage("========================");
                found = true;
            }
            handler->PSendSysMessage("- %s(%u) - %s - %s", player->GetName().c_str(), level,
                StaffRole(session->GetAccessComment()).c_str(), player->isAcceptWhispers() ? "Готов(а) помочь!" : "Занят(а)");
        }
        handler->SendSysMessage(found ? "========================" : handler->GetTrinityString(LANG_GMS_NOT_LOGGED));
        return true;
    }

    /// Display the list of GMs
    static bool HandleGMListFullCommand(ChatHandler* handler)
    {
        ///- Get the accounts with GM Level >0
        LoginDatabasePreparedStatement* stmt = LoginDatabase.GetPreparedStatement(LOGIN_SEL_GM_ACCOUNTS);
        stmt->setUInt8(0, uint8(SEC_MODERATOR));
        stmt->setInt32(1, int32(sRealmList->GetCurrentRealmId().Realm));
        PreparedQueryResult result = LoginDatabase.Query(stmt);

        if (result)
        {
            handler->SendSysMessage(LANG_GMLIST);
            handler->SendSysMessage("========================");
            ///- Cycle through them. Display username and GM level
            do
            {
                Field* fields = result->Fetch();
                char const* name = fields[0].GetCString();
                uint8 security = fields[1].GetUInt8();
                uint8 max = (16 - strlen(name)) / 2;
                uint8 max2 = max;
                if ((max + max2 + strlen(name)) == 16)
                    max2 = max - 1;
                if (handler->GetSession())
                    handler->PSendSysMessage("|    %s GMLevel %u", name, security);
                else
                    handler->PSendSysMessage("|%*s%s%*s|   %u  |", max, " ", name, max2, " ", security);
            } while (result->NextRow());
            handler->SendSysMessage("========================");
        }
        else
            handler->PSendSysMessage(LANG_GMLIST_EMPTY);
        return true;
    }

    //Enable\Disable Invisible mode
    static bool HandleGMVisibleCommand(ChatHandler* handler, Optional<bool> visibleArg)
    {
        Player* _player = handler->GetSession()->GetPlayer();

        if (!visibleArg)
        {
            handler->PSendSysMessage(LANG_YOU_ARE, _player->isGMVisible() ? handler->GetTrinityString(LANG_VISIBLE) : handler->GetTrinityString(LANG_INVISIBLE));
            return true;
        }

        const uint32 VISUAL_AURA = 37800;

        if (*visibleArg)
        {
            if (_player->HasAura(VISUAL_AURA))
                _player->RemoveAurasDueToSpell(VISUAL_AURA);

            _player->SetGMVisible(true);
            _player->UpdateObjectVisibility();
            handler->GetSession()->SendNotification(LANG_INVISIBLE_VISIBLE);
        }
        else
        {
            if (!AllowGameMasterChange(handler, true))
                return false;

            _player->AddAura(VISUAL_AURA, _player);
            _player->SetGMVisible(false);
            _player->UpdateObjectVisibility();
            handler->GetSession()->SendNotification(LANG_INVISIBLE_INVISIBLE);
        }

        return true;
    }

    static bool HandleGMOnCommand(ChatHandler* handler)
    {
        if (!AllowGameMasterChange(handler, true))
            return false;

        handler->GetPlayer()->SetGameMaster(true);
        handler->GetPlayer()->UpdateTriggerVisibility();
        handler->GetSession()->SendNotification(LANG_GM_ON);
        return true;
    }

    static bool HandleGMOffCommand(ChatHandler* handler)
    {
        if (!AllowGameMasterChange(handler, false))
            return false;

        handler->GetPlayer()->SetGameMaster(false);
        handler->GetPlayer()->UpdateTriggerVisibility();
        handler->GetSession()->SendNotification(LANG_GM_OFF);
        return true;
    }

    static bool HandleGMWorldCommand(ChatHandler* handler, Optional<bool> enable)
    {
        Player* player = handler->GetPlayer();
        if (!player || !RpsCollection::IsWorldThread() || !player->IsInWorld() || player->IsBeingTeleported())
        {
            handler->SendSysMessage("Повторите команду в игре после загрузки карты.");
            handler->SetSentErrorMessage(true);
            return false;
        }
        if (enable && !player->SetGMWorldEnabled(*enable))
        {
            handler->SendSysMessage("Для просмотра чужих объектов нужны единая коллекция, уровень ГМ и права на настройку мира и строительство.");
            handler->SetSentErrorMessage(true);
            return false;
        }

        handler->PSendSysMessage("Отдельный режим просмотра (.gm world on/off) %s. В настройке мира ПКМ по чужим объектам и постройкам ГМ %s.",
            player->IsGMWorldEnabled() ? "включён до выхода из игры" : "выключен",
            player->CanInspectWorldObjects() ? "доступен" : "недоступен");
        handler->SendSysMessage("Просмотр не меняет владельца и не даёт бесплатные предметы или краски.");
        return true;
    }

    static bool HandleGMCommentatorCommand(ChatHandler* handler, Optional<PlayerIdentifier> player)
    {
        if (!player)
            player = PlayerIdentifier::FromTargetOrSelf(handler);

        if (!player) {
            TC_LOG_ERROR("network.commands", "Unable to find target for GMCommentatorNameCommand.");
            return false;
        }

        Player* target = handler->getSelectedPlayer();

        bool enable = !target->HasPlayerFlag(PLAYER_FLAGS_UBER);

        if (enable) {
            target->SetPlayerFlag(PLAYER_FLAGS_UBER);
            target->SetPlayerFlag(PLAYER_FLAGS_COMMENTATOR2);
            handler->PSendSysMessage("Commentator flags added.");
        }
        else {
            target->RemovePlayerFlag(PLAYER_FLAGS_UBER);
            target->RemovePlayerFlag(PLAYER_FLAGS_COMMENTATOR2);
            handler->PSendSysMessage("Commentator flags removed.");
        }

        return true;
    }

    static bool HandleGMCameraCommand(ChatHandler* handler, Optional<PlayerIdentifier> player)
    {
        if (!player)
            player = PlayerIdentifier::FromTargetOrSelf(handler);

        if (!player) {
            TC_LOG_ERROR("network.commands", "Unable to find target for GMCameraNameCommand.");
            return false;
        }

        Player* target = handler->getSelectedPlayer();
        bool enable = !target->HasPlayerFlag(PLAYER_FLAGS_UBER);

        if (enable) {
            target->SetPlayerFlag(PLAYER_FLAGS_COMMENTATOR_CAMERA);
            handler->PSendSysMessage("Camera flag added.");
        }
        else {
            target->RemovePlayerFlag(PLAYER_FLAGS_COMMENTATOR_CAMERA);
            handler->PSendSysMessage("Camera flag removed.");
        }

        return true;
    }
};

void AddSC_gm_commandscript()
{
    new gm_commandscript();
}
