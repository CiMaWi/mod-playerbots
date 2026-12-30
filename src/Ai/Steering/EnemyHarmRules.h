/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYHARMRULES_H
#define _PLAYERBOT_ENEMYHARMRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// The two dangers around an enemy (AZ9): a strike its running aura repeats around it, and a strike its death casts
// around it. What a strike is, read from spell facts, and which harms a search keeps. Game-free; EnemyHarms.cpp reads
// the spells, the scripts and the units. Proven by tests/enemy-harm-selftest.cpp under its mutants.
// - Only an effect that harms is a strike: a dummy or a script effect is not read. What a script casts is learned when
//   it is seen (EnemyHarmLearning.h)
// - The radius is that of the effect that harms, never that of the aura that repeats it
// - An area a strike leaves on the ground is no strike: FightAreas finds the ground area itself
namespace EnemyHarmRules
{
#ifdef ENEMY_HARM_RULES_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    RadiusFromAura,  // the radius of the aura's own effect, not of the effect that harms
    AnyTarget,       // a strike on one target counts as one around the caster
    FarCentre,       // a strike around the target of a cast on somebody else counts as one around the caster
    KeepsFirst,      // a full list keeps the first harms, not the nearest
    TicksIgnored,    // a lasting harm counts as one tick
    AnyUpdate,       // a strike of an earlier update counts as the death's own
    OwnHandCounts,   // a creature that kills itself teaches what its death does
    NeverForgets     // a death without a strike takes nothing back
};
inline Mutant mutant = Mutant::None;
#endif

// The core's numbers; EnemyHarms.cpp asserts they still agree
constexpr std::uint32_t EFFECT_INSTAKILL = 1;
constexpr std::uint32_t EFFECT_SCHOOL_DAMAGE = 2;
constexpr std::uint32_t EFFECT_APPLY_AURA = 6;
constexpr std::uint32_t EFFECT_ENVIRONMENTAL_DAMAGE = 7;
constexpr std::uint32_t EFFECT_HEALTH_LEECH = 9;
constexpr std::uint32_t EFFECT_WEAPON_DAMAGE_NOSCHOOL = 17;
constexpr std::uint32_t EFFECT_WEAPON_PERCENT_DAMAGE = 31;
constexpr std::uint32_t EFFECT_WEAPON_DAMAGE = 58;
constexpr std::uint32_t EFFECT_TRIGGER_SPELL = 64;
constexpr std::uint32_t EFFECT_NORMALIZED_WEAPON_DAMAGE = 121;
constexpr std::uint32_t EFFECT_APPLY_AREA_AURA_ENEMY = 129;
constexpr std::uint32_t AURA_PERIODIC_DAMAGE = 3;
constexpr std::uint32_t AURA_PERIODIC_LEECH = 53;
constexpr std::uint32_t AURA_PERIODIC_DAMAGE_PERCENT = 89;
constexpr std::uint32_t TARGET_NONE = 0;
constexpr std::uint32_t TARGET_CASTER = 1;
constexpr std::uint32_t TARGET_ENEMY = 6;
constexpr std::uint32_t TARGET_SRC_AREA_ENEMY = 15;
constexpr std::uint32_t TARGET_DEST_AREA_ENEMY = 16;
constexpr std::uint32_t TARGET_DEST_OF_CASTER = 18;
constexpr std::uint32_t TARGET_SRC_OF_CASTER = 22;
constexpr std::uint32_t TARGET_ANY = 25;
constexpr std::uint32_t TARGET_DEST_OF_ENEMY = 53;
constexpr std::uint32_t TARGET_DEST_OF_ANY = 63;

constexpr std::uint32_t SEARCH_MS = 1000;     // at most one search in this long
constexpr float NEAR_YARDS = 15.0f;           // from the harm's edge: the walk of two searches
constexpr float RADIUS_MAX_YARDS = 30.0f;     // beyond it no place outside leaves a target in range
constexpr std::size_t HARMS_MAX = 8;          // the harms one search keeps
constexpr float FOLLOW_SPEED_SHARE = 0.9f;    // of the bot's speed: an enemy this fast stays with it
constexpr std::uint32_t TICKS_MAX_MS = 6000;  // of a lasting harm a strike leaves, what counts as the strike's own

struct SpellFacts;

