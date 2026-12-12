/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STRENGTHREAD_H
#define _PLAYERBOT_STRENGTHREAD_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "StrengthRules.h"
#include "UpkeepNeedRules.h"

class Player;
class PlayerbotAI;

// The bot's lag read from the game (strength plan SG3, PLAN 3.2): gear from the 19 equipment slots on the bot's map
// thread (FillSnapshot keeps it in the planner's snapshot), training and riding from the needs list computed from that
// snapshot. StrengthRules.h decides every lag and level; nothing here holds a threshold
namespace Strength
{
// The gear part as the slots hold it
struct GearReading
{
    Gear gear;
    GearLagResult lag;
    std::uint32_t scaling{0};  // bit per slot: a piece that scales with the bot (an heirloom), read at the reference
};

// The bot's map thread, or the world thread while no map update runs: the 19 equipment slots, nothing else. An
// heirloom's template item level would read as very old gear: it is handed in at the reference, so it lags 0
GearReading ReadGear(Player* bot);

// Any thread: training and riding from the bot's needs list. Training: the one training need (the spells its trainer
// teaches, waiting since levelsBehind levels); none = 0 waiting. Riding: the lowest rank of the list's unfinished ranks
// (unknown, or known without its mount) whose level and skill the bot has; none = 0 (no rank open). The riding need is
// not read: it is there only when the bot would buy now
inline void CompleteParts(Parts& parts, UpkeepNeeds::NeedList const& list)
{
    parts.trainWaiting = 0;
    parts.trainLag = 0;
    parts.rideRankLevel = 0;
    for (UpkeepNeeds::Need const& need : list.needs)
        if (need.order == UpkeepNeeds::NeedOrder::Training)
        {
            parts.trainWaiting = need.units;
            parts.trainLag = need.levelsBehind;
            break;
        }

    for (UpkeepNeeds::RankValue const& rank : list.ranks)
        if (rank.eligible && rank.reqLevel && (!parts.rideRankLevel || rank.reqLevel < parts.rideRankLevel))
            parts.rideRankLevel = rank.reqLevel;
}

// Any thread: the prices Choose needs, from the same needs list (strength SG6): the waiting spells' sum of the training
// need, the rank CompleteParts reads with its mount, the purse held and what the needs' reserve leaves of it. A typical
// upgrade's price is the buy trip's (SG7): 0 until then, none known
inline Money MoneyOf(UpkeepNeeds::NeedList const& list, std::uint64_t held, std::uint64_t reserve, float earnRate)
{
    auto const copper = [](std::uint64_t value)
    { return static_cast<std::uint32_t>(std::min<std::uint64_t>(value, std::numeric_limits<std::uint32_t>::max())); };
    Money money;
    money.held = copper(held);
    money.spendable = copper(held > reserve ? held - reserve : 0);
    money.earnRate = earnRate;
    for (UpkeepNeeds::Need const& need : list.needs)
        if (need.order == UpkeepNeeds::NeedOrder::Training)
        {
            money.trainCost = copper(need.copper);
            break;
        }

    std::uint8_t lowest = 0;
    for (UpkeepNeeds::RankValue const& rank : list.ranks)
        if (rank.eligible && rank.reqLevel && (!lowest || rank.reqLevel < lowest))
        {
            lowest = rank.reqLevel;
            money.rideCost = copper(rank.Price());
        }

    return money;
}

struct Reading
{
    Parts parts;
    std::uint32_t slotsCounted{0};
    bool needsRead{false};  // false while the upkeep index is not ready: training and riding read 0
};

// The gear lag in tenths of a level, as the CarryLag row and `playerbots strength` both show it (half a tenth up)
inline std::uint32_t GearTenths(Parts const& parts)
{
    return static_cast<std::uint32_t>(std::lround(std::max(parts.gearLag, 0.0f) * 10.0f));
}

// The bot's thread, or the world thread while no map update runs (the CarryLag row, `playerbots strength`): the three
// parts now, from a fresh planner snapshot, the bot's rates and its needs list (no DB). PerfMonitor row
// `strength read` (microseconds per reading)
Reading ReadNow(Player* bot, PlayerbotAI* botAI);
}  // namespace Strength

#endif
