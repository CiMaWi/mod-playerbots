/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the craft rules (src/Ai/World/Rpg/CraftRules.h, professions plan WR6): the first cause against
// a cast in the order of the visit's ends, the casts the bags allow (stack room, reagent stacks), the order of a queue
// with the bags reserved across recipes, and a seeded search over the recipes of the dumped fixture
// (tests/fixtures/recipe-index-dump.txt): a queue Order returns runs through on the bags without a refused cast, and
// the same search without the reservation finds a counterexample (negative control).
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "CraftLineTypes.h"
#include "CraftRules.h"
#include "EnchantRules.h"
#include "RecipeIndex.h"

using namespace CraftRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << '\n';
    }
}

constexpr std::uint32_t COPPER_ORE = 2770;
constexpr std::uint32_t COPPER_BAR = 2840;
constexpr std::uint32_t COPPER_BRACERS = 2853;
constexpr std::uint32_t RUNED_ROD_TOOL = 6339;
constexpr std::uint32_t SMELT_COPPER = 2657;
constexpr std::uint32_t BRACERS_SPELL = 2663;
constexpr std::uint32_t TOTEM_HAMMER = 162;
constexpr std::uint32_t BAG_SLOTS = 16;
constexpr std::uint32_t ORE_STACK = 20;
constexpr std::uint32_t SEED = 20261120;
constexpr int SEARCH_RUNS = 20000;
constexpr int MAX_QUEUE = 6;

RecipeView Smelt()
{
    RecipeView recipe;
    recipe.spell = SMELT_COPPER;
    recipe.product = COPPER_BAR;
    recipe.productCount = 1;
    recipe.focus = Focus::FORGE;
    recipe.reagents = {{COPPER_ORE, 1}};
    return recipe;
}

RecipeView Bracers()
{
    RecipeView recipe;
    recipe.spell = BRACERS_SPELL;
    recipe.product = COPPER_BRACERS;
    recipe.productCount = 1;
    recipe.focus = Focus::ANVIL;
    recipe.reagents = {{COPPER_BAR, 2}};
    recipe.tools = {RUNED_ROD_TOOL};
    recipe.toolCategories = {TOTEM_HAMMER};
    return recipe;
}

BagState Bags()
{
    BagState bags;
    bags.capacity = BAG_SLOTS;
    bags.maxStack[COPPER_ORE] = ORE_STACK;
    bags.maxStack[COPPER_BAR] = ORE_STACK;
    bags.items[COPPER_ORE] = 10;
    bags.items[RUNED_ROD_TOOL] = 1;
    bags.categoriesHeld = {TOTEM_HAMMER};
    bags.focusInReach = {Focus::FORGE, Focus::ANVIL};
    return bags;
}

void CheckCauses()
{
    BagState bags = Bags();
    Check(Check(Smelt(), bags) == Verdict::Castable, "a smelt at a forge with ore is castable");
    Check(VerdictWord(Verdict::NoStation) == "no_station" && VerdictWord(Verdict::BagsFull) == "bags_full",
          "the cause words are the decision reasons");

    BagState noOre = bags;
    noOre.items.erase(COPPER_ORE);
    Check(Check(Smelt(), noOre) == Verdict::NoMaterials, "no ore");
    Check(Check(Bracers(), bags) == Verdict::NoMaterials, "bracers without bars");

    BagState bars = bags;
    bars.items[COPPER_BAR] = 4;
    Check(Check(Bracers(), bars) == Verdict::Castable, "bracers with bars, tool and an anvil");
    // WPC42: a wait that runs is the first cause, whatever else the cast lacks; the same recipe is cast once it is over
    RecipeView cooling = Bracers();
    cooling.cooling = true;
    Check(Check(cooling, bars) == Verdict::Cooling && Check(cooling, bags) == Verdict::Cooling &&
              VerdictWord(Verdict::Cooling) == "cooling" && !CastsAllowed(cooling, bars) &&
              CastsAllowed(Bracers(), bars),
          "a cooling recipe: no cast, its own word");
    BagState noTool = bars;
    noTool.items.erase(RUNED_ROD_TOOL);
    Check(Check(Bracers(), noTool) == Verdict::NoTool, "a missing tool item");
    BagState noCategory = bars;
    noCategory.categoriesHeld.clear();
    Check(Check(Bracers(), noCategory) == Verdict::NoTool, "a missing tool category");

    BagState noStation = bars;
    noStation.focusInReach = {Focus::FORGE};
    Check(Check(Bracers(), noStation) == Verdict::NoStation, "an anvil recipe at a forge only");

    BagState full = bars;
    full.capacity = full.SlotsUsed();
    Check(Check(Bracers(), full) == Verdict::BagsFull, "no free slot for a product that cannot stack");
    BagState stacks = full;
    stacks.items[COPPER_BAR] = 4;
    Check(Check(Smelt(), stacks) == Verdict::Castable, "a smelt whose bar joins a partly filled stack");
    BagState fullStack = full;
    fullStack.items[COPPER_BAR] = ORE_STACK;
    fullStack.items[COPPER_ORE] = 1;
    BagState rooms = fullStack;
    rooms.capacity = rooms.SlotsUsed();
    Check(Check(Smelt(), rooms) == Verdict::Castable, "the last ore frees its slot for the bar");

    Check(InStationReach(4.9f, 5.0f) && InStationReach(5.0f, 5.0f) && !InStationReach(5.1f, 5.0f),
          "the station's own range is inclusive");
    Check(IsStationFocus(Focus::FORGE) && IsStationFocus(Focus::RUNEFORGE) && !IsStationFocus(2),
          "the station focus set");
}

