/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CREATUREHEALRULES_H
#define _PLAYERBOT_CREATUREHEALRULES_H

#include <algorithm>
#include <array>
#include <cstdint>

// Which of a creature's casts heal somebody else, and how much health a second they give. Pure, over spell facts
namespace CreatureHealRules
{
// The core's numbers; CreatureHealers.cpp asserts they still agree
constexpr std::uint32_t EFFECT_APPLY_AURA = 6;
constexpr std::uint32_t EFFECT_HEAL = 10;
constexpr std::uint32_t EFFECT_TRIGGER_SPELL = 64;
constexpr std::uint32_t EFFECT_HEAL_MAX_HEALTH = 67;
constexpr std::uint32_t EFFECT_HEAL_MECHANICAL = 75;
constexpr std::uint32_t EFFECT_HEAL_PCT = 136;
constexpr std::uint32_t AURA_PERIODIC_HEAL = 8;
constexpr std::uint32_t AURA_OBS_MOD_HEALTH = 20;
constexpr std::uint32_t AURA_PERIODIC_TRIGGER_SPELL = 23;
constexpr std::uint32_t TARGET_CASTER = 1;
constexpr std::uint32_t EVENT_UPDATE_IC = 0;

// Heals, but the amount cannot be read: a healer, but too small to outpace anybody's damage on a guess
constexpr float HEAL_UNREAD = 1.0f;
// Tuning values: a scripted heal with no repeat is one heal in a fight; a template spell is not cast faster than this
constexpr std::int32_t ONCE_MS = 30000;
constexpr std::int32_t TEMPLATE_MS = 10000;

struct SpellFacts;

struct Effect
{
    std::uint32_t effect = 0;
    std::uint32_t aura = 0;
    std::uint32_t targetA = 0;
    std::uint32_t targetB = 0;
    std::uint32_t chainTargets = 0;
    std::int32_t basePoints = 0;
    std::int32_t dieSides = 0;
    float perLevel = 0.0f;
    std::int32_t amplitudeMs = 0;
    SpellFacts const* triggered = nullptr;
};

struct SpellFacts
{
    std::int32_t baseLevel = 0;
    std::int32_t maxLevel = 0;
    std::int32_t spellLevel = 0;
    std::int32_t durationMs = 0;
    std::int32_t cooldownMs = 0;
    std::int32_t castMs = 0;
    std::array<Effect, 3> effects{};
};

// The caster: its level and its own kind's health, the stand-in for an ally's
struct Healer
{
    std::int32_t level = 1;
    float health = 0.0f;
};

struct Cast
{
    bool scripted = false;
    bool scriptSelf = false;  // the script aims it at the creature itself
    std::int32_t repeatMs = 0;
};

// The mean repeat of a script event that has one, else 0
inline std::int32_t RepeatMs(std::uint32_t eventType, bool repeatable, std::uint32_t repeatMin, std::uint32_t repeatMax)
{
    if (!repeatable)
        return 0;
    switch (eventType)
    {
        case EVENT_UPDATE_IC:
        case 2:   // health pct
        case 3:   // mana pct
        case 9:   // range
        case 12:  // target health pct
        case 14:  // friendly health
        case 16:  // friendly missing buff
        case 60:  // update
        case 74:  // friendly health pct
            return static_cast<std::int32_t>((static_cast<std::uint64_t>(repeatMin) + repeatMax) / 2);
        default:
            return 0;
    }
}

// A creature's value is its strongest heal: it casts one at a time
inline float Stronger(float soFar, float next) { return std::max(soFar, next); }

namespace detail
{
inline bool IsAura(std::uint32_t effect)
{
    // apply aura and the area auras
    return effect == EFFECT_APPLY_AURA || effect == 35 || effect == 65 || effect == 119 || effect == 128 ||
           effect == 129 || effect == 143;
}

inline bool IsChosenOrNone(std::uint32_t target)
{
    return target == 0 || target == 21 || target == 25 || target == 35 || target == 57;
}

inline bool SelfOnly(Effect const& effect, bool scriptSelf)
{
    if (effect.targetB != 0)
        return false;
    return effect.targetA == TARGET_CASTER ||
           (scriptSelf && IsChosenOrNone(effect.targetA) && effect.chainTargets <= 1);
}

inline float Value(SpellFacts const& spell, Effect const& effect, std::int32_t level)
{
    std::int32_t clamped = std::max(level, spell.baseLevel);
    if (spell.maxLevel > 0)
        clamped = std::min(clamped, spell.maxLevel);
    std::int32_t const die = effect.dieSides > 0 ? (effect.dieSides + 1) / 2 : 0;
    return static_cast<float>(effect.basePoints + die) +
           effect.perLevel * static_cast<float>(clamped - std::max(spell.baseLevel, spell.spellLevel));
}

// How often an effect of this spell ticks, and the time those ticks take
inline float Ticks(SpellFacts const& spell, Effect const& effect)
{
    if (effect.amplitudeMs <= 0)
        return 0.0f;
    if (spell.durationMs <= 0)  // an aura without end: one tick each amplitude
        return 1.0f;
    return static_cast<float>(spell.durationMs / effect.amplitudeMs);
}

struct Found
{
    bool heals = false;
    float amount = 0.0f;
    std::int32_t periodMs = 0;
};

inline void Add(Found& found, SpellFacts const& spell, Healer const& healer, bool scriptSelf, bool followTriggers)
{
    for (Effect const& effect : spell.effects)
    {
        bool const periodic =
            IsAura(effect.effect) && (effect.aura == AURA_PERIODIC_HEAL || effect.aura == AURA_OBS_MOD_HEALTH);
        bool const direct = effect.effect == EFFECT_HEAL || effect.effect == EFFECT_HEAL_MAX_HEALTH ||
                            effect.effect == EFFECT_HEAL_MECHANICAL || effect.effect == EFFECT_HEAL_PCT;
        if ((direct || periodic) && !SelfOnly(effect, scriptSelf))
        {
            float value = Value(spell, effect, healer.level);
            if (effect.effect == EFFECT_HEAL_PCT || (periodic && effect.aura == AURA_OBS_MOD_HEALTH))
                value = value / 100.0f * healer.health;
            else if (effect.effect == EFFECT_HEAL_MAX_HEALTH)
                value = healer.health;
            if (periodic)
            {
                value *= Ticks(spell, effect);
                found.periodMs = std::max(found.periodMs, spell.durationMs > 0 ? spell.durationMs : effect.amplitudeMs);
            }
            found.heals = true;
            found.amount += std::max(value, 0.0f);
        }

        bool const periodicTrigger = IsAura(effect.effect) && effect.aura == AURA_PERIODIC_TRIGGER_SPELL;
        if (!followTriggers || !effect.triggered || (effect.effect != EFFECT_TRIGGER_SPELL && !periodicTrigger))
            continue;
        Found inner;
        bool const innerSelf = scriptSelf && (effect.targetA == TARGET_CASTER || IsChosenOrNone(effect.targetA));
        Add(inner, *effect.triggered, healer, innerSelf, false);
        if (!inner.heals)
            continue;
        std::int32_t periodMs = inner.periodMs;
        if (periodicTrigger)
        {
            inner.amount *= Ticks(spell, effect);
            periodMs = std::max(periodMs, spell.durationMs > 0 ? spell.durationMs : effect.amplitudeMs);
        }
        found.heals = true;
        found.amount += inner.amount;
        found.periodMs = std::max(found.periodMs, periodMs);
    }
}
}  // namespace detail

// Health a second this cast gives others: 0 when it heals nobody else
inline float HealPerSecond(SpellFacts const& spell, Healer const& healer, Cast const& cast)
{
    detail::Found found;
    detail::Add(found, spell, healer, cast.scriptSelf, true);
    if (!found.heals)
        return 0.0f;
    if (!(found.amount > 0.0f))
        return HEAL_UNREAD;
    std::int32_t const often = !cast.scripted ? TEMPLATE_MS : cast.repeatMs > 0 ? cast.repeatMs : ONCE_MS;
    std::int32_t const intervalMs = std::max({often, spell.cooldownMs, spell.castMs, found.periodMs});
    return found.amount * 1000.0f / static_cast<float>(intervalMs);
}
}  // namespace CreatureHealRules

#endif
