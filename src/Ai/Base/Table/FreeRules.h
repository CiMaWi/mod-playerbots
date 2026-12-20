/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FREERULES_H
#define PLAYERBOTS_FREERULES_H

#include <cstdint>
#include <span>

// Combat foundation CF17d (CF.191, DE 3.4): when a freeing tool (a MoveTool row of purpose Free) is due. A hold on the
// bot whose mechanic the row frees (1) has 3 s or more left, or no end; (2) is not ended by the next hit (it breaks on
// damage and the bot has an attacker); and (3) the hold costs something: the bot's own danger is 0.4 or more, it is in
// a flight, it heals and another member is below the low line, or it fights in melee and its target is out of reach.
// Pure: the trigger (`SpecRowTrigger.cpp`) reads the holds and the costs
namespace FreeRules
{
constexpr int32_t LONG_MS = 3000;    // a hold with less left ends before the tool pays off (a 2 s knockdown)
constexpr float DANGER_LINE = 0.4f;  // the bot's own danger from which a hold costs the fight

struct Hold
{
    uint64_t mechanics = 0;  // the hold's mechanic bits (1 << the core's Mechanics)
    int32_t leftMs = 0;      // its aura's remaining duration; negative: no end
    bool breaksOnDamage = false;
};

struct Costs
{
    float danger = 0.0f;        // FightDanger::danger, the bot's own
    bool fleeing = false;       // a flight is under way (Awareness::Moments)
    bool heals = false;         // the bot is a healer
    float patientPct = 100.0f;  // health of the heal target when it is another member than the bot; 100: none
    float lowLinePct = 45.0f;   // the config's LowHealth
    bool melee = false;         // the bot fights in melee
    bool targetInReach = true;  // its current target is within melee reach, or it has none
};

constexpr bool Lasts(Hold const& hold) { return hold.leftMs < 0 || hold.leftMs >= LONG_MS; }

constexpr bool EndsByNextHit(Hold const& hold, bool attacked) { return hold.breaksOnDamage && attacked; }

// Whether a tool that frees `frees` answers this hold
constexpr bool Counts(Hold const& hold, uint64_t frees, bool attacked)
{
    return (hold.mechanics & frees) != 0 && Lasts(hold) && !EndsByNextHit(hold, attacked);
}

constexpr bool Costly(Costs const& costs)
{
    return costs.danger >= DANGER_LINE || costs.fleeing || (costs.heals && costs.patientPct < costs.lowLinePct) ||
           (costs.melee && !costs.targetInReach);
}

// readCosts() is asked only when a hold counts
template <typename ReadCosts>
bool Due(std::span<Hold const> holds, uint64_t frees, bool attacked, ReadCosts&& readCosts)
{
    for (Hold const& hold : holds)
        if (Counts(hold, frees, attacked))
            return Costly(readCosts());
    return false;
}
}  // namespace FreeRules

#endif