void CheckCounts()
{
    BagState bags = Bags();
    Check(CastsAllowed(Smelt(), bags) == 10, "ten ore, ten smelts");
    bags.items[COPPER_ORE] = 5;
    Check(CastsAllowed(Smelt(), bags) == 5, "five ore, five smelts");

    BagState tight = Bags();
    tight.items[COPPER_ORE] = 15;
    tight.capacity = tight.SlotsUsed() + 1;  // the ore stack, the tool and one free slot
    Check(CastsAllowed(Smelt(), tight) == 15, "fifteen bars fit one stack in the free slot");
    tight.capacity = tight.SlotsUsed();
    Check(CastsAllowed(Smelt(), tight) == 0, "no free slot, the first bar has no room");

    BagState noRoom = Bags();
    noRoom.items[COPPER_ORE] = 15;
    noRoom.items[COPPER_BAR] = ORE_STACK;
    noRoom.capacity = noRoom.SlotsUsed();
    Check(CastsAllowed(Smelt(), noRoom) == 0, "a full bar stack and no free slot: no room");

    BagState stationless = Bags();
    stationless.focusInReach.clear();
    Check(CastsAllowed(Smelt(), stationless) == 0, "no station, no casts");
}

void CheckOrder()
{
    BagState bags = Bags();
    QueueEntry bracers{Bracers(), 2, 0};
    QueueEntry smelt{Smelt(), 1, 0};
    std::vector<Planned> const plan = Order({bracers, smelt}, bags);
    Check(plan.size() == 2 && plan[0].spell == SMELT_COPPER && plan[0].casts == 10 && plan[1].spell == BRACERS_SPELL &&
              plan[1].casts == 5,
          "smelt first, its bars feed the bracers (ten bars, five bracers)");
    Check(Order({bracers}, bags).empty(), "bracers alone are not castable without bars");

    // Two recipes on the same ore: the first takes it, the second gets what is left
    RecipeView other = Smelt();
    other.spell = SMELT_COPPER + 1;
    other.product = COPPER_BAR + 1;
    std::vector<Planned> const split = Order({QueueEntry{other, 1, 6}, QueueEntry{Smelt(), 1, 6}}, bags);
    Check(split.size() == 2 && split[0].spell == SMELT_COPPER && split[0].casts == 6 && split[1].casts == 4,
          "equal rank goes by spell id and the bags are reserved (6 then 4 of 10)");
    std::vector<Planned> const wanted = Order({QueueEntry{Smelt(), 1, 3}}, bags);
    Check(wanted.size() == 1 && wanted[0].casts == 3, "wanted caps the casts");
}

// ---- the search ----

CraftRules::RecipeView ViewOf(Recipes::Recipe const& recipe)
{
    RecipeView view;
    view.spell = recipe.spell;
    view.focus = recipe.focus;
    if (recipe.effect == Recipes::Effect::Make)
    {
        view.product = recipe.product;
        view.productCount = recipe.productCount;
    }
    for (Recipes::ItemCount const& reagent : recipe.reagents)
        view.reagents.push_back({reagent.item, reagent.count});
    view.tools = recipe.tools;
    view.toolCategories = recipe.toolCategories;
    return view;
}

