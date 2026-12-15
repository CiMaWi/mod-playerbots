/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONRULES_H
#define _PLAYERBOT_AUCTIONRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AuctionImperfect.h"
#include "GoalModel.h"
#include "ItemWorthRules.h"
#include "ItemWorthTypes.h"
#include "MaterialRules.h"
#include "RecipeIndex.h"

// The reference value of every tradeable item (auction house plan WA2a, PLAN 3.4 and 3.14, AH.28, AH.40): what a
// seller believes an item without a typical price is worth, in copper, from local data only (the item template and
// the recipe index). Nobody's time counts. In order: what a vendor always stocks is worth at most its vendor price; a
// made item (a recipe's product) its cheapest recipe's inputs at their own reference values over the yield, raised by
// the typical crafter's mark-up; everything else (gathered, fished, dropped, or yielded by a disenchant, a prospect or
// a mill: a yield is never priced from the item it came out of) the vendor price scaled by quality and item level;
// a good that a node, a skin or a yield gives and a recipe also makes the lower of the two (AH.41); never below the
// vendor sell price. Pure and std only: the server gathers the rows (AuctionReference.cpp) and builds
// the table once on a planner worker; tests/auction-rules-selftest.cpp checks this code over the dumped real data.
// The shape of the rule for goods with no way of getting them (LevelMultiplier, the rarity multiplier, poor quality
// at the sell price) is adapted from cmangos/playerbots ItemUsageValue.cpp (GetItemBaseValue,
// GetLevelPriceMultiplier, GetRarityPriceMultiplier) at d83e54b7 (GPL v2); its drop-rarity input is replaced by a
// fixed stand-in per quality.
namespace AuctionRules
{
constexpr std::uint32_t BAND_COUNT = WorldTravel::LEVEL_BAND_COUNT;
constexpr double MARKUP_TYPICAL = (MARKUP_LEAST + MARKUP_MOST) / 2.0;  // the typical crafter's mark-up (AH.40)
constexpr double NO_RECIPE = -1.0;                                     // a made value: no recipe makes the item

// The item template's values the filter reads (ItemTemplate.h), kept here so the rules stay free of core types
constexpr std::uint32_t QUALITY_POOR = 0;
constexpr std::uint32_t BIND_ON_PICKUP = 1;
constexpr std::uint32_t BIND_QUEST = 4;
constexpr std::uint32_t BIND_QUEST_OTHER = 5;
constexpr std::uint32_t CLASS_QUEST = 12;
constexpr std::uint32_t FLAG_CONJURED = 0x00000002;
constexpr std::uint32_t FLAG_ACCOUNT_BOUND = 0x08000000;

// [E] cmangos's rarity input per quality (poor .. heirloom): lower for a rarer quality, so the multiplier rises with
// quality (0.92 common, 1.12 uncommon, 1.58 rare, 2.59 epic, 3.49 legendary and above)
constexpr std::array<double, 8> RARITY_STAND_IN = {140.0, 140.0, 100.0, 60.0, 20.0, 0.0, 0.0, 0.0};

enum class Basis : std::uint8_t
{
    Floor,      // only the vendor sell price
    VendorCap,  // a vendor always stocks it: its vendor price
    Made,       // its cheapest recipe's inputs with the mark-up
    Shaped      // the vendor price scaled by quality and item level
};

inline char const* BasisWord(Basis basis)
{
    switch (basis)
    {
        case Basis::Floor:
            return "floor";
        case Basis::VendorCap:
            return "vendor";
        case Basis::Made:
            return "made";
        case Basis::Shaped:
            return "shaped";
    }
    return "?";
}

// Why an item template gets no row
enum class LeftOut : std::uint8_t
{
    None,
    BindOnPickup,  // Bonding 1 (also every account-bound heirloom)
    Quest,         // Bonding 4 or 5, or class 12
    Conjured,      // the auction house refuses conjured items
    AccountBound,  // flagged bound to the account
    Timed,         // a duration: the auction house refuses it
    NoValue,       // no source and neither a buy nor a sell price
    Count
};

inline char const* LeftOutWord(LeftOut reason)
{
    switch (reason)
    {
        case LeftOut::None:
            return "kept";
        case LeftOut::BindOnPickup:
            return "bind on pickup";
        case LeftOut::Quest:
            return "quest";
        case LeftOut::Conjured:
            return "conjured";
        case LeftOut::AccountBound:
            return "account bound";
        case LeftOut::Timed:
            return "timed";
        case LeftOut::NoValue:
            return "no value";
        case LeftOut::Count:
            break;
    }
    return "?";
}

// One item template as the rules read it
struct ItemInput
{
    std::uint32_t id{0};
    std::string name;
    std::uint32_t classId{0};
    std::uint32_t subClass{0};
    std::uint32_t inventoryType{0};
    std::uint32_t quality{0};
    std::uint32_t itemLevel{0};
    std::uint32_t requiredLevel{0};
    std::uint32_t bonding{0};
    std::uint32_t flags{0};
    std::uint32_t duration{0};
    std::uint32_t buyPrice{0};  // one buy stack
    std::uint32_t sellPrice{0};
    std::uint32_t buyCount{1};
    bool vendorStocked{false};  // a spawned vendor sells it for gold without a stock limit

