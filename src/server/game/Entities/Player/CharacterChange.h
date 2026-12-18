/*
 * This file is part of the TrinityCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef TRINITY_CHARACTER_CHANGE_H
#define TRINITY_CHARACTER_CHANGE_H

#include "DB2Stores.h"
#include "Player.h"
#include "PreparedStatement.h"

namespace CharacterChange
{
    constexpr AtLoginFlags Services = AtLoginFlags(AT_LOGIN_CUSTOMIZE | AT_LOGIN_CHANGE_FACTION | AT_LOGIN_CHANGE_RACE);

    constexpr bool IsEligible(uint8 level, uint8 playerClass, uint32 mapId, bool restrictedMap)
    {
        return level >= 10 && !restrictedMap && (playerClass != CLASS_DEATH_KNIGHT || (level >= 60 && mapId != 609));
    }

    inline bool IsEligible(uint8 level, uint8 playerClass, uint32 mapId)
    {
        MapEntry const* map = sMapStore.LookupEntry(mapId);
        return IsEligible(level, playerClass, mapId, map && map->GetFlags().HasFlag(MapFlags::NoRaceChangeOnThisMap));
    }

    // Match the service shown in the character list when legacy flags overlap.
    constexpr bool CanApply(uint16 flags, AtLoginFlags requested)
    {
        if (flags & AT_LOGIN_CUSTOMIZE)
            return false;
        if (flags & AT_LOGIN_CHANGE_FACTION)
            return requested == AT_LOGIN_CHANGE_FACTION;
        return (flags & AT_LOGIN_CHANGE_RACE) && requested == AT_LOGIN_CHANGE_RACE;
    }

    inline void BindRaceUpdate(PreparedStatementBase& stmt, uint8 race, uint8 gender, uint64 guid)
    {
        stmt.setUInt8(0, race);
        stmt.setUInt8(1, gender);
        stmt.setUInt16(2, PLAYER_EXTRA_HAS_RACE_CHANGED);
        stmt.setUInt64(3, guid);
    }
}

#endif