std::uint32_t StackOfItem(std::uint32_t item) { return item % 3 == 0 ? 1u : ORE_STACK; }

// Replays a plan on a copy of the bags; false at the first refused cast
bool Replay(std::vector<Planned> const& plan, std::vector<QueueEntry> const& queue, BagState bags)
{
    for (Planned const& step : plan)
    {
        RecipeView const* recipe = nullptr;
        for (QueueEntry const& entry : queue)
            if (entry.recipe.spell == step.spell)
                recipe = &entry.recipe;
        if (!recipe)
            return false;
        for (std::uint32_t i = 0; i < step.casts; ++i)
        {
            if (Check(*recipe, bags) != Verdict::Castable)
                return false;
            Apply(*recipe, bags);
        }
    }
    return true;
}

// Without the reservation: every entry gets the casts the original bags allow
std::vector<Planned> OrderUnreserved(std::vector<QueueEntry> queue, BagState const& bags)
{
    std::stable_sort(queue.begin(), queue.end(), [](QueueEntry const& a, QueueEntry const& b)
                     { return a.rank != b.rank ? a.rank < b.rank : a.recipe.spell < b.recipe.spell; });
    std::vector<Planned> plan;
    for (QueueEntry const& entry : queue)
        if (std::uint32_t const casts = CastsAllowed(entry.recipe, bags))
            plan.push_back({entry.recipe.spell, casts});
    return plan;
}

