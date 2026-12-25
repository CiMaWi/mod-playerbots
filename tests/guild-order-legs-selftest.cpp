/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the mails and the craft of a guild order (src/Bot/GuildOrderLegs.h, guilds WGU4c): cases, random
// courses of an order and a control per rule.
//
// The world is two bots with bags of stacks, their mailboxes and the real ledger. They act in a random order by the
// rules the server asks (DutyOf, LoadOf, ParcelOf, JudgeMail, the mark), while one of them may leave the guild, the
// crafter may lose its tool, its bags may be full and a word to the guild book may get lost. In the end:
// - the order is over and no mail lies unread;
// - no unit is lost or doubled: materials, and products counted as the materials in them;
// - a filled order gave the asker its units, any other gave it back what it sent, and the crafter has at least what it
//   began with.
// A second world is one crafter with several orders of the same material and product (ShareBags).

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "GuildOrderLegs.h"

namespace
{
using namespace GuildOrderRules;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

constexpr uint32_t ASKER = 10;
constexpr uint32_t CRAFTER = 11;
constexpr uint32_t PRODUCT = 100;
constexpr uint32_t CLOTH = 300;
constexpr uint32_t GEM = 301;
constexpr uint32_t STACK = 20;

struct Rules
{
    Duty (*duty)(Order const&, uint32_t, WorkFacts const&) = DutyOf;
    std::vector<Material> (*load)(Order const&, Leg, WorkFacts const&) = LoadOf;
    Parcel (*parcel)(std::vector<BagStack>, std::vector<Material> const&, bool) = ParcelOf;
    MailRead (*read)(MailFacts const&, BotOrders const&) = JudgeMail;
};

Order CraftOrder(State state, uint32_t casts = 2, uint32_t perCast = 1)
{
    Order order;
    order.id = 7;
    order.guild = 1;
    order.asker = ASKER;
    order.crafter = CRAFTER;
    order.item = PRODUCT;
    order.units = casts * perCast;
    order.spell = 200;
    order.materials = {{CLOTH, 4 * casts}, {GEM, casts}};
    MoveTo(order, state);
    return order;
}

struct Case
{
    std::string name;
    bool ok;
};

std::vector<Case> Cases(Rules const& r)
{
    using Kind = Duty::Kind;
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    for (Leg const leg : {Leg::Materials, Leg::Product, Leg::Back})
    {
        OrderMark const mark = ReadMark("Für dich, #1 " + WriteMark({1766500000, leg}));
        add("mark: there and back", mark.order == 1766500000 && mark.leg == leg);
    }
    for (char const* const text : {"", "For you", "#", "#m", "#12", "#12x", "#12 m", "#12mm", "# 12m", "#0m", "12m",
                                   "#99999999999m", "#-3m", "#12m "})
        add("mark: none in '" + std::string(text) + "'", ReadMark(text).leg == Leg::None && !ReadMark(text).order);

    // The asker
    Order const asked = CraftOrder(State::Asked);
    WorkFacts all{{8, 2}, 0, 1, false, false};
    add("asker: all its materials are there", r.duty(asked, ASKER, all) == Duty{Kind::Send, Leg::Materials});
    add("asker: a unit is missing", r.duty(asked, ASKER, {{8, 1}, 0, 1}) == Duty{});
    add("asker: a recipe that is gone holds no mail up", r.duty(asked, ASKER, {{8, 2}, 0, 0}).leg == Leg::Materials);
    add("crafter: nothing to do before the materials", r.duty(asked, CRAFTER, {{8, 2}, 0, 1, false, true}) == Duty{});
    add("asker: nothing to do after them", r.duty(CraftOrder(State::Sent), ASKER, all) == Duty{});

    // The crafter
    Order const sent = CraftOrder(State::Sent);
    Order const back = CraftOrder(State::Returning);
    add("crafter: works", r.duty(sent, CRAFTER, {{8, 2}, 0, 1, false, true}) == Duty{Kind::Craft, Leg::None, 2});
    add("crafter: works on", r.duty(sent, CRAFTER, {{4, 1}, 1, 1, false, true}) == Duty{Kind::Craft, Leg::None, 1});
    add("crafter: the mail is not opened", r.duty(sent, CRAFTER, {{0, 0}, 0, 1, true, true}) == Duty{});
    add("crafter: the mail is half opened", r.duty(sent, CRAFTER, {{8, 0}, 0, 1, true, true}) == Duty{});
    add("crafter: cannot", r.duty(sent, CRAFTER, {{8, 2}, 0, 1, false, false}).kind == Kind::GiveUp);
    add("crafter: the recipe is gone", r.duty(sent, CRAFTER, {{8, 2}, 0, 0, false, true}).kind == Kind::GiveUp);
    add("crafter: a material is gone", r.duty(sent, CRAFTER, {{8, 1}, 0, 1, false, true}).kind == Kind::GiveUp);
    add("crafter: done", r.duty(sent, CRAFTER, {{0, 0}, 2, 1, false, false}) == Duty{Kind::Send, Leg::Product});
    add("crafter: owes the materials", r.duty(back, CRAFTER, {{8, 2}, 0, 1, false, true}).leg == Leg::Back);
    add("crafter: made it before the end", r.duty(back, CRAFTER, {{0, 0}, 2, 1}).leg == Leg::Product);
    add("crafter: has nothing to give back", r.duty(back, CRAFTER, {{0, 0}, 0, 1}) == Duty{});
    add("crafter: the materials go back from the mailbox", r.duty(back, CRAFTER, {{8, 2}, 0, 1, true}) == Duty{});
    add("load: what the casts left, not its own units",
        r.load(back, Leg::Back, {{8, 2}, 1, 1}) == std::vector<Material>{{PRODUCT, 1}, {CLOTH, 4}, {GEM, 1}});
    Order const pairs = CraftOrder(State::Returning, 2, 2);
    add("load: a product it had before stays its own",
        r.load(pairs, Leg::Back, {{8, 2}, 1, 2}) == std::vector<Material>{{CLOTH, 8}, {GEM, 2}} &&
            r.load(pairs, Leg::Back, {{4, 1}, 3, 2}) == std::vector<Material>{{PRODUCT, 2}, {CLOTH, 4}, {GEM, 1}});
    add("load: a recipe that is gone gives all back",
        r.load(back, Leg::Back, {{8, 2}, 0, 0}) == std::vector<Material>{{CLOTH, 8}, {GEM, 2}});

    Order gather = CraftOrder(State::Asked);
    gather.kind = GuildOrderRules::Kind::Gather;
    gather.materials.clear();
    add("gatherer: sends what is complete", r.duty(gather, CRAFTER, {{}, 2, 0}) == Duty{Kind::Send, Leg::Product});
    add("gatherer: waits",
        r.duty(gather, CRAFTER, {{}, 1, 0}) == Duty{} && r.duty(gather, ASKER, {{}, 2, 0}) == Duty{});

    Order gift = gather;
    gift.kind = GuildOrderRules::Kind::Gift;
    add("sponsor: sends what it bought", r.duty(gift, CRAFTER, {{}, 2, 0}) == Duty{Kind::Send, Leg::Product} &&
                                             r.load(gift, Leg::Product, {}) == std::vector<Material>{{PRODUCT, 2}});
    add("sponsor: waits until it has it",
        r.duty(gift, CRAFTER, {{}, 1, 0}) == Duty{} && r.duty(gift, ASKER, {{}, 2, 0}) == Duty{});
    Order gold = gift;
    gold.item = gold.units = 0;
    add("sponsor: gold goes at once, without an item", r.duty(gold, CRAFTER, {}) == Duty{Kind::Send, Leg::Product} &&
                                                           r.duty(gold, ASKER, {}) == Duty{} &&
                                                           r.load(gold, Leg::Product, {}).empty());

    // The bags of a bot with several orders. `have`: product, cloth, gems
    auto const share = [](std::vector<OrderWork> works, uint32_t bot, std::vector<uint32_t> const& have, uint32_t own)
    {
        ShareBags(
            works, bot, [&have](uint32_t entry)
            { return entry == PRODUCT ? have[0]
                     : entry == CLOTH ? have[1]
                     : entry == GEM   ? have[2]
                                      : 0; },
            [own](uint32_t) { return own; });
        return works;
    };
    using Units = std::vector<uint32_t>;
    Order second = sent;
    second.id = 8;
    std::vector<OrderWork> two = share({{&sent, {{}, 0, 1}}, {&second, {{}, 0, 1, true}}}, CRAFTER, {0, 8, 2}, 0);
    add("share: a second order in the mailbox does not block the first",
        two[0].facts.materials == Units{8, 2} && two[1].facts.materials == Units{0, 0});
    two = share({{&second, {{}, 0, 1}}, {&sent, {{}, 0, 1}}}, CRAFTER, {2, 8, 2}, 0);
    add("share: what is made is the older one's, the materials the other's",
        two[0].order == &sent && two[0].facts.product == 2 && two[0].facts.materials == Units{0, 0} &&
            !two[1].facts.product && two[1].facts.materials == Units{8, 2});
    Order uses = CraftOrder(State::Sent);
    uses.id = 9;
    uses.item = 101;
    uses.materials = {{PRODUCT, 2}};
    two = share({{&sent, {{}, 0, 1}}, {&uses, {{}, 0, 1}}}, CRAFTER, {2, 8, 2}, 0);
    add("share: another's material is no product", !two[0].facts.product && two[1].facts.materials == Units{2});
    Order asks2 = asked;
    asks2.id = 8;
    two = share({{&asked, {{}, 0, 1}}, {&asks2, {{}, 0, 1}}}, ASKER, {0, 8, 2}, 0);
    add("share: the asker's materials for one of two orders make one mail",
        two[0].facts.materials == Units{8, 2} && two[1].facts.materials == Units{0, 0});
    two = share({{&gather, {}}}, CRAFTER, {3, 0, 0}, 2);
    add("share: a gatherer's own use comes first", two[0].facts.product == 1);
    two = share({{&gift, {}}}, CRAFTER, {3, 0, 0}, 2);
    add("share: a sponsor's own use does not", two[0].facts.product == 2);

    // The parcel
    std::vector<BagStack> const bags = {{1, CLOTH, 5}, {2, CLOTH, 20}, {3, GEM, 3}, {4, CLOTH, 7}};
    add("parcel: whole stacks", r.parcel(bags, {{CLOTH, 12}, {GEM, 3}}, false).items == std::vector<uint32_t>{4, 1, 3});
    Parcel const split = r.parcel(bags, {{CLOTH, 8}}, false);
    add("parcel: a part of the smallest that is too large",
        split.items.empty() && split.split == 1 && split.splitUnits == 1);
    Parcel const none = r.parcel(bags, {{CLOTH, 33}}, false);
    add("parcel: too few", none.items.empty() && !none.split);
    std::vector<BagStack> many;
    for (uint32_t guid = 1; guid <= 13; ++guid)
        many.push_back({guid, CLOTH, 1});
    add("parcel: more than one mail", r.parcel(many, {{CLOTH, 13}}, false).items.empty() &&
                                          r.parcel(many, {{CLOTH, 13}}, true).items.size() == ORDER_STACKS);

    // The reader
    auto const read = [&r](OrderMark mark, uint32_t sender, bool returned, bool opened, BotOrders const& own)
    { return r.read({mark, sender, returned, opened}, own); };
    auto const makes = [](State state)
    {
        BotOrders own;
        own.toMake = {CraftOrder(state)};
        return own;
    };
    OrderMark const materials{7, Leg::Materials};
    add("read: no order's mail", read({}, ASKER, false, false, {}).step == MailStep::Take);
    add("read: materials to work", read(materials, ASKER, false, false, makes(State::Sent)).step == MailStep::Take);
    MailRead const early = read(materials, ASKER, false, false, makes(State::Asked));
    add("read: materials before their word", early.step == MailStep::Tell && early.tell == Event::MaterialsSent);
    MailRead const late = read(materials, ASKER, false, false, makes(State::Returning));
    add("read: materials that are owed", late.step == MailStep::SendBack && late.tell == Event::MaterialsReturned);
    add("read: but not when it took some of them",
        read(materials, ASKER, false, true, makes(State::Returning)).step == MailStep::Take);
    MailRead const over = read(materials, ASKER, false, false, {});
    add("read: materials of an order that is over", over.step == MailStep::SendBack && !over.tell);
    add("read: another's mark", read(materials, 12, false, false, makes(State::Sent)).step == MailStep::SendBack);
    BotOrders asks;
    asks.asked = {CraftOrder(State::Sent)};
    MailRead const product = read({7, Leg::Product}, CRAFTER, false, false, asks);
    add("read: the product", product.step == MailStep::Take && product.tell == Event::ProductSent);
    MailRead const given = read({7, Leg::Back}, CRAFTER, false, false, asks);
    add("read: the materials back", given.step == MailStep::Take && given.tell == Event::MaterialsReturned);
    MailRead const unopened = read(materials, CRAFTER, true, false, asks);
    add("read: the materials back, unopened",
        unopened.step == MailStep::Take && unopened.tell == Event::MaterialsReturned);
    add("read: a product from someone else", !read({7, Leg::Product}, 12, false, false, asks).tell);
    add("read: a return is never sent back", read(materials, CRAFTER, true, false, {}).step == MailStep::Take);
    return cases;
}

// ---- The course of an order

struct Letter
{
    MailFacts facts;
    std::vector<BagStack> items;
    uint32_t delay = 0;
};

struct World
{
    std::mt19937 random;
    Ledger ledger{1766500000};
    uint32_t nextGuid = 1;
    uint32_t perCast = 1;
    std::vector<BagStack> bags[2];  // the asker's, the crafter's
    std::vector<Letter> box[2];
    bool canMake = true;
    bool loses = false;  // words get lost
    uint32_t askerGuild = 1;
    uint32_t crafterGuild = 1;
    std::optional<Order> last;  // as the ledger's changes show it
    std::string fault;

