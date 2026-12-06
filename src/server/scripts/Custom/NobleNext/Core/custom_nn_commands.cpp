/*
 * NobleNext — .nnstatus, .nn help, .poilist alias.
 */

#include "noble_next_staff.h"

#include "CharacterDatabase.h"
#include "Chat.h"
#include "ChatCommand.h"
#include "Player.h"
#include "RBAC.h"

#include <fmt/format.h>

#ifdef ELUNA
#include "ElunaTemplate.h"
#include "LuaEngine.h"
#include "World.h"
extern "C"
{
#include "lua.h"
}
#endif

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;

    class CoreCommands : public CommandScript
    {
    public:
        CoreCommands() : CommandScript("noble_next_core_commands") { }

        std::span<ChatCommandBuilder const> GetCommands() const override
        {
            static ChatCommandTable nnCommandTable =
            {
                { "help",   HandleNnHelp,   rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
                { "status", HandleNnStatus, rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
            };

#ifdef ELUNA
            static ChatCommandTable groupTable =
            {
                { "targetcam", HandleTargetCam, rbac::RBAC_PERM_COMMAND_RPS_GROUP_TARGETCAM, Console::No },
                { "selfcam",   HandleSelfCam,   rbac::RBAC_PERM_COMMAND_RPS_GROUP_SELFCAM,   Console::No },
                { "streamcam", HandleStreamCam, rbac::RBAC_PERM_COMMAND_RPS_GROUP_STREAMCAM, Console::No },
                { "stopcam",   HandleStopCam,   rbac::RBAC_PERM_COMMAND_RPS_GROUP_STOPCAM,   Console::No },
            };

            static ChatCommandTable permanentAppearanceTable =
            {
                { "scale", HandlePermanentScale, rbac::RBAC_PERM_COMMAND_RPS_PPERM_SCALE, Console::No },
                { "morph", HandlePermanentMorph, rbac::RBAC_PERM_COMMAND_RPS_PPERM_MORPH, Console::No },
            };
#endif
            static ChatCommandTable rpsTable =
            {
                { "help",   HandleNnHelp,   rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
                { "status", HandleNnStatus, rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
#ifdef ELUNA
                { "camera",    HandleCamera,    rbac::RBAC_PERM_COMMAND_RPS_CAMERA,    Console::No },
                { "actioncam", HandleActionCam, rbac::RBAC_PERM_COMMAND_RPS_ACTIONCAM, Console::No },
                { "paura",     HandlePlayerAura, rbac::RBAC_PERM_COMMAND_RPS_PAURA,    Console::No },
                { "taura",     HandleTargetAura, rbac::RBAC_PERM_COMMAND_RPS_TAURA,    Console::No },
                { "pemote",    HandleEmote,     rbac::RBAC_PERM_COMMAND_RPS_PEMOTE,    Console::No },
                { "group", groupTable },
                { "pperm", permanentAppearanceTable },
                { "sscale", HandleStaffScale, rbac::RBAC_PERM_COMMAND_RPS_SSCALE, Console::No },
                { "smorph", HandleStaffMorph, rbac::RBAC_PERM_COMMAND_RPS_SMORPH, Console::No },
#endif
            };

            static ChatCommandTable commandTable =
            {
                { "rps", rpsTable },
                { "nn", nnCommandTable },
                { "nnstatus", HandleNnStatus, rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
                { "poilist",  HandlePoiList,  rbac::RBAC_PERM_COMMAND_GM_INGAME, Console::No },
            };
            return commandTable;
        }

#ifdef ELUNA
        // Called only from RBAC command leaves. Do not send these commands through ON_COMMAND:
        // the generic Eluna hook also sees commands hidden by native permissions.
        static bool DispatchLuaCommand(ChatHandler* handler, char const* module, std::string_view command, std::string_view args,
            PlayerIdentifier const* target = nullptr)
        {
            Player* player = handler->GetPlayer();
            Eluna* eluna = sWorld->GetEluna();
            if (player && eluna)
            {
                lua_getglobal(eluna->L, "NobleNext");
                bool found = true;
                for (char const* field : { module, "OnCoreCommand" })
                {
                    if (!lua_istable(eluna->L, -1))
                    {
                        found = false;
                        break;
                    }

                    lua_getfield(eluna->L, -1, field);
                    lua_remove(eluna->L, -2);
                }

                if (found && lua_isfunction(eluna->L, -1))
                {
                    eluna->Push(player);
                    eluna->Push(fmt::format("{} {}", command, args));
                    if (target)
                    {
                        eluna->Push(target->GetGUID());
                        eluna->Push(target->GetName());
                    }
                    else
                        eluna->Push(handler->HasPermission(rbac::RBAC_PERM_RPS_GROUP_CAMERA_OVERRIDE));

                    if (eluna->ExecuteCall(target ? 4 : 3, 0))
                        return true;
                }
                else
                    lua_pop(eluna->L, 1);
            }

            handler->SendSysMessage("Команда NobleNext сейчас недоступна.");
            handler->SetSentErrorMessage(true);
            return false;
        }

        static bool HandleCamera(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "Camera", "rps camera", args); }
        static bool HandleActionCam(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "ActionCam", "rps actioncam", args); }
        static bool HandleTargetCam(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "Camera", "rps group targetcam", args); }
        static bool HandleSelfCam(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "Camera", "rps group selfcam", args); }
        static bool HandleStreamCam(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "Camera", "rps group streamcam", args); }
        static bool HandleStopCam(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "Camera", "rps group stopcam", args); }
        static bool HandlePlayerAura(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "AurasEmotes", "rps paura", args); }
        static bool HandleTargetAura(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "AurasEmotes", "rps taura", args); }
        static bool HandleEmote(ChatHandler* handler, Tail args) { return DispatchLuaCommand(handler, "AurasEmotes", "rps pemote", args); }

        static bool HandleAppearance(ChatHandler* handler, std::string_view command, std::string_view value, Optional<PlayerIdentifier> target)
        {
            if (!target)
            {
                handler->SendSysMessage("Выберите персонажа или укажите его имя.");
                handler->SetSentErrorMessage(true);
                return false;
            }

            if (handler->HasLowerSecurity(target->GetConnectedPlayer(), target->GetGUID()))
                return false;

            return DispatchLuaCommand(handler, "PermanentAppearance", command, value, &*target);
        }

        static bool HandlePermanentScale(ChatHandler* handler, Tail value)
        {
            return HandleAppearance(handler, "scale", value, PlayerIdentifier::FromSelf(handler));
        }

        static bool HandlePermanentMorph(ChatHandler* handler, Tail value)
        {
            return HandleAppearance(handler, "morph", value, PlayerIdentifier::FromSelf(handler));
        }

        static bool HandleStaffScale(ChatHandler* handler, std::string_view value, Optional<PlayerIdentifier> target)
        {
            if (!target)
                target = PlayerIdentifier::FromTarget(handler);
            return HandleAppearance(handler, "sscale", value, target);
        }

        static bool HandleStaffMorph(ChatHandler* handler, std::string_view value, Optional<PlayerIdentifier> target)
        {
            if (!target)
                target = PlayerIdentifier::FromTarget(handler);
            return HandleAppearance(handler, "smorph", value, target);
        }