void Search(std::string const& root)
{
    std::ifstream in(root + "/tests/fixtures/recipe-index-dump.txt", std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    Recipes::RecipeIndex index;
    std::string error;
    bool const parsed = Recipes::RecipeIndex::Parse(buffer.str(), index, error);
    Check(parsed, "the dumped fixture parses: " + error);
    if (!parsed)
        return;
    std::vector<RecipeView> makes;
    for (Recipes::Recipe const& recipe : index.Recipes())
        if (recipe.effect == Recipes::Effect::Make && !recipe.reagents.empty())
            makes.push_back(ViewOf(recipe));
    Check(makes.size() > 1000, "the fixture holds many crafts");

    std::mt19937 rng(SEED);
    auto const pick = [&rng](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
    int refusedWithReservation = 0;
    int refusedWithout = 0;
    int accepted = 0;
    int boundBroken = 0;
    for (int run = 0; run < SEARCH_RUNS; ++run)
    {
        std::vector<QueueEntry> queue;
        BagState bags;
        bags.capacity = 4 + static_cast<std::uint32_t>(pick(30));
        std::size_t const size = 1 + pick(MAX_QUEUE);
        for (std::size_t i = 0; i < size; ++i)
        {
            QueueEntry entry;
            entry.recipe = makes[pick(makes.size())];
            entry.rank = static_cast<std::uint32_t>(pick(3));
            entry.wanted = pick(3) == 0 ? static_cast<std::uint32_t>(1 + pick(5)) : 0;
            // Stock the bags for the recipe: whole multiples, sometimes one short; chain a bar into a recipe that
            // uses another's product now and then
            std::uint32_t const multiples = static_cast<std::uint32_t>(pick(4));
            for (Reagent const& reagent : entry.recipe.reagents)
            {
                std::uint32_t const have = reagent.count * multiples - (pick(5) == 0 && multiples ? 1u : 0u);
                bags.items[reagent.item] += have;
                bags.maxStack[reagent.item] = StackOfItem(reagent.item);
            }
            if (entry.recipe.product)
                bags.maxStack[entry.recipe.product] = StackOfItem(entry.recipe.product);
            for (std::uint32_t const tool : entry.recipe.tools)
                if (pick(10))
                    bags.items[tool] = 1;
            for (std::uint32_t const category : entry.recipe.toolCategories)
                if (pick(10))
                    bags.categoriesHeld.insert(category);
            if (entry.recipe.focus && pick(10))
                bags.focusInReach.insert(entry.recipe.focus);
            queue.push_back(entry);
        }
        for (auto it = bags.items.begin(); it != bags.items.end();)
            it = it->second ? std::next(it) : bags.items.erase(it);

        std::vector<Planned> const plan = Order(queue, bags);
        accepted += plan.empty() ? 0 : 1;
        if (!Replay(plan, queue, bags))
            ++refusedWithReservation;
        // CastsAllowed never exceeds what the bags hold of any reagent
        for (QueueEntry const& entry : queue)
        {
            std::uint32_t const casts = CastsAllowed(entry.recipe, bags);
            for (Reagent const& reagent : entry.recipe.reagents)
            {
                std::uint32_t const back = reagent.item == entry.recipe.product ? entry.recipe.productCount : 0u;
                if (casts * reagent.count > bags.Held(reagent.item) + casts * back)
                    ++boundBroken;
            }
            if (casts && Check(entry.recipe, bags) != Verdict::Castable)
                ++boundBroken;
        }
        if (!Replay(OrderUnreserved(queue, bags), queue, bags))
            ++refusedWithout;
    }
    std::cout << "search: " << SEARCH_RUNS << " queues, " << accepted << " with casts, " << refusedWithReservation
              << " refused with the reservation, " << refusedWithout << " without (negative control)\n";
    Check(accepted > SEARCH_RUNS / 10, "the search accepts queues often enough to mean something");
    Check(refusedWithReservation == 0, "every queue Order returns runs through without a refused cast");
    Check(boundBroken == 0, "CastsAllowed never exceeds what the bags hold and agrees with Check");
    Check(refusedWithout > 0, "without the reservation the search finds a counterexample (negative control)");
}
// Planner PN9: a visit that made nothing for the station's or the core's own answer leaves its end state; the craft is
// not offered again while the bot stands as it did, and any change of the skill, an input's count, the tool categories
// held or the free slots lifts the record. An interruption leaves none, so its craft is offered again
void CheckFailedRecord()
{
    using BankMail::VisitEnd;
    bool own = true;
    for (VisitEnd const end : {VisitEnd::Done, VisitEnd::NoSpot, VisitEnd::Unreached, VisitEnd::NoMaterials,
                               VisitEnd::NoStation, VisitEnd::BagsFull})
        own = own && LeavesRecord(end, 0) && !LeavesRecord(end, 1);
    Check(own, "record: the station's and the core's own ends leave one when nothing was made, never after a make");
    bool interrupted = false;
    for (VisitEnd const end : {VisitEnd::Timeout, VisitEnd::Combat, VisitEnd::Teleport, VisitEnd::Reset,
                               VisitEnd::Death, VisitEnd::MapChange, VisitEnd::Logout})
        interrupted = interrupted || LeavesRecord(end, 0);
    Check(!interrupted, "record: an interruption leaves none (its craft is offered again)");
    Check(!LeavesRecord(VisitEnd::Cooling, 0),
          "record: a cooling end leaves none (its craft is offered once it is over)");

    FailedCraft stew;
    stew.spell = BRACERS_SPELL;
    stew.skill = 64;
    stew.freeSlots = 10;
    stew.categories = 1;
    stew.held = {{COPPER_BAR, 2}, {RUNED_ROD_TOOL, 1}};
    std::vector<FailedCraft> records;
    Check(!StillRefused(records, stew) && !RecordOf(records, BRACERS_SPELL, 0), "record: none before a failed visit");
    Remember(records, stew);
    Check(StillRefused(records, stew) && StillRefused(records, stew) && records.size() == 1,
          "record: at the state it ended at the craft stays refused, read after read");

    auto const lifts = [&](FailedCraft const& now, std::string const& what)
    {
        records.clear();
        Remember(records, stew);
        Check(!StillRefused(records, now) && records.empty(), "record: " + what + " lifts it and drops the record");
    };
    FailedCraft skilled = stew;
    skilled.skill = 65;
    lifts(skilled, "a skill point");
    FailedCraft more = stew;
    more.held[0].count = 4;
    lifts(more, "a reagent's count");
    FailedCraft tool = stew;
    tool.held[1].count = 0;
    lifts(tool, "a tool item's count");
    FailedCraft hammer = stew;
    hammer.categories = 0;
    lifts(hammer, "the tool categories held");
    // The free slots count only for a record that ended bags_full (PWL1): a no_station or no_materials record stands
    // while the bags change; a bags_full one is lifted by more room, not by less
    FailedCraft room = stew;
    room.freeSlots = 11;
    FailedCraft fuller = stew;
    fuller.freeSlots = 9;
    records.clear();
    Remember(records, stew);
    Check(StillRefused(records, room) && StillRefused(records, fuller) && records.size() == 1,
          "record: another end than bags_full stands while the free slots change");
    FailedCraft full = stew;
    full.bagsFull = true;
    records.clear();
    Remember(records, full);
    Check(StillRefused(records, stew) && StillRefused(records, fuller) && records.size() == 1,
          "record: a bags_full end stands at the same or fewer free slots");
    Check(!StillRefused(records, room) && records.empty(), "record: a bags_full end is lifted by a freed bag slot");

    records.clear();
    Remember(records, stew);
    FailedCraft milled;
    milled.spell = SMELT_COPPER;
    milled.source = COPPER_ORE;
    milled.held = {{COPPER_ORE, 5}};
    Remember(records, milled);
    FailedCraft otherSource = milled;
    otherSource.source = COPPER_BAR;
    otherSource.held = {{COPPER_BAR, 5}};
    Check(RecordOf(records, SMELT_COPPER, COPPER_ORE) && !RecordOf(records, SMELT_COPPER, COPPER_BAR) &&
              !StillRefused(records, otherSource) && records.size() == 2,
          "record: a processing cast's record is its item's; another item of the same spell is not refused");
    Remember(records, more);
    Check(records.size() == 2 && StillRefused(records, more) && !RecordOf(records, BRACERS_SPELL, 0)->held.empty() &&
              RecordOf(records, BRACERS_SPELL, 0)->held[0].count == 4,
          "record: a craft's newer failed visit replaces its record");
    for (std::uint32_t spell = 1; spell <= FAILED_CRAFTS_KEPT; ++spell)
    {
        FailedCraft other = stew;
        other.spell = 100 + spell;
        Remember(records, other);
    }
    Check(records.size() == FAILED_CRAFTS_KEPT && !RecordOf(records, SMELT_COPPER, COPPER_ORE) &&
              !RecordOf(records, BRACERS_SPELL, 0) && RecordOf(records, 100 + FAILED_CRAFTS_KEPT, 0),
          "record: a bot keeps the newest " + std::to_string(FAILED_CRAFTS_KEPT));
}
// Economy ED10a: a bought green keeps its mark to disenchant until a disenchant takes the last held unit (bags, bank,
// mail), or a bid is lost with no unit held and no other own bid on the item. A bags_full end refuses the disenchant
// until more slots are free
void CheckGreenMark()
{
    Check(!DisenchantDropsMark(0, 0, 0), "mark: a disenchant end with nothing made keeps it");
    Check(!DisenchantDropsMark(1, 1, 0), "mark: kept while a unit is left in the bags or the bank");
    Check(!DisenchantDropsMark(1, 0, 1), "mark: kept while a unit waits in the mail");
    Check(DisenchantDropsMark(1, 0, 0), "mark: dropped when the disenchant took the last unit");
    Check(!LostBidDropsMark(1, 0, false) && !LostBidDropsMark(0, 1, false),
          "mark: a lost bid keeps it with a unit held");
    Check(!LostBidDropsMark(0, 0, true), "mark: a lost bid keeps it while another own bid stands");
    Check(LostBidDropsMark(0, 0, false), "mark: a lost bid drops it with no unit and no other bid");

    FailedCraft full;
    full.spell = 13262;
    full.source = COPPER_BAR;
    full.bagsFull = true;
    full.held = {{COPPER_BAR, 1}};
    std::vector<FailedCraft> records;
    Remember(records, full);
    FailedCraft room = full;
    room.freeSlots = 2;
    Check(StillRefused(records, full), "mark: a disenchant that found the bags full refuses the item");
    Check(!StillRefused(records, room), "mark: freed slots lift it");
}

// WPC34: the worn piece an enchant recipe goes on (EnchantRules.h). Controls: a naive pick (the first fitting piece)
// takes the piece the rule keeps, so each keep below is the rule's and not the fixture's
void CheckEnchantTarget()
{
    using EnchantRules::Enchant;
    using EnchantRules::Piece;
    using EnchantRules::PieceFor;
    // Enchant Bracer - Minor Health (spell 7418): enchant 41, +5 health, scored 0.3 on the bracers below
    Enchant const minorHealth{41, 1, false};
    float const minorScore = 0.30f;
    auto const naive = [](std::vector<Piece> const& worn) -> std::optional<std::size_t>
    {
        for (std::size_t i = 0; i < worn.size(); ++i)
            if (worn[i].fits)
                return i;
        return std::nullopt;
    };
    Piece const head{0, false, 20, 0, 0.0f, 0.0f};
    Piece const bare{9, true, 15, 0, 0.0f, minorScore};
    std::vector<Piece> worn = {head, bare};
    Check(PieceFor(worn, minorHealth) == std::optional<std::size_t>(1),
          "enchant: a fitting piece without one takes it");
    Piece bareUseless = bare;
    bareUseless.score = 0.0f;
    worn = {head, bareUseless};
    Check(PieceFor(worn, minorHealth) == std::optional<std::size_t>(1),
          "enchant: a piece without one takes even an enchant of no worth (nothing is lost, the skill point is won)");

    Piece better = bare;
    better.present = 852;  // +5 stamina
    better.presentScore = 4.5f;
    worn = {head, better};
    Check(!PieceFor(worn, minorHealth) && naive(worn) == std::optional<std::size_t>(1),
          "enchant: a better present enchant is kept (control: the naive pick overwrites it)");

    Piece same = bare;
    same.present = minorHealth.id;
    same.presentScore = minorScore;
    worn = {head, same};
    Check(!PieceFor(worn, minorHealth) && naive(worn), "enchant: the same enchant is not cast again");
    same.presentScore = 0.0f;
    worn = {head, same};
    Check(!PieceFor(worn, minorHealth), "enchant: the same enchant is not cast again whatever its scores");

    Piece equal = bare;
    equal.present = 999;
    equal.presentScore = minorScore;
    worn = {head, equal};
    Check(!PieceFor(worn, minorHealth) && naive(worn), "enchant: an enchant of equal worth is kept");

    Piece worse = bare;
    worse.present = 66;  // +1 stamina, scored below for this check
    worse.presentScore = 0.1f;
    worn = {head, worse};
    Check(PieceFor(worn, minorHealth) == std::optional<std::size_t>(1), "enchant: a worse present enchant is replaced");

    worn = {head};
    Check(!PieceFor(worn, minorHealth) && !naive(worn), "enchant: no fitting piece offers nothing");
    worn = {};
    Check(!PieceFor(worn, minorHealth), "enchant: no worn piece offers nothing");

    // WI22e: an added socket (the buckle, a blacksmith's socket) writes the prismatic slot, which the core overwrites
    // without a word: it goes only on a piece without one, whatever the scores
    Enchant const socket{3717, 0, false, EnchantRules::PRISMATIC_SLOT};
    Piece open = bare;
    open.score = 2.0f;
    worn = {head, open};
    Check(PieceFor(worn, socket) == std::optional<std::size_t>(1),
          "enchant: an added socket goes on a fitting piece without one");
    Piece socketed = open;
    socketed.present = socket.id;
    worn = {head, socketed};
    Check(!PieceFor(worn, socket) && naive(worn), "enchant: an added socket is not cast over itself");
    Piece buckled = open;
    buckled.present = 3729;  // the buckle's socket, scored below the new one: a permanent enchant would replace it
    buckled.presentScore = 0.0f;
    buckled.score = 9.0f;
    worn = {head, buckled};
    Enchant permanent = socket;
    permanent.slot = EnchantRules::PERMANENT_SLOT;
    Check(!PieceFor(worn, socket) && PieceFor(worn, permanent) == std::optional<std::size_t>(1),
          "enchant: an added socket never replaces another (control: a permanent enchant of that worth would)");

    Enchant const highTier{1886, 35, false};
    Piece low = bare;
    low.level = 20;
    worn = {head, low};
    Check(!PieceFor(worn, highTier) && naive(worn),
          "enchant: a piece below the spell's level is not chosen (the core refuses it: no loop)");
    Enchant anyLevel = highTier;
    anyLevel.anyLevel = true;
    Check(PieceFor(worn, anyLevel) == std::optional<std::size_t>(1), "enchant: a spell for any level takes it");

    Enchant none = minorHealth;
    none.id = 0;
    worn = {head, bare};
    Check(!PieceFor(worn, none), "enchant: a spell without a permanent enchant has no piece");

    Piece worst = worse;
    worst.slot = 10;
    worst.presentScore = 0.05f;
    Piece bare2 = bare;
    bare2.slot = 11;
    worn = {worse, worst, bare2};
    Check(PieceFor(worn, minorHealth) == std::optional<std::size_t>(2), "enchant: a piece without one goes first");
    worn = {worse, worst, better};
    Check(PieceFor(worn, minorHealth) == std::optional<std::size_t>(1),
          "enchant: of worse ones, the one it gains most on");
}

// WPC35b: the visit casts a scroll's recipe as any recipe the craft rules check: the vellum is a reagent (also the
// cast's target), so a cast needs one, the vellum leaves with the dust before the scroll comes, and the vellum bounds
// the casts. Control: the gear enchant row of the same spell (no vellum among its reagents) is castable without one
RecipeView ViewOfRecipe(Recipes::Recipe const& recipe)
{
    RecipeView view;
    view.spell = recipe.spell;
    view.product = recipe.product;
    view.productCount = recipe.productCount;
    view.focus = recipe.focus;
    for (Recipes::ItemCount const& reagent : recipe.reagents)
        view.reagents.push_back({reagent.item, reagent.count});
    view.tools = recipe.tools;
    view.toolCategories = recipe.toolCategories;
    return view;
}

void CheckScrollCast()
{
    constexpr std::uint32_t MINOR_HEALTH = 7418;
    constexpr std::uint32_t STRANGE_DUST = 10940;
    constexpr std::uint32_t ARMOR_VELLUM = 38682;
    constexpr std::uint32_t SCROLL = 38679;
    constexpr std::uint32_t ROD_CATEGORY = 6;
    constexpr std::uint32_t STACK = 20;
    Recipes::Recipe gear;
    gear.skill = 333;
    gear.spell = MINOR_HEALTH;
    gear.effect = Recipes::Effect::Enchant;
    gear.reagents = {{STRANGE_DUST, 1}};
    gear.toolCategories = {ROD_CATEGORY};
    gear.scroll = SCROLL;
    gear.vellumClass = Recipes::VELLUM_ARMOR;
    Recipes::ItemFact vellum;
    vellum.id = ARMOR_VELLUM;
    vellum.known = true;
    vellum.itemClass = 7;
    vellum.subClass = Recipes::VELLUM_ARMOR;
    vellum.itemLevel = 1;
    std::vector<Recipes::Recipe> const derived = Recipes::DerivedScrolls({gear}, {vellum});
    Check(derived.size() == 1, "scroll cast: the enchant derives one scroll row");
    if (derived.size() != 1)
        return;
    Recipes::Recipe const& row = derived.front();
    Check(
        Recipes::IsScrollKey(row.spell) && Recipes::CastSpell(row.spell) == MINOR_HEALTH && row.vellum == ARMOR_VELLUM,
        "scroll cast: the row casts the enchant spell on its vellum");
    RecipeView const scroll = ViewOfRecipe(row);
    RecipeView const plain = ViewOfRecipe(gear);
    Check(!row.reagents.empty() && row.reagents.front().item == STRANGE_DUST,
          "scroll cast: the first reagent (the visit's source count) is the dust, not the vellum target");

    BagState bags;
    bags.capacity = BAG_SLOTS;
    bags.maxStack[STRANGE_DUST] = STACK;
    bags.maxStack[ARMOR_VELLUM] = STACK;
    bags.maxStack[SCROLL] = STACK;
    bags.items[STRANGE_DUST] = 3;
    bags.categoriesHeld = {ROD_CATEGORY};
    Check(Check(scroll, bags) == Verdict::NoMaterials, "scroll cast: no vellum, no cast");
    Check(Check(plain, bags) == Verdict::Castable,
          "scroll cast control: the gear row of the spell is castable without a vellum");

    bags.items[ARMOR_VELLUM] = 2;
    Check(Check(scroll, bags) == Verdict::Castable, "scroll cast: dust, a vellum and the rod");
    Check(CastsAllowed(scroll, bags) == 2 && CastsAllowed(plain, bags) == 3,
          "scroll cast: the vellum bounds the casts (control: the gear row counts the dust alone)");

    BagState full = bags;
    full.items[ARMOR_VELLUM] = 1;
    full.capacity = full.SlotsUsed();
    Check(Check(scroll, full) == Verdict::Castable, "scroll cast: the last vellum frees its slot for the scroll");
    full.items[ARMOR_VELLUM] = 2;
    full.capacity = full.SlotsUsed();
    Check(Check(scroll, full) == Verdict::BagsFull, "scroll cast: no slot for the scroll while vellum and dust stay");
    bags.categoriesHeld.clear();
    Check(Check(scroll, bags) == Verdict::NoTool, "scroll cast: the rod is needed as for the gear row");
}
// Economy EC60: the four answers, the cooling fire and the world search only when it can decide
void CheckStationChoice()
{
    constexpr float SEARCH = 20.0f;
    constexpr float REACH = 60.0f;
    constexpr float NONE = -1.0f;
    int searches = 0;
    auto const choose = [&searches](float spawnedYards, bool burns, OwnFire own)
    {
        auto const burning = [&searches, burns]
        {
            ++searches;
            return burns;
        };
        return ChooseStation(spawnedYards, burning, own, SEARCH, REACH);
    };
    for (OwnFire own : {OwnFire::None, OwnFire::Cooling, OwnFire::Ready})
        Check(choose(SEARCH, true, own) == StationChoice::Spawned,
              "station: a spawned station within the search comes first");
    Check(searches == 0, "station: no world search beside a spawned station");
    for (OwnFire own : {OwnFire::None, OwnFire::Cooling, OwnFire::Ready})
        Check(choose(NONE, true, own) == StationChoice::Burning &&
                  choose(SEARCH + 1.0f, true, own) == StationChoice::Burning,
              "station: a burning fire serves whoever lit it, and none is lit beside it");
    Check(choose(NONE, false, OwnFire::Ready) == StationChoice::Own &&
              choose(SEARCH + 1.0f, false, OwnFire::Ready) == StationChoice::Own,
          "station: no fire this close, the ready spell lights one");
    Check(choose(NONE, false, OwnFire::Cooling) == StationChoice::None,
          "station: the spell cools and no fire burns: none");
    Check(choose(REACH, false, OwnFire::Cooling) == StationChoice::Spawned &&
              choose(REACH, false, OwnFire::None) == StationChoice::Spawned,
          "station: without a fire to light, a spawned station in the stop's reach serves");
    Check(choose(REACH + 1.0f, false, OwnFire::None) == StationChoice::None &&
              choose(REACH + 1.0f, false, OwnFire::Cooling) == StationChoice::None &&
              choose(NONE, false, OwnFire::None) == StationChoice::None,
          "station: nothing in reach: none");
}

// Economy 3 EF2 (EF.4): what a town run left over: the reagents of the casts it did not make stay, a lot's rest goes
void CheckKeptRun()
{
    using WorldTravel::CastsUnmade;
    using WorldTravel::CraftKept;
    using WorldTravel::KeptRun;
    constexpr std::uint32_t PLANNED = 9;
    constexpr std::uint32_t PER_CAST = 2;
    constexpr std::uint32_t LOT = 20;
    constexpr std::uint32_t YOUNG = 10;
    constexpr std::uint32_t GREY = 50;
    std::uint32_t skill = YOUNG;
    auto const teaches = [&skill](std::uint32_t) { return skill < GREY; };
    auto const claims = [](CraftKept const& kept) { return WorldTravel::RunUnits(kept.Casts, PER_CAST); };

    CraftKept const cut = KeptRun({}, {BRACERS_SPELL, CastsUnmade(PLANNED, 2, YOUNG, GREY)}, teaches);
    Check(cut.Recipe == BRACERS_SPELL && claims(cut) == 14, "kept run: cut after 2 of 9 casts, 7 casts' units stay");
    Check(claims(KeptRun(cut, {}, teaches)) == 14 && claims(KeptRun(cut, {SMELT_COPPER, 0}, teaches)) == 14,
          "kept run: a trip without a run and another recipe's finished run leave it");
    CraftKept const done{BRACERS_SPELL, CastsUnmade(PLANNED, PLANNED, YOUNG, GREY)};
    Check(LOT - claims(done) == LOT && !KeptRun({}, done, teaches).Casts,
          "kept run: a finished run's lot remainder is for sale");
    Check(!CastsUnmade(PLANNED, PLANNED + 1, YOUNG, GREY), "kept run: more casts than planned leave none");
    skill = GREY;
    Check(!CastsUnmade(PLANNED, 2, GREY, GREY) && !KeptRun(cut, {}, teaches).Casts &&
              !KeptRun({}, {BRACERS_SPELL, 7}, teaches).Casts,
          "kept run: a recipe that turned grey holds nothing");
}
}  // namespace

int main(int argc, char** argv)
{
    CheckCauses();
    CheckCounts();
    CheckOrder();
    CheckFailedRecord();
    CheckGreenMark();
    CheckEnchantTarget();
    CheckScrollCast();
    CheckStationChoice();
    CheckKeptRun();
    Search(argc > 1 ? argv[1] : ".");
    std::cout << "CRAFT rules selftest: " << passed + failed << " checks, " << failed << " failed ("
              << (failed ? "FAIL" : "PASS") << ")\n";
    return failed ? 1 : 0;
}