    explicit World(uint32_t seed) : random(seed) {}
    uint32_t Below(uint32_t end) { return std::uniform_int_distribution<uint32_t>(0, end - 1)(random); }

    uint32_t Units(int who, uint32_t entry) const
    {
        uint32_t units = 0;
        for (BagStack const& stack : bags[who])
            units += stack.entry == entry ? stack.units : 0;
        return units;
    }
    void Give(int who, uint32_t entry, uint32_t units)
    {
        while (units)
        {
            uint32_t const part = std::min(units, 1 + Below(STACK));
            bags[who].push_back({nextGuid++, entry, part});
            units -= part;
        }
    }
    void Use(int who, uint32_t entry, uint32_t units)
    {
        for (BagStack& stack : bags[who])
            if (stack.entry == entry)
            {
                uint32_t const part = std::min(stack.units, units);
                stack.units -= part;
                units -= part;
            }
        if (units)
            fault = "a cast without its materials";
        std::erase_if(bags[who], [](BagStack const& stack) { return !stack.units; });
    }
    // In units of cloth and gems: a product is the materials in it
    uint32_t Worth(int who) const
    {
        uint32_t worth = Units(who, CLOTH) * perCast + Units(who, GEM) * perCast + Units(who, PRODUCT) * 5;
        for (Letter const& letter : box[who])
            for (BagStack const& stack : letter.items)
                worth += stack.units * (stack.entry == PRODUCT ? 5 : perCast);
        return worth;
    }
    // A sender's word may get lost
    void Tell(uint32_t id, int who, Event event, bool sender = true)
    {
        if (!loses || !sender || Below(3))
            ledger.Tell(id, who ? CRAFTER : ASKER, event, 0);
        Note();
    }
    void Note()
    {
        for (Ledger::Change const& change : ledger.TakeChanges())
            last = change.order;
    }
};

void Visit(Rules const& r, World& world, int who)
{
    uint32_t const bot = who ? CRAFTER : ASKER;
    auto const own = [&world, bot] { return world.ledger.View()[bot]; };
    // The mailbox: read, then take, then send
    for (std::size_t i = 0; i < world.box[who].size();)
    {
        Letter& letter = world.box[who][i];
        if (letter.delay)
        {
            --letter.delay;
            ++i;
            continue;
        }
        BotOrders const orders = own();
        MailRead const read = r.read(letter.facts, orders);
        if (read.tell && read.step != MailStep::SendBack)
            world.Tell(letter.facts.mark.order, who, *read.tell, false);
        if (read.step == MailStep::Tell)
        {
            ++i;
            continue;
        }
        if (read.step == MailStep::SendBack)
        {
            Letter back = letter;
            back.facts.sender = bot;
            back.facts.returned = true;
            back.facts.opened = false;
            back.delay = world.Below(3);
            uint32_t const order = letter.facts.mark.order;
            world.box[1 - who].push_back(std::move(back));
            world.box[who].erase(world.box[who].begin() + static_cast<std::ptrdiff_t>(i));
            if (read.tell)
                world.Tell(order, who, *read.tell);
            continue;
        }
        letter.facts.opened = true;
        bool const full = letter.items.size() > 1 && !world.Below(4);
        while (letter.items.size() > (full ? 1 : 0))
        {
            world.bags[who].push_back(letter.items.back());
            letter.items.pop_back();
        }
        if (full)
            ++i;
        else
            world.box[who].erase(world.box[who].begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void Work(Rules const& r, World& world, int who)
{
    uint32_t const bot = who ? CRAFTER : ASKER;
    BotOrders const orders = world.ledger.View()[bot];
    std::vector<Order> const& side = who ? orders.toMake : orders.asked;
    if (side.empty())
        return;
    Order const& order = side.front();
    WorkFacts facts;
    for (Material const& each : order.materials)
        facts.materials.push_back(std::min(world.Units(who, each.entry), each.units));
    facts.product = std::min(world.Units(who, order.item), order.units);
    facts.perCast = world.perCast;
    facts.canMake = world.canMake;
    if (who)
        facts.inMail = std::any_of(world.box[1].begin(), world.box[1].end(), [&order](Letter const& letter)
                                   { return letter.facts.mark.order == order.id && !letter.facts.returned; });
    Duty const duty = r.duty(order, bot, facts);
    switch (duty.kind)
    {
        case Duty::Kind::GiveUp:
            world.Tell(order.id, who, Event::GaveUp);
            break;
        case Duty::Kind::Craft:
            for (uint32_t done = 1 + world.Below(duty.casts); done > 0 && world.fault.empty(); --done)
            {
                world.Use(who, CLOTH, 4);
                world.Use(who, GEM, 1);
                world.Give(who, PRODUCT, world.perCast);
            }
            break;
        case Duty::Kind::Send:
        {
            Parcel const parcel = r.parcel(world.bags[who], r.load(order, duty.leg, facts), duty.leg == Leg::Back);
            if (parcel.split)
            {
                for (std::size_t i = 0; i < world.bags[who].size(); ++i)
                    if (world.bags[who][i].guid == parcel.split)
                    {
                        world.bags[who][i].units -= parcel.splitUnits;
                        world.bags[who].push_back({world.nextGuid++, world.bags[who][i].entry, parcel.splitUnits});
                        break;
                    }
                break;
            }
            if (parcel.items.empty())
                break;
            Letter letter{{ReadMark("x " + WriteMark({order.id, duty.leg})), bot}, {}, world.Below(3)};
            for (uint32_t const guid : parcel.items)
            {
                auto const stack = std::find_if(world.bags[who].begin(), world.bags[who].end(),
                                                [guid](BagStack const& each) { return each.guid == guid; });
                letter.items.push_back(*stack);
                world.bags[who].erase(stack);
            }
            world.box[1 - who].push_back(std::move(letter));
            world.Tell(order.id, who, EventOf(duty.leg));
            break;
        }
        default:
            break;
    }
}

// The first fault of a course; empty: none
std::string Course(Rules const& r, uint32_t seed)
{
    World world(seed);
    world.perCast = 1 + world.Below(2);
    Order const order = CraftOrder(State::Asked, 1 + world.Below(8), world.perCast);
    // A lost word is a crash: a bot that has as much again of its own may then send twice, so it has nothing here
    world.loses = !world.Below(3);
    for (Material const& each : order.materials)
    {
        world.Give(0, each.entry, each.units + (world.loses ? 0 : world.Below(30)));
        world.Give(1, each.entry, world.loses ? 0 : world.Below(30));
    }
    if (!world.loses)
        world.Give(1, PRODUCT, world.Below(3));
    uint32_t const before[2] = {world.Worth(0), world.Worth(1)};
    uint32_t const products = world.Units(0, PRODUCT);
    if (world.ledger.Put(order, 0) != Ask::Ask)
        return "not asked";
    world.Note();

    uint32_t const event = world.Below(6);
    uint32_t const when = world.Below(20);
    for (uint32_t step = 0; step < 400 && world.fault.empty(); ++step)
    {
        if (step == when)
        {
            world.canMake = event != 1;
            world.askerGuild = event == 2 ? 0 : 1;
            world.crafterGuild = event == 3 ? 0 : 1;
        }
        int const who = static_cast<int>(world.Below(2));
        if (world.Below(2))
            Visit(r, world, who);
        else
            Work(r, world, who);
        // The guild book looks at the two: who left, never how long it took
        if (Order const* open = world.ledger.Next())
            world.ledger.Look(open->id, {true, true, true, world.askerGuild, world.crafterGuild}, 0);
        world.Note();
        if (!world.ledger.Size() && world.box[0].empty() && world.box[1].empty())
            break;
        if (world.Worth(0) + world.Worth(1) != before[0] + before[1])
            return "units lost or doubled";
    }
    if (!world.fault.empty())
        return world.fault;
    if (world.ledger.Size())
        return "an order without an end";
    if (!world.box[0].empty() || !world.box[1].empty())
        return "a mail without a reader";
    if (world.Worth(0) + world.Worth(1) != before[0] + before[1])
        return "units lost or doubled";
    if (world.last->end == End::Filled && world.Units(0, PRODUCT) != products + order.units)
        return "filled without the product";
    if (world.Worth(0) != before[0])
        return world.Worth(0) < before[0] ? "the asker lost by it" : "the crafter lost by it";
    return "";
}

std::string Search(Rules const& r, uint32_t courses)
{
    for (uint32_t seed = 1; seed <= courses; ++seed)
        if (std::string const fault = Course(r, seed); !fault.empty())
            return fault;
    return "";
}

// ---- Several orders of one crafter: each is filled, none is given up and no unit is claimed twice

using Share = void (*)(std::vector<OrderWork>&, uint32_t const (&)[3]);

void BySharing(std::vector<OrderWork>& works, uint32_t const (&have)[3])
{
    ShareBags(
        works, CRAFTER,
        [&have](uint32_t entry)
        {
            return have[entry == PRODUCT ? 0 : entry == CLOTH ? 1 : 2];
        },
        [](uint32_t) { return 0u; });
}

// An order gets what the bags hold beyond all that the others are owed
void ByHolding(std::vector<OrderWork>& works, uint32_t const (&have)[3])
{
    BotOrders orders;
    for (OrderWork const& work : works)
        orders.toMake.push_back(*work.order);
    auto const units = [&](Order const& order, uint32_t entry)
    {
        uint32_t const mine = UnitsFor(order, CRAFTER, entry);
        return std::min(mine, OwnOf(have[entry == PRODUCT ? 0
                                         : entry == CLOTH ? 1
                                                          : 2],
                                    OwnOf(HeldUnits(orders, entry), mine)));
    };
    for (OrderWork& work : works)
    {
        work.facts.product = units(*work.order, PRODUCT);
        work.facts.materials = {units(*work.order, CLOTH), units(*work.order, GEM)};
    }
}

std::string Several(Share share, uint32_t seed)
{
    World world(seed);
    uint32_t const perCast = 1 + world.Below(2);
    std::vector<Order> orders;
    for (uint32_t i = 2 + world.Below(2); i > 0; --i)
    {
        orders.push_back(CraftOrder(State::Sent, 1 + world.Below(4), perCast));
        orders.back().id = i;
    }
    std::vector<bool> inMail(orders.size() + 1, true);                    // by id
    uint32_t have[3] = {world.Below(3), world.Below(6), world.Below(3)};  // some of its own
    for (uint32_t step = 0; step < 300 && !orders.empty(); ++step)
    {
        if (Order const& mail = orders[world.Below(static_cast<uint32_t>(orders.size()))]; inMail[mail.id])
        {
            inMail[mail.id] = false;
            have[1] += mail.materials[0].units;
            have[2] += mail.materials[1].units;
        }
        std::vector<OrderWork> works;
        for (Order const& order : orders)
            works.push_back({&order, {{}, 0, perCast, inMail[order.id], true}});
        share(works, have);
        uint32_t claimed[3] = {};
        for (OrderWork const& work : works)
        {
            claimed[0] += work.facts.product;
            claimed[1] += work.facts.materials[0];
            claimed[2] += work.facts.materials[1];
            if (DutyOf(*work.order, CRAFTER, work.facts).kind == Duty::Kind::GiveUp)
                return "given up with its materials there";
        }
        if (claimed[0] > have[0] || claimed[1] > have[1] || claimed[2] > have[2])
            return "a unit for two orders";
        OrderWork const& work = works[world.Below(static_cast<uint32_t>(works.size()))];
        Duty const duty = DutyOf(*work.order, CRAFTER, work.facts);
        if (duty.kind == Duty::Kind::Craft)
        {
            uint32_t const casts = 1 + world.Below(duty.casts);
            have[0] += casts * perCast;
            have[1] -= casts * 4;
            have[2] -= casts;
        }
        else if (duty.kind == Duty::Kind::Send)
        {
            have[0] -= work.order->units;
            orders.erase(orders.begin() + (work.order - orders.data()));
        }
    }
    return orders.empty() ? "" : "an order not filled";
}

std::string SearchSeveral(Share share, uint32_t courses)
{
    for (uint32_t seed = 1; seed <= courses; ++seed)
        if (std::string const fault = Several(share, seed); !fault.empty())
            return fault;
    return "";
}

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
};

Control const CONTROLS[] = {
    {"sends materials that are not all there",
     [](Rules& r)
     {
         r.duty = [](Order const& order, uint32_t bot, WorkFacts const& facts)
         {
             bool const any = order.state == State::Asked && bot == order.asker;
             return any ? Duty{Duty::Kind::Send, Leg::Materials} : DutyOf(order, bot, facts);
         };
         r.load = [](Order const& order, Leg leg, WorkFacts const& facts)
         {
             std::vector<Material> load = LoadOf(order, leg, facts);
             if (leg == Leg::Materials && facts.materials[0] == order.materials[0].units)
                 load.pop_back();
             return load;
         };
     }},
    {"gives up while the materials are in the mail",
     [](Rules& r)
     {
         r.duty = [](Order const& order, uint32_t bot, WorkFacts const& facts)
         {
             WorkFacts blind = facts;
             blind.inMail = false;
             return DutyOf(order, bot, blind);
         };
     }},
    {"never gives up",
     [](Rules& r)
     {
         r.duty = [](Order const& order, uint32_t bot, WorkFacts const& facts)
         {
             Duty const duty = DutyOf(order, bot, facts);
             return duty.kind == Duty::Kind::GiveUp ? Duty{} : duty;
         };
     }},
    {"gives its own materials back too",
     [](Rules& r)
     {
         r.load = [](Order const& order, Leg leg, WorkFacts const& facts)
         {
             WorkFacts blind = facts;
             if (leg == Leg::Back)
                 blind.product = 0;
             std::vector<Material> load = LoadOf(order, leg, blind);
             if (leg == Leg::Back && facts.product)
                 load.push_back({order.item, facts.product});
             return load;
         };
     }},
    {"mails whole stacks only",
     [](Rules& r)
     {
         r.parcel = [](std::vector<BagStack> stacks, std::vector<Material> const& load, bool partial)
         {
             Parcel parcel = ParcelOf(std::move(stacks), load, partial);
             if (parcel.split)
                 parcel = {{parcel.split}, 0, 0};
             return parcel;
         };
     }},
    {"takes the materials of an order that is over",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailRead read = JudgeMail(mail, own);
             if (read.step == MailStep::SendBack)
                 read.step = MailStep::Take;
             return read;
         };
     }},
    {"returns a mail it took from",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailFacts blind = mail;
             blind.opened = false;
             return JudgeMail(blind, own);
         };
     }},
    {"sends a return back",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailFacts blind = mail;
             blind.returned = false;
             return JudgeMail(blind, own);
         };
     }},
    {"the reader tells nothing",
     [](Rules& r)
     {
         r.read = [](MailFacts const& mail, BotOrders const& own)
         {
             MailRead read = JudgeMail(mail, own);
             read.tell.reset();
             return read;
         };
     }},
};
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules{}))
        Check(each.ok, each.name);

    constexpr uint32_t COURSES = 20000;
    std::string const seen = Search(Rules{}, COURSES);
    Check(seen.empty(), "a course: " + seen);
    std::string const several = SearchSeveral(BySharing, COURSES);
    Check(several.empty(), "several orders: " + several);
    std::string const held = SearchSeveral(ByHolding, COURSES);
    std::cout << "  holds each order's units against the others: " << held << "\n";
    Check(!held.empty(), "control: holds each order's units against the others");
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::string const fault = Search(rules, COURSES);
        std::cout << "  " << control.name << ": " << (fault.empty() ? "-" : fault) << "\n";
        Check(!fault.empty(), std::string("control: ") + control.name);
    }

    std::cout << "\nguild-order-legs: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
