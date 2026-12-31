/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CREATURETARGETRULES_H
#define _PLAYERBOT_CREATURETARGETRULES_H

#include <algorithm>
#include <array>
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
    std::uint32_t humanMs = 0;  // how long a person of the group has fought it (PersonFights), 0: none, or not yet
    // As the group sees it: a bot that is no tank enters itself as Healer or Member, never as Me
    TankTargetRules::Victim victim = TankTargetRules::Victim::None;
    float healsPerS = 0.0f;  // CreatureHealPerSecond
    float groupDps = 0.0f;   // "estimated group dps", as if all of it hit one creature
    float dps = 0.0f;        // its own weapon damage a second
    float health = 0.0f;     // what it has left
};

// The creature each person of the group fights and since when, as one bot sees it (KE.5); the pick of enemy players
// keeps the same for enemy players. A creature a person has fought for DWELL_MS is the one it wants dead; a shorter
// look is none. A person has one fight: another creature ends it at once, so one who goes back and forth between two
// begins anew each time. No creature (one who heals by selection looks at a friend) leaves its time alone for
// FRIEND_MS from the first such look, then ends it
class PersonFights
{
public:
    static constexpr std::uint32_t DWELL_MS = 2500;  // [E] a person fights an enemy for so long: it wants it dead
    // [E] The bot does not look while it casts, so a fight goes on from one look to the next whatever lies between.
    // Longer than its longest usual cast or channel it did not look for another reason (another fight, a flight, a
    // death), and the old look says nothing about now
    static constexpr std::uint32_t LOOK_MS = 10000;
    static constexpr std::uint32_t FRIEND_MS = 1500;  // [E] a heal's global cooldown

    // The bot looks at person at nowMs, who fights guid (0: no creature). With every place taken the person looked at
    // longest ago goes, never one already noted at this look
    void Note(std::uint64_t person, std::uint64_t guid, std::uint32_t nowMs)
    {
        Fight* slot = nullptr;
        for (Fight& fight : fights)
        {
            if (fight.person == person && person)
            {
                if (guid)
                {
                    if (fight.guid != guid || nowMs - fight.seenMs > LOOK_MS)
                        fight.sinceMs = nowMs;
                    fight.guid = guid;
                    fight.seenMs = fight.lookMs = nowMs;
                    fight.away = false;
                }
                else if (fight.away && nowMs - fight.awayMs > FRIEND_MS)
                    fight = {};
                else
                {
                    if (!fight.away)
                        fight.awayMs = nowMs;
                    fight.away = true;
                    fight.lookMs = nowMs;
                }
                return;
            }
            if (!fight.person)
            {
                if (!slot || slot->person)
                    slot = &fight;
            }
            else if (fight.lookMs != nowMs && (!slot || (slot->person && nowMs - fight.lookMs > nowMs - slot->lookMs)))
                slot = &fight;
        }
        if (guid && slot)
            *slot = {person, guid, nowMs, nowMs, nowMs, 0, false};
    }

    // For how long a person that still fights guid at nowMs has done so, the longest of them; 0 below DWELL_MS
    std::uint32_t For(std::uint64_t guid, std::uint32_t nowMs) const
    {
        std::uint32_t longest = 0;
        for (Fight const& fight : fights)
            if (guid && fight.guid == guid && fight.seenMs == nowMs)
                longest = std::max(longest, nowMs - fight.sinceMs);
        return longest >= DWELL_MS ? longest : 0;
    }

private:
    struct Fight
    {
        std::uint64_t person = 0;
        std::uint64_t guid = 0;
        std::uint32_t sinceMs = 0;
        std::uint32_t seenMs = 0;  // the last look at which it fought a creature
        std::uint32_t lookMs = 0;  // the last look at all
        std::uint32_t awayMs = 0;  // the first look without a creature since seenMs, where away
        bool away = false;
    };
    std::array<Fight, 4> fights{};
};

// A tank of the group, as the bot sees it
struct Tank
{
    bool alive = false;
    bool inCombat = false;
    bool sameFight = false;  // in combat with one of the enemies the bot chooses from
    float yards = 0.0f;
};

constexpr float TANK_REACH_YD = 40.0f;  // [E] a taunt's reach and a few steps

// Whether it holds the enemies the bot leaves alone (KE.12)
constexpr bool TankCounts(Tank const& tank)
{
    return tank.alive && tank.inCombat && tank.sameFight && tank.yards <= TANK_REACH_YD;
}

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

// The places above damage for health, the smaller the sooner. The bot's own reach counts only without a tank that
// counts (TankCounts), who would hold the far ones. Of two enemies that persons fight the one fought longer comes
// first. A healer comes first only with one: a live trial that took it first won fewer fights without a tank and as
// many with one (KE.12)
inline auto Places(Facts const& enemy, bool tankInReach)
{
    int const lost = TankTargetRules::Lost(enemy.victim) ? static_cast<int>(enemy.victim)
                                                         : static_cast<int>(TankTargetRules::Victim::None);
    return std::make_tuple(!enemy.canAct, !enemy.ordered, !(enemy.dying || enemy.fleeing),
                           !tankInReach && !enemy.inReach, -static_cast<std::int64_t>(enemy.humanMs), lost,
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
