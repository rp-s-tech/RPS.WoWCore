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
#include "RpsRacialForm.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "World.h"
extern "C"
{
#include "lua.h"
}
#endif

namespace RoleplayCore::NobleNext
{
    using namespace Trinity::ChatCommands;

#ifdef ELUNA
    class spell_noble_next_appearance_slot : public SpellScript
    {
        void ToggleSlot(SpellEffIndex effectIndex)
        {
            Player* player = GetHitPlayer();
            uint8 slot = RpsAppearance::SlotForSpell(GetSpellInfo()->Id);
            if (!player || player != GetCaster() || !slot || !sWorld->getBoolConfig(CONFIG_RPS_PERMANENT_APPEARANCE))
            {
                PreventHitAura();
                return;
            }

            // The older DUMMY hotfix can still toggle without a marker during an upgrade.
            if (GetSpellInfo()->GetEffect(effectIndex).IsUnitOwnedAuraEffect() && !GetHitAura())
                return;

            player->ToggleAppearanceSlot(slot);
            if (player->GetActiveAppearanceSlot() != slot && GetHitAura())
                PreventHitAura();
        }

        void Register() override
        {
            OnEffectHitTarget += SpellEffectFn(spell_noble_next_appearance_slot::ToggleSlot, EFFECT_0, SPELL_EFFECT_ANY);
        }
    };

    class spell_noble_next_appearance_slot_state : public AuraScript
    {
        void OnRemove(AuraEffect const* /*effect*/, AuraEffectHandleModes /*mode*/)
        {
            if (Player* player = GetTarget()->ToPlayer(); player && GetCasterGUID() == player->GetGUID())
                player->ClearAppearanceSlot(RpsAppearance::SlotForSpell(GetId()));
        }

        void Register() override
        {
            AfterEffectRemove += AuraEffectRemoveFn(spell_noble_next_appearance_slot_state::OnRemove, EFFECT_0, SPELL_AURA_DUMMY, AURA_EFFECT_HANDLE_REAL);
        }
    };

    class PermanentAppearancePlayerScript : public PlayerScript
    {
    public:
        PermanentAppearancePlayerScript() : PlayerScript("noble_next_appearance_player_script") { }

        void OnLogin(Player* player, bool /*firstLogin*/) override
        {
            bool enabled = sWorld->getBoolConfig(CONFIG_RPS_PERMANENT_APPEARANCE);
            player->RestoreSavedAppearanceSlot(enabled);

            if (uint32 toggle = RpsRacialForm::ToggleSpell(player->GetRace()))
            {
                // RP characters skip the racial introduction. Keep this fallback
                // dependent so it cannot follow a character through a race change.
                if (!player->HasSpell(toggle) && sSpellMgr->GetSpellInfo(toggle, DIFFICULTY_NONE))
                    player->LearnSpell(toggle, true, 0, true);

                if (!player->GetTransformSpell() && player->GetShapeshiftForm() == FORM_NONE &&
                    !player->HasUnitFlag2(UNIT_FLAG2_MIRROR_IMAGE) && !player->GetAppearanceMorph())
                    player->RestoreDisplayId(player->IsMounted());
            }

            if (!enabled)
                return;

            for (uint32 spellId : RpsAppearance::SpellIds)
                if (!player->HasSpell(spellId) && sSpellMgr->GetSpellInfo(spellId, DIFFICULTY_NONE))
                    player->LearnSpell(spellId, false);
        }
    };
#endif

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
                { "slot", HandlePlayerSlot, rbac::RBAC_PERM_COMMAND_RPS_PPERM_SLOT, Console::No },
                { "slots", HandlePlayerSlots, rbac::RBAC_PERM_COMMAND_RPS_PPERM_SLOTS, Console::No },
                { "effects", HandlePlayerEffects, rbac::RBAC_PERM_COMMAND_RPS_PPERM_EFFECTS, Console::No },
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
                { "temote",    HandleTargetEmote, rbac::RBAC_PERM_COMMAND_RPS_TAURA,   Console::No },
                { "group", groupTable },
                { "pperm", permanentAppearanceTable },
                { "sscale", HandleStaffScale, rbac::RBAC_PERM_COMMAND_RPS_SSCALE, Console::No },
                { "smorph", HandleStaffMorph, rbac::RBAC_PERM_COMMAND_RPS_SMORPH, Console::No },
                { "sslot", HandleStaffSlot, rbac::RBAC_PERM_COMMAND_RPS_SSLOT, Console::No },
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
        static bool HandleTargetEmote(ChatHandler* handler, Tail args)
        {
            if (!args.empty() && args != "help")
            {
                Player* actor = handler->GetPlayer();
                Unit* unit = actor->GetSelectedUnit();
                if (!unit || !unit->IsCreature() || unit->IsControlledByPlayer()
                    || !actor->HaveAtClient(unit) || !actor->CanSeeOrDetect(unit))
                {
                    handler->SendSysMessage("Выберите НИП, которым не управляет игрок.");
                    return true;
                }
            }
            return DispatchLuaCommand(handler, "AurasEmotes", "rps temote", args);
        }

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

        static bool HandlePlayerSlot(ChatHandler* handler, Tail args)
        {
            return HandleAppearance(handler, "slot", args, PlayerIdentifier::FromSelf(handler));
        }

        static bool HandlePlayerSlots(ChatHandler* handler)
        {
            return HandleAppearance(handler, "slots", "", PlayerIdentifier::FromSelf(handler));
        }

        static bool HandlePlayerEffects(ChatHandler* handler)
        {
            return HandleAppearance(handler, "effects", "", PlayerIdentifier::FromSelf(handler));
        }

        static bool HandleStaffSlot(ChatHandler* handler, std::string_view slot, std::string_view property, std::string_view value,
            Optional<PlayerIdentifier> target)
        {
            if (!target)
                target = PlayerIdentifier::FromTarget(handler);
            return HandleAppearance(handler, "sslot", fmt::format("{} {} {}", slot, property, value), target);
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
#ifdef ELUNA
    using namespace RoleplayCore::NobleNext;
    RegisterSpellScript(spell_noble_next_appearance_slot);
    RegisterSpellScript(spell_noble_next_appearance_slot_state);
    new PermanentAppearancePlayerScript();
#endif
}
