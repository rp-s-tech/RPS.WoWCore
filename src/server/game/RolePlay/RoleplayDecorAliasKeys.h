#ifndef RPS_ROLEPLAY_DECOR_ALIAS_KEYS_H
#define RPS_ROLEPLAY_DECOR_ALIAS_KEYS_H

#include "DB2Structure.h"
#include "HousingDefines.h"
#include <set>
#include <vector>

namespace RpsWorldDecor::Plot
{
    // Startup only. The client can index the original files before applying
    // overrides and removals. Keep the union of occupied keys, not row pointers.
    struct DecorAliasKeys
    {
        static constexpr uint32 Offset = 32768;
        std::set<uint32> DecorIds;
        std::set<int32> Orders;
        std::set<uint32> SlotIds;
        std::set<uint32> BlockedSlots;

        void Reserve(HouseDecorEntry const& row)
        {
            DecorIds.insert(uint32(row.ID));
            Orders.insert(int32(row.OrderIndex));
        }

        void Reserve(DecorDyeSlotEntry const& row)
        {
            SlotIds.insert(uint32(row.ID));
            // Even an orphan child would attach to a new visual with this
            // parent. Do not mix its order/channel keys into a private group.
            if (row.HouseDecorID > 0)
                DecorIds.insert(uint32(row.HouseDecorID));
        }

        // Validate the entire parent before publishing its first slot. A
        // collision must never leave a partial palette or renumber a channel.
        bool PlanSlots(uint32 original, uint32 visual, std::vector<DecorDyeSlotEntry> const& source,
            std::vector<DecorDyeSlotEntry>& output)
        {
            if (!original || original >= Offset || visual != original + Offset || DecorIds.contains(visual)
                || source.empty() || source.size() > MAX_HOUSING_DYE_SLOTS)
                return false;

            std::set<uint32> ids;
            std::set<int32> orders, channels;
            for (auto const& slot : source)
            {
                if (!slot.ID || slot.ID >= Offset || slot.HouseDecorID != int32(original)
                    || slot.Channel < 0 || uint32(slot.Channel) >= MAX_HOUSING_DYE_SLOTS
                    || slot.OrderIndex < 0 || slot.DyeColorCategoryID < 0
                    || BlockedSlots.contains(uint32(slot.ID)) || SlotIds.contains(slot.ID + Offset)
                    || !ids.insert(slot.ID + Offset).second
                    || !orders.insert(int32(slot.OrderIndex)).second || !channels.insert(int32(slot.Channel)).second)
                    return false;
            }

            SlotIds.insert(ids.begin(), ids.end());
            DecorIds.insert(visual);
            for (auto slot : source)
            {
                slot.ID += Offset;
                slot.HouseDecorID = int32(visual);
                output.push_back(slot);
            }
            return true;
        }
    };
}

#endif
