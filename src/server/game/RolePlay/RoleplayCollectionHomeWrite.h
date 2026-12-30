#ifndef RPS_ROLEPLAY_COLLECTION_HOME_WRITE_H
#define RPS_ROLEPLAY_COLLECTION_HOME_WRITE_H

#include "DatabaseEnvFwd.h"
#include "Define.h"

namespace RpsCollection { struct Item; struct Scope; }

namespace RpsCollection::HomeWrite
{
    // Owner edits only. Append the matching guarded rps_property_decor mutation
    // immediately afterwards in the same session-bound Characters transaction.
    void Append(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor, uint64 nonce);
    // Only the payment-checked path may replace the three channels.
    void AppendDye(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor, uint64 nonce);

    // The caller must revalidate the active visit immediately before submission.
    // Guests may only move a placed copy. The receipt belongs to the guest.
    void AppendGuest(CharacterDatabaseTransaction const& tx, Item const& previous, Item const& next, uint64 actor,
        uint64 nonce, uint64 grantRevision);

    // Shared with grant writes. Validate the placed item and owner first, then
    // lock in order: home, item, placement, grant. The owner is always the placer.
    void LockHome(CharacterDatabaseTransaction const& tx, Scope const& home, uint64 actor, uint32 account);
    void LockPlacement(CharacterDatabaseTransaction const& tx, Item const& old);
}

#endif
