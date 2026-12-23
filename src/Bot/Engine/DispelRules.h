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
// Against players (PvP targets VG23), where whoever put an effect there puts it back:
constexpr std::uint64_t WORTH_PCT = 10;        // [E] an enemy's heal or shield below this share of its health stays
constexpr std::int32_t WORTH_BOOST_PCT = 15;   // [E] and a haste or a damage bonus below this
constexpr std::uint32_t RETURN_MS = 10000;     // [E] an effect put back after a dispel stays for so long
constexpr std::uint32_t PAUSE_MS = 3000;       // [E] so long after a dispel the next one is for a lost control only
constexpr std::uint32_t MARK_WAIT_MS = 20000;  // [E] a mark on an enemy player pays for its cast in about so long
// The core dispels no disease off a unit with this aura (Unit::GetDispellableAuraList)
constexpr std::uint32_t SPELL_DISEASE_BLOCK = 50536;
// The core's AuraType numbers that no other rule needs
constexpr std::uint32_t AURA_MOD_RESISTANCE = 22;
constexpr std::uint32_t AURA_PERIODIC_MANA_LEECH = 64;
constexpr std::uint32_t AURA_MOD_STALKED = 68;
constexpr std::uint32_t AURA_MOD_HEALING_PCT = 118;
constexpr std::uint32_t AURA_RANGED_POWER_ON_IT = 127;  // RANGED_ATTACK_POWER_ATTACKER_BONUS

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
    bool byPlayer = false;            // a player's: a debuff an enemy player cast, a buff on one
    bool cameBack = false;            // put back since the bot dispelled it (Removed::CameBack)
    bool positive = false;            // the aura application's
    bool owned = true;                // the unit owns it: no area application of another unit, no totem or ground area
};

struct UnitFacts
{
    std::uint64_t maxHealth = 0;
    bool friendly = true;         // a friend of the dispeller; a charmed unit as the friend it was
    bool self = false;            // the dispeller itself
    bool diseaseBlocked = false;  // SPELL_DISEASE_BLOCK is on it
    bool pause = false;           // the bot has just dispelled (Removed::Pauses)
    bool cleaned = false;         // an effect on it takes this type off already, again and again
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

// What an enemy player's effect takes from a friend beyond that: healing, casting speed, mana
constexpr bool IsWeakening(EffectFacts const& effect)
{
    return effect.aura == AURA_PERIODIC_MANA_LEECH ||
           ((effect.aura == AURA_MOD_HEALING_PCT || effect.aura == CombatKinds::Data::AURA_HASTE_SPELLS ||
             effect.aura == CombatKinds::Data::AURA_MOD_CASTING_SPEED_NOT_STACK) &&
            effect.amount < 0);
}

// A mark (Hunter's Mark, Curse of the Elements): all its effects only raise the damage the enemy takes. A curse or a
// sting that takes something from the enemy, and what keeps it from hiding for good (Faerie Fire), is none
constexpr bool IsMark(std::array<std::uint32_t, CombatKinds::EFFECTS> const& auras)
{
    bool raises = false;
    for (std::uint32_t const aura : auras)
    {
        bool const damage = aura == AURA_RANGED_POWER_ON_IT || aura == AURA_MOD_RESISTANCE ||
                            aura == CombatKinds::Data::AURA_MOD_DAMAGE_PERCENT_TAKEN;
        if (aura && !damage && aura != AURA_MOD_STALKED)
            return false;
        raises = raises || damage;
    }
    return raises;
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
        else if (IsHinder(effect.aura) || (aura.byPlayer && IsWeakening(effect)))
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
        else if (IsSpeedUp(effect.aura) || (aura.byPlayer && effect.aura == CombatKinds::Data::AURA_PERIODIC_ENERGIZE))
            tier = Worse(tier, Tier::Hinder);
    }
    return tier;
}