    [[nodiscard]] auto Key() const
    {
        return std::tie(id, name, classId, subClass, inventoryType, quality, itemLevel, requiredLevel, bonding, flags,
                        duration, buyPrice, sellPrice, buyCount, vendorStocked);
    }
};

// Sources the recipe index knows for an item, as bits of ItemReference::sources
constexpr std::uint8_t SOURCE_VENDOR = 1;
constexpr std::uint8_t SOURCE_NODES = 2;
constexpr std::uint8_t SOURCE_RECIPE = 4;
constexpr std::uint8_t SOURCE_PROCESS = 8;
constexpr std::uint8_t SOURCE_SKIN = 16;  // a drop row of the kind Skin: skinned, mined or picked from a corpse
// A gathered good (AH.41): a node, a skin or a disenchant, prospect or mill yields it; a corpse drop does not count
constexpr std::uint8_t SOURCE_GATHERED = SOURCE_NODES | SOURCE_SKIN | SOURCE_PROCESS;

struct ItemReference
{
    std::uint32_t id{0};
    std::uint64_t copper{0};  // the reference value of one unit
    Basis basis{Basis::Floor};
    std::uint8_t sources{0};
};

struct Counts
{
    std::array<std::uint32_t, static_cast<std::size_t>(Basis::Shaped) + 1> byBasis{};
    std::array<std::uint32_t, static_cast<std::size_t>(LeftOut::Count)> leftOut{};
    std::uint32_t bound{0};            // a value whose recipe chain the bounds cut: a recipe below it not followed
    std::uint32_t gatheredMade{0};     // gathered goods a recipe also prices (AH.41)
    std::uint32_t gatheredAtShape{0};  // of them, valued by the shape as the lower of the two

    [[nodiscard]] std::uint32_t Of(Basis basis) const { return byBasis[static_cast<std::size_t>(basis)]; }
    [[nodiscard]] std::uint32_t LeftOutTotal() const
    {
        std::uint32_t total = 0;
        for (std::uint32_t const n : leftOut)
            total += n;
        return total;
    }
};

// The published table: immutable once built
struct Table
{
    std::vector<ItemReference> rows;          // id order
    std::vector<ItemInput> inputs;            // every template read, id order: the dump's source
    std::vector<std::uint32_t> recipeInputs;  // the items some recipe uses as a reagent, id order (WPC33)
    Counts counts;
    std::string coreRevision;
    std::uint64_t sequence{0};
    std::uint32_t buildMs{0};

    [[nodiscard]] ItemReference const* Find(std::uint32_t id) const
    {
        auto const it = std::lower_bound(rows.begin(), rows.end(), id,
                                         [](ItemReference const& row, std::uint32_t key) { return row.id < key; });
        return it != rows.end() && it->id == id ? &*it : nullptr;
    }

