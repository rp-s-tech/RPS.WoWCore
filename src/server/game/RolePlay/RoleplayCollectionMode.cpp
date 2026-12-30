#include "RoleplayCollectionMode.h"
#include "AccountMgr.h"
#include "Chat.h"
#include "Config.h"
#include "GameObjectSettingsAdapter.h"
#include "Housing.h"
#include "Player.h"
#include "RBAC.h"
#include "RoleplayCollectionCatalog.h"
#include "RoleplayCollectionGuestEditor.h"
#include "RoleplayWorldDecor.h"
#include "RoleplayWorldModels.h"
#include "RoleplayWorldPlot.h"
#include "WorldSession.h"
#include <string_view>

namespace RpsCollection
{
    namespace
    {
        constexpr uint32 LibraryPermission = 3114;
        thread_local bool OnWorldThread = false;

        struct Options
        {
            bool Collection;
            bool Staff;
            bool Convert;
            bool Homes;
            bool HousingCatalog;
            bool GuestMove;
            bool GuestEditor;
            bool GuestEditorLocks;
            bool PermanentGO;
        };

        Options const& Settings()
        {
            // Read at first startup use. A config reload must never switch
            // writers while either store has pending operations or cached stock.
            static Options const options{
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Enable", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Staff", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Convert", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.Homes", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.HousingCatalog", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.GuestMove", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.GuestEditor", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.GuestEditorLocks", false, true),
                sConfigMgr->GetBoolDefault("Roleplay.ServerCollection.PermanentGO", false, true)
            };
            return options;
        }

        // A pre-existing custom permission can occupy the same numeric ID.
        bool HasNamedPermission(rbac::RBACData const* permissions, uint32 id, std::string_view name)
        {
            if (!permissions || !permissions->HasPermission(id))
                return false;
            auto const* permission = sAccountMgr->GetRBACPermission(id);
            return permission && permission->GetName() == name;
        }
    }

    bool Enabled() { return Settings().Collection; }
    bool LibraryEnabled() { return Enabled() && Settings().Staff; }
    bool ConversionEnabled() { return Enabled() && Settings().Convert; }
    bool HomesEnabled() { return Enabled() && Settings().Homes; }
    bool HousingCatalogEnabled() { return HomesEnabled() && Settings().HousingCatalog; }
    bool GuestMoveEnabled() { return HomesEnabled() && Settings().GuestMove; }
    bool GuestEditorEnabled() { return GuestMoveEnabled() && Settings().GuestEditor; }
    bool GuestEditorLocksEnabled() { return GuestEditorEnabled() && Settings().GuestEditorLocks; }
    bool PermanentGoEnabled() { return Enabled() && Settings().PermanentGO; }
    bool LegacyGoEnabled() { return !Enabled(); }

    void BindWorldThread()
    {
        if (!OnWorldThread)
        {
            Settings();
            OnWorldThread = true;
        }
    }

    bool IsWorldThread() { return OnWorldThread; }

    WorldMode ResolveWorldMode(Player const& player)
    {
        if (!Enabled())
            return WorldMode::Legacy;

        if (!IsWorldThread())
            return WorldMode::Denied;

        WorldSession const* session = player.GetSession();
        if (!session || session->GetPlayer() != &player || session->PlayerLogout() || !session->GetBattlenetAccountId())
            return WorldMode::Denied;

        // WorldSession::HasPermission can synchronously reload an invalidated auth cache.
        rbac::RBACData const* permissions = session->GetRBACData();
        if (!permissions || !permissions->HasPermission(rbac::RBAC_PERM_COMMAND_WORLDSETTINGS))
            return WorldMode::Denied;

        if (!player.IsGameMaster())
            return WorldMode::Personal;

        // A live demotion can change the RBAC level before the next login.
        if (!LibraryEnabled() || session->GetSecurity() < SEC_GAMEMASTER || permissions->GetSecurityLevel() < SEC_GAMEMASTER
            || !permissions->HasPermission(rbac::RBAC_PERM_COMMAND_GM)
            || !HasNamedPermission(permissions, LibraryPermission, "RPS: Server collection library"))
            return WorldMode::Denied;

        return WorldMode::Service;
    }

    bool CanConvert(Player const& player)
    {
        WorldMode const mode = ResolveWorldMode(player);
        if (mode != WorldMode::Personal && (mode != WorldMode::Service || !ConversionEnabled() || !RpsWorldDecor::Models::Enabled()))
            return false;

        return HasNamedPermission(player.GetSession()->GetRBACData(), rbac::RBAC_PERM_COMMAND_WORLDDECOR_CONVERT,
            "RPS: Server collection convert");
    }

    bool CanEditPermanentGo(Player const& player)
    {
        if (!PermanentGoEnabled() || ResolveWorldMode(player) != WorldMode::Service)
            return false;

        return HasNamedPermission(player.GetSession()->GetRBACData(), rbac::RBAC_PERM_COMMAND_WORLDDECOR_EDITGO,
            "Command: worlddecor editgo");
    }

    bool PrepareGameMasterChange(Player& player, bool on)
    {
        if (player.IsGameMaster() == on || !Enabled() || player.IsLoading())
            return true;

        // MAP cannot revoke WORLD-owned offers. Check the player's local
        // editor mode without reading the catalog's views on this thread.
        if (!IsWorldThread())
        {
            if (GuestEditorEnabled() && player.IsPropertyGuest())
                return false;
            if (HousingCatalogEnabled() && player.GetActivePropertyId())
            {
                Housing const* house = player.GetHousing();
                if (house && (house->GetEditorMode() == HOUSING_EDITOR_MODE_BASIC_DECOR
                    || house->GetEditorMode() == HOUSING_EDITOR_MODE_EXPERT_DECOR))
                    return false;
            }
            return !RpsWorldDecor::Plot::HasProjection(player);
        }

        // Revoke offers even for off/on/off between ticks. Keep pending
        // acknowledgements for writes already submitted by the editor.
        if (GuestEditorEnabled())
            GuestEditor::Leave(player);
        if (HousingCatalogEnabled())
            Catalog::Close(player);

        // SetModeActive also stops the plot and drops the selected object.
        if (RpsWorldDecor::Active(player))
        {
            GameObjectSettingsAdapter::SetModeActive(&player, false);
            ChatHandler(player.GetSession()).SendSysMessage("При смене режима ГМ участок закрывается. Чтобы открыть его снова, введите .worldsettings.");
        }
        return true;
    }
}
