#ifndef RPS_FIRST_LOGIN_PET_H
#define RPS_FIRST_LOGIN_PET_H

#include "SpellInfo.h"

namespace RpsFirstLoginPet
{
    // Only for playercreateinfo_cast_spell. Never change a saved pet or block a later manual cast.
    inline uint32 Resolve(bool disableAutomaticClassSpells, uint8 playerClass, SpellInfo const& spell)
    {
        if (!disableAutomaticClassSpells || (playerClass != CLASS_HUNTER && playerClass != CLASS_WARLOCK))
            return spell.Id;

        if (!spell.HasEffect(SPELL_EFFECT_SUMMON_PET) && !spell.HasEffect(SPELL_EFFECT_CREATE_TAMED_PET))
            return spell.Id;

        // The Dracthyr hunter starter spell also plays the intro. Preserve its configured trigger only.
        if (spell.Id == 464086)
            for (SpellEffectInfo const& effect : spell.GetEffects())
                if (effect.IsEffect(SPELL_EFFECT_TRIGGER_SPELL) && effect.TriggerSpell == 465698)
                    return effect.TriggerSpell;

        return 0;
    }
}

#endif