    // The table values the item: a row with a reference value (MayBeStock's `valued`)
    [[nodiscard]] bool Values(std::uint32_t id) const
    {
        ItemReference const* const row = Find(id);
        return row && row->copper > 0;
    }

    // Some recipe of any profession uses the item as a reagent (profession coverage WPC33)
    [[nodiscard]] bool RecipeInput(std::uint32_t id) const
    {
        return std::binary_search(recipeInputs.begin(), recipeInputs.end(), id);
    }

    [[nodiscard]] ItemInput const* Input(std::uint32_t id) const
    {
        auto const it = std::lower_bound(inputs.begin(), inputs.end(), id,
                                         [](ItemInput const& row, std::uint32_t key) { return row.id < key; });
        return it != inputs.end() && it->id == id ? &*it : nullptr;
    }
};

// ---- the filter ----
inline LeftOut LeftOutOf(ItemInput const& item)
{
    if (item.bonding == BIND_ON_PICKUP)
        return LeftOut::BindOnPickup;
    if (item.bonding == BIND_QUEST || item.bonding == BIND_QUEST_OTHER || item.classId == CLASS_QUEST)
        return LeftOut::Quest;
    if (item.flags & FLAG_CONJURED)
        return LeftOut::Conjured;
    if (item.flags & FLAG_ACCOUNT_BOUND)
        return LeftOut::AccountBound;
    if (item.duration)
        return LeftOut::Timed;
    return LeftOut::None;
}

inline std::string FilterText()
{
    return "an item template is left out when it binds on pickup (Bonding 1), is a quest item (Bonding 4 or 5, class "
           "12), is conjured (flag 0x2), bound to the account (flag 0x8000000) or timed (a duration), or has no "
           "source and neither a buy nor a sell price";
}

// ---- the steps of the rule, in order (Decide) ----
struct Pick
{
    double copper{0.0};
    Basis basis{Basis::Floor};
    bool sourced{false};  // a value from a recipe or a vendor, not the shape
};

// The sources the recipe index knows for an item
inline std::uint8_t SourcesOf(Recipes::RecipeIndex const& index, std::uint32_t item)
{
    Recipes::VendorRow const* vendor = index.Vendor(item);
    std::vector<std::size_t> const& drops = index.DropsOf(item);
    bool const skin = std::any_of(drops.begin(), drops.end(), [&index](std::size_t at)
                                  { return index.Drops()[at].kind == Recipes::DropKind::Skin; });
    return static_cast<std::uint8_t>((vendor && vendor->stocked ? SOURCE_VENDOR : 0) |
                                     (index.NodesOf(item).empty() ? 0 : SOURCE_NODES) |
                                     (index.MadeBy(item).empty() ? 0 : SOURCE_RECIPE) |
                                     (index.YieldedBy(item).empty() ? 0 : SOURCE_PROCESS) | (skin ? SOURCE_SKIN : 0));
}

// The vendor price of one unit; 0 when no vendor always stocks it for gold
inline double VendorPrice(ItemInput const& item)
{
    if (!item.vendorStocked || !item.buyPrice)
        return 0.0;
    return static_cast<double>(item.buyPrice) / std::max<std::uint32_t>(item.buyCount, 1);
}

// 2. What a vendor always stocks is worth at most its vendor price
inline Pick Cap(ItemInput const& item, Pick pick)
{
    double const vendor = VendorPrice(item);
    if (vendor > 0.0 && (!pick.sourced || vendor < pick.copper))
        return {vendor, Basis::VendorCap, true};
    return pick;
}

// cmangos's level shape: 1 at item level 0, 2.4 at 80, 7.5 at 200
inline double LevelMultiplier(std::uint32_t itemLevel) { return 0.5 + std::exp((0.1 + itemLevel) / 60.0) / 2.0; }

// cmangos's rarity shape over the stand-in of the quality
inline double QualityMultiplier(std::uint32_t quality)
{
    double const x = RARITY_STAND_IN[std::min<std::size_t>(quality, RARITY_STAND_IN.size() - 1)];
    return 0.75 + std::exp((140.0 - x) / 50.0) / 6.0;
}

// 3. Neither made nor stocked: the vendor price scaled by quality and item level; a poor item at its sell price
inline Pick Shaped(ItemInput const& item)
{
    if (item.quality == QUALITY_POOR)
        return {static_cast<double>(item.sellPrice), Basis::Floor, false};
    double const base = item.buyPrice ? static_cast<double>(item.buyPrice) / std::max<std::uint32_t>(item.buyCount, 1)
                                      : static_cast<double>(item.sellPrice) * WorldTravel::BUY_PER_SELL_PRICE;
    return {base * LevelMultiplier(item.itemLevel) * QualityMultiplier(item.quality), Basis::Shaped, false};
}

// 4. Never below the vendor sell price
inline Pick Clamp(ItemInput const& item, Pick pick)
{
    if (pick.copper < static_cast<double>(item.sellPrice))
        return {static_cast<double>(item.sellPrice), Basis::Floor, pick.sourced};
    return pick;
}

// Half up to whole copper
inline std::uint64_t Round(double copper)
{
    if (!(copper > 0.0))
        return 0;
    double const rounded = std::floor(copper + 0.5);
    return rounded >= 1.8e19 ? std::numeric_limits<std::uint64_t>::max() - 1 : static_cast<std::uint64_t>(rounded);
}

// The row of a decided value
inline ItemReference Reference(ItemInput const& item, Pick const& pick, std::uint8_t sources)
{
    ItemReference reference;
    reference.id = item.id;
    reference.copper = Round(pick.copper);
    reference.basis = pick.basis;
    reference.sources = sources;
    return reference;
}

// A gathered good that a recipe also makes takes its shape where the shape has a value and lies under the made value
inline bool ShapeUnder(ItemInput const& item, double made)
{
    double const shape = Shaped(item).copper;
    return shape > 0.0 && shape < made;
}

// The rule for one item given its made value (NO_RECIPE: none) and whether it is gathered (SOURCE_GATHERED): the lower
// of the shape and the made value for a gathered good (AH.41), the vendor cap, the shape when neither applies, the
// floor
inline Pick Decide(ItemInput const& item, double made, bool gathered = false)
{
    Pick pick = made >= 0.0 ? Pick{made, Basis::Made, true} : Pick{};
    if (gathered && pick.sourced && ShapeUnder(item, made))
        pick = Shaped(item);
    pick = Cap(item, pick);
    if (!pick.sourced)
        pick = Shaped(item);
    return Clamp(item, pick);
}

// One recipe's value of a unit: its inputs' values (by count) over the yield, raised by the typical mark-up
inline double MadeValue(double inputs, std::uint32_t productCount)
{
    return inputs / std::max<std::uint32_t>(productCount, 1) * (1.0 + MARKUP_TYPICAL);
}

// The recipe graph's cycles, found once per table: Tarjan's strongly connected components over product -> input,
// iterative
class RecipeCycles
{
public:
    explicit RecipeCycles(Recipes::RecipeIndex const& index)
    {
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> inputs;
        for (Recipes::Recipe const& recipe : index.Recipes())
            if (recipe.effect == Recipes::Effect::Make && recipe.product)
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    inputs[recipe.product].push_back(reagent.item);
        Components(inputs);
    }

