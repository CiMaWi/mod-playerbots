/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the harms around an enemy (src/Ai/Steering/EnemyHarmRules.h, awareness-7 AZ9a1): what a strike is, by
// named spell shapes and by random spells against a plain reading, and which harms a search keeps. Each mutant must
// fail. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /O2 /I src/Ai/Steering tests/enemy-harm-selftest.cpp

#define ENEMY_HARM_RULES_MUTANTS

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "EnemyHarmRules.h"

namespace
{
using namespace EnemyHarmRules;

int failed = 0;
int passed = 0;
bool quiet = false;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    if (!quiet)
        std::printf("FAILED: %s\n", what);
}

bool Near(float a, float b) { return std::fabs(a - b) <= 0.01f * std::max(1.0f, std::fabs(b)); }

Effect Make(std::uint32_t effect, std::uint32_t aura, std::uint32_t a, std::uint32_t b, float radius, float amount,
            std::uint32_t periodMs = 0)
{
    Effect made;
    made.effect = effect;
    made.aura = aura;
    made.targetA = a;
    made.targetB = b;
    made.radius = radius;
    made.amount = amount;
    made.periodMs = periodMs;
    return made;
}

SpellFacts Spell(Effect const& one, Effect const& two = {}, std::uint32_t durationMs = 0)
{
    SpellFacts spell;
    spell.durationMs = durationMs;
    spell.effects[0] = one;
    spell.effects[1] = two;
    return spell;
}

constexpr std::uint32_t KNOCK_BACK = 98;
constexpr std::uint32_t DUMMY = 3;
constexpr std::uint32_t PERSISTENT_AREA = 27;
constexpr std::uint32_t SRC = TARGET_SRC_OF_CASTER;
constexpr std::uint32_t DEST = TARGET_DEST_OF_CASTER;
constexpr std::uint32_t AT_SRC = TARGET_SRC_AREA_ENEMY;
constexpr std::uint32_t AT_DEST = TARGET_DEST_AREA_ENEMY;

