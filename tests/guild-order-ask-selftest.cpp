/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of what a bot holds for guild orders and which want becomes one (src/Bot/GuildOrderAsk.h, guilds
// WGU4c): cases, random worlds and a control per rule.
//
// The world is one bot's bags with random orders, guild bank marks and own use. It sells, lists, deposits, gives away,
// and crafts through the rules the server asks (SaleWalk, StockUnits, DecideKeep, MayLeave, OwnOf):
// - no unit an order holds leaves the bags (its own mail: guild-order-legs-selftest.cpp);
// - what the bot keeps for itself is kept on top of the held units, so no unit is counted for both;
// - no unit of the guild bank is sold, listed or given away.
// The wishes: what is asked for fits one mail each way, can be paid, and costs less than the item is worth.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "BankRules.h"
#include "GuildOrderAsk.h"
#include "ItemWorthRules.h"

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

constexpr uint32_t BOT = 10;
constexpr uint32_t MATE = 11;

struct Rules
{
    uint32_t (*unitsFor)(Order const&, uint32_t, uint32_t) = UnitsFor;
    uint32_t (*orderKeep)(uint32_t, uint32_t) = OrderKeep;
    uint32_t (*mayLeave)(uint32_t, uint32_t, uint32_t) = MayLeave;
    uint32_t (*own)(uint32_t, uint32_t) = OwnOf;
    uint32_t (*ownInMail)(uint32_t, uint32_t, uint32_t) = OwnInMail;
    uint32_t (*most)(WorldTravel::SaleKeeps const&) = [](WorldTravel::SaleKeeps const& keeps) { return keeps.Most(); };
    uint32_t (*fit)(uint32_t, StackedUnits const&, std::vector<StackedUnits> const&) = CastsThatFit;
    Weighed (*weigh)(std::vector<Supply> const&, uint64_t, uint32_t) = Weigh;
    uint64_t (*limit)(std::optional<uint64_t> const&, uint64_t, uint32_t) = LimitOf;
    uint64_t (*material)(uint64_t, uint64_t, uint32_t, uint64_t) = MaterialLimit;
};

Order CraftOrder(uint32_t asker, uint32_t crafter, State state)
{
    Order order;
    order.id = 7;
    order.guild = 1;
    order.asker = asker;
    order.crafter = crafter;
    order.item = 100;
    order.units = 2;
    order.spell = 200;
    order.materials = {{300, 4}, {301, 1}};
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
    std::vector<Case> cases;
    auto const add = [&cases](std::string name, bool ok) { cases.push_back({std::move(name), ok}); };

    struct Held
    {
        State state;
        uint32_t bot;
        uint32_t material;
        uint32_t product;
    };
    for (Held const& each :
         {Held{State::Asked, BOT, 4, 0}, Held{State::Asked, MATE, 0, 0}, Held{State::Sent, BOT, 0, 0},
          Held{State::Sent, MATE, 4, 2}, Held{State::Returning, BOT, 0, 0}, Held{State::Returning, MATE, 4, 2},
          Held{State::Ended, BOT, 0, 0}, Held{State::Ended, MATE, 0, 0}, Held{State::Sent, 12, 0, 0}})
    {
        Order const order = CraftOrder(BOT, MATE, each.state);
        std::string const name = "held: " + std::string(StateWord(each.state)) + " by " + std::to_string(each.bot);
        add(name + ", material", r.unitsFor(order, each.bot, 300) == each.material);
        add(name + ", product", r.unitsFor(order, each.bot, 100) == each.product);
        add(name + ", another item", r.unitsFor(order, each.bot, 999) == 0);
    }
    add("mail: an order's unopened materials are not the crafter's own", r.ownInMail(6, 0, 6) == 0);
    add("mail: its own units beside them are", r.ownInMail(10, 0, 6) == 4);
    add("mail: materials already in the bags hold nothing in the mail", r.ownInMail(5, 6, 6) == 5);
    add("mail: part in the bags, the rest in the mail", r.ownInMail(5, 2, 6) == 1);
    add("mail: no order, all its own", r.ownInMail(5, 0, 0) == 5);
    Order gather = CraftOrder(BOT, MATE, State::Asked);
    gather.kind = Kind::Gather;
    gather.materials.clear();
    add("held: the gatherer its goods", r.unitsFor(gather, MATE, 100) == 2 && !r.unitsFor(gather, BOT, 100));

    BotOrders both;
    both.asked = {CraftOrder(BOT, MATE, State::Asked), CraftOrder(BOT, MATE, State::Asked)};
    both.toMake = {CraftOrder(MATE, BOT, State::Sent)};
    add("held: every order counts",
        HeldUnits(both, 300) == 12 && AskedUnits(both, 300) == 8 && HeldUnits(both, 100) == 2);

    both.toMake.push_back(gather);
    add("held: a gatherer's goods from a sale, not from its own crafts",
        HeldUnits(both, 100) == 4 && HeldForCrafts(both, 100) == 2 && HeldForCrafts(both, 300) == 12);

    Order gift = gather;
    gift.kind = Kind::Gift;
    add("held: the sponsor what it gives", r.unitsFor(gift, MATE, 100) == 2 && !r.unitsFor(gift, BOT, 100));
    both.toMake.push_back(gift);
    add("held: a gift is not the sponsor's own", HeldUnits(both, 100) == 6 && HeldForCrafts(both, 100) == 4);
    gift.item = gift.units = 0;
    add("held: gold holds no item", !r.unitsFor(gift, MATE, 0) && !r.unitsFor(gift, MATE, 100));

    add("lots: cheapest first", CostOf({{9, 5}, {3, 4}}, 6) == 30u);
    add("lots: too few", !CostOf({{9, 5}}, 6) && CostOf({}, 0) == 0u);
    add("limit: the offer", r.limit(500, 300, 2) == 500);
    add("limit: worth less than the offer", r.limit(900, 300, 2) == 600);
    add("limit: none on offer", r.limit(std::nullopt, 300, 2) == 600);

    std::vector<Supply> supplies = {{10, 4, 2, 5, {{7, 4}}}, {1, 1, 0, 50, {}}};
    add("weigh: hand, bank and house", r.weigh(supplies, 58, 30).supplied);
    add("weigh: at market value", r.weigh(supplies, 58, 30).worth == 100);
    add("weigh: not enough gold", !r.weigh(supplies, 57, 30).supplied);
    supplies[0].lots[0].units = 3;
    add("weigh: a unit is nowhere", !r.weigh(supplies, 1000, 30).supplied);
    add("weigh: nothing is no supply", !r.weigh({}, 1000, 30).supplied);

    add("fit: the wanted units", r.fit(3, {2, 20}, {{4, 20}}) == 2);
    add("fit: twelve products that do not stack", r.fit(40, {1, 1}, {{1, 20}}) == 12);
    add("fit: twelve stacks of materials", r.fit(200, {1, 200}, {{4, 20}, {1, 1}}) == 10);
    add("fit: a cast too large for a mail", r.fit(1, {1, 1}, {{13, 1}}) == 0);

    // The choice among the wishes
    WishRecipe good{200, 2, {{300, 4}}, {true, 100}, 30, 200};
    WishRecipe dear = good;
    dear.weighed.worth = 180;
    WishRecipe rare = good;
    rare.spell = 201;
    auto const crafters = [](WishRecipe const& recipe)
    {
        return recipe.spell == 200 || (recipe.kind == Kind::Gather && recipe.skill == 182)
                   ? std::vector<Crafter>{{BOT, 0, 0}, {MATE, 0, 0}}
                   : std::vector<Crafter>{};
    };
    BotOrders const none;
    Chosen chosen = ChooseWish({BOT, {{100, true, {rare, dear}}, {101, true, {good}}}}, none, crafters, 0);
    add("choose: the first worth it", chosen.answer == Ask::Ask && chosen.order.item == 101 &&
                                          chosen.order.crafter == MATE && chosen.order.asker == BOT &&
                                          chosen.order.units == 2 && chosen.order.materials == good.materials);
    chosen = ChooseWish({BOT, {{100, true, {rare, dear, rare}}}}, none, crafters, 0);
    add("choose: the refusal that came furthest", chosen.answer == Ask::CheaperBought && chosen.order.spell == 200);
    chosen = ChooseWish({BOT, {}}, none, crafters, 0);
    add("choose: nothing", chosen.answer == Ask::Nobody);
    chosen = ChooseWish({BOT, {{100, true, {good}}}}, both, crafters, 0);
    add("choose: the item is on its way", chosen.answer == Ask::AlreadyOpen);

    WishRecipe pick;
    pick.units = 3;
    pick.kind = Kind::Gather;
    pick.skill = 182;
    pick.reqSkill = 1;
    chosen = ChooseWish({BOT, {{100, true, {good, pick}}}}, none, crafters, 0);
    add("choose: crafted before gathered", chosen.answer == Ask::Ask && chosen.order.kind == Kind::Craft);
    chosen = ChooseWish({BOT, {{100, true, {rare, pick}}}}, none, crafters, 0);
    add("choose: gathered where nobody crafts", chosen.answer == Ask::Ask && chosen.order.kind == Kind::Gather &&
                                                    chosen.order.crafter == MATE && chosen.order.units == 3 &&
                                                    !chosen.order.spell && chosen.order.materials.empty());
    add("a gather order holds the gatherer's product only", UnitsFor(chosen.order, MATE, 100) == 3 &&
                                                                !UnitsFor(chosen.order, BOT, 100) &&
                                                                !UnitsFor(chosen.order, MATE, 300));
    pick.skill = 186;
    chosen = ChooseWish({BOT, {{100, true, {pick}}}}, none, crafters, 0);
    add("choose: nobody gathers it", chosen.answer == Ask::Nobody);
    return cases;
}

// ---- The bags

struct World
{
    std::mt19937 random;
    BotOrders orders;
    std::map<uint32_t, uint32_t> marks;
    std::map<uint32_t, uint32_t> ownUse;
    std::vector<BankMail::BankItemIn> bags;

    explicit World(uint32_t seed) : random(seed) {}

    uint32_t Below(uint32_t end) { return std::uniform_int_distribution<uint32_t>(0, end - 1)(random); }

    uint32_t Carried(uint32_t entry) const
    {
        uint32_t units = 0;
        for (BankMail::BankItemIn const& stack : bags)
            if (stack.item.entry == entry)
                units += stack.item.count;
        return units;
    }

    void Take(uint32_t entry, uint32_t units)
    {
        for (BankMail::BankItemIn& stack : bags)
            if (stack.item.entry == entry)
            {
                uint32_t const taken = std::min(stack.item.count, units);
                stack.item.count -= taken;
                units -= taken;
            }
        std::erase_if(bags, [](BankMail::BankItemIn const& stack) { return !stack.item.count; });
    }
};

constexpr uint32_t ENTRIES[] = {100, 300, 301};

uint32_t HeldBy(Rules const& r, BotOrders const& orders, uint32_t entry)
{
    uint32_t units = 0;
    for (std::vector<Order> const* side : {&orders.asked, &orders.toMake})
        for (Order const& order : *side)
            units += r.unitsFor(order, BOT, entry);
    return units;
}

World Fill(uint32_t seed)
{
    World world(seed);
    State const states[] = {State::Asked, State::Sent, State::Returning};
    for (uint32_t i = world.Below(3); i > 0; --i)
        world.orders.asked.push_back(CraftOrder(BOT, MATE, states[world.Below(3)]));
    for (uint32_t i = world.Below(3); i > 0; --i)
        world.orders.toMake.push_back(CraftOrder(MATE, BOT, states[world.Below(3)]));
    uint32_t id = 1;
    for (std::vector<Order>* side : {&world.orders.asked, &world.orders.toMake})
        for (Order& order : *side)
            order.id = id++;
    uint32_t guid = 1;
    for (uint32_t const entry : ENTRIES)
    {
        world.ownUse[entry] = world.Below(2) ? world.Below(12) : 0;
        for (uint32_t stacks = world.Below(5); stacks > 0; --stacks)
        {
            BankMail::BankItemIn& stack = world.bags.emplace_back();
            stack.slot = static_cast<uint8_t>(guid);
            stack.item.itemGuid = guid++;
            stack.item.entry = entry;
            stack.item.count = 1 + world.Below(12);
            stack.item.stackMax = 20;
        }
        world.marks[entry] = world.Below(2) ? world.Below(world.Carried(entry) + 1) : 0;
    }
    return world;
}

// The stacks of the bags with the claims the server's readers give them
std::vector<BankMail::BankItemIn> Claimed(Rules const& r, World const& world, bool reader)
{
    std::vector<BankMail::BankItemIn> bags = world.bags;
    std::vector<BankMail::BankItemIn> bank;
    for (BankMail::BankItemIn& stack : bags)
    {
        uint32_t const entry = stack.item.entry;
        uint32_t const keep = r.orderKeep(HeldBy(r, world.orders, entry), world.ownUse.at(entry));
        stack.item.materialUsed = world.ownUse.at(entry);
        stack.item.marked = reader ? world.marks.at(entry) : std::max(world.marks.at(entry), keep);
        stack.item.ordered = reader ? keep : 0;
    }
    for (uint32_t const entry : ENTRIES)
    {
        std::vector<BankMail::EntryStack> stacks =
            BankMail::StacksOf(bags, bank, [entry](BankMail::KeepItemIn const& item) { return item.entry == entry; });
        for (auto const units :
             {&BankMail::KeepItemIn::materialUsed, &BankMail::KeepItemIn::marked, &BankMail::KeepItemIn::ordered})
            if (!stacks.empty())
                BankMail::ShareOut(stacks, units, stacks.front().item->item.*units);
    }
    return bags;
}

// What went wrong; empty: nothing
std::string Live(Rules const& r, uint32_t seed)
{
    World world = Fill(seed);
    for (uint32_t step = 0; step < 6; ++step)
    {
        uint32_t const entry = ENTRIES[world.Below(3)];
        uint32_t const before = world.Carried(entry);
        uint32_t held = 0;  // by the sound rule: the ledger's own view of whose the units are
        for (std::vector<Order> const* side : {&world.orders.asked, &world.orders.toMake})
            for (Order const& order : *side)
                held += UnitsFor(order, BOT, entry);
        uint32_t const heldByRule = HeldBy(r, world.orders, entry);
        uint32_t const own = world.ownUse[entry];
        uint32_t const marked = world.marks[entry];
        uint32_t keeps = held;
        bool sells = true;
        switch (world.Below(5))
        {
            case 0:  // a vendor
            {
                WorldTravel::SaleKeeps sale;
                sale.Stock = own;
                sale.Marked = marked;
                sale.Ordered = heldByRule;
                world.Take(entry, before - std::min(before, r.most(sale)));
                keeps = held + own;
                break;
            }
            case 1:  // the auctioneer
            {
                uint32_t listed = 0;
                for (BankMail::BankItemIn const& stack : Claimed(r, world, false))
                    if (stack.item.entry == entry)
                        listed += BankMail::StockUnits(stack.item);
                world.Take(entry, listed);
                keeps = held + own;
                break;
            }
            case 2:  // the bot's bank takes whole stacks of stock and of what is used later
            {
                uint32_t banked = 0;
                BankMail::KeepBotIn bot;
                bot.level = 20;
                for (BankMail::BankItemIn stack : Claimed(r, world, true))
                {
                    if (stack.item.entry != entry)
                        continue;
                    stack.item.materialSkill = 1;
                    stack.item.materialDueSkill = 300;
                    stack.item.materialCopperEach = 100;
                    stack.item.auctionable = true;
                    stack.item.auctionWorth = 5000;
                    BankMail::KeepAnswer const answer = BankMail::DecideKeep(stack.item, bot);
                    if (answer.keeps && !BankMail::IsDue(answer, bot))
                        banked += stack.item.count;
                }
                world.Take(entry, banked);
                sells = false;
                break;
            }
            case 3:  // a gift, a trade, a disenchant
                world.Take(entry, std::min(r.mayLeave(before, marked, heldByRule), 1 + world.Below(20)));
                break;
            default:  // a craft of its own
                world.Take(entry, r.own(before, heldByRule));
                sells = false;
                break;
        }
        uint32_t const after = world.Carried(entry);
        if (after < std::min(before, held) && keeps >= held)
            return "a held unit left";
        if (after < std::min(before, keeps))
            return "a unit counted twice";
        if (sells && after < std::min(before, marked))
            return "a unit of the guild bank sold";
        world.marks[entry] = std::min(marked, after);
    }
    return "";
}

std::string Plan(Rules const& r, uint32_t seed)
{
    std::mt19937 random(seed);
    auto const below = [&random](uint32_t end) { return std::uniform_int_distribution<uint32_t>(0, end - 1)(random); };
    uint32_t const wanted = 1 + below(60);
    StackedUnits const product{1 + below(4), below(2) ? 1u : 20u};
    std::vector<StackedUnits> reagents;
    std::vector<Supply> supplies;
    for (uint32_t i = 1 + below(4); i > 0; --i)
        reagents.push_back({1 + below(8), below(3) ? 20u : 5u});
    uint32_t const casts = r.fit(wanted, product, reagents);
    if (!casts)
        return "";
    uint32_t stacks = 0;
    for (StackedUnits const& each : reagents)
        stacks += (each.units * casts + each.stack - 1) / each.stack;
    if (stacks > 12 || (product.units * casts + product.stack - 1) / product.stack > 12)
        return "more than one mail";
    if ((casts - 1) * product.units >= wanted)
        return "a cast nobody wants";

    uint32_t const postage = 30 * stacks;
    for (StackedUnits const& each : reagents)
    {
        Supply supply;
        supply.units = each.units * casts;
        supply.atHand = below(supply.units + 5);
        supply.banked = below(10);
        supply.worthEach = 1 + below(100);
        for (uint32_t lots = below(5); lots > 0; --lots)
            supply.lots.push_back({1 + below(150), 1 + below(20)});
        supplies.push_back(supply);
    }
    uint64_t const purse = below(20000);
    Weighed const weighed = r.weigh(supplies, purse, postage);
    uint64_t worth = 0;
    uint64_t paid = postage;
    bool all = true;
    for (Supply& each : supplies)
    {
        worth += each.worthEach * each.units;
        for (uint32_t unit = std::min(each.units, each.atHand + each.banked); unit < each.units; ++unit)
        {
            auto const cheapest = std::min_element(each.lots.begin(), each.lots.end(),
                                                   [](Lot const& a, Lot const& b) { return a.each < b.each; });
            if (cheapest == each.lots.end())
            {
                all = false;
                break;
            }
            paid += cheapest->each;
            if (!--cheapest->units)
                each.lots.erase(cheapest);
        }
    }
    if (weighed.supplied && !all)
        return "materials that are nowhere";
    if (weighed.supplied && paid > purse)
        return "materials that cannot be paid";
    if (weighed.supplied != (all && paid <= purse) || weighed.worth != worth)
        return "materials weighed wrongly";

    uint64_t const most = r.limit(std::nullopt, 1 + below(500), casts * product.units);
    uint64_t spent = postage;
    for (Supply const& each : supplies)
        spent += r.material(each.worthEach, worth, postage, most) * each.units;
    return spent > std::max<uint64_t>(most, postage) ? "materials dearer than the item" : "";
}

std::string Search(Rules const& rules, uint32_t worlds)
{
    for (uint32_t seed = 1; seed <= worlds; ++seed)
    {
        std::string found = Live(rules, seed);
        if (found.empty())
            found = Plan(rules, seed);
        if (!found.empty())
            return found;
    }
    return "";
}

// ---- Controls

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    char const* seen;  // the invariant that trips; null: a case only
};

