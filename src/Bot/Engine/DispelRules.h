/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DISPELRULES_H
#define _PLAYERBOT_DISPELRULES_H

#include <array>
#include <cstdint>
#include <span>

#include "CombatKinds.h"

// Dispels by harm (combat-foundation CF18b, CF.276 to CF.283, design 3.6), free of core objects so
// tests/dispel-rules-selftest.cpp proves them offline: an aura's harm tier from its own data, what is no candidate,
// the mana gate of the lowest tier, the rank of a pick, a row's lead over its siblings and what a dispel removes.
namespace DispelRules
{
// Tuning: a damage over time whose damage left reaches this share of the unit's maximum health is heavy
constexpr std::uint64_t HEAVY_DOT_PCT = 20;
// The lowest tier counts while the dispeller has more mana than this share, or none (CF.283 (2))
constexpr float REST_MANA_PCT = 60.0f;
// The core dispels no disease off a unit with this aura (Unit::GetDispellableAuraList)
constexpr std::uint32_t SPELL_DISEASE_BLOCK = 50536;

// Worst first; None: no candidate
enum class Tier : std::uint8_t
{
    Control,
    Heavy,   // heavy damage over time
    Hinder,  // slow, root, silence, pacify
    Rest,
    None
};

// The pick's role order (CF.277 (1))
enum class Role : std::uint8_t
{
    Healer,
    Tank,
    Other,
    Pet
};

struct EffectFacts
{
    std::uint32_t aura = 0;  // the core's AuraType; 0: no effect
    std::int32_t amount = 0;
    std::uint32_t ticksLeft = 0;  // a periodic effect's ticks to come
};

struct AuraFacts
{
    std::array<EffectFacts, CombatKinds::EFFECTS> effects{};
    std::int32_t leftMs = 0;          // negative: no end
    std::uint32_t spellMechanic = 0;  // the spell's own mechanic
    std::uint64_t mechanics = 0;      // the effects' mechanic bits (1 << the core's Mechanics), the spell's included
    bool positive = false;            // the aura application's
    bool owned = true;                // the unit owns it: no area application of another unit, no totem or ground area
};

struct UnitFacts
{
    std::uint64_t maxHealth = 0;
    bool friendly = true;         // a friend of the dispeller; a charmed unit as the friend it was
    bool self = false;            // the dispeller itself
    bool diseaseBlocked = false;  // SPELL_DISEASE_BLOCK is on it
};

constexpr bool IsControl(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_MOD_STUN || aura == AURA_MOD_FEAR || aura == AURA_MOD_CONFUSE || aura == AURA_MOD_CHARM ||
           aura == AURA_MOD_POSSESS;
}

constexpr bool IsDamageOverTime(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_PERIODIC_DAMAGE || aura == AURA_PERIODIC_LEECH || aura == AURA_PERIODIC_DAMAGE_PERCENT;
}

// Root and silence are here, not Control: a rooted or silenced unit still acts
constexpr bool IsHinder(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_MOD_DECREASE_SPEED || aura == AURA_MOD_ROOT || aura == AURA_MOD_SILENCE ||
           aura == AURA_MOD_PACIFY || aura == AURA_MOD_PACIFY_SILENCE;
}

// An enemy's buffs by their harm to us (CF.279 (1)): an immunity, then what absorbs, heals or lessens our damage, then
// speed, haste and damage done
constexpr bool IsImmunity(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_SCHOOL_IMMUNITY || aura == AURA_DAMAGE_IMMUNITY || aura == AURA_MECHANIC_IMMUNITY;
}

constexpr bool IsProtection(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_SCHOOL_ABSORB || aura == AURA_PERIODIC_HEAL || aura == AURA_MOD_DAMAGE_PERCENT_TAKEN;
}

constexpr bool IsSpeedUp(std::uint32_t aura)
{
    using namespace CombatKinds::Data;
    return aura == AURA_MOD_INCREASE_SPEED || aura == AURA_MOD_SPEED_ALWAYS || aura == AURA_MOD_SPEED_NOT_STACK ||
           aura == AURA_MOD_MELEE_HASTE || aura == AURA_MOD_RANGED_HASTE || aura == AURA_MOD_CASTING_SPEED_NOT_STACK ||
           aura == AURA_HASTE_SPELLS || aura == AURA_MOD_DAMAGE_PERCENT_DONE;
}

constexpr Tier Worse(Tier a, Tier b) { return a < b ? a : b; }

// An effect's damage left reaches HEAVY_DOT_PCT of the unit's maximum health; an aura without an end always does
constexpr bool HeavyDamage(EffectFacts const& effect, std::int32_t leftMs, std::uint64_t maxHealth)
{
    if (leftMs < 0)
        return true;
    std::uint64_t const perTick = effect.amount > 0 ? static_cast<std::uint64_t>(effect.amount) : 0;
    std::uint64_t const left = perTick * effect.ticksLeft;
    if (effect.aura == CombatKinds::Data::AURA_PERIODIC_DAMAGE_PERCENT)
        return left >= HEAVY_DOT_PCT;  // its amount is a percent of the maximum health
    return left * 100 >= HEAVY_DOT_PCT * maxHealth;
}

// A negative aura on a friend, by its worst effect (CF.276 (1)); a control with less than CONTROL_MIN_MS left ends
// before a press helps
constexpr Tier TierOf(AuraFacts const& aura, std::uint64_t maxHealth)
{
    bool const lasting = aura.leftMs < 0 || static_cast<std::uint32_t>(aura.leftMs) >= CombatKinds::CONTROL_MIN_MS;
    Tier tier = Tier::Rest;
    for (EffectFacts const& effect : aura.effects)
    {
        if (IsControl(effect.aura) && lasting)
            tier = Worse(tier, Tier::Control);
        else if (IsDamageOverTime(effect.aura) && HeavyDamage(effect, aura.leftMs, maxHealth))
            tier = Worse(tier, Tier::Heavy);
        else if (IsHinder(effect.aura))
            tier = Worse(tier, Tier::Hinder);
    }
    return tier;
}

// A positive aura on an enemy, by its worst effect (CF.279 (1))
constexpr Tier EnemyTierOf(AuraFacts const& aura)
{
    Tier tier = Tier::Rest;
    for (EffectFacts const& effect : aura.effects)
    {
        if (IsImmunity(effect.aura))
            tier = Worse(tier, Tier::Control);
        else if (IsProtection(effect.aura))
            tier = Worse(tier, Tier::Heavy);
        else if (IsSpeedUp(effect.aura))
            tier = Worse(tier, Tier::Hinder);
    }
    return tier;
}

// Playerbots.DispelAuraDuration: an aura ending sooner is gone before a press helps; one without an end never is
constexpr bool BelowFloor(std::int32_t leftMs, std::uint32_t floorMs)
{
    return floorMs && leftMs > 0 && static_cast<std::uint32_t>(leftMs) < floorMs;
}

// The lowest tier counts only while the dispeller has no mana or more than REST_MANA_PCT (CF.283 (2))
constexpr bool RestAllowed(bool hasMana, float manaPct) { return !hasMana || manaPct > REST_MANA_PCT; }

// CF.280 (2): the dispeller's own slow or root while one of its Free rows that frees it is ready
constexpr std::uint64_t FREED_MECHANICS =
    (1ULL << CombatKinds::Data::MECHANIC_SNARE) | (1ULL << CombatKinds::Data::MECHANIC_ROOT);

constexpr bool FreedByTool(Tier tier, AuraFacts const& aura, UnitFacts const& unit, std::uint64_t readyFrees)
{
    return unit.self && tier == Tier::Hinder && (aura.mechanics & readyFrees & FREED_MECHANICS);
}

// The tier an aura of the dispel type counts at; None when it is no candidate: an aura the unit does not own (its
// owner puts it back), banish, a disease under the block, a friend's positive or an enemy's negative aura, the own slow
// a ready tool frees, the lowest tier without the mana for it (CF.277 (3), CF.280, CF.283). readyFrees: the mechanics
// the bot's ready Free rows free
constexpr Tier AuraTier(AuraFacts const& aura, UnitFacts const& unit, std::uint32_t dispelType,
                        std::uint64_t readyFrees, bool restAllowed)
{
    using namespace CombatKinds::Data;
    if (!aura.owned || aura.spellMechanic == CombatKinds::Data::MECHANIC_BANISH || aura.positive == unit.friendly)
        return Tier::None;
    if (dispelType == static_cast<std::uint32_t>(DISPEL_TYPE_DISEASE) && unit.diseaseBlocked)
        return Tier::None;
    Tier const tier = unit.friendly ? TierOf(aura, unit.maxHealth) : EnemyTierOf(aura);
    if (FreedByTool(tier, aura, unit, readyFrees) || (tier == Tier::Rest && !restAllowed))
        return Tier::None;
    return tier;
}

// A unit's worst counted aura of the type (the wiring folds the same in its one walk)
constexpr Tier WorstTier(std::span<AuraFacts const> auras, UnitFacts const& unit, std::uint32_t dispelType,
                         std::uint64_t readyFrees, bool restAllowed)
{
    Tier worst = Tier::None;
    for (AuraFacts const& aura : auras)
        worst = Worse(worst, AuraTier(aura, unit, dispelType, readyFrees, restAllowed));
    return worst;
}

// A pick's rank (CF.277 (1)): a unit whose answer is due, its tier, then the role, the master first within its role,
// then the walk
struct Rank
{
    Tier tier = Tier::None;
    Role role = Role::Other;
    bool master = false;
    std::uint32_t walk = 0;
    // The bot's reaction to it is over (ReactionKeys::DueDispel): one afflicted now does not put that answer off, it
    // has its own reaction before it
    bool due = false;
};

constexpr bool Before(Rank const& a, Rank const& b)
{
    if (a.tier == Tier::None || b.tier == Tier::None)
        return a.tier != Tier::None;
    if (a.due != b.due)
        return a.due;
    if (a.tier != b.tier)
        return a.tier < b.tier;
    if (a.role != b.role)
        return a.role < b.role;
    if (a.master != b.master)
        return a.master;
    return a.walk < b.walk;
}

// Nothing ranks before it (one master) while no unit's answer is due: the walk may stop
constexpr bool Unbeatable(Rank const& rank)
{
    return rank.tier == Tier::Control && rank.role == Role::Healer && rank.master;
}

// A Party Dispel row leads while no sibling row's pick ranks strictly before its own; on a tie the table's order runs
// the earlier row first (CF.278 (2), (3))
constexpr bool Leads(Rank const& own, std::span<Rank const> siblings)
{
    for (Rank const& sibling : siblings)
        if (Before(sibling, own))
            return false;
    return true;
}

struct SpellEffect
{
    std::uint32_t effect = 0;
    std::int32_t misc = 0;  // a dispel's type
};

using SpellEffects = std::array<SpellEffect, CombatKinds::EFFECTS>;

// Whether a spell removes the dispel type: any of its dispel or steal effects of that type, so a Cleanse removes all
// three of its types although its claim is keyed by the first (CF.281 (1))
constexpr bool RemovesType(SpellEffects const& effects, std::uint32_t dispelType)
{
    using namespace CombatKinds::Data;
    for (SpellEffect const& e : effects)
        if ((e.effect == EFFECT_DISPEL || e.effect == EFFECT_STEAL_BENEFICIAL_BUFF) &&
            e.misc == static_cast<std::int32_t>(dispelType))
            return true;
    return false;
}
}  // namespace DispelRules

#endif