    // Whether an input reaches back to the item it goes into (an item is on a cycle with itself)
    [[nodiscard]] bool Together(std::uint32_t item, std::uint32_t input) const
    {
        if (item == input)
            return true;
        auto const a = _component.find(item);
        auto const b = _component.find(input);
        return a != _component.end() && b != _component.end() && a->second == b->second;
    }

private:
    void Components(std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> const& inputs)
    {
        std::vector<std::uint32_t> const none;
        auto edges = [&inputs, &none](std::uint32_t item) -> std::vector<std::uint32_t> const&
        {
            auto const found = inputs.find(item);
            return found == inputs.end() ? none : found->second;
        };
        struct Frame
        {
            std::uint32_t item;
            std::size_t next;
        };
        std::unordered_map<std::uint32_t, std::uint32_t> order;
        std::unordered_map<std::uint32_t, std::uint32_t> low;
        std::unordered_set<std::uint32_t> open;
        std::vector<std::uint32_t> stack;
        std::vector<Frame> frames;
        std::uint32_t counter = 0;
        auto enter = [&](std::uint32_t item)
        {
            order[item] = low[item] = counter++;
            stack.push_back(item);
            open.insert(item);
            frames.push_back({item, 0});
        };
        for (auto const& entry : inputs)
        {
            if (order.count(entry.first))
                continue;
            enter(entry.first);
            while (!frames.empty())
            {
                std::uint32_t const item = frames.back().item;
                std::vector<std::uint32_t> const& next = edges(item);
                if (frames.back().next < next.size())
                {
                    std::uint32_t const to = next[frames.back().next++];
                    if (!order.count(to))
                        enter(to);
                    else if (open.count(to))
                        low[item] = std::min(low[item], order[to]);
                    continue;
                }
                frames.pop_back();
                if (!frames.empty())
                    low[frames.back().item] = std::min(low[frames.back().item], low[item]);
                if (low[item] != order[item])
                    continue;
                std::uint32_t member = 0;
                do
                {
                    member = stack.back();
                    stack.pop_back();
                    open.erase(member);
                    _component[member] = order[item];
                } while (member != item);
            }
        }
    }