struct Effect
{
    std::uint32_t effect = 0;
    std::uint32_t aura = 0;
    std::uint32_t targetA = 0;
    std::uint32_t targetB = 0;
    float radius = 0.0f;
    float amount = 0.0f;
    std::uint32_t periodMs = 0;
    SpellFacts const* triggered = nullptr;
};

struct SpellFacts
{
    std::uint32_t durationMs = 0;
    std::array<Effect, 3> effects{};
};

// One strike around its caster; a radius of 0: none
struct Strike
{
    float radius = 0.0f;
    float damage = 0.0f;  // hit points
    float share = 0.0f;   // and this share of the struck unit's maximum health

    explicit operator bool() const { return radius > 0.0f; }
};

inline float DamageOf(Strike const& strike, float maxHealth) { return strike.damage + strike.share * maxHealth; }

// The effect strikes every enemy in a circle around the caster. onSelf: the cast's own target is the caster, so what
// is centred on the target is centred on it too
inline bool AroundCaster(Effect const& effect, bool onSelf)
{
#ifdef ENEMY_HARM_RULES_MUTANTS
    if (mutant == Mutant::AnyTarget)
        return true;
    if (mutant == Mutant::FarCentre)
        onSelf = true;
#endif
    auto const area = [](std::uint32_t target)
    { return target == TARGET_SRC_AREA_ENEMY || target == TARGET_DEST_AREA_ENEMY; };
    if (area(effect.targetA))
        return true;
    if (!area(effect.targetB))
        return false;
    switch (effect.targetA)
    {
        case TARGET_NONE:
        case TARGET_CASTER:
        case TARGET_DEST_OF_CASTER:
        case TARGET_SRC_OF_CASTER:
            return true;
        case TARGET_ENEMY:
        case TARGET_ANY:
        case TARGET_DEST_OF_ENEMY:
        case TARGET_DEST_OF_ANY:
            return onSelf;
        default:
            return false;
    }
}

inline bool HarmsInTicks(std::uint32_t aura)
{
    return aura == AURA_PERIODIC_DAMAGE || aura == AURA_PERIODIC_LEECH || aura == AURA_PERIODIC_DAMAGE_PERCENT;
}

// Two strikes of one cast: the wider circle, both damages
inline Strike Both(Strike const& a, Strike const& b)
{
    return {std::max(a.radius, b.radius), a.damage + b.damage, a.share + b.share};
}

// Two readings of one strike: the worse of each
inline Strike Stronger(Strike const& a, Strike const& b)
{
    return {std::max(a.radius, b.radius), std::max(a.damage, b.damage), std::max(a.share, b.share)};
}

// Whether a spell can strike around its caster at all; what most casts are asked, and no more
inline bool MayStrike(std::uint32_t effect, std::uint32_t targetA, std::uint32_t targetB)
{
    auto const area = [](std::uint32_t target)
    { return target == TARGET_SRC_AREA_ENEMY || target == TARGET_DEST_AREA_ENEMY; };
    return effect == EFFECT_TRIGGER_SPELL || (effect && (area(targetA) || area(targetB)));
}

// What one cast of the spell strikes around its caster, the spells its effects cast at once included (one level).
// weapon: the caster's own mean weapon damage
inline Strike StrikeOf(SpellFacts const& spell, bool onSelf, float weapon, bool nested = false)
{
    Strike strike;
    for (Effect const& effect : spell.effects)
    {
        if (effect.effect == EFFECT_TRIGGER_SPELL && effect.triggered && !nested)
        {
            strike = Both(strike, StrikeOf(*effect.triggered, onSelf, weapon, true));
            continue;
        }
        if (!(effect.radius > 0.0f) || !AroundCaster(effect, onSelf))
            continue;
        Strike one{effect.radius, 0.0f, 0.0f};
        switch (effect.effect)
        {
            case EFFECT_INSTAKILL:
                one.share = 1.0f;
                break;
            case EFFECT_SCHOOL_DAMAGE:
            case EFFECT_ENVIRONMENTAL_DAMAGE:
            case EFFECT_HEALTH_LEECH:
                one.damage = effect.amount;
                break;
            case EFFECT_WEAPON_DAMAGE_NOSCHOOL:
            case EFFECT_WEAPON_DAMAGE:
            case EFFECT_NORMALIZED_WEAPON_DAMAGE:
                one.damage = weapon + effect.amount;
                break;
            case EFFECT_WEAPON_PERCENT_DAMAGE:
                one.damage = weapon * effect.amount * 0.01f;
                break;
            case EFFECT_APPLY_AURA:
            {
                if (!HarmsInTicks(effect.aura))
                    continue;
                std::uint32_t const lasts = std::min(spell.durationMs, TICKS_MAX_MS);
                std::uint32_t ticks = effect.periodMs ? std::max<std::uint32_t>(lasts / effect.periodMs, 1) : 1;
#ifdef ENEMY_HARM_RULES_MUTANTS
                if (mutant == Mutant::TicksIgnored)
                    ticks = 1;
#endif
                if (effect.aura == AURA_PERIODIC_DAMAGE_PERCENT)
                    one.share = effect.amount * 0.01f * static_cast<float>(ticks);
                else
                    one.damage = effect.amount * static_cast<float>(ticks);
                break;
            }
            default:
                continue;
        }
        one.damage = std::max(one.damage, 0.0f);
        strike = Both(strike, one);
    }
    return strike;
}

