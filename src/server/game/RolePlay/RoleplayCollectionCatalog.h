#ifndef RPS_ROLEPLAY_COLLECTION_CATALOG_H
#define RPS_ROLEPLAY_COLLECTION_CATALOG_H

#include "RoleplayCollectionCatalogKeys.h"

class Housing;
class Player;
namespace Battlenet { class Account; }

namespace RpsCollection::Catalog
{
    // The marker distinguishes collection copies from native GUIDs in the
    // same numeric range. A placed copy also retains its marker.
    bool IsStorageEntry(Battlenet::Account const& account, ObjectGuid guid);

    // MAP preload may only bound the local account fragment. WORLD also
    // reconciles collection offers before Housing sends the update.
    void Populate(Player& player, Housing& house);

    // WORLD only. A committed placement needs a send even if its old
    // offer GUID was reused and there were no other catalog changes.
    void SendPlacementUpdate(Player& player, Housing& house, bool removed);
    void Refresh(Player& player);
    void Close(Player& player);
    void Update();

    // Validation only. The shared ledger reserves the copy during submit.
    uint64 Resolve(Player& player, Housing const& house, ObjectGuid guid);
    // WORLD only. A command may place a hidden copy. It can reuse only this
    // copy's current offer, otherwise its new GUID is not a placement offer.
    ObjectGuid PlacementKey(Player& player, Housing const& house, uint64 itemId, uint32 clientEntry);
    // An entry-only client poll may reuse an existing free offer. No mint or debit.
    ObjectGuid Redeem(Player& player, Housing const& house, uint32 decorEntry);
}

#endif