    std::unordered_map<std::uint32_t, std::uint32_t> _component;
};

// An item's value, and whether the bounds cut a recipe below it
struct Value
{
    Pick pick;
    bool cut{false};
    double made{NO_RECIPE};  // its cheapest recipe's value, NO_RECIPE: none prices it
    bool gathered{false};    // a node, a skin or a yield gives it and a recipe prices it (AH.41)
    bool atShape{false};     // and its shape was the lower of the two
};

// The values of a table's items: one query per item with its own memo of (item, depth), bounded like the cost rule's
// recursion (Materials::MAX_DEPTH recipe levels, Materials::MAX_WORK evaluations; over the work the item takes its
// value without a recipe). An input on a cycle through the item it goes into counts at its value without a recipe, so
// a cycle ends and the recursion follows no cycle
class Valuer
{
public:
    // items: every template read, deduplicated, in id order (Deduplicate)
    Valuer(std::vector<ItemInput> const& items, Recipes::RecipeIndex const& index)
        : _items(items), _index(index), _cycles(index)
    {
    }

    [[nodiscard]] Value Of(std::uint32_t id) const
    {
        ItemInput const* item = Template(id);
        if (!item)
            return {};
        Query query{*this};
        Value const value = query.At(*item, Materials::MAX_DEPTH);
        if (query.overWork)
            return {Decide(*item, NO_RECIPE), true};
        return value;
    }

private:
    struct Query
    {
        Valuer const& valuer;
        std::unordered_map<std::uint64_t, Value> memo{};
        std::size_t work{0};
        bool overWork{false};

        Value At(ItemInput const& item, std::uint32_t depth)
        {
            std::uint64_t const key = static_cast<std::uint64_t>(item.id) * (Materials::MAX_DEPTH + 1) + depth;
            if (auto const found = memo.find(key); found != memo.end())
                return found->second;
            if (++work > Materials::MAX_WORK)
            {
                overWork = true;
                return {Decide(item, NO_RECIPE), true};
            }
            Value value;
            double made = NO_RECIPE;
            std::vector<std::size_t> const& recipes = valuer._index.MadeBy(item.id);
            if (!recipes.empty() && !depth)
                value.cut = true;
            else
                for (std::size_t const at : recipes)
                {
                    Recipes::Recipe const& recipe = valuer._index.Recipes()[at];
                    // A recipe that takes nothing, or an input with no template or no value, prices nothing
                    bool priced = !recipe.reagents.empty();
                    double inputs = 0.0;
                    for (Recipes::ItemCount const& reagent : recipe.reagents)
                    {
                        ItemInput const* input = valuer.Template(reagent.item);
                        double copper = 0.0;
                        if (input && valuer._cycles.Together(item.id, reagent.item))
                            copper = Decide(*input, NO_RECIPE).copper;
                        else if (input)
                        {
                            Value const below = At(*input, depth - 1);
                            value.cut = value.cut || below.cut;
                            copper = below.pick.copper;
                        }
                        priced = priced && copper > 0.0;
                        inputs += copper * reagent.count;
                    }
                    if (priced)
                    {
                        double const each = MadeValue(inputs, recipe.productCount);
                        made = made < 0.0 ? each : std::min(made, each);
                    }
                }
            value.made = made;
            value.gathered = made >= 0.0 && (SourcesOf(valuer._index, item.id) & SOURCE_GATHERED);
            value.atShape = value.gathered && ShapeUnder(item, made);
            value.pick = Decide(item, made, value.gathered);
            memo[key] = value;
            return value;
        }
    };

