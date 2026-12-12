/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_EARNRULES_H
#define _PLAYERBOT_EARNRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

#include "GatherRules.h"
#include "StrengthRules.h"

// Earning's scope (strength plan, PLAN 3.6, SG.9): a named sum for a far-behind part, fetched on the circuit around the
// bot with the most copper per lap; kill experience and skill points count nothing. It ends reached, short after one
// and a half bounds, or is not started without a circuit. Full bags are the needs' matter and end nothing. Pure and std
// only, no state. tests/earn-rules-selftest.cpp checks this code
namespace Strength
{

struct EarnScope
{
    Part part{Part::Gear};
    std::uint32_t sum{0};  // the purse to reach (Choice::cost), not what is missing from it (Choice::sum)
    double startMinutes{0.0};
    float boundMinutes{0.0f};  // the part's bound (Choice::bound)
};

enum class EarnEnd : std::uint8_t
{
    Running,
    Reached,    // the bot sells at its next stop and the remedy is chosen at that checkpoint
    NoCircuit,  // not started
    Short
};

// The purse (the one Choose reads for the part: PurseFor) plus what the goods carried are expected to fetch, each at
// the better of a vendor's price and a listing's proceeds (Market::View::SaleOf)
inline double Progress(std::uint32_t purse, double goodsCopper) { return purse + goodsCopper; }

// The purse an earning counts for its part (SG8): Choose's own (PurseFor), the money held above the reserve the plan
// read for gear, all of it for training and riding
inline std::uint32_t EarnPurse(EarnScope const& scope, std::uint64_t held, std::uint64_t reserve)
{
    return PurseFor(scope.part, Purses(held, reserve));
}

// One and a half bounds have passed since the start: the end is decided now, reached or short. O(1), so the executor
// asks it between laps and reads the purse and the goods only once it holds
inline bool BoundPassed(EarnScope const& scope, double nowMinutes)
{
    return nowMinutes - scope.startMinutes >= EARN_SHORT_BOUNDS * scope.boundMinutes;
}

inline EarnEnd EndOf(EarnScope const& scope, double progress, bool hasCircuit, double nowMinutes)
{
    if (progress >= scope.sum)
        return EarnEnd::Reached;
    if (!hasCircuit)
        return EarnEnd::NoCircuit;
    if (BoundPassed(scope, nowMinutes))
        return EarnEnd::Short;

    return EarnEnd::Running;
}

// The strength row's reason for an earning's end (SG8): reached, short, no_circuit (the choice row's: not started);
// an earning that ended otherwise (another goal replaced it, the stall net, it could not go on after an interlude) is
// `ended`; full bags and a circuit with no stop back end nothing (the executor waits)
inline std::string_view EarnEndWord(EarnEnd end)
{
    switch (end)
    {
        case EarnEnd::Reached:
            return "reached";
        case EarnEnd::Short:
            return "short";
        case EarnEnd::NoCircuit:
            return "no_circuit";
        case EarnEnd::Running:
            return "ended";
    }

    return "ended";
}

// Full bags hold an earning (the executor waits): it tells the planner once per spell of full bags, so the needs' trip
// can be chosen at once instead of at the next retry of the bags' check; bags below the limit arm it again
inline bool AskAtFullBags(bool& asked, bool full)
{
    if (!full)
    {
        asked = false;
        return false;
    }
    if (asked)
        return false;

    asked = true;
    return true;
}

// The status row's word of the executor's own ends; none while it runs or for no circuit (no status started)
inline char const* EarnStatusWord(EarnEnd end)
{
    return end == EarnEnd::Reached ? "earn_reached" : end == EarnEnd::Short ? "earn_short" : nullptr;
}

// The copper one lap is expected to fetch from the stops the bot may use: each yield at the better of its vendor price
// and its listing's proceeds, a creature's coins and, when it is skinned, its hide. What the skill path pays for a
// material is not fetched and counts nothing
inline double CopperPerLap(Gather::Circuit const& circuit, std::vector<Gather::Node> const& nodes,
                           Gather::Gatherer const& bot)
{
    auto const sale = [](std::vector<Gather::Yield> const& yields)
    {
        double copper = 0.0;
        for (Gather::Yield const& yield : yields)
            copper += yield.perNode * std::max(yield.vendorCopper, yield.otherCopper);
        return copper;
    };

    double copper = 0.0;
    for (std::uint32_t const stop : circuit.stops)
    {
        auto const at = std::find_if(nodes.begin(), nodes.end(),
                                     [stop](Gather::Node const& node) { return Gather::Key(node) == stop; });
        if (at == nodes.end() || !Gather::Usable(*at, bot))
            continue;

        double take = sale(at->yields);
        if (at->kind == Gather::StopKind::Creature)
        {
            take += std::max(at->creature.coinCopper, 0.0);
            if (Gather::Skins(*at, bot))
                take += sale(at->creature.hide);
        }

        copper += take * std::clamp(at->share, 0.0f, 1.0f);
    }

    return copper;
}

// The circuit that fetches the most copper per lap, the first of equals; none when no circuit fetches any
inline std::optional<std::size_t> CircuitByCopper(std::vector<Gather::Circuit> const& circuits,
                                                  std::vector<Gather::Node> const& nodes, Gather::Gatherer const& bot)
{
    std::optional<std::size_t> best;
    double most = 0.0;
    for (std::size_t index = 0; index < circuits.size(); ++index)
    {
        double const copper = CopperPerLap(circuits[index], nodes, bot);
        if (copper > most)
        {
            most = copper;
            best = index;
        }
    }

    return best;
}

// The circuit an earning walks (SG8, PLAN 3.6): built around the bot as a gather circuit is for a bot short of gold
// (creature stops and a vendor's price count, BuildCircuit), with its creature stops and without them; the one with
// the most copper per lap (CircuitByCopper), none when neither fetches any
inline std::optional<Gather::Circuit> EarnCircuit(Planner::QuestPlan::Point const& anchor,
                                                  std::vector<Gather::Node> const& nodes, Gather::Gatherer bot)
{
    bot.shortOfGold = true;
    std::vector<Gather::Circuit> circuits = {Gather::BuildCircuit(anchor, nodes, bot)};
    std::vector<Gather::Node> plain;
    std::copy_if(nodes.begin(), nodes.end(), std::back_inserter(plain),
                 [](Gather::Node const& node) { return node.kind != Gather::StopKind::Creature; });
    if (!plain.empty() && plain.size() != nodes.size())
        circuits.push_back(Gather::BuildCircuit(anchor, plain, bot));
    std::optional<std::size_t> const best = CircuitByCopper(circuits, nodes, bot);
    if (!best)
        return std::nullopt;

    return circuits[*best];
}
}  // namespace Strength

#endif
