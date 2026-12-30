#pragma once

#include "HousingDefines.h"

namespace RpsHousing
{
    // 12.1.5.70575 added MessageTooLong at 71. Map only at the packet boundary.
    // Once the core enum includes that value, the conversion becomes identity.
    constexpr uint8 WireResult(HousingResult result)
    {
        static_assert(HOUSING_RESULT_MISSING_CORE_FIXTURE == 71 || HOUSING_RESULT_MISSING_CORE_FIXTURE == 72);
        constexpr bool NeedsMessageSlot = HOUSING_RESULT_MISSING_CORE_FIXTURE == 71;
        return uint8(result) + (NeedsMessageSlot && result >= HOUSING_RESULT_MISSING_CORE_FIXTURE
            && result <= HOUSING_RESULT_UNLOCK_OPERATION_FAILED);
    }
}
