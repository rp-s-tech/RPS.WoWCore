#include "RpsFirstLoginPet.h"
#include "tc_catch2.h"

namespace
{
    uint32 LoginCast(uint8 playerClass, uint32 id, SpellEffects effect, uint32 trigger = 0, bool disable = true)
    {
        SpellNameEntry name{};
        name.ID = id;
        std::vector<SpellEffectEntry> effects(trigger ? 2 : 1);
        effects[0].Effect = effect;
        if (trigger)
        {
            effects[1].EffectIndex = 1;
            effects[1].Effect = SPELL_EFFECT_TRIGGER_SPELL;
            effects[1].EffectTriggerSpell = trigger;
        }
        SpellInfo spell(&name, DIFFICULTY_NONE, effects);
        return RpsFirstLoginPet::Resolve(disable, playerClass, spell);
    }
}

TEST_CASE("RP first login suppresses direct warlock summons without touching pet controls", "[rps-pet]")
{
    CHECK(LoginCast(CLASS_WARLOCK, 688, SPELL_EFFECT_SUMMON_PET) == 0);
    CHECK(LoginCast(CLASS_WARLOCK, 697, SPELL_EFFECT_SUMMON_PET) == 0);
    CHECK(LoginCast(CLASS_WARLOCK, 93376, SPELL_EFFECT_ALLOW_CONTROL_PET) == 93376);
    CHECK(LoginCast(CLASS_WARLOCK, 688, SPELL_EFFECT_SUMMON_PET, 0, false) == 688);
}

TEST_CASE("RP first login skips racial hunter pets but preserves the Dracthyr cinematic", "[rps-pet]")
{
    CHECK(LoginCast(CLASS_HUNTER, 883, SPELL_EFFECT_SUMMON_PET) == 0);
    CHECK(LoginCast(CLASS_HUNTER, 312338, SPELL_EFFECT_CREATE_TAMED_PET) == 0);
    CHECK(LoginCast(CLASS_HUNTER, 464086, SPELL_EFFECT_CREATE_TAMED_PET, 465698) == 465698);
    CHECK(LoginCast(CLASS_HUNTER, 464086, SPELL_EFFECT_CREATE_TAMED_PET, 465698, false) == 464086);
    CHECK(LoginCast(CLASS_HUNTER, 464086, SPELL_EFFECT_CREATE_TAMED_PET) == 0);
    CHECK(LoginCast(CLASS_HUNTER, 2641, SPELL_EFFECT_DISMISS_PET) == 2641);
}

TEST_CASE("RP first login leaves other classes, companions and appearance effects alone", "[rps-pet]")
{
    CHECK(LoginCast(CLASS_DEATH_KNIGHT, 123, SPELL_EFFECT_SUMMON_PET) == 123);
    CHECK(LoginCast(CLASS_HUNTER, 123, SPELL_EFFECT_SUMMON) == 123);
    CHECK(LoginCast(CLASS_WARLOCK, 1500030, SPELL_EFFECT_APPLY_AURA) == 1500030);
}
