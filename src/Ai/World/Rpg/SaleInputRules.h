/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SALEINPUTRULES_H
#define _PLAYERBOT_SALEINPUTRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "AuctionIndexRules.h"
#include "MarketRules.h"
#include "SaleOrderTypes.h"

// Economy EC40a (EC.13): a crafter buys the inputs of a product buyers asked for and left unbought (EC39) to make it
// for sale (EC19). Pure, std and the pure market headers: the market simulation, its selftest and the town visit's buy
// list (EC40b) call it with the numbers they read. A purchase for resale through a craft, modelled on the flipper's
// (AuctionImperfect.h ResaleLine): what a cast's products are expected to fetch, the cut and the deposit taken off
// (Market::ProceedsEach), must beat its inputs by the margin; the purchase takes at most a share of what the bot may
// spend at the visit, and only for the units the asks still want once everything the crafter has of the product
// answers them
namespace SaleInputs
{
constexpr double MARGIN = 0.1;  // [E] a cast's proceeds over its inputs, a share of them (the flipper's RESALE_MARGIN)
constexpr double SHARE = 0.25;  // [E] the most the inputs take of what the bot may spend at a visit

// Why a product's inputs were bought or not, a decision row's word
enum class Reason : std::uint8_t
{
    Buy,
    NoAsks,    // no ask left unbought in the window
    Answered,  // the asks' units are answered: other sellers' offers within their price, the crafter's own
    NoOffer,   // an input stands nowhere in the house
    Margin,    // the proceeds do not beat the inputs by the margin
    Share,     // not one cast's inputs within the share
    GivenUp    // the crafter lists the product no more: its unsold steps on it passed the relist limit (EC47)
};
constexpr std::size_t REASON_COUNT = 7;
constexpr std::array<char const*, REASON_COUNT> REASON_WORDS = {"buy",    "no_asks", "answered", "no_offer",
                                                                "margin", "share",   "given_up"};

// What the crafter has of the product already, each unit an answer to an ask: its lots standing in the house whatever
// their price and the units it carries unlisted with the products its held inputs make. Its sales are none: a purchase
// ends its buyer's ask (EC47), so the asks left are buyers still wanting
struct Own
{
    std::uint32_t standing{0};
    std::uint32_t held{0};
};

// The units the asks still want: their units less the other sellers' standing units once the cheapest buyout lies
// at or under the asks' price (Market::OpenAskedUnits, which counts every seller's) and less everything of the
// crafter's own; 0 without asks. The crafter's lots stand in the published offers when the cheap ones are netted
inline std::uint32_t OpenUnits(AuctionIndex::ItemEntry const& entry, Own const& own)
{
    if (entry.unmet.Empty())
        return 0;
    std::uint32_t const cheapest = entry.offers.cheapestUnitBuyout;
    bool const answered = cheapest && cheapest <= Market::AskedEach(entry.unmet);
    std::uint64_t const others = answered ? entry.offers.units - std::min(entry.offers.units, own.standing) : 0;
    std::uint64_t const taken = others + own.standing + own.held;
    return entry.unmet.units > taken ? static_cast<std::uint32_t>(entry.unmet.units - taken) : 0;
}

struct Input
{
    std::uint32_t askedUnits{0};       // the asks' units in the window (AuctionIndex::UnmetAsks::units)
    std::uint32_t openUnits{0};        // OpenUnits
    std::uint32_t productsPerCast{1};  // the recipe's products per cast
    double proceedsPerCast{0.0};       // copper: a cast's products listed (EC19's SaleProceeds), cut and deposit off
    double inputsPerCast{0.0};         // copper: a cast's inputs at the visit's cheapest offers; 0 one stands nowhere
    std::uint64_t spendable{0};        // copper the bot may spend at the visit (AuctionRules::Spendable)
    std::uint64_t committed{0};        // copper of the share the visit's earlier products' inputs took
    // The crafter would list the product: its unsold steps on it (AuctionRules::StepsOf, all of them) within the relist
    // limit. Past it the seller holds or vendors every lot of it but for one last listing at cost (EC52;
    // WithinRelistLimit, StockWorthWithin), so what its inputs make would go to a vendor (EC47)
    bool lists{true};
};

struct Choice
{
    std::uint32_t casts{0};     // casts whose inputs to buy
    double priceRatio{0.0};     // an input's unit price may rise to this times the one it was weighed at
    std::uint64_t spendCap{0};  // copper: the most the casts' inputs cost, each input at its ratio's price
    Reason reason{Reason::NoAsks};
};

// The casts whose inputs a crafter buys for a product: none without asks, for asks the crafter's own answer, for a
// product it lists no more, where an input stands nowhere or the proceeds do not beat the inputs by the margin; else
// the casts of the units asked, at most a lot (Market::MAX_LOT products), within the share of what the bot may spend
// less what the visit took before. Each input's price may rise to its ratio before the margin is gone, and the share is
// counted at those prices, so what the casts' inputs cost never passes it
inline Choice Decide(Input const& in, double margin = MARGIN, double share = SHARE)
{
    Choice choice;
    std::uint32_t const each = std::max<std::uint32_t>(in.productsPerCast, 1);
    std::uint32_t const units = std::min(in.openUnits, Market::MAX_LOT);
    if (!units)
    {
        choice.reason = in.askedUnits ? Reason::Answered : Reason::NoAsks;
        return choice;
    }
    if (!in.lists)
    {
        choice.reason = Reason::GivenUp;
        return choice;
    }
    if (!(in.inputsPerCast > 0.0))
    {
        choice.reason = Reason::NoOffer;
        return choice;
    }
    double const kept = std::max(margin, 0.0);
    if (!(in.proceedsPerCast > in.inputsPerCast * (1.0 + kept)))
    {
        choice.reason = Reason::Margin;
        return choice;
    }
    choice.priceRatio = in.proceedsPerCast / (in.inputsPerCast * (1.0 + kept));
    double const castCap = in.inputsPerCast * choice.priceRatio;  // the proceeds less the margin: a cast's most
    double const budget = std::floor(std::clamp(share, 0.0, 1.0) * static_cast<double>(in.spendable));
    double const left = std::max(budget - static_cast<double>(in.committed), 0.0);
    double const byShare = std::floor(left / castCap);
    std::uint32_t const wanted = (units + each - 1) / each;
    choice.casts = byShare >= wanted ? wanted : static_cast<std::uint32_t>(std::max(byShare, 0.0));
    if (!choice.casts)
    {
        choice.reason = Reason::Share;
        return choice;
    }
    choice.spendCap = static_cast<std::uint64_t>(std::floor(castCap * choice.casts));
    choice.reason = Reason::Buy;
    return choice;
}

// The most one unit of an input weighed at `unitPrice` may cost under the choice: its price raised by the ratio
inline std::uint32_t LimitEach(std::uint32_t unitPrice, Choice const& choice)
{
    double const limit = std::floor(static_cast<double>(unitPrice) * choice.priceRatio);
    return limit >= static_cast<double>(std::numeric_limits<std::uint32_t>::max())
               ? std::numeric_limits<std::uint32_t>::max()
               : static_cast<std::uint32_t>(std::max(limit, 0.0));
}

// What a buyer pays at most for the only input of a cast that brings `proceeds` (cut and deposit off): the highest
// whole price they still beat by the margin, as Decide asks; 0 none. An enchanter's price for a green it breaks down,
// read by the green's seller (economy 2 ED2a, AH.45)
inline std::uint64_t BuyerPays(double proceeds, double margin = MARGIN)
{
    double const cost = 1.0 + std::max(margin, 0.0);
    double most = std::ceil(proceeds / cost) - 1.0;
    if (most > 0.0 && !(proceeds > most * cost))
        most -= 1.0;
    return most > 0.0 ? static_cast<std::uint64_t>(most) : 0;
}

// ---- one product's order (EC40b): which inputs to buy, from what the crafter holds and what the house offers ----
struct Reagent
{
    std::uint32_t item{0};
    std::uint32_t perCast{0};
    std::uint32_t spare{0};           // units held that nothing else claims
    std::uint32_t price{0};           // copper a unit at the cheapest buyout (LotPriceEach); 0 none stands
    std::uint32_t heldCopperEach{0};  // copper: what a held unit counts
};

// The casts the spare units make alone: their products answer the asks as held units do (Own::held)
inline std::uint32_t HeldCasts(std::vector<Reagent> const& reagents)
{
    std::uint32_t casts = std::numeric_limits<std::uint32_t>::max();
    for (Reagent const& reagent : reagents)
        if (reagent.perCast)
            casts = std::min(casts, reagent.spare / reagent.perCast);
    return casts == std::numeric_limits<std::uint32_t>::max() ? 0 : casts;
}

// The casts the asks still want on top of those: at most a lot of products, and what the units left of an input the
// house lacks allow
inline std::uint32_t WantedCasts(std::vector<Reagent> const& reagents, std::uint32_t openUnits,
                                 std::uint32_t productsPerCast)
{
    std::uint32_t const each = std::max<std::uint32_t>(productsPerCast, 1);
    std::uint32_t const own = HeldCasts(reagents);
    std::uint32_t casts = (std::min(openUnits, Market::MAX_LOT) + each - 1) / each;
    for (Reagent const& reagent : reagents)
        if (reagent.perCast && !reagent.price)
            casts = std::min(casts, (reagent.spare - own * reagent.perCast) / reagent.perCast);
    return casts;
}

// The units of an input to buy for the casts, beside the units the crafter's own casts leave
inline std::uint32_t UnitsToBuy(Reagent const& reagent, std::uint32_t ownCasts, std::uint32_t casts)
{
    std::uint32_t const left = reagent.spare - ownCasts * reagent.perCast;
    std::uint32_t const need = casts * reagent.perCast;
    return need > left ? need - left : 0;
}

// Copper a unit of a lot costs a buyer who wants `wanted` units (0: every unit counts), rounded up: a lot is bought
// whole and its units beyond the need are worth nothing to the line, so they are no discount
inline std::uint64_t LotPriceEach(std::uint64_t buyout, std::uint32_t lotUnits, std::uint32_t wanted)
{
    std::uint64_t const units = std::max<std::uint32_t>(wanted ? std::min(lotUnits, wanted) : lotUnits, 1);
    return std::max<std::uint64_t>((buyout + units - 1) / units, 1);
}

struct Plan
{
    Choice choice;
    double inputsPerCast{0.0};    // copper: a cast's bought inputs
    double proceedsPerCast{0.0};  // copper: a cast's products listed
    Order order;                  // its casts and inputs; empty without a purchase
};

// Decide for a product by its reagents, on top of the casts the spare units make alone: an input the house lacks comes
// from the spare units left and bounds the casts, one whose spare units cover every cast wanted is not bought, any
// other is bought for what the spare units lack. The proceeds must beat both by the margin, the held inputs at what
// they count (the house's price where that is more); only the bought ones take of the share. `in` carries the asks,
// the purse and the relist answer; proceedsOf(inputs) a cast's proceeds by what its inputs cost
template <class ProceedsOf>
Plan PlanOrder(std::vector<Reagent> const& reagents, Input in, ProceedsOf&& proceedsOf)
{
    Plan plan;
    std::uint32_t const each = std::max<std::uint32_t>(in.productsPerCast, 1);
    std::uint32_t const own = HeldCasts(reagents);
    std::uint32_t const casts = WantedCasts(reagents, in.openUnits, each);
    auto const left = [own](Reagent const& reagent) { return reagent.spare - own * reagent.perCast; };

    double bought = 0.0;
    double held = 0.0;
    for (Reagent const& reagent : reagents)
        if (reagent.price && UnitsToBuy(reagent, own, casts))
            bought += static_cast<double>(reagent.price) * reagent.perCast;
        else
            held += static_cast<double>(std::max(reagent.price, reagent.heldCopperEach)) * reagent.perCast;
    if (casts)
    {
        plan.inputsPerCast = bought;
        plan.proceedsPerCast = proceedsOf(bought + held);
        in.openUnits = std::min(in.openUnits, casts * each);
    }
    in.inputsPerCast = plan.inputsPerCast;
    in.proceedsPerCast = plan.proceedsPerCast - held * (1.0 + MARGIN);
    plan.choice = Decide(in);
    if (!plan.choice.casts)
        return plan;
    plan.order.productsPerCast = each;
    plan.order.casts = plan.choice.casts;
    for (Reagent const& reagent : reagents)
        if (reagent.perCast)
            plan.order.inputs.push_back({reagent.item, reagent.perCast, left(reagent),
                                         LimitEach(reagent.price, plan.choice), reagent.heldCopperEach, 0, 0});
    return plan;
}

// The units of an input still to buy for the casts
inline std::uint32_t UnitsLeft(OrderInput const& input, std::uint32_t casts)
{
    std::uint64_t const need = static_cast<std::uint64_t>(casts) * input.perCast;
    std::uint64_t const have = static_cast<std::uint64_t>(input.spare) + input.bought;
    return need > have ? static_cast<std::uint32_t>(need - have) : 0;
}

// ---- the asks for the inputs an order finds nowhere (economy 2 ED2a) ----
struct InputAsk
{
    std::uint32_t item{0};
    std::uint32_t product{0};
    std::uint32_t units{0};
    std::uint32_t limitEach{0};  // copper: the most the crafter pays for one
};

struct AskPlan
{
    Choice choice;  // the order's, had the missing inputs stood at their known prices
    std::vector<InputAsk> asks;
};

// The asks a crafter leaves for the inputs of a product that stand nowhere (Reagent::price 0): the units its casts lack
// of them at the most it would pay (LimitEach), where the product pays at the price it knows of each (knownPrice(item)
// copper a unit: the typical price, else the reference value; an input without one: no ask). Only what the product's
// own open asks pay a cast counts (askedPerCast: Weigher::AskedProceeds, cut and deposit off), never its typical price
// nor a price made from its inputs.
// The bound: a cast's limits together are at most the product's asks / (1 + MARGIN), less the cut. So an ask lies under
// what the buyers behind it pay, each further link under the one before, and asks that feed each other in a ring
// shrink with every step: no ask raises itself.
// Only the market simulation calls it: live it would make new asks
template <class KnownPrice>
AskPlan AsksForInputs(std::uint32_t product, std::vector<Reagent> reagents, Input const& in, double askedPerCast,
                      KnownPrice&& knownPrice)
{
    AskPlan plan;
    std::vector<std::uint32_t> missing;
    for (Reagent& reagent : reagents)
    {
        if (!reagent.perCast || reagent.price)
            continue;
        reagent.price = knownPrice(reagent.item);
        if (!reagent.price)
            return plan;
        missing.push_back(reagent.item);
    }
    if (missing.empty())
        return plan;
    Plan const order = PlanOrder(reagents, in, [askedPerCast](double) { return askedPerCast; });
    plan.choice = order.choice;
    for (OrderInput const& input : order.order.inputs)
    {
        std::uint32_t const units = UnitsLeft(input, order.order.casts);
        if (units && input.limitEach && std::find(missing.begin(), missing.end(), input.item) != missing.end())
            plan.asks.push_back({input.item, product, units, input.limitEach});
    }
    return plan;
}

// One ask an item (the record keeps one a buyer, EC47): of two products that lack it the one that pays more for it; the
// other asks once that one is served
inline void AddAsk(std::vector<InputAsk>& asks, InputAsk const& ask)
{
    auto const same = std::find_if(asks.begin(), asks.end(), [&ask](InputAsk const& a) { return a.item == ask.item; });
    if (same == asks.end())
        asks.push_back(ask);
    else if (ask.limitEach > same->limitEach)
        *same = ask;
}

// The casts one input's units allow, at most the order's
inline std::uint32_t CastsOf(Order const& order, OrderInput const& input)
{
    std::uint64_t const have = static_cast<std::uint64_t>(input.spare) + input.bought;
    return input.perCast ? static_cast<std::uint32_t>(std::min<std::uint64_t>(order.casts, have / input.perCast))
                         : order.casts;
}

// The casts every input's units allow, none before a purchase
inline std::uint32_t CastsOf(Order const& order)
{
    std::uint32_t casts = order.casts;
    bool bought = false;
    for (OrderInput const& input : order.inputs)
    {
        casts = std::min(casts, CastsOf(order, input));
        bought = bought || input.bought;
    }
    return bought ? casts : 0;
}

// An order the stop can craft
inline bool HasCrafts(Run const& run)
{
    return std::any_of(run.orders.begin(), run.orders.end(),
                       [](Order const& order) { return !order.crafted && CastsOf(order) > 0; });
}

// The units of an item in the bags the orders' casts take, which a visit does not list before it buys the rest; none
// once the stop crafted
inline std::uint32_t HeldUnits(Run const& run, std::uint32_t item)
{
    std::uint64_t units = 0;
    for (Order const& order : run.orders)
        for (OrderInput const& input : order.inputs)
            if (input.item == item && !run.placed)
                units += std::min<std::uint64_t>(input.spare, static_cast<std::uint64_t>(order.casts) * input.perCast);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(units, std::numeric_limits<std::uint32_t>::max()));
}

// What a product of `casts` casts cost in copper, rounded up: the bought units first, at the price paid, the rest at
// what a held unit counts
inline std::uint64_t MadeCopperEach(Order const& order, std::uint32_t casts)
{
    double copper = 0.0;
    for (OrderInput const& input : order.inputs)
    {
        std::uint64_t const need = static_cast<std::uint64_t>(casts) * input.perCast;
        std::uint64_t const bought = std::min<std::uint64_t>(need, input.bought);
        if (bought)
            copper += static_cast<double>(input.paid) * static_cast<double>(bought) / input.bought;
        copper += static_cast<double>(need - bought) * input.heldCopperEach;
    }
    double const products = static_cast<double>(casts) * std::max<std::uint32_t>(order.productsPerCast, 1);
    return products > 0.0 ? static_cast<std::uint64_t>(std::ceil(copper / products - 1e-9)) : 0;
}
}  // namespace SaleInputs

#endif
