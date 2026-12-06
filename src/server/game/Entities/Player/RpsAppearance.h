#ifndef RPS_APPEARANCE_H
#define RPS_APPEARANCE_H

#include "Define.h"
#include <array>

namespace RpsAppearance
{
    inline constexpr std::array<uint32, 3> SpellIds = { 1500030, 1500031, 1500032 };

    constexpr uint8 SlotForSpell(uint32 spellId)
    {
        for (uint8 slot = 1; slot <= SpellIds.size(); ++slot)
            if (SpellIds[slot - 1] == spellId)
                return slot;
        return 0;
    }

    struct Slot
    {
        uint32 Morph = 0;
        float Scale = 0.0f;
        uint32 VisualKit = 0;
    };

    constexpr uint8 SelectSlot(uint8 active, uint8 requested, uint32 morph)
    {
        if (!morph)
            return active;
        return active == requested ? 0 : requested;
    }
}

#endif