Control const CONTROLS[] = {
    {"the asker's materials are not held",
     [](Rules& r)
     {
         r.unitsFor = [](Order const& order, uint32_t bot, uint32_t entry)
         { return bot == order.asker ? 0 : UnitsFor(order, bot, entry); };
     },
     "a held unit left"},
    {"the crafter's materials are not held",
     [](Rules& r)
     {
         r.unitsFor = [](Order const& order, uint32_t bot, uint32_t entry)
         { return bot == order.crafter && entry != order.item ? 0 : UnitsFor(order, bot, entry); };
     },
     "a held unit left"},
    {"the product is not held",
     [](Rules& r)
     {
         r.unitsFor = [](Order const& order, uint32_t bot, uint32_t entry)
         { return entry == order.item ? 0 : UnitsFor(order, bot, entry); };
     },
     "a held unit left"},
    {"nothing is held on the way back",
     [](Rules& r)
     {
         r.unitsFor = [](Order const& order, uint32_t bot, uint32_t entry)
         { return order.state == State::Returning ? 0 : UnitsFor(order, bot, entry); };
     },
     "a held unit left"},
    {"the own use hides in the held units",
     [](Rules& r) { r.orderKeep = [](uint32_t held, uint32_t own) { return held ? std::max(held, own) : 0; }; },
     "a unit counted twice"},
    {"a sale takes the largest keep alone",
     [](Rules& r)
     {
         r.most = [](WorldTravel::SaleKeeps const& keeps)
         { return std::max({keeps.Quest, keeps.Reagent, keeps.Stock, keeps.Marked, keeps.Ordered}); };
     },
     "a unit counted twice"},
    {"a gift asks the marks alone",
     [](Rules& r) { r.mayLeave = [](uint32_t carried, uint32_t marked, uint32_t) { return OwnOf(carried, marked); }; },
     "a held unit left"},
    {"a gift asks the orders alone",
     [](Rules& r) { r.mayLeave = [](uint32_t carried, uint32_t, uint32_t held) { return OwnOf(carried, held); }; },
     "a unit of the guild bank sold"},
    {"a craft takes what the bags hold", [](Rules& r) { r.own = [](uint32_t carried, uint32_t) { return carried; }; },
     "a held unit left"},
    {"a craft counts all its mail",
     [](Rules& r) { r.ownInMail = [](uint32_t mailed, uint32_t, uint32_t) { return mailed; }; }, nullptr},
    {"no bound of a mail",
     [](Rules& r)
     {
         r.fit = [](uint32_t units, StackedUnits const& product, std::vector<StackedUnits> const&)
         { return CastsFor(units, product.units); };
     },
     "more than one mail"},
    {"a material may be missing",
     [](Rules& r)
     {
         r.weigh = [](std::vector<Supply> const& supplies, uint64_t purse, uint32_t postage)
         {
             Weighed weighed = Weigh(supplies, purse, postage);
             weighed.supplied = true;
             return weighed;
         };
     },
     "materials that are nowhere"},
    {"the gold is not counted",
     [](Rules& r)
     {
         r.weigh = [](std::vector<Supply> const& supplies, uint64_t, uint32_t postage)
         { return Weigh(supplies, UINT64_MAX, postage); };
     },
     "materials that cannot be paid"},
    {"any offer is worth its price",
     [](Rules& r)
     {
         r.limit = [](std::optional<uint64_t> const& offer, uint64_t each, uint32_t units)
         { return offer.value_or(each * units); };
     },
     nullptr},
    {"the postage is free",
     [](Rules& r)
     {
         r.material = [](uint64_t each, uint64_t materials, uint32_t, uint64_t product)
         { return MaterialLimit(each, materials, 0, product); };
     },
     "materials dearer than the item"},
};

void RunControls(uint32_t worlds)
{
    std::cout << "Controls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        std::string cases;
        for (Case const& each : Cases(rules))
            if (!each.ok && cases.empty())
                cases = each.name;
        std::string const seen = Search(rules, worlds);
        bool const caught = control.seen ? seen == control.seen : seen.empty() && !cases.empty();
        std::cout << "  " << control.name << ": " << (seen.empty() ? "-" : seen) << "; case "
                  << (cases.empty() ? "-" : cases) << "\n";
        Check(caught, std::string("control: ") + control.name);
    }
}
}  // namespace

int main()
{
    for (Case const& each : Cases(Rules{}))
        Check(each.ok, each.name);

    constexpr uint32_t WORLDS = 20000;
    std::string const seen = Search(Rules{}, WORLDS);
    Check(seen.empty(), "the world: " + seen);
    RunControls(WORLDS);

    std::cout << "\nguild-order-ask: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