void Shapes()
{
    Strike const burst = StrikeOf(
        Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, DEST, AT_DEST, 15, 2000), Make(KNOCK_BACK, 0, DEST, AT_DEST, 15, 250)),
        true, 0);
    Check(Near(burst.radius, 15) && Near(burst.damage, 2000) && burst.share == 0, "a burst: its circle and damage");

    Strike const split = StrikeOf(Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, SRC, AT_SRC, 5, 750),
                                        Make(EFFECT_SCHOOL_DAMAGE, 0, TARGET_CASTER, 0, 0, 750)),
                                  true, 0);
    Check(Near(split.radius, 5) && Near(split.damage, 750), "what the caster does to itself is not counted");

    Check(!StrikeOf(Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, TARGET_ENEMY, 0, 20, 100)), false, 0),
          "a strike on one target is none around the caster");
    SpellFacts const onTarget = Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, TARGET_DEST_OF_ENEMY, AT_DEST, 8, 100));
    Check(!StrikeOf(onTarget, false, 0), "a circle around somebody else is none around the caster");
    Check(bool(StrikeOf(onTarget, true, 0)), "the same cast on itself is one");
    Check(!StrikeOf(Spell(Make(DUMMY, 0, SRC, AT_SRC, 20, 500)), true, 0), "a dummy's harm is not read");
    Check(!StrikeOf(Spell(Make(PERSISTENT_AREA, AURA_PERIODIC_DAMAGE, DEST, AT_DEST, 5, 350, 1000)), true, 0),
          "a cloud left on the ground is the ground search's");
    Check(!StrikeOf(Spell(Make(EFFECT_APPLY_AURA, 31, SRC, AT_SRC, 10, 50)), true, 0), "a harmless aura is none");

    Strike const lasting =
        StrikeOf(Spell(Make(EFFECT_APPLY_AURA, AURA_PERIODIC_DAMAGE, SRC, AT_SRC, 8, 80, 2000), {}, 30000), true, 0);
    Check(Near(lasting.damage, 80.0f * 3), "a lasting harm: its ticks within TICKS_MAX_MS");
    Check(Near(StrikeOf(Spell(Make(EFFECT_WEAPON_PERCENT_DAMAGE, 0, SRC, AT_SRC, 8, 150)), true, 200).damage, 300),
          "a share of the weapon's damage");
    Check(Near(StrikeOf(Spell(Make(EFFECT_WEAPON_DAMAGE, 0, SRC, AT_SRC, 8, 100)), true, 200).damage, 300),
          "the weapon's damage and more");
    Check(Near(DamageOf(StrikeOf(Spell(Make(EFFECT_INSTAKILL, 0, SRC, AT_SRC, 8, 0)), true, 0), 5000), 5000),
          "a kill is the whole health");

    SpellFacts const inner = Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, SRC, AT_SRC, 10, 400));
    Effect chain = Make(EFFECT_TRIGGER_SPELL, 0, TARGET_CASTER, 0, 0, 0);
    chain.triggered = &inner;
    Check(Near(StrikeOf(Spell(chain), true, 0).radius, 10), "a spell cast at once by the first counts");

    // A pulse: the aura's own effect has another radius than the spell it repeats
    Effect aura = Make(EFFECT_APPLY_AURA, 23, SRC, 30, 10, 0, 3000);
    SpellFacts const small = Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, SRC, AT_SRC, 5, 8));
    aura.triggered = &small;
    Check(Near(PulseOf(aura, 0).radius, 5), "a pulse's radius is that of the effect that harms");
    Check(Near(PulseOf(Make(EFFECT_APPLY_AREA_AURA_ENEMY, AURA_PERIODIC_DAMAGE, 1, 0, 10, 3500, 2000), 0).damage, 3500),
          "an area aura's tick");
    Check(!PulseOf(Make(EFFECT_APPLY_AURA, AURA_PERIODIC_DAMAGE, 1, 0, 10, 3500, 2000), 0),
          "a harm on the bearer alone is no pulse");

    Check(SearchDue(SEARCH_MS), "a search is due after SEARCH_MS");
    Check(!SearchDue(SEARCH_MS - 1), "at most one search in SEARCH_MS");
    Check(Matters(20, 0, 5) && !Matters(20.1f, 0, 5), "near the edge");
    Check(!Matters(5, 0, RADIUS_MAX_YARDS + 1) && !Matters(5, 0, 0), "a circle nobody can leave, and none");
    Check(!Matters(3, 9, 8) && !Matters(3, -9, 8), "another floor");
}

// Random spells against a plain reading: which effects harm whom, written out anew
void RandomSpells(std::mt19937& random, int rounds)
{
    std::vector<std::uint32_t> const effects = {1, 2, 3, 6, 7, 9, 17, 27, 28, 31, 58, 77, 98, 121, 129};
    std::vector<std::uint32_t> const auras = {0, 3, 23, 31, 53, 89};
    std::vector<std::uint32_t> const targets = {0, 1, 6, 7, 15, 16, 18, 22, 25, 30, 46, 53, 63, 73, 104};
    auto const pick = [&](std::vector<std::uint32_t> const& from)
    { return from[std::uniform_int_distribution<std::size_t>(0, from.size() - 1)(random)]; };
    std::uniform_real_distribution<float> yards(1, 30);
    bool radiusOf = true;
    bool harmsSome = true;
    bool noneMissed = true;
    for (int round = 0; round < rounds; ++round)
    {
        SpellFacts spell;
        spell.durationMs = 4000;
        for (Effect& effect : spell.effects)
            effect = Make(pick(effects), pick(auras), pick(targets), pick(targets), yards(random), 100, 1000);
        bool const onSelf = random() % 2;
        float widest = 0;
        for (Effect const& e : spell.effects)
        {
            bool const lasting = e.effect == 6 && (e.aura == 3 || e.aura == 53 || e.aura == 89);
            bool const harms = lasting || e.effect == 1 || e.effect == 2 || e.effect == 7 || e.effect == 9 ||
                               e.effect == 17 || e.effect == 31 || e.effect == 58 || e.effect == 121;
            bool const own = e.targetA == 0 || e.targetA == 1 || e.targetA == 18 || e.targetA == 22;
            bool const his = e.targetA == 6 || e.targetA == 25 || e.targetA == 53 || e.targetA == 63;
            bool const around = e.targetA == 15 || e.targetA == 16 ||
                                ((e.targetB == 15 || e.targetB == 16) && (own || (his && onSelf)));
            if (harms && around)
                widest = std::max(widest, e.radius);
        }
        Strike const strike = StrikeOf(spell, onSelf, 100);
        radiusOf = radiusOf && strike.radius == widest;
        noneMissed = noneMissed && bool(strike) == (widest > 0);
        harmsSome = harmsSome && (!strike || DamageOf(strike, 1000) > 0);

        Effect aura = Make(EFFECT_APPLY_AURA, 23, 1, 0, yards(random), 0, 1000);
        aura.triggered = &spell;
        Strike const pulse = PulseOf(aura, 100);
        Strike const self = StrikeOf(spell, true, 100);
        radiusOf = radiusOf && pulse.radius == self.radius;
    }
    Check(radiusOf, "random spells: the radius is the widest harming effect's");
    Check(noneMissed, "random spells: a strike exactly where an effect harms around the caster");
    Check(harmsSome, "random spells: a strike has a damage");
}

