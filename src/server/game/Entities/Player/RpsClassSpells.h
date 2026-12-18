#ifndef RPS_CLASS_SPELLS_H
#define RPS_CLASS_SPELLS_H

#include "RpsAppearance.h"
#include "SharedDefines.h"

namespace RpsClassSpells
{
    TC_GAME_API bool Enabled();

    // SKILL_CATEGORY_CLASS also covers mounts and companions. ClassMask can be
    // zero even on actual class abilities, e.g. Call Pet 1.
    constexpr bool IsClassSkill(uint32 skill)
    {
        switch (skill)
        {
            case SKILL_WARRIOR:
            case SKILL_PALADIN:
            case SKILL_HUNTER:
            case SKILL_ROGUE:
            case SKILL_PRIEST:
            case SKILL_DEATH_KNIGHT:
            case SKILL_SHAMAN:
            case SKILL_MAGE:
            case SKILL_WARLOCK:
            case SKILL_MONK:
            case SKILL_DRUID:
            case SKILL_DEMON_HUNTER:
            case SKILL_EVOKER:
                return true;
            default:
                return false;
        }
    }

    // Preserve native acquisition conditions. These exceptions never grant a
    // spell by themselves or bypass level, race or player condition checks.
    constexpr bool Preserve(uint32 spellId)
    {
        switch (spellId)
        {
            case 68996:  // Two Forms
            case 406087: // Calm the Wolf
            case 351239: // Visage
            case 360022: // Chosen Identity
            case 384590:
            case 403617:
            case 768:    // Cat Form
            case 5487:   // Bear Form
            case 783:    // Travel Form
            case 159456: // Travel Form (passive)
            case 276012: // Aquatic Form
            case 276029: // Flight Form
            case 114282: // Treant Form
            case 24858:  // Moonkin Form
            case 197625:
            case 210053: // Mount Form
            case 228545: // Shapeshift
            case 2645:   // Ghost Wolf
            case 125883: // Zen Flight
            case 93321:  // Pet controls
            case 93322:
            case 93375:  // Demon controls
            case 93376:
            case 2641:   // Dismiss Pet
                return true;
            default:
                return (spellId >= 1500001 && spellId <= 1500013) || RpsAppearance::SlotForSpell(spellId);
        }
    }

    // Creation actions and custom starter spells do not carry a skill line.
    TC_GAME_API bool IsBlocked(uint32 spellId, uint8 playerClass);
}

#endif
