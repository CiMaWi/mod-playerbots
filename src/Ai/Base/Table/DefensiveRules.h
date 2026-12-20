/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DEFENSIVERULES_H
#define PLAYERBOTS_DEFENSIVERULES_H

#include <array>
#include <cstddef>
#include <cstdint>

#include "SpecTable.h"

// Combat foundation CF17c (CF.189, DE 3.3): when a Defensive row or a self-heal (a Heal row of scope Self) is due.
// (1) the tier is reached: the bot's health is below the row's tier line, its own danger is above 0.15 and some living
// enemy of the fight still has a tenth of its health; or (2) time: the bot lives at most the tier's seconds and the
// fight lasts longer. Not due (3) when the row is big and another big one runs, unless the bot lives at most 3 s.
// Pure: the trigger (`SpecRowTrigger.cpp`) reads the inputs, FightDanger's own value among them (DE 3.1)
namespace DefensiveRules
{
constexpr float DANGER_FLOOR = 0.15f;         // a reached tier is due above this own danger
constexpr float ENEMY_LEFT_FLOOR = 0.10f;     // [E] an enemy below this share of its health is about to die
constexpr float LAST_SECONDS = 3.0f;          // the bot about to die: a second big one is allowed
constexpr uint32_t BIG_COOLDOWN_MS = 120000;  // a big row's spell: this cooldown or more (DE 3.2's line)
constexpr std::array<float, 4> TIER_SECONDS = {3.0f, 6.0f, 10.0f, 15.0f};  // critical, low, medium, almost full

enum class Reason : uint8_t
{
    None,
    Tier,  // clause (1)
    Time   // clause (2)
};

struct Facts
{
    float healthPct = 100.0f;  // the bot's health, percent
    float linePct = 0.0f;      // the row's tier line, percent (the config's, as the health triggers read it)
    spec::HealthTier tier = spec::HealthTier::Critical;
    float danger = 0.0f;        // FightDanger::danger, the bot's own
    float liveS = 3600.0f;      // FightDanger::liveS
    float fightS = 0.0f;        // FightDanger::fightS
    float topEnemyLeft = 0.0f;  // FightDanger::topEnemyLeft, 0..1
};

constexpr float TierSeconds(spec::HealthTier tier)
{
    std::size_t const index = static_cast<std::size_t>(tier);
    return index < TIER_SECONDS.size() ? TIER_SECONDS[index] : TIER_SECONDS.front();
}

// Clause (2) first: it holds whatever the enemies' health, since the bot dies before the fight ends
constexpr Reason Reached(Facts const& facts)
{
    if (facts.liveS <= TierSeconds(facts.tier) && facts.fightS > facts.liveS)
        return Reason::Time;
    if (facts.healthPct < facts.linePct && facts.danger > DANGER_FLOOR && facts.topEnemyLeft >= ENEMY_LEFT_FLOOR)
        return Reason::Tier;
    return Reason::None;
}

// A big row: its spell's cooldown is 2 min or more and it puts an aura on the bot; a heal is never big
constexpr bool IsBig(uint32_t cooldownMs, bool aura) { return aura && cooldownMs >= BIG_COOLDOWN_MS; }

// otherBigRuns: whether the aura of another big Defensive row of the table is on the bot; asked only when it decides
template <typename OtherBigRuns>
constexpr bool Due(Facts const& facts, bool big, OtherBigRuns&& otherBigRuns)
{
    if (Reached(facts) == Reason::None)
        return false;
    return !big || facts.liveS <= LAST_SECONDS || !otherBigRuns();
}
}  // namespace DefensiveRules

#endif