    [[nodiscard]] ItemInput const* Template(std::uint32_t id) const
    {
        auto const it = std::lower_bound(_items.begin(), _items.end(), id,
                                         [](ItemInput const& row, std::uint32_t key) { return row.id < key; });
        return it != _items.end() && it->id == id ? &*it : nullptr;
    }

    std::vector<ItemInput> const& _items;
    Recipes::RecipeIndex const& _index;
    RecipeCycles _cycles;
};

// One row per id, whatever the order: the smallest row of an id wins
inline void Deduplicate(std::vector<ItemInput>& inputs)
{
    std::sort(inputs.begin(), inputs.end(), [](ItemInput const& a, ItemInput const& b) { return a.Key() < b.Key(); });
    inputs.erase(
        std::unique(inputs.begin(), inputs.end(), [](ItemInput const& a, ItemInput const& b) { return a.id == b.id; }),
        inputs.end());
}

// The whole table: every item template read and the recipe index
inline Table Build(std::vector<ItemInput> inputs, Recipes::RecipeIndex const& index)
{
    Deduplicate(inputs);
    Table table;
    {
        Valuer const valuer(inputs, index);
        table.rows.reserve(inputs.size());
        for (ItemInput const& item : inputs)
        {
            LeftOut const reason = LeftOutOf(item);
            if (reason != LeftOut::None)
            {
                ++table.counts.leftOut[static_cast<std::size_t>(reason)];
                continue;
            }
            Value const value = valuer.Of(item.id);
            ItemReference const reference = Reference(item, value.pick, SourcesOf(index, item.id));
            if (!reference.copper)
            {
                ++table.counts.leftOut[static_cast<std::size_t>(LeftOut::NoValue)];
                continue;
            }
            if (value.cut)
                ++table.counts.bound;
            table.counts.gatheredMade += value.gathered ? 1 : 0;
            table.counts.gatheredAtShape += value.atShape ? 1 : 0;
            ++table.counts.byBasis[static_cast<std::size_t>(reference.basis)];
            table.rows.push_back(reference);
        }
    }
    table.inputs = std::move(inputs);
    for (Recipes::Recipe const& recipe : index.Recipes())
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            table.recipeInputs.push_back(reagent.item);
    std::sort(table.recipeInputs.begin(), table.recipeInputs.end());
    table.recipeInputs.erase(std::unique(table.recipeInputs.begin(), table.recipeInputs.end()),
                             table.recipeInputs.end());
    return table;
}

// ---- text ----
inline std::string Money(std::uint64_t copper)
{
    std::ostringstream out;
    if (copper >= 10000)
        out << copper / 10000 << "g ";
    if (copper >= 100)
        out << copper / 100 % 100 << "s ";
    out << copper % 100 << 'c';
    return out.str();
}

// The command's line for one item (and the harness's, so the two compare)
inline std::string Line(ItemReference const& reference, ItemInput const& item)
{
    std::ostringstream out;
    out << "AUCTION ref " << item.id << ' ' << item.name << ": " << reference.copper << " (" << Money(reference.copper)
        << ") basis " << BasisWord(reference.basis) << " | vendor sell " << item.sellPrice << " buy " << item.buyPrice;
    if (item.buyCount > 1)
        out << " per " << item.buyCount;
    if (item.vendorStocked)
        out << " stocked";
    return out.str();
}

// ---- the sample the harness and the command print: found by rule, not a list of ids ----
struct SampleEntry
{
    std::string group;
    std::uint32_t id{0};
};

constexpr std::uint32_t SKILL_MINING = 186;
constexpr std::uint32_t CLASS_CONSUMABLE = 0;
constexpr std::uint32_t SUB_POTION = 1;
constexpr std::uint32_t CLASS_CONTAINER = 1;
constexpr std::uint32_t CLASS_WEAPON = 2;
constexpr std::uint32_t CLASS_ARMOR = 4;
constexpr std::uint32_t CLASS_TRADE = 7;
constexpr std::uint32_t CLASS_RECIPE = 9;
constexpr std::uint32_t ANY_SUB = std::numeric_limits<std::uint32_t>::max();
constexpr std::array<std::uint32_t, 4> SAMPLE_ANCHORS = {2589, 2770, 2840, 2447};  // linen, copper ore, bar, peacebloom
constexpr std::array<std::uint32_t, 9> SAMPLE_GEAR_LEVELS = {10, 25, 40, 55, 70, 80, 115, 150, 187};

inline std::vector<SampleEntry> Sample(Table const& table, Recipes::RecipeIndex const& index)
{
    std::vector<SampleEntry> sample;
    auto add = [&](std::string group, std::uint32_t id)
    {
        if (!id || std::any_of(sample.begin(), sample.end(), [id](SampleEntry const& e) { return e.id == id; }))
            return;
        sample.push_back({std::move(group), id});
    };
    for (std::uint32_t const id : SAMPLE_ANCHORS)
        if (table.Find(id))
            add("anchor", id);

    // The lowest id of a cell per band of the required level (rows are in id order)
    auto firstOf = [&](auto const& match, std::uint32_t band) -> std::uint32_t
    {
        for (ItemReference const& row : table.rows)
            if (ItemInput const* item = table.Input(row.id);
                item && WorldTravel::LevelBand(item->requiredLevel) == band && match(*item))
                return row.id;
        return 0;
    };
    struct Cell
    {
        char const* group;
        std::uint32_t classId;
        std::uint32_t subClass;
    };
    Cell const cells[] = {{"cloth", CLASS_TRADE, 5},
                          {"leather", CLASS_TRADE, 6},
                          {"metal and stone", CLASS_TRADE, 7},
                          {"herb", CLASS_TRADE, 9},
                          {"potion", CLASS_CONSUMABLE, SUB_POTION},
                          {"bag", CLASS_CONTAINER, ANY_SUB},
                          {"recipe", CLASS_RECIPE, ANY_SUB}};
    for (Cell const& cell : cells)
        for (std::uint32_t band = 0; band < BAND_COUNT; ++band)
            add(cell.group, firstOf(
                                [&cell](ItemInput const& item)
                                {
                                    return item.classId == cell.classId &&
                                           (cell.subClass == ANY_SUB || item.subClass == cell.subClass) &&
                                           item.quality != QUALITY_POOR;
                                },
                                band));

    // Bars: products of the mining skill's recipes (smelting)
    std::vector<std::uint32_t> bars;
    for (Recipes::Recipe const& recipe : index.Recipes())
        if (recipe.skill == SKILL_MINING && recipe.product)
            bars.push_back(recipe.product);
    std::sort(bars.begin(), bars.end());
    for (std::uint32_t band = 0; band < BAND_COUNT; ++band)
        add("bar", firstOf([&bars](ItemInput const& item)
                           { return std::binary_search(bars.begin(), bars.end(), item.id); }, band));

    // Greens and blues of armor and weapons: the item level closest to each target, the lowest id on a tie
    for (std::uint32_t const quality : {2u, 3u})
        for (std::uint32_t const classId : {CLASS_ARMOR, CLASS_WEAPON})
            for (std::uint32_t const level : SAMPLE_GEAR_LEVELS)
            {
                std::uint32_t best = 0;
                std::uint32_t bestGap = std::numeric_limits<std::uint32_t>::max();
                for (ItemReference const& row : table.rows)
                {
                    ItemInput const* item = table.Input(row.id);
                    if (!item || item->quality != quality || item->classId != classId)
                        continue;
                    std::uint32_t const gap =
                        item->itemLevel > level ? item->itemLevel - level : level - item->itemLevel;
                    if (gap < bestGap)
                    {
                        best = row.id;
                        bestGap = gap;
                    }
                }
                add(std::string(quality == 2 ? "green " : "blue ") + (classId == CLASS_ARMOR ? "armor" : "weapon"),
                    best);
            }
    return sample;
}

// ---- the inputs as text: the harness's fixture (`playerbots auction ref dump`) ----
inline std::string CleanName(std::string text)
{
    for (char& c : text)
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    return text.empty() ? std::string("-") : text;
}

inline std::string DumpInputs(std::vector<ItemInput> const& inputs, std::string const& coreRevision)
{
    std::ostringstream out;
    out << "# auction-reference-inputs v1 core " << coreRevision << " items " << inputs.size() << '\n';
    out << "#I\tid\tname\tclass\tsubClass\tinventoryType\tquality\titemLevel\trequiredLevel\tbonding\tflags\t"
           "duration\tbuyPrice\tsellPrice\tbuyCount\tstocked\n";
    for (ItemInput const& i : inputs)
        out << "I\t" << i.id << '\t' << CleanName(i.name) << '\t' << i.classId << '\t' << i.subClass << '\t'
            << i.inventoryType << '\t' << i.quality << '\t' << i.itemLevel << '\t' << i.requiredLevel << '\t'
            << i.bonding << '\t' << i.flags << '\t' << i.duration << '\t' << i.buyPrice << '\t' << i.sellPrice << '\t'
            << i.buyCount << '\t' << (i.vendorStocked ? 1 : 0) << '\n';
    return out.str();
}

// Reads a dump back; false with the reason in error when a line is malformed or the count differs
inline bool ParseInputs(std::string const& text, std::vector<ItemInput>& inputs, std::string& coreRevision,
                        std::string& error)
{
    inputs.clear();
    std::istringstream in(text);
    std::string line;
    std::size_t number = 0;
    std::size_t declared = 0;
    bool header = false;
    while (std::getline(in, line))
    {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line.rfind("#I", 0) == 0)
            continue;
        if (line.rfind("# auction-reference-inputs v1 ", 0) == 0)
        {
            std::istringstream words(line);
            std::string word;
            while (words >> word)
                if (word == "core")
                    words >> coreRevision;
                else if (word == "items")
                    words >> declared;
            header = true;
            continue;
        }
        std::vector<std::string> fields;
        std::size_t start = 0;
        for (std::size_t tab = line.find('\t'); tab != std::string::npos; tab = line.find('\t', start))
        {
            fields.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        fields.push_back(line.substr(start));
        if (fields.size() != 16 || fields[0] != "I")
        {
            error = "line " + std::to_string(number) + ": not an item row";
            return false;
        }
        try
        {
            auto u = [&fields](std::size_t at) { return static_cast<std::uint32_t>(std::stoul(fields[at])); };
            ItemInput item;
            item.id = u(1);
            item.name = fields[2];
            item.classId = u(3);
            item.subClass = u(4);
            item.inventoryType = u(5);
            item.quality = u(6);
            item.itemLevel = u(7);
            item.requiredLevel = u(8);
            item.bonding = u(9);
            item.flags = u(10);
            item.duration = u(11);
            item.buyPrice = u(12);
            item.sellPrice = u(13);
            item.buyCount = u(14);
            item.vendorStocked = u(15) != 0;
            inputs.push_back(std::move(item));
        }
        catch (std::exception const&)
        {
            error = "line " + std::to_string(number) + ": a number does not parse";
            return false;
        }
    }
    if (!header || declared != inputs.size())
    {
        error = header ? "the header names " + std::to_string(declared) + " items, the file holds " +
                             std::to_string(inputs.size())
                       : "no header";
        return false;
    }
    return true;
}
}  // namespace AuctionRules

#endif
