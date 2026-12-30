#ifndef RPS_ROLEPLAY_COLLECTION_MODE_H
#define RPS_ROLEPLAY_COLLECTION_MODE_H

#include "Define.h"

class Player;

namespace RpsCollection
{
    enum class WorldMode : uint8 { Legacy, Personal, Service, Denied };

    // Startup settings. A missing store or a denied action cannot re-enable legacy writes.
    TC_GAME_API bool Enabled();
    TC_GAME_API bool LibraryEnabled();
    TC_GAME_API bool ConversionEnabled();
    TC_GAME_API bool HomesEnabled();
    TC_GAME_API bool HousingCatalogEnabled();
    TC_GAME_API bool GuestMoveEnabled();
    TC_GAME_API bool GuestEditorEnabled();
    TC_GAME_API bool GuestEditorLocksEnabled();
    TC_GAME_API bool PermanentGoEnabled();
    TC_GAME_API bool LegacyGoEnabled();

    // Only the world loop binds itself. MAP callbacks must queue editor work.
    void BindWorldThread();
    TC_GAME_API bool IsWorldThread();

    // WORLD only. Resolve the source on every action. The editor still checks
    // its active session, map, phase, layers and the target placement.
    TC_GAME_API WorldMode ResolveWorldMode(Player const& player);

    // Both explicit form changes require CanConvert. Creating a GO also
    // requires ConversionEnabled. A direct return to storage needs neither.
    TC_GAME_API bool CanConvert(Player const& player);

    // The plot must also check ownership and that the spawn is a permanent service GO.
    TC_GAME_API bool CanEditPermanentGo(Player const& player);

    // Called before changing GM flags. Only WORLD can retire a live editor.
    TC_GAME_API bool PrepareGameMasterChange(Player& player, bool on);
}

#endif
