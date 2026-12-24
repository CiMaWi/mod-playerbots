/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GREENBUYRULES_H
#define _PLAYERBOT_GREENBUYRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "MarketRules.h"
#include "RecipeIndex.h"
#include "SaleInputRules.h"

// A green bought at auction to disenchant (profession coverage WPC18, PLAN 3.9, DECISIONS WPC.27): an enchanter whose
// skill path lacks dust or essences buys a green of a group its skill breaks down. A green's worth to the path is, per
// yield, the units the stretch still lacks (at most the expected units one disenchant gives) at the ceiling of that
// yield's own path line (AuctionBuyList.h PathLines: the lower of the path's worth and the cost of getting it
// otherwise); a yield the stretch does not lack adds nothing. So the green line pays at most the worth of the materials
// the stretch lacks, and for a yield never more than that yield's own line would. Pure and std only:
// tests/material-rules-selftest.cpp checks it against the economy reference's disenchant case.
// An enchanter also buys a green for the asks on its yields (economy 2 ED2a, EC.19): the same worth with the asks'
// units and proceeds as what is lacking (AskedFor), weighed as an input to make for sale (DecideForAsks);
// tests/auction-rules-selftest.cpp checks that part
namespace GreenBuy
{
// What the stretch lacks of one material: its units and its path line's ceiling per unit (copper)
struct Lack
{
    double units{0.0};
    std::uint64_t ceilingEach{0};
};

using Lacking = std::unordered_map<std::uint32_t, Lack>;

// The worth to the path of one green of the group, copper
inline double Worth(Recipes::Process const& process, Lacking const& lacking)
{
    double worth = 0.0;
    for (Recipes::Yield const& yield : process.yields)
    {
        auto const found = lacking.find(yield.item);
        if (found == lacking.end() || !(found->second.units > 0.0) || !(yield.expected > 0.0))
            continue;
        worth += std::min(yield.expected, found->second.units) * static_cast<double>(found->second.ceilingEach);
    }
    return worth;
}

// Greens of the group the bot holds to disenchant: their expected yields are on their way and come off what the
// stretch lacks, so a bot does not buy a second green for units the first gives
inline void Expect(Recipes::Process const& process, std::uint32_t held, Lacking& lacking)
{
    for (Recipes::Yield const& yield : process.yields)
        if (auto const found = lacking.find(yield.item); found != lacking.end())
            found->second.units = std::max(0.0, found->second.units - held * std::max(yield.expected, 0.0));
}

// One listed green the visit's line may name
struct Candidate
{
    std::uint32_t item{0};
    std::uint64_t price{0};  // the lot's price (AuctionRules::RankPrice), copper
    double worth{0.0};       // Worth of its group
};

// The green the line names: the most worth above its price, then the cheaper, then the lower entry. A green above its
// worth is named when no other is, so the line's skip (over_ceiling) shows the demand the market did not meet; a
// candidate without worth never. None without one
inline std::optional<std::size_t> Choose(std::vector<Candidate> const& candidates)
{
    std::optional<std::size_t> chosen;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        Candidate const& candidate = candidates[i];
        if (!(candidate.worth > 0.0))
            continue;
        if (!chosen)
        {
            chosen = i;
            continue;
        }
        Candidate const& best = candidates[*chosen];
        double const surplus = candidate.worth - static_cast<double>(candidate.price);
        double const bestSurplus = best.worth - static_cast<double>(best.price);
        if (surplus != bestSurplus          ? surplus > bestSurplus
            : candidate.price != best.price ? candidate.price < best.price
                                            : candidate.item < best.item)
            chosen = i;
    }
    return chosen;
}

// ---- a green for the asks on its yields ----

// A material the enchanter could sell
struct AskedYield
{
    std::uint32_t item{0};
    std::uint32_t sellPrice{0};
    SaleInputs::Own own;  // its lots standing and the units it holds; held greens come off with Expect
    bool lists{true};     // SaleInputs::Input::lists of the material
};

struct Asked
{
    Lacking lacking;                     // each material with asks: the open units (0: answered) at what one fetches
    std::vector<std::uint32_t> givenUp;  // of them those the enchanter lists no more; they add no worth
};

inline Asked AskedFor(Market::View const& market, std::vector<AskedYield> const& yields)
{
    Asked asked;
    for (AskedYield const& yield : yields)
    {
        AuctionIndex::ItemEntry const* entry = market.Empty() ? nullptr : market.snapshot->Find(yield.item);
        if (!entry || entry->unmet.Empty())
            continue;
        double const each = yield.lists ? std::floor(market.AskedOf(yield.item, yield.sellPrice)) : 0.0;
        asked.lacking[yield.item] = {static_cast<double>(SaleInputs::OpenUnits(*entry, yield.own)),
                                     static_cast<std::uint64_t>(each)};
        if (!yield.lists)
            asked.givenUp.push_back(yield.item);
    }
    return asked;
}

// The greens of one group to buy at `price` copper each: a cast is one green, its proceeds what the last of them still
// adds (each green before it adds as much or more, since every yield counts only while units of it are open). After a
// purchase the caller takes the greens off with Expect before it asks for another group
inline SaleInputs::Choice DecideForAsks(Recipes::Process const& process, Asked const& asked, std::uint64_t price,
                                        std::uint64_t spendable, std::uint64_t committed)
{
    SaleInputs::Input in;
    in.inputsPerCast = static_cast<double>(price);
    in.spendable = spendable;
    in.committed = committed;
    in.lists = false;
    for (Recipes::Yield const& yield : process.yields)
    {
        auto const found = asked.lacking.find(yield.item);
        if (found == asked.lacking.end() || !(yield.expected > 0.0))
            continue;
        in.askedUnits = 1;
        if (!(found->second.units > 0.0))
            continue;
        in.openUnits = 1;
        if (std::find(asked.givenUp.begin(), asked.givenUp.end(), yield.item) == asked.givenUp.end())
            in.lists = true;
    }
    if (!in.openUnits)
        return SaleInputs::Decide(in);

    Lacking left = asked.lacking;
    in.proceedsPerCast = Worth(process, left);
    double const least = in.inputsPerCast * (1.0 + SaleInputs::MARGIN);
    while (in.openUnits < Market::MAX_LOT)
    {
        Expect(process, 1, left);
        double const next = Worth(process, left);
        if (!(next > least))
            break;
        in.proceedsPerCast = next;
        ++in.openUnits;
    }
    return SaleInputs::Decide(in);
}

// The greens an enchanter asks for where none of the group stands (SaleInputs::AsksForInputs' rule): as many as it
// would buy at `knownPrice` (the green's typical price, else its reference value; 0: no ask), each at most what the
// last one's materials bring at their buyers' asks, less the margin. Only the market simulation calls it
inline SaleInputs::AskPlan AskForGreens(Recipes::Process const& process, Asked const& asked, std::uint32_t green,
                                        std::uint32_t knownPrice, std::uint64_t spendable, std::uint64_t committed)
{
    SaleInputs::AskPlan plan;
    if (!knownPrice)
        return plan;
    plan.choice = DecideForAsks(process, asked, knownPrice, spendable, committed);
    std::uint32_t const limit = SaleInputs::LimitEach(knownPrice, plan.choice);
    if (plan.choice.casts && limit)
        plan.asks.push_back({green, green, plan.choice.casts, limit});
    return plan;
}
}  // namespace GreenBuy

#endif
