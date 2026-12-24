/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TANKTARGETRULES_H
#define _PLAYERBOT_TANKTARGETRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "ThreatRules.h"

// Which of the enemies a tank takes next (class combat KE3a): a lost one, then one it holds, then one another tank
// holds. Player-free for the selftest (tests/tank-target-rules-selftest.cpp)
namespace TankTargetRules
{
// Whom the enemy attacks. The order of Healer, Member, Pet and None is the order among the lost
enum class Victim : std::uint8_t
{
    Me,
    OtherTank,
    Healer,
    Member,
    Pet,
    None  // nobody, or an outsider
};

struct Enemy
{
    Victim victim = Victim::None;
    float distance = 0.0f;  // from the bot, in yards
    bool melee = false;     // within the bot's melee reach
    // The highest member's share of the threat at which the enemy turns to it, in percent: the higher, the smaller the
    // holding tank's lead (AddMember)
    float lead = 0.0f;
    bool pastRelease = false;  // a member is at or past its release line
    bool present = false;      // the bot's current target
};

// How much better another enemy of the same rank has to be to take the bot off its present target
constexpr float LEAD_MARGIN = 10.0f;    // [E] held: points of lead
constexpr float LOST_MARGIN_YD = 5.0f;  // [E] lost: yards

// An enemy on somebody of the group who is no tank; one without a victim is not lost
constexpr bool Lost(Victim victim)
{
    return victim == Victim::Healer || victim == Victim::Member || victim == Victim::Pet;
}

// Whether an area row leaves an enemy out of its count (class combat KE3b): a taunt's row counts the lost ones alone
constexpr bool Uncounted(bool tauntRow, Victim victim) { return tauntRow && !Lost(victim); }

// A spell's effect: the core's SpellEffects and AuraType numbers (SpecRowTrigger.cpp asserts them)
struct SpellEffect
{
    std::uint32_t effect = 0;
    std::uint32_t aura = 0;
};
constexpr std::uint32_t EFFECT_APPLY_AURA = 6;
constexpr std::uint32_t EFFECT_ATTACK_ME = 114;
constexpr std::uint32_t AURA_MOD_TAUNT = 11;
// Its effects are a taunt's two, but it does damage in the core's script
constexpr std::uint32_t HAND_OF_RECKONING = 62124;

// Whether the spell does nothing but taunt: on an enemy without a victim it buys nothing
inline bool OnlyTaunts(std::uint32_t spellId, std::span<SpellEffect const> effects)
{
    if (spellId == HAND_OF_RECKONING)
        return false;
    bool taunts = false;
    for (SpellEffect const& each : effects)
    {
        if (!each.effect)
            continue;
        if (each.effect != EFFECT_ATTACK_ME && (each.effect != EFFECT_APPLY_AURA || each.aura != AURA_MOD_TAUNT))
            return false;
        taunts = true;
    }
    return taunts;
}

// The pick's groups: the lower, the sooner
constexpr int Rank(Victim victim)
{
    if (victim == Victim::Me)
        return 1;
    return victim == Victim::OtherTank ? 2 : 0;
}

// One member who is no tank, on an enemy the holder has holderThreat on. A member without threat is left out: a holder
// without threat would read as passed by it
inline void AddMember(Enemy& enemy, float memberThreat, float holderThreat, bool ranged, bool inCombat, bool fleeing)
{
    if (memberThreat <= 0.0f)
        return;
    std::uint8_t const percent = ThreatRules::Percent(memberThreat, holderThreat, true, inCombat, fleeing);
    enemy.lead = std::max(enemy.lead, percent * 100.0f / ThreatRules::TurnLine(ranged));
    enemy.pastRelease = enemy.pastRelease || percent >= ThreatRules::ReleaseLine(ranged);
}

// Whether left is taken before right. Lost: by the victim, then the nearer. Held: one with a member past release
// first; below release melee before range; then the smaller lead of the holder
inline bool Before(Enemy const& left, Enemy const& right)
{
    if (Rank(left.victim) != Rank(right.victim))
        return Rank(left.victim) < Rank(right.victim);
    if (Rank(left.victim) == 0)
    {
        if (left.victim != right.victim)
            return left.victim < right.victim;
        return left.distance < right.distance;
    }
    if (left.pastRelease != right.pastRelease)
        return left.pastRelease;
    if (!left.pastRelease && left.melee != right.melee)
        return left.melee;
    return left.lead > right.lead;
}

// Whether the present target is as good as the best one: the same rank by every key but the measured one, which is
// within its margin
inline bool Keeps(Enemy const& present, Enemy const& best)
{
    if (Rank(present.victim) != Rank(best.victim))
        return false;
    if (Rank(best.victim) == 0)
        return present.victim == best.victim && present.distance - best.distance <= LOST_MARGIN_YD;
    if (present.pastRelease != best.pastRelease || (!best.pastRelease && present.melee != best.melee))
        return false;
    return best.lead - present.lead <= LEAD_MARGIN;
}

// The index of the enemy to take; enemies.size() when there is none. The margin is applied here and not in Before, so
// that the answer does not depend on the order of the enemies
inline std::size_t Pick(std::span<Enemy const> enemies)
{
    if (enemies.empty())
        return 0;
    std::size_t best = 0;
    for (std::size_t i = 1; i < enemies.size(); ++i)
    {
        if (Before(enemies[i], enemies[best]))
            best = i;
    }
    for (std::size_t i = 0; i < enemies.size(); ++i)
    {
        if (enemies[i].present && Keeps(enemies[i], enemies[best]))
            return i;
    }
    return best;
}
}  // namespace TankTargetRules

#endif
