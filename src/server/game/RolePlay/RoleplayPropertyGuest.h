#ifndef RPS_ROLEPLAY_PROPERTY_GUEST_H
#define RPS_ROLEPLAY_PROPERTY_GUEST_H

#include "Define.h"
#include <memory>

class Housing;
namespace RpsCollection::HomeScene { struct Change; }

namespace RpsProperty
{
    struct Record;

    struct TC_GAME_API Guest
    {
        // The visitor does not own this snapshot. Bind and load it like the owner's
        // scene, then expose only a const view for rendering and context packets.
        static std::unique_ptr<Housing> Create(Record const& record);

        // WORLD only, after confirmation. No account data is copied into a visit.
        static void SyncDecor(RpsCollection::HomeScene::Change const& change);
    };
}

#endif