// Whether removing a player's effect of this tier is worth the cast (VG23). A lost control and an immunity always are.
// Else not in the pause, not while an effect on the unit does it anyway, not what was just put back, and not the lowest
// tier. Of an enemy's buffs only a heal or shield with enough left, less damage taken, or a real boost: more speed
// alone is not
constexpr bool WorthIt(Tier tier, AuraFacts const& aura, UnitFacts const& unit)
{
    using namespace CombatKinds::Data;
    if (tier == Tier::Control || tier == Tier::None)
        return true;
    if (tier == Tier::Rest || unit.pause || unit.cleaned || aura.cameBack)
        return false;
    if (unit.friendly)
        return true;
    for (EffectFacts const& effect : aura.effects)
    {
        std::uint64_t const amount = effect.amount > 0 ? static_cast<std::uint64_t>(effect.amount) : 0;
        if ((effect.aura == AURA_MOD_DAMAGE_PERCENT_TAKEN && effect.amount < 0) ||
            effect.aura == AURA_PERIODIC_ENERGIZE)
            return true;
        if ((effect.aura == AURA_PERIODIC_HEAL && amount * effect.ticksLeft * 100 >= WORTH_PCT * unit.maxHealth) ||
            (effect.aura == AURA_SCHOOL_ABSORB && amount * 100 >= WORTH_PCT * unit.maxHealth))
            return true;
        bool const speed = effect.aura == AURA_MOD_INCREASE_SPEED || effect.aura == AURA_MOD_SPEED_ALWAYS ||
                           effect.aura == AURA_MOD_SPEED_NOT_STACK;
        if (IsSpeedUp(effect.aura) && !speed && effect.amount >= WORTH_BOOST_PCT)
            return true;
    }
    return false;
}

// What the bot has dispelled of late: the effects of the type that were on the unit at each cast. Which of them the
// cast took is not known, but one that is younger than the cast has been put back since
struct Removed
{
    struct Entry
    {
        std::uint64_t unit = 0;
        std::uint32_t spell = 0;
        std::uint32_t castMs = 0;
    };

    std::array<Entry, 16> entries{};
    std::size_t next = 0;
    // The marks the bot set: effects on an enemy that by themselves neither harm nor hinder it
    std::array<Entry, 4> marks{};
    std::size_t nextMark = 0;
    std::uint32_t lastMs = 0;
    bool any = false;

    constexpr void Note(std::uint64_t unit, std::uint32_t spell, std::uint32_t nowMs)
    {
        Put(entries, next, Entry{unit, spell, nowMs});
    }

    constexpr void NoteMark(std::uint64_t unit, std::uint32_t spell, std::uint32_t nowMs)
    {
        for (Entry& entry : marks)
            if (entry.spell == spell)
            {
                entry = Entry{unit, spell, nowMs};
                return;
            }
        Put(marks, nextMark, Entry{unit, spell, nowMs});
    }

    // A mark pays for its cast only while it stays. One missing so soon after the bot set it was removed, or the bot
    // turned to another enemy and may turn again: either way the next would not stay long. The unit it was set on, 0
    // when it may be set now; the caller lets it go when that one is dead
    constexpr std::uint64_t MarkWaitsFor(std::uint32_t spell, std::uint32_t nowMs) const
    {
        for (Entry const& entry : marks)
            if (entry.spell && entry.spell == spell && nowMs - entry.castMs < MARK_WAIT_MS)
                return entry.unit;
        return 0;
    }

    constexpr void Cast(std::uint32_t nowMs)
    {
        any = true;
        lastMs = nowMs;
    }

    constexpr bool Pauses(std::uint32_t nowMs) const { return any && nowMs - lastMs < PAUSE_MS; }