void RandomKeeps(std::mt19937& random, int rounds)
{
    std::uniform_real_distribution<float> far(0, 45);
    std::uniform_real_distribution<float> radius(2, 20);
    bool nearest = true;
    for (int round = 0; round < rounds; ++round)
    {
        Harms harms;
        std::vector<float> edges;
        std::size_t const count = random() % 25;
        for (std::size_t i = 0; i < count; ++i)
        {
            Harm harm;
            harm.enemyId = i + 1;
            harm.radius = radius(random);
            float const yards = far(random);
            edges.push_back(yards - harm.radius);
            harms.Add(harm, yards);
        }
        std::vector<float> sorted = edges;
        std::sort(sorted.begin(), sorted.end());
        nearest = nearest && harms.count == std::min(count, HARMS_MAX);
        for (std::size_t i = 0; i < harms.count; ++i)
            nearest = nearest && harms.edge[i] == sorted[i] && edges[harms.each[i].enemyId - 1] == sorted[i];
    }
    Check(nearest, "random harms: the nearest edges are kept, in order");
}

void All()
{
    std::mt19937 random(7);
    Shapes();
    RandomSpells(random, 20000);
    RandomKeeps(random, 5000);
}
}  // namespace

int main()
{
    All();
    int const honestPassed = passed;
    int honestFailed = failed;

    struct Named
    {
        Mutant mutant;
        char const* name;
    };
    quiet = true;
    int caught = 0;
    int mutants = 0;
    for (Named const& each : {Named{Mutant::RadiusFromAura, "RadiusFromAura"}, Named{Mutant::AnyTarget, "AnyTarget"},
                              Named{Mutant::FarCentre, "FarCentre"}, Named{Mutant::KeepsFirst, "KeepsFirst"},
                              Named{Mutant::TicksIgnored, "TicksIgnored"}})
    {
        failed = 0;
        mutant = each.mutant;
        All();
        ++mutants;
        caught += failed > 0;
        std::printf("mutant %s: %s (%d checks)\n", each.name, failed ? "caught" : "NOT CAUGHT", failed);
    }
    mutant = Mutant::None;
    honestFailed += mutants - caught;

    SpellFacts const spell = Spell(Make(EFFECT_SCHOOL_DAMAGE, 0, SRC, AT_SRC, 5, 8));
    Effect aura = Make(EFFECT_APPLY_AURA, 23, 1, 0, 0, 0, 3000);
    aura.triggered = &spell;
    constexpr int TIMES = 2000000;
    float sum = 0;
    auto const from = std::chrono::steady_clock::now();
    for (int i = 0; i < TIMES; ++i)
    {
        aura.amount = static_cast<float>(i);
        sum += PulseOf(aura, static_cast<float>(i)).radius;
    }
    double const ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / TIMES;
    std::printf("one pulse read: %.1f ns (%.0f)\n", ns, sum);
    std::printf("enemy-harm: %d passed, %d failed, mutants %d of %d caught\n", honestPassed, honestFailed, caught,
                mutants);
    return honestFailed ? 1 : 0;
}
