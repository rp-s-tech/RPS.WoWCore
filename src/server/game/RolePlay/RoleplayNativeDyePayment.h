#pragma once

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "HousingDefines.h"
#include <functional>
#include <string>

class Housing;
class ObjectGuid;
class Player;
namespace WorldPackets::Housing { class HousingDecorSetDyeSlots; }

namespace RpsCollection::NativeDyes
{
    // MAP and WORLD. Register a full save before it snapshots the scene.
    // Only the returned physical decor ID belongs to an in-flight dye write.
    uint64 TrackSave(Housing const& house, CharacterDatabaseTransaction const& tx, bool* skipStock = nullptr);
    // A batched mutation may append more rows to its own transaction.
    bool Saving(Housing const& house, CharacterDatabaseTransaction const& except = {});
    bool Pending(Housing const& house);
    bool BusyCharacter(uint64 owner);
    // Called after the normal ownership and managed-decor checks. UNLOCK
    // can release only this editor's exact selection during a pending write.
    bool Selection(Housing const& house, ObjectGuid guid, bool locked);

    // MAP and WORLD. Passive rewards must survive a busy editor. The queue
    // stages them on the last confirmed inventory, even after the player left.
    HousingResult QueueGrant(Housing const& house, uint32 entry, uint8 source, std::string value);

    // WORLD only. The callback runs synchronously on a private draft.
    void Place(Player& player, Housing& house, ObjectGuid guid, std::function<HousingResult(Housing&)> const& stage);
    void Remove(Player& player, Housing& house, ObjectGuid guid);

    // WORLD only. Reuse the handler's current authorization after an inventory flush.
    using CanEdit = bool (*)(Player*, Housing const*);
    bool Handle(Player& player, Housing& house, WorldPackets::Housing::HousingDecorSetDyeSlots const& packet, CanEdit canEdit);
    void Update();
}