    // ageMs: how long the effect has been on the unit
    constexpr bool CameBack(std::uint64_t unit, std::uint32_t spell, std::uint32_t ageMs, std::uint32_t nowMs) const
    {
        for (Entry const& entry : entries)
            if (entry.spell && entry.unit == unit && entry.spell == spell)
                return nowMs - entry.castMs < RETURN_MS && ageMs < nowMs - entry.castMs;
        return false;
    }

private:
    template <std::size_t N>
    static constexpr void Put(std::array<Entry, N>& list, std::size_t& at, Entry const& entry)
    {
        for (Entry& old : list)
            if (old.unit == entry.unit && old.spell == entry.spell)
            {
                old = entry;
                return;
            }
        list[at] = entry;
        at = (at + 1) % N;
    }
};

// Playerbots.DispelAuraDuration: an aura ending sooner is gone before a press helps; one without an end never is
constexpr bool BelowFloor(std::int32_t leftMs, std::uint32_t floorMs)
{
    return floorMs && leftMs > 0 && static_cast<std::uint32_t>(leftMs) < floorMs;
}

// The lowest tier counts only while the dispeller has no mana or more than the line, the medium mana line (KC.265)
constexpr bool RestAllowed(bool hasMana, float manaPct, float linePct) { return !hasMana || manaPct > linePct; }

// The lowest tier waits while the healer's patient is critical (KC.266)
constexpr bool Due(Tier tier, bool patientCritical)
{
    return tier != Tier::None && (tier != Tier::Rest || !patientCritical);
}

// CF.280 (2): the dispeller's own slow or root while one of its Free rows that frees it is ready
constexpr std::uint64_t FREED_MECHANICS =
    (1ULL << CombatKinds::Data::MECHANIC_SNARE) | (1ULL << CombatKinds::Data::MECHANIC_ROOT);

constexpr bool FreedByTool(Tier tier, AuraFacts const& aura, UnitFacts const& unit, std::uint64_t readyFrees)
{
    return unit.self && tier == Tier::Hinder && (aura.mechanics & readyFrees & FREED_MECHANICS);
}

// The tier an aura of the dispel type counts at; None when it is no candidate: an aura the unit does not own (its
// owner puts it back), banish, a disease under the block, a friend's positive or an enemy's negative aura, the own slow
// a ready tool frees, the lowest tier without the mana for it, a player's effect not worth the cast (CF.277 (3),
// CF.280, CF.283, VG23). readyFrees: the mechanics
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
    if (FreedByTool(tier, aura, unit, readyFrees) || (tier == Tier::Rest && !restAllowed) ||
        (aura.byPlayer && !WorthIt(tier, aura, unit)))
        return Tier::None;
    return tier;
}

// A dispel takes effects of its type at random, those that nobody would dispel for among them. So against players a
// cast pays by its odds: the worth of what the bot wants gone, times the share of all these effects that the cast takes
constexpr float LEAST_VALUE = 20.0f;  // [measured, VC17] a cast below it is a wasted one

constexpr float WorthOf(Tier tier)
{
    switch (tier)
    {
        case Tier::Control:
            return 100.0f;
        case Tier::Heavy:
            return 40.0f;
        case Tier::Hinder:
            return 25.0f;
        default:
            return 0.0f;
    }
}

struct Odds
{
    std::uint32_t all = 0;   // the effects of the type that the cast may take
    float worth = 0.0f;      // of those the bot wants gone
    bool ofPlayers = false;  // one of them is a player's effect: fights with creatures keep the tiers alone

    constexpr void Want(Tier tier, bool byPlayer)
    {
        worth += WorthOf(tier);
        ofPlayers = ofPlayers || (byPlayer && tier != Tier::None);
    }

    // takes: how many effects the cast takes
    constexpr float Value(std::uint32_t takes) const
    {
        return all <= takes ? worth : worth * static_cast<float>(takes) / static_cast<float>(all);
    }
};

// value: the odds' over all types that the cast takes. A lost control and an immunity are worth every try
constexpr bool Pays(Tier worst, bool ofPlayers, float value, float least = LEAST_VALUE)
{
    return !ofPlayers || worst == Tier::Control || value >= least;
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
