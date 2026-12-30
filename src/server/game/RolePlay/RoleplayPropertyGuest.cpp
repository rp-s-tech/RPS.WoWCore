#include "RoleplayPropertyGuest.h"

#include "CharacterCache.h"
#include "HouseInteriorMap.h"
#include "Housing.h"
#include "MapManager.h"
#include "Player.h"
#include "RoleplayProperty.h"

std::unique_ptr<Housing> RpsProperty::Guest::Create(Record const& record)
{
    if (!Enabled() || !record.Id || !record.Owner || !record.Account || !record.Profile || record.Profile > 63
        || (record.MapId != HOUSE_INTERIOR_MAP_ID && (record.MapId != MapManager::PropertyWmoMapId || !WmoEnabled())))
        return nullptr;

    // The true owner can be offline. Never give the snapshot a visitor's session,
    // account storage, collection rewards or a place among their writable houses.
    auto layout = std::make_unique<Housing>(nullptr, ObjectGuid::Create<HighGuid::Player>(record.Owner));
    layout->_propertySnapshotAccount = record.Account;
    return layout;
}

Housing const* HouseInteriorMap::GetLayoutForSpawn() const
{
    if (_propertyId && _loadingPlayer && _loadingPlayer->IsPropertyGuest())
        return _loadingPlayer->GetGuestPropertyScene(_propertyId);
    return GetOwnerHousing();
}

bool HouseInteriorMap::AddPropertyGuest(Player* player, bool initPlayer)
{
    Housing const* layout = player->GetGuestPropertyScene(_propertyId);
    if (!layout || !layout->GetPropertySnapshotAccount() || layout->GetOwnerGuid() != _owner)
    {
        ScheduleUnloadWhenEmpty();
        return false;
    }

    // The first occupant builds the shared map. Later arrivals reuse the objects
    // already visible there, including any edits made since the snapshot was read.
    int32 faction = sCharacterCache->GetCharacterTeamByGuid(_owner) == HORDE
        ? NEIGHBORHOOD_FACTION_HORDE : NEIGHBORHOOD_FACTION_ALLIANCE;
    _loadingPlayer = player;
    bool formed = FormLayout(layout, faction);
    _loadingPlayer = nullptr;
    if (!formed || (IsCustomPropertyInterior() && _propertyWmoGuid.IsEmpty())
        || !Map::AddPlayerToMap(player, initPlayer))
    {
        ScheduleUnloadWhenEmpty();
        return false;
    }

    // No owner mirrors, storage population, tutorial, starter grants or editor state.
    player->SendUpdateWorldState(WORLDSTATE_HOUSING_INTERIOR, 1);
    return true;
}