// The strike an aura's effect repeats around the unit that bears it, every effect.periodMs: the spell it casts anew,
// or its own area aura (whoever is near takes its ticks)
inline Strike PulseOf(Effect const& effect, float weapon)
{
    if (effect.triggered)
    {
        Strike strike = StrikeOf(*effect.triggered, true, weapon);
#ifdef ENEMY_HARM_RULES_MUTANTS
        if (mutant == Mutant::RadiusFromAura && strike)
            strike.radius = effect.radius;
#endif
        return strike;
    }
    if (effect.effect != EFFECT_APPLY_AREA_AURA_ENEMY || !HarmsInTicks(effect.aura))
        return {};
    float const amount = std::max(effect.amount, 0.0f);
    bool const percent = effect.aura == AURA_PERIODIC_DAMAGE_PERCENT;
    return {effect.radius, percent ? 0.0f : amount, percent ? amount * 0.01f : 0.0f};
}

enum class Kind : std::uint8_t
{
    Pulse,  // a running aura strikes around the enemy
    Death   // its death will
};

// One harm around one enemy, as the store keeps it between two searches
struct Harm
{
    std::uint64_t enemyId = 0;
    Kind kind = Kind::Pulse;
    float x = 0.0f;  // where the enemy stands, read at every step
    float y = 0.0f;
    float z = 0.0f;
    float radius = 0.0f;           // where it strikes this bot's centre
    float damage = 0.0f;           // one strike's, to this bot
    float damagePerSecond = 0.0f;  // a pulse's; 0 for a death
    float lifeSeconds = 0.0f;      // a death's: how long the enemy still lives by the side's forecast, at every step
    float health = 0.0f;           // ... its health
    bool fought = false;           // ... and whether that forecast counts somebody besides the bot
    bool follows = false;          // the enemy is after the bot and keeps up with it, at every step
};

// The search's own clock, whether or not the bot is harmed: a death strikes once and a first pulse can kill
inline bool SearchDue(std::uint32_t sinceSearchMs) { return sinceSearchMs >= SEARCH_MS; }

// Whether a strike of this radius matters to a bot this far from the enemy and this much higher or lower
inline bool Matters(float yards, float height, float radius)
{
    return radius > 0.0f && radius <= RADIUS_MAX_YARDS && yards - radius <= NEAR_YARDS && std::fabs(height) <= radius;
}

// The nearest edges first, at most HARMS_MAX
struct Harms
{
    std::array<Harm, HARMS_MAX> each{};
    std::array<float, HARMS_MAX> edge{};
    std::size_t count = 0;

    void Add(Harm const& harm, float yards)
    {
        float const at = yards - harm.radius;
        if (count == HARMS_MAX && !(at < edge[HARMS_MAX - 1]))
            return;
#ifdef ENEMY_HARM_RULES_MUTANTS
        if (mutant == Mutant::KeepsFirst && count == HARMS_MAX)
            return;
#endif
        std::size_t i = std::min(count, HARMS_MAX - 1);
        count = std::min(count + 1, HARMS_MAX);
        for (; i > 0 && edge[i - 1] > at; --i)
        {
            each[i] = each[i - 1];
            edge[i] = edge[i - 1];
        }
        each[i] = harm;
        edge[i] = at;
    }
};
}  // namespace EnemyHarmRules

#endif
