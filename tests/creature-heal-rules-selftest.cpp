/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of which creature casts are heals and how much a second they give
// (src/Ai/Base/Value/CreatureHealRules.h, class-combat-3 KE2h). Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value tests/creature-heal-rules-selftest.cpp

#include <cmath>
#include <cstdio>

#include "CreatureHealRules.h"

namespace
{
using namespace CreatureHealRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

bool Near(float got, float want) { return std::fabs(got - want) < 0.1f; }

constexpr Healer healer{20, 10000.0f};

Effect Direct(std::int32_t amount, std::uint32_t targetA = 21)
{
    Effect effect;
    effect.effect = EFFECT_HEAL;
    effect.basePoints = amount;
    effect.targetA = targetA;
    return effect;
}

SpellFacts Spell(Effect const& effect)
{
    SpellFacts spell;
    spell.effects[0] = effect;
    return spell;
}

float Scripted(SpellFacts const& spell, std::int32_t repeatMs, bool scriptSelf = false)
{
    return HealPerSecond(spell, healer, {true, scriptSelf, repeatMs});
}

void Rates()
{
    Check(RepeatMs(EVENT_UPDATE_IC, true, 8000, 12000) == 10000, "repeat: the mean");
    Check(RepeatMs(74, true, 8000, 12000) == 10000, "repeat: friendly health pct");
    Check(RepeatMs(4, true, 8000, 12000) == 0, "repeat: an aggro event has none");
    Check(RepeatMs(EVENT_UPDATE_IC, false, 8000, 12000) == 0, "repeat: not repeatable");

    Check(Near(Scripted(Spell(Direct(500)), 10000), 50.0f), "500 every 10 s");

    SpellFacts slow = Spell(Direct(500));
    slow.castMs = 3000;
    Check(Near(Scripted(slow, 1000), 166.7f), "cast time longer than the repeat");

    SpellFacts cooled = Spell(Direct(500));
    cooled.cooldownMs = 20000;
    Check(Near(Scripted(cooled, 10000), 25.0f), "cooldown longer than the repeat");

    Effect tick;
    tick.effect = EFFECT_APPLY_AURA;
    tick.aura = AURA_PERIODIC_HEAL;
    tick.targetA = 21;
    tick.basePoints = 100;
    tick.amplitudeMs = 3000;
    SpellFacts periodic = Spell(tick);
    periodic.durationMs = 15000;
    Check(Near(Scripted(periodic, 6000), 33.3f), "periodic: 500 over 15 s");

    Effect percent;
    percent.effect = EFFECT_HEAL_PCT;
    percent.targetA = 21;
    percent.basePoints = 20;
    Check(Near(Scripted(Spell(percent), 0), 66.7f), "20 percent of health, no repeat: 30 s");

    Effect full;
    full.effect = EFFECT_HEAL_MAX_HEALTH;
    full.targetA = 21;
    Check(Near(Scripted(Spell(full), 0), 333.3f), "full heal");

    Check(Near(HealPerSecond(Spell(Direct(500)), healer, {false, false, 0}), 50.0f), "template spell: 10 s");

    Effect rolled = Direct(99);
    rolled.dieSides = 1;
    rolled.perLevel = 10.0f;
    SpellFacts leveled = Spell(rolled);
    leveled.baseLevel = 10;
    leveled.spellLevel = 10;
    leveled.maxLevel = 15;
    Check(Near(Scripted(leveled, 10000), 15.0f), "die and levels, clamped at the spell's max level");

    Check(Near(Scripted(Spell(Direct(0)), 10000), HEAL_UNREAD), "amount 0 is unread");
}

void SelfRule()
{
    Check(Scripted(Spell(Direct(500, TARGET_CASTER)), 10000) == 0.0f, "caster only");
    Check(Scripted(Spell(Direct(500, 21)), 10000, true) == 0.0f, "script casts it on itself");
    Check(Scripted(Spell(Direct(500, 21)), 10000, false) > 0.0f, "cast on another counts");

    Effect chain = Direct(500, 21);
    chain.chainTargets = 3;
    Check(Scripted(Spell(chain), 10000, true) > 0.0f, "chain heal cast on self counts");

    Effect area = Direct(500, 22);
    area.targetB = 30;
    Check(Scripted(Spell(area), 10000, true) > 0.0f, "area heal cast on self counts");
}

void TriggersAndSeveral()
{
    SpellFacts const inner = Spell(Direct(300, 21));
    Effect trigger;
    trigger.effect = EFFECT_TRIGGER_SPELL;
    trigger.targetA = 21;
    trigger.triggered = &inner;
    Check(Near(Scripted(Spell(trigger), 10000), 30.0f), "triggered heal");

    Effect periodicTrigger;
    periodicTrigger.effect = EFFECT_APPLY_AURA;
    periodicTrigger.aura = AURA_PERIODIC_TRIGGER_SPELL;
    periodicTrigger.targetA = TARGET_CASTER;
    periodicTrigger.amplitudeMs = 2000;
    periodicTrigger.triggered = &inner;
    SpellFacts channel = Spell(periodicTrigger);
    channel.durationMs = 10000;
    Check(Near(Scripted(channel, 1000), 150.0f), "periodic trigger: five ticks over its duration");

    SpellFacts const selfInner = Spell(Direct(300, TARGET_CASTER));
    trigger.triggered = &selfInner;
    Check(Scripted(Spell(trigger), 10000) == 0.0f, "triggered self heal");

    SpellFacts both = Spell(Direct(200));
    both.effects[1] = Direct(300);
    Check(Near(Scripted(both, 10000), 50.0f), "a spell's direct heals add up");

    Check(Near(Stronger(Stronger(0.0f, 20.0f), 50.0f), 50.0f) && Near(Stronger(50.0f, 20.0f), 50.0f),
          "two heals: the larger");

    Effect damage = Direct(500);
    damage.effect = 2;
    Check(Scripted(Spell(damage), 10000) == 0.0f, "no heal effect");
}
}  // namespace

int main()
{
    Rates();
    SelfRule();
    TriggersAndSeveral();
    std::printf("creature-heal-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
