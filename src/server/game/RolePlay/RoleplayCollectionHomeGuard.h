#ifndef RPS_COLLECTION_HOME_GUARD_H
#define RPS_COLLECTION_HOME_GUARD_H

#include "RoleplayCollectionHome.h"
#include "RoleplayCollectionHomeScene.h"
#include "RoleplayCollectionMode.h"
#include <algorithm>

namespace RpsCollection::HomeGuard
{
    inline bool Pending(Housing const& house)
    {
        return house.GetPropertyId() && HomesEnabled() && Home::Pending(house.GetPropertyId());
    }

    // The marker survives a disabled feature, a failed collection load and a
    // stale scene kept in memory after a return. A property ID is essential:
    // another house can have an unrelated object with the same low word.
    inline bool Managed(Housing const& house, ObjectGuid guid)
    {
        uint64 const property = house.GetPropertyId();
        if (!property || guid.IsEmpty())
            return false;
        if (auto const* decor = house.GetPlacedDecor(guid); decor && decor->SourceValue == HomeScene::Source)
            return true;
        return HomesEnabled() && Home::Managed(property, guid.GetRawValue(0));
    }

    // Native stack operations mutate every descendant. Validate the entire
    // branch before changing a pose, budget or catalog count.
    inline bool BlocksStack(Housing const& house, ObjectGuid root)
    {
        if (!house.GetPropertyId())
            return false;
        if (Pending(house) || Managed(house, root))
            return true;
        auto const& placed = house.GetPlacedDecorMap();
        for (auto const& [guid, decor] : placed)
        {
            if (decor.ParentDecorGuid.IsEmpty() || !Managed(house, guid))
                continue;
            ObjectGuid parent = decor.ParentDecorGuid;
            for (std::size_t depth = 0; !parent.IsEmpty(); ++depth)
            {
                if (parent == root || depth >= placed.size())
                    return true;
                auto const* item = house.GetPlacedDecor(parent);
                if (!item)
                    return true;
                parent = item->ParentDecorGuid;
            }
        }
        return false;
    }

    inline bool BlocksColumn(Housing const& house, std::vector<Housing::Room const*> const& column)
    {
        if (!house.GetPropertyId())
            return false;
        if (Pending(house))
            return true;
        for (auto const& [guid, decor] : house.GetPlacedDecorMap())
            if (std::ranges::any_of(column, [&](Housing::Room const* room) { return room->Guid == decor.RoomGuid; })
                && Managed(house, guid))
                return true;
        return false;
    }
}

#endif
