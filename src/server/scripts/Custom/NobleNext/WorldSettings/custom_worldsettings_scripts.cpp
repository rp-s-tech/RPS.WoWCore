/*
 * NobleNext — world settings mode: config, session cleanup and the bridge to Lua windows.
 */

#include "Config.h"
#include "GameObjectSettingsAdapter.h"
#include "RoleplayWorldDecor.h"
#include "GameObjectSettingsMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraEffects.h"
#include "SpellScript.h"
#include "World.h"

#ifdef ELUNA
#include "ElunaTemplate.h"
#include "LuaEngine.h"
extern "C"
{
#include "lua.h"
}
#endif

namespace RoleplayCore::NobleNext
{
    namespace
    {
        std::string FormatTypes(GameObjectSettingsPolicy::TypeSet const& types)
        {
            std::string text;
            for (std::size_t type = 0; type < types.size(); ++type)
            {
                if (!types.test(type))
                    continue;

                if (!text.empty())
                    text += ", ";
                text += std::to_string(type);
            }
            return text.empty() ? "none" : text;
        }

        // Calls NobleNext.WorldSettings.OnCoreEvent(player, kind[, title, text]) in the world Lua state;
        // title and text are passed with a note. Without that function (Eluna is off or is reloading
        // its scripts) the event is dropped.
        void NotifyLua([[maybe_unused]] Player* player, [[maybe_unused]] char const* kind,
            [[maybe_unused]] GameObjectSettingsAdapter::NoteView const* note = nullptr)
        {
#ifdef ELUNA
            Eluna* eluna = sWorld->GetEluna();
            if (!eluna)
                return;

            lua_getglobal(eluna->L, "NobleNext");
            for (char const* field : { "WorldSettings", "OnCoreEvent" })
            {
                if (!lua_istable(eluna->L, -1))
                {
                    lua_pop(eluna->L, 1);
                    return;
                }

                lua_getfield(eluna->L, -1, field);
                lua_remove(eluna->L, -2);
            }

            if (!lua_isfunction(eluna->L, -1))
            {
                lua_pop(eluna->L, 1);
                return;
            }

            eluna->Push(player);
            eluna->Push(kind);
            if (note)
            {
                eluna->Push(note->Title);
                eluna->Push(note->Text);
            }
            eluna->ExecuteCall(note ? 4 : 2, 0);
#endif
        }
    }

    // 1500020 "Режим настройки мира". However the aura appears or goes (the command, a right click
    // on the buff, death), the gameobjects the player may configure change their look for them.
    class spell_noble_next_worldsettings_mode : public AuraScript
    {
        void SendClickStates(AuraEffect const* /*aurEff*/, AuraEffectHandleModes /*mode*/)
        {
            if (Player* player = GetTarget()->ToPlayer())
                GameObjectSettingsAdapter::SendOwnClickStates(player);
        }

        void Register() override
        {
            AfterEffectApply += AuraEffectApplyFn(spell_noble_next_worldsettings_mode::SendClickStates, EFFECT_0, SPELL_AURA_DUMMY, AURA_EFFECT_HANDLE_REAL);
            AfterEffectRemove += AuraEffectRemoveFn(spell_noble_next_worldsettings_mode::SendClickStates, EFFECT_0, SPELL_AURA_DUMMY, AURA_EFFECT_HANDLE_REAL);
        }
    };

    class WorldSettingsPlayerScript : public PlayerScript
    {
    public:
        WorldSettingsPlayerScript() : PlayerScript("noble_next_worldsettings_player_script") { }

        // The mode must not outlive the session, but the core saves the aura like any other
        // before the logout hook runs, so a relog brings it back: it is removed here.
        void OnLogin(Player* player, bool /*firstLogin*/) override
        {
            GameObjectSettingsAdapter::SetModeActive(player, false);
        }

        void OnLogout(Player* player) override
        {
            RpsWorldDecor::Logout(*player);
            sGameObjectSettingsMgr.OnPlayerLogout(player->GetGUID().GetCounter());
        }
    };

    class WorldSettingsWorldScript : public WorldScript
    {
    public:
        WorldSettingsWorldScript() : WorldScript("noble_next_worldsettings_world_script") { }

        void OnStartup() override
        {
            GameObjectSettingsAdapter::ValidateModeSpell();
        }

        void OnConfigLoad(bool /*reload*/) override
        {
            GameObjectSettingsPolicy::TypeSet const types = GameObjectSettingsPolicy::ParseAllowedTypes(
                sConfigMgr->GetStringDefault("Roleplay.WorldSettings.GameObjectTypes", "5,10"));
            sGameObjectSettingsMgr.SetAllowedTypes(types);

            TC_LOG_INFO("server.loading", ">> World settings mode: configurable gameobject types: {}", FormatTypes(types));
        }

        // Clicks are decided on map threads; the Lua windows live in the world state.
        void OnUpdate(uint32 /*diff*/) override
        {
            for (GameObjectSettingsMgr::UiEvent const& event : sGameObjectSettingsMgr.DrainUiEvents())
            {
                Player* player = ObjectAccessor::FindPlayerByLowGUID(event.PlayerGuid);
                if (!player)
                    continue;

                if (event.Kind == GameObjectSettingsMgr::UiEventKind::Menu)
                    NotifyLua(player, "menu");
                // The note may have been removed since the click.
                else if (Optional<GameObjectSettingsAdapter::NoteView> const note = GameObjectSettingsAdapter::GetNoteView(event.SpawnId))
                    NotifyLua(player, "note", &*note);
            }
        }
    };
}

void AddSC_NobleNextWorldSettingsScripts()
{
    using RoleplayCore::NobleNext::spell_noble_next_worldsettings_mode;
    RegisterSpellScript(spell_noble_next_worldsettings_mode);
    new RoleplayCore::NobleNext::WorldSettingsPlayerScript();
    new RoleplayCore::NobleNext::WorldSettingsWorldScript();
}
