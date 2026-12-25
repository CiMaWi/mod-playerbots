/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDORDERLEGS_H
#define _PLAYERBOT_GUILDORDERLEGS_H

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "GuildOrderAsk.h"
#include "GuildOrderLedger.h"
#include "GuildOrderRules.h"

// What each end of an open guild order does next, and the mails between them (guilds WGU4c). Game-free;
// tests/guild-order-legs-selftest.cpp. The live part is GuildOrderWork.h.
//
// - An end acts by what lies in its bags and its mail now, not by what it remembers: a restart or a lost word changes
//   nothing of what is owed.
// - A mail names its order and its leg in the end of its subject, so its reader knows both when the order is long over.
namespace GuildOrderRules
{
// ---- The mark in the subject: "<text> #<order><leg>"

enum class Leg : uint8_t
{
    None,       // no order's mail
    Materials,  // the asker's
    Product,
    Back  // the crafter gives back what it still has of the materials, with what it made of the rest
};
constexpr std::string_view LEG_LETTERS = " mpb";

struct OrderMark
{
    uint32_t order = 0;
    Leg leg = Leg::None;
};

inline std::string WriteMark(OrderMark const& mark)
{
    return "#" + std::to_string(mark.order) + LEG_LETTERS[static_cast<std::size_t>(mark.leg)];
}

// Only the last word counts: the text before it is in the bot's language
inline OrderMark ReadMark(std::string_view subject)
{
    std::size_t const at = subject.rfind('#');
    if (at == std::string_view::npos)
        return {};
    std::string_view const word = subject.substr(at + 1);
    if (word.size() < 2)
        return {};
    std::size_t const leg = LEG_LETTERS.find(word.back());
    if (leg == 0 || leg == std::string_view::npos)
        return {};
    OrderMark mark;
    char const* const end = word.data() + word.size() - 1;
    std::from_chars_result const read = std::from_chars(word.data(), end, mark.order);
    if (read.ec != std::errc() || read.ptr != end || !mark.order)
        return {};
    mark.leg = static_cast<Leg>(leg);
    return mark;
}

// What a mail of the leg tells once it is on its way
constexpr Event EventOf(Leg leg)
{
    return leg == Leg::Materials ? Event::MaterialsSent
           : leg == Leg::Product ? Event::ProductSent
                                 : Event::MaterialsReturned;
}

// ---- The reader

inline Order const* FindOrder(std::vector<Order> const& orders, uint32_t id)
{
    auto const found = std::find_if(orders.begin(), orders.end(), [id](Order const& each) { return each.id == id; });
    return found == orders.end() ? nullptr : &*found;
}

struct MailFacts
{
    OrderMark mark;
    uint32_t sender = 0;
    bool returned = false;  // it came back from its receiver
    bool opened = false;    // the bot began to take it out
};

struct MailRead
{
    MailStep step = MailStep::Take;
    std::optional<Event> tell;  // for the order the mark names; with SendBack once the mail is gone
};

// A delivered mail in the reader's mailbox. Only its own orders with the sender count: another's mark says nothing
inline MailRead JudgeMail(MailFacts const& mail, BotOrders const& own)
{
    if (mail.mark.leg == Leg::None)
        return {};
    if (mail.mark.leg == Leg::Materials && !mail.returned)
    {
        Order const* order = FindOrder(own.toMake, mail.mark.order);
        if (order && order->asker != mail.sender)
            order = nullptr;
        // A part of it is in the bags already: the rest comes out too, and one mail takes all of it back
        if (order && order->state == State::Returning && mail.opened)
            return {};
        MailStep const step = JudgeMaterialMail(order);
        if (step == MailStep::Tell)
            return {step, Event::MaterialsSent};
        return {step, step == MailStep::SendBack && order ? std::optional(Event::MaterialsReturned) : std::nullopt};
    }
    Order const* order = FindOrder(own.asked, mail.mark.order);
    if (!order || order->crafter != mail.sender)
        return {};
    // The materials that came back unopened are returned as well
    return {MailStep::Take, mail.mark.leg == Leg::Product ? Event::ProductSent : Event::MaterialsReturned};
}

// ---- What is due

struct WorkFacts
{
    std::vector<uint32_t> materials;  // per material of the order: the units in the bags that may go into its mail
    uint32_t product = 0;             // as many of the product
    uint32_t perCast = 0;             // 0: the recipe is gone
    bool inMail = false;              // the materials lie in the crafter's mailbox, delivered or not
    bool canMake = false;             // it knows the recipe, has the tools, and no try of it as things stand failed
};

struct Duty
{
    enum class Kind : uint8_t
    {
        None,  // the other end's turn, or a wait
        Send,
        Craft,
        GiveUp
    };
    Kind kind = Kind::None;
    Leg leg = Leg::None;  // Send
    uint32_t casts = 0;   // Craft
    bool operator==(Duty const&) const = default;
};

// The casts that are not done yet. A product the crafter had before counts like one it made: they are the same
constexpr uint32_t CastsLeft(Order const& order, WorkFacts const& facts)
{
    return CastsFor(OwnOf(order.units, facts.product), facts.perCast);
}

// A material's units for so many casts
inline uint32_t UnitsForCasts(Order const& order, Material const& material, uint32_t perCast, uint32_t casts)
{
    uint32_t const all = CastsFor(order.units, perCast);
    return all ? material.units / all * std::min(casts, all) : material.units;
}

inline bool HasMaterials(Order const& order, WorkFacts const& facts, uint32_t casts)
{
    for (std::size_t i = 0; i < order.materials.size(); ++i)
        if (i >= facts.materials.size() ||
            facts.materials[i] < UnitsForCasts(order, order.materials[i], facts.perCast, casts))
            return false;
    return true;
}

// The whole casts that are in the product
constexpr uint32_t CastsDone(Order const& order, WorkFacts const& facts)
{
    return facts.perCast ? std::min(facts.product / facts.perCast, CastsFor(order.units, facts.perCast)) : 0;
}

// An open order of the bot and what of the bags is for it
struct OrderWork
{
    Order const* order = nullptr;
    WorkFacts facts;
};

// Shares the bags out to the bot's orders: fills `materials` and `product` of each, from its other facts. Every unit
// goes to one order at most, so two orders of one item neither block nor rob each other: first what the bot makes for
// others, then the materials it owes, then what it gathered beyond its own use and what it bought as a gift; the older
// order first. An order whose materials still lie in the mailbox waits and takes nothing. `carried(entry)`,
// `ownUse(entry)`: units
template <typename Carried, typename OwnUse>
void ShareBags(std::vector<OrderWork>& works, uint32_t bot, Carried const& carried, OwnUse const& ownUse)
{
    std::map<uint32_t, uint32_t> left;
    auto const rest = [&](uint32_t entry) -> uint32_t&
    {
        auto const [found, first] = left.try_emplace(entry, 0);
        if (first)
            found->second = carried(entry);
        return found->second;
    };
    auto const take = [&](uint32_t entry, uint32_t units, uint32_t kept)
    {
        uint32_t& there = rest(entry);
        uint32_t const taken = std::min(units, OwnOf(there, kept));
        there -= taken;
        return taken;
    };
    auto const makes = [bot](OrderWork const& work)
    {
        return work.order->kind == Kind::Craft && work.order->state != State::Asked && IsOpen(*work.order) &&
               work.order->crafter == bot && !work.facts.inMail;
    };

    std::sort(works.begin(), works.end(),
              [](OrderWork const& a, OrderWork const& b) { return a.order->id < b.order->id; });
    for (OrderWork& work : works)
    {
        work.facts.product = 0;
        work.facts.materials.assign(work.order->materials.size(), 0);
    }
    for (OrderWork& work : works)
    {
        if (!makes(work))
            continue;
        Order const& order = *work.order;
        // What it is to make may be another's material
        uint32_t others = 0;
        for (OrderWork const& other : works)
            if (&other != &work && makes(other))
                others += UnitsIn(other.order->materials, order.item);
        work.facts.product = take(order.item, order.units, others);
        uint32_t const casts = CastsFor(order.units, work.facts.perCast) - CastsDone(order, work.facts);
        for (std::size_t i = 0; i < order.materials.size(); ++i)
            work.facts.materials[i] =
                take(order.materials[i].entry, UnitsForCasts(order, order.materials[i], work.facts.perCast, casts), 0);
    }
    for (OrderWork& work : works)
        if (work.order->kind == Kind::Craft && work.order->state == State::Asked && work.order->asker == bot)
            for (std::size_t i = 0; i < work.order->materials.size(); ++i)
                work.facts.materials[i] = take(work.order->materials[i].entry, work.order->materials[i].units, 0);
    for (OrderWork& work : works)
        if (!TakesMaterials(work.order->kind) && work.order->state == State::Asked && work.order->crafter == bot)
            work.facts.product = take(work.order->item, work.order->units,
                                      work.order->kind == Kind::Gather ? ownUse(work.order->item) : 0);
}

// The units of a leg's mail; none in a gift of gold
inline std::vector<Material> LoadOf(Order const& order, Leg leg, WorkFacts const& facts)
{
    if (leg == Leg::Materials)
        return order.materials;
    if (leg == Leg::Product)
        return order.item ? std::vector<Material>{{order.item, order.units}} : std::vector<Material>{};
    // Whole casts only: what its casts made and the materials of the others, the crafter's own units stay its own
    uint32_t const all = CastsFor(order.units, facts.perCast);
    uint32_t const done = CastsDone(order, facts);
    std::vector<Material> load;
    if (uint32_t const made = std::min(facts.perCast ? done * facts.perCast : facts.product, order.units))
        load.push_back({order.item, made});
    for (std::size_t i = 0; i < order.materials.size() && i < facts.materials.size(); ++i)
        if (uint32_t const units =
                std::min(facts.materials[i], UnitsForCasts(order, order.materials[i], facts.perCast, all - done)))
            load.push_back({order.materials[i].entry, units});
    return load;
}

inline Duty DutyOf(Order const& order, uint32_t bot, WorkFacts const& facts)
{
    using Kind = Duty::Kind;
    bool const made = facts.product >= order.units;  // a gift of gold has nothing to wait for
    if (!TakesMaterials(order.kind))
        return bot == order.crafter && order.state == State::Asked && made ? Duty{Kind::Send, Leg::Product} : Duty{};
    if (order.state == State::Asked)
        return bot == order.asker && !order.materials.empty() &&
                       HasMaterials(order, facts, CastsFor(order.units, facts.perCast))
                   ? Duty{Kind::Send, Leg::Materials}
                   : Duty{};
    if (!IsOpen(order) || bot != order.crafter || facts.inMail)
        return {};
    if (made)
        return {Kind::Send, Leg::Product};
    if (order.state == State::Returning)
        return LoadOf(order, Leg::Back, facts).empty() ? Duty{} : Duty{Kind::Send, Leg::Back};
    uint32_t const casts = CastsLeft(order, facts);
    if (!casts || !facts.canMake || !HasMaterials(order, facts, casts))
        return {Kind::GiveUp};
    return {Kind::Craft, Leg::None, casts};
}

// ---- The parcel: a mail takes whole stacks

struct BagStack
{
    uint32_t guid = 0;
    uint32_t entry = 0;
    uint32_t units = 0;
};

struct Parcel
{
    std::vector<uint32_t> items;  // the stacks that go; empty while one has to be split first, or units are missing
    uint32_t split = 0;           // the stack to split
    uint32_t splitUnits = 0;      // what comes off it
};

// Exactly the load's units: the largest stacks that fit, then a part of the smallest that is too large. With `partial`
// a load of more than one mail's stacks loses its last ones, else it does not go
inline Parcel ParcelOf(std::vector<BagStack> stacks, std::vector<Material> const& load, bool partial)
{
    std::sort(stacks.begin(), stacks.end(), [](BagStack const& a, BagStack const& b)
              { return a.units != b.units ? a.units > b.units : a.guid < b.guid; });
    Parcel parcel;
    for (Material const& each : load)
    {
        uint32_t left = each.units;
        BagStack const* larger = nullptr;
        for (BagStack const& stack : stacks)
        {
            if (stack.entry != each.entry || !stack.units)
                continue;
            if (stack.units <= left)
            {
                parcel.items.push_back(stack.guid);
                left -= stack.units;
            }
            else
                larger = &stack;
        }
        if (!left)
            continue;
        // A stack that was too large for what was left before is too large for what is left now
        return larger ? Parcel{{}, larger->guid, left} : Parcel{};
    }
    if (parcel.items.size() > ORDER_STACKS)
    {
        if (!partial)
            return {};
        parcel.items.resize(ORDER_STACKS);
    }
    return parcel;
}
}  // namespace GuildOrderRules

#endif
