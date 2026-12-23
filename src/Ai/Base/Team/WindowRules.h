/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WINDOWRULES_H
#define PLAYERBOTS_WINDOWRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "TeamReadRules.h"

// Arena team play (VA16): when a team has the chance to kill one enemy, whom, and whose help must be shut out
// meanwhile. Free of core objects (tests/team-window-selftest.cpp). The phase (TeamReadRules.h) says who is ahead in
// the race for the next death; a window opens before that, from what makes a kill possible: a burst that is shown or
// ready, answers of the victim that are spent, health that is low, a healer who cannot act. Each bot reads for itself.
// The window holds nothing back: a cooldown is never kept for it (VA.4), a burst opens it. Control and interrupts read
// it (pvp/control), the target choice weighs its victim
namespace WindowRules
{
using TeamReadRules::Member;
using TeamReadRules::Side;

// All [E]
struct Numbers
{
    float opensAt = 3.0f;          // so many points open a window
    float staysAt = 1.0f;          // under so many it closes
    std::uint32_t leastMs = 3000;  // it stays open so long at least, unless its victim dies or takes a full defence
    std::uint32_t mostMs = 15000;  // a chance not taken by then was none
    std::uint32_t restMs = 5000;   // after one that ended in nothing the next takes so long
    float half = 0.5f;
    float third = 0.34f;
    float keepVictim = 1.5f;  // another victim must be this much better
};

// Why a window is open, a mask
enum Why : std::uint8_t
{
    Burst = 0x01,      // a member of the own side shows a big damage cooldown
    Ready = 0x02,      // the bot has one ready itself
    Spent = 0x04,      // the victim's breaker or big defence is on the clock
    Low = 0x08,        // the victim is below half
    HealerOut = 0x10,  // their healer is held or cannot reach the victim
};

struct Window
{
    bool open = false;
    std::uint64_t victim = 0;   // whom the team kills; never the healer while another enemy lives
    std::uint64_t shutOut = 0;  // the healer who must not act meanwhile, 0: none
    std::uint32_t sinceMs = 0;  // opened, or closed
    std::uint8_t why = 0;       // Why, at the last reading
    float points = 0.0f;
    bool any = false;  // one has been open in this fight
};

inline bool Heals(Side const& side, Member const& member)
{
    // The last ones standing are killed whatever they are
    return member.healer && std::any_of(side.begin(), side.end(), [](Member const& m) { return m.alive && !m.healer; });
}

// How well an enemy serves as the victim, before anything opens
inline float TasteOf(Member const& enemy, std::uint64_t last, Numbers const& numbers)
{
    float const near = 0.5f * static_cast<float>(std::min<std::uint8_t>(enemy.reachedBy, 4));
    return 3.0f * (1.0f - std::clamp(enemy.health, 0.0f, 1.0f)) + near + (enemy.spent ? 1.0f : 0.0f) +
           (last && enemy.unit == last ? numbers.keepVictim : 0.0f);
}

inline Member const* VictimOf(Side const& enemies, std::uint64_t last, Numbers const& numbers)
{
    Member const* best = nullptr;
    for (Member const& enemy : enemies)
    {
        // One that is out of sight has no known health: it is no victim
        if (!enemy.alive || !enemy.known || enemy.defended || Heals(enemies, enemy))
            continue;
        float const taste = TasteOf(enemy, last, numbers);
        float const bestTaste = best ? TasteOf(*best, last, numbers) : 0.0f;
        if (!best || taste > bestTaste || (taste == bestTaste && enemy.unit < best->unit))
            best = &enemy;
    }
    return best;
}

// Their healer whose help comes soonest; none once the victim is the healer
inline Member const* ShutOutOf(Side const& enemies, Member const& victim)
{
    Member const* healer = nullptr;
    for (Member const& enemy : enemies)
        if (enemy.alive && enemy.healer && enemy.unit != victim.unit && (!healer || enemy.heldS < healer->heldS))
            healer = &enemy;
    return healer;
}

struct Chance
{
    float points = 0.0f;
    std::uint8_t why = 0;
};

inline Chance ChanceOf(Side const& own, Side const& enemies, Member const& victim, bool ready, Numbers const& numbers)
{
    Chance chance;
    auto const add = [&chance](bool is, Why why, float points)
    {
        if (!is)
            return;
        chance.why |= why;
        chance.points += points;
    };
    auto const bursts = std::count_if(own.begin(), own.end(), [](Member const& m) { return m.alive && m.bursting; });
    add(bursts > 0, Burst, bursts > 1 ? 3.0f : 2.0f);
    add(ready, Ready, 1.0f);
    add(victim.spent, Spent, 1.0f);
    add(victim.health < numbers.half, Low, victim.health < numbers.third ? 2.0f : 1.0f);
    Member const* const healer = ShutOutOf(enemies, victim);
    add(healer && (healer->heldS > 0.0f || victim.cutOff), HealerOut, 1.0f);
    return chance;
}

inline Window WindowOf(Window const& last, Side const& own, Side const& enemies, bool ready, std::uint32_t nowMs,
                       Numbers const& numbers = {})
{
    Window next = last;
    Member const* const victim = VictimOf(enemies, last.open ? last.victim : 0, numbers);
    Chance const chance = victim ? ChanceOf(own, enemies, *victim, ready, numbers) : Chance{};
    Member const* held = nullptr;  // the victim of the open window
    for (Member const& enemy : enemies)
        if (last.open && enemy.unit == last.victim)
            held = &enemy;
    std::uint32_t const ageMs = nowMs - last.sinceMs;

    if (last.open)
    {
        bool const over = !held || !held->alive || held->defended;
        bool const spent = ageMs >= numbers.mostMs || (ageMs >= numbers.leastMs && chance.points < numbers.staysAt);
        next.open = victim && !over && !spent;
        if (!next.open)
            next.sinceMs = nowMs;
        // A kill is followed up at once, everything else rests
        if (held && !held->alive)
            next.sinceMs = nowMs - numbers.restMs;
    }
    else if (victim && chance.points >= numbers.opensAt && (!last.any || ageMs >= numbers.restMs))
    {
        next.open = true;
        next.any = true;
        next.sinceMs = nowMs;
    }

    next.why = chance.why;
    next.points = chance.points;
    Member const* const healer = next.open ? ShutOutOf(enemies, *victim) : nullptr;
    next.victim = next.open ? victim->unit : 0;
    next.shutOut = healer ? healer->unit : 0;
    return next;
}
}  // namespace WindowRules

#endif
