#ifndef RPS_RACIAL_FORM_H
#define RPS_RACIAL_FORM_H

#include "RaceMask.h"

namespace RpsRacialForm
{
    inline constexpr uint32 AlteredForm = 97709;
    inline constexpr uint32 Visage = 372014;

    constexpr bool IsDracthyr(uint8 race)
    {
        return race == RACE_DRACTHYR_ALLIANCE || race == RACE_DRACTHYR_HORDE;
    }

    constexpr uint32 ToggleSpell(uint8 race)
    {
        if (race == RACE_WORGEN)
            return 68996;
        return IsDracthyr(race) ? 351239 : 0;
    }

    // A forced altered form takes priority. Visage also buffs nearby party members.
    constexpr bool UseUnalteredModel(uint8 race, bool altered, bool ownVisage)
    {
        return !altered && (race == RACE_WORGEN || (IsDracthyr(race) && ownVisage));
    }
}

#endif