#endif

        static bool HandleNnStatus(ChatHandler* handler)
        {
            if (!handler->GetPlayer() || !HasStaffPermission(handler->GetPlayer()))
                return false;

            handler->SendSysMessage("[NobleNext] Статус модулей (C++ + Lua)");
            handler->SendSysMessage("  POI — Custom/Poi (C++)");
            handler->SendSysMessage("  Weather, Daytime, GobTele, GobMover, GobGroup — Custom/NobleNext (C++)");
            handler->SendSysMessage("  Waypoints, Pet, Army, Master — Custom/NobleNext (C++)");
            handler->SendSysMessage("  AIO UI — NobleNextLua (Eluna)");
            handler->SendSysMessage("Документация: Docs/NOBLENEXT.md");
            return true;
        }

        static bool HandleNnHelp(ChatHandler* handler)
        {
            if (!handler->GetPlayer() || !HasStaffPermission(handler->GetPlayer()))
                return false;

            handler->SendSysMessage("Role Play Systems (.rps) — единая точка:");
            handler->SendSysMessage("  .rps phase …          — RP world maps (alias: .rp phase)");
            handler->SendSysMessage("  .rps say say|emote|yell <text>");
            handler->SendSysMessage("  .rps npc roll <statKey> …");
            handler->SendSysMessage("  .rps help|status");
            handler->SendSysMessage("Прочее NobleNext:");
            handler->SendSysMessage("  .poi*, .weather, .daytime, .gobject group …, .pet*, .wpmove");
            handler->SendSysMessage("Legacy aliases: .nnsay, .nnstatus (пока сохранены)");
            return true;
        }

        static bool HandlePoiList(ChatHandler* handler)
        {
            Player* player = handler->GetPlayer();
            if (!player || !HasStaffPermission(player))
                return false;

            QueryResult result = CharacterDatabase.Query(
                "SELECT id, name, type, map, description, "
                "COALESCE(owner_type, 1), COALESCE(owner_name, ''), COALESCE(color_key, 0) "
                "FROM ng_character_poi ORDER BY id");

            if (!result)
            {
                handler->SendSysMessage("[POI] Нет точек.");
                return true;
            }

            handler->SendSysMessage("[POI] Список:");
            do
            {
                Field* fields = result->Fetch();
                uint32 id = fields[0].GetUInt32();
                std::string name = fields[1].GetString();
                uint8 type = fields[2].GetUInt8();
                uint32 map = fields[3].GetUInt32();
                std::string desc = fields[4].GetString();
                std::string owner = fields[6].GetString();

                handler->SendSysMessage(fmt::format(
                    "  #{} — {} (map {}, type {}, владелец: {})",
                    id, name, map, uint32(type), owner.empty() ? "?" : owner));
            } while (result->NextRow());

            return true;
        }
    };
}

void AddSC_NobleNextCoreCommands()
{
    new RoleplayCore::NobleNext::CoreCommands();
}
