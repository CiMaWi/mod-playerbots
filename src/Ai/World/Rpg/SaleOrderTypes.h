/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SALEORDERTYPES_H
#define _PLAYERBOT_SALEORDERTYPES_H

#include <cstdint>
#include <vector>

// Economy EC40b: the products a crafter buys inputs for at an auction visit, kept until its trip has crafted them
// (BankMail::BotBankMail::saleRun). Std only, a bot's state holds them; the rules over them are SaleInputRules.h's
namespace SaleInputs
{
struct OrderInput
{
    std::uint32_t item{0};
    std::uint32_t perCast{0};
    std::uint32_t spare{0};           // units in the bags at the decision that nothing else claims
    std::uint32_t limitEach{0};       // copper: the most a bought unit may cost
    std::uint32_t heldCopperEach{0};  // copper: what a unit from the spare ones counts
    std::uint32_t bought{0};          // units bought at the visit
    std::uint64_t paid{0};            // copper they cost
};

struct Order
{
    std::uint32_t spell{0};
    std::uint32_t product{0};
    std::uint32_t productsPerCast{1};
    std::uint32_t casts{0};
    std::vector<OrderInput> inputs;
    bool crafted{false};  // its craft visit began
};

// Units of an input the crafter's own spare units put into casts for the asks (M8-16)
struct HeldInput
{
    std::uint32_t item{0};
    std::uint32_t units{0};
};

struct Run
{
    std::vector<Order> orders;  // their inputs are bought at the auction visit
    std::vector<HeldInput> ownCasts;
    std::vector<Order> crafts;  // the orders the stop took over to craft; with any, no more are bought on the trip
};
}  // namespace SaleInputs

#endif
