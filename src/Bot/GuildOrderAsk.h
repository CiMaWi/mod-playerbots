/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERASK_H
#define _PLAYERBOT_GUILDORDERASK_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "GuildOrderLedger.h"
#include "GuildOrderRules.h"

// What a bot holds for the guild orders it is part of, and which of its wants becomes an order (guilds WGU4c).
// Game-free; tests/guild-order-ask-selftest.cpp.
//
// The held units come before the bot's own use of an item: what its skill path, its quests or its stock keep is kept on
// top of them, but for a gatherer's goods (HeldForCrafts). The units the guild bank marked are no third share: they are
// the order's or the bot's own.
namespace GuildOrderRules
{
// ---- What is held

inline uint32_t UnitsIn(std::vector<Material> const& materials, uint32_t entry)
{
    uint32_t units = 0;
    for (Material const& each : materials)
        if (each.entry == entry)
            units += each.units;
    return units;
}

// The units of the item `bot` holds for the order: the asker its materials until they are sent, the crafter what it
// got and what it makes of it until that is sent. A crafter's materials and product are both held in full: how many
// casts are done is not the order's to know, and it holds too much only until its next mail
inline uint32_t UnitsFor(Order const& order, uint32_t bot, uint32_t entry)
{
    uint32_t const product = entry == order.item ? order.units : 0;
    if (!TakesMaterials(order.kind))
        return order.state == State::Asked && bot == order.crafter ? product : 0;
    if (order.state == State::Asked)
        return bot == order.asker ? UnitsIn(order.materials, entry) : 0;
    if (!IsOpen(order) || bot != order.crafter)
        return 0;
    uint32_t const extra = UnitsIn(order.extra, entry);
    return order.state == State::Rest ? extra : UnitsIn(order.materials, entry) + extra + product;
}

// Of the orders the bot asked for: what it has to mail
inline uint32_t AskedUnits(BotOrders const& orders, uint32_t entry)
{
    uint32_t units = 0;
    for (Order const& order : orders.asked)
        units += UnitsFor(order, order.asker, entry);
    return units;
}

inline uint32_t HeldUnits(BotOrders const& orders, uint32_t entry)
{
    uint32_t units = AskedUnits(orders, entry);
    for (Order const& order : orders.toMake)
        units += UnitsFor(order, order.crafter, entry);
    return units;
}

// Of them, what the bot's own crafts leave alone and its own need does not count. A gatherer's goods are its own until
// they are mailed: were they not, its skill path would go and gather its herbs a second time, for the order. What a
// sponsor bought is the asker's
inline uint32_t HeldForCrafts(BotOrders const& orders, uint32_t entry)
{
    uint32_t units = AskedUnits(orders, entry);
    for (Order const& order : orders.toMake)
        if (order.kind != Kind::Gather)
            units += UnitsFor(order, order.crafter, entry);
    return units;
}

// The units of an entry that no sale, listing or deposit takes; 0: no order holds any, the bot's other keeps decide
constexpr uint32_t OrderKeep(uint32_t held, uint32_t ownUse) { return held ? held + ownUse : 0; }

// The bot's own of what it carries
constexpr uint32_t OwnOf(uint32_t carried, uint32_t held) { return carried > held ? carried - held : 0; }

// The bot's own of what waits in its mail: what an order holds beyond the bags is there, its materials still unopened
constexpr uint32_t OwnInMail(uint32_t mailed, uint32_t inBags, uint32_t held)
{
    return OwnOf(mailed, OwnOf(held, inBags));
}

// The units that may leave the bot for good: neither an order's nor the guild bank's
constexpr uint32_t MayLeave(uint32_t carried, uint32_t marked, uint32_t held)
{
    return OwnOf(carried, std::max(marked, held));
}

// ---- What becomes an order

// The items one mail holds: the materials go in one mail, and so does the product
constexpr uint32_t ORDER_STACKS = 12;

struct StackedUnits
{
    uint32_t units = 0;  // of one cast
    uint32_t stack = 1;  // the most one stack holds
};

constexpr uint32_t StacksFor(uint64_t units, uint32_t stack)
{
    uint32_t const size = std::max<uint32_t>(stack, 1);
    return static_cast<uint32_t>((units + size - 1) / size);
}

// The mail items of the materials of so many casts
inline uint32_t MaterialStacks(std::vector<StackedUnits> const& reagents, uint32_t casts)
{
    uint32_t stacks = 0;
    for (StackedUnits const& each : reagents)
        stacks += StacksFor(static_cast<uint64_t>(each.units) * casts, each.stack);
    return stacks;
}

// The casts for the wanted units, or as many of them as one mail each way takes; 0: not even one
inline uint32_t CastsThatFit(uint32_t units, StackedUnits const& product, std::vector<StackedUnits> const& reagents)
{
    // A stack has a unit at least, so no more casts than this fit
    uint32_t casts = std::min(CastsFor(units, product.units), ORDER_STACKS * std::max<uint32_t>(product.stack, 1));
    while (casts && (StacksFor(static_cast<uint64_t>(product.units) * casts, product.stack) > ORDER_STACKS ||
                     MaterialStacks(reagents, casts) > ORDER_STACKS))
        --casts;
    return casts;
}

// A lot with a buyout; it is bought whole, but priced by the unit
struct Lot
{
    uint64_t each = 0;
    uint32_t units = 0;
};

// The units at the cheapest lots' prices; none: too few are on offer
inline std::optional<uint64_t> CostOf(std::vector<Lot> lots, uint32_t units)
{
    std::sort(lots.begin(), lots.end(), [](Lot const& a, Lot const& b) { return a.each < b.each; });
    uint64_t copper = 0;
    for (Lot const& lot : lots)
    {
        uint32_t const taken = std::min(lot.units, units);
        copper += lot.each * taken;
        units -= taken;
    }
    return units ? std::nullopt : std::optional<uint64_t>(copper);
}

// What the asker would pay for the units without a crafter: the house's price, but never more than they are worth to it
inline uint64_t LimitOf(std::optional<uint64_t> const& offer, uint64_t worthEach, uint32_t units)
{
    uint64_t const worth = worthEach * units;
    return offer ? std::min(*offer, worth) : worth;
}

// One material of a planned order
struct Supply
{
    uint32_t units = 0;
    uint32_t atHand = 0;     // in the bags, beyond the bot's own use and its other orders
    uint32_t banked = 0;     // in the guild bank, as the bot last saw it
    uint64_t worthEach = 0;  // copper: its market value
    std::vector<Lot> lots;
};

struct Weighed
{
    bool supplied = false;  // AskFacts::supplied
    uint64_t worth = 0;     // AskFacts::materials
};

// `purse`: what the bot may spend, the postage included
inline Weighed Weigh(std::vector<Supply> const& supplies, uint64_t purse, uint32_t postage)
{
    Weighed weighed;
    weighed.supplied = !supplies.empty();
    uint64_t toPay = postage;
    for (Supply const& each : supplies)
    {
        weighed.worth += each.worthEach * each.units;
        std::optional<uint64_t> const price =
            CostOf(each.lots, OwnOf(each.units, std::min(each.units, each.atHand + each.banked)));
        weighed.supplied = weighed.supplied && price;
        toPay += price.value_or(0);
    }
    weighed.supplied = weighed.supplied && toPay <= purse;
    return weighed;
}

// The most a unit of a material may cost the asker, so that all of them at their limits cost what the product does
inline uint64_t MaterialLimit(uint64_t worthEach, uint64_t materials, uint32_t postage, uint64_t product)
{
    if (!materials || product <= postage)
        return 0;
    return static_cast<uint64_t>(static_cast<double>(worthEach) * static_cast<double>(product - postage) /
                                 static_cast<double>(materials));
}

// One way to get a wanted item: a recipe to be cast, or a material to be gathered (no spell, no materials)
struct WishRecipe
{
    uint32_t spell = 0;
    uint32_t units = 0;
    std::vector<Material> materials;
    Weighed weighed;
    uint32_t postage = 0;
    uint64_t offer = 0;  // AskFacts::offer
    Kind kind = Kind::Craft;
    uint16_t skill = 0;     // gather: the gathering skill
    uint32_t reqSkill = 0;  // gather: the lowest value that gathers it
};

struct WishLine
{
    uint32_t item = 0;
    bool mailable = false;
    std::vector<WishRecipe> recipes;
};

// What a bot wants made or gathered, in its order, as it weighed it on its own thread. Who can make it the guild book
// knows
struct Wish
{
    uint32_t asker = 0;
    std::vector<WishLine> lines;
};

struct Chosen
{
    Ask answer = Ask::Nobody;
    Order order;  // the one to ask for, or the one that came nearest to it
};

// The first that is worth asking. `makersOf(recipe)`: the members that can cast it, or gather it
template <typename MakersOf>
Chosen ChooseWish(Wish const& wish, BotOrders const& own, MakersOf const& makersOf, uint32_t now)
{
    Chosen nearest;
    bool any = false;
    for (WishLine const& line : wish.lines)
        for (WishRecipe const& recipe : line.recipes)
        {
            AskFacts facts;
            facts.kind = recipe.kind;
            facts.mailable = line.mailable;
            facts.crafter = PickCrafter(makersOf(recipe), wish.asker, recipe.kind);
            facts.supplied = recipe.weighed.supplied;
            facts.materials = recipe.weighed.worth;
            facts.postage = recipe.postage;
            facts.offer = recipe.offer;
            AddOwnOrders(facts, own, line.item, now);
            Ask const answer = JudgeAsk(facts);
            // The refusals are in the order they are judged
            if (any && answer != Ask::Ask && answer <= nearest.answer)
                continue;

            any = true;
            nearest.answer = answer;
            nearest.order = {};
            nearest.order.kind = recipe.kind;
            nearest.order.asker = wish.asker;
            nearest.order.crafter = facts.crafter;
            nearest.order.item = line.item;
            nearest.order.units = recipe.units;
            nearest.order.spell = recipe.spell;
            nearest.order.materials = recipe.materials;
            if (answer == Ask::Ask)
                return nearest;
        }
    return nearest;
}
}  // namespace GuildOrderRules

#endif
