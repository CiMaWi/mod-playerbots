/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the reference value (src/Ai/World/Rpg/AuctionRules.h, auction house plan WA2a, AH14a): planted
// cases on a hand index (a vendor-stocked reagent, a node ore and herb at the shape, a bar made from the ore with the
// mark-up, a recipe of two, a drop valued by the shape, a poor item at its sell price, a bind-on-pickup item left out
// and still an input, a recipe cycle that ends, a chain past the depth bound, gathered goods a recipe also makes at the
// lower of the two (AH.41), the dump round trip); a seeded search
// over random item sets and recipe worlds for the invariants, each
// with a negative control (a broken variant of the rule the invariant must catch in the same run); and the table of
// the dumped real data (tests/fixtures/auction-reference-inputs.txt with tests/fixtures/recipe-index-dump.txt), printed
// as markdown for the user. Exit code 1 on a failed check.
// WA2b (AuctionPricing.h): the economy reference's auction cases as fixed values, planted asks and purchases, a
// seeded search over markets and bots for ten invariants with their controls, and the printed decisions.
// Economy 2 ED2a: dust and essences worth their asks (Market::View::YieldProceedsOf) and a green bought for them
// (GreenBuyRules.h DecideForAsks): one case a reason, then random asks against the greens' worth counted apart.
// Economy EC55a (CraftedUses.h Pieces, CraftedAsks.h): the bags and gear of the dumped recipes, and with
// `<exe> <repo> --asks <worn.tsv> <items.tsv>` what a pool of bots would ask for, as markdown (PrintAsks).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionImperfect.h"
#include "AuctionMemory.h"
#include "AuctionPricing.h"
#include "AuctionRules.h"
#include "AuctionSeller.h"
#include "CraftLineTypes.h"
#include "CraftedAsks.h"
#include "GearWorthRules.h"
#include "GreenBuyRules.h"
#include "MarketRules.h"
#include "ProfessionRules.h"
#include "RecipeIndex.h"
#include "RecipeTerms.h"
#include "StrengthRules.h"
#include "TraitRules.h"

using namespace AuctionRules;
using Recipes::DropKind;
using Recipes::DropRow;
using Recipes::ItemCount;
using Recipes::NodeRow;
using Recipes::Process;
using Recipes::ProcessKind;
using Recipes::Recipe;
using Recipes::RecipeIndex;
using Recipes::VendorRow;
using Skill = ProfessionRules::Skill;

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

bool Near(double a, double b) { return std::abs(a - b) <= 1e-6 * std::max(1.0, std::abs(b)); }

std::uint16_t Id(Skill skill) { return static_cast<std::uint16_t>(skill); }

Recipe MakeRecipe(Skill skill, std::uint32_t spell, std::uint32_t product, std::vector<ItemCount> reagents,
                  std::uint32_t castMs, std::uint32_t productCount = 1, std::uint32_t minRank = 1)
{
    Recipe recipe;
    recipe.skill = Id(skill);
    recipe.spell = spell;
    recipe.minRank = minRank;
    recipe.effect = Recipes::Effect::Make;
    recipe.product = product;
    recipe.productCount = productCount;
    recipe.castMs = castMs;
    recipe.reagents = std::move(reagents);
    return recipe;
}

ItemInput Item(std::uint32_t id, std::uint32_t quality, std::uint32_t itemLevel, std::uint32_t buy, std::uint32_t sell,
               std::uint32_t buyCount = 1, bool stocked = false)
{
    ItemInput item;
    item.id = id;
    item.name = "item " + std::to_string(id);
    item.classId = 7;
    item.quality = quality;
    item.itemLevel = itemLevel;
    item.buyPrice = buy;
    item.sellPrice = sell;
    item.buyCount = buyCount;
    item.vendorStocked = stocked;
    return item;
}

// ---- the rule with one step broken: the negative controls ----
enum class Fault
{
    None,
    NoClamp,          // invariant 1
    NoCap,            // invariant 2
    CastTime,         // invariant 3: a cast's minutes at an earning rate put back into a made item
    NoMarkup,         // invariant 3: the mark-up left out
    FirstRowWins,     // invariant 4: the first row of an id in input order wins
    PerItemConstant,  // invariant 5: a value that depends on the item's place in the set
    InvertedLevel,    // invariant 6: the level multiplier inverted
    GatheredTime,     // invariant 7: a node good valued by its gathering minutes at an earning rate
    RecipeFirst,      // invariant 8: a gathered good a recipe makes at its recipe value (as built at 4c9ce385)
    ShapeFirst        // invariant 8: a gathered good a recipe makes always at its shape
};

constexpr double TIME_COPPER_PER_MINUTE = 100.0;      // what a minute cost under the old rule (its second band)
constexpr double WALK_YARDS_PER_MINUTE = 7.0 * 60.0;  // the old cost rule's walk between nodes
constexpr double GATHER_MINUTES = 0.25;               // and its minutes at a node

// The gathering minutes of a unit at its cheapest node, as the old cost rule counted them; negative: no node
double GatherMinutes(RecipeIndex const& index, std::uint32_t item)
{
    double best = -1.0;
    for (std::size_t const at : index.NodesOf(item))
    {
        NodeRow const& node = index.Nodes()[at];
        if (!node.nodes || node.perNode <= 0.0)
            continue;
        double const minutes = (node.spacing / WALK_YARDS_PER_MINUTE + GATHER_MINUTES) / node.perNode;
        best = best < 0.0 ? minutes : std::min(best, minutes);
    }
    return best;
}

// One item's steps (Decide) with a fault: the made value (NO_RECIPE: none), the lower of it and the shape for a
// gathered good, the cap, the shape, the floor
Pick DecideVariant(ItemInput const& item, double made, RecipeIndex const& index, Fault fault, bool gathered = false)
{
    Pick pick = made >= 0.0 ? Pick{made, Basis::Made, true} : Pick{};
    if (gathered && pick.sourced && fault != Fault::RecipeFirst &&
        (fault == Fault::ShapeFirst || ShapeUnder(item, made)))
        pick = Shaped(item);
    if (fault == Fault::GatheredTime && made < 0.0)
        if (double const minutes = GatherMinutes(index, item.id); minutes >= 0.0)
            pick = {minutes * TIME_COPPER_PER_MINUTE, Basis::Shaped, true};
    if (fault != Fault::NoCap)
        pick = Cap(item, pick);
    if (!pick.sourced)
    {
        pick = Shaped(item);
        if (fault == Fault::InvertedLevel && pick.basis == Basis::Shaped)
            pick.copper /= LevelMultiplier(item.itemLevel) * LevelMultiplier(item.itemLevel);
    }
    if (fault != Fault::NoClamp)
        pick = Clamp(item, pick);
    return pick;
}

// The rule's recursion (Valuer) with a fault: one query per item, its memo of (item, depth), the same bounds
struct VariantQuery
{
    std::vector<ItemInput> const& items;
    RecipeIndex const& index;
    RecipeCycles const& cycles;
    Fault fault;
    std::map<std::pair<std::uint32_t, std::uint32_t>, Value> memo{};
    std::size_t work{0};
    bool overWork{false};

    [[nodiscard]] ItemInput const* Template(std::uint32_t id) const
    {
        auto const it = std::lower_bound(items.begin(), items.end(), id,
                                         [](ItemInput const& row, std::uint32_t key) { return row.id < key; });
        return it != items.end() && it->id == id ? &*it : nullptr;
    }

    Value At(ItemInput const& item, std::uint32_t depth)
    {
        auto const key = std::make_pair(item.id, depth);
        if (auto const found = memo.find(key); found != memo.end())
            return found->second;
        if (++work > Materials::MAX_WORK)
        {
            overWork = true;
            return {DecideVariant(item, NO_RECIPE, index, fault), true};
        }
        Value value;
        double made = NO_RECIPE;
        std::vector<std::size_t> const& recipes = index.MadeBy(item.id);
        if (!recipes.empty() && !depth)
            value.cut = true;
        else
            for (std::size_t const at : recipes)
            {
                Recipe const& recipe = index.Recipes()[at];
                bool priced = !recipe.reagents.empty();
                double inputs = 0.0;
                for (ItemCount const& reagent : recipe.reagents)
                {
                    ItemInput const* input = Template(reagent.item);
                    double copper = 0.0;
                    if (input && cycles.Together(item.id, reagent.item))
                        copper = DecideVariant(*input, NO_RECIPE, index, fault).copper;
                    else if (input)
                    {
                        Value const below = At(*input, depth - 1);
                        value.cut = value.cut || below.cut;
                        copper = below.pick.copper;
                    }
                    priced = priced && copper > 0.0;
                    inputs += copper * reagent.count;
                }
                if (!priced)
                    continue;
                if (fault == Fault::CastTime)
                    inputs += Materials::CastMinutes(static_cast<float>(recipe.castMs)) * TIME_COPPER_PER_MINUTE;
                double const each = inputs / std::max<std::uint32_t>(recipe.productCount, 1) *
                                    (fault == Fault::NoMarkup ? 1.0 : 1.0 + MARKUP_TYPICAL);
                made = made < 0.0 ? each : std::min(made, each);
            }
        bool const gathered = made >= 0.0 && (SourcesOf(index, item.id) & SOURCE_GATHERED);
        value.pick = DecideVariant(item, made, index, fault, gathered);
        memo[key] = value;
        return value;
    }
};

Table BuildVariant(std::vector<ItemInput> inputs, RecipeIndex const& index, Fault fault)
{
    if (fault == Fault::FirstRowWins)
    {
        std::vector<ItemInput> first;
        for (ItemInput const& item : inputs)
            if (std::none_of(first.begin(), first.end(), [&item](ItemInput const& f) { return f.id == item.id; }))
                first.push_back(item);
        std::stable_sort(first.begin(), first.end(),
                         [](ItemInput const& a, ItemInput const& b) { return a.id < b.id; });
        return Build(std::move(first), index);
    }
    Deduplicate(inputs);
    RecipeCycles const cycles(index);
    Table table;
    for (ItemInput const& item : inputs)
    {
        if (LeftOutOf(item) != LeftOut::None)
            continue;
        VariantQuery query{inputs, index, cycles, fault};
        Value value = query.At(item, Materials::MAX_DEPTH);
        if (query.overWork)
            value = {DecideVariant(item, NO_RECIPE, index, fault), true};
        ItemReference reference = Reference(item, value.pick, SourcesOf(index, item.id));
        if (!reference.copper)
            continue;
        if (fault == Fault::PerItemConstant)
            reference.copper += table.rows.size() + 1;
        table.rows.push_back(reference);
    }
    table.inputs = std::move(inputs);
    return table;
}

bool SameRow(ItemReference const& a, ItemReference const& b)
{
    return a.id == b.id && a.copper == b.copper && a.basis == b.basis && a.sources == b.sources;
}

bool SameTable(Table const& a, Table const& b)
{
    return a.rows.size() == b.rows.size() && std::equal(a.rows.begin(), a.rows.end(), b.rows.begin(), SameRow);
}

// ---- planted cases ----
constexpr std::uint32_t ORE = 2770;
constexpr std::uint32_t BAR = 2840;
constexpr std::uint32_t THREAD = 2320;
constexpr std::uint32_t HERB = 2447;
constexpr std::uint32_t HERB_NODE = 785;
constexpr std::uint32_t LINEN = 2589;
constexpr std::uint32_t DROP = 9001;
constexpr std::uint32_t POOR = 9002;
constexpr std::uint32_t BOP = 9003;
constexpr std::uint32_t NOTHING = 9004;
constexpr std::uint32_t PAIR = 9005;      // two from one bar
constexpr std::uint32_t MADE_BOP = 9006;  // made from the bind-on-pickup item
constexpr std::uint32_t GHOST = 9007;     // made from an item with no template
constexpr std::uint32_t NO_TEMPLATE = 9999;
constexpr std::uint32_t CYCLE_A = 90001;
constexpr std::uint32_t CYCLE_B = 90002;
constexpr std::uint32_t CHAIN = 91000;  // CHAIN + k is made from CHAIN + k - 1
constexpr std::uint32_t CHAIN_LENGTH = Materials::MAX_DEPTH + 3;
constexpr std::uint32_t ZONE = 12;
constexpr std::uint32_t LIGHT_HIDE = 93001;   // skinned
constexpr std::uint32_t MEDIUM_HIDE = 93002;  // skinned, and made from four light hides
constexpr std::uint32_t SHARD = 93003;        // a disenchant's yield, and made from drops more cheaply
constexpr std::uint32_t POTION = 93004;       // a corpse drop, and made from a herb
constexpr std::uint32_t HIDE_CONVERSION = 4;
constexpr std::uint32_t SHARD_DROPS = 10;

RecipeIndex HandIndex()
{
    std::vector<Recipe> recipes = {
        MakeRecipe(Skill::Mining, 2657, BAR, {{ORE, 1}}, 0),
        MakeRecipe(Skill::Blacksmithing, 90011, CYCLE_A, {{CYCLE_B, 1}}, 0),
        MakeRecipe(Skill::Blacksmithing, 90012, CYCLE_B, {{CYCLE_A, 1}}, 0),
        MakeRecipe(Skill::Blacksmithing, 90013, PAIR, {{BAR, 1}}, 0, 2),
        MakeRecipe(Skill::Blacksmithing, 90014, MADE_BOP, {{BOP, 1}}, 0),
        MakeRecipe(Skill::Blacksmithing, 90015, GHOST, {{NO_TEMPLATE, 1}}, 0),
        MakeRecipe(Skill::Leatherworking, 90016, MEDIUM_HIDE, {{LIGHT_HIDE, HIDE_CONVERSION}}, 0),
        MakeRecipe(Skill::Enchanting, 90017, SHARD, {{DROP, SHARD_DROPS}}, 0),
        MakeRecipe(Skill::Alchemy, 90018, POTION, {{HERB_NODE, 1}}, 0),
    };
    Process disenchant;
    disenchant.source = DROP;
    disenchant.yields = {{SHARD, 1.0}};
    std::vector<DropRow> drops(3);
    drops[0].kind = DropKind::Skin;
    drops[0].item = LIGHT_HIDE;
    drops[1].kind = DropKind::Skin;
    drops[1].item = MEDIUM_HIDE;
    drops[2].kind = DropKind::Corpse;
    drops[2].item = POTION;
    // The herbs' vendors are not in the index (it lists the vendors of recipe materials): the table's own cap decides
    std::vector<VendorRow> vendors = {{THREAD, 50, 5, 3, 0}};
    std::vector<NodeRow> nodes = {
        {ZONE, Id(Skill::Mining), 150, 1731, 40, 70.0f, ORE, 2.0},
        {ZONE, Id(Skill::Herbalism), 1, 1617, 30, 80.0f, HERB, 1.5},
        {ZONE, Id(Skill::Herbalism), 50, 1618, 30, 80.0f, HERB_NODE, 1.5},
    };
    return RecipeIndex::FromRecords(std::move(recipes), {}, {disenchant}, {}, std::move(vendors), std::move(nodes),
                                    std::move(drops));
}

std::vector<ItemInput> HandInputs()
{
    ItemInput bop = Item(BOP, 3, 60, 40000, 10000);
    bop.bonding = BIND_ON_PICKUP;
    return {Item(ORE, 1, 10, 20, 5),         Item(BAR, 1, 10, 40, 10),          Item(THREAD, 1, 5, 50, 2, 5, true),
            Item(HERB, 1, 5, 5, 1, 1, true), Item(HERB_NODE, 1, 10, 20, 1),     Item(LINEN, 1, 5, 40, 10),
            Item(DROP, 2, 30, 1000, 250),    Item(POOR, 0, 20, 28, 7),          bop,
            Item(NOTHING, 1, 5, 0, 0),       Item(CYCLE_A, 1, 5, 0, 3),         Item(CYCLE_B, 1, 5, 0, 3),
            Item(PAIR, 1, 15, 10, 2),        Item(MADE_BOP, 3, 60, 0, 100),     Item(GHOST, 1, 5, 40, 10),
            Item(LIGHT_HIDE, 1, 10, 60, 15), Item(MEDIUM_HIDE, 1, 20, 100, 25), Item(SHARD, 3, 50, 0, 5000),
            Item(POTION, 1, 5, 20, 5)};
}

ItemInput HandItem(std::uint32_t id)
{
    for (ItemInput const& item : HandInputs())
        if (item.id == id)
            return item;
    return {};
}

double ShapeOf(std::uint32_t id) { return Shaped(HandItem(id)).copper; }

void CheckHand()
{
    Check(Near(MARKUP_TYPICAL, 0.4), "the typical mark-up: the middle of the crafter's range, 40 %");
    RecipeIndex const index = HandIndex();
    Table const table = Build(HandInputs(), index);

    ItemReference const* thread = table.Find(THREAD);
    Check(thread && thread->copper == 10 && thread->basis == Basis::VendorCap,
          "a vendor-stocked reagent is worth its vendor price per unit");
    ItemReference const* herb = table.Find(HERB);
    Check(herb && herb->copper == 5 && herb->basis == Basis::VendorCap && (herb->sources & SOURCE_NODES),
          "a node herb a vendor also sells: the vendor price");
    ItemReference const* herbNode = table.Find(HERB_NODE);
    Check(herbNode && herbNode->basis == Basis::Shaped && herbNode->copper == Round(ShapeOf(HERB_NODE)) &&
              herbNode->copper > HandItem(HERB_NODE).sellPrice,
          "a node herb: the shape, above its sell price; no time counted");
    ItemReference const* ore = table.Find(ORE);
    Check(ore && ore->basis == Basis::Shaped && ore->copper == Round(ShapeOf(ORE)) && (ore->sources & SOURCE_NODES),
          "an ore needing skill 150: the shape, whatever the skill");
    double const bar = ShapeOf(ORE) * 1.4;
    ItemReference const* barRow = table.Find(BAR);
    Check(barRow && barRow->basis == Basis::Made && barRow->copper == Round(bar),
          "a bar: the ore's value times 1.4, no cast term");
    ItemReference const* pair = table.Find(PAIR);
    Check(pair && pair->basis == Basis::Made && pair->copper == Round(bar * 1.4 / 2.0),
          "a recipe that yields two: the inputs over the yield, times 1.4");

    ItemReference const* drop = table.Find(DROP);
    Check(drop && drop->basis == Basis::Shaped &&
              drop->copper == Round(1000.0 * LevelMultiplier(30) * QualityMultiplier(2)),
          "a drop: the vendor price scaled by quality and item level");
    ItemInput blue = HandItem(DROP);
    blue.quality = 3;
    ItemInput higher = HandItem(DROP);
    higher.itemLevel = 60;
    Check(Decide(blue, NO_RECIPE).copper > drop->copper && Decide(higher, NO_RECIPE).copper > drop->copper,
          "a drop: a better quality and a higher level are worth more");
    Check(Near(LevelMultiplier(0), 0.5 + std::exp(0.1 / 60.0) / 2.0) && QualityMultiplier(1) < QualityMultiplier(2) &&
              QualityMultiplier(2) < QualityMultiplier(3) && QualityMultiplier(3) < QualityMultiplier(4),
          "the shapes: cmangos's level curve, the rarity multiplier rising with quality");

    ItemReference const* poor = table.Find(POOR);
    Check(poor && poor->copper == 7 && poor->basis == Basis::Floor, "a poor item: its sell price");
    ItemReference const* linen = table.Find(LINEN);
    Check(linen && linen->basis == Basis::Shaped && linen->copper == Round(ShapeOf(LINEN)),
          "a trade good with no source in the index: shaped from its buy price");

    Check(!table.Find(BOP) && table.counts.leftOut[static_cast<std::size_t>(LeftOut::BindOnPickup)] == 1,
          "a bind-on-pickup item is left out and counted");
    ItemReference const* madeBop = table.Find(MADE_BOP);
    Check(madeBop && madeBop->basis == Basis::Made && madeBop->copper == Round(ShapeOf(BOP) * 1.4),
          "an input the filter leaves out still counts at the value of its template");
    ItemReference const* ghost = table.Find(GHOST);
    Check(ghost && ghost->basis == Basis::Shaped && ghost->copper == Round(ShapeOf(GHOST)),
          "an input with no template blocks its recipe: the product takes the shape");
    Check(!table.Find(NOTHING) && table.counts.leftOut[static_cast<std::size_t>(LeftOut::NoValue)] == 1,
          "no source and no price: left out and counted");

    // A cycle ends: each item takes the other at its value without a recipe (the shape), with the mark-up
    ItemReference const* cycleA = table.Find(CYCLE_A);
    ItemReference const* cycleB = table.Find(CYCLE_B);
    Check(cycleA && cycleB && cycleA->basis == Basis::Made && cycleA->copper == Round(ShapeOf(CYCLE_B) * 1.4) &&
              cycleB->basis == Basis::Made && cycleB->copper == Round(ShapeOf(CYCLE_A) * 1.4) &&
              table.counts.bound == 0,
          "a recipe cycle ends: each item of it made from the other at its shape, nothing cut");
    // AH.41: a gathered good a recipe also makes takes the lower of its shape and its recipe value; a corpse drop is
    // no gathered source
    ItemReference const* medium = table.Find(MEDIUM_HIDE);
    Check(medium && (medium->sources & SOURCE_SKIN) && medium->basis == Basis::Shaped &&
              medium->copper == Round(ShapeOf(MEDIUM_HIDE)) &&
              ShapeOf(MEDIUM_HIDE) < ShapeOf(LIGHT_HIDE) * HIDE_CONVERSION * 1.4,
          "a skinned leather with a conversion from a cheaper leather takes its shape");
    ItemReference const* shard = table.Find(SHARD);
    double const shardMade = ShapeOf(DROP) * SHARD_DROPS * 1.4;
    Check(shard && (shard->sources & SOURCE_PROCESS) && shard->basis == Basis::Made &&
              shard->copper == Round(shardMade) && shardMade < ShapeOf(SHARD),
          "a yielded shard whose recipe is cheaper takes the recipe");
    ItemReference const* potion = table.Find(POTION);
    double const potionMade = ShapeOf(HERB_NODE) * 1.4;
    Check(potion && !(potion->sources & SOURCE_GATHERED) && potion->basis == Basis::Made &&
              potion->copper == Round(potionMade) && ShapeOf(POTION) < potionMade,
          "a potion with a corpse drop stays made above its shape");
    Check(table.counts.gatheredMade == 2 && table.counts.gatheredAtShape == 1,
          "the gathered goods a recipe also makes counted, one at its shape");

    Check(table.rows.size() + table.counts.LeftOutTotal() == HandInputs().size() && table.counts.Of(Basis::Made) == 7 &&
              table.counts.Of(Basis::VendorCap) == 2 && table.counts.Of(Basis::Shaped) == 7 &&
              table.counts.Of(Basis::Floor) == 1,
          "the counts add up to the items read");

    // A chain longer than the depth bound: its top items are cut (counted), the cut item at its shape
    std::vector<Recipe> chainRecipes;
    std::vector<ItemInput> chainItems;
    for (std::uint32_t k = 0; k < CHAIN_LENGTH; ++k)
    {
        chainItems.push_back(Item(CHAIN + k, 1, 5, 40, 10));
        if (k)
            chainRecipes.push_back(MakeRecipe(Skill::Blacksmithing, 92000 + k, CHAIN + k, {{CHAIN + k - 1, 1}}, 0));
    }
    Table const chain = Build(chainItems, RecipeIndex::FromRecords(std::move(chainRecipes), {}, {}, {}, {}, {}));
    ItemReference const* top = chain.Find(CHAIN + CHAIN_LENGTH - 1);
    double const shape = Shaped(chainItems.front()).copper;
    Check(chain.counts.bound == CHAIN_LENGTH - 1 - Materials::MAX_DEPTH && top && top->basis == Basis::Made &&
              top->copper == Round(shape * std::pow(1.4, Materials::MAX_DEPTH)),
          "a chain past the depth bound: the items above it cut and counted, the cut item at its shape");

    // The dump round trip, a malformed line refused
    std::string const text = DumpInputs(table.inputs, "core0");
    std::vector<ItemInput> back;
    std::string core;
    std::string error;
    Check(ParseInputs(text, back, core, error) && core == "core0" && back.size() == table.inputs.size() &&
              std::equal(back.begin(), back.end(), table.inputs.begin(),
                         [](ItemInput const& a, ItemInput const& b) { return a.Key() == b.Key(); }) &&
              DumpInputs(back, core) == text,
          "the inputs survive the dump: " + error);
    std::string broken = text;
    broken.replace(broken.find("\nI\t") + 3, 1, "x");
    Check(!ParseInputs(broken, back, core, error), "a malformed dump line is refused");

    // The command's line
    std::string const line = Line(*thread, *table.Input(THREAD));
    Check(line == "AUCTION ref 2320 item 2320: 10 (10c) basis vendor | vendor sell 2 buy 50 per 5 stocked",
          "the command's line: " + line);
    Check(Money(1234567) == "123g 45s 67c" && Money(99) == "99c" && Money(10000) == "1g 0s 0c", "money as g s c");
}

// ---- the search ----
constexpr std::uint32_t WORLD_ITEMS = 12;
constexpr std::uint32_t LONE_ITEMS = 1000;  // ids above every index source: valued by the shape
constexpr std::uint32_t SEEDS[] = {20261125, 7, 424242};
constexpr int WORLDS_PER_SEED = 400;

struct World
{
    std::vector<Recipe> recipes;
    std::vector<Process> processes;
    std::vector<VendorRow> vendors;
    std::vector<NodeRow> nodes;
    std::vector<DropRow> drops;
    std::vector<ItemInput> inputs;

    [[nodiscard]] RecipeIndex Index() const
    {
        return RecipeIndex::FromRecords(recipes, {}, processes, {}, vendors, nodes, drops);
    }
};

World RandomWorld(std::mt19937& rng)
{
    auto pick = [&](int percent) { return static_cast<int>(rng() % 100) < percent; };
    auto range = [&](std::uint32_t low, std::uint32_t high)
    { return static_cast<std::uint32_t>(low + rng() % (high - low + 1)); };
    auto real = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(rng); };
    World world;
    std::uint32_t entry = 1;
    for (std::uint32_t item = 1; item <= WORLD_ITEMS + 4; ++item)
    {
        std::uint32_t const id = item <= WORLD_ITEMS ? item : LONE_ITEMS + item;
        ItemInput input;
        input.id = id;
        input.name = "w" + std::to_string(id);
        input.classId = range(0, 9);
        input.quality = range(0, 5);
        input.itemLevel = range(1, 250);
        input.requiredLevel = range(0, 80);
        input.bonding = pick(10) ? BIND_ON_PICKUP : range(0, 3) == 1 ? 1 + range(1, 2) : 0;
        input.buyCount = range(1, 5);
        input.buyPrice = pick(20) ? 0 : range(1, 100000);
        input.sellPrice = pick(10) ? 0 : range(0, input.buyPrice / 2 + 50);
        if (id <= WORLD_ITEMS && pick(40))
        {
            std::uint32_t const stocked = pick(60) ? range(1, 3) : 0u;
            world.vendors.push_back(
                {id, input.buyPrice ? input.buyPrice : range(1, 500), input.buyCount, stocked, range(0, 2)});
            input.buyPrice = world.vendors.back().buyCopper;
            input.vendorStocked = stocked > 0;
        }
        if (id > WORLD_ITEMS && input.buyPrice && pick(40))
            input.vendorStocked = true;  // a vendor item no recipe uses: only the table's cap knows it
        if (id <= WORLD_ITEMS && pick(30))
            for (std::uint32_t row = range(1, 2); row; --row)
                world.nodes.push_back({range(1, 3), Id(pick(50) ? Skill::Mining : Skill::Herbalism), range(0, 450),
                                       entry++, range(0, 50), static_cast<float>(real(10.0, 200.0)), id,
                                       pick(10) ? 0.0 : real(0.2, 3.0)});
        if (id <= WORLD_ITEMS && pick(25))  // a skin (a gathered source) or a corpse drop (none)
        {
            DropRow drop;
            drop.zone = range(1, 3);
            drop.kind = pick(50) ? DropKind::Skin : DropKind::Corpse;
            drop.entry = entry++;
            drop.item = id;
            world.drops.push_back(drop);
        }
        world.inputs.push_back(input);
        if (pick(5))  // a second row of the same id with other prices: the order of the rows must not decide
        {
            ItemInput twin = input;
            twin.sellPrice = input.sellPrice + range(1, 500);
            twin.buyPrice = input.buyPrice + range(1, 500);
            twin.vendorStocked = false;
            world.inputs.push_back(twin);
        }
    }
    for (std::uint32_t spell = 1000 + range(0, 14); spell > 1000; --spell)
    {
        std::vector<ItemCount> reagents;
        for (std::uint32_t n = range(0, 3); n; --n)
            reagents.push_back({range(1, WORLD_ITEMS), range(1, 4)});
        world.recipes.push_back(MakeRecipe(pick(50) ? Skill::Blacksmithing : Skill::Inscription, spell,
                                           range(1, WORLD_ITEMS), std::move(reagents), range(0, 6000), range(1, 3),
                                           range(0, 450)));
    }
    for (std::uint32_t n = range(0, 3); n; --n)
    {
        Process process;
        process.kind = pick(20) ? ProcessKind::Disenchant : pick(50) ? ProcessKind::Prospect : ProcessKind::Mill;
        process.source = range(1, WORLD_ITEMS);
        process.skill = Id(Skill::Jewelcrafting);
        process.rank = range(0, 450);
        process.consumed = Recipes::PROSPECT_MILL_COUNT;
        for (std::uint32_t y = range(1, 2); y; --y)
            process.yields.push_back({range(1, WORLD_ITEMS), real(0.1, 3.0)});
        if (process.kind == ProcessKind::Disenchant)
            process.saleCopper = range(0, 2000);
        world.processes.push_back(process);
    }
    return world;
}

// A counterexample count per invariant, for the rule and for its control (invariant 3 has two)
struct Tally
{
    int belowSell{0};
    int aboveVendor{0};
    int offInputs{0};
    int offInputsMarkup{0};
    int orderDepends{0};
    int otherChanged{0};
    int shapeFalls{0};
    int notAbove{0};
    int lowerOff{0};    // invariant 8; its controls: the recipe first
    int shapeFirst{0};  // and the shape first
};

// Invariant 8's rows: gathered goods a recipe prices (held), those whose shape is the lower (shape), those off (off)
struct LowerSeen
{
    int held{0};
    int shape{0};
    int off{0};
};

int BelowSell(Table const& table)
{
    int n = 0;
    for (ItemReference const& row : table.rows)
        if (row.copper < table.Input(row.id)->sellPrice)
            ++n;
    return n;
}

int AboveVendor(Table const& table)
{
    int n = 0;
    for (ItemReference const& row : table.rows)
    {
        ItemInput const& item = *table.Input(row.id);
        double const vendor = VendorPrice(item);
        if (vendor > 0.0 && static_cast<double>(row.copper) > std::max(vendor, double(item.sellPrice)) + 0.5)
            ++n;
    }
    return n;
}

// Whether an item's recipe chain reaches another item
bool Reaches(RecipeIndex const& index, std::uint32_t item, std::uint32_t target)
{
    std::vector<std::uint32_t> open = {item};
    std::vector<std::uint32_t> seen = {item};
    while (!open.empty())
    {
        std::uint32_t const at = open.back();
        open.pop_back();
        for (std::size_t const r : index.MadeBy(at))
            for (ItemCount const& reagent : index.Recipes()[r].reagents)
            {
                if (reagent.item == target)
                    return true;
                if (std::find(seen.begin(), seen.end(), reagent.item) == seen.end())
                {
                    seen.push_back(reagent.item);
                    open.push_back(reagent.item);
                }
            }
    }
    return false;
}

// 3. A made item, computed apart: its cheapest recipe's inputs at their references (their rows; an input without a
// row from its template by the same sum) by count over the yield, times 1 + the typical mark-up, then the cap, the
// shape and the floor; an input whose chain reaches back to the item (found here by a walk, not the rule's cycles)
// at its value without a recipe. The rows' rounding is carried along as a slack (half a copper a row, through the
// sums). An item the bounds cut (the rule's own flag) is counted apart (apart)
struct Expected
{
    double copper{0.0};
    double slack{0.0};
};

// 8. A good that a node, a skin (a drop row of kind Skin) or a yield gives, found here from the index's rows, and that
// a recipe prices: the lower of its shape (where above 0) and its recipe value, then the cap and the floor; within the
// rounding slack of the two either counts. Its rows go to lower when given, else to the count returned
bool GatheredHere(RecipeIndex const& index, std::uint32_t id)
{
    if (!index.NodesOf(id).empty() || !index.YieldedBy(id).empty())
        return true;
    for (std::size_t const at : index.DropsOf(id))
        if (index.Drops()[at].kind == DropKind::Skin)
            return true;
    return false;
}

double LowerOf(ItemInput const& item, double made, bool gathered, double slack, bool shapeSide)
{
    double const shape = Shaped(item).copper;
    bool const atShape =
        gathered && made >= 0.0 && shape > 0.0 && (std::abs(shape - made) <= slack ? shapeSide : shape < made);
    return Decide(item, atShape ? NO_RECIPE : made).copper;
}

int OffInputs(Table const& table, RecipeIndex const& index, int* apart = nullptr, LowerSeen* lower = nullptr)
{
    Valuer const rule(table.inputs, index);
    std::map<std::uint32_t, Expected> memo;
    std::function<Expected(std::uint32_t)> made;  // copper NO_RECIPE when no recipe prices the item
    auto worth = [&](std::uint32_t id) -> Expected
    {
        if (ItemReference const* row = table.Find(id))
            return {static_cast<double>(row->copper), 0.5};
        ItemInput const* item = table.Input(id);
        if (!item)
            return {};
        Expected const recipe = made(id);
        return {LowerOf(*item, recipe.copper, GatheredHere(index, id), 0.0, false), recipe.slack};
    };
    made = [&](std::uint32_t id) -> Expected
    {
        if (auto const found = memo.find(id); found != memo.end())
            return found->second;
        Expected best{NO_RECIPE, 0.0};
        for (std::size_t const at : index.MadeBy(id))
        {
            Recipe const& recipe = index.Recipes()[at];
            Expected sum;
            bool priced = !recipe.reagents.empty();
            for (ItemCount const& reagent : recipe.reagents)
            {
                Expected input;
                if (reagent.item == id || Reaches(index, reagent.item, id))
                {
                    if (ItemInput const* item = table.Input(reagent.item))
                        input.copper = Decide(*item, NO_RECIPE).copper;
                }
                else
                    input = worth(reagent.item);
                priced = priced && input.copper > 0.0;
                sum.copper += input.copper * reagent.count;
                sum.slack += input.slack * reagent.count;
            }
            if (!priced)
                continue;
            double const scale = 1.4 / std::max<std::uint32_t>(recipe.productCount, 1);
            best.copper = best.copper < 0.0 ? sum.copper * scale : std::min(best.copper, sum.copper * scale);
            best.slack = std::max(best.slack, sum.slack * scale);
        }
        memo[id] = best;
        return best;
    };
    int n = 0;
    for (ItemReference const& row : table.rows)
    {
        if (index.MadeBy(row.id).empty())
            continue;
        if (rule.Of(row.id).cut)
        {
            if (apart)
                ++*apart;
            continue;
        }
        Expected const recipe = made(row.id);
        ItemInput const& item = *table.Input(row.id);
        bool const gathered = recipe.copper >= 0.0 && GatheredHere(index, row.id);
        double const slack = recipe.slack + 0.5;
        auto const off = [&](double expected)
        { return std::abs(static_cast<double>(row.copper) - expected) > slack + 1e-9 * expected; };
        bool const wrong = off(LowerOf(item, recipe.copper, gathered, slack, false)) &&
                           off(LowerOf(item, recipe.copper, gathered, slack, true));
        if (gathered && lower)
        {
            ++lower->held;
            lower->shape += Shaped(item).copper > 0.0 && Shaped(item).copper < recipe.copper ? 1 : 0;
            lower->off += wrong ? 1 : 0;
        }
        else if (wrong)
            ++n;
    }
    return n;
}

// 5. One item less moves no value whose recipe chain does not reach it
int OtherChanged(Table const& all, Table const& without, std::uint32_t removed, RecipeIndex const& index)
{
    int n = 0;
    for (ItemReference const& row : without.rows)
    {
        ItemReference const* before = all.Find(row.id);
        if (row.id != removed && (!before || !SameRow(*before, row)) && !Reaches(index, row.id, removed))
            ++n;
    }
    return n;
}

// 6. Raising quality or item level never lowers a lone item's value
int ShapeFalls(std::vector<ItemInput> const& inputs, RecipeIndex const& index, Fault fault)
{
    int n = 0;
    for (ItemInput const& item : inputs)
    {
        if (item.id < LONE_ITEMS || LeftOutOf(item) != LeftOut::None)
            continue;
        double const base = DecideVariant(item, NO_RECIPE, index, fault).copper;
        ItemInput better = item;
        better.quality = std::min<std::uint32_t>(item.quality + 1, 7);
        ItemInput higher = item;
        higher.itemLevel = item.itemLevel + 15;
        if (DecideVariant(better, NO_RECIPE, index, fault).copper < base ||
            DecideVariant(higher, NO_RECIPE, index, fault).copper < base)
            ++n;
    }
    return n;
}

// 7. A node good no recipe makes and no vendor stocks, not poor, whose shape lies above its sell price, is worth
// more than the sell price: no time pulls it to the floor. held: the rows where that precondition holds
int NotAbove(Table const& table, RecipeIndex const& index, int* held = nullptr)
{
    int n = 0;
    for (ItemReference const& row : table.rows)
    {
        ItemInput const& item = *table.Input(row.id);
        if (item.quality == QUALITY_POOR || item.vendorStocked || index.NodesOf(row.id).empty() ||
            !index.MadeBy(row.id).empty() || Round(Shaped(item).copper) <= item.sellPrice)
            continue;
        if (held)
            ++*held;
        if (row.copper <= item.sellPrice)
            ++n;
    }
    return n;
}

template <typename T>
void Shuffle(std::vector<T>& rows, std::mt19937& rng)
{
    std::shuffle(rows.begin(), rows.end(), rng);
}

void Search()
{
    Tally rule;
    Tally control;
    int worlds = 0;
    int madeRows = 0;
    int shapedRows = 0;
    int cutRows = 0;
    int apart = 0;    // invariant 3: made items cut by the bounds
    int held = 0;     // invariant 7: node goods its precondition holds for
    LowerSeen lower;  // invariant 8
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed);
        for (int w = 0; w < WORLDS_PER_SEED; ++w, ++worlds)
        {
            World const world = RandomWorld(rng);
            RecipeIndex const index = world.Index();
            Table const table = Build(world.inputs, index);
            madeRows += table.counts.Of(Basis::Made);
            shapedRows += table.counts.Of(Basis::Shaped);
            cutRows += table.counts.bound;

            // The harness's composition is the rule's
            Check(SameTable(table, BuildVariant(world.inputs, index, Fault::None)), "the harness's rule equals Build");

            rule.belowSell += BelowSell(table);
            control.belowSell += BelowSell(BuildVariant(world.inputs, index, Fault::NoClamp));
            rule.aboveVendor += AboveVendor(table);
            control.aboveVendor += AboveVendor(BuildVariant(world.inputs, index, Fault::NoCap));
            rule.offInputs += OffInputs(table, index, &apart, &lower);
            control.offInputs += OffInputs(BuildVariant(world.inputs, index, Fault::CastTime), index);
            control.offInputsMarkup += OffInputs(BuildVariant(world.inputs, index, Fault::NoMarkup), index);
            LowerSeen recipeFirst;
            OffInputs(BuildVariant(world.inputs, index, Fault::RecipeFirst), index, nullptr, &recipeFirst);
            control.lowerOff += recipeFirst.off;
            LowerSeen shapeFirst;
            OffInputs(BuildVariant(world.inputs, index, Fault::ShapeFirst), index, nullptr, &shapeFirst);
            control.shapeFirst += shapeFirst.off;

            // Shuffled item, recipe, process, vendor and node rows
            World shuffled = world;
            Shuffle(shuffled.inputs, rng);
            Shuffle(shuffled.recipes, rng);
            Shuffle(shuffled.processes, rng);
            Shuffle(shuffled.vendors, rng);
            Shuffle(shuffled.nodes, rng);
            Shuffle(shuffled.drops, rng);
            RecipeIndex const shuffledIndex = shuffled.Index();
            rule.orderDepends += SameTable(table, Build(shuffled.inputs, shuffledIndex)) ? 0 : 1;
            control.orderDepends += SameTable(BuildVariant(world.inputs, index, Fault::FirstRowWins),
                                              BuildVariant(shuffled.inputs, shuffledIndex, Fault::FirstRowWins))
                                        ? 0
                                        : 1;

            // One item less: no value moves whose recipe chain does not reach it
            std::vector<ItemInput> fewer = world.inputs;
            std::uint32_t const removed = fewer[rng() % fewer.size()].id;
            fewer.erase(std::remove_if(fewer.begin(), fewer.end(),
                                       [removed](ItemInput const& item) { return item.id == removed; }),
                        fewer.end());
            rule.otherChanged += OtherChanged(table, Build(fewer, index), removed, index);
            control.otherChanged += OtherChanged(BuildVariant(world.inputs, index, Fault::PerItemConstant),
                                                 BuildVariant(fewer, index, Fault::PerItemConstant), removed, index);

            rule.shapeFalls += ShapeFalls(world.inputs, index, Fault::None);
            control.shapeFalls += ShapeFalls(world.inputs, index, Fault::InvertedLevel);

            rule.notAbove += NotAbove(table, index, &held);
            control.notAbove += NotAbove(BuildVariant(world.inputs, index, Fault::GatheredTime), index);
        }
    }
    std::cout << "search: " << worlds << " worlds (" << madeRows << " made, " << shapedRows << " shaped rows, "
              << cutRows << " cut by the bounds); counterexamples (rule / control): sell " << rule.belowSell << "/"
              << control.belowSell << ", vendor " << rule.aboveVendor << "/" << control.aboveVendor << ", inputs "
              << rule.offInputs << "/" << control.offInputs << " cast, " << control.offInputsMarkup << " no mark-up (+"
              << apart << " apart: cut), order " << rule.orderDepends << "/" << control.orderDepends << ", others "
              << rule.otherChanged << "/" << control.otherChanged << ", shape " << rule.shapeFalls << "/"
              << control.shapeFalls << ", above the sell price " << rule.notAbove << "/" << control.notAbove << " (of "
              << held << " node goods), lower of shape and recipe " << lower.off << "/" << control.lowerOff
              << " recipe first, " << control.shapeFirst << " shape first (of " << lower.held
              << " gathered goods made, " << lower.shape << " with the shape under the recipe)\n";
    Check(rule.belowSell == 0, "1. never below the vendor sell price");
    Check(control.belowSell > 0, "1. control: without the clamp a value falls below the sell price (caught)");
    Check(rule.aboveVendor == 0, "2. a vendor-stocked item never above its vendor price");
    Check(control.aboveVendor > 0, "2. control: without the cap a stocked item exceeds its vendor price (caught)");
    Check(rule.offInputs == 0, "3. a made item: its inputs' references over the yield times 1.4, capped and floored");
    Check(control.offInputs > 0, "3. control: a cast's minutes at an earning rate put back (caught)");
    Check(control.offInputsMarkup > 0, "3. control: the mark-up left out (caught)");
    Check(rule.orderDepends == 0, "4. the same data in any order gives the same table");
    Check(control.orderDepends > 0, "4. control: the first row of an id winning depends on the order (caught)");
    Check(rule.otherChanged == 0, "5. one item less moves only the values whose recipe chain reaches it");
    Check(control.otherChanged > 0, "5. control: a per-item constant moves the others (caught)");
    Check(rule.shapeFalls == 0, "6. quality and item level never lower a shaped value");
    Check(control.shapeFalls > 0, "6. control: an inverted level multiplier lowers it (caught)");
    Check(held > 0 && rule.notAbove == 0, "7. a node good whose shape lies above its sell price stays above it");
    Check(control.notAbove > 0, "7. control: its gathering minutes at an earning rate pull it to the floor (caught)");
    Check(lower.shape > 0 && lower.held > lower.shape && lower.off == 0,
          "8. a gathered good a recipe also makes: the lower of its shape and its recipe value");
    Check(control.lowerOff > 0, "8. control: the recipe first, as built at 4c9ce385 (caught)");
    Check(control.shapeFirst > 0, "8. control: the shape first, a gathered good always shaped (caught)");
}

// ---- WA2b: asking and paying (AuctionPricing.h) ----
Fees const FACTION_FEES{{5, 5}, {1.0f, 1.0f, 1.0f}};
Fees const GOBLIN_FEES{{25, 15}, {1.0f, 1.0f, 1.0f}};
constexpr std::uint32_t SECONDS_12H = 12 * 3600;
constexpr std::uint32_t SECONDS_24H = 24 * 3600;
constexpr std::uint32_t SECONDS_48H = 48 * 3600;
using AuctionWords::Reason;

// The economy reference's auction cases: hub docs/economy-reference/cases/auction_vendor.json, read 2026-11-25, and
// the vendor payout of worn gear from gear_trade.json (WA3a), copied with their ids and never regenerated from the
// functions under test. Of bids_and_cancellation and two_listings only the checks a function here answers
struct CaseCheck
{
    char const* id;
    char const* name;
    std::int64_t num;
    std::int64_t den;
};

constexpr CaseCheck CASES[] = {
    {"auction_vendor.linen_posting_terms", "vendor_exit", 260, 1},
    {"auction_vendor.linen_posting_terms", "raw_12h_rational", 39, 1},
    {"auction_vendor.linen_posting_terms", "due_12h", 100, 1},
    {"auction_vendor.linen_posting_terms", "due_24h", 100, 1},
    {"auction_vendor.linen_posting_terms", "due_48h", 156, 1},
    {"auction_vendor.linen_posting_terms", "zero_sell_price_deposit_any_valid_duration", 100, 1},
    {"auction_vendor.house_selection", "template_sell_total", 975, 1},
    {"auction_vendor.house_selection", "faction_or_adopted_deposit_12h", 146, 1},
    {"auction_vendor.house_selection", "neutral_or_present_lab6_deposit_12h", 731, 1},
    {"auction_vendor.house_selection", "faction_or_adopted_cut", 99, 1},
    {"auction_vendor.house_selection", "neutral_or_present_lab6_cut", 299, 1},
    {"auction_vendor.house_selection", "difference_in_required_posting_cash", 585, 1},
    {"auction_vendor.house_selection", "faction_net_if_sold", 1900, 1},
    {"auction_vendor.house_selection", "neutral_net_if_sold", 1700, 1},
    {"auction_vendor.rate_rounding", "expiry", 6, 1},
    {"auction_vendor.rate_rounding", "base_cut", 99, 1},
    {"auction_vendor.rate_rounding", "cut_at_sensitivity_rate", 148, 1},
    {"auction_vendor.rate_rounding", "scaled_minimum", 50, 1},
    {"auction_vendor.rate_rounding", "deposit_from_selected_nominal_duration", 73, 1},
    {"auction_vendor.sale_expiry_threshold", "comparison_unit_bid", 311, 20},
    {"auction_vendor.sale_expiry_threshold", "whole_lot_cut", 15, 1},
    {"auction_vendor.sale_expiry_threshold", "immediate_post_cash", -100, 1},
    {"auction_vendor.sale_expiry_threshold", "seller_mail_after_sale", 396, 1},
    {"auction_vendor.sale_expiry_threshold", "sale_net_from_listing", 296, 1},
    {"auction_vendor.sale_expiry_threshold", "net_over_immediate_vendor_if_sold", 36, 1},
    {"auction_vendor.sale_expiry_threshold", "expiry_with_no_sale_cash", -100, 1},
    {"auction_vendor.sale_expiry_threshold", "expiry_then_vendor_total", 160, 1},
    {"auction_vendor.sale_expiry_threshold", "probability_for_parity", 25, 34},
    {"auction_vendor.sale_expiry_threshold", "conditional_mean_including_failed_exit", 262, 1},
    {"auction_vendor.sale_expiry_threshold", "conditional_premium_over_vendor", 2, 1},
    {"auction_vendor.sale_expiry_threshold", "successful_cash_delay", 3600, 1},
    {"auction_vendor.bids_and_cancellation", "starting_12h_deposit", 180, 1},
    {"auction_vendor.bids_and_cancellation", "minimum_raise", 75, 1},
    {"auction_vendor.bids_and_cancellation", "minimum_next_total", 1576, 1},
    {"auction_vendor.bids_and_cancellation", "incumbent_sample_cash_short_of_precheck", 1476, 1},
    {"auction_vendor.bids_and_cancellation", "buyout_seller_net", 1900, 1},
    {"auction_vendor.bids_and_cancellation", "minimum_raise_on_tiny_bid", 1, 1},
    {"auction_vendor.two_listings", "large_unit", 15, 1},
    {"auction_vendor.two_listings", "small_unit", 18, 1},
    {"auction_vendor.two_listings", "large_cash_short", 100, 1},
    {"auction_vendor.two_listings", "small_cash_left", 128, 1},
    {"auction_vendor.two_listings", "large_surplus", 16, 1},
    {"auction_vendor.two_listings", "large_net_if_funded_and_surplus_immediately_vendored", 92, 1},
    {"auction_vendor.two_listings", "small_net_for_need", 72, 1},
    {"auction_vendor.two_listings", "difference_with_surplus_exit", 20, 1},
    {"gear_trade.sell_boundary", "wear seven: deduction equals sell price", 6, 1},
    {"gear_trade.sell_boundary", "wear seven: paid", 0, 1},
    {"gear_trade.sell_boundary", "wear eight: deduction exceeds sell price", 7, 1},
    {"gear_trade.sell_boundary", "wear eight: strict-overrun branch paid", 1, 1},
};

AskInput Lot(std::uint32_t count, std::uint32_t sellPrice, Fees const& fees = FACTION_FEES)
{
    AskInput in;
    in.count = count;
    in.sellPrice = sellPrice;
    in.vendorPayout = static_cast<std::uint64_t>(count) * sellPrice;
    in.fees = fees;
    return in;
}

OfferInput Offer(std::uint32_t id, std::uint32_t count, std::uint32_t buyout, std::uint32_t need,
                 std::uint64_t excessUnitWorth, std::int64_t endTime)
{
    OfferInput offer;
    offer.line.id = id;
    offer.line.count = count;
    offer.line.buyout = buyout;
    offer.line.endTime = endTime;
    offer.unitsNeeded = need;
    offer.excessUnitWorth = excessUnitWorth;
    return offer;
}

// The case two_listings' lots for a need of 4 linen, the surplus worth its vendor payout
OfferInput const LARGE = Offer(1, 20, 300, 4, 13, SECONDS_12H);
OfferInput const SMALL = Offer(2, 4, 72, 4, 13, SECONDS_12H);

BuyInput Wallet(std::uint64_t ceilingPerUnit, std::uint64_t spendable)
{
    BuyInput in;
    in.ceilingPerUnit = ceilingPerUnit;
    in.spendable = spendable;
    in.ownGuid = 9;
    return in;
}

// Each case check answered by the functions under test
std::map<std::string, double> OurCaseValues()
{
    std::map<std::string, double> v;
    auto put = [&v](char const* id, char const* name, double value)
    { v[std::string("auction_vendor.") + id + "." + name] = value; };
    auto d = [](std::uint64_t copper) { return static_cast<double>(copper); };

    put("linen_posting_terms", "vendor_exit", d(SellTotal(Lot(20, 13))));
    put("linen_posting_terms", "raw_12h_rational", d(RawDeposit(FACTION_FEES, 13, 20, SECONDS_12H)));
    put("linen_posting_terms", "due_12h", d(Deposit(FACTION_FEES, 13, 20, SECONDS_12H)));
    put("linen_posting_terms", "due_24h", d(Deposit(FACTION_FEES, 13, 20, SECONDS_24H)));
    put("linen_posting_terms", "due_48h", d(Deposit(FACTION_FEES, 13, 20, SECONDS_48H)));
    put("linen_posting_terms", "zero_sell_price_deposit_any_valid_duration",
        d(Deposit(FACTION_FEES, 0, 20, SECONDS_12H)));

    std::uint32_t const faction = Deposit(FACTION_FEES, 75, 13, SECONDS_12H);
    std::uint32_t const neutral = Deposit(GOBLIN_FEES, 75, 13, SECONDS_12H);
    put("house_selection", "template_sell_total", d(SellTotal(Lot(13, 75))));
    put("house_selection", "faction_or_adopted_deposit_12h", d(faction));
    put("house_selection", "neutral_or_present_lab6_deposit_12h", d(neutral));
    put("house_selection", "faction_or_adopted_cut", d(Cut(FACTION_FEES, 1999)));
    put("house_selection", "neutral_or_present_lab6_cut", d(Cut(GOBLIN_FEES, 1999)));
    put("house_selection", "difference_in_required_posting_cash", d(neutral) - d(faction));
    put("house_selection", "faction_net_if_sold", 1999.0 - d(Cut(FACTION_FEES, 1999)));
    put("house_selection", "neutral_net_if_sold", 1999.0 - d(Cut(GOBLIN_FEES, 1999)));

    Fees const rated{{5, 5}, {0.5f, 1.5f, 0.5f}};
    Fees plainCut = rated;
    plainCut.rates.cut = 1.0f;
    put("rate_rounding", "expiry", d(ExpirySeconds(rated, 12)) / SECONDS_PER_HOUR);
    put("rate_rounding", "base_cut", d(Cut(plainCut, 1999)));
    put("rate_rounding", "cut_at_sensitivity_rate", d(Cut(rated, 1999)));
    put("rate_rounding", "scaled_minimum", d(Deposit(rated, 0, 13, SECONDS_12H)));
    put("rate_rounding", "deposit_from_selected_nominal_duration", d(Deposit(rated, 75, 13, SECONDS_12H)));

    std::uint64_t const gross = 311;
    std::uint64_t const vendor = SellTotal(Lot(20, 13));
    std::uint64_t const deposit = Deposit(FACTION_FEES, 13, 20, SECONDS_12H);
    std::uint64_t const cut = Cut(FACTION_FEES, 311);
    double const mean = ListingValue(0.75, gross, cut, deposit, vendor);
    put("sale_expiry_threshold", "comparison_unit_bid", d(gross) / 20.0);
    put("sale_expiry_threshold", "whole_lot_cut", d(cut));
    put("sale_expiry_threshold", "immediate_post_cash", -d(deposit));
    put("sale_expiry_threshold", "seller_mail_after_sale", d(gross + deposit - cut));
    put("sale_expiry_threshold", "sale_net_from_listing", d(gross - cut));
    put("sale_expiry_threshold", "net_over_immediate_vendor_if_sold", d(gross - cut) - d(vendor));
    put("sale_expiry_threshold", "expiry_with_no_sale_cash", -d(deposit));
    put("sale_expiry_threshold", "expiry_then_vendor_total", d(vendor) - d(deposit));
    put("sale_expiry_threshold", "probability_for_parity", BreakEvenP(gross, cut, deposit, vendor));
    put("sale_expiry_threshold", "conditional_mean_including_failed_exit", mean);
    put("sale_expiry_threshold", "conditional_premium_over_vendor", mean - d(vendor));
    put("sale_expiry_threshold", "successful_cash_delay", 3600.0);  // the case's input delay: no rule's result

    AuctionIndex::AuctionFacts bidOn;
    bidOn.startBid = 1500;
    bidOn.bid = 1501;
    OfferInput outbid = Offer(3, 3, 0, 3, 0, 3600);
    outbid.line.startBid = 1500;
    outbid.line.bid = 1501;
    outbid.line.bidder = 77;
    BuyChoice const shortOfCash = ChooseBuy({outbid}, Wallet(5000, 100));
    put("bids_and_cancellation", "starting_12h_deposit", d(Deposit(FACTION_FEES, 400, 3, SECONDS_12H)));
    put("bids_and_cancellation", "minimum_raise", d(OutBid(1501)));
    put("bids_and_cancellation", "minimum_next_total", d(NextBid(bidOn)));
    put("bids_and_cancellation", "incumbent_sample_cash_short_of_precheck",
        shortOfCash.kind == BuyKind::Skip && shortOfCash.reason == Reason::Budget ? d(NextBid(bidOn)) - 100.0 : -1.0);
    put("bids_and_cancellation", "buyout_seller_net", 2000.0 - d(Cut(FACTION_FEES, 2000)));
    put("bids_and_cancellation", "minimum_raise_on_tiny_bid", d(OutBid(7)));

    BuyChoice const largeOnly = ChooseBuy({LARGE}, Wallet(100, 200));
    BuyChoice const both = ChooseBuy({LARGE, SMALL}, Wallet(100, 200));
    put("two_listings", "large_unit", d(AuctionIndex::UnitPrice(300, 20)));
    put("two_listings", "small_unit", d(AuctionIndex::UnitPrice(72, 4)));
    put("two_listings", "large_cash_short",
        largeOnly.kind == BuyKind::Skip && largeOnly.reason == Reason::Budget ? 300.0 - 200.0 : -1.0);
    put("two_listings", "small_cash_left", both.kind == BuyKind::Buyout ? 200.0 - d(both.price) : -1.0);
    put("two_listings", "large_surplus", d(LotUnits(LARGE.line) - Covered(LARGE)));
    put("two_listings", "large_net_if_funded_and_surplus_immediately_vendored", d(LineCost(LARGE, 300)));
    put("two_listings", "small_net_for_need", d(LineCost(SMALL, 72)));
    put("two_listings", "difference_with_surplus_exit", d(LineCost(LARGE, 300)) - d(LineCost(SMALL, 72)));

    // The Outfitter Belt (2186): sell 6, multiplier 1, the quality's factor the case's q
    float const beltQuality = 13421773.0f / 16777216.0f;
    auto gear = [&v](char const* name, double value) { v[std::string("gear_trade.sell_boundary.") + name] = value; };
    gear("wear seven: deduction equals sell price", d(DurabilityDeduction(7, 1, beltQuality)));
    gear("wear seven: paid", d(VendorPayout(6, 1, 7, 1, beltQuality)));
    gear("wear eight: deduction exceeds sell price", d(DurabilityDeduction(8, 1, beltQuality)));
    gear("wear eight: strict-overrun branch paid", d(VendorPayout(6, 1, 8, 1, beltQuality)));
    return v;
}

void CheckCases()
{
    std::map<std::string, double> const ours = OurCaseValues();
    std::size_t met = 0;
    for (CaseCheck const& check : CASES)
    {
        std::string const key = std::string(check.id) + "." + check.name;
        auto const found = ours.find(key);
        double const expected = static_cast<double>(check.num) / static_cast<double>(check.den);
        bool const ok = found != ours.end() &&
                        (check.den == 1 ? found->second == expected : std::abs(found->second - expected) <= 1e-12);
        std::ostringstream what;
        what << "case " << key << ": expected " << check.num << (check.den == 1 ? "" : "/" + std::to_string(check.den))
             << ", ours " << (found == ours.end() ? std::string("unmapped") : std::to_string(found->second));
        Check(ok, what.str());
        met += ok ? 1 : 0;
    }
    std::cout << "cases: " << met << " of " << std::size(CASES) << " economy reference values met\n";
}

// An item record (sales, no listing hours) whose 24 h chance is p beside an empty kind: its rate is -ln(1 - p) / hours,
// its kind's the starting rate for the item's first prior hours. For p at or above the start
AuctionIndex::Record ChanceRecord(double p, double hours, AuctionConfig const& config)
{
    double const rate = -std::log(1.0 - p) / hours;
    double const prior = static_cast<double>(config.ChanceItemPriorHours);
    return {prior * (rate - StartRate(config)), 0.0};
}

// WA3a: what listing a lot as stock is worth. The case sale_expiry_threshold's lot terms follow from its sell total, so
// one unit that sells for 260 with a typical price of 311 is its 20 linen, worth 160 + 136 p listed (sold: 311 less the
// cut 15; unsold: the vendor's 260 less the deposit 100): above the vendor's 260 from the break-even p = 25/34. p from
// the records (AH5): none gives 1/2 at 24 h, two recent sales of the item lift it above the break-even, a record
// planted at the break-even gives it. Away the lot asks its belief, so it is stock only where that belief is worth
// listing
void CheckStockWorth()
{
    AuctionConfig const config;
    auto lot = [](AuctionIndex::Record const& item)
    {
        AskInput in = Lot(1, 260);
        in.typical.unitPrice = 311;
        in.typical.sample = 2;
        in.typical.weight = 2.0;
        in.itemRecord = item;
        return in;
    };
    AskInput const sold = lot({2.0, 0.0});
    AskInput const half = lot({});
    AskInput const parity = lot(ChanceRecord(25.0 / 34.0, 24.0, config));
    double const soldP = SaleChance(sold.itemRecord, 24.0, config);
    Check(soldP > 25.0 / 34.0 && SaleChance(half.itemRecord, 24.0, config) == 0.5 &&
              Near(SaleChance(parity.itemRecord, 24.0, config), 25.0 / 34.0),
          "stock: the records give p = " + std::to_string(soldP) + " (2 sales), 1/2 (none) and 25/34 (planted)");
    AskInput const busy = lot({20.0, 0.0});
    AskResult const busyAsk = Ask(busy, config);
    std::uint32_t const atBusy = StockWorth(busy, config);
    std::uint32_t const atHalf = StockWorth(half, config);
    std::uint32_t const atParity = StockWorth(parity, config);
    std::cout << "stock worth of the case's lot (vendor 260): 20 sales " << atBusy << ", no record " << atHalf
              << ", p 25/34 " << atParity << "\n";
    Check(atBusy > 260 && busyAsk.kind == AskResult::Kind::List && busyAsk.ask == 311 &&
              atBusy == static_cast<std::uint32_t>(std::ceil(busyAsk.expected)),
          "stock: the case's lot with 20 recent sales is worth its expected value at its belief, above the vendor's "
          "260");
    Check(atHalf <= 260 && atParity <= 260,
          "stock: at p = 1/2 and at the break-even p = 25/34 the lot is worth no more than the vendor's 260");
    AskInput shelved = lot(ChanceRecord(0.7, 24.0, config));
    AuctionIndex::CurrentOffers const empty;
    shelved.shelf = &empty;
    AskResult const lifted = Ask(shelved, config);
    Check(lifted.kind == AskResult::Kind::List && lifted.ask > 311 && lifted.floor > 311 && lifted.expected > 260.0 &&
              StockWorth(shelved, config) == 0,
          "stock: control: on an empty shelf Ask lists the p = 0.7 lot a step above its belief, over a floor the "
          "belief lies under, worth more than the vendor; stock asks the belief (caught)");
}

// AH8: a standing price nobody buys at fetches little. Linen whose only price is its lot of 311 that stood unsold
// through 500 listing hours, its kind's too, is worth no more listed than the vendor's 260 (the sale chance near 0),
// through the snapshot and the view a path reads; control: the same standing price with a record of 20 sales in 24
// listing hours is worth listing
void CheckStandingProceeds()
{
    AuctionConfig const config;
    std::int64_t const now = 1800000000;
    std::int64_t const window = static_cast<std::int64_t>(config.HistoryDays) * AuctionIndex::SECONDS_PER_DAY;
    AuctionIndex::KindKey const kind = AuctionIndex::KindOf(7, 1, 0, 5);  // a trade good, common, item level 5
    AuctionIndex::AuctionFacts facts;
    facts.id = 1;
    facts.item = LINEN;
    facts.count = 1;
    facts.startBid = 200;
    facts.buyout = 311;
    facts.endTime = now + AuctionIndex::SECONDS_PER_DAY;
    facts.added = now - static_cast<std::int64_t>(config.StandingSeconds);
    AuctionIndex::Book book;
    book.Add(facts, kind);
    book.CreditListing(LINEN, kind, 500.0, now, window);
    book.TakeStanding(now, config.StandingSeconds);
    book.Prune(now, window);
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    book.Fill(*snapshot, now, window);
    Market::View view;
    view.snapshot = snapshot;
    view.fees = FACTION_FEES;
    view.config = config;
    AuctionIndex::ItemEntry const* entry = snapshot->Find(LINEN);
    Check(entry && entry->typical.unitPrice == 311 && entry->typical.basis == AuctionIndex::PriceBasis::Offers,
          "standing proceeds: the lot's 311 is linen's typical price, basis offers");
    if (!entry)
        return;
    double const unsold = view.ProceedsOf(LINEN, 260);
    double const sold = Market::ProceedsEach(entry->typical, {20.0, 24.0}, 260, 1, FACTION_FEES, config);
    std::cout << "standing proceeds of linen at 311 (vendor 260): 500 unsold hours " << unsold << ", 20 sales " << sold
              << "\n";
    Check(unsold <= 260.0 && view.SaleOf(LINEN, 260.0) == 260.0,
          "standing proceeds: a standing price nobody buys at fetches no more than the vendor's 260");
    Check(sold > 260.0, "standing proceeds: control: the same price with sales is worth listing (caught)");
}

// WPC35: a scroll has a reference value from its recipe (its dust and its vellum) and so may be stock though no vendor
// pays for it; no scroll sells to a vendor (its sell price stays 0). Control: without the derived recipe (the enchant
// names no scroll) the scroll is no recipe's product and its value is not the made one
void CheckScrollReference()
{
    constexpr std::uint16_t ENCH = static_cast<std::uint16_t>(Skill::Enchanting);
    constexpr std::uint32_t DUST = 10940;
    constexpr std::uint32_t VELLUM = 38682;
    constexpr std::uint32_t SCROLL = 38679;
    Recipe enchant;
    enchant.skill = ENCH;
    enchant.spell = 7418;
    enchant.minRank = 1;
    enchant.effect = Recipes::Effect::Enchant;
    enchant.reagents = {{DUST, 1}};
    enchant.scroll = SCROLL;
    enchant.vellumClass = Recipes::VELLUM_ARMOR;
    Recipes::ItemFact vellumFact;
    vellumFact.id = VELLUM;
    vellumFact.itemClass = Recipes::ITEM_CLASS_TRADE_GOODS;
    vellumFact.subClass = Recipes::VELLUM_ARMOR;
    vellumFact.itemLevel = 1;
    std::vector<ItemInput> inputs = {Item(DUST, 1, 10, 200, 50, 1, true), Item(VELLUM, 1, 1, 300, 0, 1, true),
                                     Item(SCROLL, 1, 1, 0, 0)};
    inputs.back().classId = 0;
    inputs.back().subClass = 6;
    RecipeIndex const index = RecipeIndex::FromRecords({enchant}, {}, {}, {vellumFact}, {}, {});
    Table const table = Build(inputs, index);
    ItemReference const* row = table.Find(SCROLL);
    double const made = MadeValue(200.0 + 300.0, 1);
    bool const valued = table.Values(SCROLL);
    Check(row && row->basis == Basis::Made && std::abs(static_cast<double>(row->copper) - made) <= 1.0 && valued &&
              (row->sources & SOURCE_RECIPE),
          "scroll: valued by its recipe at its dust and vellum with the mark-up");
    Check(MayBeStock(0, 1, 0, 0, 0, valued) && !MayBeStock(0, 1, 0, 0, 0, false),
          "scroll: stock through its reference value alone (sell price 0)");
    Recipe plain = enchant;
    plain.scroll = 0;
    RecipeIndex const without = RecipeIndex::FromRecords({plain}, {}, {}, {vellumFact}, {}, {});
    ItemReference const* bare = Build(inputs, without).Find(SCROLL);
    Check(!bare || bare->basis != Basis::Made,
          "control no_scroll_row: without the derived recipe no made value (caught)");
}

// AH24 (AH.29): a common weapon or armour piece is never auction stock and has no auction proceeds; shirts, tabards,
// common trade goods and bags, and green gear are judged as before
void CheckWhiteGear()
{
    struct Kind
    {
        char const* name;
        std::uint32_t itemClass;
        std::uint32_t quality;
        std::uint32_t inventoryType;
        bool stock;
    };
    Kind const kinds[] = {{"white weapon", ITEM_CLASS_WEAPON, 1, 17, false},
                          {"white armour", ITEM_CLASS_ARMOR, 1, 5, false},
                          {"white trade good", 7, 1, 0, true},
                          {"white bag", ITEM_CLASS_CONTAINER, 1, 18, true},
                          {"white shirt", ITEM_CLASS_ARMOR, 1, 4, true},
                          {"white tabard", ITEM_CLASS_ARMOR, 1, 19, true},
                          {"green weapon", ITEM_CLASS_WEAPON, 2, 17, true}};
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    AuctionIndex::ItemEntry& entry = snapshot->items[LINEN];
    entry.typical.unitPrice = 311;
    entry.typical.sample = 20;
    entry.typical.weight = 20.0;
    entry.record = {20.0, 24.0};
    for (Kind const& kind : kinds)
    {
        bool const white = NeverListed(kind.itemClass, kind.quality, kind.inventoryType, 47, 0, false);
        Market::View view;
        view.snapshot = snapshot;
        view.fees = FACTION_FEES;
        view.vendorOnly = [white](std::uint32_t) { return white; };
        double const sale = view.SaleOf(LINEN, 260.0);
        Check(MayBeStock(kind.itemClass, kind.quality, kind.inventoryType, 47, 0, false) == kind.stock &&
                  (kind.stock ? sale > 260.0 : sale == 260.0 && view.ProceedsOf(LINEN, 260) == 0.0),
              std::string("white gear: ") + kind.name +
                  (kind.stock ? " is stock and fetches its listing's proceeds" : " is the vendor's alone"));
    }
    Check(!MayBeStock(ITEM_CLASS_WEAPON, 0, 17, 47, 0, false) && !MayBeStock(ITEM_CLASS_WEAPON, 2, 17, 0, 0, false) &&
              !MayBeStock(ITEM_CLASS_WEAPON, 2, 17, 47, BONDING_ON_PICKUP, false) &&
              !MayBeStock(ITEM_CLASS_WEAPON, 1, 17, 0, 0, true),
          "white gear: control: a poor item, one no vendor pays for and the table does not value and one bound on "
          "pickup are no stock as before; white gear the table values neither");
    // EC26: the view's vendorOnly is NeverListed, MayBeStock's negation: a bound-on-pickup or a poor product that a
    // vendor pays for is never listed either, so its craft earns no first lot; the control lists the same product
    // tradeable, common and not white gear
    Check(NeverListed(ITEM_CLASS_TRADE_GOODS, 2, 0, 47, BONDING_ON_PICKUP, false) &&
              NeverListed(ITEM_CLASS_TRADE_GOODS, 0, 0, 47, 0, false) &&
              NeverListed(ITEM_CLASS_TRADE_GOODS, 2, 0, 0, 0, false) &&
              !NeverListed(ITEM_CLASS_TRADE_GOODS, 2, 0, 47, 0, false) &&
              !NeverListed(ITEM_CLASS_TRADE_GOODS, 2, 0, 0, 0, true),
          "never listed: a bound-on-pickup and a poor product with a sell price are never listed; a tradeable one, "
          "and one only the table values, is");
    // EC27: a sell trip counts only what a vendor pays for; a vellum (sell price 0, usage vendor or auction) counts
    // nothing, a grey item with a price does, and one such unit alone is no trip (the threshold stays above 1)
    Check(!VendorBuys(true, 0) && VendorBuys(true, 3) && !VendorBuys(false, 3) && !SellTripWorthIt(1) &&
              SellTripWorthIt(2),
          "sell trip: a vellum (price 0) counts nothing, a priced item the usage sells counts, one unit is no trip");
}

bool Equal(AskResult const& a, AskResult const& b)
{
    return a.kind == b.kind && a.reason == b.reason && a.ask == b.ask && a.floor == b.floor &&
           a.startBid == b.startBid && a.deposit == b.deposit && a.cut == b.cut && a.hours == b.hours && a.p == b.p;
}

bool Equal(BuyChoice const& a, BuyChoice const& b)
{
    return a.kind == b.kind && a.price == b.price && a.auctionId == b.auctionId && a.reason == b.reason;
}

void CheckPricingHand()
{
    AuctionConfig const config;
    Check(OutBid(0) == 1 && OutBid(19) == 1 && OutBid(100) == 5 && OutBid(1501) == 75, "the outbid step");
    Check(UnnamedRefusalOf(ERROR_HIGHER_BID, false) == AuctionWords::Reason::Outbid &&
              UnnamedRefusalOf(ERROR_BID_INCREMENT, true) == AuctionWords::Reason::Outbid &&
              UnnamedRefusalOf(0, true) == AuctionWords::Reason::Purse &&
              UnnamedRefusalOf(0, false) == AuctionWords::Reason::Unanswered,
          "a low bid is outbid, whatever the purse; another silent refusal as before");
    Check(Deposit(FACTION_FEES, 0, 20, SECONDS_24H) == 100 && Deposit(FACTION_FEES, 0, 1, SECONDS_48H) == 100,
          "no sell price: the minimum at any duration");
    Check(ExpirySeconds(FACTION_FEES, 24) == SECONDS_24H, "rate 1: a listing runs its nominal time");
    Check(SaleChance({}, 24.0, config) == 0.5 && SaleChance({}, 48.0, config) == 0.75 &&
              Near(SaleChance({}, 12.0, config), 1.0 - std::sqrt(0.5)),
          "no record: the starting rate, 1/2 at 24 h, 3/4 at 48 h, 0.29 at 12 h");
    AuctionIndex::Record const unsold{0.0, 96.0};
    Check(SaleChance(unsold, 24.0, config) < 0.5 && SaleChance({1.0, 0.0}, 24.0, config) > 0.5,
          "unsold hours of the item lower the chance at 24 h below 1/2, a sale raises it");

    // The case's linen: worth listing at 3/4, not at 0.7 (planted beside the case)
    Check(WorthListing(0.75, 311, 15, 100, 260), "linen at 311: worth listing at p 3/4");
    Check(!WorthListing(0.7, 311, 15, 100, 260), "linen at 311: not worth listing at p 0.7");
    Check(std::isinf(BreakEvenP(270, 15, 100, 260)), "a sale netting less than the vendor: never worth listing");
    std::uint64_t const floor = ListFloor(FACTION_FEES, 0.75, 13, 20, 260, 12);
    Check(floor <= 311 && WorthListing(0.75, floor, Cut(FACTION_FEES, static_cast<std::uint32_t>(floor)), 100, 260) &&
              !WorthListing(0.75, floor - 1, Cut(FACTION_FEES, static_cast<std::uint32_t>(floor - 1)), 100, 260),
          "the linen floor at 12 h: the lowest ask worth listing (" + std::to_string(floor) + ")");
    Check(ListFloor(FACTION_FEES, 0.0, 13, 20, 260, 12) == NEVER_LISTS, "a sale chance of 0: nothing lists");
    Fees allCut = FACTION_FEES;
    allCut.row.cutPercent = 100;
    Check(ListFloor(allCut, 0.9, 13, 20, 260, 12) == NEVER_LISTS, "a cut of everything: nothing lists");

    // The keep worth: a floor of every ask
    AskInput keep = Lot(1, 100);
    keep.reference = 150;
    keep.keepWorth = 900;
    AskResult const kept = Ask(keep, config);
    Check(kept.floor == 900 && kept.ask == 150 && kept.kind == AskResult::Kind::Hold,
          "the keep worth is a floor: a belief under it holds");
    keep.typical.unitPrice = 1000;
    keep.typical.sample = 3;
    Check(Ask(keep, config).kind == AskResult::Kind::List && Ask(keep, config).ask == 1000,
          "a typical price above the keep worth lists");

    // Buying
    OfferInput const one = Offer(10, 1, 100, 1, 0, 43200);
    Check(ChooseBuy({one}, Wallet(150, 1000)).kind == BuyKind::Buyout, "a rich bot buys out under its ceiling");
    Check(Ceiling({150.0, -1.0, 1.0f}) == 150 && Ceiling({150.0, -1.0, 2.0f}) == 75 &&
              Ceiling({0.0, 50.0, 1.0f}) == 0 && Ceiling({150.0, 40.0, 1.0f}) == 40,
          "the ceiling: the lesser of worth and getting, over the factor; no use: 0");
    BuyChoice const poorSkip = ChooseBuy({one}, Wallet(Ceiling({150.0, -1.0, 2.0f}), 1000));
    Check(poorSkip.kind == BuyKind::Skip && poorSkip.reason == Reason::OverCeiling,
          "a poor bot of the same state refuses what the rich one takes");
    OfferInput bidOnly = Offer(11, 1, 0, 1, 0, 3600);
    bidOnly.line.startBid = 50;
    BuyInput capped = Wallet(150, 1000);
    capped.openBids = 3;
    Check(ChooseBuy({bidOnly}, capped).reason == Reason::BidCap, "three open bids: no fourth");
    capped.openBids = 2;
    BuyChoice const bid = ChooseBuy({bidOnly}, capped);
    Check(bid.kind == BuyKind::Bid && bid.price == 50, "a bid at the start bid within the patience");
    OfferInput late = bidOnly;
    late.line.endTime = 3 * 3600;
    Check(ChooseBuy({late}, capped).kind == BuyKind::Skip, "an auction ending after the patience: no bid");
    OfferInput leading = bidOnly;
    leading.line.bid = 60;
    leading.line.bidder = 9;
    Check(ChooseBuy({leading}, capped).kind == BuyKind::Skip, "never a bid on an auction the bot leads");
    OfferInput incumbent = Offer(12, 3, 2000, 3, 0, 3600);
    incumbent.line.startBid = 1500;
    incumbent.line.bid = 1576;
    incumbent.line.bidder = 9;
    BuyChoice const debitOnly = ChooseBuy({incumbent}, Wallet(5000, 424));
    Check(debitOnly.kind == BuyKind::Skip && debitOnly.reason == Reason::Budget,
          "the leader's buyout: the debit (424) in hand is not enough, the full 2000 is needed");
    Check(ChooseBuy({incumbent}, Wallet(5000, 2000)).kind == BuyKind::Buyout, "the leader's buyout with 2000 in hand");
    incumbent.line.buyout = 0;
    Check(ChooseBuy({incumbent}, Wallet(5000, 100)).kind == BuyKind::Skip, "the incumbent with 100 does not raise");
    std::vector<std::size_t> const order = Rank({LARGE, SMALL});
    BuyChoice const both = ChooseBuy({LARGE, SMALL}, Wallet(100, 1000));
    Check(order.front() == 1 && both.auctionId == 2,
          "the big lot cheaper per unit loses to the small one when its excess is worth less than the saving");
    Check(ChooseBuy({}, Wallet(100, 1000)).reason == Reason::NoOffer, "no offer: skip");
}

// ---- the search over markets and bots ----
struct Dice
{
    std::mt19937& rng;
    bool Pick(int percent) { return static_cast<int>(rng() % 100) < percent; }
    std::uint32_t Range(std::uint32_t low, std::uint32_t high) { return low + rng() % (high - low + 1); }
    double Real(double low, double high) { return std::uniform_real_distribution<double>(low, high)(rng); }
};

Fees RandomFees(Dice& dice)
{
    Fees fees = dice.Pick(50) ? FACTION_FEES : GOBLIN_FEES;
    if (dice.Pick(40))
    {
        auto rate = [&dice]() { return static_cast<float>(dice.Real(0.5, 2.0)); };
        fees.rates.deposit = rate();
        fees.rates.cut = rate();
        fees.rates.time = rate();
    }
    return fees;
}

AuctionConfig RandomConfig(Dice& dice)
{
    AuctionConfig config;
    if (dice.Pick(50))
        return config;
    config.RelistStepPercent = dice.Range(1, 30);
    config.RelistLimit = dice.Range(0, 4);
    return config;
}

// A record as the book weighs it: none, hours without a sale, or both
AuctionIndex::Record RandomRecord(Dice& dice)
{
    if (dice.Pick(30))
        return {};
    double const sales = dice.Pick(40) ? 0.0 : dice.Real(0.01, 30.0);
    return {sales, dice.Pick(10) ? 0.0 : dice.Real(0.01, 3000.0)};
}

AskInput RandomAsk(Dice& dice)
{
    AskInput in;
    in.count = dice.Pick(40) ? 1 : dice.Pick(90) ? dice.Range(2, 20) : dice.Range(21, 200);
    in.sellPrice = dice.Pick(10) ? 0 : dice.Pick(60) ? dice.Range(1, 100) : dice.Range(101, 20000);
    std::uint64_t const sellTotal = SellTotal(in);
    in.vendorPayout = dice.Pick(80) ? sellTotal : sellTotal * dice.Range(0, 100) / 100;
    in.keepWorth = dice.Pick(70) ? 0 : dice.Range(0, static_cast<std::uint32_t>(3 * sellTotal + 500));
    in.reference = dice.Pick(10) ? 0 : in.sellPrice + dice.Range(0, 8 * in.sellPrice + 200);
    double const base = static_cast<double>(std::max<std::uint64_t>(in.reference, 1));
    if (dice.Pick(60))
    {
        in.typical.unitPrice = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(base * dice.Real(0.3, 3.0)));
        in.typical.sample = dice.Range(1, 20);
    }
    in.itemRecord = RandomRecord(dice);
    in.expiredSteps = dice.Pick(60) ? 0 : dice.Range(1, 5);
    in.fees = RandomFees(dice);
    return in;
}

// Invariant 2, recomputed here: a listing beats the vendor at its own terms
bool ListsWorth(AskResult const& result, AskInput const& in)
{
    std::uint32_t const deposit = Deposit(in.fees, in.sellPrice, Units(in.count), result.hours * SECONDS_PER_HOUR);
    std::uint32_t const cut = Cut(in.fees, static_cast<std::uint32_t>(result.ask));
    double const vendor = static_cast<double>(in.vendorPayout);
    double const sold = static_cast<double>(result.ask) - cut;
    double const expired = vendor - deposit;
    return result.deposit == deposit && result.cut == cut && result.p * sold + (1.0 - result.p) * expired > vendor;
}

enum class BuyFault
{
    None,
    DoubleCeiling,   // 3: twice the ceiling
    UnitPriceRank,   // 5: ranked by unit price
    PositionTie,     // 9: ties kept in input order
    DifferenceOnly,  // 10: the leader's own bid counted as in hand
};

BuyChoice ConsiderVariant(OfferInput const& offer, BuyInput const& in, BuyFault fault)
{
    AuctionIndex::AuctionFacts const& line = offer.line;
    std::uint64_t const ceiling = fault == BuyFault::DoubleCeiling ? 2 * in.ceilingPerUnit : in.ceilingPerUnit;
    std::uint64_t const held = fault == BuyFault::DifferenceOnly && line.bidder == in.ownGuid ? line.bid : 0;
    BuyChoice choice;
    choice.auctionId = line.id;
    if (line.endTime < in.now)
        return choice;
    bool budget = false;
    if (line.buyout && WithinCeiling(offer, ceiling, line.buyout))
    {
        if (in.spendable + held >= line.buyout)
            return {BuyKind::Buyout, line.buyout, line.id, Reason::NoOffer};
        budget = true;
    }
    std::uint64_t const next = NextBid(line);
    bool const biddable = line.bidder != in.ownGuid && (!line.buyout || next < line.buyout) &&
                          line.endTime - in.now <= in.patienceSeconds;
    bool cap = false;
    if (biddable && WithinCeiling(offer, ceiling, next))
    {
        if (in.openBids >= in.openBidsMax)
            cap = true;
        else if (in.spendable < next)
            budget = true;
        else
            return {BuyKind::Bid, next, line.id,
                    !line.buyout ? Reason::NoOffer
                    : budget     ? Reason::Budget
                                 : Reason::OverCeiling};
    }
    choice.reason = budget                      ? Reason::Budget
                    : cap                       ? Reason::BidCap
                    : (line.buyout || biddable) ? Reason::OverCeiling
                                                : Reason::NoOffer;
    return choice;
}

std::vector<std::size_t> RankVariant(std::vector<OfferInput> const& offers, BuyFault fault)
{
    std::vector<std::size_t> order(offers.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    auto unitBefore = [&offers](std::size_t a, std::size_t b)
    {
        std::uint64_t const unitA = RankPrice(offers[a].line) * LotUnits(offers[b].line);
        std::uint64_t const unitB = RankPrice(offers[b].line) * LotUnits(offers[a].line);
        return unitA != unitB ? unitA < unitB : offers[a].line.id < offers[b].line.id;
    };
    auto keyBefore = [&offers](std::size_t a, std::size_t b)
    {
        OfferInput tieA = offers[a];
        OfferInput tieB = offers[b];
        tieA.line.id = 0;
        tieB.line.id = 0;
        return RankedBefore(tieA, tieB);
    };
    if (fault == BuyFault::UnitPriceRank)
        std::sort(order.begin(), order.end(), unitBefore);
    else if (fault == BuyFault::PositionTie)
        std::stable_sort(order.begin(), order.end(), keyBefore);
    else
        std::sort(order.begin(), order.end(),
                  [&offers](std::size_t a, std::size_t b) { return RankedBefore(offers[a], offers[b]); });
    return order;
}

BuyChoice ChooseVariant(std::vector<OfferInput> const& offers, BuyInput const& in, BuyFault fault)
{
    BuyChoice skip;
    bool seen = false;
    for (std::size_t const index : RankVariant(offers, fault))
    {
        BuyChoice const choice = ConsiderVariant(offers[index], in, fault);
        if (choice.kind != BuyKind::Skip)
            return choice;
        if (!seen || SkipWeight(choice.reason) > SkipWeight(skip.reason))
            skip = choice;
        seen = true;
    }
    return skip;
}

// A need's market and one bot's state; the poorer twin has a higher factor and less to spend
struct Market
{
    std::vector<OfferInput> offers;
    BuyInput rich;
    BuyInput poor;
    CeilingInput richCeiling;
    CeilingInput poorCeiling;
};

// way 0: none; 1: a vendor's price (copper, weighed by the factor); 2: its own getting (value units)
CeilingInput CeilingOf(double worthValue, int way, double wayAmount, float factor)
{
    double const getting = way == 0 ? -1.0 : way == 1 ? wayAmount * factor : wayAmount;
    return {worthValue, getting, factor};
}

Market RandomMarket(Dice& dice)
{
    Market market;
    std::uint32_t const need = dice.Pick(30) ? 1 : dice.Range(2, 20);
    std::uint32_t const unit = dice.Range(1, 5000);
    std::uint64_t const excess = dice.Pick(40) ? 0 : dice.Range(0, unit);
    std::int64_t const now = 1000000;
    std::uint64_t const own = 1;
    std::uint32_t const lines = dice.Range(0, static_cast<std::uint32_t>(AuctionIndex::OFFER_LINES_MAX));
    for (std::uint32_t n = 0; n < lines; ++n)
    {
        std::uint32_t const id = 100 + n * 10 + dice.Range(0, 9);
        if (n && dice.Pick(30))  // the same auction again under another id: a tie
        {
            OfferInput twin = market.offers[dice.Range(0, n - 1)];
            twin.line.id = id;
            market.offers.push_back(twin);
            continue;
        }
        OfferInput offer;
        offer.unitsNeeded = need;
        offer.excessUnitWorth = excess;
        offer.line.id = id;
        offer.line.count = dice.Pick(30) ? need : dice.Range(1, 3 * need + 5);
        double const lot = unit * dice.Real(0.3, 2.5) * offer.line.count;
        offer.line.buyout = dice.Pick(20) ? 0 : std::max<std::uint32_t>(1, static_cast<std::uint32_t>(lot));
        offer.line.startBid = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(lot * dice.Real(0.3, 1.0)));
        if (dice.Pick(60))
        {
            offer.line.bid = offer.line.startBid + dice.Range(0, offer.line.startBid);
            offer.line.bidder = dice.Pick(30) ? own : dice.Range(2, 1000);
        }
        std::int64_t const ends = dice.Pick(5)    ? -static_cast<std::int64_t>(dice.Range(1, 100))
                                  : dice.Pick(50) ? dice.Range(0, 7200)
                                                  : dice.Range(0, 172800);
        offer.line.endTime = now + ends;
        market.offers.push_back(offer);
    }
    float const factor = static_cast<float>(dice.Real(0.05, 20.0));
    float const poorFactor = factor * static_cast<float>(dice.Real(1.0, 4.0));
    double const worth = dice.Pick(10) ? 0.0 : unit * dice.Real(0.1, 3.0) * 5.0;
    int const way = static_cast<int>(dice.Range(0, 2));
    double const wayAmount = way == 1 ? unit * dice.Real(0.3, 2.0) : unit * dice.Real(0.1, 3.0) * 5.0;
    market.richCeiling = CeilingOf(worth, way, wayAmount, factor);
    market.poorCeiling = CeilingOf(worth, way, wayAmount, poorFactor);
    market.rich.ceilingPerUnit = Ceiling(market.richCeiling);
    market.rich.spendable = dice.Pick(15) ? 0 : dice.Range(0, unit * need * 3);
    market.rich.openBids = dice.Range(0, 4);
    market.rich.openBidsMax = dice.Pick(80) ? 3 : dice.Range(0, 4);
    market.rich.now = now;
    market.rich.ownGuid = own;
    market.poor = market.rich;
    market.poor.ceilingPerUnit = Ceiling(market.poorCeiling);
    market.poor.spendable =
        static_cast<std::uint64_t>(static_cast<double>(market.rich.spendable) * dice.Real(0.0, 1.0));
    return market;
}

// Invariant 3, recomputed here: the line cost at the chosen price within the ceiling for the units it covers
bool OverCeiling(BuyChoice const& choice, std::vector<OfferInput> const& offers, BuyInput const& in)
{
    if (choice.kind == BuyKind::Skip)
        return false;
    for (OfferInput const& offer : offers)
    {
        if (offer.line.id != choice.auctionId)
            continue;
        std::uint64_t const count = std::max<std::uint32_t>(offer.line.count, 1);
        std::uint64_t const covered = std::min<std::uint64_t>(count, std::max<std::uint32_t>(offer.unitsNeeded, 1));
        std::uint64_t const beyondWorth = (count - covered) * offer.excessUnitWorth;
        std::uint64_t const cost = choice.price - std::min(choice.price, beyondWorth);
        return cost > in.ceilingPerUnit * covered;
    }
    return true;
}

// Invariant 5, recomputed here: consecutive ranked offers by line cost per unit of the need covered
int RankCostFalls(std::vector<OfferInput> const& offers, std::vector<std::size_t> const& order)
{
    auto cost = [&offers](std::size_t i, std::uint64_t& covered)
    {
        OfferInput const& offer = offers[i];
        std::uint64_t const count = std::max<std::uint32_t>(offer.line.count, 1);
        covered = std::min<std::uint64_t>(count, std::max<std::uint32_t>(offer.unitsNeeded, 1));
        std::uint64_t const price = offer.line.buyout ? offer.line.buyout : NextBid(offer.line);
        return price - std::min(price, (count - covered) * offer.excessUnitWorth);
    };
    int n = 0;
    for (std::size_t i = 1; i < order.size(); ++i)
    {
        std::uint64_t coveredA = 0;
        std::uint64_t coveredB = 0;
        std::uint64_t const costA = cost(order[i - 1], coveredA);
        std::uint64_t const costB = cost(order[i], coveredB);
        if (costA * coveredB > costB * coveredA)
            ++n;
    }
    return n;
}

std::uint64_t Paid(BuyChoice const& choice) { return choice.kind == BuyKind::Skip ? 0 : choice.price; }

// The ceiling with the factor multiplied instead of divided: a control for invariant 4
std::uint64_t InvertedCeiling(CeilingInput const& in)
{
    double const value = in.gettingValue >= 0.0 ? std::min(in.worthValue, in.gettingValue) : in.worthValue;
    return static_cast<std::uint64_t>(std::floor(value * in.factor));
}

struct PriceTally
{
    int belowSell{0};
    int notWorth{0};
    int overCeiling{0};
    int poorerPays{0};
    int rankCost{0};
    int expiryRaises{0};
    int orderDepends{0};
    int overPurse{0};
};

struct PriceCoverage
{
    int asks{0};
    int listed{0};
    int markets{0};
    int buyouts{0};
    int bids{0};
    int leaderBuyouts{0};
};

// The ask over random lots away from the auctioneer (R1: the belief at the length the item's sales give)
void SearchAsk(Dice& dice, PriceTally& rule, PriceTally& control, PriceCoverage& seen)
{
    AuctionConfig const config = RandomConfig(dice);
    AskInput const in = RandomAsk(dice);
    AskResult const result = Ask(in, config);
    bool const listed = result.kind == AskResult::Kind::List;
    ++seen.asks;
    seen.listed += listed ? 1 : 0;

    // 1: a listing never under the vendor sell total; a held ask is the belief, which may lie under it
    rule.belowSell += listed && (result.ask < SellTotal(in) || result.startBid < SellTotal(in)) ? 1 : 0;
    control.belowSell += result.ask < SellTotal(in) ? 1 : 0;

    // 2: a listing beats the vendor at its own terms; listing every ask over the vendor's payout would not
    rule.notWorth += listed && !ListsWorth(result, in) ? 1 : 0;
    control.notWorth += !listed && result.ask > in.vendorPayout && !ListsWorth(result, in) ? 1 : 0;

    // 6: after an expiry a lot is never listed higher, nor listed when it was held (the records unchanged: the same
    // length and chance); control: a step taken back raises it
    auto raised = [](AskResult const& before, AskResult const& after)
    { return after.kind == AskResult::Kind::List && (before.kind != AskResult::Kind::List || after.ask > before.ask); };
    for (std::uint32_t n = 0; n < 4; ++n)
    {
        AskInput now = in;
        now.expiredSteps = n;
        AskInput after = now;
        after.expiredSteps = n + 1;
        AskResult const atNow = Ask(now, config);
        AskResult const atAfter = Ask(after, config);
        rule.expiryRaises += raised(atNow, atAfter) ? 1 : 0;
        control.expiryRaises += raised(atAfter, atNow) ? 1 : 0;
    }
    rule.orderDepends += Equal(Ask(in, config), result) ? 0 : 1;
}

void SearchMarket(Dice& dice, PriceTally& rule, PriceTally& control, PriceCoverage& seen)
{
    Market const market = RandomMarket(dice);
    BuyChoice const choice = ChooseBuy(market.offers, market.rich);
    Check(Equal(choice, ChooseVariant(market.offers, market.rich, BuyFault::None)),
          "the harness's choice equals ChooseBuy");
    ++seen.markets;
    seen.buyouts += choice.kind == BuyKind::Buyout ? 1 : 0;
    seen.bids += choice.kind == BuyKind::Bid ? 1 : 0;

    rule.overCeiling += OverCeiling(choice, market.offers, market.rich) ? 1 : 0;
    BuyChoice const doubled = ChooseVariant(market.offers, market.rich, BuyFault::DoubleCeiling);
    control.overCeiling += OverCeiling(doubled, market.offers, market.rich) ? 1 : 0;

    // 4: a poorer bot's ceiling is never higher, and it never pays more for the same auction
    rule.poorerPays += Ceiling(market.poorCeiling) > Ceiling(market.richCeiling) ? 1 : 0;
    BuyInput invertedRich = market.rich;
    BuyInput invertedPoor = market.poor;
    invertedRich.ceilingPerUnit = InvertedCeiling(market.richCeiling);
    invertedPoor.ceilingPerUnit = InvertedCeiling(market.poorCeiling);
    for (OfferInput const& offer : market.offers)
    {
        rule.poorerPays += Paid(ChooseBuy({offer}, market.poor)) > Paid(ChooseBuy({offer}, market.rich)) ? 1 : 0;
        control.poorerPays += Paid(ChooseBuy({offer}, invertedPoor)) > Paid(ChooseBuy({offer}, invertedRich)) ? 1 : 0;
    }

    rule.rankCost += RankCostFalls(market.offers, Rank(market.offers));
    control.rankCost += RankCostFalls(market.offers, RankVariant(market.offers, BuyFault::UnitPriceRank));

    std::vector<OfferInput> shuffled = market.offers;
    Shuffle(shuffled, dice.rng);
    rule.orderDepends += Equal(choice, ChooseBuy(shuffled, market.rich)) ? 0 : 1;
    rule.orderDepends += Equal(choice, ChooseBuy(market.offers, market.rich)) ? 0 : 1;
    control.orderDepends += Equal(ChooseVariant(market.offers, market.rich, BuyFault::PositionTie),
                                  ChooseVariant(shuffled, market.rich, BuyFault::PositionTie))
                                ? 0
                                : 1;

    for (BuyInput const& buyer : {market.rich, market.poor})
    {
        BuyChoice const taken = ChooseBuy(market.offers, buyer);
        rule.overPurse += Paid(taken) > buyer.spendable ? 1 : 0;
        control.overPurse += Paid(ChooseVariant(market.offers, buyer, BuyFault::DifferenceOnly)) > buyer.spendable;
        for (OfferInput const& offer : market.offers)
            seen.leaderBuyouts +=
                taken.kind == BuyKind::Buyout && offer.line.id == taken.auctionId && offer.line.bidder == buyer.ownGuid
                    ? 1
                    : 0;
    }
}

// AH5: the sale chance from the records (AuctionPricing.h SaleChance) recomposed, and broken variants for the controls.
// The kind's record is an input only for the fault that reads it (AH.42: the chance reads the item's own record)
enum class ChanceFault
{
    None,
    NoCurve,      // the rate times the hours, unbounded
    HoursCount,   // listing hours read as demand
    SaleAsHours,  // a sale read as unsold listing hours
    ShortRuns,    // a longer listing given a shorter time to sell
    KindCounts,   // the item's prior is its kind's rate, which the kind's unsold hours lower (the rule before AH.42)
    ItemLiteral   // the item's sales per listing hour without the starting rate as prior: it never drifts back
};

double ChanceVariant(AuctionIndex::Record item, AuctionIndex::Record kind, double hours, AuctionConfig const& config,
                     ChanceFault fault)
{
    double const even = static_cast<double>(std::max<std::uint32_t>(config.ChanceEvenHours, 1));
    if (fault == ChanceFault::SaleAsHours)
        item = {0.0, item.hours + item.sales * even};
    if (fault == ChanceFault::ShortRuns)
        hours = 2304.0 / hours;
    if (!(hours > 0.0))
        return 0.0;
    bool const kindCounts = fault == ChanceFault::KindCounts && !kind.Empty();
    if (item.Empty() && !kindCounts)
        return 1.0 - std::exp2(-hours / even);
    double const prior = static_cast<double>(std::max<std::uint32_t>(config.ChanceItemPriorHours, 1));
    double start = StartRate(config);
    if (kindCounts)
        start = (kind.sales + prior * start) / (kind.hours + prior);
    double rate = item.Empty() ? start : (item.sales + prior * start) / (item.hours + prior);
    if (fault == ChanceFault::ItemLiteral && item.hours > 0.0)
        rate = item.sales / item.hours;
    if (fault == ChanceFault::HoursCount)
        rate += item.hours * 1e-4;
    if (fault == ChanceFault::NoCurve)
        return rate * hours;
    return 1.0 - std::exp(-rate * hours);
}

struct ChanceTally
{
    int outside{0};     // C1: below 0 or above 1
    int hoursRaise{0};  // C2: unsold listing hours raised it
    int saleLowers{0};  // C3: a sale lowered it
    int hoursFall{0};   // C4: a longer listing got less
    int kindMoves{0};   // C5: the kind's record moved an item's chance
    int noDrift{0};     // C6: an item left alone did not return to the start as it decays
};

void SearchChanceOnce(Dice& dice, ChanceTally& rule, ChanceTally& control, int& recomposed)
{
    using AuctionIndex::Record;
    AuctionConfig config;
    config.ChanceEvenHours = dice.Range(6, 96);
    config.ChanceItemPriorHours = dice.Range(1, 500);
    Record const item = RandomRecord(dice);
    Record const kind = RandomRecord(dice);
    double const hours = dice.Real(0.5, 96.0);
    double const longer = hours + dice.Real(0.1, 96.0);
    double const unsold = dice.Real(0.5, 500.0);
    recomposed += SaleChance(item, hours, config) == ChanceVariant(item, {}, hours, config, ChanceFault::None) ? 0 : 1;
    auto tally = [&](ChanceTally& into, ChanceFault outsideFault, ChanceFault hoursFault, ChanceFault saleFault,
                     ChanceFault fallFault, ChanceFault kindFault, ChanceFault driftFault)
    {
        auto p = [&](Record const& i, Record const& k, double h, ChanceFault f)
        { return ChanceVariant(i, k, h, config, f); };
        double const at = p(item, kind, hours, outsideFault);
        into.outside += at < 0.0 || at > 1.0 ? 1 : 0;
        Record const itemUnsold{item.sales, item.hours + unsold};
        into.hoursRaise += p(itemUnsold, kind, hours, hoursFault) > p(item, kind, hours, hoursFault) ? 1 : 0;
        Record const itemSold{item.sales + 1.0, item.hours};
        into.saleLowers += p(itemSold, kind, hours, saleFault) < p(item, kind, hours, saleFault) ? 1 : 0;
        into.hoursFall += p(item, kind, longer, fallFault) < p(item, kind, hours, fallFault) ? 1 : 0;
        into.kindMoves += std::abs(p(item, kind, hours, kindFault) - p(item, {}, hours, kindFault)) > 1e-12 ? 1 : 0;
        // An item with hours and no further listings, weighed by 2^-k: never farther from the start than before, and
        // at it once forgotten all but 2^-40
        if (item.hours > 0.0)
        {
            double const start = p({}, {}, hours, driftFault);
            double last = 2.0;
            bool drifts = true;
            for (int k = 0; k <= 40; k += 4)
            {
                double const weight = std::exp2(-k);
                double const away =
                    std::abs(p({item.sales * weight, item.hours * weight}, {}, hours, driftFault) - start);
                drifts = drifts && away <= last + 1e-15;
                last = away;
            }
            into.noDrift += drifts && last < 1e-6 ? 0 : 1;
        }
    };
    tally(rule, ChanceFault::None, ChanceFault::None, ChanceFault::None, ChanceFault::None, ChanceFault::None,
          ChanceFault::None);
    tally(control, ChanceFault::NoCurve, ChanceFault::HoursCount, ChanceFault::SaleAsHours, ChanceFault::ShortRuns,
          ChanceFault::KindCounts, ChanceFault::ItemLiteral);
}

void SearchChance()
{
    ChanceTally rule;
    ChanceTally control;
    int recomposed = 0;
    int draws = 0;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 5);
        Dice dice{rng};
        for (int n = 0; n < 2000; ++n, ++draws)
            SearchChanceOnce(dice, rule, control, recomposed);
    }
    std::cout << "sale chance search: " << draws << " draws; counterexamples (rule / control): bounds " << rule.outside
              << "/" << control.outside << ", hours " << rule.hoursRaise << "/" << control.hoursRaise << ", sale "
              << rule.saleLowers << "/" << control.saleLowers << ", longer " << rule.hoursFall << "/"
              << control.hoursFall << ", kind " << rule.kindMoves << "/" << control.kindMoves << ", drift "
              << rule.noDrift << "/" << control.noDrift << "; recomposed off " << recomposed << '\n';
    Check(recomposed == 0, "the harness's sale chance equals SaleChance");
    Check(rule.outside == 0, "C1. the sale chance lies within 0..1");
    Check(control.outside > 0, "C1. control: the rate times the hours (caught)");
    Check(rule.hoursRaise == 0, "C2. listing hours without a sale never raise the chance");
    Check(control.hoursRaise > 0, "C2. control: listing hours read as demand (caught)");
    Check(rule.saleLowers == 0, "C3. a sale never lowers the chance");
    Check(control.saleLowers > 0, "C3. control: a sale read as unsold hours (caught)");
    Check(rule.hoursFall == 0, "C4. the chance never falls with the listing's hours");
    Check(control.hoursFall > 0, "C4. control: a longer listing given less time (caught)");
    Check(rule.kindMoves == 0, "C5. an item's chance reads its own record only: its kind's moves nothing (AH.42)");
    Check(control.kindMoves > 0,
          "C5. control: the kind's rate as the item's prior, lowered by its unsold hours (caught)");
    Check(rule.noDrift == 0, "C6. an item with no further listings returns toward the start as its record decays");
    Check(control.noDrift > 0, "C6. control: the item's rate without the starting rate as prior (caught)");
}

void SearchPricing()
{
    PriceTally rule;
    PriceTally control;
    PriceCoverage seen;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 2);
        Dice dice{rng};
        for (int w = 0; w < WORLDS_PER_SEED; ++w)
        {
            for (int a = 0; a < 6; ++a)
                SearchAsk(dice, rule, control, seen);
            for (int m = 0; m < 4; ++m)
                SearchMarket(dice, rule, control, seen);
        }
    }
    std::cout << "pricing search: " << seen.asks << " asks (" << seen.listed << " listed), " << seen.markets
              << " markets (" << seen.buyouts << " buyouts, " << seen.bids << " bids, " << seen.leaderBuyouts
              << " leader buyouts); counterexamples (rule / control): sell " << rule.belowSell << "/"
              << control.belowSell << ", worth " << rule.notWorth << "/" << control.notWorth << ", ceiling "
              << rule.overCeiling << "/" << control.overCeiling << ", poorer " << rule.poorerPays << "/"
              << control.poorerPays << ", rank " << rule.rankCost << "/" << control.rankCost << ", expiry "
              << rule.expiryRaises << "/" << control.expiryRaises << ", order " << rule.orderDepends << "/"
              << control.orderDepends << ", purse " << rule.overPurse << "/" << control.overPurse << '\n';
    Check(rule.belowSell == 0, "P1. no ask below the vendor sell total");
    Check(control.belowSell > 0, "P1. control: a held ask falls below it (caught)");
    Check(rule.notWorth == 0, "P2. every listing beats the vendor at its terms");
    Check(control.notWorth > 0, "P2. control: listing a held ask that beats the vendor alone (caught)");
    Check(rule.overCeiling == 0, "P3. no purchase above the ceiling");
    Check(control.overCeiling > 0, "P3. control: twice the ceiling (caught)");
    Check(rule.poorerPays == 0, "P4. a poorer bot never pays more for the same auction");
    Check(control.poorerPays > 0, "P4. control: an inverted factor (caught)");
    Check(rule.rankCost == 0, "P5. the offer that costs the need more never ranks first");
    Check(control.rankCost > 0, "P5. control: ranked by unit price (caught)");
    Check(rule.expiryRaises == 0, "P6. an expiry never raises the next ask");
    Check(control.expiryRaises > 0, "P6. control: a step taken back (caught)");
    Check(rule.orderDepends == 0, "P9. the same input, in any order, gives the same answer");
    Check(control.orderDepends > 0, "P9. control: ties kept in input order (caught)");
    Check(rule.overPurse == 0, "P10. the full price in hand, also for the leader");
    Check(control.overPurse > 0, "P10. control: the leader's own bid counted as in hand (caught)");
}

// ---- what a bot buys (WA4a): the index's short list, the buy list and a buying visit ----
using AuctionIndex::AuctionFacts;
std::string ChoiceText(BuyChoice const& choice, std::vector<OfferInput> const& offers);
constexpr std::uint64_t BUYER_GUID = 9;
constexpr std::int64_t MARKET_NOW = 1000000;
constexpr std::uint8_t BUYER_HOUSE = 7;

// One item's lots: varied lot sizes, often crowded by 20-stacks cheaper per unit than the rest
std::vector<AuctionFacts> RandomLots(Dice& dice, std::uint32_t item, std::uint32_t& nextId, std::uint32_t unit)
{
    constexpr std::uint32_t SIZES[] = {1, 2, 4, 5, 10, 12, 20};
    std::vector<AuctionFacts> lots;
    bool const crowded = dice.Pick(40);
    std::uint32_t const n = crowded ? dice.Range(6, 12) : dice.Range(0, 10);
    for (std::uint32_t i = 0; i < n; ++i)
    {
        AuctionFacts lot;
        lot.id = nextId++;
        lot.item = item;
        bool const big = crowded && i < 6;
        lot.count = big ? 20 : dice.Pick(70) ? SIZES[dice.Range(0, 6)] : dice.Range(1, 40);
        double const perUnit = unit * (big ? dice.Real(0.4, 0.8) : dice.Real(0.5, 2.0));
        double const price = std::max(1.0, perUnit * lot.count);
        lot.buyout = dice.Pick(15) ? 0 : static_cast<std::uint32_t>(price);
        lot.startBid = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(price * dice.Real(0.3, 1.0)));
        if (dice.Pick(40))
        {
            lot.bid = lot.startBid + dice.Range(0, lot.startBid / 2);
            if (lot.buyout && lot.bid >= lot.buyout)
                lot.bid = lot.startBid;
            lot.bidder = dice.Pick(25) ? BUYER_GUID : dice.Range(10, 1000);
        }
        lot.endTime = MARKET_NOW + (dice.Pick(50) ? dice.Range(60, 7200) : dice.Range(60, 172800));
        lot.houseId = dice.Pick(90) ? BUYER_HOUSE : 2;
        lots.push_back(lot);
    }
    return lots;
}

AuctionIndex::Snapshot Publish(std::vector<AuctionFacts> const& lots)
{
    AuctionIndex::Book book;
    for (AuctionFacts const& lot : lots)
        book.Add(lot);
    AuctionIndex::Snapshot snapshot;
    book.Fill(snapshot, MARKET_NOW, 7 * AuctionIndex::SECONDS_PER_DAY);
    return snapshot;
}

// The least line cost per unit of the need covered among the buyouts a bot takes (within the ceiling, in hand);
// covered 0: none
struct LineBest
{
    std::uint64_t cost{0};
    std::uint64_t covered{0};
};

LineBest BestBuyout(std::vector<AuctionFacts> const& lots, std::uint32_t need, std::uint64_t excess,
                    std::uint64_t ceiling, std::uint64_t spendable)
{
    LineBest best;
    for (AuctionFacts const& lot : lots)
    {
        OfferInput const offer{lot, need, excess};
        if (!lot.buyout || lot.buyout > spendable || !WithinCeiling(offer, ceiling, lot.buyout))
            continue;
        LineBest const here{LineCost(offer, lot.buyout), Covered(offer)};
        if (!best.covered || here.cost * best.covered < best.cost * here.covered)
            best = here;
    }
    return best;
}

bool SameBest(LineBest const& a, LineBest const& b)
{
    return !a.covered || !b.covered ? a.covered == b.covered : a.cost * b.covered == b.cost * a.covered;
}

// The controls: the old short list (the cheapest OFFER_LINES_MAX by unit), and that list with the lot of the least
// total buyout added
std::vector<AuctionFacts> UnitFive(std::vector<AuctionFacts> lots, bool withLeastTotal)
{
    auto key = [](AuctionFacts const& lot)
    {
        return lot.buyout ? std::make_tuple(false, AuctionIndex::UnitPrice(lot.buyout, lot.count), lot.id)
                          : std::make_tuple(true, AuctionIndex::UnitPrice(lot.bid ? lot.bid : lot.startBid, lot.count),
                                            lot.id);
    };
    std::sort(lots.begin(), lots.end(),
              [&key](AuctionFacts const& a, AuctionFacts const& b) { return key(a) < key(b); });
    std::size_t const keep = std::min(lots.size(), AuctionIndex::OFFER_LINES_MAX);
    std::vector<AuctionFacts> list(lots.begin(), lots.begin() + static_cast<std::ptrdiff_t>(keep));
    AuctionFacts const* least = nullptr;
    for (AuctionFacts const& lot : lots)
        if (lot.buyout && (!least || lot.buyout < least->buyout))
            least = &lot;
    if (withLeastTotal && least &&
        std::none_of(list.begin(), list.end(), [least](AuctionFacts const& lot) { return lot.id == least->id; }))
        list.push_back(*least);
    return list;
}

struct WidthTally
{
    int books{0};
    int needs{0};
    int wider{0};
    std::size_t longest{0};
    int rule{0};
    int unitFive{0};
    int leastTotal{0};
};

// The short list holds, for every need size, excess worth, ceiling and purse, a buyout as good as the whole book's
void SearchWidth(Dice& dice, WidthTally& tally)
{
    std::uint32_t nextId = 1;
    std::uint32_t const unit = dice.Range(1, 5000);
    std::vector<AuctionFacts> const lots = RandomLots(dice, 500, nextId, unit);
    AuctionIndex::Snapshot const snapshot = Publish(lots);
    AuctionIndex::ItemEntry const* entry = snapshot.Find(500);
    std::vector<AuctionFacts> const listed = entry ? entry->offers.cheapest : std::vector<AuctionFacts>{};
    std::vector<AuctionFacts> const five = UnitFive(lots, false);
    std::vector<AuctionFacts> const total = UnitFive(lots, true);
    ++tally.books;
    tally.wider += listed.size() > AuctionIndex::OFFER_LINES_MAX ? 1 : 0;
    tally.longest = std::max(tally.longest, listed.size());
    for (std::uint32_t const need : {1u, 4u, dice.Range(1, 40)})
    {
        std::uint64_t const excess = dice.Pick(50) ? 0 : dice.Range(0, unit);
        std::uint64_t const ceiling = dice.Pick(50) ? MAX_LOT_PRICE : dice.Range(1, 3 * unit);
        std::uint64_t const spendable = dice.Pick(50) ? MAX_LOT_PRICE : dice.Range(0, 30 * unit);
        LineBest const book = BestBuyout(lots, need, excess, ceiling, spendable);
        ++tally.needs;
        tally.rule += SameBest(BestBuyout(listed, need, excess, ceiling, spendable), book) ? 0 : 1;
        tally.unitFive += SameBest(BestBuyout(five, need, excess, ceiling, spendable), book) ? 0 : 1;
        tally.leastTotal += SameBest(BestBuyout(total, need, excess, ceiling, spendable), book) ? 0 : 1;
    }
}

// The buy list's pieces by hand, with the decisions printed
void CheckBuyListHand()
{
    std::cout << "buy list by hand:\n";
    std::vector<BuyLine> const lines =
        BuyList({LineOf(LineOwner::Gear, 801, 1, 90.0, 60.0, 0.5f, 0),
                 LineOf(LineOwner::Path, 802, 3, 600.0, -1.0, 3.0f, 0), BagLine(803, 5000, 0, {}),
                 UseLine(804, 4, 120, 100, 5, {}), UseLine(805, 0, 120, 100, 5, {}), UseLine(806, 4, 0, 100, 5, {})});
    for (BuyLine const& line : lines)
        std::cout << "  " << OwnerWord(line.owner) << " " << line.item << " x" << line.units << " ceiling "
                  << CeilingOf(line) << '\n';
    bool const ordered = lines.size() == 4 && lines[0].item == 804 && lines[1].item == 803 && lines[2].item == 802 &&
                         lines[3].item == 801;
    Check(ordered, "the buy list: use, bag, path, gear; a line without units or worth is dropped");
    Check(ordered && CeilingOf(lines[0]) == 100 && CeilingOf(lines[1]) == 5000 && CeilingOf(lines[2]) == 200 &&
              CeilingOf(lines[3]) == 120,
          "ceilings: use at the vendor's price under its worth, a bag at its worth, the path and gear stubs in value "
          "units over the factor");
    Check(CeilingOf(UseLine(807, 1, 80, 100, 0, {})) == 80 && CeilingOf(UseLine(808, 1, 120, 0, 0, {})) == 120,
          "a use line's ceiling is its worth under a dearer vendor or with none");
    Check(CeilingOf(BagLine(809, 5000, 0, {})) == 5000 && CeilingOf(BagLine(809, 5000, 0, {4.0f, 0.5f})) == 40000 &&
              CeilingOf(BagLine(809, 5000, 20000, {4.0f, 0.5f})) == 20000 &&
              CeilingOf(UseLine(809, 1, 120, 100, 0, {2.0f, 8.0f})) == 30,
          "AH.5: an unknown need pays at the reserve's share; a flush bot (share 1/8) eight times the bag's worth, at "
          "most a stocking vendor's price; a bot at a quarter of its reserve's weight (share 4) a quarter");

    // The skill path's lines (WA7b, AH8, WPC15): every wanted material, for its wanted units, its ceiling the cheapest
    // other way's cost where the auction sells it cheapest, what the path counted at the auction where that is the
    // only source, and the planned source's own cost for any other; none for a material none wanted
    struct PathMaterialRow
    {
        std::uint32_t item;
        std::uint32_t used;
        std::uint32_t wanted;
        std::uint8_t source;
        std::uint32_t otherCopperEach;
        std::uint32_t copperEach;
    };
    constexpr std::uint8_t AUCTION_KIND = 7;   // Materials::Kind::Auction
    CopperWeight const atReserve{0.5f, 0.5f};  // the need factor equal to the exchange: share 1
    std::vector<PathMaterialRow> const materials = {{820, 5, 5, AUCTION_KIND, 90, 60},
                                                    {821, 5, 5, 3, 0, 40},
                                                    {822, 9, 0, AUCTION_KIND, 90, 60},
                                                    {823, 2, 2, AUCTION_KIND, 0, 70}};
    auto const payoutOf = [](std::uint32_t) { return 4u; };
    auto const noVendor = [](std::uint32_t) { return 0u; };
    std::vector<BuyLine> const pathLines =
        BuyList(PathLines(materials, AUCTION_KIND, atReserve, [](std::uint32_t) { return 0u; }, payoutOf, noVendor));
    for (BuyLine const& line : pathLines)
        std::cout << "  path line " << line.item << " x" << line.units << " ceiling " << CeilingOf(line) << '\n';
    Check(pathLines.size() == 3 && pathLines[0].item == 820 && pathLines[0].units == 5 &&
              pathLines[0].owner == LineOwner::Path && CeilingOf(pathLines[0]) == 90 &&
              pathLines[0].excessUnitWorth == 4 && pathLines[1].item == 821 && CeilingOf(pathLines[1]) == 40 &&
              pathLines[2].item == 823 && pathLines[2].units == 2 && CeilingOf(pathLines[2]) == 70,
          "a path line for each wanted material: at most its other way's cost where the auction sells it cheapest, "
          "its own source's cost where another does, what the path counted where the auction is the only source");
    // AH8: an auction-only material's ceiling is the price the path counted, at any need factor. The path counts a
    // unit at its typical price x factor, shown as copper at the exchange (SkillPathRules.h CopperOf: rounded up); the
    // line takes that over the bot's factor. Controls: the rule before AH8 (no worth without another source) drops
    // the line; the counted copper read at factor 1 lets a bot short of gold pay twice the price and keeps a rich one
    // under it
    {
        constexpr std::uint32_t TYPICAL = 35;
        std::size_t wrong = 0;
        for (float const share : {0.1f, 0.5f, 1.0f, 2.0f, 4.0f})
        {
            CopperWeight const weight{0.25f, 0.25f * share};
            auto const counted = static_cast<std::uint32_t>(
                std::ceil(static_cast<double>(TYPICAL) * weight.factor / static_cast<double>(weight.exchange)));
            std::vector<BuyLine> const only = BuyList(PathLines(
                std::vector<PathMaterialRow>{{825, 4, 4, AUCTION_KIND, 0, counted}}, AUCTION_KIND, weight,
                [](std::uint32_t) { return 0u; }, payoutOf, noVendor));
            std::uint64_t const ceiling = only.empty() ? 0 : CeilingOf(only[0]);
            std::cout << "  auction-only path line at share " << share << ": counted " << counted << " c, ceiling "
                      << ceiling << " c (typical " << TYPICAL << ")\n";
            // the path keeps whole copper rounded up: the ceiling lies at most a copper over the share above it
            wrong += ceiling < TYPICAL || static_cast<double>(ceiling) > TYPICAL + 1.0 / share ? 1 : 0;
        }
        Check(!wrong,
              "an auction-only path line's ceiling is the typical price the path counted, at every need "
              "factor (" +
                  std::to_string(wrong) + " wrong)");
        // Economy ED5a's review: a price whose share comes out whole (5 c at a greedy bot's 0.2 is 1 c). The need
        // factor is a float, so the division back lost a copper and the line refused the very price the path counted
        std::size_t under = 0;
        std::size_t above = 0;
        for (float const exchange : {0.25f, 0.6f, 0.75f, 1.0f, 1.3f})
            for (float const share : {0.1f, 0.2f, 0.4f, 1.0f, 2.0f})
                for (std::uint32_t typical = 5; typical <= 5000; typical += 5)
                {
                    CopperWeight const weight{exchange, exchange * share};
                    auto const counted = static_cast<std::uint32_t>(
                        std::ceil(static_cast<double>(typical) * weight.factor / static_cast<double>(weight.exchange)));
                    std::uint64_t const ceiling = CeilingOf(PathLine(825, 4, counted, 0, weight, 4, 0));
                    under += ceiling < typical ? 1 : 0;
                    above += static_cast<double>(ceiling) > typical + 1.0 / share + 1.0 ? 1 : 0;
                }
        Check(!under && !above,
              "an auction-only path line pays the price the path counted, whatever the need factor's "
              "rounding (" +
                  std::to_string(under) + " under, " + std::to_string(above) + " above)");
        BuyLine const beforeRule = LineOf(LineOwner::Path, 825, 4, 0.0, -1.0, 1.0f, 4);
        Check(BuyList({beforeRule}).empty(),
              "control: the rule before AH8 (an auction-only material has no worth) drops the line (caught)");
        BuyLine const poorAtOne = LineOf(LineOwner::Path, 825, 4, TYPICAL * 2.0, -1.0, 1.0f, 4);
        BuyLine const richAtOne = LineOf(LineOwner::Path, 825, 4, std::ceil(TYPICAL * 0.1), -1.0, 1.0f, 4);
        Check(CeilingOf(poorAtOne) == TYPICAL * 2 && CeilingOf(richAtOne) < TYPICAL,
              "control: the counted copper at factor 1 pays twice the price at share 2 and stays under it at 0.1 "
              "(caught)");
    }
    // AH.19 (AH9b): a material a spawned vendor stocks is paid at most the vendor's price, at any need factor. The path
    // counts a vendor's unit at its price x the factor the bot had then (MaterialRules.h Bought, shown as copper at the
    // exchange, rounded up); a bot whose factor fell since reads that over its factor now, a multiple of the price.
    // Swept: the share then and now, the vendor as the other way or unseen by the path (auction-only). Control: the
    // same lines without the vendor's price pay that multiple
    {
        constexpr std::uint32_t VENDOR = 40;
        std::vector<float> const shares = {0.125f, 0.5f, 1.0f, 2.0f, 4.0f};  // exact in binary
        auto const vendorOf = [](std::uint32_t) { return VENDOR; };
        std::size_t over = 0;
        std::size_t notVendor = 0;
        std::size_t notLess = 0;
        std::size_t controlOver = 0;
        std::uint64_t flushCeiling = 0;
        std::uint64_t flushControl = 0;
        for (float const then : shares)
            for (float const now : shares)
                for (bool const vendorIsOther : {true, false})
                {
                    CopperWeight const weight{1.0f, now};
                    auto const counted = static_cast<std::uint32_t>(std::ceil(static_cast<double>(VENDOR) * then));
                    std::vector<PathMaterialRow> const row = {
                        {826, 3, 3, AUCTION_KIND, vendorIsOther ? counted : 0u, counted}};
                    auto const ceilingOf = [&](auto const& vendor)
                    {
                        std::vector<BuyLine> const lines =
                            BuyList(PathLines(row, AUCTION_KIND, weight, noVendor, payoutOf, vendor));
                        return lines.empty() ? std::uint64_t{0} : CeilingOf(lines[0]);
                    };
                    std::uint64_t const ceiling = ceilingOf(vendorOf);
                    std::uint64_t const control = ceilingOf(noVendor);
                    over += ceiling > VENDOR;
                    // as rich as when the path counted it or richer: the vendor's price; poorer: less
                    notVendor += now <= then && ceiling != VENDOR;
                    notLess += now > then && ceiling >= VENDOR;
                    controlOver += control > VENDOR;
                    if (then == 1.0f && now == 0.125f && vendorIsOther)
                    {
                        flushCeiling = ceiling;
                        flushControl = control;
                    }
                }
        std::cout << "  vendor-stocked path line (vendor " << VENDOR << " c), counted at the reserve, now at share "
                  << "1/8: ceiling " << flushCeiling << " c; control without the cap " << flushControl << " c\n";
        Check(!over && !notVendor && !notLess,
              "a vendor-stocked path material is paid at most the vendor's price at every share then and now, the "
              "price itself for a bot as rich as when its path counted it, less for a poorer one (" +
                  std::to_string(over) + " over, " + std::to_string(notVendor) + " not the price, " +
                  std::to_string(notLess) + " not less)");
        Check(controlOver > 0 && flushControl == VENDOR * 8,
              "control: without the vendor's price a bot richer than when its path counted pays above it, eight times "
              "from the reserve to share 1/8 (" +
                  std::to_string(controlOver) + " over, caught)");
    }
    // The kept path is older than the bags (WA7 review): 824's path uses 12 and wanted 7 with 5 held. A line asks for
    // what the bot lacks now, never for more than the path's want. Control: a rule that does not read the bags
    std::vector<PathMaterialRow> const kept = {{824, 12, 7, AUCTION_KIND, 90, 60}};
    auto const unitsHolding = [&](std::uint32_t heldNow, bool readsBags = true)
    {
        std::vector<BuyLine> const now = BuyList(PathLines(
            kept, AUCTION_KIND, atReserve, [=](std::uint32_t) { return readsBags ? heldNow : 0u; }, payoutOf,
            noVendor));
        return now.empty() ? 0u : now[0].units;
    };
    std::cout << "  path line 824 (uses 12, wanted 7) holding 5: x" << unitsHolding(5) << ", 9: x" << unitsHolding(9)
              << ", 12: x" << unitsHolding(12) << ", 40: x" << unitsHolding(40) << ", 0: x" << unitsHolding(0)
              << "; control holding 40 unread: x" << unitsHolding(40, false) << '\n';
    Check(unitsHolding(5) == 7 && unitsHolding(9) == 3 && unitsHolding(12) == 0 && unitsHolding(40) == 0,
          "a path line asks for the units the bot lacks now: none it has come to hold since the path was computed");
    Check(unitsHolding(0) == 7, "a path line never asks for more than the path's want, emptied bags or not");
    Check(unitsHolding(40, false) == 7,
          "control: a path line that does not read the bags buys 7 units of what the bot holds (caught)");
    BuyLine const atAuctionCost =
        PathLine(820, 5, 60, 0, atReserve, 4, 0);  // control: the ceiling from the auction's own cost
    Check(
        TypicalCopper(pathLines.empty() ? BuyLine{} : pathLines[0], 60) == 300 && TypicalCopper(atAuctionCost, 60) == 0,
        "typical 60 under the other way's 90: the path claims 300 for 5; control: a ceiling at the auction's own "
        "cost claims nothing (caught)");
    std::vector<BuyLine> const mixed = BuyList(
        {PathLine(820, 5, 60, 90, atReserve, 4, 0), BagLine(803, 5000, 0, {}), UseLine(804, 4, 120, 100, 5, {})});
    Check(mixed.size() == 3 && mixed[0].owner == LineOwner::Use && mixed[1].owner == LineOwner::Bag &&
              mixed[2].owner == LineOwner::Path,
          "a path line sorts after the use and bag lines");
    auto const owned = [](LineOwner owner, std::uint32_t item) { return LineOf(owner, item, 1, 100.0, -1.0, 1.0f, 0); };
    std::vector<BuyLine> const paid = BuyList(
        {owned(LineOwner::Buff, 1), owned(LineOwner::Glyph, 2), owned(LineOwner::Gear, 3), owned(LineOwner::Use, 4)});
    Check(paid.size() == 4 && paid[0].item == 4 && paid[1].item == 3 && paid[2].item == 2 && paid[3].item == 1,
          "a glyph is paid after the gear and before the buffs");
    Check(VisitPass(LineOwner::Use) == 0 && VisitPass(LineOwner::Path) == 0 && VisitPass(LineOwner::Glyph) == 1 &&
              VisitPass(LineOwner::Buff) == 2,
          "a visit decides the glyph lines after its first pass and before the buffs");
    BuyChoice unbought;
    unbought.kind = BuyKind::Skip;
    unbought.reason = AuctionWords::Reason::NoOffer;
    Check(IsUnmetAsk(unbought, LineOwner::Glyph, false) && OwnerWord(LineOwner::Glyph) == "glyph",
          "a glyph line without an offer is an unmet ask");

    BuyLine const use = lines.empty() ? BuyLine{} : lines[0];
    Check(TypicalCopper(use, 60) == 240 && WantedWorth(use, 60, 1000) == 160 && WantedWorth(use, 60, 130) == 80,
          "typical 60 under the ceiling 100: claims 240 for 4, worth 40 each, as many as the gold buys");
    Check(TypicalCopper(use, 100) == 0 && WantedWorth(use, 100, 1000) == 0 && TypicalCopper(use, 0) == 0 &&
              WantedWorth(use, 0, 1000) == 0,
          "typical at the ceiling or unknown: no claim, no worth");

    // The bot leads auction 1 (item 700, bid 300: the core took it from the purse) and auction 2 in another house
    std::vector<AuctionFacts> lots;
    auto lot = [&lots](std::uint32_t id, std::uint32_t item, std::uint32_t count, std::uint32_t bid,
                       std::uint32_t buyout, std::uint64_t bidder, std::uint8_t house)
    {
        AuctionFacts facts;
        facts.id = id;
        facts.item = item;
        facts.count = count;
        facts.startBid = bid ? bid : 1;
        facts.bid = bid;
        facts.buyout = buyout;
        facts.bidder = bidder;
        facts.endTime = MARKET_NOW + 3600;
        facts.houseId = house;
        lots.push_back(facts);
    };
    lot(1, 700, 1, 300, 900, BUYER_GUID, BUYER_HOUSE);
    lot(2, 701, 1, 50, 0, BUYER_GUID, 2);
    lot(3, 804, 4, 0, 380, 0, BUYER_HOUSE);  // the bot's own listing
    lot(4, 804, 4, 0, 390, 0, 2);            // another house
    lot(5, 804, 4, 0, 400, 0, BUYER_HOUSE);
    lot(6, 804, 4, 200, 600, BUYER_GUID, BUYER_HOUSE);
    AuctionIndex::Snapshot const snapshot = Publish(lots);
    AuctionIndex::ItemEntry const* entry = snapshot.Find(804);
    std::vector<std::uint32_t> const own = {3};
    std::vector<OfferInput> const offers =
        entry ? OffersFor(entry->offers, use, BUYER_HOUSE, own) : std::vector<OfferInput>{};
    Check(OpenBids(snapshot, BUYER_GUID) == 3, "open bids: the index's lines the bot leads, in any house");
    Check(offers.size() == 2 && offers[0].line.id == 5 && offers[1].line.id == 6 && offers[0].unitsNeeded == 4 &&
              offers[0].excessUnitWorth == 5,
          "the line's offers: this house only, without the bot's own auction");

    BuyInput buyer;
    buyer.spendable = Spendable(1500, 1000, 0);
    buyer.openBids = OpenBids(snapshot, BUYER_GUID);
    buyer.now = MARKET_NOW;
    buyer.ownGuid = BUYER_GUID;
    BuyChoice const bought = entry ? ChooseLine(entry->offers, use, BUYER_HOUSE, own, buyer) : BuyChoice{};
    std::cout << "  purse 1500 (the open bids already out of it), reserve 1000: " << ChoiceText(bought, offers) << '\n';
    Check(buyer.spendable == 500 && bought.kind == BuyKind::Buyout && bought.auctionId == 5 && bought.price == 400,
          "the open bids are not taken off the purse twice: 500 above the reserve buys auction 5 out for 400");
    BuyInput twice = buyer;
    twice.spendable = Spendable(1500, 1000, 550);
    Check(entry && ChooseLine(entry->offers, use, BUYER_HOUSE, own, twice).kind == BuyKind::Skip,
          "control: the open bids' 550 taken off again leaves nothing for it (caught)");
    Check(Spendable(1200, 1000, 300) == 0 && Spendable(900, 1000, 0) == 0,
          "the use items' held copper and a purse below the reserve leave nothing");

    // Auction 6: the bot leads with 200, buyout 600; the core takes only 400 but checks the full 600 in hand
    BuyLine dear = use;
    dear.ceiling = {200.0, -1.0, 1.0f};
    std::vector<OfferInput> const led = {{lots[5], 4, 0}};
    BuyInput short5 = buyer;
    short5.spendable = 500;
    short5.ceilingPerUnit = CeilingOf(dear);
    BuyInput full = short5;
    full.spendable = 600;
    BuyChoice const no = ChooseBuy(led, short5);
    BuyChoice const yes = ChooseBuy(led, full);
    Check(no.kind == BuyKind::Skip && no.reason == AuctionWords::Reason::Budget && yes.kind == BuyKind::Buyout &&
              yes.price == 600,
          "the leader's buyout needs its whole 600 above the reserve, not the 400 the core takes");
}

// WPC15 (WPC.27): a stretch's lacking units get a path line whatever their planned source, its ceiling what getting
// them otherwise costs this bot, its time included (the planned source's own cost), at most a stocking vendor's price,
// over the bot's share. A tailor that loots its linen at 40 c a unit (the kills' minutes) and lacks 12 buys a lot under
// 40 and none above; the units never exceed the lack; the visit pays only from the gold above what the bot keeps.
// Controls per invariant: the rule before WPC15 (auction-sourced lines only), a rule that reads no bags, a purse not
// read
void CheckPathLinesAnySource()
{
    struct Row
    {
        std::uint32_t item;
        std::uint32_t used;
        std::uint32_t wanted;
        std::uint8_t source;
        std::uint32_t otherCopperEach;
        std::uint32_t copperEach;
    };
    // Materials::Kind
    constexpr std::uint8_t BOUGHT = 1;
    constexpr std::uint8_t GATHERED = 2;
    constexpr std::uint8_t DROPPED = 6;
    constexpr std::uint8_t AUCTION = 7;
    constexpr std::uint32_t LINEN = 2589;
    CopperWeight const atReserve{0.5f, 0.5f};
    auto const nothingHeld = [](std::uint32_t) { return 0u; };
    auto const payoutOf = [](std::uint32_t) { return 1u; };
    auto const noVendor = [](std::uint32_t) { return 0u; };
    auto const linesOf = [&](std::vector<Row> const& rows, CopperWeight weight, auto const& held, auto const& vendor)
    { return BuyList(PathLines(rows, AUCTION, weight, held, payoutOf, vendor)); };
    auto const ceilingOf = [](std::vector<BuyLine> const& lines)
    { return lines.empty() ? std::uint64_t{0} : CeilingOf(lines[0]); };

    // (i) the looter's line, a gatherer's, none held in full or blocked; control: the rule before WPC15
    std::vector<Row> const looter = {{LINEN, 12, 12, DROPPED, 0, 40}};
    std::vector<BuyLine> const lines = linesOf(looter, atReserve, nothingHeld, noVendor);
    std::cout << "  looted linen (40 c a unit in kill minutes), lacking 12: " << lines.size() << " line, x"
              << (lines.empty() ? 0u : lines[0].units) << " ceiling " << ceilingOf(lines) << " c\n";
    Check(lines.size() == 1 && lines[0].item == LINEN && lines[0].units == 12 && lines[0].owner == LineOwner::Path &&
              ceilingOf(lines) == 40,
          "WPC15: a looted material the stretch lacks gets a path line at its own cost, for the units it lacks");
    Check(ceilingOf(linesOf({{LINEN, 12, 12, GATHERED, 0, 40}}, atReserve, nothingHeld, noVendor)) == 40,
          "WPC15: a gathered material too");
    Check(linesOf(
              looter, atReserve, [](std::uint32_t) { return 12u; }, noVendor)
                  .empty() &&
              linesOf({{LINEN, 12, 12, 0, 0, 0}}, atReserve, nothingHeld, noVendor).empty(),
          "WPC15: none for a material held in full, none for a blocked one");
    std::vector<Row> auctionSourced;
    for (Row const& row : looter)
        if (row.source == AUCTION)
            auctionSourced.push_back(row);
    Check(linesOf(auctionSourced, atReserve, nothingHeld, noVendor).empty(),
          "control: the rule before WPC15 (a line only where the auction sells cheapest) gives the looter none "
          "(caught)");

    // (ii) an offer under the bot's own cost is bought, one above is not; a poorer bot's minute is worth less copper,
    // a richer one's more (the income rule's share); the visit pays from the gold above what the bot keeps
    auto const choose = [&](std::uint32_t lotBuyout, std::vector<BuyLine> const& at, std::uint64_t spendable)
    {
        std::vector<AuctionFacts> lots(1);
        lots[0].id = 31;
        lots[0].item = LINEN;
        lots[0].count = 12;
        lots[0].startBid = lotBuyout;
        lots[0].buyout = lotBuyout;
        lots[0].endTime = MARKET_NOW + 3600;
        lots[0].houseId = BUYER_HOUSE;
        AuctionIndex::Snapshot const snapshot = Publish(lots);
        AuctionIndex::ItemEntry const* entry = snapshot.Find(LINEN);
        BuyInput buyer;
        buyer.spendable = spendable;
        buyer.now = MARKET_NOW;
        buyer.ownGuid = BUYER_GUID;
        return entry && !at.empty() ? ChooseLine(entry->offers, at[0], BUYER_HOUSE, {}, buyer) : BuyChoice{};
    };
    std::vector<BuyLine> const poorer = linesOf(looter, {0.5f, 1.0f}, nothingHeld, noVendor);
    std::vector<BuyLine> const richer = linesOf(looter, {1.0f, 0.5f}, nothingHeld, noVendor);
    BuyChoice const under = choose(12 * 30, lines, 100000);
    BuyChoice const above = choose(12 * 50, lines, 100000);
    BuyChoice const poorUnder = choose(12 * 30, poorer, 100000);
    BuyChoice const short5 = choose(12 * 30, lines, 300);
    std::cout << "  a lot of 12 at 30 c: " << (under.kind == BuyKind::Buyout ? "bought" : "skipped")
              << "; at 50 c: " << (above.kind == BuyKind::Buyout ? "bought" : "skipped")
              << "; ceilings at share 2 and 1/2: " << ceilingOf(poorer) << " and " << ceilingOf(richer)
              << " c; 300 c above the kept gold: " << (short5.kind == BuyKind::Buyout ? "bought" : "skipped") << '\n';
    Check(under.kind == BuyKind::Buyout && under.price == 360,
          "WPC15: a lot under the looter's own cost is bought out (under_ceiling)");
    Check(above.kind == BuyKind::Skip && above.reason == Reason::OverCeiling,
          "WPC15: a lot above the looter's own cost is not bought (over_ceiling)");
    Check(ceilingOf(poorer) == 20 && ceilingOf(richer) == 80 && poorUnder.kind == BuyKind::Skip,
          "WPC15: the own cost is paid at the bot's share (AH.19's income rule): a poorer bot pays at most 20 c, so "
          "the 30 c lot is over its ceiling; a richer one up to 80 c");
    Check(short5.kind == BuyKind::Skip && short5.reason == Reason::Budget,
          "WPC15: with 300 c above the gold it keeps, the 360 c lot is not bought (budget)");
    Check(choose(12 * 30, lines, 360).kind == BuyKind::Buyout,
          "control: the same lot with its price above the kept gold is bought (the purse decided, caught)");

    // (iii) the units never exceed the lack, at every source, use, want and holding; control: a rule that reads no
    // bags asks for more than the bot lacks
    std::size_t over = 0;
    std::size_t controlOver = 0;
    for (std::uint8_t const source : {BOUGHT, GATHERED, DROPPED, AUCTION})
        for (std::uint32_t const used : {5u, 12u, 30u})
            for (std::uint32_t wanted = 0; wanted <= used; ++wanted)
                for (std::uint32_t held = 0; held <= used + 5; ++held)
                {
                    std::vector<Row> const row = {{LINEN, used, wanted, source, source == AUCTION ? 90u : 0u, 40}};
                    std::uint32_t const lack = std::min(wanted, used > held ? used - held : 0u);
                    std::vector<BuyLine> const now =
                        linesOf(row, atReserve, [held](std::uint32_t) { return held; }, noVendor);
                    std::vector<BuyLine> const unread = linesOf(row, atReserve, nothingHeld, noVendor);
                    over += !now.empty() && now[0].units > lack;
                    over += now.empty() != (lack == 0);
                    controlOver += !unread.empty() && unread[0].units > lack;
                }
    Check(!over,
          "WPC15: a path line's units are the lack, never more, at every source (" + std::to_string(over) + " wrong)");
    Check(controlOver > 0, "control: a rule that reads no bags asks for more than the lack (" +
                               std::to_string(controlOver) + " over, caught)");

    // (iv) a vendor-stocked material keeps AH.19's cap at every share then and now; (v) an auction-only one keeps the
    // price its path counted. Control: the vendor's cap left out pays a flush bot above the vendor
    constexpr std::uint32_t VENDOR = 40;
    std::size_t vendorOver = 0;
    std::uint64_t flushControl = 0;
    for (float const then : {0.125f, 1.0f, 4.0f})
        for (float const now : {0.125f, 1.0f, 4.0f})
        {
            auto const counted = static_cast<std::uint32_t>(std::ceil(static_cast<double>(VENDOR) * then));
            std::vector<Row> const thread = {{2320, 6, 6, BOUGHT, 0, counted}};
            std::vector<BuyLine> const capped =
                linesOf(thread, {1.0f, now}, nothingHeld, [](std::uint32_t) { return VENDOR; });
            vendorOver += capped.empty() || ceilingOf(capped) > VENDOR;
            if (then == 1.0f && now == 0.125f)
                flushControl = ceilingOf(linesOf(thread, {1.0f, now}, nothingHeld, noVendor));
        }
    Check(!vendorOver, "WPC15: a vendor-stocked material's line is paid at most the vendor's price at every share (" +
                           std::to_string(vendorOver) + " wrong)");
    Check(flushControl == VENDOR * 8,
          "control: without the vendor's price a bot at share 1/8 pays eight times it (caught)");
    Check(ceilingOf(linesOf({{832, 4, 4, AUCTION, 0, 70}}, atReserve, nothingHeld, noVendor)) == 70,
          "WPC15: an auction-only material keeps the price its path counted");
}

// A buying visit's world: the buy list, the house's lots of its items (some the bot's own, some it leads), lots of
// another item it leads, and its purse
struct VisitWorld
{
    AuctionIndex::Snapshot snapshot;
    std::vector<BuyLine> lines;
    std::vector<std::uint32_t> own;
    std::uint64_t money{0};
    std::uint64_t reserve{0};
    std::uint64_t held{0};
    std::uint32_t openBidsMax{3};
};

VisitWorld RandomVisit(Dice& dice)
{
    VisitWorld world;
    std::uint32_t nextId = 1;
    std::vector<AuctionFacts> all;
    std::vector<BuyLine> lines;
    std::uint32_t const n = dice.Range(1, 4);
    for (std::uint32_t i = 0; i < n; ++i)
    {
        std::uint32_t const item = 600 + i;
        std::uint32_t const unit = dice.Range(1, 5000);
        std::uint32_t const units = dice.Pick(30) ? 1 : dice.Range(2, 20);
        auto copper = [&dice, unit](double low, double high)
        { return std::max<std::uint32_t>(1, static_cast<std::uint32_t>(unit * dice.Real(low, high))); };
        std::uint32_t const owner = dice.Range(0, 3);
        std::uint32_t const payout = dice.Pick(50) ? 0 : dice.Range(0, unit / 2);
        CopperWeight const weight{1.0f, static_cast<float>(dice.Real(0.05, 4.0))};
        if (owner == 0)
            lines.push_back(
                UseLine(item, units, copper(0.3, 3.0), dice.Pick(50) ? copper(0.5, 2.0) : 0, payout, weight));
        else if (owner == 1)
            lines.push_back(BagLine(item, copper(0.3, 3.0), dice.Pick(50) ? copper(0.5, 2.0) : 0, weight));
        else
        {
            float const factor = static_cast<float>(dice.Real(0.05, 20.0));
            double const getting = dice.Pick(50) ? copper(0.5, 2.0) * static_cast<double>(factor) : -1.0;
            lines.push_back(LineOf(static_cast<LineOwner>(owner), item, units,
                                   copper(0.3, 3.0) * static_cast<double>(factor), getting, factor, payout));
        }
        for (AuctionFacts lot : RandomLots(dice, item, nextId, unit))
        {
            if (dice.Pick(15))
            {
                world.own.push_back(lot.id);
                if (lot.bidder == BUYER_GUID)
                    lot.bidder = 11;
            }
            all.push_back(lot);
        }
    }
    for (AuctionFacts const& lot : RandomLots(dice, 700, nextId, 100))
        all.push_back(lot);
    world.snapshot = Publish(all);
    world.lines = BuyList(lines);
    world.money = dice.Range(0, 200000);
    world.reserve = dice.Pick(20) ? 0 : dice.Range(0, 150000);
    world.held = dice.Pick(50) ? 0 : dice.Range(0, 20000);
    world.openBidsMax = dice.Pick(80) ? 3 : dice.Range(0, 4);
    return world;
}

enum class VisitFault
{
    None,
    NoReserve,     // B2: the spendable gold counts the reserve
    BidsInHand,    // B3: the copper in the bot's open bids counted as in hand
    BidsFromZero,  // B4: open bids counted from the visit, not the index
    OwnOffers      // B5: the bot's own auctions left among the offers
};

struct VisitTally
{
    int belowReserve{0};
    int overPurse{0};
    int overCap{0};
    int ownAuction{0};
};

struct VisitSeen
{
    int visits{0};
    int lines{0};
    int buyouts{0};
    int bids{0};
    int leaderBuyouts{0};
    int capped{0};
};

// The visit as WA4b runs it: each line in order, the purse read again after each purchase (the core takes the copper)
void PlayVisit(VisitWorld const& world, VisitFault fault, VisitTally& tally, VisitSeen* seen)
{
    std::uint64_t money = world.money;
    std::uint32_t open = OpenBids(world.snapshot, BUYER_GUID);
    std::uint32_t counted = fault == VisitFault::BidsFromZero ? 0 : open;
    std::uint64_t inBids = 0;
    for (auto const& [item, entry] : world.snapshot.items)
        for (AuctionFacts const& line : entry.offers.cheapest)
            inBids += line.bidder == BUYER_GUID ? line.bid : 0;
    std::vector<std::uint32_t> const none;
    for (BuyLine const& line : world.lines)
    {
        AuctionIndex::ItemEntry const* entry = world.snapshot.Find(line.item);
        if (!entry)
            continue;
        std::uint64_t const spendable = Spendable(money, world.reserve, world.held);
        BuyInput buyer;
        buyer.spendable = fault == VisitFault::NoReserve    ? Spendable(money, 0, world.held)
                          : fault == VisitFault::BidsInHand ? spendable + inBids
                                                            : spendable;
        buyer.openBids = counted;
        buyer.openBidsMax = world.openBidsMax;
        buyer.now = MARKET_NOW;
        buyer.ownGuid = BUYER_GUID;
        BuyChoice const choice =
            ChooseLine(entry->offers, line, BUYER_HOUSE, fault == VisitFault::OwnOffers ? none : world.own, buyer);
        if (seen)
        {
            ++seen->lines;
            seen->capped += choice.kind == BuyKind::Skip && choice.reason == AuctionWords::Reason::BidCap ? 1 : 0;
        }
        if (choice.kind == BuyKind::Skip)
            continue;
        AuctionFacts const* lot = nullptr;
        for (AuctionFacts const& each : entry->offers.cheapest)
            lot = each.id == choice.auctionId ? &each : lot;
        if (!lot)
            continue;
        tally.overPurse += choice.price > spendable ? 1 : 0;
        tally.ownAuction += std::find(world.own.begin(), world.own.end(), choice.auctionId) != world.own.end() ? 1 : 0;
        tally.overCap += choice.kind == BuyKind::Bid && open >= world.openBidsMax ? 1 : 0;
        bool const leads = lot->bidder == BUYER_GUID;
        std::uint64_t taken = choice.price;
        if (choice.kind == BuyKind::Buyout && leads)
        {
            taken -= lot->bid;  // the core takes the difference from the leader
            --open;
            counted -= counted ? 1 : 0;
            inBids -= lot->bid;
        }
        else if (choice.kind == BuyKind::Bid)
        {
            ++open;
            ++counted;
            inBids += choice.price;
        }
        money = money > taken ? money - taken : 0;
        tally.belowReserve += money < world.reserve + world.held ? 1 : 0;
        if (seen)
        {
            seen->buyouts += choice.kind == BuyKind::Buyout ? 1 : 0;
            seen->bids += choice.kind == BuyKind::Bid ? 1 : 0;
            seen->leaderBuyouts += choice.kind == BuyKind::Buyout && leads ? 1 : 0;
        }
    }
}

// A line that names one auction (gear plan WG6) is offered that auction only; a line without one as before
void CheckNamedLine()
{
    std::vector<AuctionFacts> lots;
    auto lot = [&lots](std::uint32_t id, std::uint32_t buyout, std::uint8_t house)
    {
        AuctionFacts facts;
        facts.id = id;
        facts.item = 805;
        facts.count = 1;
        facts.startBid = buyout;
        facts.buyout = buyout;
        facts.endTime = MARKET_NOW + 3600;
        facts.houseId = house;
        lots.push_back(facts);
    };
    lot(11, 40, BUYER_HOUSE);
    lot(12, 70, BUYER_HOUSE);
    lot(13, 50, 2);             // another house
    lot(14, 60, BUYER_HOUSE);   // the bot's own listing
    lot(15, 400, BUYER_HOUSE);  // over the ceiling
    AuctionIndex::Snapshot const snapshot = Publish(lots);
    AuctionIndex::ItemEntry const* entry = snapshot.Find(805);
    AuctionIndex::CurrentOffers const offers = entry ? entry->offers : AuctionIndex::CurrentOffers{};
    std::vector<std::uint32_t> const own = {14};
    BuyLine any;
    any.item = 805;
    any.units = 1;
    any.ceiling = {100.0, -1.0, 1.0f};
    BuyInput buyer;
    buyer.spendable = 1000;
    buyer.now = MARKET_NOW;
    buyer.ownGuid = BUYER_GUID;
    auto named = [&any](std::uint32_t auctionId)
    {
        BuyLine line = any;
        line.auctionId = auctionId;
        return line;
    };

    std::vector<OfferInput> const open = OffersFor(offers, any, BUYER_HOUSE, own);
    BuyChoice const cheapest = ChooseLine(offers, any, BUYER_HOUSE, own, buyer);
    Check(open.size() == 3 && open[0].line.id == 11 && open[1].line.id == 12 && open[2].line.id == 15 &&
              cheapest.kind == BuyKind::Buyout && cheapest.auctionId == 11 && cheapest.price == 40,
          "a line that names no auction: this house's offers without the own one, the cheapest bought");
    std::vector<OfferInput> const one = OffersFor(offers, named(12), BUYER_HOUSE, own);
    BuyChoice const dearer = ChooseLine(offers, named(12), BUYER_HOUSE, own, buyer);
    Check(one.size() == 1 && one[0].line.id == 12 && dearer.kind == BuyKind::Buyout && dearer.auctionId == 12 &&
              dearer.price == 70,
          "a named line: offered only its auction and buys it although a cheaper one stands");
    for (std::uint32_t const id : {13u, 14u, 99u})
    {
        BuyChoice const none = ChooseLine(offers, named(id), BUYER_HOUSE, own, buyer);
        Check(OffersFor(offers, named(id), BUYER_HOUSE, own).empty() && none.kind == BuyKind::Skip &&
                  none.reason == AuctionWords::Reason::NoOffer,
              "a named auction in another house, the bot's own or not listed: no offer, auction " + std::to_string(id));
    }
    BuyChoice const over = ChooseLine(offers, named(15), BUYER_HOUSE, own, buyer);
    Check(over.kind == BuyKind::Skip && over.reason == AuctionWords::Reason::OverCeiling,
          "a named auction over the ceiling: skipped although a cheaper one is under it");

    BuyLine gear = any;
    gear.owner = LineOwner::Gear;
    Check(DecidedKey(any) == DecidedKey(gear) && DecidedKey(named(11)) != DecidedKey(named(12)) &&
              DecidedKey(named(11)) != DecidedKey(any),
          "decided: unnamed lines of one entry are one, each named auction its own");
}

// Economy ED5c: a town run's reagent at the visit, as AuctionVisit.cpp plays it: the path line raised to the run's
// units, one lot chosen, held (by mail), and the line opened again while the run lacks units
void CheckRunLines()
{
    struct Row
    {
        std::uint32_t item;
        std::uint32_t used;
        std::uint32_t wanted;
        std::uint8_t source;
        std::uint32_t otherCopperEach;
        std::uint32_t copperEach;
    };
    struct Visit
    {
        std::uint32_t lots{0};
        std::uint32_t held{0};
        std::uint32_t casts{0};
    };
    constexpr std::uint8_t AUCTION = 7;  // Materials::Kind::Auction
    constexpr std::uint32_t BAR = 2840;
    constexpr std::uint32_t PER_CAST = 4;
    constexpr std::uint32_t CASTS = 13;
    auto const visit = [&](std::vector<std::uint32_t> const& lotCopper, std::uint32_t casts, std::uint32_t held,
                           std::uint32_t wanted, std::uint64_t money)
    {
        std::vector<AuctionFacts> lots;
        for (std::uint32_t const copper : lotCopper)
        {
            AuctionFacts& lot = lots.emplace_back();
            lot.id = static_cast<std::uint32_t>(lots.size());
            lot.item = BAR;
            lot.count = 20;
            lot.startBid = lot.buyout = copper;
            lot.endTime = MARKET_NOW + 7200;
            lot.houseId = BUYER_HOUSE;
        }
        AuctionIndex::Snapshot const snapshot = Publish(lots);
        std::vector<Row> const path = {{BAR, 16, wanted, AUCTION, 0, 10}};
        std::vector<std::uint32_t> bought;
        Visit seen{0, held, casts};
        for (bool open = true; open;)
        {
            std::vector<BuyLine> const lines = BuyList(PathLines(
                path, AUCTION, {1.0f, 1.0f}, [&seen](std::uint32_t) { return seen.held; },
                [](std::uint32_t) { return 0u; }, [](std::uint32_t) { return 0u; },
                [&seen](std::uint32_t) { return WorldTravel::RunUnits(seen.casts, PER_CAST); }));
            if (lines.empty())
                break;
            BuyInput buyer;
            buyer.spendable = money;
            buyer.now = MARKET_NOW;
            buyer.ownGuid = BUYER_GUID;
            BuyChoice const choice =
                ChooseAtVisit(snapshot.Find(BAR)->offers, lines[0], BUYER_HOUSE, bought, buyer, CeilingOf(lines[0]));
            if (choice.kind != BuyKind::Buyout)
            {
                seen.casts = RunCastsLeft(seen.casts, PER_CAST, seen.held, 0);
                break;
            }
            ++seen.lots;
            seen.held += 20;
            money -= choice.price;
            bought.push_back(choice.auctionId);
            open = ReopensAfterBuyout(lines[0].owner, WorldTravel::RunUnits(seen.casts, PER_CAST) > seen.held);
        }
        return seen;
    };
    auto const words = [](Visit const& seen)
    {
        return " (" + std::to_string(seen.lots) + " lots, " + std::to_string(seen.held) + " held, " +
               std::to_string(seen.casts) + " casts)";
    };
    std::vector<std::uint32_t> const cheap(4, 100);
    Visit const run = visit(cheap, CASTS, 0, 16, 100000);
    Check(run.lots == 3 && run.held == 60 && run.casts == CASTS,
          "ED5c: a run that needs 52 units buys three lots of 20 past a path's want of 16, the fourth stays" +
              words(run));
    Visit const later = visit(cheap, CASTS, 20, 0, 100000);
    Check(later.lots == 2 && later.casts == CASTS,
          "ED5c: a run whose path wants no more units still buys what its casts lack" + words(later));
    Visit const plain = visit(cheap, 0, 0, 16, 100000);
    Check(plain.lots == 1, "ED5c control: a path line without a run takes one lot" + words(plain));
    Visit const dear = visit({100, 100, 300, 300}, CASTS, 0, 16, 100000);
    Visit const poor = visit(cheap, CASTS, 0, 16, 250);
    Check(dear.lots == 2 && dear.casts == 10 && poor.lots == 2 && poor.casts == 10,
          "ED5c: a third lot over the ceiling, or over the purse, leaves 40 units and 10 casts" + words(dear) +
              words(poor));
    Check(RunCastsLeft(CASTS, PER_CAST, 20, 32) == CASTS && RunCastsLeft(CASTS, PER_CAST, 3, 0) == 0 &&
              ReopensAfterBuyout(LineOwner::Quest, false) && !ReopensAfterBuyout(LineOwner::Use, true) &&
              !ReopensAfterBuyout(LineOwner::Gear, true),
          "ED5c: units planned at a vendor keep the casts; a quest's line opens again, no other owner's does");
}

void SearchBuying()
{
    CheckBuyListHand();
    CheckRunLines();
    CheckPathLinesAnySource();
    CheckNamedLine();
    WidthTally width;
    VisitTally rule;
    VisitSeen seen;
    std::array<VisitTally, 5> control{};
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 3);
        Dice dice{rng};
        for (int w = 0; w < WORLDS_PER_SEED; ++w)
        {
            SearchWidth(dice, width);
            VisitWorld const world = RandomVisit(dice);
            ++seen.visits;
            PlayVisit(world, VisitFault::None, rule, &seen);
            for (VisitFault const fault :
                 {VisitFault::NoReserve, VisitFault::BidsInHand, VisitFault::BidsFromZero, VisitFault::OwnOffers})
                PlayVisit(world, fault, control[static_cast<std::size_t>(fault)], nullptr);
        }
    }
    std::cout << "visit search: " << seen.visits << " visits, " << seen.lines << " lines (" << seen.buyouts
              << " buyouts, " << seen.bids << " bids, " << seen.leaderBuyouts << " leader buyouts, " << seen.capped
              << " skipped at the cap); counterexamples (rule / control): reserve " << rule.belowReserve << "/"
              << control[1].belowReserve << ", purse " << rule.overPurse << "/" << control[2].overPurse << ", cap "
              << rule.overCap << "/" << control[3].overCap << ", own " << rule.ownAuction << "/"
              << control[4].ownAuction << '\n';
    Check(seen.buyouts > 0 && seen.bids > 0 && seen.leaderBuyouts > 0 && seen.capped > 0,
          "the visits reach buyouts, bids, leader buyouts and the bid cap");
    Check(rule.belowReserve == 0, "B2. a visit never leaves the purse below the reserve and the use items' share");
    Check(control[1].belowReserve > 0, "B2. control: spendable gold that counts the reserve (caught)");
    Check(rule.overPurse == 0, "B3. never a bid or buyout whose full price exceeds the gold above the reserve");
    Check(control[2].overPurse > 0, "B3. control: the copper in open bids counted as in hand (caught)");
    Check(rule.overCap == 0, "B4. never more open bids than the cap, the index's own bids counted");
    Check(control[3].overCap > 0, "B4. control: open bids counted from the visit only (caught)");
    Check(rule.ownAuction == 0, "B5. never a bid or buyout on the bot's own auction");
    Check(control[4].ownAuction > 0, "B5. control: its own auctions left among the offers (caught)");
    std::cout << "short list search: " << width.books << " books, " << width.needs << " needs, " << width.wider
              << " lists past " << AuctionIndex::OFFER_LINES_MAX << " lines (longest " << width.longest
              << "); counterexamples (rule / cheapest five by unit / plus the least total): " << width.rule << "/"
              << width.unitFive << "/" << width.leastTotal << '\n';
    Check(width.rule == 0, "B1. the short list holds the whole book's best buyout for every line");
    Check(width.unitFive > 0, "B1. control: the cheapest five by unit miss a smaller lot (caught)");
    Check(width.leastTotal > 0, "B1. control: five by unit plus the least total still miss one (caught)");
}

// ---- the printed decisions ----
std::string Fixed(double value, int digits)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

std::string ChoiceText(BuyChoice const& choice, std::vector<OfferInput> const& offers)
{
    if (choice.kind == BuyKind::Skip)
        return "skip";
    char letter = '?';
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (offers[i].line.id == choice.auctionId)
            letter = static_cast<char>('A' + i);
    return std::string(choice.kind == BuyKind::Buyout ? "buyout " : "bid ") + letter + " " + Money(choice.price);
}

struct SampleItem
{
    std::uint32_t id;
    char const* name;
    std::uint32_t count;
    std::uint32_t sellPrice;  // planted when the fixture lacks the item
    std::uint64_t reference;
};

void PrintAsks(std::vector<SampleItem> const& items, AuctionConfig const& config)
{
    std::cout << "## Asks\n\nSituations: *reference* (no trades, not at the auctioneer) and *market* (typical price "
                 "1.2 x reference from 5 sales; the item's record 5 sales in 144 listing hours). Both away from the "
                 "auctioneer, so the ask is the belief.\n\n";
    std::cout << "| item | count | house | situation | V | reference/u | typical/u | p | floor | ask | "
                 "start bid | hours | deposit | cut | net if sold | expected | decision | reason |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (SampleItem const& item : items)
        for (int house = 0; house < 2; ++house)
            for (int market = 0; market < 2; ++market)
            {
                AskInput in = Lot(item.count, item.sellPrice, house ? GOBLIN_FEES : FACTION_FEES);
                in.reference = item.reference;
                if (market)
                {
                    in.typical.unitPrice =
                        static_cast<std::uint32_t>(std::max<std::uint64_t>(item.reference * 6 / 5, 1));
                    in.typical.sample = 5;
                    in.itemRecord = {5.0, 144.0};
                }
                AskResult const r = Ask(in, config);
                std::cout << "| " << item.name << " | " << item.count << " | "
                          << (house ? "goblin 25/15" : "faction 5/5") << " | " << (market ? "market" : "reference")
                          << " | " << in.vendorPayout << " | " << item.reference << " | "
                          << (market ? std::to_string(in.typical.unitPrice) : "-") << " | " << Fixed(r.p, 2) << " | "
                          << (r.floor == NEVER_LISTS ? "never" : Money(r.floor)) << " | " << Money(r.ask) << " | "
                          << Money(r.startBid) << " | " << r.hours << " | " << r.deposit << " | " << r.cut << " | "
                          << Money(r.ask - r.cut) << " | " << Fixed(r.expected, 1) << " | "
                          << (r.kind == AskResult::Kind::List ? "post" : "hold") << " | "
                          << AuctionWords::ReasonWord(r.reason) << " |\n";
            }
}

void PrintPays(std::vector<SampleItem> const& items, Table const& table)
{
    std::cout << "\n## Pays\n\nBots: neutral traits, reserve = level^2 x 15 copper (the goal model harness's "
                 "ReserveAt), money 1.2 x the reserve (poor) or 4 x (rich); spendable = money above the reserve "
                 "(below it a bot spends nothing). Worth planted at 1.5 x the reference value in neutral value "
                 "units; getting: a vendor's price x factor for what a vendor always stocks, else the reference value "
                 "in neutral value units (a typical bot's own getting cost). Offers for a need of the sample count: "
                 "A a lot of the need at 1.1 x reference; B three times the lot at 0.95 x reference per unit (the "
                 "excess worth its vendor payout); C a bid-only lot of the need, start bid 0.9 x reference per unit, "
                 "ending in 1 h.\n\n";
    std::cout << "| bot | spendable | item | worth value/u | getting value/u | factor | ceiling/u | offers | choice | "
                 "why |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|---|\n";
    for (std::uint32_t const level : {15u, 30u, 45u})
        for (int rich = 0; rich < 2; ++rich)
        {
            std::uint64_t const reserve = static_cast<std::uint64_t>(level) * level * 15;
            Planner::Snapshot bot;
            bot.level = static_cast<std::uint8_t>(level);
            bot.money = static_cast<std::uint32_t>(rich ? reserve * 4 : reserve * 6 / 5);
            Planner::Goals::Need const need = Planner::Goals::NeedFor(
                bot, Planner::Goals::Weights{}, reserve, Planner::Goals::BandEarnCopperPerMinute(bot.level));
            std::uint64_t const spendable = bot.money > reserve ? bot.money - reserve : 0;
            for (SampleItem const& item : items)
            {
                ItemInput const* input = table.Input(item.id);
                double const vendor = input ? VendorPrice(*input) : 0.0;
                double const reference = static_cast<double>(item.reference);
                double const worth = 1.5 * reference * need.exchange;
                double const getting = vendor > 0.0 ? vendor * need.factor : reference * need.exchange;
                std::uint64_t const ceiling = Ceiling({worth, getting, need.factor});
                std::uint32_t const count = item.count;
                std::uint32_t const unit = static_cast<std::uint32_t>(item.reference);
                OfferInput const a =
                    Offer(1, count, std::max(1u, unit * count * 11 / 10), count, item.sellPrice, SECONDS_24H);
                OfferInput const b =
                    Offer(2, 3 * count, std::max(1u, unit * 3 * count * 95 / 100), count, item.sellPrice, SECONDS_24H);
                OfferInput c = Offer(3, count, 0, count, item.sellPrice, 3600);
                c.line.startBid = std::max(1u, unit * count * 9 / 10);
                std::vector<OfferInput> const offers = {a, b, c};
                BuyChoice const choice = ChooseBuy(offers, Wallet(ceiling, spendable));
                std::string const why = choice.kind == BuyKind::Buyout ? "in reach"
                                        : choice.kind == BuyKind::Bid && choice.reason == Reason::NoOffer
                                            ? "no buyout"
                                            : std::string(AuctionWords::ReasonWord(choice.reason));
                std::cout << "| L" << level << (rich ? " rich" : " poor") << " | " << Money(spendable) << " | "
                          << item.name << " | " << Fixed(worth, 0) << " | " << Fixed(getting, 0) << " | "
                          << Fixed(need.factor, 2) << " | " << Money(ceiling) << " | A " << count << " @ "
                          << Money(a.line.buyout) << ", B " << 3 * count << " @ " << Money(b.line.buyout) << ", C bid "
                          << Money(c.line.startBid) << " | " << ChoiceText(choice, offers) << " | " << why << " |\n";
            }
        }
}

void Decisions(Table const& table)
{
    AuctionConfig const config;
    std::vector<SampleItem> items = {{2589, "Linen Cloth", 20, 13, 0},       {2770, "Copper Ore", 10, 5, 0},
                                     {2840, "Copper Bar", 10, 10, 0},        {929, "Healing Potion", 5, 75, 0},
                                     {4496, "Small Brown Pouch", 1, 125, 0}, {2234, "Nightwalker Armor", 1, 1806, 0}};
    std::string planted;
    for (SampleItem& item : items)
    {
        ItemReference const* row = table.Find(item.id);
        ItemInput const* input = table.Input(item.id);
        if (row && input)
        {
            item.reference = row->copper;
            item.sellPrice = input->sellPrice;
            continue;
        }
        item.reference = 4ull * item.sellPrice;
        planted += std::string(planted.empty() ? "" : ", ") + item.name;
    }
    std::cout << "\n<!-- decisions -->\n# Asking and paying: the printed decisions (auction house WA2b)\n\n";
    std::cout << "- Printed by tests/auction-rules-selftest.cpp from AuctionPricing.h; reference values from the "
                 "fixture table above"
              << (planted.empty() ? "" : " (planted at 4 x the sell price: " + planted + ")") << ".\n";
    std::cout << "- Fees: the faction houses' row (Alliance 2, Horde 6) deposit 5 % cut 5 % at rates 1 (our "
                 "configs); the goblin row (7) as the client data has it, deposit 25 % cut 15 %, for contrast. With "
                 "AllowTwoSide.Interaction.Auction every auctioneer uses row 7, which WA1a's world SQL makes 5/5 "
                 "once applied (WA3b). The core's formulas in binary32, the 100-copper minimum deposit.\n";
    std::cout << "- [E] Sale chance p = 1 - e^(-rate x hours) over the listing's real hours; rate = the item's sales "
                 "per listing hour, a starting rate (even odds at "
              << config.ChanceEvenHours << " h) standing in for its first " << config.ChanceItemPriorHours
              << " hours (AH.42: its own record only); records weighed by recency: 1/2 at 24 h without a record. "
              << "The queue rule (AH10): the belief, the typical price else the reference value, lowered "
              << config.RelistStepPercent << " % by each expiry; the listing's length by the market's state (12 h "
              << "scarce, 24 h plenty, 48 h slow); at the auctioneer a copper under the lots ahead that do not sell "
              << "in time, a step above the belief on an empty shelf, away the belief; relist limit "
              << config.RelistLimit << "; the start bid the belief within the floor and the ask.\n";
    std::cout << "- Floor: the highest of the lowest ask worth listing (p x (ask - cut) + (1 - p) x (V - deposit) > V "
                 "at the listing's chance and length), the keep worth and the vendor sell total. V here is the "
                 "template sell total (unworn). An ask below the floor makes the bot hold (keep, bank or vendor: the "
                 "caller's choice).\n";
    std::cout << "- [E] Ceiling per unit: min(worth, getting) / need factor, in copper. Within it: the line cost (the "
                 "price less the vendor payout of the units beyond the need) at most the ceiling x the units of the "
                 "need the lot covers. Offers ranked by line cost per unit covered, then unit price, then id. Bids "
                 "only on auctions ending within "
              << BID_PATIENCE_SECONDS / 3600 << " h, at most " << config.OpenBidsMax << " open bids; a bot never "
              << "raises an auction it leads; the whole price must be above the reserve.\n\n";
    PrintAsks(items, config);
    PrintPays(items, table);
    std::cout << "<!-- /decisions -->\n";
}

// ---- the real data: the table for the user ----
std::string ReadFile(std::string const& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string Words(std::string const& line, std::string const& after)
{
    std::size_t const at = line.find(after);
    if (at == std::string::npos)
        return "?";
    std::size_t const start = at + after.size();
    return line.substr(start, line.find(' ', start) - start);
}

// AH14a: a first lot of a node good as stock. A full stack at the starting sale chance (no typical price, no records),
// the faction houses' fees at the server's time and deposit rates (1/6), the row's reference value
constexpr std::uint32_t FIRST_LOT_UNITS = 20;
constexpr float SERVER_CLOCK_RATE = 1.0f / 6.0f;

struct FirstLot
{
    std::uint32_t worth{0};
    std::uint64_t payout{0};
    char const* cause{"-"};  // the floor term that won when the lot is no stock
};

// The faction houses' fees at the server's time and deposit rates
Fees ServerClockFees()
{
    Fees clock = FACTION_FEES;
    clock.rates.time = SERVER_CLOCK_RATE;
    clock.rates.deposit = SERVER_CLOCK_RATE;
    return clock;
}

// Bot `bot` of `bots`'s greed, spread evenly over [-1, 1] as the market simulation spreads it
double SpreadGreed(std::uint64_t bot, std::uint64_t bots)
{
    return -1.0 + 2.0 * static_cast<double>(bot - 1) / static_cast<double>(bots - 1);
}

// AH14b: of 1,000 bots, those whose first lot of the good is stock at the made-up price (SellerDraw's factor)
constexpr std::uint64_t MADE_UP_BOTS = 1000;
constexpr std::int64_t MADE_UP_NOW = 1796840915;

std::uint32_t MadeUpStockOf(ItemReference const& row, ItemInput const& item)
{
    Fees const clock = ServerClockFees();
    AuctionConfig const live = AtClock({}, clock);
    AskInput in = Lot(FIRST_LOT_UNITS, item.sellPrice, clock);
    in.reference = row.copper;
    std::uint32_t stock = 0;
    for (std::uint64_t bot = 1; bot <= MADE_UP_BOTS; ++bot)
    {
        in.beliefFactor = SellerDraw(bot, SpreadGreed(bot, MADE_UP_BOTS), MADE_UP_NOW, item.id, in);
        stock += StockWorth(in, live) > in.vendorPayout ? 1 : 0;
    }
    return stock;
}

FirstLot FirstLotOf(ItemReference const& row, ItemInput const& item)
{
    Fees const clock = ServerClockFees();
    AuctionConfig const live = AtClock({}, clock);
    AskInput in = Lot(FIRST_LOT_UNITS, item.sellPrice, clock);
    in.reference = row.copper;
    FirstLot lot;
    lot.worth = StockWorth(in, live);
    lot.payout = in.vendorPayout;
    if (lot.worth > lot.payout)
        return lot;
    AskResult const result = Ask(in, live);
    if (result.floor == NEVER_LISTS)
        lot.cause = "never lists";
    else if (BeliefAsk(in, live) <= SellTotal(in))
        lot.cause = "sell total";
    else if (result.p > 0.0 &&
             (1.0 - result.p) * static_cast<double>(result.deposit) / result.p > static_cast<double>(lot.payout))
        lot.cause = "deposit";
    else
        lot.cause = "vendor payout";
    return lot;
}

constexpr std::uint32_t SHAPE_FLOOR_LISTED = 40;  // the print's list of shaped rows at their sell price

// A kept trade good a gathering node of the index yields
bool NodeGood(ItemReference const& row, ItemInput const& item)
{
    return (row.sources & SOURCE_NODES) && item.classId == CLASS_TRADE;
}

void NodeGoods(Table const& table, RecipeIndex const& index)
{
    std::uint32_t goods = 0;
    std::uint32_t stock = 0;
    std::uint32_t under = 0;
    std::uint32_t everyBot = 0;
    std::ostringstream rows;
    for (ItemReference const& row : table.rows)
    {
        ItemInput const& item = *table.Input(row.id);
        if (!NodeGood(row, item))
            continue;
        FirstLot const lot = FirstLotOf(row, item);
        bool const isStock = lot.worth > lot.payout;
        std::uint32_t const madeUp = MadeUpStockOf(row, item);
        ++goods;
        stock += isStock ? 1 : 0;
        under += row.copper > item.sellPrice ? 0 : 1;
        everyBot += madeUp == MADE_UP_BOTS ? 1 : 0;
        rows << "| " << item.id << " | " << item.name << " | " << row.copper << " | " << BasisWord(row.basis) << " | "
             << item.sellPrice << " | " << item.buyPrice
             << (item.buyCount > 1 ? "/" + std::to_string(item.buyCount) : "") << " | " << lot.worth << " | "
             << lot.payout << " | " << (isStock ? "yes" : "no") << " | " << lot.cause << " | " << madeUp << " |\n";
    }
    std::cout << "\n<!-- node goods -->\n# The node goods and a first lot (auction house AH14a)\n\n";
    std::cout << "- A node good: a kept row a gathering node of the recipe index yields (sources & nodes), item class "
              << CLASS_TRADE << ". " << goods << " node goods, " << stock << " stock at a first lot.\n";
    std::cout << "- A first lot: " << FIRST_LOT_UNITS
              << " units at the reference value, the starting sale chance, faction fees at time and deposit rates "
                 "1/6; stock when StockWorth beats the vendor payout.\n";
    std::cout << "- made-up: of " << MADE_UP_BOTS
              << " bots (greed spread over [-1, 1]), those whose first lot is stock at the made-up price (AH14b); "
              << everyBot << " node goods stock for every bot.\n\n";
    std::cout << "| id | name | copper | basis | sell | buy | StockWorth | payout | stock | cause | made-up |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|---|---|\n" << rows.str() << "<!-- /node goods -->\n";
    Check(goods > 0 && under == 0, "the real table: every node good above its sell price");

    // The rows the shape values (no recipe, no vendor stock, not poor) that still lie at their sell price: listed
    std::uint32_t atFloor = 0;
    std::uint32_t nodeAtFloor = 0;
    std::ostringstream listed;
    for (ItemReference const& row : table.rows)
    {
        ItemInput const& item = *table.Input(row.id);
        if (item.quality == QUALITY_POOR || item.vendorStocked || !index.MadeBy(row.id).empty() ||
            row.copper > item.sellPrice)
            continue;
        ++atFloor;
        nodeAtFloor += NodeGood(row, item) ? 1 : 0;
        if (atFloor <= SHAPE_FLOOR_LISTED)
            listed << "  - " << item.id << ' ' << item.name << ": " << row.copper << " (sell " << item.sellPrice
                   << ", buy " << item.buyPrice << ", q " << item.quality << ", ilvl " << item.itemLevel << ")\n";
    }
    std::cout << "\n- Shaped rows at their sell price (not poor, not stocked, no recipe): " << atFloor
              << (atFloor > SHAPE_FLOOR_LISTED ? ", the first listed" : "") << "\n"
              << listed.str();
    Check(nodeAtFloor == 0, "the real table: no node good among the shaped rows at their sell price");
}

// The economy reference's production lots (craft_processing.json, read 2026-12-10): per cast the units made and the
// reagents consumed, each the case's expected count over its three casts. Never taken from the index under test.
// A varying yield (3950: 2 to 4) is a range: the index keeps one roll of it
struct LotCase
{
    std::uint32_t spell;
    std::uint32_t product;
    std::uint32_t yieldLeast;
    std::uint32_t yieldMost;
    std::array<std::pair<std::uint32_t, std::uint32_t>, 4> reagents;  // item, count; unused slots zero
};

constexpr LotCase LOT_CASES[] = {
    {2152, 2304, 1, 1, {{{2318, 1}}}},
    {2167, 2315, 1, 1, {{{2319, 4}, {2321, 2}, {4340, 1}}}},
    {2329, 2454, 1, 1, {{{2449, 1}, {765, 1}, {3371, 1}}}},
    {2330, 118, 1, 1, {{{2447, 1}, {765, 1}, {3371, 1}}}},
    {2657, 2840, 1, 1, {{{2770, 1}}}},
    {2659, 2841, 2, 2, {{{2840, 1}, {3576, 1}}}},
    {2660, 2862, 1, 1, {{{2835, 1}}}},
    {2881, 2318, 1, 1, {{{2934, 3}}}},
    {2963, 2996, 1, 1, {{{2589, 2}}}},
    {3275, 1251, 1, 1, {{{2589, 1}}}},
    {3276, 2581, 1, 1, {{{2589, 2}}}},
    {3307, 3575, 1, 1, {{{2772, 1}}}},
    {3447, 929, 1, 1, {{{2453, 1}, {2450, 1}, {3372, 1}}}},
    {3501, 3835, 1, 1, {{{3575, 6}, {2605, 1}}}},
    {3755, 4238, 1, 1, {{{2996, 3}, {2320, 3}}}},
    {3813, 4245, 1, 1, {{{4305, 3}, {4234, 2}, {2321, 3}}}},
    {3839, 4305, 1, 1, {{{4306, 4}}}},
    {3918, 4357, 1, 1, {{{2835, 1}}}},
    {3922, 4359, 1, 1, {{{2840, 1}}}},
    {3923, 4360, 2, 2, {{{2840, 1}, {4359, 1}, {4357, 2}, {2589, 1}}}},
    {3950, 4380, 2, 4, {{{4377, 2}, {2841, 3}, {4404, 1}}}},
    {3973, 4404, 5, 5, {{{2842, 1}}}},
    {7421, 6218, 1, 1, {{{6217, 1}, {10940, 1}, {10938, 1}}}},
    {7751, 6290, 1, 1, {{{6291, 1}}}},
    {7928, 6450, 1, 1, {{{4306, 1}}}},
    {25255, 20816, 1, 1, {{{2840, 2}}}},
    {25618, 20966, 1, 1, {{{1529, 1}, {20963, 2}}}},
    {52843, 39469, 1, 1, {{{39151, 2}}}},
    {53462, 39774, 1, 1, {{{39334, 2}}}},
    {53831, 39900, 1, 1, {{{36917, 1}}}},
    {56955, 40913, 1, 1, {{{39774, 1}, {39354, 1}}}},
};

// exchange-cash-vs-opportunity: six owned Linen Cloth forgo 78 copper at a vendor, so the bag counts them at no less
constexpr std::uint32_t ITEM_LINEN_CLOTH = 2589;
constexpr std::uint32_t ITEM_LINEN_BAG = 4238;
constexpr std::uint32_t ITEM_GREATER_MAGIC_ESSENCE = 10939;  // exchange-essence's join
constexpr std::uint32_t BAG_CLOTH = 6;
constexpr std::uint64_t BAG_CLOTH_VENDOR = 78;

void EconomyCases(Table const& table, RecipeIndex const& index)
{
    std::size_t met = 0;
    for (LotCase const& lot : LOT_CASES)
    {
        std::map<std::uint32_t, std::uint32_t> expected;
        for (auto const& [item, count] : lot.reagents)
            if (item)
                expected[item] = count;
        bool ok = false;
        for (std::size_t const at : index.MadeBy(lot.product))
        {
            Recipes::Recipe const& recipe = index.Recipes()[at];
            if (recipe.spell != lot.spell)
                continue;
            std::map<std::uint32_t, std::uint32_t> counted;
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                counted[reagent.item] += reagent.count;
            std::uint32_t const yield = std::max<std::uint32_t>(recipe.productCount, 1);
            ok = counted == expected && yield >= lot.yieldLeast && yield <= lot.yieldMost;
        }
        Check(ok, "craft_processing.recipe_" + std::to_string(lot.spell) + ": the case's reagents and yield per cast");
        met += ok ? 1 : 0;
    }
    ItemReference const* cloth = table.Find(ITEM_LINEN_CLOTH);
    ItemReference const* bag = table.Find(ITEM_LINEN_BAG);
    bool const counted = cloth && bag && bag->basis == Basis::Made &&
                         static_cast<std::uint64_t>(cloth->copper) * BAG_CLOTH >= BAG_CLOTH_VENDOR &&
                         bag->copper >= static_cast<std::uint64_t>(cloth->copper) * BAG_CLOTH;
    Check(counted, "exchange-cash-vs-opportunity: the bag counts its owned cloth at the cloth's reference");
    std::cout << "\neconomy cases: " << met << " of " << std::size(LOT_CASES) << " production lots met; linen cloth "
              << (cloth ? cloth->copper : 0) << ", linen bag " << (bag ? bag->copper : 0) << "; recipes making item "
              << ITEM_GREATER_MAGIC_ESSENCE
              << " (exchange-essence): " << index.MadeBy(ITEM_GREATER_MAGIC_ESSENCE).size() << '\n';
}

// AH.41: the gathered goods a recipe also makes, with their shape, recipe value and pick, and the leather chain
constexpr std::array<std::uint32_t, 5> LEATHER_CHAIN = {2318, 2319, 4234, 4304, 8170};  // Light to Rugged
// The planner's probe (scratchpad/auction-house-2/ah14a/planner/probe.out): the goods valued by the shape
constexpr std::array<std::uint32_t, 12> PROBE_AT_SHAPE = {2318,  2319,  4234,  4304,  8170,  21887,
                                                          22449, 22573, 22574, 33568, 36934, 39690};
constexpr std::uint32_t RUGGED_LEATHER = 8170;
constexpr std::uint64_t RUGGED_LEATHER_PROBE = 3029;

std::string SourceLetters(std::uint8_t sources)
{
    std::string letters;
    letters += sources & SOURCE_NODES ? "n" : "";
    letters += sources & SOURCE_SKIN ? "s" : "";
    letters += sources & SOURCE_PROCESS ? "y" : "";
    letters += sources & SOURCE_VENDOR ? "v" : "";
    return letters;
}

void GatheredMade(Table const& table, RecipeIndex const& index)
{
    Valuer const valuer(table.inputs, index);
    std::ostringstream rows;
    std::vector<std::uint32_t> atShape;
    auto line = [&](ItemReference const& row, Value const& value)
    {
        ItemInput const& item = *table.Input(row.id);
        rows << "| " << item.id << " | " << item.name << " | " << SourceLetters(row.sources) << " | "
             << Round(Shaped(item).copper) << " | " << (value.made >= 0.0 ? std::to_string(Round(value.made)) : "-")
             << " | " << (value.atShape ? "shape" : "recipe") << " | " << BasisWord(row.basis) << " | " << row.copper
             << " | " << Money(row.copper) << " |\n";
    };
    for (ItemReference const& row : table.rows)
    {
        Value const value = valuer.Of(row.id);
        if (!value.gathered)
            continue;
        if (value.atShape)
            atShape.push_back(row.id);
        line(row, value);
    }
    std::cout << "\n<!-- gathered made -->\n# Gathered goods a recipe also makes (auction house AH14a, AH.41)\n\n";
    std::cout << "- A node (n), a skin (s) or a disenchant, prospect or mill (y) gives it and a recipe prices it: the "
                 "lower of its shape and its recipe value, then the vendor cap (v) and the floor. "
              << table.counts.gatheredMade << " goods, " << table.counts.gatheredAtShape << " at the shape.\n\n";
    std::cout << "| id | name | sources | shape | recipe | pick | basis | copper | g s c |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|\n" << rows.str();
    rows.str("");
    for (std::uint32_t const id : LEATHER_CHAIN)
        if (ItemReference const* row = table.Find(id))
            line(*row, valuer.Of(id));
    std::cout << "\nThe leather chain, Light to Rugged:\n\n| id | name | sources | shape | recipe | pick | basis | "
                 "copper | g s c |\n|---|---|---|---|---|---|---|---|---|\n"
              << rows.str() << "<!-- /gathered made -->\n";
    std::vector<std::uint32_t> probe(PROBE_AT_SHAPE.begin(), PROBE_AT_SHAPE.end());
    Check(atShape == probe && table.counts.gatheredAtShape == probe.size(),
          "the real table: the probe's 12 gathered goods at their shape, no other");
    ItemReference const* rugged = table.Find(RUGGED_LEATHER);
    Check(rugged && rugged->copper == RUGGED_LEATHER_PROBE, "the real table: Rugged Leather at the probe's 3029 c");
}

// Every row as `id basis copper`, for a before/after comparison of the rule (asked with --rows)
void RowsDump(Table const& table)
{
    std::cout << "\n<!-- rows -->\n";
    for (ItemReference const& row : table.rows)
        std::cout << row.id << ' ' << BasisWord(row.basis) << ' ' << row.copper << '\n';
    std::cout << "<!-- /rows -->\n";
}

// Profession coverage WPC32: crafted goods may be listed. On the real table: a consumable a vendor pays for (Linen
// Bandage) is stock; a made good no vendor pays for (Armor Vellum) is stock because the table values it, and its lot
// lists above a floor of more than 0 (the deposit's minimum, nothing from the vendor); a conjured item (Conjured Bread)
// never is, since the table leaves it out. Negative controls: a reader blind to the table refuses the vellum, and one
// that takes any template the table read as valued lists the bread (both caught). Printed: how many vellums and enchant
// scrolls the table values (profession coverage WPC34-36 rely on them)
void CraftedGoods(Table const& table)
{
    constexpr std::uint32_t LINEN_BANDAGE = 1251;
    constexpr std::uint32_t ARMOR_VELLUM = 38682;
    constexpr std::uint32_t CONJURED_BREAD = 1113;
    auto const stock = [&table](std::uint32_t id, bool valued)
    {
        ItemInput const* item = table.Input(id);
        return item &&
               MayBeStock(item->classId, item->quality, item->inventoryType, item->sellPrice, item->bonding, valued);
    };
    ItemInput const* const vellum = table.Input(ARMOR_VELLUM);
    ItemInput const* const bread = table.Input(CONJURED_BREAD);
    Check(stock(LINEN_BANDAGE, table.Values(LINEN_BANDAGE)),
          "WPC32: a bandage (a consumable a vendor pays for) is stock");
    Check(vellum && vellum->sellPrice == 0 && table.Values(ARMOR_VELLUM) && stock(ARMOR_VELLUM, true),
          "WPC32: a vellum no vendor pays for is stock: the table values it");
    Check(bread && (bread->flags & FLAG_CONJURED) && LeftOutOf(*bread) == LeftOut::Conjured &&
              !table.Values(CONJURED_BREAD) && !stock(CONJURED_BREAD, table.Values(CONJURED_BREAD)),
          "WPC32: a conjured item is never stock: the table leaves it out");
    Check(!stock(ARMOR_VELLUM, false), "WPC32: control: a reader blind to the table refuses the vellum (caught)");
    Check(stock(CONJURED_BREAD, table.Input(CONJURED_BREAD) != nullptr),
          "WPC32: control: a reader that takes any template as valued lists the conjured bread (caught)");
    if (ItemReference const* row = table.Find(ARMOR_VELLUM))
    {
        AskInput in = Lot(1, 0);
        in.reference = row->copper;
        AskResult const ask = Ask(in, AuctionConfig{});
        Check(in.vendorPayout == 0 && ask.kind == AskResult::Kind::List && ask.floor > 0 && ask.floor != NEVER_LISTS &&
                  ask.ask >= ask.floor,
              "WPC32: a vellum's lot (sell price 0, reference " + std::to_string(row->copper) + " c) lists at " +
                  std::to_string(ask.ask) + " c above a floor of " + std::to_string(ask.floor) + " c");
    }
    std::uint32_t vellums = 0;
    std::uint32_t vellumsValued = 0;
    std::uint32_t scrolls = 0;
    std::uint32_t scrollsValued = 0;
    for (ItemInput const& item : table.inputs)
    {
        bool const isVellum = item.classId == 7 && item.name.find("Vellum") != std::string::npos;
        bool const isScroll = item.name.rfind("Scroll of Enchant ", 0) == 0;
        vellums += isVellum;
        scrolls += isScroll;
        bool const listed = stock(item.id, table.Values(item.id));
        vellumsValued += isVellum && listed;
        scrollsValued += isScroll && listed;
    }
    std::cout << "WPC32: the table values " << vellumsValued << " of " << vellums << " vellums and " << scrollsValued
              << " of " << scrolls << " enchant scrolls as stock\n";
}

void Tables(std::string const& root, bool rowsDump)
{
    std::string const recipeText = ReadFile(root + "/tests/fixtures/recipe-index-dump.txt");
    std::string const inputText = ReadFile(root + "/tests/fixtures/auction-reference-inputs.txt");
    RecipeIndex index;
    std::string error;
    Check(RecipeIndex::Parse(recipeText, index, error), "the recipe index fixture parses: " + error);
    std::vector<ItemInput> inputs;
    std::string core;
    bool const parsed = ParseInputs(inputText, inputs, core, error);
    Check(parsed, "the inputs fixture parses: " + error);
    if (!parsed)
        return;
    std::string const recipeCore = Words(recipeText.substr(0, recipeText.find('\n')), " core ");

    auto const start = std::clock();
    Table const table = Build(inputs, index);
    double const ms = 1000.0 * static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
    int realApart = 0;
    LowerSeen realLower;
    Check(BelowSell(table) == 0 && AboveVendor(table) == 0 && OffInputs(table, index, &realApart, &realLower) == 0 &&
              realLower.off == 0,
          "the real table: invariants 1-3 and 8 hold");
    std::cout << "real table: invariant 3's made items apart (cut by the bounds): " << realApart << '\n';
    Check(table.Find(2589) && table.Find(2770) && table.Find(2840) && table.Find(2447), "the real table: the anchors");
    std::vector<SampleEntry> const sample = Sample(table, index);
    Check(sample.size() >= 30, "the real table: a sample of every cell");
    for (SampleEntry const& entry : sample)
        std::cout << Line(*table.Find(entry.id), *table.Input(entry.id)) << " [" << entry.group << "]\n";

    Counts const& n = table.counts;
    std::cout << "\n<!-- table -->\n# The reference value of every item (auction house WA2a, AH14a)\n\n";
    std::cout << "- Printed by tests/auction-rules-selftest.cpp over the fixtures: items core " << core
              << ", recipe index core " << recipeCore << (core == recipeCore ? "" : " (two core revisions)") << ".\n";
    std::cout << "- " << table.rows.size() << " items valued (" << n.Of(Basis::Made) << " made, "
              << n.Of(Basis::VendorCap) << " vendor-capped, " << n.Of(Basis::Shaped) << " shaped, "
              << n.Of(Basis::Floor) << " at the floor; " << n.bound << " cut by the recipe bounds) of "
              << table.inputs.size() << " item templates; " << n.LeftOutTotal() << " left out:";
    for (std::size_t r = 1; r < n.leftOut.size(); ++r)
        std::cout << (r > 1 ? "," : "") << ' ' << n.leftOut[r] << ' ' << LeftOutWord(static_cast<LeftOut>(r));
    std::cout << ". Built in " << static_cast<long>(ms) << " ms (CPU time, the harness).\n";
    std::cout << "- The filter: " << FilterText() << ".\n";
    std::cout << "- No time counts (AH.28). What a vendor always stocks: at most its vendor price. A made item: its "
                 "cheapest recipe's inputs at their own reference values over the yield, times 1.4 (the typical "
                 "crafter's mark-up, AH.40); an input on a recipe cycle through the item counts at its value without "
                 "a recipe. No market price enters this table.\n";
    std::cout << "- Everything else (gathered, fished, dropped, yielded by a disenchant, a prospect or a mill): buy "
                 "price per unit (or 4 x the sell price) x cmangos's level multiplier x a rarity multiplier by "
                 "quality (0.92 common, 1.12 uncommon, 1.58 rare, 2.59 epic); poor items at their sell price. Never "
                 "below the sell price.\n\n";
    std::cout << "| group | id | name | class/sub | q | ilvl | basis | copper | g s c | sell | buy |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (SampleEntry const& entry : sample)
    {
        ItemReference const& row = *table.Find(entry.id);
        ItemInput const& item = *table.Input(entry.id);
        std::cout << "| " << entry.group << " | " << item.id << " | " << item.name << " | " << item.classId << '/'
                  << item.subClass << " | " << item.quality << " | " << item.itemLevel << " | " << BasisWord(row.basis)
                  << " | " << row.copper << " | " << Money(row.copper);
        std::cout << " | " << item.sellPrice << " | " << item.buyPrice << (item.buyCount > 1 ? "/" : "")
                  << (item.buyCount > 1 ? std::to_string(item.buyCount) : "") << (item.vendorStocked ? " stocked" : "")
                  << " |\n";
    }
    std::cout << "<!-- /table -->\n";
    Decisions(table);
    CraftedGoods(table);
    NodeGoods(table, index);
    GatheredMade(table, index);
    EconomyCases(table, index);
    if (rowsDump)
        RowsDump(table);
}
}  // namespace

// WA3b: the seller's expiry memory the visit's ask reads (expiredSteps)
void CheckMemory()
{
    AuctionMemory::SellerMemory memory;
    memory.Listed(1, 77, 1000, 1000 + 24 * 3600);
    memory.Expired(1, 77);
    memory.Drop(1);
    memory.Listed(2, 77, 90000, 90000 + 48 * 3600);
    memory.Expired(2, 77);
    Check(memory.Of(77).expiredSteps == 2 && memory.listings.empty(),
          "memory: two expiries are two steps, their listings gone");
    Check(memory.Of(78).expiredSteps == 0, "memory: an item never expired has no step");
    memory.Listed(3, 77, 200000, 200000 + 48 * 3600);
    memory.Sold(3, 77, AuctionConfig{}.RelistLimit);
    Check(memory.Of(77).expiredSteps == 0 && memory.Empty(), "memory: a sale clears the item; nothing is left");
    memory.Sold(9, 78, AuctionConfig{}.RelistLimit);
    Check(memory.Empty(), "memory: a sale of an unknown listing leaves nothing");
    memory.Held(79);
    Check(memory.Of(79).expiredSteps == 1, "memory: a held stack counts a step");
    for (std::uint32_t entry = 1000; entry < 1000 + AuctionMemory::ITEMS_MAX; ++entry)
        memory.Held(entry);
    Check(memory.items.size() == AuctionMemory::ITEMS_MAX && memory.Of(79).expiredSteps == 0,
          "memory: bounded, the oldest item goes first");

    // AH11g: a listing is found by its item until it sells, expires or goes; a made lot survives its sale and a newer
    // cast replaces it
    AuctionMemory::SellerMemory own;
    auto const standing = [&own](std::uint32_t entry)
    {
        return std::any_of(own.listings.begin(), own.listings.end(),
                           [entry](AuctionMemory::Listing const& listing) { return listing.entry == entry; });
    };
    own.Listed(11, 81, 1000, 1000 + 24 * 3600);
    own.Listed(12, 81, 1000, 1000 + 24 * 3600);
    own.Listed(13, 82, 1000, 1000 + 24 * 3600);
    bool const listedBoth = standing(81) && standing(82) && !standing(83);
    own.Sold(11, 81, AuctionConfig{}.RelistLimit);
    bool const oneLeft = standing(81);
    own.Expired(12, 81);
    own.Drop(13);
    Check(listedBoth && oneLeft && !standing(81) && !standing(82),
          "memory: a listing stands by its item until its sale, expiry or removal; control: another item's not");
    own.Made(81, 120, true);
    own.Listed(14, 81, 3000, 3000 + 24 * 3600);
    own.Sold(14, 81, AuctionConfig{}.RelistLimit);
    AuctionMemory::MadeLot const kept = own.MadeOf(81);
    own.Made(81, 90, false);
    AuctionMemory::MadeLot const newer = own.MadeOf(81);
    Check(kept.copperEach == 120 && kept.forSale && newer.copperEach == 90 && !newer.forSale && !own.Empty() &&
              own.MadeOf(83).copperEach == 0,
          "memory: a made lot's cost survives its sale and a newer cast replaces it; control: an item never made has "
          "none");
    for (std::uint32_t entry = 2000; entry < 2000 + AuctionMemory::ITEMS_MAX; ++entry)
        own.Made(entry, 10, true);
    Check(own.made.size() == AuctionMemory::ITEMS_MAX && own.MadeOf(81).copperEach == 0,
          "memory: made lots bounded, the oldest goes first");

    // The ask reads it: an expiry lowers the ask by a step, past the relist limit the stock is held
    AskInput in;
    in.count = 1;
    in.sellPrice = 100;
    in.vendorPayout = 100;
    in.reference = 2000;
    in.fees = FACTION_FEES;
    AuctionConfig config;
    AskResult const first = Ask(in, config);
    in.expiredSteps = 1;
    AskResult const relist = Ask(in, config);
    in.expiredSteps = config.RelistLimit + 1;
    AskResult const past = Ask(in, config);
    Check(first.kind == AskResult::Kind::List && relist.kind == AskResult::Kind::List && relist.ask < first.ask &&
              relist.reason == AuctionWords::Reason::Expired,
          "memory: one expiry relists lower");
    Check(past.kind == AskResult::Kind::Hold && StockWorth(in, config) == 0,
          "memory: past the relist limit the ask holds and the item is no stock");
}

// A bag's and a use item's worth at the bot's need (AH9, AH.5) over random bots, each invariant with its negative
// control: of two bots alike but for their gold the richer never has the lower ceiling (control: the share inverted);
// a bot at its reserve pays what the AH8 rule paid (min of worth and template price) where a vendor stocks the item or
// that rule's cap did not bind (control: an unknown reserve passed as 0); no ceiling above a stocking vendor's price
// (control: the cap dropped); a vendor's ShouldBuyBag takes the bag line's worth (control: the time worth alone)
void SearchNeedWorth()
{
    std::mt19937 rng(95);
    Dice dice{rng};
    constexpr int CASES = 20000;
    int richerLower = 0;
    int invertedCaught = 0;
    int reserveDiffers = 0;
    int reserveCompared = 0;
    int zeroReserveCaught = 0;
    int overVendor = 0;
    int capDroppedCaught = 0;
    int vendorDiffers = 0;
    int vendorAlone = 0;
    for (int i = 0; i < CASES; ++i)
    {
        Planner::Snapshot bot;
        bot.level = static_cast<std::uint8_t>(dice.Range(1, 80));
        Planner::Goals::Weights weights;
        weights.greed = static_cast<float>(dice.Real(-1.0, 1.0));
        weights.thrift = static_cast<float>(dice.Real(-1.0, 1.0));
        std::uint64_t const reserve = dice.Pick(10) ? 0 : dice.Range(1, 2000000);
        std::uint32_t const worth = dice.Range(1, 300000);
        std::uint32_t const templatePrice = dice.Range(1, 200000);
        bool const stocked = dice.Pick(50);
        bool const use = dice.Pick(50);
        Planner::Goals::Need const need =
            Planner::Goals::NeedFor(bot, weights, reserve, Planner::Goals::BandEarnCopperPerMinute(bot.level));
        auto const weightAt = [&need](std::uint64_t money)
        {
            Planner::Goals::Need const at = Planner::Goals::NeedAt(need, money);
            return CopperWeight{at.exchange, at.factor};
        };
        auto const ceiling = [&](CopperWeight weight, std::uint32_t vendor)
        { return CeilingOf(use ? UseLine(900, 1, worth, vendor, 0, weight) : BagLine(900, worth, vendor, weight)); };
        std::uint32_t const vendor = stocked ? templatePrice : 0;
        std::uint64_t const top = std::max<std::uint64_t>(3 * need.reserve, 1000);
        std::uint64_t const poorer = dice.Range(0, static_cast<std::uint32_t>(top));
        std::uint64_t const richer = poorer + dice.Range(1, static_cast<std::uint32_t>(top));
        CopperWeight const poor = weightAt(poorer);
        CopperWeight const rich = weightAt(richer);
        richerLower += ceiling(rich, vendor) < ceiling(poor, vendor) ? 1 : 0;
        auto const inverted = [](CopperWeight weight) { return CopperWeight{weight.factor, weight.exchange}; };
        invertedCaught += ceiling(inverted(rich), vendor) < ceiling(inverted(poor), vendor) ? 1 : 0;
        if (stocked)
        {
            overVendor += ceiling(rich, vendor) > vendor || ceiling(poor, vendor) > vendor ? 1 : 0;
            capDroppedCaught += ceiling(rich, 0) > vendor || ceiling(poor, 0) > vendor ? 1 : 0;
        }
        if (need.reserve && (stocked || worth <= templatePrice))
        {
            ++reserveCompared;
            std::uint64_t const before = std::min(worth, templatePrice);
            reserveDiffers += ceiling(weightAt(need.reserve), vendor) != before ? 1 : 0;
            bot.money = static_cast<std::uint32_t>(std::min<std::uint64_t>(need.reserve, 0xFFFFFFFFu));
            Planner::Goals::Need const unknown =
                Planner::Goals::NeedFor(bot, weights, 0, Planner::Goals::BandEarnCopperPerMinute(bot.level));
            zeroReserveCaught += ceiling({unknown.exchange, unknown.factor}, vendor) != before ? 1 : 0;
        }
        if (!use)
        {
            // A vendor that stocks the bag sells it at most at the template price (a reputation discount lowers it)
            std::uint32_t const price = dice.Range(1, templatePrice);
            WorldTravel::BagBuyInput in;
            in.Price = price;
            in.Gold = std::numeric_limits<std::uint32_t>::max();
            in.Worth = BagCeiling(worth, 0, rich);
            bool const atVendor = WorldTravel::ShouldBuyBag(in);
            bool const atAuction = price <= CeilingOf(BagLine(900, worth, templatePrice, rich));
            vendorDiffers += atVendor != atAuction ? 1 : 0;
            in.Worth = worth;
            vendorAlone += WorldTravel::ShouldBuyBag(in) != atAuction ? 1 : 0;
        }
    }
    std::cout << "need worth: " << CASES << " bots, " << reserveCompared << " at their reserve compared\n";
    Check(!richerLower, "AH.5: of two bots alike but for their gold the richer never has the lower ceiling (" +
                            std::to_string(richerLower) + "); control: the share inverted (" +
                            std::to_string(invertedCaught) + " caught)");
    Check(invertedCaught > 0, "control: an inverted share gives a richer bot the lower ceiling");
    Check(!reserveDiffers,
          "AH.5: at its reserve a bot pays what the AH8 rule paid where a vendor stocks the item or "
          "its template cap did not bind (" +
              std::to_string(reserveDiffers) + " differ)");
    Check(zeroReserveCaught > 0,
          "control: an unknown reserve passed as 0 (the flush share) changes the price at the "
          "reserve (" +
              std::to_string(zeroReserveCaught) + " caught)");
    Check(!overVendor, "AH.5: no ceiling above a stocking vendor's price (" + std::to_string(overVendor) + ")");
    Check(capDroppedCaught > 0,
          "control: without the vendor cap a ceiling rises above it (" + std::to_string(capDroppedCaught) + " caught)");
    Check(!vendorDiffers,
          "AH.5: one worth: a vendor's ShouldBuyBag takes a stocked bag at a price iff the bag line's "
          "ceiling does (" +
              std::to_string(vendorDiffers) + " differ)");
    Check(vendorAlone > 0,
          "control: a vendor at the time worth alone decides otherwise (" + std::to_string(vendorAlone) + " caught)");
}

// ---- AH10: the queue rule (AuctionPricing.h Ask and its parts) ----
// The economy reference's deposit, expiry and cancellation values under the time rates 1, 1/6 and 1/12: the deposit
// and the cancel fee follow the nominal hours, only the expiry the rate. Values from hub
// docs/economy-reference/cases/auction_vendor.json (linen_posting_terms; bids_and_cancellation; rate_rounding's expiry
// = the chosen hours x the time rate), written out and never computed by the functions under test
struct RateCase
{
    char const* name;
    float time;
    std::array<std::uint32_t, 3> expiry;  // seconds of a 12, 24 and 48 h listing
};

constexpr RateCase RATE_CASES[] = {
    {"rate 1", 1.0f, {43200, 86400, 172800}},
    {"rate 1/6", 1.0f / 6.0f, {7200, 14400, 28800}},
    {"rate 1/12", 1.0f / 12.0f, {3600, 7200, 14400}},
};

void CheckRateCases()
{
    for (RateCase const& rate : RATE_CASES)
    {
        Fees fees = FACTION_FEES;
        fees.rates.time = rate.time;
        std::string const at = std::string(" at ") + rate.name;
        Check(Deposit(fees, 13, 20, SECONDS_12H) == 100 && Deposit(fees, 13, 20, SECONDS_24H) == 100 &&
                  Deposit(fees, 13, 20, SECONDS_48H) == 156,
              "linen_posting_terms: deposits 100, 100 and 156 by the nominal hours" + at);
        std::int64_t const deposit = Deposit(fees, 400, 3, SECONDS_12H);
        Check(deposit == 180 && Cut(fees, 1576) == 78 && -deposit - Cut(fees, 1576) == -258 && -deposit == -180,
              "bids_and_cancellation: deposit 180, the cancel fee 78 after a bid, losses 258 and 180" + at);
        Check(ExpirySeconds(fees, 12) == rate.expiry[0] && ExpirySeconds(fees, 24) == rate.expiry[1] &&
                  ExpirySeconds(fees, 48) == rate.expiry[2],
              "rate_rounding: the expiry is the nominal hours x the time rate" + at);
        Check(rate.time == 1.0f || Deposit(fees, 13, 20, ExpirySeconds(fees, 48)) != 156,
              "control: a deposit by the running time misses 156" + at + " (caught)");
    }
    AuctionConfig free;
    free.RunningSeconds = {7200, 21600, 86400};
    Check(ListingSeconds(FACTION_FEES, free, 12) == 7200 && ListingSeconds(FACTION_FEES, free, 48) == 86400 &&
              ListingSeconds(FACTION_FEES, AuctionConfig{}, 48) == SECONDS_48H,
          "three free running times: a listing runs its length's; none set, the nominal hours x the rate");
}

// An item record at `rate` lots an hour: sales over the prior's hours above the starting rate, listing hours below
// it. Its queue rate is the same while those hours stay under one lot standing (rates above about a third of the start)
AuctionIndex::Record ItemAtRate(double rate, AuctionConfig const& config)
{
    double const prior = static_cast<double>(config.ChanceItemPriorHours);
    double const start = StartRate(config);
    if (rate >= start)
        return {prior * (rate - start), 0.0};
    return {0.0, prior * start / rate - prior};
}

AuctionIndex::OfferLine StandingLot(std::uint32_t id, std::uint32_t count, std::uint32_t buyout)
{
    AuctionIndex::OfferLine line;
    line.id = id;
    line.item = 2589;
    line.count = count;
    line.startBid = buyout;
    line.buyout = buyout;
    line.endTime = SECONDS_24H;
    line.houseId = HOUSE_NEUTRAL;
    return line;
}

AuctionIndex::CurrentOffers ShelfOf(std::vector<AuctionIndex::OfferLine> const& lines, std::uint32_t auctions = 0)
{
    AuctionIndex::CurrentOffers shelf;
    shelf.cheapest = lines;
    shelf.auctions = std::max(auctions, static_cast<std::uint32_t>(lines.size()));
    for (AuctionIndex::OfferLine const& line : lines)
        shelf.units += line.count;
    return shelf;
}

// Planted markets for each part of the queue rule, each with a control the check must tell apart
void CheckQueueRule()
{
    AuctionConfig config;

    // The queue's chance and the even odds
    Check(std::abs(QueueChance(0, std::log(2.0)) - SaleChance({}, 24.0, config)) < 1e-12 &&
              std::abs(QueueChance(0, 3.0) - (1.0 - std::exp(-3.0))) < 1e-12,
          "queue chance: a lone lot's is SaleChance's, 1 - e^(-expected sales)");
    Check(QueueChance(5, 3.0) < QueueChance(0, 3.0), "queue chance: control: behind five lots it sells later (caught)");
    Check(LotsAheadAtEvenOdds(10.0, 100) == 9 && LotsAheadAtEvenOdds(7.0, 100) == 6 &&
              LotsAheadAtEvenOdds(std::log(2.0), 5) == 0,
          "even odds: 9 lots ahead at 10 expected sales, 6 at 7, a lone lot at ln 2");
    Check(LotsAheadAtEvenOdds(0.5, 5) == -1 && LotsAheadAtEvenOdds(10.0, 3) == 3,
          "even odds: control: under ln 2 not even a lone lot, and the cap bounds the count (caught)");

    // The house's sales an hour
    double const halfLife = static_cast<double>(config.HistoryDays) * 12.0;
    AuctionIndex::Record const steady{40.0, 4.0 * halfLife / std::log(2.0)};
    AuctionIndex::Record const thin{1.0, 2.0};
    Check(Near(QueueRate(steady, config), 4.0 * ItemRate(steady, config)),
          "queue rate: the sale rate per lot times the four lots the record saw standing");
    Check(Near(QueueRate(thin, config), ItemRate(thin, config)) &&
              Near(QueueRate(ItemAtRate(0.25, config), config), 0.25) && Near(QueueRate({}, config), StartRate(config)),
          "queue rate: control: under one lot standing one counts; without the item's record the starting rate "
          "(caught)");

    // The queue: levels 10, 12, 15 and 18 a unit, the four lots the snapshot only counts at 18
    AuctionIndex::CurrentOffers const five =
        ShelfOf({StandingLot(1, 20, 200), StandingLot(2, 20, 200), StandingLot(3, 20, 240), StandingLot(4, 20, 300),
                 StandingLot(5, 20, 360)},
                9);
    Queue const counted = QueueOf(&five, 0);
    Check(counted.Standing() == 9 && counted.Price(1) == 9 && counted.Price(2) == 11 && counted.Price(3) == 14 &&
              counted.Price(4) == 17 && counted.Price(8) == 17 && counted.Ahead(17) == 4 && counted.Ahead(18) == 9,
          "queue: a copper under the first level past the lots ahead; the lots only counted stand at the fifth");
    AuctionIndex::CurrentOffers const listed = ShelfOf(five.cheapest, 5);
    AuctionIndex::CurrentOffers mixed = listed;
    mixed.cheapest[0].houseId = HOUSE_ALLIANCE;
    Check(QueueOf(&listed, 0).Price(5) == QUEUE_OPEN && counted.Price(5) == 17,
          "queue: control: without the lots only counted every lot sells first at five (caught)");
    Check(QueueOf(&mixed, HOUSE_NEUTRAL).Standing() == 4 && QueueOf(&mixed, 0).Standing() == 5,
          "queue: another house's lot is not ahead");

    // The state
    Check(QueueState(0, 3.5, 7.0) == ListingState::Scarce && QueueState(7, 3.5, 7.0) == ListingState::Plenty &&
              QueueState(7, 0.12, 0.24) == ListingState::Slow,
          "state: an empty shelf of a fast item scarce, a deep one plenty, under ln 2 sales a day slow");

    // Plenty: six lots at 15 and one at 20 a unit, linen believed at 20
    AskInput linen = Lot(20, 13);
    linen.typical.unitPrice = 20;
    linen.typical.sample = 5;
    linen.itemRecord = ItemAtRate(7.0 / 24.0, config);
    std::vector<AuctionIndex::OfferLine> lots;
    for (std::uint32_t id = 11; id < 17; ++id)
        lots.push_back(StandingLot(id, 20, 300));
    lots.push_back(StandingLot(17, 20, 400));
    AuctionIndex::CurrentOffers const queue = ShelfOf(lots);
    linen.shelf = &queue;
    AskResult const joined = Ask(linen, config);
    Check(joined.kind == AskResult::Kind::List && joined.state == ListingState::Plenty && joined.hours == 24 &&
              joined.ask == 380 && joined.startBid == 380 && joined.p > 0.5,
          "plenty: 7 sales in 24 h clear the six at 15: listed behind them, a copper under 20 (" +
              std::to_string(joined.ask) + ")");
    linen.itemRecord = ItemAtRate(6.0 / 24.0, config);
    AskResult const under = Ask(linen, config);
    Check(
        under.kind == AskResult::Kind::List && under.state == ListingState::Plenty && under.ask == 280,
        "plenty: 6 sales in 24 h do not clear the six at 15: a copper under them (" + std::to_string(under.ask) + ")");

    // Relists: a step lower, then the vendor
    linen.itemRecord = ItemAtRate(7.0 / 24.0, config);
    linen.expiredSteps = 1;
    AskResult const relisted = Ask(linen, config);
    linen.expiredSteps = config.RelistLimit + 1;
    linen.typical.unitPrice = 40;
    AskResult const spent = Ask(linen, config);
    linen.typical.unitPrice = 20;
    linen.expiredSteps = 0;
    // The estimate's step on a good the house seldom saw sell is above the configured one (AH14b); the lot lies under
    // its floor there, so what is asserted is the ask alone
    Check(relisted.ask == 331 && relisted.ask < joined.ask,
          "relist: after an expiry the belief a step lower, under the queue's 380 (" + std::to_string(relisted.ask) +
              ")");
    Check(spent.kind == AskResult::Kind::Hold && spent.reason == Reason::Expired,
          "relist: control: past the relist limit held for the vendor, its stepped belief over the floor (caught)");

    // Scarce: the empty shelf of a fast item; away the belief alone
    AuctionIndex::CurrentOffers const empty;
    linen.shelf = &empty;
    AskResult const scarce = Ask(linen, config);
    Check(scarce.kind == AskResult::Kind::List && scarce.state == ListingState::Scarce && scarce.hours == 12 &&
              scarce.ask == 440 && scarce.startBid == 400,
          "scarce: the start bid the belief (400), the buyout a step above (440), 12 h");
    linen.shelf = nullptr;
    AskResult const away = Ask(linen, config);
    Check(away.state == ListingState::Scarce && away.ask == 400 && away.startBid == 400,
          "scarce: control: away from the auctioneer the belief alone (caught)");
    linen.shelf = &empty;
    linen.beliefFactor = 1.25;
    AskResult const drawn = Ask(linen, config);
    linen.beliefFactor = 1.0;
    Check(drawn.ask == 550 && drawn.startBid == 500 && drawn.floor == scarce.floor,
          "draw: the belief carries it (500, the buyout 550); control: the floor does not (caught)");

    // The causes of a move: lots that sell in time lift nothing
    AuctionIndex::CurrentOffers const cleared = ShelfOf({StandingLot(18, 20, 300)});
    linen.shelf = &cleared;
    AskResult const open = Ask(linen, config);
    Check(open.kind == AskResult::Kind::List && open.ask == 400 && open.startBid == 400 && scarce.ask == 440,
          "a shelf whose lot sells in time: the belief (" + std::to_string(open.ask) +
              "), no step above; control: the empty shelf's 440 (caught)");

    // Glut: forty lots at 14 and one sale a day; the same queue at 20
    std::vector<AuctionIndex::OfferLine> glut;
    for (std::uint32_t id = 100; id < 140; ++id)
        glut.push_back(StandingLot(id, 20, 280));
    AuctionIndex::CurrentOffers const flooded = ShelfOf(glut);
    linen.shelf = &flooded;
    linen.itemRecord = ItemAtRate(1.0 / 24.0, config);
    AskResult const held = Ask(linen, config);
    for (AuctionIndex::OfferLine& line : glut)
        line.startBid = line.buyout = 400;
    AuctionIndex::CurrentOffers const dear = ShelfOf(glut);
    linen.shelf = &dear;
    AskResult const underDear = Ask(linen, config);
    Check(
        held.kind == AskResult::Kind::Hold && held.reason == Reason::BelowFloor && held.ask == 260 && held.floor > 260,
        "glut: a copper under forty lots at 14 lies under the floor (" + std::to_string(held.floor) +
            "): held, no deposit");
    Check(underDear.kind == AskResult::Kind::List && underDear.ask == 380,
          "glut: control: the same queue at 20 leaves room over the floor, listed a copper under it (caught)");

    // Slow: a piece of gear at its own 48 h floor, under the shorter listing's (the AH5 finding)
    AskInput gear = Lot(1, 500);
    gear.typical.unitPrice = 1100;
    gear.typical.sample = 2;
    gear.itemRecord = ItemAtRate(0.01, config);
    AuctionIndex::CurrentOffers const rival = ShelfOf({StandingLot(70, 1, 1081)});
    gear.shelf = &rival;
    AskResult const slow = Ask(gear, config);
    std::uint64_t const dayFloor = std::max(ListFloor(gear.fees, SaleChance(gear.itemRecord, 24.0, config),
                                                      gear.sellPrice, Units(gear.count), gear.vendorPayout, 24),
                                            SellTotal(gear));
    Check(slow.kind == AskResult::Kind::List && slow.state == ListingState::Slow && slow.hours == 48 &&
              slow.ask == 1080 && slow.floor < slow.ask && slow.ask < dayFloor,
          "slow: 48 h, a copper under the rival; its own floor (" + std::to_string(slow.floor) +
              ") under a 24 h listing's (" + std::to_string(dayFloor) + ")");
    AuctionConfig free = config;
    free.RunningSeconds = {7200, 21600, 86400};
    AskResult const freeSlow = Ask(gear, free);
    Check(freeSlow.hours == 48 && freeSlow.deposit == slow.deposit && freeSlow.p < slow.p,
          "free running times: a 48 h listing that runs 24 h pays the 48 h deposit at a lower chance");

    // AH.17: a product nobody listed or sold
    AskInput product = Lot(1, 100);
    product.costToMake = 2000;
    product.shelf = &empty;
    AskResult const made = Ask(product, config);
    product.costToMake = 0;
    product.reference = 1500;
    AskResult const referenced = Ask(product, config);
    Check(made.kind == AskResult::Kind::List && made.startBid == 2000 && made.ask == 2200,
          "AH.17: the start bid its cost to make (2000), the buyout a step above");
    Check(referenced.startBid == 1500, "AH.17: control: without a cost to make, the reference value (caught)");
    product.costToMake = 2000;
    product.reference = 0;
    product.shelf = nullptr;
    std::uint32_t const productWorth = StockWorth(product, config);
    product.costToMake = 0;
    Check(productWorth > 100 && StockWorth(product, config) == 0,
          "AH.17: away, the product is stock at its cost to make; control: without it, nothing backs a price and a "
          "vendor takes it (caught)");

    // The buyer: a bid by worth, waiting as the need allows
    OfferInput patient = Offer(50, 1, 1000, 1, 0, 30 * 3600);
    patient.line.startBid = 100;
    BuyInput const buyer = Wallet(600, 5000);
    auto const byWorth = [&](LineOwner owner)
    { return BidderBuyer(buyer, BidderKind::Worth, owner, FACTION_FEES, config); };
    BuyChoice const pathBid = Consider(patient, byWorth(LineOwner::Path));
    Check(pathBid.kind == BuyKind::Bid && pathBid.price == 570,
          "bid by worth: a path's material waits 30 h and bids its worth less 5 % (570)");
    Check(Consider(patient, buyer).kind == BuyKind::Skip &&
              Consider(patient, byWorth(LineOwner::Bag)).kind == BuyKind::Skip,
          "bid by worth: control: today's buyer and a bag's need do not wait 30 h (caught)");
    patient.line.endTime = 3600;
    Check(Consider(patient, buyer).price == 100 && Consider(patient, byWorth(LineOwner::Bag)).price == 570,
          "bid by worth: within two hours today bids the least raise (100), by worth 570");
    BuyLine wanted;
    wanted.item = 2589;
    wanted.units = 8;
    AuctionIndex::CurrentOffers led = ShelfOf({StandingLot(60, 5, 100)});
    led.cheapest[0].bidder = 9;
    Check(LineAfterBids(wanted, led, 9).units == 3, "on its way: the five units of a led lot are on their way");
    Check(LineAfterBids(wanted, led, 8).units == 8, "on its way: control: another bidder's lot counts none (caught)");

    // The draw
    Check(DrawUnit(1, 2) == DrawUnit(1, 2) && DrawUnit(1, 2) != DrawUnit(1, 3),
          "draw: the same for one decision, new for the next");
    int const decisions = 2000;
    double sum = 0.0;
    double lowest = 1.0;
    double highest = -1.0;
    for (int decision = 0; decision < decisions; ++decision)
    {
        double const unit = DrawUnit(7, decision);
        sum += unit;
        lowest = std::min(lowest, unit);
        highest = std::max(highest, unit);
    }
    Check(lowest >= -1.0 && highest < 1.0 && std::abs(sum / decisions) < 0.05, "draw: even over [-1, 1)");

    // The resale buyer's ceiling
    Check(Near(ResaleCeiling(FACTION_FEES, 400, 20, 13, 24, 0.1).worthValue, 12.0) &&
              ResaleCeiling(FACTION_FEES, 400, 20, 13, 24, 0.1).gettingValue < 0.0,
          "resale: 400 less the cut 20, the deposit 100 and the margin 40: 12 a unit");
    Check(Near(ResaleCeiling(FACTION_FEES, 400, 20, 13, 24, 0.0).worthValue, 14.0) &&
              ResaleCeiling(FACTION_FEES, 0, 20, 13, 24, 0.1).worthValue == 0.0,
          "resale: control: no margin 14 a unit; no expected price no use (caught)");
}

// The estimate (AH26, AH.32)
void CheckEstimate()
{
    std::uint32_t const item = 2589;
    std::uint32_t const other = 2592;
    std::int64_t const start = 10 * ESTIMATE_PERIOD_SECONDS;
    std::uint64_t const bots = 4000;
    AuctionIndex::Record few;
    few.sales = 2.0;
    std::uint64_t stayed = 0;
    std::uint64_t renewed = 0;
    std::uint64_t ownPerItem = 0;
    std::uint64_t visitDrawn = 0;
    std::uint64_t changedInHour = 0;
    bool visitSmall = true;
    double const visitMost = 2.0 * EstimateSize(few) * (1.0 - DRAW_TRAIT_SHARE) * ESTIMATE_VISIT_SHARE + 1e-9;
    double sum = 0.0;
    double greedySum = 0.0;
    for (std::uint64_t bot = 1; bot <= bots; ++bot)
    {
        std::int64_t const later = start + 3600;
        if (EstimatePeriod(bot, item, later) == EstimatePeriod(bot, item, start))
            stayed += EstimateUnit(bot, item, later) == EstimateUnit(bot, item, start) ? 1 : 0;
        else
            ++changedInHour;
        renewed += EstimatePeriod(bot, item, start + ESTIMATE_PERIOD_SECONDS) == EstimatePeriod(bot, item, start) + 1 &&
                           EstimateUnit(bot, item, start + ESTIMATE_PERIOD_SECONDS) != EstimateUnit(bot, item, start)
                       ? 1
                       : 0;
        ownPerItem += EstimateUnit(bot, other, start) != EstimateUnit(bot, item, start) ? 1 : 0;
        double const firstVisit = EstimateFactor(bot, item, start, 11, few, 0.0, DrawSide::Seller);
        double const nextVisit = EstimateFactor(bot, item, start, 12, few, 0.0, DrawSide::Seller);
        visitDrawn += firstVisit != nextVisit ? 1 : 0;
        visitSmall = visitSmall && std::abs(firstVisit - nextVisit) <= visitMost;
        // greed spread evenly over [-1, 1], as the simulation spreads it
        double const greed = -1.0 + 2.0 * static_cast<double>(bot - 1) / static_cast<double>(bots - 1);
        sum += EstimateFactor(bot, item, start, bot, few, greed, DrawSide::Seller);
        greedySum += EstimateFactor(bot, item, start, bot, few, 1.0, DrawSide::Seller);
    }
    Check(stayed + changedInHour == bots && changedInHour > 0 && changedInHour < bots / 20 && renewed == bots &&
              ownPerItem == bots,
          "estimate: a bot's error stays within its period, is new in the next and its own per item; periods start "
          "apart (" +
              std::to_string(changedInHour) + " of " + std::to_string(bots) + " change within an hour)");
    Check(visitDrawn == bots && visitSmall,
          "estimate: control: the visit's part is drawn anew each visit (caught) and stays small");
    double const mean = sum / static_cast<double>(bots);
    double const greedyMean = greedySum / static_cast<double>(bots);
    Check(std::abs(mean - 1.0) < 0.01, "estimate: neutral in the mean over bots (" + std::to_string(mean) + ")");
    Check(greedyMean > 1.0 + 0.01,
          "estimate: control: greedy sellers alone lean up (caught, " + std::to_string(greedyMean) + ")");

    // Narrow for many sales, wide for few: the size and the factors' spread
    auto spread = [&](double sales)
    {
        AuctionIndex::Record record;
        record.sales = sales;
        double deviation = 0.0;
        for (std::uint64_t bot = 1; bot <= bots; ++bot)
            deviation += std::abs(EstimateFactor(bot, item, start, bot, record, 0.0, DrawSide::Buyer) - 1.0);
        return deviation / static_cast<double>(bots);
    };
    AuctionIndex::Record none;
    AuctionIndex::Record many;
    many.sales = 48.0;
    double const wide = spread(0.0);
    double const middle = spread(4.0);
    double const narrow = spread(48.0);
    Check(Near(EstimateSize(none), ESTIMATE_WIDE) && EstimateSize(few) > EstimateSize(many) &&
              EstimateSize(many) > ESTIMATE_NARROW && wide > middle && middle > narrow,
          "estimate: the error narrows as the item's sales grow (mean deviation " + std::to_string(wide) + ", " +
              std::to_string(middle) + ", " + std::to_string(narrow) + " at 0, 4, 48 sales)");
    Check(spread(4.0) == middle, "estimate: control: the same record, the same spread");
}

// AH14b: a seller's made-up price for an item with neither a sale nor a standing price, and the step down after an
// unsold listing by how well the house knows the item
void CheckMadeUp()
{
    constexpr std::uint32_t ITEM = 2589;
    constexpr std::uint32_t SELL_PRICE = 13;
    constexpr std::uint32_t UNITS = 20;
    constexpr std::uint64_t REFERENCE = 200;
    constexpr std::uint64_t BOTS = MADE_UP_BOTS;
    constexpr double MEDIAN_TOLERANCE = 0.05;
    constexpr double STEP_BASE = 100000.0;
    std::int64_t const start = 10 * ESTIMATE_PERIOD_SECONDS;
    Fees const clock = ServerClockFees();
    AuctionConfig const live = AtClock({}, clock);
    AskInput in = Lot(UNITS, SELL_PRICE, clock);
    in.reference = REFERENCE;
    std::uint64_t const floorAtOne = Ask(in, live).floor;
    double const lotAtReference = static_cast<double>(REFERENCE * UNITS);
    double const copper = 1.0 / lotAtReference;
    std::vector<double> ratios;
    std::uint64_t outside = 0;
    std::uint64_t listed = 0;
    std::uint64_t underFloor = 0;
    std::uint64_t floorMoved = 0;
    std::uint64_t scaledMoved = 0;
    std::uint64_t stayed = 0;
    std::uint64_t changedInHour = 0;
    std::uint64_t renewed = 0;
    std::uint64_t madeUpDiffers = 0;
    std::uint64_t asTypical = 0;
    std::uint64_t asMade = 0;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        double const greed = SpreadGreed(bot, BOTS);
        AskInput drawn = in;
        drawn.beliefFactor = SellerDraw(bot, greed, start, ITEM, in);
        double const ratio = static_cast<double>(BeliefAsk(drawn, live)) / lotAtReference;
        ratios.push_back(ratio);
        outside += ratio < MADE_UP_LEAST - copper || ratio > MADE_UP_MOST ? 1 : 0;
        AskResult const result = Ask(drawn, live);
        if (result.kind == AskResult::Kind::List)
        {
            ++listed;
            underFloor += result.ask < result.floor ? 1 : 0;
        }
        floorMoved += result.floor != floorAtOne ? 1 : 0;
        auto const scaled = static_cast<std::uint64_t>(static_cast<double>(floorAtOne) * drawn.beliefFactor);
        scaledMoved += scaled != floorAtOne ? 1 : 0;

        // The visit's key held: the same within the bot's period, new in the next
        std::uint64_t const visit = ChoiceKey(start, ITEM, DrawSide::Seller);
        double const first = MadeUpFactor(bot, ITEM, start, visit, greed);
        std::int64_t const later = start + 3600;
        if (EstimatePeriod(bot, ITEM, later) == EstimatePeriod(bot, ITEM, start))
            stayed += MadeUpFactor(bot, ITEM, later, visit, greed) == first ? 1 : 0;
        else
            ++changedInHour;
        renewed += MadeUpFactor(bot, ITEM, start + ESTIMATE_PERIOD_SECONDS, visit, greed) != first ? 1 : 0;

        // Controls: a typical price or a cost to make keeps the estimate's draw
        double const belief = BeliefDraw(bot, greed, start, ITEM, in.itemRecord, DrawSide::Seller);
        madeUpDiffers += drawn.beliefFactor != belief ? 1 : 0;
        AskInput priced = in;
        priced.typical.unitPrice = REFERENCE;
        asTypical += SellerDraw(bot, greed, start, ITEM, priced) == belief ? 1 : 0;
        AskInput made = in;
        made.costToMake = REFERENCE;
        asMade += SellerDraw(bot, greed, start, ITEM, made) == belief ? 1 : 0;
    }
    std::sort(ratios.begin(), ratios.end());
    double const median = ratios[ratios.size() / 2];
    Check(outside == 0 && std::abs(median - 1.0) < MEDIAN_TOLERANCE && ratios.front() < 0.7 && ratios.back() > 1.4,
          "made-up price: of " + std::to_string(BOTS) + " bots' asks of an unpriced lot, " + std::to_string(outside) +
              " outside half to twice the reference value; median " + std::to_string(median) + ", least " +
              std::to_string(ratios.front()) + ", most " + std::to_string(ratios.back()));
    Check(listed > 0 && underFloor == 0 && floorMoved == 0 && scaledMoved > 0,
          "made-up price: " + std::to_string(listed) +
              " listed, none under its floor, the floor the factor 1's for "
              "every bot; control: a floor scaled by the factor moves for " +
              std::to_string(scaledMoved) + " (caught)");
    Check(stayed + changedInHour == BOTS && changedInHour < BOTS / 20 && renewed == BOTS,
          "made-up price: a bot's factor stays within its period and is new in the next (" +
              std::to_string(changedInHour) + " periods change within an hour)");
    Check(madeUpDiffers == BOTS && asTypical == BOTS && asMade == BOTS,
          "made-up price: control: a typical price and a cost to make keep the belief draw; the unpriced lot's factor "
          "differs for every bot (caught)");

    // The step down after an unsold listing, by the item's sales on record
    auto stepped = [&](double sales, std::uint32_t expiries, AuctionConfig const& config)
    {
        AskInput lot = Lot(1, SELL_PRICE, clock);
        lot.reference = static_cast<std::uint64_t>(STEP_BASE);
        lot.itemRecord.sales = sales;
        lot.expiredSteps = expiries;
        return static_cast<double>(BeliefAsk(lot, config)) / STEP_BASE;
    };
    double const never = stepped(0.0, 1, live);
    double const few = stepped(4.0, 1, live);
    double const many = stepped(1000.0, 1, live);
    bool monotone = true;
    double previous = 0.0;
    for (double sales = 0.0; sales <= 48.0; sales += 1.0)
    {
        double const now = stepped(sales, 1, live);
        monotone = monotone && now >= previous;
        previous = now;
    }
    Check(std::abs(never - 0.60) < 1e-3 && std::abs(few - 0.75) < 1e-3 && std::abs(many - 0.90) < 2e-3 && monotone,
          "unproven step: one expiry leaves " + std::to_string(never) + ", " + std::to_string(few) + ", " +
              std::to_string(many) + " of the ask at 0, 4, 1,000 sales, rising with the sales");
    AuctionConfig wide = live;
    wide.RelistStepPercent = 50;
    double const configured = stepped(0.0, 1, wide);
    Check(std::abs(configured - 0.50) < 1e-3,
          "unproven step: a configured 50 % stays (" + std::to_string(configured) + ")");
    double const fromFour = 4.0 * stepped(0.0, 3, live);
    Check(fromFour < 1.0,
          "unproven step: three steps from 4 times a price end at " + std::to_string(fromFour) + " of it");
    std::cout << "made-up price (AH14b): " << BOTS << " bots' asks / reference value: median " << median << ", least "
              << ratios.front() << ", most " << ratios.back() << "; " << listed << " listed, " << underFloor
              << " under the floor, " << scaledMoved << " a scaled floor would move; " << changedInHour
              << " periods change within an hour. One expiry leaves " << never << ", " << few << ", " << many
              << " at 0, 4, 1,000 sales (configured 50 % " << configured << "); three from 4 times end at " << fromFour
              << "\n";
}

// The two memories (AH26, AH.32): the expected price blends the long and the short memory by the bot's weight
void CheckMemories()
{
    std::uint64_t const bots = 4000;
    AuctionIndex::TypicalPrice longMemory;
    longMemory.unitPrice = 100;
    longMemory.sample = 20;
    longMemory.basis = AuctionIndex::PriceBasis::Sales;
    AuctionIndex::TypicalPrice shortMemory = longMemory;
    shortMemory.unitPrice = 140;
    shortMemory.sample = 5;
    Check(ExpectedPrice(longMemory, shortMemory, 0.0).unitPrice == 100 &&
              ExpectedPrice(longMemory, shortMemory, 1.0).unitPrice == 140 &&
              ExpectedPrice(longMemory, shortMemory, 0.5).unitPrice == 120 &&
              ExpectedPrice(longMemory, shortMemory, 0.5).sample == 20,
          "memories: the expected price lies between the long and the short memory by the bot's weight, the rest "
          "the long memory's");
    AuctionIndex::TypicalPrice nothing;
    Check(ExpectedPrice(longMemory, longMemory, 0.7).unitPrice == 100 &&
              ExpectedPrice(nothing, nothing, 0.7).unitPrice == 0,
          "memories: control: no recent sale (the short memory is the long one), the long memory; none, none");
    double lowest = 1.0;
    double highest = 0.0;
    double weights = 0.0;
    for (std::uint64_t bot = 1; bot <= bots; ++bot)
    {
        double const weight = RecentWeight(bot);
        lowest = std::min(lowest, weight);
        highest = std::max(highest, weight);
        weights += weight;
    }
    Check(lowest >= 0.0 && lowest < 0.05 && highest <= 1.0 && highest > 0.95 &&
              std::abs(weights / static_cast<double>(bots) - 0.5) < 0.02 && RecentWeight(7) == RecentWeight(7),
          "memories: each bot weighs the short memory by a habit of its own, spread over all weights");
}

// ---- AH27: the seller's price as chances (AuctionImperfect.h SellerAsk and its parts) ----
struct SellerTraits
{
    double patience{0.0};
    double sense{0.0};  // thrift and thoroughness alike
    float share{1.0f};  // the need factor over the neutral exchange: 1 at the reserve, 4 broke, 0.1 flush
};

Seller SellerOf(std::uint64_t bot, SellerTraits const& traits)
{
    Seller seller;
    seller.bot = bot;
    seller.listing = bot * 7919 + 3;
    seller.patience = traits.patience;
    seller.thrift = traits.sense;
    seller.thoroughness = traits.sense;
    seller.weight = {1.0f, traits.share};
    return seller;
}

constexpr std::uint64_t SELLERS = 4000;

// The share of SELLERS bots for which `chosen` holds
template <typename Chosen>
double ShareOfBots(Chosen const& chosen)
{
    std::uint64_t count = 0;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
        count += chosen(bot) ? 1 : 0;
    return static_cast<double>(count) / static_cast<double>(SELLERS);
}

std::string Percent(double share) { return std::to_string(std::lround(share * 100.0)) + " %"; }

// Each chance by its direction
void CheckSellerChances()
{
    auto const under = [](double stock, bool sells, SellerTraits const& traits)
    {
        return ShareOfBots([&](std::uint64_t bot)
                           { return ChoosePrice(stock, sells, SellerOf(bot, traits)) == PriceChoice::Under; });
    };
    double const none = under(0.0, true, {});
    double const half = under(0.5, false, {});
    double const all = under(1.0, false, {});
    Check(none < half && half < all,
          "undercut: the more of the stock ahead does not sell in time, the more undercut (" + Percent(none) + ", " +
              Percent(half) + ", " + Percent(all) + " at none, half, all)");
    double const hasty = under(0.3, false, {-0.8});
    double const patient = under(0.3, false, {0.8});
    Check(hasty > patient,
          "undercut: impatient bots undercut more (" + Percent(hasty) + " to " + Percent(patient) + ")");
    double const broke = under(0.3, false, {0.0, 0.0, 4.0f});
    double const reserved = under(0.3, false, {});
    Check(broke > reserved,
          "undercut: a bot short of gold undercuts more (" + Percent(broke) + " to " + Percent(reserved) + ")");
    double const sensible = under(0.0, true, {0.0, 0.8});
    double const careless = under(0.0, true, {0.0, -0.8});
    Check(sensible < careless, "undercut: where the lot sells in time, money sense undercuts less (" +
                                   Percent(sensible) + " to " + Percent(careless) + ")");
    Check(under(0.3, false, {0.0, 0.8}) == under(0.3, false, {0.0, -0.8}),
          "undercut: control: where it does not sell in time, money sense holds nobody back");
    double const waits = under(0.0, true, {1.0, 0.0, 4.0f});
    Check(waits == under(0.0, true, {1.0}) && under(0.3, false, {1.0, 0.0, 4.0f}) > under(0.3, false, {1.0}),
          "undercut: a patient bot short of gold still waits where its lot sells in time (" + Percent(waits) +
              "); control: where it does not, the need hurries it (caught)");
    auto const above = [](SellerTraits const& traits, double stock, bool sells)
    {
        return ShareOfBots([&](std::uint64_t bot)
                           { return ChoosePrice(stock, sells, SellerOf(bot, traits)) == PriceChoice::Above; });
    };
    double const flush = above({0.8, 0.0, 0.1f}, 0.3, false);
    double const hurried = above({-0.8, 0.0, 4.0f}, 0.3, false);
    Check(flush > hurried && above({0.8, 0.0, 0.1f}, 0.0, true) == 0.0,
          "above: a patient, flush bot waits above lots that do not sell in time more than an impatient, broke one (" +
              Percent(flush) + " to " + Percent(hurried) + "); control: where they sell, nobody waits (caught)");

    // Planted: linen believed at 20 a unit; three lots at 10, three at 15 and one at 20
    AuctionConfig config;
    AskInput linen = Lot(20, 5);
    linen.typical.unitPrice = 20;
    linen.typical.sample = 5;
    linen.itemRecord = ItemAtRate(7.0 / 24.0, config);
    std::vector<AuctionIndex::OfferLine> lots;
    for (std::uint32_t id = 1; id <= 7; ++id)
        lots.push_back(StandingLot(id, 20, id <= 3 ? 200 : id <= 6 ? 300 : 400));
    AuctionIndex::CurrentOffers const shelf = ShelfOf(lots);
    linen.shelf = &shelf;
    AskResult const rule = Ask(linen, config);
    Check(rule.kind == AskResult::Kind::List && rule.ask == 380,
          "seller: the planted shelf's tendency a copper under 20 (" + std::to_string(rule.ask) + ")");
    auto const asking =
        [&](AuctionConfig const& chances, AskInput const& in, std::uint64_t price, SellerTraits const& traits = {})
    {
        return ShareOfBots([&](std::uint64_t bot)
                           { return SellerAsk(in, SellerOf(bot, traits), chances).ask == price; });
    };
    double const cut = asking(config, linen, 180);
    double const joined = asking(config, linen, 380);
    double const waited = asking(config, linen, 400);
    AskInput slower = linen;
    slower.itemRecord = ItemAtRate(5.0 / 24.0, config);
    double const cutSlower = asking(config, slower, 180);
    Check(cut > 0.0 && joined > 0.0 && waited > 0.0 && Near(cut + joined + waited, 1.0) && cutSlower > cut,
          "undercut: under the lowest (180), the tendency (380) or the belief (400): " + Percent(cut) + ", " +
              Percent(joined) + ", " + Percent(waited) + "; fewer lots selling in time, more under it (" +
              Percent(cutSlower) + ")");
    // Habits: one piece believed at 2000; six at 1234 and one at 1500, the tendency 1499
    AskInput piece = Lot(1, 50);
    piece.typical.unitPrice = 2000;
    piece.typical.sample = 5;
    piece.itemRecord = ItemAtRate(7.0 / 24.0, config);
    std::vector<AuctionIndex::OfferLine> pieces;
    for (std::uint32_t id = 1; id <= 7; ++id)
        pieces.push_back(StandingLot(id, 1, id <= 6 ? 1234 : 1500));
    AuctionIndex::CurrentOffers const piecesShelf = ShelfOf(pieces);
    piece.shelf = &piecesShelf;
    std::uint64_t copper = 0;
    std::uint64_t percent = 0;
    std::uint64_t rounded = 0;
    std::uint64_t astray = 0;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
    {
        Seller seller = SellerOf(bot, {});
        AskResult const first = SellerAsk(piece, seller, config);
        seller.listing += 1;
        AskResult const second = SellerAsk(piece, seller, config);
        // A bot also waits above, goes under or does not read the shelf: the habits show where it joins
        // (the tendency is the 24 h listing's: a shorter one clears fewer of the lots ahead)
        if (first.way != AuctionWords::Reason::Join || second.way != AuctionWords::Reason::Join || first.hours != 24 ||
            second.hours != 24)
            continue;
        std::uint64_t const ask = first.ask;
        bool const kept = second.ask == ask;
        bool const rounds = RoundSums(bot);
        bool const byCopper = DepthPercent(bot) == 0.0;
        copper += !rounds && byCopper ? 1 : 0;
        percent += !rounds && !byCopper ? 1 : 0;
        rounded += rounds ? 1 : 0;
        bool const fits = rounds ? ask == 1400 : byCopper ? ask == 1499 : ask >= 1425 && ask <= 1485;
        astray += fits && kept ? 0 : 1;
    }
    Check(copper > 0 && percent > 0 && rounded > 0 && astray == 0,
          "habits: a copper under 1500 (1499), a few percent under it (1425 to 1485) or a round sum (1400), the same "
          "at every listing (" +
              std::to_string(copper) + ", " + std::to_string(percent) + ", " + std::to_string(rounded) + " bots, " +
              std::to_string(astray) + " astray)");

    // Not reading the shelf: the belief (400) over the tendency, more often the less thorough; on an empty shelf the
    // belief under the rule's step above it (440)
    AuctionIndex::CurrentOffers const empty;
    AskInput bare = linen;
    bare.shelf = &empty;
    auto const unread = [&](AskInput const& in, SellerTraits const& traits = {})
    {
        return ShareOfBots(
            [&](std::uint64_t bot)
            {
                AskResult const result = SellerAsk(in, SellerOf(bot, traits), config);
                return result.way == AuctionWords::Reason::Unread && result.ask == 400;
            });
    };
    double const sloppy = unread(linen, {0.0, -0.8});
    double const plain = unread(linen);
    double const thorough = unread(linen, {0.0, 0.8});
    double const fullest = unread(linen, {0.0, 1.0});
    Check(sloppy > plain && plain > thorough && thorough > 0.0 && fullest == 0.0 && unread(bare) == plain,
          "non-readers: a minority asks its belief, the less thorough the more (" + Percent(sloppy) + ", " +
              Percent(plain) + ", " + Percent(thorough) + ", none of the most thorough), on an empty shelf too");

    // Speculation: six lots at 20 that sell in time, the price seen rising from 100 to 120: above the lowest by the
    // rise
    AskInput rising = linen;
    std::vector<AuctionIndex::OfferLine> six;
    for (std::uint32_t id = 11; id <= 16; ++id)
        six.push_back(StandingLot(id, 20, 400));
    AuctionIndex::CurrentOffers const sixShelf = ShelfOf(six);
    rising.shelf = &sixShelf;
    auto const speculating = [&](AskInput const& in, double sense, std::uint32_t shortPrice)
    {
        return ShareOfBots(
            [&](std::uint64_t bot)
            {
                Seller seller = SellerOf(bot, {0.0, sense});
                seller.longPrice = 100;
                seller.shortPrice = shortPrice;
                return SellerAsk(in, seller, config).ask > Ask(in, config).ask;
            });
    };
    double const shrewd = speculating(rising, 0.8, 120);
    double const canny = speculating(rising, 0.4, 120);
    double const neutral = speculating(rising, 0.0, 120);
    Seller shown = SellerOf(1, {0.0, 1.0});
    shown.longPrice = 100;
    shown.shortPrice = 120;
    std::uint64_t const raised = SellerAsk(rising, shown, config).ask;
    Check(Ask(rising, config).ask == 400 && shrewd > canny && canny > 0.0 && neutral == 0.0 && raised == 480,
          "speculation: the more money sense, the more list a rising good above the lowest, by the rise (" +
              std::to_string(raised) + "; " + Percent(shrewd) + ", " + Percent(canny) + ", none at neutral)");
    AskInput slow = rising;
    slow.itemRecord = ItemAtRate(0.5 / 24.0, config);
    Check(speculating(rising, 0.8, 100) == 0.0 && speculating(rising, 0.8, 103) == 0.0 &&
              ViewQueue(slow, config).state == ListingState::Slow && speculating(slow, 0.8, 120) == 0.0,
          "speculation: control: no rise, a rise under the notice or a slow good, none (caught)");

    // Away from the auctioneer the seller's ask is the rule's, so Stock and Visit read one rule
    AskInput away = linen;
    away.shelf = nullptr;
    Check(ShareOfBots(
              [&](std::uint64_t bot)
              { return Equal(SellerAsk(away, SellerOf(bot, {-1.0, -1.0, 4.0f}), config), Ask(away, config)); }) == 1.0,
          "seller: away from the auctioneer the seller's ask is the rule's");
}

// ---- AH27b: the seller's terms as chances (the reserve, the margin, the length) ----
// What one lot's terms come to over SELLERS bots: the start bids and buyouts seen, the start bids' mean depth from the
// belief (at most the buyout) down to the floor, and the bots astray: a start bid outside the floor and the belief
struct TermsSeen
{
    bool lists{false};
    double sales{0.0};  // lots the house sells while the rule's listing runs
    std::uint64_t lowStart{std::numeric_limits<std::uint64_t>::max()};
    std::uint64_t highStart{0};
    std::uint64_t lowAsk{std::numeric_limits<std::uint64_t>::max()};
    std::uint64_t highAsk{0};
    double depth{0.0};
    std::uint64_t astray{0};
};

TermsSeen SeeTerms(AskInput const& in, AuctionConfig const& terms, SellerTraits const& traits = {})
{
    AskResult const base = Ask(in, terms);
    QueueView const view = ViewQueue(in, terms);
    TermsSeen seen;
    seen.lists = base.kind == AskResult::Kind::List;
    seen.sales = ExpectedSales(view, in, terms, base.hours);
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
    {
        AskResult const result = SellerAsk(in, SellerOf(bot, traits), terms);
        std::uint64_t const lowest = result.floor == NEVER_LISTS ? 1 : std::max<std::uint64_t>(result.floor, 1);
        std::uint64_t const top = std::max(std::min(view.belief, result.ask), lowest);
        seen.lowStart = std::min(seen.lowStart, result.startBid);
        seen.highStart = std::max(seen.highStart, result.startBid);
        seen.lowAsk = std::min(seen.lowAsk, result.ask);
        seen.highAsk = std::max(seen.highAsk, result.ask);
        if (top > lowest)
            seen.depth += static_cast<double>(top - std::min(result.startBid, top)) / static_cast<double>(top - lowest);
        seen.astray += result.startBid >= lowest && result.startBid <= top ? 0 : 1;
    }
    seen.depth /= static_cast<double>(SELLERS);
    return seen;
}

// A check whose figures the record reads: printed as well
void Shown(bool ok, std::string const& what)
{
    std::cout << "seller terms: " << what << '\n';
    Check(ok, what);
}

// Each term by its direction, with every chance on
void CheckSellerTerms()
{
    // Linen as in CheckSellerChances: believed at 400 for 20, the tendency 380 behind six lots that sell in time
    AuctionConfig config;
    AskInput linen = Lot(20, 5);
    linen.typical.unitPrice = 20;
    linen.typical.sample = 5;
    linen.itemRecord = ItemAtRate(7.0 / 24.0, config);
    std::vector<AuctionIndex::OfferLine> lots;
    for (std::uint32_t id = 1; id <= 7; ++id)
        lots.push_back(StandingLot(id, 20, id <= 3 ? 200 : id <= 6 ? 300 : 400));
    AuctionIndex::CurrentOffers const shelf = ShelfOf(lots);
    linen.shelf = &shelf;
    AuctionIndex::CurrentOffers const empty;
    AskInput bare = linen;
    bare.shelf = &empty;
    AskInput fewer = linen;
    fewer.itemRecord = ItemAtRate(2.0 / 24.0, config);
    AskInput rare = linen;
    rare.itemRecord = ItemAtRate(0.5 / 24.0, config);
    AskResult const rule = Ask(linen, config);
    AskResult const top = Ask(bare, config);
    AskResult const slow = Ask(rare, config);
    Shown(rule.kind == AskResult::Kind::List && rule.ask == 380 && rule.startBid == 380 && rule.hours == 24 &&
              top.kind == AskResult::Kind::List && top.ask == 440 && top.startBid == 400 && top.hours == 12 &&
              slow.kind == AskResult::Kind::List && slow.hours == 48,
          "terms: the planted lots: in the queue 380 from 380 for 24 h, on an empty shelf 440 from 400 for 12 h, rare "
          "linen " +
              std::to_string(slow.ask) + " for " + std::to_string(slow.hours) + " h");

    // The reserve: between the floor and the expected price, deeper the faster the item sells
    TermsSeen const fast = SeeTerms(linen, config);
    TermsSeen const middling = SeeTerms(fewer, config);
    TermsSeen const slowly = SeeTerms(rare, config);
    TermsSeen const scarce = SeeTerms(bare, config);
    Shown(fast.lists && middling.lists && slowly.lists && fast.astray + middling.astray + slowly.astray == 0 &&
              fast.sales > middling.sales && middling.sales > slowly.sales && fast.depth > middling.depth &&
              middling.depth > slowly.depth,
          "reserve: start bids between the floor and the expected price, the faster the item sells the deeper: " +
              Percent(fast.depth) + ", " + Percent(middling.depth) + ", " + Percent(slowly.depth) +
              " of the way down at " + Fixed(fast.sales, 1) + ", " + Fixed(middling.sales, 1) + " and " +
              Fixed(slowly.sales, 1) + " lots sold while the listing runs");
    Shown(scarce.astray == 0 && scarce.lowStart < 400 && scarce.highStart == 400,
          "reserve: on an empty shelf the start bid under the expected price (" + std::to_string(scarce.lowStart) +
              " to " + std::to_string(scarce.highStart) + ")");
    Shown(scarce.lowAsk >= 400 && scarce.lowAsk < 440 && scarce.highAsk > 440 && scarce.highAsk <= 480,
          "margin: on an empty shelf the buyout a drawn margin over the expected price (" +
              std::to_string(scarce.lowAsk) + " to " + std::to_string(scarce.highAsk) +
              ", the rule's step 440 within)");

    // The length: around the state's, a step shorter by impatience and a need of gold, a step longer by patience and a
    // full purse
    // The length is drawn whether or not the price drawn lists at it, so the habit is read off the draw itself
    auto const lasting = [&](AskInput const& in, std::uint32_t hours, SellerTraits const& traits)
    {
        QueueView const view = ViewQueue(in, config);
        bool const sells = SellsAtBelief(in, config, view);
        return ShareOfBots([&](std::uint64_t bot)
                           { return DrawnHours(SellerOf(bot, traits), view.hours, sells) == hours; });
    };
    double const hastyShort = lasting(linen, 12, {-0.8});
    double const plainShort = lasting(linen, 12, {0.0});
    double const patientShort = lasting(linen, 12, {0.8});
    double const hastyLong = lasting(linen, 48, {-0.8});
    double const plainLong = lasting(linen, 48, {0.0});
    double const patientLong = lasting(linen, 48, {0.8});
    Shown(hastyShort > plainShort && plainShort > patientShort && patientLong > plainLong && plainLong > hastyLong,
          "length: around the state's 24 h, shorter for " + Percent(hastyShort) + ", " + Percent(plainShort) + ", " +
              Percent(patientShort) + " and longer for " + Percent(hastyLong) + ", " + Percent(plainLong) + ", " +
              Percent(patientLong) + " of impatient, neutral and patient bots");
    // The need of gold: at neutral patience a broke bot lists shorter, a flush one longer, each only that way
    SellerTraits const broke{0.0, 0.0, 4.0f};
    SellerTraits const flush{0.0, 0.0, 0.1f};
    double const brokeShort = lasting(linen, 12, broke);
    double const flushShort = lasting(linen, 12, flush);
    double const brokeLong = lasting(linen, 48, broke);
    double const flushLong = lasting(linen, 48, flush);
    Shown(brokeShort > plainShort && flushShort == plainShort && flushLong > plainLong && brokeLong == plainLong,
          "length: at neutral patience shorter for " + Percent(brokeShort) + ", " + Percent(plainShort) + ", " +
              Percent(flushShort) + " and longer for " + Percent(brokeLong) + ", " + Percent(plainLong) + ", " +
              Percent(flushLong) + " of broke, even and flush bots");
    // The calm: on the shelf of the six cheaper lots a lot at the belief sells in time, behind linen's seven it does
    // not; both list for 24 h. Where it sells, money sense and patience discount the need; where not, nothing does
    std::vector<AuctionIndex::OfferLine> const cheaper(lots.begin(), lots.begin() + 6);
    AuctionIndex::CurrentOffers const cheaperShelf = ShelfOf(cheaper);
    AskInput sold = linen;
    sold.shelf = &cheaperShelf;
    bool const planted = SellsAtBelief(sold, config, ViewQueue(sold, config)) &&
                         !SellsAtBelief(linen, config, ViewQueue(linen, config)) && Ask(sold, config).hours == 24;
    double const sensibleSold = lasting(sold, 12, {0.0, 0.8, 4.0f});
    double const carelessSold = lasting(sold, 12, {0.0, -0.8, 4.0f});
    double const patientSold = lasting(sold, 12, {0.8, 0.0, 4.0f});
    double const patientUnsold = lasting(linen, 12, {0.8, 0.0, 4.0f});
    Shown(planted && sensibleSold < carelessSold && patientSold < patientUnsold,
          "length: a broke bot whose lot sells in time waits: with money sense shorter for " + Percent(sensibleSold) +
              " against " + Percent(carelessSold) + " of careless ones; a patient one " + Percent(patientSold) +
              " against " + Percent(patientUnsold) + " where the lots ahead do not sell in time");
    Shown(lasting(linen, 12, {0.0, 0.8, 4.0f}) == lasting(linen, 12, {0.0, -0.8, 4.0f}) &&
              lasting(sold, 12, {0.8}) == lasting(linen, 12, {0.8}),
          "length: control: where the lots ahead do not sell in time money sense holds no broke bot back, and a "
          "patient bot not short of gold lists as short on both shelves (caught)");
    // At the ends: rare linen worth ten times as much, so that a day's listing pays its deposit at its chance too; the
    // cheap one's day lies under its floor (the least deposit of 100 copper at a lone sale's chance of 0.39), so it
    // keeps 48 h
    std::vector<AuctionIndex::OfferLine> dearLots;
    for (AuctionIndex::OfferLine const& lot : lots)
        dearLots.push_back(StandingLot(static_cast<std::uint32_t>(lot.id), 20, lot.buyout * 10));
    AuctionIndex::CurrentOffers const dearShelf = ShelfOf(dearLots);
    AskInput dear = rare;
    dear.typical.unitPrice = 200;
    dear.shelf = &dearShelf;
    double const longer = lasting(bare, 24, {1.0});
    double const shorter = lasting(dear, 24, {-1.0});
    Shown(longer > 0.0 && lasting(bare, 48, {1.0}) == 0.0 && Ask(dear, config).hours == 48 && shorter > 0.0 &&
              lasting(dear, 12, {-1.0}) == 0.0 && lasting(rare, 12, {-1.0}) == 0.0,
          "length: never two steps from the state's: from 12 h " + Percent(longer) +
              " of patient bots list for 24 h, none for 48; from 48 h " + Percent(shorter) +
              " of impatient ones for 24 h, none for 12; cheap rare linen " + Percent(lasting(rare, 24, {-1.0})) +
              " for 24 h");
    std::uint64_t astray = 0;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
        for (AskInput const* in : {&linen, &bare, &rare, &dear})
        {
            AskResult const result = SellerAsk(*in, SellerOf(bot, {-1.0 + 2.0 * (bot % 5) / 4.0}), config);
            AskResult const at = QueueTerms(*in, config, ViewQueue(*in, config), result.ask, result.hours);
            // The start bid is the reserve drawn over these terms
            bool const same = result.kind == at.kind && result.floor == at.floor && result.deposit == at.deposit &&
                              result.hours == at.hours && result.p == at.p;
            astray += result.kind == AskResult::Kind::List && same ? 0 : 1;
        }
    Shown(astray == 0, "length: every drawn length lists, its chance, floor and deposit at that length (" +
                           std::to_string(astray) + " astray)");
}

// AH.36: a drawn price is never raised to its floor. Planted (AH30b's trace): a gear piece behind five lots that do not
// sell within its listing; a seller whose drawn price stands above them decides as the rule does (holds the piece or
// lists at the rule's ask). Control: there the terms at the drawn price have a floor far above the belief, and a price
// raised to it would list, so the case reaches what the raise listed
void CheckDrawnNotRaised()
{
    AuctionConfig config;
    AskInput piece = Lot(1, 1500);
    piece.typical.unitPrice = 6000;
    piece.typical.sample = 5;
    piece.itemRecord = ItemAtRate(0.02, config);
    std::vector<AuctionIndex::OfferLine> lots;
    for (std::uint32_t id = 1; id <= 5; ++id)
        lots.push_back(StandingLot(id, 1, 5000));
    AuctionIndex::CurrentOffers const shelf = ShelfOf(lots);
    piece.shelf = &shelf;
    QueueView const view = ViewQueue(piece, config);
    AskResult const rule = Ask(piece, config);
    std::uint64_t above = 0;
    std::uint64_t astray = 0;
    std::uint64_t raisedLists = 0;
    std::uint64_t lowestFloor = NEVER_LISTS;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
    {
        Seller const seller = SellerOf(bot, {0.8, 0.0, 0.1f});
        std::uint64_t const drawn = DrawnAsk(piece, seller, config, view);
        if (drawn <= 5000)
            continue;
        ++above;
        AskResult const terms = QueueTerms(piece, config, view, drawn, view.hours);
        lowestFloor = std::min(lowestFloor, terms.floor);
        if (terms.floor != NEVER_LISTS)
            raisedLists +=
                QueueTerms(piece, config, view, terms.floor, view.hours).kind == AskResult::Kind::List ? 1 : 0;
        AskResult const result = SellerAsk(piece, seller, config);
        // A held lot has no start bid to compare; a listed one carries the drawn reserve
        astray += result.kind == rule.kind && result.ask == rule.ask && result.floor == rule.floor ? 0 : 1;
    }
    std::cout << "drawn not raised: " << above << " of " << SELLERS << " bots draw above the five lots; the rule "
              << (rule.kind == AskResult::Kind::List ? "lists at " + std::to_string(rule.ask) : std::string("holds"))
              << " (floor " << rule.floor << "); the drawn price's lowest floor " << lowestFloor
              << " against the belief " << view.belief << "; raised, " << raisedLists << " would list\n";
    Check(above > 0 && astray == 0,
          "seller: a drawn price behind lots that do not sell in time is not raised: " + std::to_string(above) +
              " bots above the five lots decide as the rule (" +
              (rule.kind == AskResult::Kind::List ? "lists at " + std::to_string(rule.ask) : std::string("holds")) +
              "), " + std::to_string(astray) + " astray");
    Check(lowestFloor != NEVER_LISTS && lowestFloor > 10 * view.belief && raisedLists == above,
          "seller: control: there the drawn price's floor is far above the belief (" + std::to_string(lowestFloor) +
              " to " + std::to_string(view.belief) + ") and a price raised to it lists (caught)");
}

// The floor search: random lots, shelves and bots; no drawn price is raised: every listed ask is the drawn
// price (at the drawn or the state's length) or the rule's ask, and none lies under its floor
void SearchSellerFloor()
{
    std::uint64_t asks = 0;
    std::uint64_t listed = 0;
    std::uint64_t drawnUnder = 0;
    std::uint64_t notDrawn = 0;
    std::uint64_t ruled = 0;
    std::uint64_t underFloor = 0;
    std::uint64_t badStart = 0;
    std::uint64_t moved = 0;
    std::uint64_t reserved = 0;
    std::uint64_t lengthened = 0;
    std::uint64_t badHours = 0;
    std::uint64_t heldRuleLists = 0;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 27);
        Dice dice{rng};
        for (int trial = 0; trial < 3000; ++trial)
        {
            AuctionConfig config;
            AskInput in = Lot(dice.Range(1, 20), dice.Range(1, 400), RandomFees(dice));
            std::uint32_t const typical = dice.Range(1, 3000);
            if (dice.Pick(90))
            {
                in.typical.unitPrice = typical;
                in.typical.sample = dice.Range(1, 20);
            }
            else
                in.reference = typical;
            in.itemRecord = ItemAtRate(dice.Real(0.005, 2.0), config);
            if (dice.Pick(30))
                in.keepWorth = dice.Range(0, typical * in.count);
            in.expiredSteps = dice.Range(0, config.RelistLimit + 1);
            in.beliefFactor = dice.Real(0.5, 1.5);
            std::vector<AuctionIndex::OfferLine> lots;
            std::uint32_t const standing = dice.Range(0, 12);
            for (std::uint32_t id = 1; id <= standing; ++id)
            {
                std::uint32_t const count = dice.Range(1, 20);
                auto const unit = static_cast<std::uint32_t>(std::max(1.0, typical * dice.Real(0.2, 2.0)));
                lots.push_back(StandingLot(id, count, unit * count));
            }
            AuctionIndex::CurrentOffers const shelf = ShelfOf(lots, standing + (dice.Pick(20) ? dice.Range(0, 30) : 0));
            in.shelf = &shelf;
            Seller seller;
            seller.bot = rng();
            seller.listing = rng();
            seller.patience = dice.Real(-1.0, 1.0);
            seller.thrift = dice.Real(-1.0, 1.0);
            seller.thoroughness = dice.Real(-1.0, 1.0);
            seller.weight = {1.0f, static_cast<float>(dice.Real(0.05, 5.0))};
            seller.longPrice = typical;
            seller.shortPrice = static_cast<std::uint32_t>(typical * dice.Real(0.7, 1.6));
            QueueView view = ViewQueue(in, config);
            QueueView const stateView = view;
            std::uint32_t const stateHours = view.hours;
            view.hours = DrawnHours(seller, stateHours, SellsAtBelief(in, config, view));
            AskResult const drawn = QueueTerms(in, config, view, DrawnAsk(in, seller, config, view), view.hours);
            AskResult const drawnAtState =
                QueueTerms(in, config, stateView, DrawnAsk(in, seller, config, stateView), stateHours);
            AskResult const result = SellerAsk(in, seller, config);
            bool const under = drawn.floor == NEVER_LISTS || drawn.ask < drawn.floor;
            ++asks;
            drawnUnder += under ? 1 : 0;
            moved += QueueTerms(in, config, view, result.ask, result.hours).floor != result.floor ? 1 : 0;
            badHours += result.hours == stateHours || result.hours == view.hours ? 0 : 1;
            heldRuleLists +=
                result.kind != AskResult::Kind::List && Ask(in, config).kind == AskResult::Kind::List ? 1 : 0;
            if (result.kind != AskResult::Kind::List)
                continue;
            ++listed;
            underFloor += result.floor == NEVER_LISTS || result.ask < result.floor ? 1 : 0;
            badStart +=
                result.startBid < std::max<std::uint64_t>(result.floor, 1) || result.startBid > result.ask ? 1 : 0;
            reserved += result.startBid < std::min(view.belief, result.ask) ? 1 : 0;
            lengthened += result.hours != stateHours ? 1 : 0;
            bool const asDrawn = (result.hours == view.hours && result.ask == drawn.ask) ||
                                 (result.hours == stateHours && result.ask == drawnAtState.ask);
            bool const asRule = result.hours == stateHours && result.ask == Ask(in, config).ask;
            notDrawn += asDrawn || asRule ? 0 : 1;
            ruled += under ? 1 : 0;
        }
    }
    std::cout << "seller floor search: " << asks << " asks, " << listed << " listed; drawn under the floor "
              << drawnUnder << ", of them listed at the state's length or the rule's ask " << ruled
              << "; start bids under the belief (reserve) " << reserved << ", lengths not the state's " << lengthened
              << "; counterexamples: under the floor " << underFloor << ", neither the drawn nor the rule's ask "
              << notDrawn << ", start bid " << badStart << ", floor moved " << moved << ", length " << badHours
              << ", held where the rule lists " << heldRuleLists << '\n';
    Check(underFloor == 0 && notDrawn == 0 && badStart == 0 && moved == 0 && badHours == 0 && heldRuleLists == 0 &&
              listed > asks / 4,
          "seller: no drawn price raised: every listed ask the drawn price (at the drawn or the state's length) or the "
          "rule's ask, none under its floor, every start bid within the floor and the ask, every floor the rule's at "
          "the price and length listed, every length the state's or the drawn one, no lot held that the rule lists");
    Check(drawnUnder > 0 && reserved > 0 && lengthened > 0,
          "seller: control: drawn prices fall under the floor before it is read, reserves under the belief and "
          "lengths off the state's are drawn (caught)");
}

// The way back (AH28): a bot keeps its unsold steps on an item for its habit's time since the last one, between the
// least and the most, and forgets them after; bots differ in that time. Control: none forgets before the least
void CheckWayBack()
{
    constexpr std::uint64_t BOTS = 200;
    std::uint64_t kept = 0;
    std::uint64_t forgotten = 0;
    std::int64_t shortest = FORGET_SECONDS_MOST;
    std::int64_t longest = FORGET_SECONDS_LEAST;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        std::int64_t const seconds = ForgetSeconds(bot);
        shortest = std::min(shortest, seconds);
        longest = std::max(longest, seconds);
        kept += RememberedSteps(5, seconds - 1, bot) == 5 && RememberedSteps(5, FORGET_SECONDS_LEAST - 1, bot) == 5;
        forgotten += RememberedSteps(5, seconds, bot) == 0 && RememberedSteps(5, FORGET_SECONDS_MOST, bot) == 0;
    }
    Check(kept == BOTS && forgotten == BOTS,
          "way back: every bot keeps its steps until its time and forgets them after (control: none before the least)");
    Check(shortest >= FORGET_SECONDS_LEAST && longest <= FORGET_SECONDS_MOST && shortest < longest,
          "way back: the time is a habit by bot within its bounds (" + std::to_string(shortest / 3600) + " to " +
              std::to_string(longest / 3600) + " h)");
}

// The unsold steps' memory both the server and the simulation keep (AH11d, AuctionImperfect.h StepsOf, BeforeStep): a
// bot keeps its steps until its time and forgets them after (control: none before the least); the next step after
// forgetting is the first, with no step listed the same; the price reads fewer steps after a "same" while the relist
// limit reads all (control: with the reaction off both read all); past the limit the visit holds and the away worth
// is 0, and once the steps are forgotten both list
void CheckUnsoldSteps()
{
    constexpr std::uint32_t ITEM = 11982;
    constexpr std::int64_t START = 1000000;
    std::uint64_t remembered = 0;
    std::uint64_t forgotten = 0;
    std::uint64_t restarted = 0;
    constexpr std::uint64_t BOTS = 200;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        AuctionMemory::SellerMemory memory;
        for (std::int64_t step = 0; step < 3; ++step)
        {
            BeforeStep(memory, ITEM, START + step * 3600, bot);
            memory.Held(ITEM);
        }
        memory.ListedSame(ITEM);
        std::int64_t const last = START + 2 * 3600;
        AuctionMemory::ItemMemory const item = memory.Of(ITEM);
        remembered += StepsOf(item, last + ForgetSeconds(bot) - 1, bot).all == 3 &&
                              StepsOf(item, last + FORGET_SECONDS_LEAST - 1, bot).all == 3
                          ? 1
                          : 0;
        forgotten += StepsOf(item, last + ForgetSeconds(bot), bot).all == 0 ? 1 : 0;
        BeforeStep(memory, ITEM, last + ForgetSeconds(bot), bot);
        memory.Held(ITEM);
        AuctionMemory::ItemMemory const again = memory.Of(ITEM);
        restarted +=
            again.expiredSteps == 1 && again.kept == 0 && again.lastStepAt == last + ForgetSeconds(bot) ? 1 : 0;
    }
    Check(remembered == BOTS && forgotten == BOTS,
          "unsold steps: kept until the bot's time and forgotten after (control: none before the least)");
    Check(restarted == BOTS, "unsold steps: the next step after forgetting is the first, none listed the same");

    AuctionMemory::SellerMemory memory;
    for (int step = 0; step < 2; ++step)
    {
        BeforeStep(memory, ITEM, START, 7);
        memory.Expired(static_cast<std::uint32_t>(step + 1), ITEM);
    }
    memory.ListedSame(ITEM);
    UnsoldSteps const same = StepsOf(memory.Of(ITEM), START, 7);
    Check(same.all == 2 && same.priced == 1,
          "unsold steps: after a \"same\" the price reads 1 of 2 steps, the limit all");
    memory.Sold(9, ITEM, AuctionConfig{}.RelistLimit);
    Check(memory.Of(ITEM).kept == 0 && memory.Of(ITEM).lastStepAt == 0 && memory.Of(ITEM).expiredSteps == 0,
          "unsold steps: a sale forgets the steps, the time and the steps listed the same");

    Fees clock = FACTION_FEES;
    clock.rates.time = 1.0f / 6.0f;
    AuctionConfig const live = AtClock({}, clock);
    AskInput lot = Lot(1, 100, clock);
    lot.typical.unitPrice = 2000;
    lot.typical.sample = 3;
    lot.itemRecord = ItemAtRate(0.5, live);
    AuctionIndex::CurrentOffers const empty;
    std::uint64_t checked = 0;
    std::uint64_t wrong = 0;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        Seller const seller = SellerOf(bot, {static_cast<double>(bot % 21) / 10.0 - 1.0});
        AuctionMemory::SellerMemory steps;
        for (std::uint32_t step = 0; step <= live.RelistLimit; ++step)
        {
            BeforeStep(steps, ITEM, START, bot);
            steps.Held(ITEM);
        }
        auto const judged = [&](std::int64_t now, bool& visitLists, bool& awayKeeps)
        {
            UnsoldSteps const counted = StepsOf(steps.Of(ITEM), now, bot);
            AskInput atVisit = lot;
            atVisit.shelf = &empty;
            atVisit.expiredSteps = counted.priced;
            visitLists = WithinRelistLimit(SellerAsk(atVisit, seller, live), atVisit, counted.all, live).kind ==
                         AskResult::Kind::List;
            AskInput away = lot;
            away.expiredSteps = counted.priced;
            awayKeeps = StockWorthWithin(away, seller, counted.all, live) > lot.vendorPayout;
        };
        bool visitLists = false;
        bool awayKeeps = false;
        judged(START + ForgetSeconds(bot) + 1, visitLists, awayKeeps);
        if (!visitLists || !awayKeeps)
            continue;
        ++checked;
        judged(START + 60, visitLists, awayKeeps);
        wrong += visitLists || awayKeeps ? 1 : 0;
    }
    Check(checked > 0 && wrong == 0,
          "unsold steps: past the relist limit the visit holds and the away worth is 0, once forgotten both list (" +
              std::to_string(checked) + " bots, " + std::to_string(wrong) + " wrong)");
}

// AH14c, AH.45: a green whose own price lies under what its disenchant materials bring lists at that worth, never
// under it, and gives up after an unsold listing: the step down holds it at the visit and away it is no stock, so the
// stock judgement sends it to a vendor. Listing the same again tries the worth again; the relist limit stays the end
void CheckDisenchantFloor()
{
    constexpr std::uint32_t ITEM = 2589;
    constexpr std::uint32_t SELL_PRICE = 500;
    constexpr std::uint64_t OWN_PRICE = 1200;
    constexpr std::uint64_t WORTH = 3000;
    constexpr std::uint32_t CHEAPER = 1000;
    constexpr std::uint64_t BOTS = MADE_UP_BOTS;
    std::int64_t const start = 10 * ESTIMATE_PERIOD_SECONDS;
    Fees const clock = ServerClockFees();
    AuctionConfig const live = AtClock({}, clock);
    AskInput green = Lot(1, SELL_PRICE, clock);
    green.typical.unitPrice = OWN_PRICE;
    green.typical.sample = 3;
    green.reference = OWN_PRICE;
    AskInput plain = green;
    WithDisenchant(green, WORTH);
    AuctionIndex::CurrentOffers const empty;
    AuctionIndex::CurrentOffers const crowded =
        ShelfOf({StandingLot(1, 1, CHEAPER), StandingLot(2, 1, CHEAPER), StandingLot(3, 1, CHEAPER)});
    std::uint64_t firstListed = 0;
    std::uint64_t atWorth = 0;
    std::uint64_t crowdedListed = 0;
    std::uint64_t under = 0;
    std::uint64_t firstStock = 0;
    std::uint64_t heldAfter = 0;
    std::uint64_t givenUp = 0;
    std::uint64_t sameListed = 0;
    std::uint64_t sameStock = 0;
    std::uint64_t pastLimit = 0;
    std::uint64_t plainUnder = 0;
    std::uint64_t plainUnderVendor = 0;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        Seller const seller = SellerOf(bot, {static_cast<double>(bot % 21) / 10.0 - 1.0, 0.0});
        double const factor = SellerDraw(bot, SpreadGreed(bot, BOTS), start, ITEM, green);
        auto const at =
            [&](AskInput const& base, AuctionIndex::CurrentOffers const* shelf, std::uint32_t priced, std::uint32_t all)
        {
            AskInput lot = base;
            lot.beliefFactor = factor;
            lot.shelf = shelf;
            lot.expiredSteps = priced;
            AskResult const result = WithinRelistLimit(SellerAsk(lot, seller, live), lot, all, live);
            bool const lists = result.kind == AskResult::Kind::List;
            under += lists && base.disenchantWorth && result.ask < base.disenchantWorth ? 1 : 0;
            return result;
        };
        auto const stock = [&](std::uint32_t priced, std::uint32_t all)
        {
            AskInput away = green;
            away.beliefFactor = factor;
            away.expiredSteps = priced;
            return StockWorthWithin(away, seller, all, live);
        };
        // The first listing: at the worth on an empty shelf and behind cheaper lots, stock away
        AskResult const first = at(green, &empty, 0, 0);
        if (first.kind == AskResult::Kind::List)
        {
            ++firstListed;
            atWorth += first.ask == first.floor && first.floor >= WORTH ? 1 : 0;
        }
        crowdedListed += at(green, &crowded, 0, 0).kind == AskResult::Kind::List ? 1 : 0;
        firstStock += stock(0, 0) > green.vendorPayout ? 1 : 0;
        // Unsold, a step lower: held at the visit, no stock away (to a vendor)
        heldAfter += at(green, &empty, 1, 1).kind != AskResult::Kind::List ? 1 : 0;
        givenUp += stock(1, 1) == 0 ? 1 : 0;
        // Unsold, listed the same: the worth again; past the relist limit neither
        sameListed += at(green, &empty, 0, 1).kind == AskResult::Kind::List ? 1 : 0;
        sameStock += stock(0, 1) > green.vendorPayout ? 1 : 0;
        pastLimit += at(green, &empty, 0, live.RelistLimit + 1).kind != AskResult::Kind::List &&
                             stock(0, live.RelistLimit + 1) == 0
                         ? 1
                         : 0;
        // Control: without the materials' price the same green lists under that worth, never under the vendor's
        AskResult const control = at(plain, &empty, 0, 0);
        if (control.kind == AskResult::Kind::List)
        {
            plainUnder += control.ask < WORTH ? 1 : 0;
            plainUnderVendor += control.ask < SellTotal(plain) ? 1 : 0;
        }
    }
    Check(firstListed == BOTS && atWorth == BOTS && under == 0 && firstStock == BOTS,
          "disenchant floor: of " + std::to_string(BOTS) + " bots, " + std::to_string(firstListed) +
              " list a green priced " + std::to_string(OWN_PRICE) + " at its materials' worth " +
              std::to_string(WORTH) + " (" + std::to_string(atWorth) + " at the floor), " +
              std::to_string(crowdedListed) + " behind cheaper lots, " + std::to_string(under) +
              " under it; stock away for " + std::to_string(firstStock));
    Check(heldAfter == BOTS && givenUp == BOTS && sameListed == BOTS && sameStock == BOTS && pastLimit == BOTS,
          "disenchant floor: after an unsold listing a step lower " + std::to_string(heldAfter) + " hold and " +
              std::to_string(givenUp) + " give up (no stock, a vendor); listed the same " + std::to_string(sameListed) +
              " try the worth again; past the relist limit " + std::to_string(pastLimit) + " give up");
    Check(plainUnder > 0 && plainUnderVendor == 0, "disenchant floor: control: without the materials' price " +
                                                       std::to_string(plainUnder) +
                                                       " list under the worth, none under the vendor's pay (caught)");

    // MadeUpPrice is where SellerDraw takes the made-up factor; UnsoldStep is BeliefAsk's step
    AskInput unpriced = Lot(1, SELL_PRICE, clock);
    AskInput made = unpriced;
    made.costToMake = OWN_PRICE;
    std::uint64_t madeUpWrong = 0;
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        double const greed = SpreadGreed(bot, BOTS);
        double const madeUp = MadeUpFactor(bot, ITEM, start, ChoiceKey(start, ITEM, DrawSide::Seller), greed);
        std::array<AskInput const*, 3> const cases{&unpriced, &green, &made};
        for (AskInput const* lot : cases)
            madeUpWrong += MadeUpPrice(*lot) != (SellerDraw(bot, greed, start, ITEM, *lot) == madeUp);
    }
    auto const step = [&](double sales, AuctionConfig const& config)
    {
        AskInput lot = unpriced;
        lot.itemRecord.sales = sales;
        return UnsoldStep(lot, config);
    };
    Check(madeUpWrong == 0 && MadeUpPrice(unpriced) && !MadeUpPrice(green) && !MadeUpPrice(made) &&
              std::abs(step(0.0, live) - 0.40) < 1e-9 && std::abs(step(4.0, live) - 0.25) < 1e-9 &&
              std::abs(step(12.0, live) - (0.10 + 0.30 * 4.0 / 16.0)) < 1e-9,
          "rows: madeup where the seller draws the made-up factor (" + std::to_string(madeUpWrong) +
              " wrong); one unsold step 0.40 at no sales, 0.25 at 4");
    std::cout << "disenchant floor (AH14c): " << firstListed << " of " << BOTS << " list at the worth, "
              << crowdedListed << " behind cheaper lots, " << under << " under it; after an unsold step " << givenUp
              << " give up, listed the same " << sameListed << " again; control " << plainUnder << " under the worth\n";
}

// A seller stock check with its numbers in the output
void StockShown(bool ok, std::string const& what)
{
    std::cout << "seller stock: " << what << '\n';
    Check(ok, what);
}

// ---- AH28b: the seller's stock (AuctionImperfect.h) ----
// The unsold reaction by its direction, with controls: impatience and a need of gold send more lots to a vendor and
// money sense fewer; patience lists more the same again; money sense banks more, none where the bank has no room; the
// relist limit reads every unsold step though the price reads fewer. Holders: a habit of money sense; a lot is kept
// under the long memory and sold over it, the fuller the bank the less kept and the more sold; a stream of lots under
// the memory never fills a bank (control: with the fill ignored it does). Lot sizes and the mark-up as habits within
// their bounds
void CheckSellerStock()
{
    auto const share = [](SellerTraits const& traits, double room, UnsoldChoice choice)
    { return ShareOfBots([&](std::uint64_t bot) { return ChooseUnsold(SellerOf(bot, traits), room) == choice; }); };
    double const hasty = share({-0.8}, 0.5, UnsoldChoice::Vendor);
    double const calm = share({0.8}, 0.5, UnsoldChoice::Vendor);
    double const broke = share({0.0, 0.0, 4.0f}, 0.5, UnsoldChoice::Vendor);
    double const reserved = share({}, 0.5, UnsoldChoice::Vendor);
    double const sensible = share({0.0, 0.8}, 0.5, UnsoldChoice::Vendor);
    double const careless = share({0.0, -0.8}, 0.5, UnsoldChoice::Vendor);
    StockShown(hasty > calm && broke > reserved && sensible < careless,
               "unsold: to a vendor more often impatient (" + Percent(hasty) + " to " + Percent(calm) +
                   "), short of gold (" + Percent(broke) + " to " + Percent(reserved) + "), less with money sense (" +
                   Percent(sensible) + " to " + Percent(careless) + ")");
    double const patientSame = share({0.8}, 0.5, UnsoldChoice::Same);
    double const hastySame = share({-0.8}, 0.5, UnsoldChoice::Same);
    StockShown(patientSame > hastySame, "unsold: the same again more often patient (" + Percent(patientSame) + " to " +
                                            Percent(hastySame) + ")");
    double const sensibleBank = share({0.0, 0.8}, 0.5, UnsoldChoice::Bank);
    double const carelessBank = share({0.0, -0.8}, 0.5, UnsoldChoice::Bank);
    StockShown(sensibleBank > carelessBank && share({0.0, 0.8}, 0.0, UnsoldChoice::Bank) == 0.0,
               "unsold: to the bank more often with money sense (" + Percent(sensibleBank) + " to " +
                   Percent(carelessBank) + "); control: no room, none");
    StockShown(share({}, 0.5, UnsoldChoice::Lower) > 0.0 && share({}, 0.5, UnsoldChoice::Same) > 0.0 &&
                   share({}, 0.5, UnsoldChoice::Bank) > 0.0 && share({}, 0.5, UnsoldChoice::Vendor) > 0.0,
               "unsold: a neutral bot draws every reaction");
    AuctionConfig const config;
    AskResult listing;
    listing.kind = AskResult::Kind::List;
    AskInput const plain;
    StockShown(WithinRelistLimit(listing, plain, config.RelistLimit + 1, config).kind == AskResult::Kind::Hold &&
                   WithinRelistLimit(listing, plain, config.RelistLimit, config).kind == AskResult::Kind::List &&
                   PricedSteps(3, 1) == 2 && PricedSteps(1, 3) == 0,
               "unsold: the price reads the steps not listed the same after, the relist limit all of them");

    double const holdersSensible = ShareOfBots([](std::uint64_t bot) { return Holder(SellerOf(bot, {0.0, 0.8})); });
    double const holdersNeutral = ShareOfBots([](std::uint64_t bot) { return Holder(SellerOf(bot, {})); });
    double const holdersNone = ShareOfBots([](std::uint64_t bot) { return Holder(SellerOf(bot, {0.0, -1.0})); });
    StockShown(holdersSensible > holdersNeutral && holdersNeutral > 0.0 && holdersNone == 0.0,
               "holders: a habit of money sense (" + Percent(holdersSensible) + ", " + Percent(holdersNeutral) +
                   "; none without money sense)");
    StockShown(
        KeepChance(0.9, 0) > KeepChance(0.95, 0) && KeepChance(0.95, 0) > 0.0 && KeepChance(1.0, 0) == 0.0 &&
            KeepChance(0.9, 14) < KeepChance(0.9, 0) && KeepChance(0.5, BANK_SLOTS - 1) == 0.0,
        "holders: a lot is kept under the long memory, the deeper the more, none at it, less the fuller the bank, "
        "never into its last slot");
    StockShown(
        BankSellChance(1.1, 0) > BankSellChance(1.05, 0) && BankSellChance(1.05, 0) > 0.0 &&
            BankSellChance(1.0, 0) == 0.0 && BankSellChance(0.9, 20) > BankSellChance(0.9, 5) &&
            BankSellChance(0.5, BANK_SLOTS) == 1.0,
        "holders: a banked lot is sold over the long memory, the higher the more, none at it on an empty bank, the "
        "more the fuller the bank, every lot from a full one");
    auto const stream = [](bool fill)
    {
        Seller seller = SellerOf(7, {0.0, 0.8});
        seller.longPrice = 100;
        seller.shortPrice = 85;
        std::size_t banked = 0;
        std::size_t most = 0;
        for (std::uint64_t visit = 1; visit <= 400; ++visit)
        {
            seller.listing = visit * 7919;
            std::size_t const read = fill ? banked : 0;
            std::size_t out = 0;
            for (std::size_t lot = 0; lot < banked; ++lot)
            {
                Seller one = seller;
                one.listing ^= static_cast<std::uint64_t>(lot) << 24;
                out += SellsFromBank(one, read) ? 1 : 0;
            }
            banked -= out;
            banked += KeepsInBank(seller, fill ? banked : 0) ? 1 : 0;
            most = std::max(most, banked);
        }
        return most;
    };
    std::size_t const bounded = stream(true);
    std::size_t const unbounded = stream(false);
    StockShown(bounded > 0 && bounded < BANK_SLOTS && unbounded > BANK_SLOTS,
               "holders: lots offered under the memory at 400 visits fill a bank to " + std::to_string(bounded) +
                   " of " + std::to_string(BANK_SLOTS) + " slots; control: the fill ignored, " +
                   std::to_string(unbounded));

    // AH11f, the glue the server and the simulation share: no room for a bot that holds no stock or a full bank; a
    // carried lot never banked into the last slot, kept under the memory; a banked lot never kept over it by HOLD_SPAN;
    // the server's key the same within a hold period and new across, one per stack
    Seller under = SellerOf(7, {0.0, 0.8});
    under.longPrice = 100;
    under.shortPrice = 85;
    Seller over = under;
    over.shortPrice = 100 + static_cast<std::uint32_t>(std::lround(100.0 * HOLD_SPAN));
    bool intoLast = false;
    bool carriedKept = false;
    bool keptOver = false;
    bool keptUnder = false;
    for (std::uint64_t key = 1; key <= 2000; ++key)
    {
        under.listing = HoldKey(key, 0);
        over.listing = HoldKey(key, 0);
        intoLast = intoLast || BanksCarried(true, under, BANK_SLOTS - 1);
        carriedKept = carriedKept || BanksCarried(true, under, 0);
        keptOver = keptOver || KeepsBanked(true, over, 0);
        keptUnder = keptUnder || KeepsBanked(true, under, 0);
    }
    StockShown(UnsoldRoom(false, 0, false) == 0.0 && UnsoldRoom(true, 0, true) == 0.0 &&
                   UnsoldRoom(true, 3, false) == 1.0 - BankFill(4) && !BanksCarried(false, under, 0) &&
                   !KeepsBanked(false, under, 0) && !intoLast && carriedKept && !keptOver && keptUnder,
               "holders' glue: no room without a holder or with a full bank; a carried lot banked under the memory, "
               "never into the last slot; a banked lot kept under it, never over it by the hold span");
    // EC29b: a banked lot without a known price (no long or no short memory) is never kept; control: at a known
    // price equal to the memory it is (the hold band's lower edge, BankSellChance(1.0, 0) == 0)
    Seller unknown = SellerOf(7, {0.0, 0.8});
    Seller noRecent = unknown;
    noRecent.longPrice = 100;
    Seller atMemory = noRecent;
    atMemory.shortPrice = 100;
    bool keptUnknown = false;
    bool keptAtMemory = false;
    for (std::uint64_t key = 1; key <= 2000; ++key)
    {
        unknown.listing = noRecent.listing = atMemory.listing = HoldKey(key, 0);
        keptUnknown = keptUnknown || KeepsBanked(true, unknown, 0) || KeepsBanked(true, noRecent, 0);
        keptAtMemory = keptAtMemory || KeepsBanked(true, atMemory, 0);
    }
    StockShown(!keptUnknown && SellChance(unknown, 0) == 1.0 && keptAtMemory && SellChance(atMemory, 0) == 0.0,
               "holders' glue: a banked lot without a known price is never kept (wb-sale-stock's zero chance rows); "
               "control: kept at a known price equal to the memory");
    StockShown(!BankHasRoom(0) && !BankHasRoom(1) && BankHasRoom(2),
               "stock never takes the bank's last free slot; control: the old rule (freeSlots != 0) gave room at 1");
    StockShown(HoldKey(41, 0) == HoldKey(41, HOLD_PERIOD - 1) && HoldKey(41, HOLD_PERIOD) != HoldKey(41, 0) &&
                   HoldKey(41, HOLD_PERIOD) == HoldKey(41, 2 * HOLD_PERIOD - 1) && HoldKey(42, 0) != HoldKey(41, 0) &&
                   HoldPeriod(-5) == 0,
               "holders' key: one draw per stack within a hold period (" + std::to_string(HOLD_PERIOD) +
                   " s), a new one across");
    // Part 2's probe: the unsold reaction's bank share of a certain holder with an empty bank, and the listings a case
    // needs for one bank choice but with a chance under 1/1000
    auto const bankShare = [](auto const& traitsOf)
    {
        return ShareOfBots(
            [&traitsOf](std::uint64_t bot)
            { return ChooseUnsold(SellerOf(bot, traitsOf(bot)), UnsoldRoom(true, 0, false)) == UnsoldChoice::Bank; });
    };
    auto const listings = [](double share)
    { return share > 0.0 ? static_cast<long>(std::ceil(std::log(0.001) / std::log(1.0 - share))) : -1L; };
    double const spread =
        bankShare([](std::uint64_t bot) { return SellerTraits{DrawUnit(bot, 0x9A11), DrawUnit(bot, 0x9A12)}; });
    double const neutral = bankShare([](std::uint64_t) { return SellerTraits{}; });
    double const fullSense = bankShare([](std::uint64_t) { return SellerTraits{0.0, 1.0}; });
    double const keen = bankShare([](std::uint64_t) { return SellerTraits{-1.0, 1.0}; });
    StockShown(spread > 0.0 && neutral > 0.0 && fullSense > neutral && keen > fullSense,
               "probe: a holder's unsold lots to the bank, empty bank: traits spread " + Percent(spread) + " (K " +
                   std::to_string(listings(spread)) + "), neutral " + Percent(neutral) + " (K " +
                   std::to_string(listings(neutral)) + "), full money sense " + Percent(fullSense) + " (K " +
                   std::to_string(listings(fullSense)) + "), and impatient " + Percent(keen) + " (K " +
                   std::to_string(listings(keen)) + ")");

    std::map<std::uint32_t, std::uint32_t> sizes;
    bool single = true;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        ++sizes[LotUnits(bot, 3001, 10)];
        single = single && LotUnits(bot, 3003, 1) == 1;
    }
    StockShown(sizes.size() == LOT_SHARES.size() && sizes.begin()->first >= 1 && single,
               "lot sizes: bots list a good of ten in " + std::to_string(sizes.size()) + " sizes from " +
                   std::to_string(sizes.begin()->first) + " to " + std::to_string(sizes.rbegin()->first) +
                   "; one that comes alone stays alone");

    std::uint64_t lowest = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t highest = 0;
    std::uint32_t byProduct = 0;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        std::uint64_t const cost = MarkedUpCost(400, bot, 3004);
        lowest = std::min(lowest, cost);
        highest = std::max(highest, cost);
        byProduct += cost != MarkedUpCost(400, bot, 3005) ? 1 : 0;
    }
    StockShown(lowest >= 480 && highest <= 640 && lowest < highest && byProduct > 0 && MadeKeepWorth(400, 3) == 1200,
               "mark-up: a crafter's cost of materials of 400 lies at " + std::to_string(lowest) + " to " +
                   std::to_string(highest) + ", by crafter and product; a made lot is worth its materials");
}

// ---- AH11b: the rule finished (AH.37, AH.35 (b), AH.17 as applied) ----
// A rule check of AH11b with its numbers in the output
void RuleShown(bool ok, std::string const& what)
{
    std::cout << "rule: " << what << '\n';
    Check(ok, what);
}

// The full rule's seller config at AH30c's clock (rate 1/6, the starting chance in nominal hours)
AuctionConfig SeamConfig()
{
    AuctionConfig config;
    config.ChanceEvenHours = 4;
    return config;
}

// The lot of AH30c's two seam runs (dead-nohabits-s19.txt, model hour 503): a consumable of five in a slow glut, the
// house selling about 0.21 lots an hour; the state's 24 hours give a floor over the belief, 48 hours one under it
AskInput SeamLot()
{
    Fees fees = FACTION_FEES;
    fees.rates.time = 1.0f / 6.0f;
    AskInput lot = Lot(5, 25, fees);
    lot.reference = 100;
    lot.typical.unitPrice = 37;
    lot.typical.sample = 5;
    lot.itemRecord = {25.6, 147.4};
    lot.beliefFactor = 0.957;
    return lot;
}

// The seam (AH.37): away, a lot is stock where the seller's own terms at its belief list it, the length it draws
// first; every bot that keeps the seam lot lists it at the visit's empty shelf. Controls: the state's length alone
// (StockWorth) sends it to a vendor
void CheckStockSeam()
{
    AuctionConfig const config = SeamConfig();
    AskInput const lot = SeamLot();
    QueueView const view = ViewQueue(lot, config);
    AskResult const atState = QueueTerms(lot, config, view, view.belief, view.hours);
    AskResult const atLonger = QueueTerms(lot, config, view, view.belief, LISTING_HOURS[2]);
    AuctionIndex::CurrentOffers const empty;
    AskInput atVisit = lot;
    atVisit.shelf = &empty;
    std::uint64_t kept = 0;
    std::uint64_t astray = 0;
    std::uint64_t visitHolds = 0;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
    {
        double const patience = static_cast<double>(bot % 21) / 10.0 - 1.0;
        float const share = bot % 3 == 0 ? 0.1f : bot % 3 == 1 ? 1.0f : 4.0f;
        Seller const seller = SellerOf(bot, {patience, 0.0, share});
        if (StockWorthWithin(lot, seller, 0, config) <= lot.vendorPayout)
            continue;
        ++kept;
        std::uint32_t const drawn = DrawnHours(seller, view.hours, SellsAtBelief(lot, config, view));
        astray += drawn != view.hours && QueueTerms(lot, config, view, view.belief, drawn).kind == AskResult::Kind::List
                      ? 0
                      : 1;
        visitHolds += SellerAsk(atVisit, seller, config).kind == AskResult::Kind::List ? 0 : 1;
    }
    std::uint32_t const alone = StockWorth(lot, config);
    RuleShown(view.state == ListingState::Plenty && atState.kind == AskResult::Kind::Hold &&
                  atLonger.kind == AskResult::Kind::List,
              "seam: the lot of the two seam runs: belief " + std::to_string(view.belief) + ", floor " +
                  std::to_string(atState.floor) + " at the state's " + std::to_string(view.hours) + " h, " +
                  std::to_string(atLonger.floor) + " at 48 h");
    RuleShown(kept > 0 && kept < SELLERS && !astray && !visitHolds,
              "seam: away " + std::to_string(kept) + " of " + std::to_string(SELLERS) +
                  " bots keep it as stock, each at the longer length it draws (" + std::to_string(astray) +
                  " astray) and each lists it at the visit (" + std::to_string(visitHolds) + " hold)");
    RuleShown(alone <= lot.vendorPayout, "seam: control: the state's length alone sends it to a vendor (worth " +
                                             std::to_string(alone) + ", vendor " + std::to_string(lot.vendorPayout) +
                                             ")");
}

// AH11d's probe for the live case (c) and (a): a ring as the fixture makes its market (one unit, its vendor price,
// N sales at P a unit by stand-ins, H hours credited by `listed`, the item's and the kind's records alike, the 1/6
// clock), judged away by 200 sellers drawn as the server draws them (the estimate's belief, traits by bot): the share
// kept as stock only by its drawn length (StockWorthWithin over StockWorth at the state's length), the share kept at
// the state's length too and the share sent to a vendor; then the unsold reaction's shares over the same sellers
void ProbeUnsoldStock()
{
    Fees clock = FACTION_FEES;
    clock.rates.time = 1.0f / 6.0f;
    AuctionConfig const live = AtClock({}, clock);
    constexpr std::uint32_t ITEM = 11982;  // Viridian Band, uncommon, no template stats, sells to a vendor for 1062
    constexpr std::uint32_t SELL_PRICE = 1062;
    constexpr std::int64_t NOW = 1796840915;
    constexpr std::uint64_t BOTS = 200;
    auto const facts = [](std::uint64_t bot)
    {
        AuctionRules::SellerFacts drawn;
        drawn.drawId = 1000 + bot;
        drawn.greed = static_cast<double>((bot * 17) % 21) / 10.0 - 1.0;
        drawn.patience = static_cast<double>((bot * 37) % 21) / 10.0 - 1.0;
        drawn.thrift = static_cast<double>((bot * 53) % 21) / 10.0 - 1.0;
        drawn.thoroughness = static_cast<double>((bot * 71) % 21) / 10.0 - 1.0;
        drawn.weight = {1.0f, bot % 3 == 0 ? 0.1f : bot % 3 == 1 ? 1.0f : 4.0f};
        return drawn;
    };
    bool both = false;
    for (std::uint32_t const sales : {1u, 2u, 3u})
        for (std::uint32_t price = 1200; price <= 4000; price += 200)
            for (double const hours : {1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0, 128.0})
            {
                AuctionIndex::Evidence evidence;
                evidence.typical.unitPrice = price;
                evidence.typical.sample = sales;
                evidence.recent = evidence.typical;
                evidence.item = {static_cast<double>(sales), hours};
                evidence.kind = evidence.item;
                std::uint32_t drawnOnly = 0;
                std::uint32_t atState = 0;
                for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
                {
                    AuctionRules::SellerFacts const seller = facts(bot);
                    AskInput in = Lot(1, SELL_PRICE, clock);
                    in.reference = price;
                    in.typical = AuctionRules::ExpectedOf(seller.drawId, evidence);
                    in.itemRecord = evidence.item;
                    in.beliefFactor = AuctionRules::SellerDraw(seller.drawId, seller.greed, NOW, ITEM, in);
                    bool const state = StockWorth(in, live) > in.vendorPayout;
                    bool const drawn = StockWorthWithin(in, AuctionRules::SellerOf(seller, evidence, ITEM, NOW), 0,
                                                        live) > in.vendorPayout;
                    atState += state ? 1 : 0;
                    drawnOnly += drawn && !state ? 1 : 0;
                }
                both = both || (drawnOnly && drawnOnly + atState < BOTS);
                if (drawnOnly < BOTS / 10)
                    continue;
                std::cout << "probe (c): " << ITEM << " sales " << sales << " at " << price << ", listed " << hours
                          << " h: drawn length only " << drawnOnly << ", state's length " << atState << ", vendor "
                          << BOTS - drawnOnly - atState << " of " << BOTS << '\n';
            }
    Check(both, "probe (c): a ring's market where some sellers keep it only at their drawn length and others not");

    std::array<std::uint32_t, UNSOLD_CHOICE_COUNT> choices{};
    for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
    {
        Seller seller = AuctionRules::SellerOf(facts(bot), AuctionIndex::Evidence{}, ITEM, NOW);
        seller.listing = 5000 + bot;
        ++choices[static_cast<std::size_t>(ChooseUnsold(seller, 0.0))];
    }
    std::cout << "probe (a): unsold reactions of " << BOTS << " sellers, no bank room: lower "
              << choices[static_cast<std::size_t>(UnsoldChoice::Lower)] << ", same "
              << choices[static_cast<std::size_t>(UnsoldChoice::Same)] << ", vendor "
              << choices[static_cast<std::size_t>(UnsoldChoice::Vendor)] << ", bank "
              << choices[static_cast<std::size_t>(UnsoldChoice::Bank)] << '\n';
    Check(!choices[static_cast<std::size_t>(UnsoldChoice::Bank)] &&
              choices[static_cast<std::size_t>(UnsoldChoice::Lower)] &&
              choices[static_cast<std::size_t>(UnsoldChoice::Same)] &&
              choices[static_cast<std::size_t>(UnsoldChoice::Vendor)],
          "probe (a): with no bank room every reaction but the bank's is drawn");
}

// WPC33's second trace (profession coverage WPC.28): what JudgeStock decides for a bot that loots linen it has no use
// for, at the live rule and the 1/6 clock: its lot is stock (carried to an auctioneer) where AwayWorth
// (StockWorthWithin, the seller's terms at its belief, no shelf) beats the vendor's payout, else any vendor sells it.
// Linen sells to a vendor for 13 c; w6's market: lots posted at about 14 c a unit, sold 159 of 222, and the visit
// read a shelf of lots a few copper over the vendor's price. Printed per unit price (the typical price; the dearer
// rows stand for a crafter's demand price, WPC15's ceilings, lifting what lots sell for) and per sale rate (lots per
// listed hour): the share of 200 sellers that keep a stack of 20 and three stacks as stock, and at the visit the share
// that lists a stack on an empty shelf and behind 5 lots at the typical price
void ProbeLinenStock()
{
    Fees clock = FACTION_FEES;
    clock.rates.time = 1.0f / 6.0f;
    clock.rates.deposit = 1.0f / 6.0f;
    AuctionConfig const live = AtClock({}, clock);
    constexpr std::uint32_t ITEM = 2589;  // Linen Cloth
    constexpr std::uint32_t SELL_PRICE = 13;
    constexpr std::int64_t NOW = 1796840915;
    constexpr std::uint64_t BOTS = 200;
    constexpr std::uint8_t HOUSE = 2;
    auto const facts = [](std::uint64_t bot)
    {
        AuctionRules::SellerFacts drawn;
        drawn.drawId = 3000 + bot;
        drawn.greed = static_cast<double>((bot * 17) % 21) / 10.0 - 1.0;
        drawn.patience = static_cast<double>((bot * 37) % 21) / 10.0 - 1.0;
        drawn.thrift = static_cast<double>((bot * 53) % 21) / 10.0 - 1.0;
        drawn.thoroughness = static_cast<double>((bot * 71) % 21) / 10.0 - 1.0;
        drawn.weight = {1.0f, bot % 3 == 0 ? 0.1f : bot % 3 == 1 ? 1.0f : 4.0f};
        return drawn;
    };
    std::uint32_t keptAtW6 = 0;
    std::uint32_t keptAtDemand = 0;
    std::cout << "probe linen (WPC33 trace 2): unit c | sales/h | stock x20 | stock x60 | worth/payout x20 (median) | "
                 "visit lists x20: empty shelf, behind 5\n";
    for (double const rate : {0.0, 0.1, 0.35, 1.0, 3.0})
        for (std::uint32_t const price : {13u, 14u, 15u, 16u, 18u, 20u, 25u, 30u})
        {
            AuctionIndex::Evidence evidence;
            evidence.typical.unitPrice = price;
            evidence.typical.sample = 20;
            evidence.recent = evidence.typical;
            evidence.item = rate > 0.0 ? ItemAtRate(rate, live) : AuctionIndex::Record{};
            evidence.kind = evidence.item;
            AuctionIndex::CurrentOffers behind;
            for (std::uint32_t lot = 0; lot < 5; ++lot)
            {
                AuctionFacts line;
                line.id = 900 + lot;
                line.item = ITEM;
                line.count = 20;
                line.startBid = price * 20;
                line.buyout = price * 20;
                line.endTime = NOW + 3600;
                line.houseId = HOUSE;
                behind.cheapest.push_back(line);
            }
            behind.auctions = 5;
            behind.units = 100;
            behind.cheapestUnitBuyout = price;
            AuctionIndex::CurrentOffers const empty;
            std::uint32_t stock20 = 0;
            std::uint32_t stock60 = 0;
            std::uint32_t listsEmpty = 0;
            std::uint32_t listsBehind = 0;
            std::vector<std::uint32_t> worths;
            for (std::uint64_t bot = 1; bot <= BOTS; ++bot)
            {
                AuctionRules::SellerFacts const seller = facts(bot);
                Seller const drawn = AuctionRules::SellerOf(seller, evidence, ITEM, NOW);
                auto const lotOf = [&](std::uint32_t units)
                {
                    AskInput in = Lot(units, SELL_PRICE, clock);
                    in.houseId = HOUSE;
                    in.typical = AuctionRules::ExpectedOf(seller.drawId, evidence);
                    in.itemRecord = evidence.item;
                    in.beliefFactor = AuctionRules::SellerDraw(seller.drawId, seller.greed, NOW, ITEM, in);
                    return in;
                };
                AskInput const stack = lotOf(20);
                std::uint32_t const worth = StockWorthWithin(stack, drawn, 0, live);
                worths.push_back(worth);
                stock20 += worth > stack.vendorPayout ? 1 : 0;
                AskInput const three = lotOf(60);
                stock60 += StockWorthWithin(three, drawn, 0, live) > three.vendorPayout ? 1 : 0;
                AskInput atEmpty = stack;
                atEmpty.shelf = &empty;
                listsEmpty += SellerAsk(atEmpty, drawn, live).kind == AskResult::Kind::List ? 1 : 0;
                AskInput atBehind = stack;
                atBehind.shelf = &behind;
                listsBehind += SellerAsk(atBehind, drawn, live).kind == AskResult::Kind::List ? 1 : 0;
            }
            std::sort(worths.begin(), worths.end());
            if (rate == 0.35 && price == 14)
                keptAtW6 = stock20;
            if (rate == 1.0 && price == 20)
                keptAtDemand = stock20;
            std::cout << "  " << price << " | " << rate << " | " << stock20 << " | " << stock60 << " | "
                      << worths[worths.size() / 2] << "/" << 20 * SELL_PRICE << " | " << listsEmpty << ", "
                      << listsBehind << '\n';
        }
    Check(keptAtDemand >= keptAtW6, "probe linen: a demand price keeps at least the share w6's price level keeps");
}

// AH.35 (b): a use line pays at most its worth, at a flush bot's share as at the reserve's; a poor bot's share lowers
// it; a bag, gear and a path line keep the bot's share, so a flush bot's bag line pays over the worth (the control)
void CheckWorthShare()
{
    CopperWeight const flush{1.0f, 0.1f};
    CopperWeight const poor{1.0f, 4.0f};
    auto const use = [](std::uint32_t vendor, CopperWeight weight)
    { return CeilingOf(UseLine(900, 1, 1000, vendor, 0, weight)); };
    auto const path = [](std::uint32_t vendor, CopperWeight weight)
    { return CeilingOf(PathLine(900, 1, 600, 1000, weight, 0, vendor)); };
    std::uint64_t const auctionOnly = CeilingOf(PathLine(900, 1, 125, 0, {1.0f, 0.125f}, 0, 0));
    std::uint64_t const flushBag = BagCeiling(1000, 0, flush);
    std::uint64_t const flushGear = CeilingOf(GearWorth::GearLine(900, 1000, 0, flush));
    RuleShown(use(0, flush) == 1000 && use(800, flush) == 800,
              "share: a flush bot's use line pays at most the worth 1000 (" + std::to_string(use(0, flush)) +
                  "), or the vendor's 800 (" + std::to_string(use(800, flush)) + ")");
    RuleShown(use(0, poor) == 250 && use(0, {}) == 1000,
              "share: a poor bot's under it (" + std::to_string(use(0, poor)) + "); an unknown need at the worth");
    RuleShown(path(0, flush) > 1000 && path(800, flush) == 800 && auctionOnly == 1000 && path(0, poor) == 250 &&
                  path(0, {}) == 0,
              "share: a path line keeps the bot's share (flush " + std::to_string(path(0, flush)) +
                  ", the vendor's 800, an auction-only material at the price its climb assumed " +
                  std::to_string(auctionOnly) + ", poor " + std::to_string(path(0, poor)) + ", unknown need none)");
    RuleShown(flushBag > 1000 && flushGear > 1000 && BagCeiling(1000, 0, poor) == 250,
              "share: control: a flush bot's bag and gear lines keep its share and pay over the worth (" +
                  std::to_string(flushBag) + ", " + std::to_string(flushGear) + ")");

    // WPC35d: a path line's worth is the path's own number, so the buyer's belief draw leaves it: an auction-only
    // vellum counted at 40 copper by a bot at share 0.17 keeps its ceiling of 40 at a draw of 0.8 (wpc-scroll's
    // Shulda: 33 with the draw). Control: a use line's worth carries the draw
    BuyLine const vellum = PathLine(38682, 1, 7, 0, {1.0f, 0.17f}, 0, 0);
    std::uint64_t const vellumDrawn = CeilingOf(DrawnLine(vellum, 0.8));
    BuyLine const food = UseLine(900, 1, 1000, 0, 0, flush);
    std::uint64_t const foodDrawn = CeilingOf(DrawnLine(food, 0.8));
    RuleShown(CeilingOf(vellum) == 41 && vellumDrawn == CeilingOf(vellum),
              "draw: a path line keeps its ceiling at a buyer's draw of 0.8 (" + std::to_string(vellumDrawn) + ")");
    RuleShown(foodDrawn == 800 && CeilingOf(food) == 1000,
              "draw: control: a use line's worth carries the draw (" + std::to_string(foodDrawn) + " of 1000)");
}

// AH.17 as applied: a cheap product made for sale lists at its floor where no lot stands ahead (control: the same lot
// not made for sale holds); a lot made for skill carries its materials' cost as its belief and, unsold, lists under
// it; a lot made for sale never lists under its materials' cost
void CheckMadeLot()
{
    AuctionConfig config;
    AuctionIndex::CurrentOffers const empty;
    AskInput probe = Lot(1, 30);
    probe.itemRecord = ItemAtRate(0.05, config);
    probe.shelf = &empty;
    probe.reference = 1;
    std::uint64_t const floor = Ask(probe, config).floor;
    AskInput cheap = probe;
    cheap.costToMake = floor * 4 / 5;
    cheap.reference = 0;
    AskResult const held = Ask(cheap, config);
    cheap.madeForSale = true;
    cheap.keepWorth = MadeKeepWorth(cheap.costToMake * 4 / 5, 1);
    AskResult const listed = Ask(cheap, config);
    cheap.shelf = nullptr;
    std::uint32_t const stock = StockWorth(cheap, config);
    RuleShown(floor != NEVER_LISTS && held.kind == AskResult::Kind::Hold && listed.kind == AskResult::Kind::List &&
                  listed.ask == floor && stock > cheap.vendorPayout,
              "made: a product made for sale at a cost of " + std::to_string(cheap.costToMake) +
                  " lists at its floor " + std::to_string(listed.ask) + " on an empty shelf and is stock away (" +
                  std::to_string(stock) + "); control: not made for sale it holds");

    constexpr std::uint64_t MATERIALS = 400;
    AskInput skill = Lot(1, 10);
    skill.itemRecord = ItemAtRate(1.0, config);
    AskInput sale = skill;
    AsMade(skill, MATERIALS, false, 11, 3004);
    AsMade(sale, MATERIALS, true, 11, 3004);
    RuleShown(skill.costToMake == MATERIALS && !skill.madeForSale && !skill.keepWorth &&
                  sale.costToMake == MarkedUpCost(MATERIALS, 11, 3004) && sale.madeForSale &&
                  sale.keepWorth == MadeKeepWorth(MATERIALS, 1),
              "made: a lot made for sale carries its marked-up cost and keep worth; one made for skill its materials' "
              "cost alone, unmarked");
    std::uint64_t skillLowest = MATERIALS;
    std::uint32_t skillUnderAt = 0;
    std::uint64_t saleLowest = std::numeric_limits<std::uint64_t>::max();
    std::uint32_t saleHeld = 0;
    for (std::uint32_t steps = 0; steps <= config.RelistLimit; ++steps)
    {
        skill.expiredSteps = steps;
        sale.expiredSteps = steps;
        AskResult const skillAsk = Ask(skill, config);
        AskResult const saleAsk = Ask(sale, config);
        if (skillAsk.kind == AskResult::Kind::List && skillAsk.ask < skillLowest)
        {
            skillLowest = skillAsk.ask;
            skillUnderAt = skillUnderAt ? skillUnderAt : steps;
        }
        if (saleAsk.kind == AskResult::Kind::List)
            saleLowest = std::min(saleLowest, saleAsk.ask);
        else
            ++saleHeld;
    }
    RuleShown(skillUnderAt >= 1 && skillLowest < MATERIALS && saleLowest >= MATERIALS && !saleHeld,
              "made: of materials of " + std::to_string(MATERIALS) + ", a lot made for skill lists at " +
                  std::to_string(skillLowest) + " after " + std::to_string(skillUnderAt) +
                  " unsold step(s); one made for sale never under " + std::to_string(saleLowest) + " over " +
                  std::to_string(config.RelistLimit + 1) + " steps, never held");

    // EC47: a lot made for sale where the asks price the product first asks their limit, never under its marked-up
    // paid materials, and never lists under the materials it paid for at any step, draw or size. Controls: the lot
    // carried its materials' value under what was paid (the fault EC40a found), or read no asks (the rule before)
    std::uint32_t lots = 0;
    std::uint32_t underPaid = 0;
    std::uint32_t firstUnderAsks = 0;
    std::uint32_t valuedUnderPaid = 0;
    std::uint32_t blindUnderAsks = 0;
    std::uint32_t asksLots = 0;
    for (std::uint64_t const paid : {50ull, 137ull, 390ull, 811ull, 2000ull})
        for (std::uint64_t const asked : {std::uint64_t{0}, paid / 2, paid, 3 * paid, std::uint64_t{1500}})
            for (std::uint64_t bot = 1; bot <= 8; ++bot)
                for (std::uint32_t const count : {1u, 5u})
                    for (double const factor : {0.7, 1.0, 1.3})
                        for (std::uint32_t steps = 0; steps <= config.RelistLimit; ++steps)
                        {
                            AskInput base = Lot(count, 10);
                            base.itemRecord = ItemAtRate(1.0, config);
                            base.expiredSteps = steps;
                            base.beliefFactor = factor;
                            AskInput made = base;
                            AsMade(made, paid, true, bot, 3005, asked);
                            AskInput valued = base;
                            AsMade(valued, std::max<std::uint64_t>(paid / 3, 1), true, bot, 3005, asked);
                            AskInput blind = base;
                            AsMade(blind, paid, true, bot, 3005);
                            std::uint64_t const paidLot = paid * count;
                            AskResult const ask = Ask(made, config);
                            ++lots;
                            underPaid += ask.kind == AskResult::Kind::List && ask.ask < paidLot ? 1 : 0;
                            AskResult const valuedAsk = Ask(valued, config);
                            valuedUnderPaid += valuedAsk.kind == AskResult::Kind::List && valuedAsk.ask < paidLot;
                            if (steps || factor != 1.0 || !asked)
                                continue;
                            ++asksLots;
                            std::uint64_t const first =
                                std::max<std::uint64_t>(asked, MarkedUpCost(paid, bot, 3005)) * count;
                            firstUnderAsks += BeliefAsk(made, config) < first ? 1 : 0;
                            blindUnderAsks += BeliefAsk(blind, config) < asked * count ? 1 : 0;
                        }
    RuleShown(lots && !underPaid && asksLots && !firstUnderAsks,
              "made for sale (EC47): of " + std::to_string(lots) +
                  " lots none lists under the materials it paid for; " + "of " + std::to_string(asksLots) +
                  " first asks where the asks price it none under their limit " + "or its marked-up materials");
    RuleShown(valuedUnderPaid > 0 && blindUnderAsks > 0,
              "made for sale control (EC47): a lot carrying its materials' value, a third of what was paid, lists "
              "under it " +
                  std::to_string(valuedUnderPaid) + " times; a first ask reading no asks lies under their limit " +
                  std::to_string(blindUnderAsks) + " times (caught)");
    // EC52: a lot made for sale has one listing past the limit, at its paid materials, then none; away it is stock at
    // the same step. Controls: a looted lot and one made for skill get none
    std::uint32_t const past = config.RelistLimit + 1;
    AskInput last = Lot(1, 10);
    last.itemRecord = ItemAtRate(1.0, config);
    AskInput looted = last;
    AskInput forSkill = last;
    AsMade(last, MATERIALS, true, 11, 3004, 5 * MATERIALS);
    AsMade(forSkill, MATERIALS, false, 11, 3004);
    AskResult refused;
    Seller const seller = SellerOf(11, {});
    AuctionMemory::SellerMemory memory;
    std::uint32_t listings = 0;
    for (std::uint32_t expiry = 1; expiry <= past + 3; ++expiry)
    {
        memory.Expired(expiry, 3004);
        AskInput lot = last;
        lot.listedSteps = memory.Of(3004).listedSteps;
        std::uint32_t const steps = memory.Of(3004).expiredSteps;
        if (steps >= past && WithinRelistLimit(refused, lot, steps, config).kind == AskResult::Kind::List)
        {
            ++listings;
            memory.Listed(100 + expiry, 3004, 0, 1);
        }
    }
    // the sale of that listing leaves the item given up; control: a sale within the limit clears it
    std::uint32_t const spentSteps = memory.Of(3004).expiredSteps;
    memory.Listed(200, 3004, 0, 1);
    memory.Sold(200, 3004, config.RelistLimit);
    AuctionMemory::SellerMemory within;
    within.Held(3004);
    within.Listed(1, 3004, 0, 1);
    within.Sold(1, 3004, config.RelistLimit);
    RuleShown(
        spentSteps > config.RelistLimit && memory.Of(3004).expiredSteps == spentSteps && !within.Of(3004).expiredSteps,
        "made for sale (EC52): the sale of a listing past the limit keeps the item given up");
    AskInput spent = last;
    spent.listedSteps = past;
    AskResult const terms = WithinRelistLimit(refused, last, past, config);
    RuleShown(listings == 1 && terms.ask == MATERIALS && terms.floor == MATERIALS && terms.startBid == MATERIALS &&
                  StockWorthWithin(last, seller, past, config) > last.vendorPayout &&
                  StockWorthWithin(last, seller, past + 2, config) > last.vendorPayout &&
                  !StockWorthWithin(spent, seller, past + 2, config),
              "made for sale (EC52): one listing past the limit, at " + std::to_string(terms.ask) +
                  " copper, the paid materials, then none; steps that pass the limit by two keep it, and away it is "
                  "stock until it is spent");
    RuleShown(WithinRelistLimit(refused, looted, past, config).kind == AskResult::Kind::Hold &&
                  WithinRelistLimit(refused, forSkill, past, config).kind == AskResult::Kind::Hold &&
                  !StockWorthWithin(looted, seller, past, config),
              "made for sale control (EC52): a looted lot and one made for skill get no listing past the limit");
    AskInput noAsks = Lot(1, 10);
    AskInput withZero = noAsks;
    AsMade(noAsks, MATERIALS, true, 11, 3004);
    AsMade(withZero, MATERIALS, true, 11, 3004, 0);
    AskInput skillAsked = Lot(1, 10);
    AsMade(skillAsked, MATERIALS, false, 11, 3004, 5 * MATERIALS);
    RuleShown(noAsks.costToMake == withZero.costToMake && noAsks.keepWorth == withZero.keepWorth &&
                  skillAsked.costToMake == MATERIALS,
              "made (EC47): without asks a lot made for sale keeps its marked-up cost; one made for skill reads no "
              "asks");
}

// EC53 (EC.21): the asks left unbought raise any seller's ask, never over their price, and lower none. Random lots,
// shelves and sellers, each with and without asks; a raised ask over the asks' price is only its own floor.
// Controls: the same lots with the asks' price raised by a tenth pass the unraised one, and a lot without asks asks
// what it asked before the rule. A few copper rise: a unit sold at 6 is asked at 9 where buyers offered 9
void CheckAskedPrice()
{
    std::uint64_t lots = 0;
    std::uint64_t raised = 0;
    std::uint64_t lowered = 0;
    std::uint64_t over = 0;
    std::uint64_t controlOver = 0;
    std::uint64_t awayLower = 0;
    std::uint64_t beliefUnder = 0;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 53);
        Dice dice{rng};
        for (int trial = 0; trial < 4000; ++trial)
        {
            AskInput blind = RandomAsk(dice);
            AuctionConfig config;
            blind.beliefFactor = dice.Real(0.5, 1.5);
            std::uint64_t const own = std::max<std::uint64_t>(OwnBelief(blind, config) / Units(blind.count), 1);
            AuctionIndex::CurrentOffers shelf;
            for (std::uint32_t lot = dice.Pick(40) ? 0 : dice.Range(1, 6); lot; --lot)
            {
                AuctionIndex::OfferLine line;
                line.id = lot;
                line.houseId = 7;
                line.count = blind.count;
                line.buyout =
                    static_cast<std::uint32_t>(std::max<double>(static_cast<double>(own) * dice.Real(0.4, 2.0), 1.0)) *
                    blind.count;
                shelf.cheapest.push_back(line);
                ++shelf.auctions;
                shelf.units += line.count;
            }
            blind.shelf = &shelf;
            AskInput asked = blind;
            asked.askedEach =
                std::max<std::uint64_t>(static_cast<std::uint64_t>(static_cast<double>(own) * dice.Real(0.3, 4.0)), 1);
            AskInput control = asked;
            control.askedEach += control.askedEach / 10 + 1;
            Seller seller;
            seller.bot = rng();
            seller.listing = rng();
            seller.patience = dice.Real(-1.0, 1.0);
            seller.thrift = dice.Real(-1.0, 1.0);
            seller.thoroughness = dice.Real(-1.0, 1.0);
            seller.weight = {1.0f, static_cast<float>(dice.Real(0.05, 5.0))};
            std::uint64_t const most = asked.askedEach * Units(asked.count);
            QueueView const view = ViewQueue(asked, config);
            QueueView const ownView = ViewQueue(blind, config);
            std::uint64_t const before = DrawPrice(blind, seller, config, ownView).ask;
            std::uint64_t const after = DrawPrice(asked, seller, config, view).ask;
            std::uint64_t const wrong = DrawPrice(control, seller, config, ViewQueue(control, config)).ask;
            AskResult const terms = SellerAsk(asked, seller, config);
            AskResult const ownTerms = SellerAsk(blind, seller, config);
            ++lots;
            raised += after > before ? 1 : 0;
            lowered += after < before ? 1 : 0;
            over += (after > before && after > most) ||
                            (terms.ask > ownTerms.ask && terms.ask > most && terms.ask > terms.floor)
                        ? 1
                        : 0;
            controlOver += wrong > before && wrong > most ? 1 : 0;
            beliefUnder += BeliefAsk(asked, config) < std::min(most, MAX_LOT_PRICE) ? 1 : 0;
            asked.shelf = nullptr;
            blind.shelf = nullptr;
            awayLower += StockWorth(asked, config) < StockWorth(blind, config) ? 1 : 0;
        }
    }
    RuleShown(raised && !lowered && !over && !beliefUnder && !awayLower,
              "asks (EC53): of " + std::to_string(lots) + " random lots the asks raise " + std::to_string(raised) +
                  ", lower " + std::to_string(lowered) + ", put " + std::to_string(over) + " over their price, leave " +
                  std::to_string(beliefUnder) + " beliefs under it and " + std::to_string(awayLower) +
                  " lots worth less as stock");
    RuleShown(controlOver > 0, "asks control (EC53): a price a tenth over the asks' passes it " +
                                   std::to_string(controlOver) + " times (caught)");

    AuctionConfig config;
    AuctionIndex::CurrentOffers const empty;
    AskInput ore = Lot(1, 5);
    ore.typical = {6, 9, 9.0};
    ore.itemRecord = ItemAtRate(1.0, config);
    ore.shelf = &empty;
    std::uint64_t const oreBefore = Ask(ore, config).ask;
    ore.askedEach = 9;
    AskResult const oreAsked = Ask(ore, config);
    RuleShown(oreBefore == 6 && oreAsked.ask == 9 && oreAsked.kind == AskResult::Kind::List,
              "asks (EC53): a unit that sold at 6 copper is asked at " + std::to_string(oreAsked.ask) +
                  " where buyers left without one offered 9; before the rule at " + std::to_string(oreBefore) +
                  ", 5 % of a few copper being none");
}

// A buyer check with its numbers in the output
void BuyerShown(bool ok, std::string const& what)
{
    std::cout << "buyer: " << what << '\n';
    Check(ok, what);
}

// ---- AH29b, AH29: demand and the bidders (AuctionImperfect.h) ----
// Demand on planted offers over the visits of many bots: at or under the reference value every visit buys; above it
// the share of visits that buy falls as the lot's price rises to the ceiling; none above the ceiling; both bounds carry
// the worth's factor; the purse bounds what is bought; the bag for full bags and an item without a reference value keep
// the ceiling; a worth bidder bids the visit's limit less the margin; a draw per bot, visit and item. The bidders by
// their direction: impatience bids the worth at once, money sense the least raise, the rest near the end; each kind's
// bid and patience; a led lot is on its way
void CheckBuyer()
{
    AuctionConfig config;
    constexpr std::uint64_t REFERENCE = 400;
    constexpr std::uint64_t VISIT = 7200;
    BuyLine const gear = LineOf(LineOwner::Gear, 2589, 1, 600.0, -1.0, 1.0f, 0);
    BuyLine const use = LineOf(LineOwner::Use, 2589, 1, 1200.0, -1.0, 1.0f, 0);
    BuyInput const purse = Wallet(0, 5000);
    // The share of the bots whose visit buys out a lot of one unit at a price, with demand
    auto const bought = [&](BuyLine const& line, std::uint32_t price, BuyInput const& buyer, double factor)
    {
        AuctionIndex::CurrentOffers const shelf = ShelfOf({StandingLot(60, 1, price)});
        return ShareOfBots(
            [&](std::uint64_t bot)
            {
                BuyChoice const choice = ChooseDemand(shelf, line, HOUSE_NEUTRAL, {}, buyer,
                                                      DemandLimit(line, REFERENCE, factor, bot, VISIT));
                return choice.kind == BuyKind::Buyout;
            });
    };
    static constexpr std::array<std::uint32_t, 7> PRICES = {300, 400, 600, 800, 1000, 1200, 1201};
    std::array<double, PRICES.size()> on{};
    std::string shares;
    for (std::size_t at = 0; at < PRICES.size(); ++at)
    {
        on[at] = bought(use, PRICES[at], purse, 1.0);
        shares += (at ? ", " : "") + std::to_string(PRICES[at]) + " " + Percent(on[at]);
    }
    bool falling = true;
    for (std::size_t at = 2; at + 1 < PRICES.size(); ++at)
        falling = falling && on[at] < on[at - 1];
    BuyerShown(on[0] == 1.0 && on[1] == 1.0 && falling && on[PRICES.size() - 1] == 0.0,
               "demand: reference 400, ceiling 1200, the visits that buy at " + shares);
    double const drawnUp = bought(DrawnLine(use, 1.2), 480, purse, 1.2);
    double const undrawn = bought(use, 480, purse, 1.0);
    BuyerShown(drawnUp == 1.0 && undrawn < 1.0,
               "demand: both bounds carry the worth's factor: at 1.2 a lot at 480 sells to every visit, at 1 to " +
                   Percent(undrawn));
    BuyInput const short350 = Wallet(0, 350);
    BuyerShown(bought(use, 300, short350, 1.0) == 1.0 && bought(use, 400, short350, 1.0) == 0.0,
               "demand: 350 spendable over the reserve buys a lot of 300 and not one of 400");
    BuyLine const bag = BagLine(2590, 1200, 0, {});
    std::uint32_t kept = 0;
    std::uint32_t redrawn = 0;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        std::uint64_t const limit = DemandLimit(use, REFERENCE, 1.0, bot, VISIT);
        kept += DemandLimit(bag, REFERENCE, 1.0, bot, VISIT) == CeilingOf(bag) &&
                DemandLimit(use, 0, 1.0, bot, VISIT) == CeilingOf(use) &&
                limit == DemandLimit(use, REFERENCE, 1.0, bot, VISIT);
        BuyLine other = use;
        other.item = 2591;
        redrawn += limit != DemandLimit(use, REFERENCE, 1.0, bot, VISIT + 3600) &&
                   limit != DemandLimit(other, REFERENCE, 1.0, bot, VISIT);
    }
    BuyerShown(kept == 200 && redrawn > 190,
               "demand: the bag and an item without a reference value keep the ceiling, a visit's draw repeats; " +
                   std::to_string(redrawn) + " of 200 bots draw anew at the next visit and for another item");
    AuctionIndex::OfferLine unbought = StandingLot(62, 1, 0);
    unbought.startBid = 100;
    unbought.endTime = 3600;
    AuctionIndex::CurrentOffers const bidShelf = ShelfOf({unbought});
    BuyInput const worthBuyer = BidderBuyer(purse, BidderKind::Worth, LineOwner::Use, FACTION_FEES, config);
    std::uint32_t atLimit = 0;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        std::uint64_t const limit = DemandLimit(use, REFERENCE, 1.0, bot, VISIT);
        BuyChoice const bid = ChooseDemand(bidShelf, use, HOUSE_NEUTRAL, {}, worthBuyer, limit);
        atLimit += bid.kind == BuyKind::Bid && bid.price == limit * (100 - BID_MARGIN_PERCENT) / 100;
    }
    BuyerShown(atLimit == 200, "demand: a worth bidder bids the visit's limit less 5 %");
    BuyInput const least = BidderBuyer(purse, BidderKind::LeastRaise, LineOwner::Gear, FACTION_FEES, config);

    auto const kindShare = [](double patience, double moneySense, BidderKind kind)
    { return ShareOfBots([&](std::uint64_t bot) { return BidderOf(bot, patience, moneySense) == kind; }); };
    double const hastyWorth = kindShare(-0.8, 0.5, BidderKind::Worth);
    double const calmWorth = kindShare(0.8, 0.5, BidderKind::Worth);
    double const sensibleLeast = kindShare(0.0, 0.9, BidderKind::LeastRaise);
    double const carelessLeast = kindShare(0.0, 0.1, BidderKind::LeastRaise);
    double const neutralWorth = kindShare(0.0, 0.5, BidderKind::Worth);
    double const neutralLeast = kindShare(0.0, 0.5, BidderKind::LeastRaise);
    double const neutralEnd = kindShare(0.0, 0.5, BidderKind::AtEnd);
    BuyerShown(hastyWorth > calmWorth && sensibleLeast > carelessLeast,
               "bidders: the worth more often impatient (" + Percent(hastyWorth) + " to " + Percent(calmWorth) +
                   "), the least raise more often with money sense (" + Percent(sensibleLeast) + " to " +
                   Percent(carelessLeast) + ")");
    BuyerShown(neutralWorth > 0.0 && neutralLeast > 0.0 && neutralEnd > 0.0,
               "bidders: at neutral traits each kind (worth " + Percent(neutralWorth) + ", least raise " +
                   Percent(neutralLeast) + ", near the end " + Percent(neutralEnd) + ")");
    std::int64_t const longest = LinePatienceSeconds(LineOwner::Gear, FACTION_FEES, config);
    BuyInput const atEnd = BidderBuyer(purse, BidderKind::AtEnd, LineOwner::Gear, FACTION_FEES, config);
    BuyInput const worth = BidderBuyer(purse, BidderKind::Worth, LineOwner::Gear, FACTION_FEES, config);
    BuyerShown(!least.bidByWorth && least.patienceSeconds == longest && worth.bidByWorth &&
                   worth.patienceSeconds == longest && atEnd.bidByWorth &&
                   atEnd.patienceSeconds == BID_PATIENCE_SECONDS && longest > BID_PATIENCE_SECONDS,
               "bidders: the least raise and the worth wait the line's " + std::to_string(longest / 3600) +
                   " h, near the end two hours");
    BuyLine wanted = gear;
    wanted.units = 3;
    AuctionIndex::CurrentOffers led = ShelfOf({StandingLot(61, 2, 500)});
    led.cheapest[0].bidder = 9;
    BuyerShown(LineAfterBids(wanted, led, 9).units == 1, "bidders: two units of a led lot are on their way");

    // AH11e: the visit's choice (server and simulation) and its skip word over the drawn limit
    using AuctionWords::Reason;
    AuctionIndex::CurrentOffers const within = ShelfOf({StandingLot(63, 1, 1000)});
    AuctionIndex::CurrentOffers const above = ShelfOf({StandingLot(64, 1, 1201)});
    auto const skipped = [](BuyChoice const& choice, Reason reason)
    { return choice.kind == BuyKind::Skip && choice.reason == reason; };
    std::uint32_t overLimit = 0;
    std::uint32_t boughtWithin = 0;
    std::uint32_t controls = 0;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        std::uint64_t const limit = DemandLimit(use, REFERENCE, 1.0, bot, VISIT);
        std::uint64_t const bagLimit = DemandLimit(bag, REFERENCE, 1.0, bot, VISIT);
        std::uint64_t const unreferenced = DemandLimit(use, 0, 1.0, bot, VISIT);
        BuyChoice const mid = ChooseAtVisit(within, use, HOUSE_NEUTRAL, {}, purse, limit);
        overLimit += limit < 1000 && skipped(mid, Reason::OverLimit);
        boughtWithin += limit >= 1000 && mid.kind == BuyKind::Buyout;
        controls += skipped(ChooseAtVisit(above, use, HOUSE_NEUTRAL, {}, purse, limit), Reason::OverCeiling) &&
                    skipped(ChooseAtVisit(above, bag, HOUSE_NEUTRAL, {}, purse, bagLimit), Reason::OverCeiling) &&
                    ChooseAtVisit(within, bag, HOUSE_NEUTRAL, {}, purse, bagLimit).kind == BuyKind::Buyout &&
                    ChooseAtVisit(within, use, HOUSE_NEUTRAL, {}, purse, unreferenced).kind == BuyKind::Buyout;
    }
    BuyerShown(overLimit > 0 && boughtWithin > 0 && overLimit + boughtWithin == 200 && controls == 200,
               "demand: a lot of 1000 within the ceiling is skipped over_limit by " + std::to_string(overLimit) +
                   " of 200 bots, bought by the others; controls: a lot over the ceiling stays over_ceiling, the bag "
                   "and an item without a reference value buy it");
    std::uint32_t same = 0;
    std::uint32_t cases = 0;
    std::uint32_t renamed = 0;
    for (BuyLine const& line : {use, gear, DrawnLine(use, 1.2), bag})
        for (BuyInput const& wallet : {purse, short350})
            for (std::uint32_t const price : PRICES)
            {
                AuctionIndex::CurrentOffers const shelf = ShelfOf({StandingLot(65, 1, price)});
                for (std::uint64_t bot = 1; bot <= 50; ++bot)
                {
                    std::uint64_t const limit = DemandLimit(line, REFERENCE, 1.2, bot, VISIT);
                    BuyChoice const visit = ChooseAtVisit(shelf, line, HOUSE_NEUTRAL, {}, wallet, limit);
                    BuyChoice const rule = ChooseDemand(shelf, line, HOUSE_NEUTRAL, {}, wallet, limit);
                    bool const word = visit.reason == rule.reason ||
                                      (rule.reason == Reason::OverCeiling && visit.reason == Reason::OverLimit);
                    same += visit.kind == rule.kind && visit.price == rule.price && visit.auctionId == rule.auctionId &&
                            word;
                    renamed += visit.reason == Reason::OverLimit;
                    ++cases;
                }
            }
    BuyerShown(same == cases && renamed > 0, "demand: the visit's choice is ChooseDemand's in " + std::to_string(same) +
                                                 " of " + std::to_string(cases) + " cases, " + std::to_string(renamed) +
                                                 " of its skips named over_limit");
}

// ---- AH22: the flipper (AuctionImperfect.h) ----
// The playable race and class pairs of 3.3.5 (race, class)
constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 62> PLAYABLE = {{
    {1, 1},  {1, 2},  {1, 4},  {1, 5},  {1, 6},  {1, 8},  {1, 9},  {2, 1},  {2, 3},  {2, 4},  {2, 6},  {2, 7},  {2, 9},
    {3, 1},  {3, 2},  {3, 3},  {3, 4},  {3, 5},  {3, 6},  {4, 1},  {4, 3},  {4, 4},  {4, 5},  {4, 6},  {4, 11}, {5, 1},
    {5, 4},  {5, 5},  {5, 6},  {5, 8},  {5, 9},  {6, 1},  {6, 3},  {6, 6},  {6, 7},  {6, 11}, {7, 1},  {7, 4},  {7, 6},
    {7, 8},  {7, 9},  {8, 1},  {8, 3},  {8, 4},  {8, 5},  {8, 6},  {8, 7},  {8, 8},  {10, 2}, {10, 3}, {10, 4}, {10, 5},
    {10, 6}, {10, 8}, {10, 9}, {11, 1}, {11, 2}, {11, 3}, {11, 5}, {11, 6}, {11, 7}, {11, 8},
}};
constexpr std::uint32_t ROLLED_BOTS = 100000;
constexpr std::uint32_t TRAIT_VERSION = 1;  // BotTraitMgr.cpp FirstVersion

// Economy EC20: recipes on the market. The buy side: a recipe the skill path learns from an item only the house lists
// is one unit of a path line at the fee the path counted; none for a rank, a trainer's recipe, a known spell, a held
// item or one a spawned vendor stocks. The sell side: a recipe item is stock only when a craft learns what it teaches,
// read from its second item spell (the core's learn trigger); the third, which the item usage read, is empty on every
// recipe (the real Pattern: Red Linen Robe row), so that reading kept every recipe of a held craft, known ones too
void CheckRecipeMarket()
{
    enum class Kind : std::uint8_t
    {
        Learn,
        Rank
    };
    struct Need
    {
        Kind kind;
        std::uint32_t spell;
        std::uint32_t copper;
        std::uint32_t item;
    };
    CopperWeight const atReserve{0.5f, 0.5f};  // share 1: the ceiling is the fee
    CopperWeight const poor{0.5f, 1.0f};       // share 2: half of it
    auto const nobody = [](std::uint32_t) { return 0u; };
    auto const anyone = [](std::uint32_t) { return true; };
    auto const payoutOf = [](std::uint32_t) { return 25u; };
    std::vector<Need> const needs = {{Kind::Learn, 3847, 400, 4345},   // a pattern only the house lists
                                     {Kind::Learn, 2389, 120, 0},      // a trainer's recipe
                                     {Kind::Rank, 3909, 500, 0},       // a rank
                                     {Kind::Learn, 3844, 300, 4346},   // known by now
                                     {Kind::Learn, 2403, 250, 2601},   // its item held
                                     {Kind::Learn, 7633, 200, 6272}};  // a spawned vendor stocks it
    auto const known = [](std::uint32_t spell) { return spell == 3844u; };
    auto const held = [](std::uint32_t item) { return item == 2601u ? 1u : 0u; };
    auto const vendor = [](std::uint32_t item) { return item == 6272u ? 220u : 0u; };
    std::vector<BuyLine> const lines =
        BuyList(RecipeLines(needs, Kind::Learn, atReserve, known, held, anyone, payoutOf, vendor));
    for (BuyLine const& line : lines)
        std::cout << "  EC20 recipe line " << line.item << " x" << line.units << " ceiling " << CeilingOf(line) << '\n';
    Check(lines.size() == 1 && lines[0].item == 4345 && lines[0].units == 1 && lines[0].owner == LineOwner::Path &&
              CeilingOf(lines[0]) == 400 && lines[0].excessUnitWorth == 25,
          "EC20: the pattern only the house lists is one path line at the fee the path counted (400)");
    std::vector<BuyLine> const poorLines =
        BuyList(RecipeLines(needs, Kind::Learn, poor, known, held, anyone, payoutOf, vendor));
    Check(poorLines.size() == 1 && CeilingOf(poorLines[0]) == 200,
          "EC20: a bot short of gold pays at most the fee over its need factor (200)");
    std::vector<BuyLine> const every =
        BuyList(RecipeLines(needs, Kind::Learn, atReserve, nobody, nobody, anyone, payoutOf, nobody));
    Check(every.size() == 4, "control: without the known, held and vendor tests the three recipes they stop get lines");
    Check(BuyList(RecipeLines(needs, Kind::Rank, atReserve, nobody, nobody, anyone, payoutOf, nobody)).empty(),
          "EC20: a rank (no item) never gets a recipe line");

    // WPC46: a book's line, bought at the price the path counted; none once its pool holds nothing to learn (known) or
    // one is held
    std::vector<Need> const book = {{Kind::Learn, 64323, 200, 45912}};
    auto const booked = [&](auto const& knownBy, auto const& heldBy)
    { return BuyList(RecipeLines(book, Kind::Learn, atReserve, knownBy, heldBy, anyone, payoutOf, nobody)).size(); };
    auto const exhausted = [](std::uint32_t spell) { return spell == 64323u; };
    auto const holding = [](std::uint32_t item) { return item == 45912u ? 1u : 0u; };
    Check(booked(nobody, nobody) == 1, "WPC46: a book's line while its pool has something to learn");
    Check(!booked(exhausted, nobody), "WPC46: none with the pool exhausted");
    Check(!booked(nobody, holding), "WPC46: none while one is held");

    // WPC41: the item's terms. 9500 is sold for tokens alone, 9501 asks a standing the bot lacks and no vendor stocks
    // it, 9502 asks one it has
    std::vector<Need> const terms = {
        {Kind::Learn, 5001, 150, 9500}, {Kind::Learn, 5002, 150, 9501}, {Kind::Learn, 5003, 150, 9502}};
    std::map<std::uint32_t, Recipes::RecipeSource> const sources = {{9500, {9500, 1, 400, 0, 0, 1, 0, 0}},
                                                                    {9501, {9501, 0, 400, 0, 0, 0, 529, 5}},
                                                                    {9502, {9502, 0, 400, 0, 0, 0, 609, 5}}};
    std::vector<Recipes::Standing> const standings = {{529, 4}, {609, 5}};
    auto const rankOf = [&standings](std::uint32_t faction) { return Recipes::RankIn(standings, faction); };
    auto const usable = [&](std::uint32_t item) { return Recipes::HoldsStanding(sources.at(item), rankOf); };
    auto const goldVendor = [&](std::uint32_t item)
    { return Recipes::CanBuyRecipe(sources.at(item), 1, rankOf) ? sources.at(item).buyCopper : 0u; };
    auto const anyVendor = [&](std::uint32_t item)
    { return sources.at(item).vendors ? sources.at(item).buyCopper : 0u; };
    auto const itemsOf = [&](auto const& usableBy, auto const& vendorOf)
    {
        std::vector<std::uint32_t> items;
        for (BuyLine const& line :
             BuyList(RecipeLines(terms, Kind::Learn, atReserve, nobody, nobody, usableBy, payoutOf, vendorOf)))
            items.push_back(line.item);
        return items;
    };
    Check(
        itemsOf(usable, goldVendor) == std::vector<std::uint32_t>{9500, 9502},
        "WPC41: the house's line for an item sold only for tokens and for one whose standing the bot has, none for one "
        "whose standing it lacks");
    Check(itemsOf(usable, anyVendor) == std::vector<std::uint32_t>{9502},
          "control: the count of vendors stops the token item's line (caught)");
    Check(itemsOf(anyone, goldVendor) == std::vector<std::uint32_t>{9500, 9501, 9502},
          "control: the rank ignored buys an item the core lets the bot not use (caught)");

    // WPC49: a pattern one side's vendor sells: the house's line opens for the other side only
    Recipes::RecipeSource oneSide{9500, 1, 400, 1};
    oneSide.goldSides = 1;
    std::vector<Need> const sided = {{Kind::Learn, 5001, 150, 9500}};
    auto const linesFor = [&](std::uint8_t side)
    {
        auto const vendorOf = [&](std::uint32_t) { return Recipes::CanBuyRecipe(oneSide, side, rankOf) ? 400u : 0u; };
        return BuyList(RecipeLines(sided, Kind::Learn, atReserve, nobody, nobody, anyone, payoutOf, vendorOf)).size();
    };
    Check(linesFor(1) == 0 && linesFor(2) == 1,
          "WPC49: no line where the bot's side has the vendor, one for the other");

    // the sell side: what the item teaches, and whether a craft learns it
    struct Spell
    {
        std::uint32_t id;
        std::uint32_t trigger;
    };
    std::array<Spell, 3> const pattern = {{{483, 0}, {2389, 6}, {0, 0}}};  // item 2598, as item_template has it
    std::array<Spell, 3> const codex = {{{483, 0}, {600, 6}, {0, 0}}};     // item 3122, a priest's book
    Check(TaughtSpell(pattern[1].id, pattern[1].trigger) == 2389 && TaughtSpell(pattern[0].id, pattern[0].trigger) == 0,
          "EC20: a recipe teaches its second item spell, the one with the learn trigger");
    Check(TaughtSpell(pattern[2].id, pattern[2].trigger) == 0,
          "control: the third item spell, the old reading, teaches nothing on a real recipe (the fault, caught)");
    Recipe robe;
    robe.skill = static_cast<std::uint16_t>(Skill::Tailoring);
    robe.spell = 2389;
    robe.name = "Red Linen Robe";
    RecipeIndex const index = RecipeIndex::FromRecords({robe}, {}, {}, {}, {}, {});
    auto const stock = [&index](std::array<Spell, 3> const& spells)
    {
        return RecipeMayBeStock(ITEM_CLASS_RECIPE,
                                index.RecipeOf(TaughtSpell(spells[1].id, spells[1].trigger)) != nullptr);
    };
    Check(stock(pattern), "EC20: a pattern a craft learns may be auction stock");
    Check(!stock(codex), "EC20: a book no craft learns is not stock: a vendor buys it");
    Check(RecipeMayBeStock(ITEM_CLASS_ARMOR, false) && RecipeMayBeStock(ITEM_CLASS_RECIPE, true),
          "control: the rule leaves every other item and a learnable recipe as they were");
}

// The flipper's rank over bots rolled as the server rolls them (the pairs evenly): 1 in 100 within 0.8-1.2 %, every
// flipper at least as greedy as every other bot less the jitter; control: a draw blind to greed of the same share is
// not. Its kinds: three, stable per bot, each kind drawn over the bots. Its view: sales basis, a known kind, stock and
// no own line; the ordered item whatever its kind. Its line: the typical price less the cut, the deposit and 10 %, as
// an independent sum, none when nothing is left; under demand it keeps the ceiling while a use line of the same
// numbers is drawn. The visit's buyer is the simulation's two calls for every kind and owner
void CheckFlipperRules()
{
    std::vector<double> scores;
    std::uint32_t flippers = 0;
    std::uint32_t blind = 0;
    double flipperLeast = 2.0;
    double otherMost = -2.0;
    double blindLeast = 2.0;
    double blindOtherMost = -2.0;
    for (std::uint32_t guid = 1; guid <= ROLLED_BOTS; ++guid)
    {
        auto const [race, cls] = PLAYABLE[guid % PLAYABLE.size()];
        double const greed =
            -TraitRules::Unit(TraitRules::Roll(guid, TRAIT_VERSION, race, cls), TraitRules::Trait::Generosity);
        bool const flipper = IsFlipper(guid, greed);
        bool const drawn = DrawShare(guid, SALT_FLIPPER ^ 1) < 0.01;
        scores.push_back(greed + FLIPPER_JITTER * DrawShare(guid, SALT_FLIPPER));
        flippers += flipper;
        blind += drawn;
        if (flipper)
            flipperLeast = std::min(flipperLeast, greed);
        else
            otherMost = std::max(otherMost, greed);
        if (drawn)
            blindLeast = std::min(blindLeast, greed);
        else
            blindOtherMost = std::max(blindOtherMost, greed);
    }
    std::size_t const cut = scores.size() / 100;
    std::nth_element(scores.begin(), scores.begin() + cut, scores.end(), std::greater<>());
    double const share = static_cast<double>(flippers) / ROLLED_BOTS;
    double const blindShare = static_cast<double>(blind) / ROLLED_BOTS;
    std::ostringstream rank;
    rank << std::fixed << std::setprecision(4) << "flipper: " << flippers << " of " << ROLLED_BOTS << " rolled bots ("
         << share * 100.0 << " %) at score " << FLIPPER_SCORE << " (the 1 in 100 score " << scores[cut]
         << "); least flipper greed " << flipperLeast << ", most other greed " << otherMost
         << "; control: a blind draw of " << blindShare * 100.0 << " %, least greed " << blindLeast << ", most other "
         << blindOtherMost;
    BuyerShown(share >= 0.008 && share <= 0.012 && flipperLeast >= otherMost - FLIPPER_JITTER && blindShare >= 0.008 &&
                   blindShare <= 0.012 && blindLeast < blindOtherMost - FLIPPER_JITTER,
               rank.str());

    std::array<std::uint32_t, RESALE_KINDS.size()> drawnKinds{};
    bool kindsOk = true;
    for (std::uint64_t bot = 1; bot <= 1000; ++bot)
    {
        ResaleKindSet const kinds = ResaleKinds(bot);
        kindsOk = kindsOk && kinds == ResaleKinds(bot) && !(kinds[0] == kinds[1]) && !(kinds[0] == kinds[2]) &&
                  !(kinds[1] == kinds[2]);
        for (ResaleKind const& kind : kinds)
        {
            auto const at = std::find(RESALE_KINDS.begin(), RESALE_KINDS.end(), kind);
            kindsOk = kindsOk && at != RESALE_KINDS.end();
            if (at != RESALE_KINDS.end())
                ++drawnKinds[static_cast<std::size_t>(at - RESALE_KINDS.begin())];
        }
    }
    auto const [fewest, most] = std::minmax_element(drawnKinds.begin(), drawnKinds.end());
    BuyerShown(kindsOk && *fewest > 0,
               "flipper: 3 distinct kinds per bot, the same at every call; over 1000 bots each "
               "of the 10 kinds known by " +
                   std::to_string(*fewest) + " to " + std::to_string(*most));

    ResaleKindSet const known = {RESALE_KINDS[0], RESALE_KINDS[1], RESALE_KINDS[2]};
    ResaleItem const cloth{ITEM_CLASS_TRADE_GOODS, 5, 1, 0, 10, 0, AuctionIndex::PriceBasis::Sales};
    ResaleItem offered = cloth;
    offered.basis = AuctionIndex::PriceBasis::Offers;
    ResaleItem potion = cloth;
    potion.itemClass = ITEM_CLASS_CONSUMABLE;
    potion.subClass = 1;
    ResaleItem const whiteGear{ITEM_CLASS_ARMOR, 1, QUALITY_NORMAL, 5, 10, 0, AuctionIndex::PriceBasis::Sales};
    ResaleItem bound = cloth;
    bound.bonding = BONDING_ON_PICKUP;
    ResaleItem made = cloth;  // a made good no vendor pays for (WPC32)
    made.sellPrice = 0;
    ResaleItem unvalued = made;
    made.valued = true;
    BuyerShown(InResaleView(known, cloth, false, false) && !InResaleView(known, offered, false, false) &&
                   !InResaleView(known, cloth, true, false) && !InResaleView(known, potion, false, false) &&
                   InResaleView(known, potion, false, true) && !InResaleView(known, whiteGear, false, true) &&
                   !InResaleView(known, bound, false, false) && InResaleView(known, made, false, false) &&
                   !InResaleView(known, unvalued, false, false),
               "flipper: in view a known kind with a sales price, a made good the table values though no vendor pays "
               "for it; not an offers price, an own line, an unknown kind (unless ordered), white gear (even ordered), "
               "a bound item, one no vendor pays for and the table does not value");

    constexpr std::uint32_t UNITS = 5;
    constexpr std::uint64_t TYPICAL = 1000;
    constexpr std::uint32_t SELL = 50;
    BuyLine const wanted = LineOf(LineOwner::Use, 2589, UNITS, 0.0, -1.0, 1.0f, 0);
    BuyLine const resale = ResaleLine(wanted, TYPICAL, SELL, FACTION_FEES);
    std::uint64_t const lot = TYPICAL * UNITS;
    double const kept = static_cast<double>(lot) - Cut(FACTION_FEES, static_cast<std::uint32_t>(lot)) -
                        Deposit(FACTION_FEES, SELL, UNITS, LISTING_HOURS[1] * SECONDS_PER_HOUR) -
                        static_cast<double>(lot) * 0.1;
    auto const expected = static_cast<std::uint64_t>(std::floor(kept / UNITS));
    BuyLine const nothingLeft = ResaleLine(wanted, 10, 5000, FACTION_FEES);
    BuyLine const unpriced = ResaleLine(wanted, 0, SELL, FACTION_FEES);
    BuyerShown(resale.owner == LineOwner::Resale && resale.units == UNITS && CeilingOf(resale) == expected &&
                   expected > 0 && expected < TYPICAL && !CeilingOf(nothingLeft) && !CeilingOf(unpriced) &&
                   OwnerWord(LineOwner::Resale) == "resale",
               "flipper: a resale line's ceiling " + std::to_string(CeilingOf(resale)) + " of a typical " +
                   std::to_string(TYPICAL) + " is the typical less the cut, the deposit and 10 % (" +
                   std::to_string(expected) + "); none when nothing is left or no typical price");

    constexpr std::uint64_t REFERENCE = 400;
    constexpr std::uint64_t VISIT = 7200;
    BuyLine asUse = resale;
    asUse.owner = LineOwner::Use;
    std::uint32_t keptCeiling = 0;
    std::uint32_t useDrawn = 0;
    for (std::uint64_t bot = 1; bot <= 200; ++bot)
    {
        keptCeiling += DemandLimit(resale, REFERENCE, 1.0, bot, VISIT) == CeilingOf(resale);
        useDrawn += DemandLimit(asUse, REFERENCE, 1.0, bot, VISIT) < CeilingOf(asUse);
    }
    BuyerShown(keptCeiling == 200 && useDrawn > 190 && !AnswersPrice(resale, REFERENCE, 1.0) &&
                   AnswersPrice(asUse, REFERENCE, 1.0),
               "flipper: under demand a resale line keeps its ceiling at " + std::to_string(keptCeiling) +
                   " of 200 bots; control: a use line of the same numbers is drawn under it at " +
                   std::to_string(useDrawn));
}

// AH11c: the server's rule and the seller's builder. The builder maps the plain facts the server and the simulation
// fill; every listing names its price's choice with a price that fits it (the rule's where no drawn terms list); the
// starting chance in nominal hours; a stack in lots
void CheckLiveSeller()
{
    using AuctionWords::Reason;
    AuctionConfig const live;
    AuctionRules::SellerFacts const facts{77, 0.4, -0.3, 0.5, 0.2, {1.0f, 2.0f}};
    AuctionIndex::Evidence evidence;
    evidence.typical.unitPrice = 120;
    evidence.recent.unitPrice = 150;
    Seller const built = AuctionRules::SellerOf(facts, evidence, 2589, 3600);
    bool const mapped = built.bot == 77 && built.listing == ChoiceKey(3600, 2589, DrawSide::Seller) &&
                        built.patience == -0.3 && built.thrift == 0.5 && built.thoroughness == 0.2 &&
                        built.weight.exchange == 1.0f && built.weight.factor == 2.0f && built.longPrice == 120 &&
                        built.shortPrice == 150;
    AuctionRules::SellerFacts flush = facts;
    flush.weight.factor = 0.1f;
    Check(mapped && GoldNeed(AuctionRules::SellerOf(flush, evidence, 2589, 3600).weight) < GoldNeed(built.weight) &&
              AuctionRules::SellerOf(facts, evidence, 2589, 3601).listing != built.listing &&
              ChoiceKey(3600, 2589, DrawSide::Buyer) != built.listing,
          "seller builder: the facts field by field, the listing keyed by second, item and side; control: a flush "
          "purse needs gold less, another second or the buyer's side another key");
    Check(AuctionRules::ExpectedOf(77, evidence).unitPrice ==
                  ExpectedPrice(evidence.typical, evidence.recent, RecentWeight(77)).unitPrice &&
              Near(BeliefDraw(77, 0.4, 3600, 2589, evidence.item, DrawSide::Seller),
                   EstimateFactor(77, 2589, 3600, ChoiceKey(3600, 2589, DrawSide::Seller), evidence.item, 0.4,
                                  DrawSide::Seller)),
          "seller input: the memories' blend and the estimate's factor");

    // Linen believed at 400 for 20; three lots at 200, three at 300, one at 400 (CheckSellerChances' shelf)
    AskInput linen = Lot(20, 5);
    linen.typical.unitPrice = 20;
    linen.typical.sample = 5;
    linen.itemRecord = ItemAtRate(7.0 / 24.0, live);
    std::vector<AuctionIndex::OfferLine> lots;
    for (std::uint32_t id = 1; id <= 7; ++id)
        lots.push_back(StandingLot(id, 20, id <= 3 ? 200 : id <= 6 ? 300 : 400));
    AuctionIndex::CurrentOffers const shelf = ShelfOf(lots);
    linen.shelf = &shelf;
    AuctionIndex::Evidence flat;
    flat.typical.unitPrice = 20;
    AuctionIndex::Evidence rising = flat;
    rising.recent.unitPrice = 25;
    std::map<Reason, std::uint32_t> seen;
    std::uint32_t astray = 0;
    std::uint32_t inverted = 0;
    auto const tally = [&](AskInput const& in, AuctionRules::SellerFacts traits, AuctionIndex::Evidence const& memory)
    {
        std::map<Reason, std::uint32_t> ways;
        for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
        {
            traits.drawId = bot;
            AskResult const ask =
                SellerAsk(in, AuctionRules::SellerOf(traits, memory, 2589, static_cast<std::int64_t>(bot) * 60), live);
            ++ways[ask.way];
            ++seen[ask.way];
            if (ask.kind != AskResult::Kind::List)
                continue;
            inverted += ask.startBid > ask.ask ? 1 : 0;
            bool fits = true;
            if (ask.way == Reason::Undercut)
                fits = ask.ask < 200;
            else if (ask.way == Reason::Join)
                fits = ask.ask <= ask.belief;
            else if (ask.way == Reason::Above || ask.way == Reason::Empty)
                fits = ask.ask >= ask.belief;
            else if (ask.way == Reason::Speculate)
                fits = ask.ask > 200;
            astray += fits ? 0 : 1;
        }
        return ways;
    };
    tally(linen, {}, flat);
    tally(linen, {0, 0.0, 0.0, 0.8, 0.8, {}}, rising);
    AuctionIndex::CurrentOffers const none;
    AskInput bare = linen;
    bare.shelf = &none;
    tally(bare, {}, flat);
    AskInput kept = linen;
    kept.keepWorth = 1000000;
    std::map<Reason, std::uint32_t> const held = tally(kept, {}, flat);
    std::string counts;
    for (auto const& [way, count] : seen)
        counts += " " + std::string(AuctionWords::ReasonWord(way)) + " " + std::to_string(count);
    Check(seen[Reason::Undercut] && seen[Reason::Join] && seen[Reason::Above] && seen[Reason::Unread] &&
              seen[Reason::Speculate] && seen[Reason::Empty] && astray == 0 && inverted == 0 && held.size() == 1 &&
              held.begin()->first == Reason::Rule,
          "seller's choice: every word with a price that fits it, no buyout under its start bid (" + counts + ", " +
              std::to_string(astray) + " astray, " + std::to_string(inverted) +
              " inverted); a lot no drawn terms list is the rule's");

    Fees clock = FACTION_FEES;
    clock.rates.time = 1.0f / 6.0f;
    AuctionConfig const nominal = AtClock(live, clock);
    double const hours = RunningHours(clock, nominal, 24);
    Check(
        NominalEvenHours(24, 1.0 / 6.0) == 4 && nominal.ChanceEvenHours == 4 && Near(hours, 4.0) &&
            Near(SaleChance({}, hours, nominal), 0.5) && AtClock(live, FACTION_FEES).ChanceEvenHours == 24,
        "nominal start: at rate 1/6 a 24 h listing runs 4 h and sells at even odds with no record; control: at rate 1 "
        "the even odds stay at 24 h");

    std::map<std::uint32_t, std::uint32_t> sizes;
    std::uint32_t wrong = 0;
    for (std::uint64_t bot = 1; bot <= SELLERS; ++bot)
    {
        std::uint32_t const size = LotUnits(bot, 2589, 20);
        ++sizes[size];
        std::uint32_t left = 20;
        std::uint32_t parts = 0;
        while (left && size)
        {
            std::uint32_t const units = std::min(size, left);
            left -= units;
            ++parts;
        }
        std::uint32_t const lot = std::min<std::uint32_t>(size, 20);
        wrong += lot && parts == (20 + lot - 1) / lot ? 0 : 1;
    }
    Check(wrong == 0 && sizes.size() > 1 && LotUnits(5, 2589, 1) == 1,
          "lot sizes: a stack of 20 goes in lots of the bot's size (at most the stack), the last the rest (" +
              std::to_string(sizes.size()) + " sizes over the bots, " + std::to_string(wrong) +
              " wrong); a single unit stays one");
}

// ---- the buyers' spread (EC24) ----
// What one race counts: the core's refusals, the buyers left without a lot, the purchases over the ceiling
struct RaceCount
{
    std::uint32_t refused{0};
    std::uint32_t unserved{0};
    std::uint32_t overCeiling{0};
};

enum class RaceDraw : std::uint8_t
{
    Cheapest,  // today's choice before EC24: no band
    Band,      // the band, a draw per buyer (SpreadBuyer)
    Shared     // the fault: the band with one draw for every buyer
};

// One race at one publication: buyers of one unit read the same snapshot of the lots and come in waves that decide at
// once (one world tick: none sees another's purchase); the core takes a wave's buyouts in order and refuses a lot
// already sold, and a refused buyer decides again without its refusals. With gone (AuctionIndex::Gone) a buyer leaves
// out the lots sold before it decides; without, it reads the snapshot as published
RaceCount RunRace(std::vector<OfferInput> const& lots, std::uint32_t buyers, std::uint32_t wave, RaceDraw draw,
                  std::uint32_t band, bool gone, std::uint64_t seed, std::uint64_t ceiling)
{
    RaceCount count;
    std::vector<std::uint32_t> sold;
    auto const decide = [&](std::uint32_t buyer, std::vector<std::uint32_t> const& excluded)
    {
        std::vector<OfferInput> offers;
        for (OfferInput const& lot : lots)
            if (std::find(excluded.begin(), excluded.end(), lot.line.id) == excluded.end())
                offers.push_back(lot);
        BuyInput in = Wallet(ceiling, 1000000);
        if (draw != RaceDraw::Cheapest)
        {
            in = SpreadBuyer(in, draw == RaceDraw::Shared ? seed : seed * 1000 + buyer, 1, 1725);
            in.spreadPercent = band;
        }
        return ChooseBuy(offers, in);
    };
    auto const join = [](std::vector<std::uint32_t> a, std::vector<std::uint32_t> const& b)
    {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };
    for (std::uint32_t first = 0; first < buyers; first += wave)
    {
        std::uint32_t const last = std::min(buyers, first + wave);
        std::vector<std::uint32_t> const seen = gone ? sold : std::vector<std::uint32_t>{};
        std::vector<BuyChoice> choices;
        for (std::uint32_t buyer = first; buyer < last; ++buyer)
            choices.push_back(decide(buyer, seen));
        for (std::uint32_t buyer = first; buyer < last; ++buyer)
        {
            BuyChoice choice = choices[buyer - first];
            std::vector<std::uint32_t> refused;
            while (choice.kind == BuyKind::Buyout &&
                   std::find(sold.begin(), sold.end(), choice.auctionId) != sold.end())
            {
                ++count.refused;
                refused.push_back(choice.auctionId);
                choice = decide(buyer, join(refused, gone ? sold : std::vector<std::uint32_t>{}));
            }
            if (choice.kind != BuyKind::Buyout)
            {
                ++count.unserved;
                continue;
            }
            sold.push_back(choice.auctionId);
            count.overCeiling += choice.price > ceiling ? 1 : 0;
        }
    }
    return count;
}

void CheckSpread()
{
    // The band itself: lots of one unit at 1000, 1000, 1100 and 1200 for a need of 1 under a ceiling of 1300
    std::vector<OfferInput> const lots = {Offer(1, 1, 1000, 1, 0, SECONDS_12H), Offer(2, 1, 1000, 1, 0, SECONDS_12H),
                                          Offer(3, 1, 1100, 1, 0, SECONDS_12H), Offer(4, 1, 1200, 1, 0, SECONDS_12H)};
    std::array<std::uint32_t, 5> picked{};
    bool zeroSame = true;
    for (std::uint64_t bot = 0; bot < 400; ++bot)
    {
        BuyInput const plain = Wallet(1300, 100000);
        BuyInput spread = SpreadBuyer(plain, bot, 7, 1725);
        BuyChoice const choice = ChooseBuy(lots, spread);
        ++picked[choice.auctionId < picked.size() ? choice.auctionId : 0];
        spread.spreadPercent = 0;
        BuyChoice const zero = ChooseBuy(lots, spread);
        BuyChoice const today = ChooseBuy(lots, plain);
        zeroSame =
            zeroSame && zero.auctionId == today.auctionId && zero.kind == today.kind && zero.price == today.price;
    }
    Check(picked[1] && picked[2] && picked[3] && !picked[4] && !picked[0],
          "spread: a buyout is drawn among the lots within " + std::to_string(SPREAD_BAND_PERCENT) +
              " % of the cheapest, never one over it (" + std::to_string(picked[1]) + "/" + std::to_string(picked[2]) +
              "/" + std::to_string(picked[3]) + " of 1000/1000/1100, " + std::to_string(picked[4]) + " of 1200)");
    Check(zeroSame, "spread control: a band of 0 is today's choice, the cheapest");
    // Only buyouts the buyer would take: over the ceiling, out of the purse or a bid-only lot is never drawn
    std::vector<OfferInput> mixed = {Offer(1, 1, 1000, 1, 0, SECONDS_12H), Offer(2, 1, 1080, 1, 0, SECONDS_12H),
                                     Offer(3, 1, 0, 1, 0, SECONDS_12H)};
    mixed[2].line.startBid = 1010;
    bool kept = true;
    for (std::uint64_t bot = 0; bot < 200; ++bot)
    {
        BuyChoice const capped = ChooseBuy(mixed, SpreadBuyer(Wallet(1050, 100000), bot, 7, 1725));
        BuyChoice const purse = ChooseBuy(mixed, SpreadBuyer(Wallet(1300, 1050), bot, 7, 1725));
        kept = kept && capped.kind == BuyKind::Buyout && capped.auctionId == 1 && purse.kind == BuyKind::Buyout &&
               purse.auctionId == 1;
    }
    Check(kept, "spread: a lot over the ceiling, out of the purse or without a buyout is never drawn");
    BuyChoice const skipBand = ChooseBuy(lots, SpreadBuyer(Wallet(900, 100000), 3, 7, 1725));
    BuyChoice const skipToday = ChooseBuy(lots, Wallet(900, 100000));
    Check(skipBand.kind == BuyKind::Skip && skipBand.reason == skipToday.reason &&
              skipBand.auctionId == skipToday.auctionId,
          "spread: a skip keeps its nearest reason");

    // The race: five lots within the band, five buyers, many seeds; at once (one wave) and one after another in the
    // same publication (waves of one)
    std::vector<OfferInput> const shelf = {Offer(11, 1, 1000, 1, 0, SECONDS_12H), Offer(12, 1, 1000, 1, 0, SECONDS_12H),
                                           Offer(13, 1, 1000, 1, 0, SECONDS_12H), Offer(14, 1, 1050, 1, 0, SECONDS_12H),
                                           Offer(15, 1, 1100, 1, 0, SECONDS_12H)};
    constexpr std::uint32_t BUYERS = 5;
    constexpr std::uint64_t CEILING = 1300;
    for (std::uint32_t const wave : {BUYERS, 1u})
    {
        RaceCount cheapest, band, shared, gone, both, zero;
        for (std::uint64_t seed = 1; seed <= 200; ++seed)
        {
            auto const add = [](RaceCount& sum, RaceCount const& one)
            {
                sum.refused += one.refused;
                sum.unserved += one.unserved;
                sum.overCeiling += one.overCeiling;
            };
            add(cheapest, RunRace(shelf, BUYERS, wave, RaceDraw::Cheapest, 0, false, seed, CEILING));
            add(band, RunRace(shelf, BUYERS, wave, RaceDraw::Band, SPREAD_BAND_PERCENT, false, seed, CEILING));
            add(shared, RunRace(shelf, BUYERS, wave, RaceDraw::Shared, SPREAD_BAND_PERCENT, false, seed, CEILING));
            add(gone, RunRace(shelf, BUYERS, wave, RaceDraw::Cheapest, 0, true, seed, CEILING));
            add(both, RunRace(shelf, BUYERS, wave, RaceDraw::Band, SPREAD_BAND_PERCENT, true, seed, CEILING));
            add(zero, RunRace(shelf, BUYERS, wave, RaceDraw::Band, 0, false, seed, CEILING));
        }
        std::string const name = wave == BUYERS ? "at once" : "one after another";
        bool const served = !cheapest.unserved && !band.unserved && !shared.unserved && !gone.unserved &&
                            !both.unserved && !cheapest.overCeiling && !band.overCeiling && !both.overCeiling;
        Check(served, "spread race " + name + ": every buyer holds a lot, none over its ceiling");
        Check(band.refused < cheapest.refused,
              "spread race " + name + ": drawn within the band the buyers are refused less than with the cheapest " +
                  "first (" + std::to_string(band.refused) + " against " + std::to_string(cheapest.refused) + ")");
        Check(zero.refused == cheapest.refused, "spread race control " + name +
                                                    ": a band of 0 is refused as the cheapest first (" +
                                                    std::to_string(zero.refused) + ")");
        Check(shared.refused > band.refused, "spread race control " + name + ": one draw for every buyer is caught (" +
                                                 std::to_string(shared.refused) + " refusals against " +
                                                 std::to_string(band.refused) + ")");
        Check(both.refused <= band.refused && gone.refused <= cheapest.refused,
              "spread race " + name + ": leaving out the lots gone since the snapshot refuses no more (" +
                  std::to_string(both.refused) + " with the band, " + std::to_string(gone.refused) + " without)");
        std::cout << "spread race " << name << ", " << BUYERS << " buyers x " << shelf.size()
                  << " lots x 200 seeds, refusals: cheapest first " << cheapest.refused << ", band " << band.refused
                  << ", one shared draw " << shared.refused << ", gone left out " << gone.refused << ", band and gone "
                  << both.refused << '\n';
    }
    Check(RunRace(shelf, BUYERS, 1, RaceDraw::Cheapest, 0, true, 1, CEILING).refused == 0,
          "spread race: buyers one after another who leave out the gone lots are never refused");
}

namespace
{
// ---- what a crafter could make for a buyer (economy EC55a) ----
bool LoadDumps(std::string const& root, RecipeIndex& index, Table& table)
{
    std::string error;
    std::string core;
    std::vector<ItemInput> inputs;
    if (!RecipeIndex::Parse(ReadFile(root + "/tests/fixtures/recipe-index-dump.txt"), index, error) ||
        !ParseInputs(ReadFile(root + "/tests/fixtures/auction-reference-inputs.txt"), inputs, core, error))
        return false;
    table = Build(inputs, index);
    return true;
}

void CheckPieces(std::string const& root)
{
    RecipeIndex index;
    Table table;
    bool const loaded = LoadDumps(root, index, table);
    Check(loaded, "pieces: the dumps parse");
    if (!loaded)
        return;
    std::vector<CraftedUses::Piece> const pieces = CraftedUses::Pieces(index, &table);
    int bad = 0;
    int bags = 0;
    std::map<std::uint16_t, int> bySkill;
    std::map<std::uint32_t, int> seen;
    for (CraftedUses::Piece const& piece : pieces)
    {
        ItemInput const& item = *table.Input(piece.item);
        Recipe const* recipe = index.RecipeOf(piece.spell);
        bool const kind = piece.bag ? item.classId == 1 && item.subClass == 0 && !piece.slots
                                    : (item.classId == 2 || item.classId == 4) && piece.slots;
        // economy EC55b: what no bot ever lists (white gear) would be asked for in vain
        bad += NeverListed(item.classId, item.quality, item.inventoryType, item.sellPrice, item.bonding, true);
        bad += !kind || item.bonding == 1 || item.bonding == 4 || item.vendorStocked || !piece.copper || !recipe ||
               recipe->product != piece.item || piece.requiredLevel != item.requiredLevel || ++seen[piece.item] > 1;
        ++bySkill[piece.skill];
        bags += piece.bag;
    }
    // The controls: bound gear and white gear that recipes make are there to leave out
    int bound = 0;
    int white = 0;
    for (Recipe const& recipe : index.Recipes())
        if (ItemInput const* item = recipe.product ? table.Input(recipe.product) : nullptr)
        {
            bool const gear = (item->classId == 2 || item->classId == 4) && !seen.count(item->id);
            bound += gear && item->bonding == 1;
            white += gear && item->bonding != 1 && IsWhiteGear(item->classId, item->quality, item->inventoryType);
        }
    std::cout << "crafted pieces: " << bags << " bags, " << pieces.size() - static_cast<std::size_t>(bags)
              << " pieces of gear; by skill:";
    for (auto const& [skill, count] : bySkill)
        std::cout << ' ' << skill << '=' << count;
    std::cout << "; bound pieces left out " << bound << ", white ones " << white << '\n';
    Check(bad == 0 && bags > 10 && pieces.size() > 500 && bound > 50 && white > 20,
          "pieces: every bag and piece of gear can be listed and worn, once, with its recipe and value");
    for (Skill const skill :
         {Skill::Blacksmithing, Skill::Leatherworking, Skill::Tailoring, Skill::Engineering, Skill::Jewelcrafting})
        Check(bySkill[static_cast<std::uint16_t>(skill)] > 0, "pieces: every maker of gear has some");
    Check(CraftedUses::Pieces(index, nullptr).empty(), "pieces: none before the reference table is built");

    // Profession coverage WPC48: the scrolls and gems a recipe makes, for the ask of an unlisted one
    std::vector<CraftedUses::Upgrade> const upgrades = CraftedUses::Upgrades(index, &table);
    int wrong = 0;
    int scrolls = 0;
    std::set<std::uint32_t> once;
    for (CraftedUses::Upgrade const& upgrade : upgrades)
    {
        ItemInput const& item = *table.Input(upgrade.item);
        bool const scroll = Recipes::IsScrollKey(upgrade.spell);
        Recipe const* recipe = index.RecipeOf(upgrade.spell);
        wrong += !recipe || recipe->product != upgrade.item || item.vendorStocked || !upgrade.copper ||
                 (!scroll && item.classId != CraftedUses::CLASS_GEM) || !once.insert(upgrade.item).second;
        scrolls += scroll;
    }
    std::cout << "crafted upgrades: " << scrolls << " scrolls, " << upgrades.size() - static_cast<std::size_t>(scrolls)
              << " gems\n";
    Check(wrong == 0 && scrolls > 50 && upgrades.size() - static_cast<std::size_t>(scrolls) > 100,
          "upgrades: every scroll and gem a recipe makes and a player can trade, once");
    Check(CraftedUses::Upgrades(index, nullptr).empty(), "upgrades: none before the reference table is built");
}

// The print's model of a bot [E]: gear scored by a few stat weights, chosen by the main stat of what it wears. The
// server scores with StatsWeightCalculator; the print only shows the rule's choices over the pool's real gear
constexpr std::uint8_t BAG_SLOT_FIRST = 19;
constexpr std::uint8_t BAG_SLOT_END = 23;
constexpr std::uint32_t BACKPACK_SLOTS = 16;

struct AskItem
{
    std::uint32_t cls{0};
    std::uint32_t sub{0};
    std::uint32_t inventory{0};
    std::uint32_t itemLevel{0};
    std::int64_t classes{-1};
    std::uint32_t bagSlots{0};
    double armor{0.0};
    double dps{0.0};
    std::array<std::pair<std::uint32_t, double>, 5> stats{};
};

struct AskBot
{
    std::uint32_t cls{0};
    std::uint32_t level{0};
    std::array<std::uint32_t, BAG_SLOT_END> worn{};  // item entries
};

enum class Lean : std::uint8_t
{
    Strength,
    Agility,
    Caster
};

double AskScore(AskItem const& item, Lean lean)
{
    bool const caster = lean == Lean::Caster;
    double score = item.armor * 0.02 + (caster ? 0.0 : item.dps * 3.0);
    for (auto const& [type, value] : item.stats)
        switch (type)
        {
            case 3:  // agility
                score += value * (lean == Lean::Agility ? 2.0 : lean == Lean::Strength ? 0.8 : 0.0);
                break;
            case 4:  // strength
                score += value * (lean == Lean::Strength ? 2.0 : lean == Lean::Agility ? 0.8 : 0.0);
                break;
            case 5:   // intellect
            case 45:  // spell power
                score += caster ? value : 0.0;
                break;
            case 6:   // spirit
            case 43:  // mana regeneration
                score += caster ? value * 0.6 : 0.0;
                break;
            case 7:  // stamina
                score += value * 0.5;
                break;
            case 31:  // hit, crit and haste rating
            case 32:
            case 36:
                score += value * 0.8;
                break;
            case 37:  // expertise, attack power
            case 38:
                score += caster ? 0.0 : value * 0.8;
                break;
            default:
                break;
        }
    return score;
}

// The weapon sub classes a class may use, a bit each (ItemSubclassWeapon)
std::uint32_t WeaponMask(std::uint32_t cls)
{
    auto const bits = [](std::initializer_list<int> subs)
    {
        std::uint32_t mask = 0;
        for (int const sub : subs)
            mask |= 1u << sub;
        return mask;
    };
    switch (cls)
    {
        case 1:
            return bits({0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 13, 15, 16, 18});
        case 2:
            return bits({0, 1, 4, 5, 6, 7, 8});
        case 3:
            return bits({0, 1, 2, 3, 6, 7, 8, 10, 13, 15, 18});
        case 4:
            return bits({0, 2, 3, 4, 7, 13, 15, 16, 18});
        case 5:
            return bits({4, 10, 15, 19});
        case 6:
            return bits({0, 1, 4, 5, 6, 7, 8});
        case 7:
            return bits({0, 1, 4, 5, 10, 13, 15});
        case 8:
        case 9:
            return bits({7, 10, 15, 19});
        case 11:
            return bits({4, 5, 6, 10, 13, 15});
        default:
            return 0;
    }
}

bool AskWears(AskItem const& item, AskBot const& bot)
{
    if (!(item.classes & (std::int64_t{1} << (bot.cls - 1))))
        return false;
    if (item.cls == 2)
        return (WeaponMask(bot.cls) >> item.sub & 1u) != 0;
    if (item.sub == 6)
        return bot.cls == 1 || bot.cls == 2 || bot.cls == 7;
    if (item.sub == 0 || item.sub > 4)
        return item.sub == 0;
    std::uint32_t const best = bot.cls == 1 || bot.cls == 2 || bot.cls == 6 ? (bot.level >= 40 ? 4 : 3)
                               : bot.cls == 3 || bot.cls == 7               ? (bot.level >= 40 ? 3 : 2)
                               : bot.cls == 4 || bot.cls == 11              ? 2
                                                                            : 1;
    return item.sub <= best;
}

std::vector<std::vector<std::string>> TsvRows(std::string const& path)
{
    std::vector<std::vector<std::string>> rows;
    std::istringstream in(ReadFile(path));
    std::string line;
    std::getline(in, line);  // the header
    while (std::getline(in, line))
    {
        std::istringstream fields(line);
        std::vector<std::string>& row = rows.emplace_back();
        for (std::string field; std::getline(fields, field, '\t');)
            row.push_back(field);
    }
    return rows;
}

// By class and level band of a pool of bots, the bag and the gear asked for, with the limit and the materials' cost.
// worn.tsv: guid, class, level, money, slot, item; items.tsv: entry, class, subclass, inventory type, quality, item
// level, required level, allowable class, bag slots, armor, dps, five stat types and values (`ac.js db query`)
void PrintAsks(std::string const& root, std::string const& wornPath, std::string const& itemsPath)
{
    RecipeIndex index;
    Table table;
    if (!LoadDumps(root, index, table))
        return;
    std::vector<CraftedUses::Piece> const pieces = CraftedUses::Pieces(index, &table);
    auto const number = [](std::string const& text) { return static_cast<std::uint32_t>(std::stoul(text)); };
    std::map<std::uint32_t, AskItem> items;
    for (std::vector<std::string> const& row : TsvRows(itemsPath))
    {
        if (row.size() < 21)
            continue;
        AskItem& item = items[number(row[0])];
        item.cls = number(row[1]);
        item.sub = number(row[2]);
        item.inventory = number(row[3]);
        item.itemLevel = number(row[5]);
        item.classes = std::stoll(row[7]);
        item.bagSlots = number(row[8]);
        item.armor = std::stod(row[9]);
        item.dps = std::stod(row[10]);
        for (std::size_t i = 0; i < item.stats.size(); ++i)
            item.stats[i] = {number(row[11 + 2 * i]), std::stod(row[12 + 2 * i])};
    }
    std::map<std::uint32_t, AskBot> bots;
    for (std::vector<std::string> const& row : TsvRows(wornPath))
    {
        if (row.size() < 6 || number(row[4]) >= BAG_SLOT_END)
            continue;
        AskBot& bot = bots[number(row[0])];
        bot.cls = number(row[1]);
        bot.level = number(row[2]);
        bot.worn[number(row[4])] = number(row[5]);
    }

    auto const materialsOf = [&](std::uint32_t spell)
    {
        std::uint64_t copper = 0;
        for (ItemCount const& reagent : index.RecipeOf(spell)->reagents)
        {
            ItemReference const* value = table.Find(reagent.item);
            ItemInput const* input = table.Input(reagent.item);
            copper += (value ? value->copper : input ? input->sellPrice : 0) * reagent.count;
        }
        return copper;
    };
    struct Asked
    {
        std::vector<std::uint32_t> limits;
        CraftedAsks::Ask ask;
    };
    struct Cell
    {
        int bots{0};
        int bagAsks{0};
        int gearAsks{0};
        std::map<std::uint32_t, Asked> bags;
        std::map<std::uint32_t, Asked> gear;
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, Cell> cells;  // (class, band)
    std::map<std::uint16_t, std::pair<int, std::map<std::uint32_t, int>>> bySkill;
    int bagAsks = 0;
    int gearAsks = 0;
    for (auto const& [guid, bot] : bots)
    {
        std::uint32_t const band = WorldTravel::LevelBand(bot.level);
        WorldTravel::SlotRates const rates =
            WorldTravel::CurrentRates(WorldTravel::SlotMeasure{}, WorldTravel::DEFAULT_SLOT_BANDS[band]);
        auto const itemOf = [&items](std::uint32_t entry) -> AskItem const*
        {
            auto const found = entry ? items.find(entry) : items.end();
            return found == items.end() ? nullptr : &found->second;
        };
        std::uint32_t smallest = std::numeric_limits<std::uint32_t>::max();
        std::uint32_t general = BACKPACK_SLOTS;
        for (std::uint8_t slot = BAG_SLOT_FIRST; slot < BAG_SLOT_END; ++slot)
        {
            AskItem const* bag = itemOf(bot.worn[slot]);
            if (bot.worn[slot] && !bag)
                continue;  // a quiver: no general bag, and it stays
            smallest = std::min(smallest, bag ? bag->bagSlots : 0u);
            general += bag ? bag->bagSlots : 0;
        }
        Lean lean = Lean::Caster;
        std::array<double, 3> sums{};
        Strength::Gear gear;
        gear.level = bot.level;
        gear.playerClass = bot.cls;
        for (std::uint8_t slot = 0; slot < GearWorth::EQUIPMENT_SLOTS; ++slot)
            if (AskItem const* item = itemOf(bot.worn[slot]))
            {
                gear.slots[slot] = {true, item->itemLevel};
                for (auto const& [type, value] : item->stats)
                    sums[type == 4 ? 0 : type == 3 ? 1 : 2] += type == 4 || type == 3 || type == 5 ? value : 0.0;
            }
        if (bot.cls == 1 || bot.cls == 6 || (bot.cls == 2 && sums[0] >= sums[2]))
            lean = Lean::Strength;
        else if (bot.cls == 3 || bot.cls == 4 || ((bot.cls == 7 || bot.cls == 11) && sums[1] >= sums[2]))
            lean = Lean::Agility;
        AskItem const* const mainHand = itemOf(bot.worn[15]);
        bool const twoHand = mainHand && mainHand->inventory == 17;
        gear.mainHandFillsOffHand = twoHand;
        std::array<double, GearWorth::EQUIPMENT_SLOTS> score{};
        double summed = 0.0;
        for (std::uint8_t slot = 0; slot < GearWorth::EQUIPMENT_SLOTS; ++slot)
            if (AskItem const* item = itemOf(bot.worn[slot]))
                summed += score[slot] = AskScore(*item, lean);
        std::array<float, GearWorth::EQUIPMENT_SLOTS> lags{};
        Strength::GearLagResult const lag = Strength::GearLag(gear);
        for (std::uint8_t slot = 0; slot < GearWorth::EQUIPMENT_SLOTS; ++slot)
            lags[slot] = lag.slots[slot].lag;

        auto const read = [&](CraftedUses::Piece const& piece)
        {
            CraftedAsks::Read out;
            AskItem const* item = itemOf(piece.item);
            if (!item)
                return out;
            if (piece.bag)
            {
                out.worth = WorldTravel::BagWorth(rates, general / 2, item->bagSlots, smallest,
                                                  WorldTravel::DEFAULT_SLOT_BANDS[band].BagHorizonHours);
                return out;
            }
            if (!AskWears(*item, bot))
                return out;
            while (!(piece.slots >> out.slot & 1u))
                ++out.slot;
            // of two fingers or trinkets the weaker; a one-hand weapon goes to the main hand
            if ((out.slot == 10 || out.slot == 12) && score[out.slot + 1] < score[out.slot])
                ++out.slot;
            if (out.slot == 16 && twoHand)
                return out;
            GearWorth::WorthInput in;
            in.itemScore = static_cast<float>(AskScore(*item, lean));
            double const worn = score[out.slot] + (item->inventory == 17 ? score[16] : 0.0);
            in.wornScore = static_cast<float>(worn);
            in.summedScore = static_cast<float>(summed - worn) + in.itemScore;
            in.level = bot.level;
            in.itemLevel = item->itemLevel;
            in.earnCopperPerMinute = rates.EarnCopperPerMinute;
            in.hoursPerLevel = GearWorth::HoursPerLevel(bot.level);
            in.emptySlot = !bot.worn[out.slot];
            out.worth = GearWorth::Worth(in);
            return out;
        };
        CraftedAsks::Buyer const buyer{bot.level, std::numeric_limits<std::uint64_t>::max(), {}};
        std::optional<CraftedAsks::Ask> const bag = CraftedAsks::BagAsk(pieces, buyer, false, read);
        std::optional<CraftedAsks::Ask> const piece =
            CraftedAsks::GearAsk(pieces, buyer, lags, 0, read, [](CraftedUses::Piece const&) { return true; });
        Cell& cell = cells[{bot.cls, band}];
        ++cell.bots;
        auto const count = [&](std::optional<CraftedAsks::Ask> const& ask, std::map<std::uint32_t, Asked>& into)
        {
            if (!ask)
                return 0;
            into[ask->item].ask = *ask;
            into[ask->item].limits.push_back(ask->limit);
            auto& skill = bySkill[index.RecipeOf(ask->spell)->skill];
            ++skill.first;
            ++skill.second[ask->item];
            return 1;
        };
        int const bagAsk = count(bag, cell.bags);
        int const gearAsk = count(piece, cell.gear);
        cell.bagAsks += bagAsk;
        cell.gearAsks += gearAsk;
        bagAsks += bagAsk;
        gearAsks += gearAsk;
    }

    constexpr std::array<char const*, 12> CLASSES = {"",       "warrior",      "paladin", "hunter", "rogue",
                                                     "priest", "death knight", "shaman",  "mage",   "warlock",
                                                     "",       "druid"};
    constexpr std::array<char const*, 5> BANDS = {"1-19", "20-39", "40-59", "60-69", "70-80"};
    constexpr std::array<char const*, 19> SLOTS = {
        "head",   "neck",   "shoulders", "shirt",   "chest", "waist",     "legs",     "feet",   "wrists", "hands",
        "finger", "finger", "trinket",   "trinket", "back",  "main hand", "off hand", "ranged", "tabard"};
    auto const gold = [](std::uint64_t copper)
    {
        std::ostringstream out;
        out << std::fixed << std::setprecision(2) << static_cast<double>(copper) / 10000.0;
        return out.str();
    };
    std::cout
        << "\n<!-- asks -->\n# EC55a print: the bags and gear bots would ask crafters for\n\n"
        << "Printed by `tests/auction-rules-selftest.cpp --asks` (CraftedAsks.h over CraftedUses.h Pieces) from the "
        << "committed recipe and price dumps and the worn gear and bags of a lab's pool.\n\n"
        << "- " << bots.size() << " bots; " << bagAsks << " ask for a bag, " << gearAsks
        << " for a piece of gear. The pieces to choose from: "
        << std::count_if(pieces.begin(), pieces.end(), [](CraftedUses::Piece const& one) { return one.bag; })
        << " bags, "
        << std::count_if(pieces.begin(), pieces.end(), [](CraftedUses::Piece const& one) { return !one.bag; })
        << " of gear, of every tier.\n"
        << "- Nothing is listed in the house, every bot can pay, at a need factor of 1 (the limit is the worth); "
        << "earnings and bag use are the level band's defaults, half the bag space is free [E].\n"
        << "- Gear is scored with a few hand-set stat weights [E], not the server's calculator: which piece wins "
        << "a slot is indicative. Random suffixes and equip effects are not counted.\n"
        << "- The pool's bots carry four 24-slot bags, which no crafted bag here beats: the bag asks come from hunters "
        << "(one bag slot empty) and death knights (all four empty).\n"
        << "- Gold. Limit: the median over the bots that ask. Materials: the reagents at their reference values. "
        << "Reference: the piece's own reference value.\n\n## By profession\n\n"
        << "| maker | asks | most asked |\n|---|---|---|\n";
    auto const nameOf = [&table](std::uint32_t item) { return table.Input(item)->name; };
    for (auto const& [skill, asked] : bySkill)
    {
        std::vector<std::pair<int, std::uint32_t>> most;
        for (auto const& [item, times] : asked.second)
            most.emplace_back(-times, item);
        std::sort(most.begin(), most.end());
        auto const maker =
            std::find_if(std::begin(ProfessionRules::PROFESSIONS), std::end(ProfessionRules::PROFESSIONS),
                         [skill = skill](ProfessionRules::ProfessionInfo const& info)
                         { return static_cast<std::uint16_t>(info.Which) == skill; });
        std::cout << "| " << (maker == std::end(ProfessionRules::PROFESSIONS) ? "other" : maker->Name) << " | "
                  << asked.first << " |";
        for (std::size_t i = 0; i < std::min<std::size_t>(most.size(), 5); ++i)
            std::cout << (i ? ", " : " ") << nameOf(most[i].second) << " (" << -most[i].first << ')';
        std::cout << " |\n";
    }
    std::cout
        << "\n## By class and level band\n\nThe most asked piece of each kind; in brackets how many different "
           "ones the group asks for.\n\n"
        << "| class | levels | bots | bag asks | bag | limit | materials | reference | gear asks | piece | slot | "
           "limit | materials | reference |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (auto& [key, cell] : cells)
    {
        std::cout << "| " << CLASSES[key.first] << " | " << BANDS[key.second] << " | " << cell.bots;
        for (bool const bag : {true, false})
        {
            std::map<std::uint32_t, Asked>& asked = bag ? cell.bags : cell.gear;
            std::cout << " | " << (bag ? cell.bagAsks : cell.gearAsks);
            Asked* most = nullptr;
            for (auto& [item, one] : asked)
                if (!most || one.limits.size() > most->limits.size())
                    most = &one;
            if (!most)
            {
                std::cout << (bag ? " | none | | | " : " | none | | | | ");
                continue;
            }
            std::sort(most->limits.begin(), most->limits.end());
            std::cout << " | " << nameOf(most->ask.item) << " x" << most->limits.size() << " (" << asked.size() << ')';
            if (!bag)
                std::cout << " | " << SLOTS[most->ask.slot];
            std::cout << " | " << gold(most->limits[most->limits.size() / 2]) << " | "
                      << gold(materialsOf(most->ask.spell)) << " | " << gold(most->ask.reference);
        }
        std::cout << " |\n";
    }
}

// ---- economy 2 ED2a: dust and essences for their asks ----
constexpr std::uint32_t ASKED_DUST = 10940;
constexpr std::uint32_t ASKED_ESSENCE = 10938;
constexpr std::uint32_t YIELD_SELL = 10;  // copper a vendor pays for a unit of either

// Group 1's green (fixture recipe-index-dump.txt): 2.4 Strange Dust and 0.6 Lesser Magic Essence
Process const& AskedGreen()
{
    static Process const green = []
    {
        Process process;
        process.source = 1;
        process.yields = {{ASKED_DUST, 2.4}, {ASKED_ESSENCE, 0.6}};
        return process;
    }();
    return green;
}

struct YieldAsks
{
    std::uint32_t units{0};
    std::uint32_t limit{0};    // copper a unit
    std::uint32_t offered{0};  // units standing at `offer`
    std::uint32_t offer{0};
    std::uint32_t typical{0};
};

::Market::View YieldMarket(YieldAsks const& dust, YieldAsks const& essence)
{
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    for (auto const& [item, asks] : {std::pair{ASKED_DUST, dust}, std::pair{ASKED_ESSENCE, essence}})
    {
        AuctionIndex::ItemEntry& entry = snapshot->items[item];
        if (asks.units)
            entry.unmet = {1, asks.units, asks.limit, {asks.limit}};
        if (asks.typical)
            entry.typical = {asks.typical, 9, 9.0};
        entry.offers.units = asks.offered;
        entry.offers.cheapestUnitBuyout = asks.offered ? asks.offer : 0;
    }
    ::Market::View view;
    view.snapshot = snapshot;
    view.fees = FACTION_FEES;
    return view;
}

void CheckYieldAsks()
{
    // what an enchanter that uses neither material itself gets for a green, as the server builds it
    auto const greenWorth = [](::Market::View const& view, bool listed)
    {
        std::vector<WorldTravel::OutletYield> yields;
        for (Recipes::Yield const& yield : AskedGreen().yields)
        {
            double const proceeds =
                listed ? view.ProceedsOf(yield.item, YIELD_SELL) : view.YieldProceedsOf(yield.item, YIELD_SELL);
            yields.push_back(
                {yield.expected, WorldTravel::YieldWorthEach(0, YIELD_SELL, static_cast<std::uint32_t>(proceeds))});
        }
        return WorldTravel::DisenchantWorth(yields);
    };
    constexpr std::uint32_t VENDOR = 100;  // copper: green 4343 at a vendor
    std::uint32_t before = 0;
    bool rises = true;
    for (std::uint32_t const limit : {200u, 400u, 800u, 1600u})
    {
        ::Market::View const view = YieldMarket({20, limit}, {});
        std::uint32_t const worth = greenWorth(view, false);
        std::cout << "yield asks: 20 dust asked at " << limit << " c: a green is worth " << worth << " c, " << VENDOR
                  << " c at a vendor, " << greenWorth(view, true) << " c without the asks\n";
        rises = rises && worth > before && worth > VENDOR && !view.sellersSeeAsks;
        before = worth;
    }
    Check(rises, "yield asks: a green is worth its dust's asks, over the vendor, more with their price");
    ::Market::View const open = YieldMarket({20, 800}, {});
    Check(greenWorth(open, true) < VENDOR && open.ProceedsOf(ASKED_DUST, YIELD_SELL) == 0.0,
          "yield asks control: the listing's proceeds alone read no ask, as the live callers still do");
    ::Market::View const answered = YieldMarket({20, 800, 20, 700}, {});
    Check(answered.YieldProceedsOf(ASKED_DUST, YIELD_SELL) == 0.0 && greenWorth(answered, false) < VENDOR,
          "yield asks: answered asks add nothing");
    ::Market::View const dear = YieldMarket({20, 100, 0, 0, 3000}, {});
    Check(dear.YieldProceedsOf(ASKED_DUST, YIELD_SELL) == dear.ProceedsOf(ASKED_DUST, YIELD_SELL) &&
              dear.ProceedsOf(ASKED_DUST, YIELD_SELL) > 0.0,
          "yield asks: a market that pays more than the asks is not lowered");
}

void CheckGreenForAsks()
{
    using SaleInputs::Reason;
    constexpr std::uint64_t RICH = 1000000;
    auto const asked = [](YieldAsks const& dust, YieldAsks const& essence, SaleInputs::Own own = {}, bool lists = true)
    {
        return GreenBuy::AskedFor(YieldMarket(dust, essence),
                                  {{ASKED_DUST, YIELD_SELL, own, lists}, {ASKED_ESSENCE, YIELD_SELL, {}, lists}});
    };
    auto const decide =
        [](GreenBuy::Asked const& wants, std::uint64_t price, std::uint64_t spendable, std::uint64_t committed = 0)
    { return GreenBuy::DecideForAsks(AskedGreen(), wants, price, spendable, committed); };

    GreenBuy::Asked const wants = asked({12, 400}, {3, 1000});
    double const first = GreenBuy::Worth(AskedGreen(), wants.lacking);
    SaleInputs::Choice const buy = decide(wants, 200, RICH);
    std::cout << "green for asks: 12 dust at 400 c and 3 essences at 1000 c make a green worth " << first
              << " c; at 200 c " << buy.casts << " are bought, each at most " << SaleInputs::LimitEach(200, buy)
              << " c\n";
    Check(buy.reason == Reason::Buy && buy.casts == 5 && first > 220.0 && SaleInputs::LimitEach(200, buy) >= 200,
          "green for asks: bought for the 12 dust and 3 essences asked, 5 greens");
    Check(decide(asked({}, {}), 200, RICH).reason == Reason::NoAsks &&
              decide(asked({0, 0, 0, 0, 900}, {}), 200, RICH).reason == Reason::NoAsks,
          "green for asks: nobody asks, none bought, whatever the dust sells for");
    Check(decide(asked({12, 400, 12, 300}, {}), 200, RICH).reason == Reason::Answered &&
              decide(asked({12, 400}, {}, {0, 12}), 200, RICH).reason == Reason::Answered,
          "green for asks: asks answered by an offer or by the enchanter's own dust");
    Check(decide(wants, static_cast<std::uint64_t>(first / 1.05), RICH).reason == Reason::Margin,
          "green for asks: 5 % over the green is under the margin");
    Check(decide(wants, 200, 700).reason == Reason::Share && decide(wants, 200, RICH, RICH / 4).reason == Reason::Share,
          "green for asks: a share under one green, or taken before");
    Check(decide(asked({12, 400}, {3, 1000}, {}, false), 200, RICH).reason == Reason::GivenUp,
          "green for asks: an enchanter that lists the dust no more");
    Check(decide(wants, 0, RICH).reason == Reason::NoOffer, "green for asks: no green stands");

    // One essence asked: a green gives 0.6 of one, so it is worth 0.6 of the ask
    GreenBuy::Asked const one = asked({}, {1, 1000});
    std::uint64_t const each = one.lacking.count(ASKED_ESSENCE) ? one.lacking.at(ASKED_ESSENCE).ceilingEach : 0;
    std::uint64_t const between = each * 8 / 10;
    Process whole = AskedGreen();
    for (Recipes::Yield& yield : whole.yields)
        yield.expected = std::ceil(yield.expected);
    Check(each && decide(one, between, RICH).reason == Reason::Margin,
          "green for asks: a part of a unit is worth its part");
    Check(GreenBuy::DecideForAsks(whole, one, between, RICH, 0).reason == Reason::Buy,
          "green for asks control: yields rounded up to units buy it");

    // Greens held to disenchant answer the asks first
    GreenBuy::Asked rest = asked({12, 400}, {});
    GreenBuy::Expect(AskedGreen(), 4, rest.lacking);
    Check(decide(rest, 200, RICH).casts == 1, "green for asks: 4 greens held of the 5 that serve 12 dust, 1 bought");
    GreenBuy::Expect(AskedGreen(), 1, rest.lacking);
    Check(decide(rest, 200, RICH).reason != Reason::Buy, "green for asks: 5 held, none bought");

    // Random asks: what the greens bring, counted apart from the rule, pays each its highest price and the margin
    std::uint64_t bought = 0;
    std::uint64_t under = 0;
    std::uint64_t firstOnly = 0;
    std::uint64_t overShare = 0;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 211);
        Dice dice{rng};
        for (int trial = 0; trial < 4000; ++trial)
        {
            GreenBuy::Asked const random =
                asked({dice.Range(0, 40), dice.Range(50, 2000)}, {dice.Range(0, 10), dice.Range(50, 6000)});
            std::uint64_t const price = dice.Range(50, 3000);
            std::uint64_t const spendable = dice.Range(1000, 400000);
            SaleInputs::Choice const choice = decide(random, price, spendable);
            if (choice.reason != Reason::Buy)
                continue;
            ++bought;
            auto const bring = [&](std::uint32_t greens)
            {
                double copper = 0.0;
                for (Recipes::Yield const& yield : AskedGreen().yields)
                    if (auto const found = random.lacking.find(yield.item); found != random.lacking.end())
                        copper += std::min(greens * yield.expected, found->second.units) *
                                  static_cast<double>(found->second.ceilingEach);
                return copper;
            };
            double const cost = 1.0 + SaleInputs::MARGIN;
            double const most = static_cast<double>(SaleInputs::LimitEach(static_cast<std::uint32_t>(price), choice));
            double const last = bring(choice.casts) - bring(choice.casts - 1);
            under += last + 0.01 < most * cost ? 1 : 0;
            overShare +=
                static_cast<double>(choice.spendCap) > SaleInputs::SHARE * static_cast<double>(spendable) ? 1 : 0;
            // the control: every green that still serves a unit, at the first one's worth
            std::uint32_t greens = 0;
            for (Recipes::Yield const& yield : AskedGreen().yields)
                if (auto const found = random.lacking.find(yield.item); found != random.lacking.end())
                    greens =
                        std::max(greens, static_cast<std::uint32_t>(std::ceil(found->second.units / yield.expected)));
            firstOnly += greens && bring(greens) - bring(greens - 1) < static_cast<double>(price) * cost ? 1 : 0;
        }
    }
    RuleShown(bought && !under && !overShare, "green for asks: of " + std::to_string(bought) + " random purchases " +
                                                  std::to_string(under) + " pay the last green more than it adds, " +
                                                  std::to_string(overShare) + " pass the share");
    RuleShown(firstOnly > 0, "green for asks control: every green at the first one's worth overpays the last " +
                                 std::to_string(firstOnly) + " times");
}

// Economy 2 ED2a's remedies. B: a green's floor leaves a disenchanting buyer its margin
void CheckGreenFloorForBuyer()
{
    std::uint64_t bought = 0;
    std::uint64_t dearer = 0;
    std::uint64_t atWorth = 0;
    std::uint64_t trials = 0;
    auto const buys = [](double proceeds, std::uint64_t price)
    {
        SaleInputs::Input in;
        in.askedUnits = in.openUnits = 1;
        in.proceedsPerCast = proceeds;
        in.inputsPerCast = static_cast<double>(price);
        in.spendable = std::numeric_limits<std::uint32_t>::max();
        return SaleInputs::Decide(in).reason == SaleInputs::Reason::Buy;
    };
    for (std::uint32_t proceeds = 3; proceeds < 20000; proceeds += 7)
    {
        ++trials;
        std::uint64_t const pays = SaleInputs::BuyerPays(proceeds);
        bought += pays && buys(proceeds, pays) ? 1 : 0;
        dearer += buys(proceeds, pays + 1) ? 1 : 0;
        atWorth += buys(proceeds, proceeds) ? 1 : 0;
    }
    Check(bought == trials && !dearer && !SaleInputs::BuyerPays(0.0),
          "green floor: the buyer's price is the highest the buy rule takes (" + std::to_string(bought) + " of " +
              std::to_string(trials) + ", a copper more " + std::to_string(dearer) + " times)");
    Check(!atWorth, "green floor control: at its whole worth (AH.45) the buy rule never takes a green");

    constexpr std::uint64_t WORTH = 3000;
    std::uint64_t const pays = SaleInputs::BuyerPays(static_cast<double>(WORTH));
    Fees const clock = ServerClockFees();
    AuctionConfig const live = AtClock({}, clock);
    AuctionIndex::CurrentOffers const empty;
    for (std::uint64_t const own : {std::uint64_t{1200}, std::uint64_t{2900}, std::uint64_t{4000}})
    {
        std::string const name = "green floor, own price " + std::to_string(own) + ": ";
        auto const terms = [&](std::uint32_t steps, int floor)
        {
            AskInput in = Lot(1, 100, clock);
            in.typical.unitPrice = static_cast<std::uint32_t>(own);
            in.typical.sample = 3;
            in.itemRecord.sales = 10.0;
            in.itemRecord.hours = 40.0;
            in.expiredSteps = steps;
            in.shelf = &empty;
            if (floor == 2)
                WithDisenchantOnce(in, live, WORTH, pays);
            else
                WithDisenchant(in, floor == 1 ? pays : WORTH);
            return Ask(in, live);
        };
        auto const lists = [](AskResult const& result) { return result.kind == AskResult::Kind::List; };
        AskResult const today = terms(0, 0);
        AskResult const first = terms(0, 2);
        Check(lists(today) && first.ask == today.ask && first.floor == today.floor && first.startBid == today.startBid,
              name + "the first listing stands as today, at " + std::to_string(first.ask));
        std::uint32_t atBuyer = 0;
        std::uint32_t todayAtBuyer = 0;
        std::uint32_t last = 0;
        std::uint32_t buyerAt = 0;
        for (std::uint32_t steps = 1; steps <= live.RelistLimit; ++steps)
        {
            AskResult const once = terms(steps, 2);
            if (lists(once))
                last = steps;
            if (lists(once) && once.ask == pays)
            {
                ++atBuyer;
                buyerAt = steps;
            }
            todayAtBuyer += lists(terms(steps, 0)) && terms(steps, 0).ask <= pays ? 1 : 0;
        }
        Check(atBuyer == 1 && last == buyerAt,
              name + "unsold it is listed once at the buyer's " + std::to_string(pays) + ", then given up");
        Check(!todayAtBuyer, name + "control, today it never is");
        Check(lists(terms(0, 1)) && (own > pays || terms(0, 1).ask == pays),
              name + "with the buyer's price as its floor it stands at " + std::to_string(terms(0, 1).ask));
    }
}

// A: a crafter asks for the inputs it finds nowhere, never at more than its product's buyers offer
void CheckAsksForInputs()
{
    using SaleInputs::Reagent;
    constexpr std::uint32_t PRODUCT = 1;
    constexpr std::uint32_t DUST_IN = 2;
    constexpr std::uint32_t VELLUM_IN = 3;
    SaleInputs::Input in;
    in.askedUnits = in.openUnits = 3;
    in.spendable = 10000000;
    std::vector<Reagent> const both = {{DUST_IN, 2, 1, 0, 0}, {VELLUM_IN, 1, 0, 0, 0}};
    auto const known = [](std::uint32_t item) { return item == DUST_IN ? 800u : 400u; };
    auto const ask = [&](std::vector<Reagent> const& reagents, SaleInputs::Input const& wanted, double asked)
    { return SaleInputs::AsksForInputs(PRODUCT, reagents, wanted, asked, known).asks; };

    std::vector<SaleInputs::InputAsk> const asks = ask(both, in, 11000.0);
    Check(asks.size() == 2 && asks[0].item == DUST_IN && asks[0].units == 5 && asks[1].units == 3 &&
              2 * asks[0].limitEach + asks[1].limitEach <= 10000 && 2 * asks[0].limitEach + asks[1].limitEach > 9900,
          "input asks: three scrolls asked for lack 5 dust and 3 vellums, together at 10,000 of 11,000 a cast");
    std::vector<Reagent> stands = both;
    stands[1].price = 500;
    std::vector<SaleInputs::InputAsk> const one = ask(stands, in, 11000.0);
    Check(one.size() == 1 && one[0].item == DUST_IN, "input asks: only the input that stands nowhere");
    stands[0].price = 900;
    Check(ask(stands, in, 11000.0).empty(), "input asks: none where every input stands");
    Check(ask(both, in, 2100.0).empty() && !ask(both, in, 2300.0).empty(),
          "input asks: none for a product that does not pay at the inputs' known prices");
    SaleInputs::Input answered = in;
    answered.openUnits = 0;
    SaleInputs::Input unlisted = in;
    unlisted.lists = false;
    Check(ask(both, answered, 11000.0).empty() && ask(both, unlisted, 11000.0).empty(),
          "input asks: none for answered asks or a product it lists no more");
    std::vector<Reagent> held = both;
    held[0].spare = 6;
    std::vector<SaleInputs::InputAsk> const rest = ask(held, in, 11000.0);
    Check(rest.size() == 1 && rest[0].item == VELLUM_IN && rest[0].units == 3,
          "input asks: none for an input it holds enough of");
    Check(SaleInputs::AsksForInputs(PRODUCT, both, in, 11000.0, [](std::uint32_t) { return 0u; }).asks.empty(),
          "input asks: none at a price nobody knows");
    std::vector<SaleInputs::InputAsk> list;
    SaleInputs::AddAsk(list, {DUST_IN, 1, 5, 300});
    SaleInputs::AddAsk(list, {DUST_IN, 4, 2, 900});
    SaleInputs::AddAsk(list, {DUST_IN, 5, 9, 100});
    Check(list.size() == 1 && list[0].product == 4 && list[0].units == 2,
          "input asks: one ask an item, the product's that pays most for it");

    // Random orders: a cast's limits with its other inputs' prices never pass its asks less the margin
    std::uint64_t asked = 0;
    std::uint64_t over = 0;
    for (std::uint32_t const seed : SEEDS)
    {
        std::mt19937 rng(seed + 977);
        Dice dice{rng};
        for (int trial = 0; trial < 4000; ++trial)
        {
            std::vector<Reagent> reagents;
            for (std::uint32_t item = 1; item <= dice.Range(1, 4); ++item)
                reagents.push_back({item, dice.Range(1, 4), dice.Range(0, 5), dice.Range(0, 1) * dice.Range(1, 3000),
                                    dice.Range(0, 300)});
            SaleInputs::Input order;
            order.askedUnits = order.openUnits = dice.Range(1, 20);
            order.productsPerCast = dice.Range(1, 3);
            order.spendable = dice.Range(1000, 4000000);
            double const offered = dice.Range(100, 60000);
            std::vector<SaleInputs::InputAsk> const found =
                SaleInputs::AsksForInputs(PRODUCT, reagents, order, offered,
                                          [&](std::uint32_t item) { return 100 * item; })
                    .asks;
            if (found.empty())
                continue;
            ++asked;
            double cast = 0.0;
            for (SaleInputs::InputAsk const& each : found)
                cast += static_cast<double>(each.limitEach) * reagents[each.item - 1].perCast;
            over += cast * (1.0 + SaleInputs::MARGIN) > offered + 0.01 ? 1 : 0;
        }
    }
    RuleShown(asked && !over, "input asks: of " + std::to_string(asked) + " random orders " + std::to_string(over) +
                                  " ask for a cast's inputs at more than its asks less the margin");

    // A ring: two goods made of each other, one buyer's ask of 10,000 at the start and none after. Each round the maker
    // of one asks for the other at what the last ask pays it
    auto const ring = [&](bool rule)
    {
        std::uint32_t limit = 10000;
        std::uint32_t most = 0;
        for (int round = 0; round < 40 && limit; ++round)
        {
            YieldAsks const want{1, limit};
            double const proceeds = YieldMarket(want, {}).AskedOf(ASKED_DUST, 0);
            SaleInputs::Input single;
            single.askedUnits = single.openUnits = 1;
            single.spendable = 100000000;
            std::vector<SaleInputs::InputAsk> const next =
                SaleInputs::AsksForInputs(PRODUCT, {{DUST_IN, 1, 0, 0, 0}}, single, proceeds,
                                          [](std::uint32_t) { return 1u; })
                    .asks;
            // the control: the maker lists at a step over the ask and asks for its input at that price
            limit = rule ? (next.empty() ? 0 : next[0].limitEach)
                         : static_cast<std::uint32_t>(TopAsk(limit, AuctionConfig{}));
            most = std::max(most, limit);
        }
        return std::pair{limit, most};
    };
    auto const [end, most] = ring(true);
    auto const [grownEnd, grownMost] = ring(false);
    Check(most > 0 && most < 10000.0 * 0.95 / 1.1 + 1.0 && end <= 30,
          "input asks: in a ring the first ask of 10,000 is followed by at most " + std::to_string(most) +
              ", after 40 rounds " + std::to_string(end));
    Check(grownEnd > 10000 && grownMost == grownEnd,
          "input asks control: an ask a step over the one it serves climbs, to " + std::to_string(grownEnd));

    // Greens for others' asks
    GreenBuy::Asked const wants = GreenBuy::AskedFor(
        YieldMarket({12, 400}, {3, 1000}), {{ASKED_DUST, YIELD_SELL, {}, true}, {ASKED_ESSENCE, YIELD_SELL, {}, true}});
    SaleInputs::AskPlan const greens = GreenBuy::AskForGreens(AskedGreen(), wants, 4343, 200, 1000000, 0);
    double const worth = GreenBuy::Worth(AskedGreen(), wants.lacking);
    Check(greens.asks.size() == 1 && greens.asks[0].units == 5 && greens.asks[0].limitEach >= 200 &&
              greens.asks[0].limitEach * (1.0 + SaleInputs::MARGIN) <= worth,
          "input asks: 5 greens for 12 dust and 3 essences, each under what its materials bring");
    Check(GreenBuy::AskForGreens(AskedGreen(), wants, 4343, 0, 1000000, 0).asks.empty() &&
              GreenBuy::AskForGreens(AskedGreen(), wants, 4343, static_cast<std::uint32_t>(worth), 1000000, 0)
                  .asks.empty(),
          "input asks: none for a green no price is known of, or that does not pay");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 4 && std::string(argv[2]) == "--asks")
    {
        PrintAsks(argv[1], argv[3], argv[4]);
        return 0;
    }
    CheckHand();
    Search();
    CheckCases();
    CheckStockWorth();
    CheckStandingProceeds();
    CheckWhiteGear();
    CheckScrollReference();
    CheckMemory();
    CheckPricingHand();
    CheckRateCases();
    CheckQueueRule();
    CheckEstimate();
    CheckMadeUp();
    CheckDisenchantFloor();
    CheckMemories();
    CheckSellerChances();
    CheckLiveSeller();
    CheckSellerTerms();
    CheckDrawnNotRaised();
    SearchSellerFloor();
    CheckWayBack();
    CheckUnsoldSteps();
    CheckSellerStock();
    CheckStockSeam();
    ProbeUnsoldStock();
    ProbeLinenStock();
    CheckWorthShare();
    CheckMadeLot();
    CheckAskedPrice();
    CheckYieldAsks();
    CheckGreenForAsks();
    CheckGreenFloorForBuyer();
    CheckAsksForInputs();
    CheckBuyer();
    CheckFlipperRules();
    CheckRecipeMarket();
    CheckSpread();
    SearchPricing();
    SearchChance();
    SearchBuying();
    SearchNeedWorth();
    CheckPieces(argc > 1 ? argv[1] : ".");
    Tables(argc > 1 ? argv[1] : ".", argc > 2 && std::string(argv[2]) == "--rows");
    std::cout << "auction-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
