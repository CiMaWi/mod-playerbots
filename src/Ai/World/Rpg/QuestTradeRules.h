/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTTRADERULES_H
#define _PLAYERBOT_QUESTTRADERULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "QuestIndex.h"

// Questing-coverage: a quest's item that only other players have (QuestObjective::trade): made by a craft, or goods
// that no one place gives. The bot buys it at the auction house, on its ordinary visits there (PlannerUpkeep.cpp
// BuyListOf), and what it does not find is asked for, which the crafters read (economy EC39). The rules here say what
// the bot pays and which of these quests it takes. No game header: tests/quest-trade-selftest.cpp checks them
namespace Planner
{
namespace QuestTrade
{
// What a quest is worth in gold beside its own reward: what the bot earns in this time, about a quest's own [E]
constexpr float QUEST_MINUTES = 15.0f;
// An item no price is known of weighs this many times what a vendor pays for it, against the quest's others [E]
constexpr float GUESS_OF_PAYOUT = 4.0f;
// The quests waiting for traded items that the log holds at once: they stay until somebody sells the items
constexpr std::size_t WAITING_MAX = 2;

// A traded item the bot still lacks for a quest
struct Lack
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint32_t typicalEach{0};  // the market's typical unit price; 0: none known
    std::uint32_t payoutEach{0};   // what a vendor pays for one (PayoutOf)
};

// What a vendor pays for one, for the guess of an unknown price (GUESS_OF_PAYOUT). Nothing for what an enchanter draws
// from gear (q9121's crystals): then its template's price stands for the guess, or it would weigh a copper
inline std::uint32_t PayoutOf(std::uint32_t sellPrice, std::uint32_t buyPrice)
{
    return sellPrice ? sellPrice : static_cast<std::uint32_t>(static_cast<float>(buyPrice) / GUESS_OF_PAYOUT);
}

// A unit's worth to the bot, copper
struct Want
{
    std::uint32_t item{0};
    std::uint32_t units{0};
    std::uint64_t worthEach{0};
};

// The units of a traded item the bot still lacks: what it holds for guild orders is not its own to hand in
inline std::uint32_t UnitsLacking(std::uint32_t wanted, std::uint32_t inBags, std::uint32_t heldForOrders,
                                  std::uint32_t inMail)
{
    std::uint32_t const held = inBags - std::min(inBags, heldForOrders) + inMail;
    return wanted > held ? wanted - held : 0;
}

inline bool HasTrade(QuestRecord const& quest)
{
    return std::any_of(quest.objectives.begin(), quest.objectives.end(),
                       [](QuestObjective const& objective) { return objective.trade; });
}

// The gold the quest's items may cost: the reward's and the time's. A quest that asks for gold (a negative reward)
// takes nothing from it: that fee is a question of the purse alone (Takes)
inline std::uint64_t Budget(float earnCopperPerMinute, std::int64_t rewardCopper)
{
    double const copper = static_cast<double>(std::max(earnCopperPerMinute, 0.0f)) * QUEST_MINUTES +
                          static_cast<double>(std::max<std::int64_t>(rewardCopper, 0));
    return static_cast<std::uint64_t>(copper);
}

inline double WeightOf(Lack const& lack)
{
    return lack.typicalEach ? static_cast<double>(lack.typicalEach)
                            : std::max(static_cast<double>(lack.payoutEach) * GUESS_OF_PAYOUT, 1.0);
}

inline double CostOf(std::vector<Lack> const& lacks)
{
    double cost = 0.0;
    for (Lack const& lack : lacks)
        cost += WeightOf(lack) * lack.units;
    return cost;
}

// The budget spread over the units by their prices, so all of them together cost at most the budget. `whole`: what all
// the quest asks for costs at those prices, the units already held or bought included; the gold spent on them is gone,
// so a dear rest gets no more than its own price or its part of the whole budget. 0: nothing is held yet
inline std::vector<Want> WantsOf(std::vector<Lack> const& lacks, std::uint64_t budget, double whole = 0.0)
{
    std::vector<Want> wants;
    double const cost = CostOf(lacks);
    if (cost <= 0.0)
        return wants;
    double share = static_cast<double>(budget) / cost;
    if (whole > cost)
        share = std::min(share, std::max(static_cast<double>(budget) / whole, 1.0));
    for (Lack const& lack : lacks)
        if (lack.units)
            if (auto const each = static_cast<std::uint64_t>(WeightOf(lack) * share))
                wants.push_back({lack.item, lack.units, each});
    return wants;
}

// Whether the bot takes a quest with these items lacking, beside the `waiting` ones of its log: it can pay the quest's
// `fee`, and it holds the items all, or they cost no more than the quest is worth and than what the fee leaves of its
// purse
inline bool Takes(std::vector<Lack> const& lacks, std::uint64_t budget, std::uint64_t purse, std::uint64_t fee,
                  std::size_t waiting)
{
    return purse >= fee &&
           (lacks.empty() || (waiting < WAITING_MAX &&
                              CostOf(lacks) <= static_cast<double>(std::min<std::uint64_t>(budget, purse - fee))));
}

// Whether a quest of traded items leaves its skill path the units it uses for something else (`used`): what the bot
// holds covers both, or the path uses none
inline bool Spares(std::uint32_t held, std::uint32_t used, std::uint32_t wanted)
{
    return !used || held >= used + wanted;
}

// Whether the bot takes a quest whose items vendors sell for this much together: it keeps at least what it pays
inline bool PaysVendors(std::uint64_t cost, std::uint64_t purse) { return cost <= purse / 2; }
}  // namespace QuestTrade
}  // namespace Planner

#endif
