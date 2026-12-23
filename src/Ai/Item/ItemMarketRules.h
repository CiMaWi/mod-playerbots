/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMMARKETRULES_H
#define _PLAYERBOT_ITEMMARKETRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

#include "ItemDemandRules.h"

// What a bot wants from a market (economy EC59a, EC.26): any use item it can use that a vendor sells or a player can
// make, at most at what it saves the bot. Read for an auction visit only; the demand answer every bot rebuilds stays as
// it is, so a held unit keeps its verdict and its worth. Pure and std only; the list's order does not matter.
//
// The candidates are the entries flagged offered (a count of 0 when none is held): the vendors' offers and the crafted
// goods (CraftedUses.h Goods). The bot's holdings are the other counts, as the caller counts them (bags, bank, mail).
// Food, drink, buff food and class coatings (poisons) are upkeep's and never wanted here; a rogue wants no coating.
//
// Per slot under its stock at most one want. If one or more candidates stand in the house for less than they are worth,
// the one with the most worth above its price; else the one with the most worth above its reference value: an ask, for
// a crafter to answer. None worth more than its reference value: no want. A flask and the elixirs are never both
// wanted: the way the bot holds units of, else the one that brings more. An off hand's coating is wanted only while
// demand would keep it for that hand: the bot must not buy what it then sells.
namespace ItemUse
{
// What the market says of a list entry, per unit in copper; 0: none
struct MarketFact
{
    std::uint32_t houseCopper{0};      // the cheapest unit in the house now
    std::uint32_t referenceCopper{0};  // ItemReference::copper
    std::uint32_t vendorCopper{0};     // a spawned vendor stocks it at this price
};

struct MarketWant
{
    DemandSlot slot{DemandSlot::Heal};
    std::uint32_t entry{0};
    std::uint32_t units{0};
    std::uint32_t worthCopperEach{0};  // what one saves the bot (MarketWorth): AuctionRules::UseLine's worth
    std::uint32_t limitCopperEach{0};  // the most it pays: that worth at its need of gold, at most a vendor's price
    std::uint32_t priceCopperEach{0};  // what it was chosen by: the house's unit, or an ask's reference value
    bool ask{false};                   // none in the house for less than its worth
};

// Buffs and coatings are paid after bags, path materials and gear, before inputs to make for sale (EC.26); healing,
// mana and the other fight items first, as before
constexpr bool PaidLate(DemandSlot slot) { return IsBuffDemandSlot(slot) || IsCoatDemandSlot(slot); }

// The most a unit is paid: its worth over the bot's share (AuctionRules::WorthShare, at least 1: a bot short of gold
// weighs copper more), at most a stocking vendor's price. Equal to the ceiling of AuctionRules::UseLine
inline std::uint32_t MarketLimit(std::uint32_t worthCopperEach, std::uint32_t vendorCopperEach, float share)
{
    double const weight = std::isfinite(share) && share > 1.0f ? static_cast<double>(share) : 1.0;
    std::uint32_t const limit = static_cast<std::uint32_t>(std::floor(static_cast<double>(worthCopperEach) / weight));
    return vendorCopperEach ? std::min(limit, vendorCopperEach) : limit;
}

namespace MarketDetail
{
using DemandDetail::Item;

struct Choice  // one (slot, entry) the bot can use
{
    std::size_t item{0};  // the first of its records
    std::uint32_t entry{0};
    float pull{0.0f};
    float saves{0.0f};
    std::uint16_t itemLevel{0};
    MarketFact fact;
};

struct Picked
{
    MarketWant want;
    std::size_t item{0};
    double gain{0.0};  // copper a unit, 0: nothing picked
};

// The slot demand gives a coating beside the ones held (its pickers' order: the main hand's pick, then the off hand's)
inline DemandSlot HandOf(BuffBot const& bot, DemandDetail::Hands const& hands, std::vector<Item const*> had,
                         Item const& item)
{
    // Demand's order, so a tie goes the same way
    had.push_back(&item);
    std::sort(
        had.begin(), had.end(), [](Item const* a, Item const* b)
        { return std::tie(a->entry.item.entry, a->entry.record) < std::tie(b->entry.item.entry, b->entry.record); });
    std::vector<UsableEntry> list;
    std::vector<Record> records;
    std::vector<BuffWeights> stats;
    std::vector<PoisonKind> kinds;
    for (Item const* one : had)
    {
        list.push_back(DemandDetail::Pickable(one->entry));
        records.push_back(*one->record);
        stats.push_back(one->stats);
        kinds.push_back(one->poison);
    }
    int const self = static_cast<int>(std::find(had.begin(), had.end(), &item) - had.begin());
    if (hands.main.found && PickCoating(bot, list, records, stats, hands.main, false, kinds).index == self)
        return DemandSlot::CoatMain;
    if (hands.off.found && PickCoating(bot, list, records, stats, hands.off, true, kinds).index == self)
        return DemandSlot::CoatOff;
    return item.coatScore[0] > 0.0f ? DemandSlot::CoatMain : DemandSlot::CoatOff;
}

// The slot's one want among its choices; bestPull: the strongest usable of the slot, held or not
inline Picked Pick(DemandSlot slot, std::vector<Choice> const& choices, float bestPull, float share)
{
    Picked best;
    auto const rank = [](Picked const& picked, Choice const& choice)
    { return std::make_tuple(!picked.want.ask, picked.gain, choice.pull, -int(choice.itemLevel), ~choice.entry); };
    Choice const* chosen = nullptr;
    for (Choice const& choice : choices)
    {
        Picked next;
        next.item = choice.item;
        next.want.slot = slot;
        next.want.entry = choice.entry;
        next.want.worthCopperEach = DemandDetail::MarketWorth(choice.saves, choice.pull, bestPull);
        next.want.limitCopperEach = MarketLimit(next.want.worthCopperEach, choice.fact.vendorCopper, share);
        std::uint32_t const worth = MarketLimit(next.want.worthCopperEach, 0, share);
        auto const takes = [&](std::uint32_t price)
        { return price && price < worth && price <= next.want.limitCopperEach; };
        if (takes(choice.fact.houseCopper))
            next.want.priceCopperEach = choice.fact.houseCopper;
        else if (takes(choice.fact.referenceCopper))
        {
            next.want.priceCopperEach = choice.fact.referenceCopper;
            next.want.ask = true;
        }
        else
            continue;
        next.gain = static_cast<double>(worth) - next.want.priceCopperEach;
        if (!chosen || rank(best, *chosen) < rank(next, choice))
        {
            best = next;
            chosen = &choice;
        }
    }
    return best;
}
}  // namespace MarketDetail

// facts[i] belongs to input.list[i]; share: AuctionRules::WorthShare. None for a bot that is not persistent and for the
// control cohort. In slot order
inline std::vector<MarketWant> MarketWants(DemandInput const& input, std::span<MarketFact const> facts, float share)
{
    using MarketDetail::Choice;
    using MarketDetail::Item;
    std::vector<MarketWant> wants;
    if (!input.persistent || input.control)
        return wants;

    // What the bot holds and wants to hold, by demand itself from the holdings alone
    DemandInput holdings = input;
    holdings.offered = {};
    holdings.made = {};
    DemandAnswer const demand = Demand(holdings);

    BuffBot const bot = DemandDetail::MarketBotOf(input);
    DemandDetail::Hands const hands = DemandDetail::HandsOf(input);
    std::size_t const count = std::min({input.list.size(), input.records.size(), input.canUse.size(), facts.size()});
    std::vector<Item> items;
    items.reserve(count);
    std::array<std::vector<Choice>, DEMAND_SLOT_COUNT> choices;
    std::vector<Item const*> coatings;  // held
    std::vector<Choice> coats;
    std::array<float, DEMAND_SLOT_COUNT> bestPull{};
    for (std::size_t i = 0; i < count; ++i)
    {
        bool const candidate = i < input.offered.size() && input.offered[i];
        if (!input.list[i].count && !candidate)
            continue;
        Item item;
        item.entry = input.list[i];
        item.entry.ready = true;
        item.record = &input.records[i];
        item.canUse = input.canUse[i] != 0;
        item.stats = i < input.coatStats.size() ? input.coatStats[i] : BuffWeights{};
        item.poison = i < input.poisonKinds.size() ? input.poisonKinds[i] : PoisonKind::None;
        if (!DemandSlotOf(item.entry, *item.record, input.usesMana, item.slot) || item.slot == DemandSlot::Food ||
            item.slot == DemandSlot::Drink || item.slot == DemandSlot::WellFed)
            continue;
        bool const coat = IsCoatDemandSlot(item.slot);
        if (coat && input.cls == UpkeepNeeds::CLASS_ROGUE)
            continue;
        DemandDetail::Judge(input, bot, hands, item);
        if (!item.usable)
            continue;
        items.push_back(item);  // reserved: the pointers below stay
        Item const& kept = items.back();
        if (coat && kept.entry.count)
            coatings.push_back(&kept);
        if (coat)
            for (std::size_t hand = 0; hand < 2; ++hand)
            {
                float& best = bestPull[static_cast<std::size_t>(DemandSlot::CoatMain) + hand];
                best = std::max(best, kept.coatScore[hand]);
            }
        else
        {
            float& best = bestPull[static_cast<std::size_t>(kept.slot)];
            best = std::max(best, kept.strength);
        }
        if (!candidate || (coat && kept.record->needs.classMask))
            continue;

        // One choice per (slot, entry): an item's records of one slot merge, as in demand
        std::vector<Choice>& of = coat ? coats : choices[static_cast<std::size_t>(kept.slot)];
        Choice next{items.size() - 1,       kept.entry.item.entry,
                    kept.strength,          DemandDetail::Saves(input, bot, kept),
                    kept.record->itemLevel, facts[i]};
        auto const same =
            std::find_if(of.begin(), of.end(), [&](Choice const& known) { return known.entry == next.entry; });
        if (same == of.end())
            of.push_back(next);
        else
        {
            same->pull = std::max(same->pull, next.pull);
            same->saves = std::max(same->saves, next.saves);
        }
    }

    auto const take = [&](MarketDetail::Picked const& picked)
    {
        // An item with uses of two slots is wanted once
        if (picked.gain > 0.0 && std::none_of(wants.begin(), wants.end(),
                                              [&](MarketWant const& want) { return want.entry == picked.want.entry; }))
            wants.push_back(picked.want);
    };
    auto const pick = [&](DemandSlot slot, std::vector<Choice> const& of)
    {
        std::size_t const s = static_cast<std::size_t>(slot);
        DemandLine const& line = demand.lines[s];
        float rate = std::isfinite(input.slotUsePerHour[s]) && input.slotUsePerHour[s] > 0.0f ? input.slotUsePerHour[s]
                                                                                              : DEMAND_USE_PER_HOUR[s];
        if (input.raidSet)
            rate = std::max(rate, RaidUsePerHour(slot, input.role, input.usesMana));
        std::uint32_t const stock =
            UpkeepNeeds::StockUnits(rate, input.thrift, UpkeepNeeds::StockCap(StockKindOf(slot)));
        MarketDetail::Picked picked;
        if (line.held < stock)
            picked = MarketDetail::Pick(slot, of, bestPull[s], share);
        picked.want.units = stock > line.held ? stock - line.held : 0;
        return picked;
    };

    for (std::size_t s = 0; s < static_cast<std::size_t>(DemandSlot::Flask); ++s)
        take(pick(static_cast<DemandSlot>(s), choices[s]));

    auto const choicesOf = [&](DemandSlot slot) -> std::vector<Choice> const&
    { return choices[static_cast<std::size_t>(slot)]; };
    auto const heldOf = [&](DemandSlot slot) { return demand.lines[static_cast<std::size_t>(slot)].held > 0; };
    MarketDetail::Picked const flask = pick(DemandSlot::Flask, choicesOf(DemandSlot::Flask));
    MarketDetail::Picked const battle = pick(DemandSlot::BattleElixir, choicesOf(DemandSlot::BattleElixir));
    MarketDetail::Picked const guardian = pick(DemandSlot::GuardianElixir, choicesOf(DemandSlot::GuardianElixir));
    bool const holdsFlask = heldOf(DemandSlot::Flask);
    bool const holdsElixir = heldOf(DemandSlot::BattleElixir) || heldOf(DemandSlot::GuardianElixir);
    if (holdsFlask != holdsElixir ? holdsFlask : DemandDetail::FlaskWay(flask.gain, battle.gain, guardian.gain))
        take(flask);
    else
    {
        take(battle);
        take(guardian);
    }
    take(pick(DemandSlot::Scroll, choicesOf(DemandSlot::Scroll)));

    // The hands: the main hand's coating first, then the off hand's beside it
    for (std::size_t hand = 0; hand < 2; ++hand)
    {
        DemandSlot const slot = hand == 0 ? DemandSlot::CoatMain : DemandSlot::CoatOff;
        std::vector<Choice> of;
        for (Choice const& choice : coats)
            if (MarketDetail::HandOf(bot, hands, coatings, items[choice.item]) == slot)
            {
                of.push_back(choice);
                of.back().pull = items[choice.item].coatScore[hand];
            }
        MarketDetail::Picked const picked = pick(slot, of);
        take(picked);
        if (picked.gain > 0.0)
            coatings.push_back(&items[picked.item]);
    }
    return wants;
}

// A crafter makes its own first (EC.26): no market want of an item demand has it make (DemandAnswer::makes)
inline void DropOwnMakes(std::vector<MarketWant>& wants, std::span<DemandMake const> makes)
{
    std::erase_if(wants,
                  [makes](MarketWant const& want)
                  {
                      return std::any_of(makes.begin(), makes.end(),
                                         [&want](DemandMake const& make) { return make.entry == want.entry; });
                  });
}
}  // namespace ItemUse

#endif
