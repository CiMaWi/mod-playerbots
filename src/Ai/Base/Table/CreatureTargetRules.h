/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CREATURETARGETRULES_H
#define _PLAYERBOT_CREATURETARGETRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>

#include "CreatureHealRules.h"
#include "TankTargetRules.h"

// Which creature a damage dealer kills next (class combat KE2a): one order without weights, the same for every bot of
// the group. Player-free for the selftest (tests/creature-target-rules-selftest.cpp)
namespace CreatureTargetRules
{
// One creature. canAct and inReach are the bot's own; the rest should read the same for the whole group
struct Facts
{
    std::uint64_t guid = 0;
    bool canAct = true;
    bool ordered = false;  // by the group's lead, or marked
    bool dying = false;
    bool fleeing = false;  // running for help
    bool inReach = true;
    std::uint32_t humanMs = 0;  // how long a person of the group has fought it; not read yet (KE2d)
    // As the group sees it: a bot that is no tank enters itself as Healer or Member, never as Me
    TankTargetRules::Victim victim = TankTargetRules::Victim::None;
    float healsPerS = 0.0f;  // CreatureHealPerSecond
    float groupDps = 0.0f;   // "estimated group dps", as if all of it hit one creature
    float dps = 0.0f;        // its own weapon damage a second
    float health = 0.0f;     // what it has left
};

// How much more damage for its health another enemy has to promise to take the bot off its present target
constexpr double CLEAR_GAIN = 1.25;  // [E]

// The group's estimated damage over a creature's healing from which the healer is worth killing first. In a pack about
// half the estimate hits one creature (LifeRules::PACK_DAMAGE_SHARE), and at most half of that may be healed away: the
// kill then takes no more than twice its time
constexpr float OUTPACE_FACTOR = 4.0f;  // [E]

// A healer whose amount is unread is not known to be outpaced, so it is an enemy like any other
constexpr bool HealerFirst(float healsPerS, float groupDps)
{
    return healsPerS > 0.0f && healsPerS != CreatureHealRules::HEAL_UNREAD && groupDps > OUTPACE_FACTOR * healsPerS;
}

// The places above damage for health, the smaller the sooner. The bot's own reach counts only without a living tank in
// reach, who would hold the far ones. A healer comes first only with one: a live trial that took it first won fewer
// fights without a tank and as many with one (KE.12)
inline auto Places(Facts const& enemy, bool tankInReach)
{
    int const lost = TankTargetRules::Lost(enemy.victim) ? static_cast<int>(enemy.victim)
                                                         : static_cast<int>(TankTargetRules::Victim::None);
    return std::make_tuple(!enemy.canAct, !enemy.ordered, !(enemy.dying || enemy.fleeing),
                           !tankInReach && !enemy.inReach, lost,
                           !(tankInReach && HealerFirst(enemy.healsPerS, enemy.groupDps)));
}

// Whether left has more than factor times right's damage for the health it has left. The products of two floats are
// exact in double; in float their rounding would make the order depend on the input's
inline bool MoreForHealth(Facts const& left, Facts const& right, double factor)
{
    auto const damage = [](Facts const& enemy) { return static_cast<double>(std::max(0.0f, enemy.dps)); };
    auto const health = [](Facts const& enemy) { return static_cast<double>(std::max(1.0f, enemy.health)); };
    return damage(left) * health(right) > factor * damage(right) * health(left);
}

// Whether left is killed before right: a strict order over enemies of different guids
inline bool Before(Facts const& left, Facts const& right, bool tankInReach)
{
    auto const leftPlaces = Places(left, tankInReach);
    auto const rightPlaces = Places(right, tankInReach);
    if (leftPlaces != rightPlaces)
        return leftPlaces < rightPlaces;
    if (MoreForHealth(left, right, 1.0))
        return true;
    return !MoreForHealth(right, left, 1.0) && left.guid < right.guid;
}

// The index of the enemy to take; enemies.size() when there is none. The bot stays on its present target (0: none)
// while the best one is equal at every place and no clear gain. That is applied here and not in Before, so that the
// answer does not depend on the order of the enemies
inline std::size_t Pick(std::span<Facts const> enemies, std::uint64_t presentGuid, bool tankInReach)
{
    if (enemies.empty())
        return 0;
    std::size_t best = 0;
    std::size_t present = enemies.size();
    for (std::size_t i = 0; i < enemies.size(); ++i)
    {
        if (Before(enemies[i], enemies[best], tankInReach))
            best = i;
        if (presentGuid && enemies[i].guid == presentGuid)
            present = i;
    }
    if (present == enemies.size() || Places(enemies[present], tankInReach) != Places(enemies[best], tankInReach) ||
        MoreForHealth(enemies[best], enemies[present], CLEAR_GAIN))
        return best;
    return present;
}
}  // namespace CreatureTargetRules

#endif
