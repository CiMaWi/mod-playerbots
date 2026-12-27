/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SKILLPATHRULES_H
#define _PLAYERBOT_SKILLPATHRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CraftRules.h"
#include "MarketRules.h"
#include "MaterialRules.h"
#include "ProfessionRules.h"
#include "QuestBill.h"
#include "RecipeIndex.h"
#include "RecipeTerms.h"
#include "SessionRules.h"
#include "SkillPathTables.h"
#include "SkillPathTypes.h"

// The skill path (professions plan WR10, PLAN 3.8, DECISIONS WR.4-WR.6, WR.11): whether a stretch of skill is worth
// its cost, and how its cheapest points are made. A bot weighs stretches from its skill to a milestone (a recipe that
// becomes makeable, a held recipe it could then learn, a node kind or skinnable creatures of its zones) and takes the
// one with the best net worth per minute when that is above zero; no target number, no share of time, nothing forced.
// A point through a recipe costs its materials (MaterialRules.h) and cast, less what the product fetches, over the
// engine's chance of a point; a recipe to learn adds its price spread over the points it serves; gatherers climb the
// same way over node colours and creature levels. The bot's claims come in order: what it uses, the intermediates for
// those, then skill; nothing is made only to be sold. Pure and std only, any thread, deterministic: the caller fills
// the inputs (WR11: the demand answer of item use as ConsumableWant, travel's worth of upgrades as UseWant, the rates
// and the place risk). MayLearn is the only gate for recipes and ranks (WR.11); it also stops the era's cap.
// The pure-rules shape and the reservation across claims are adapted from Solfood/mod-playerbots CraftPlanRules.h
// at e8c3eb42, the bounded expansion from damienselarez/mod-playerbots ProfessionPlan.h at be691a93 (GPL v2), with
// the choice made order independent (ties by kind and id) instead of their order-dependent work counter.
namespace SkillPath
{
// The engine's chances of a skill-up in per mille, as the core computes them (PlayerUpdates.cpp SkillGainChance,
// CraftSkillGainChance, getProbabilityOfLevelUp), at the server's SkillChance.* values (Recipes::ServerRates, WR29); a
// skill-up gives the server's SkillGain.* step, at most to the cap (Player::UpdateSkillPro)
constexpr int PER_MILLE = 1000;
constexpr std::uint32_t GATHER_YELLOW_FROM = 25;  // a node: yellow from its skill + 25
constexpr std::uint32_t GATHER_GREEN_FROM = 50;
constexpr std::uint32_t GATHER_GREY_FROM = 100;
constexpr std::array<std::uint32_t, 10> FISH_BOUNDS = {115, 135, 160, 190, 215, 295, 315, 355, 425, 450};
constexpr std::array<float, 11> FISH_CATCHES_PER_POINT = {1.0f, 2.0f,  3.0f,  4.0f,  5.0f, 6.0f,
                                                          9.0f, 10.0f, 11.0f, 12.0f, 1.0f};
constexpr float FISH_PERCENT = 100.0f;
constexpr int PERCENT_TO_PER_MILLE = 10;

constexpr std::uint32_t NEARNESS_SPAN = 75;  // [E] a milestone counts nothing one rank above the reference
// [E] WPC31 (WPC.26: a starting value, read from the nights): the held units of an item the other held professions'
// next stretches keep together, in stacks
constexpr std::uint32_t OTHER_KEPT_STACKS = 2;
constexpr std::uint32_t ITEM_RECIPE_YELLOW_GAP = 25;  // [E] a recipe item's skill: its yellow less this
constexpr double INCOME_CASTS = 5.0;                  // [E] casts of a product sold that income counts
constexpr double ACCESS_GATHERS = 10.0;               // [E] nodes or skins of a newly usable kind that access counts
constexpr std::size_t MAX_STRETCHES = 8;              // stretches weighed per profession
constexpr std::uint32_t MAX_POINTS = 450;             // points of one climb
constexpr double MIN_MINUTES = Materials::CAST_FLOOR_MS / Planner::Goals::MINUTE_MS;
constexpr std::uint32_t TOOL_DEPTH = 1;  // a made tool's own tools may be bought, not made in turn

// WPC7e [E]: the quest the plan before chose stays until another is worth this much of it, so two never take turns
constexpr double KEPT_QUEST_SHARE = 1.25;

inline char const* ReasonWord(Reason reason)
{
    switch (reason)
    {
        case Reason::Open:
            return "open";
        case Reason::Chosen:
            return "chosen";
        case Reason::NotWorthIt:
            return "not_worth_it";
        case Reason::NoSource:
            return "no_source";
        case Reason::Locked:
            return "locked";
        case Reason::Level:
            return "level";
        case Reason::GoldShort:
            return "gold_short";
        case Reason::Bound:
            return "bound";
        default:
            return "no_stretch";
    }
}

inline char const* MilestoneWord(Milestone milestone)
{
    switch (milestone)
    {
        case Milestone::HeldRecipe:
            return "held_recipe";
        case Milestone::Node:
            return "node";
        case Milestone::Skinnable:
            return "skinnable";
        case Milestone::Specialisation:
            return "specialisation";
        default:
            return "recipe";
    }
}

// A craft's chance falls in a straight line from orange at its yellow skill to grey at its grey skill (pure skill)
inline int CraftChancePerMille(std::uint32_t skill, std::uint32_t grey, std::uint32_t yellow,
                               Recipes::ServerRates const& rates)
{
    if (grey <= yellow)
        return skill < grey ? rates.orange : rates.grey;
    if (skill <= yellow)
        return rates.orange;
    if (skill >= grey)
        return rates.grey;
    return rates.grey +
           static_cast<int>(static_cast<std::int64_t>(grey - skill) * (rates.orange - rates.grey) / (grey - yellow));
}

// A node or creature whose own skill is red: orange below red + 25, yellow to + 50, green to + 100, then grey; mining
// and skinning halve it every MiningSteps or SkinningSteps points when those are set (Player::UpdateGatherSkill)
inline int GatherChancePerMille(std::uint32_t skill, std::uint32_t red, std::uint16_t skillLine,
                                Recipes::ServerRates const& rates)
{
    constexpr std::uint32_t SHIFT_LIMIT = 31;
    int const chance = skill >= red + GATHER_GREY_FROM     ? rates.grey
                       : skill >= red + GATHER_GREEN_FROM  ? rates.green
                       : skill >= red + GATHER_YELLOW_FROM ? rates.yellow
                                                           : rates.orange;
    std::uint32_t const steps = rates.ChanceSteps(skillLine);
    if (!steps || chance <= 0)
        return chance;
    std::uint32_t const shift = skill / steps;
    return shift >= SHIFT_LIMIT ? 0 : chance >> shift;
}

inline int FishChancePerMille(std::uint32_t skill)
{
    if (!skill)
        return 0;
    auto const at = std::lower_bound(FISH_BOUNDS.begin(), FISH_BOUNDS.end(), skill);
    float const catches = FISH_CATCHES_PER_POINT[static_cast<std::size_t>(std::distance(FISH_BOUNDS.begin(), at))];
    return static_cast<int>(FISH_PERCENT / catches) * PERCENT_TO_PER_MILLE;
}

// The skinning skill a creature of a level asks for (the material rules' since WR20a: a skin's drop source asks it)
using Materials::SkinRequirement;

// A milestone's weight (WPC.21): full up to the profession's reference (SessionRules.h: what the bot's own situation
// asks), nothing one rank above it
inline double Nearness(std::uint32_t target, std::uint32_t reference)
{
    if (target <= reference)
        return 1.0;
    double const over = static_cast<double>(target) - reference;
    return over >= NEARNESS_SPAN ? 0.0 : 1.0 - over / NEARNESS_SPAN;
}

// A use's weight: full at or below the bot's level, less the further its level lies within the look-ahead
inline double UseWeight(std::uint32_t useLevel, std::uint32_t level)
{
    if (useLevel <= level)
        return 1.0;
    std::uint32_t const soon = ProfessionRules::SoonLevels(level);
    std::uint32_t const ahead = useLevel - level;
    return ahead > soon ? 0.0 : 1.0 - static_cast<double>(ahead) / (soon + 1);
}

// ---- inputs ----
struct SkillLevel
{
    std::uint16_t skill{0};
    std::uint32_t value{0};
    std::uint32_t max{0};
};

// Creatures of a level in a zone that a skinner meets
struct Skinnable
{
    std::uint32_t zone{0};
    std::uint32_t level{0};
    float minutesPerKill{0.0f};
    float copperPerSkin{0.0f};
};

struct Water
{
    std::uint32_t zone{0};
    float minutesPerCast{0.0f};
};

// The creatures a skinner meets (WR20a), from the index's skinning rows: per zone and creature level (the top of a
// kind's levels, which its skin asks for), the kind whose skins fetch the most per minute of a kill, with that kill's
// minutes (Materials::KillOf: the walk to its next spawn, the fight, the skin) and the copper its skins fetch per kill.
// A creature friendly to the killer's side or a fight it refuses is none
inline std::vector<Skinnable> SkinnablesOf(Recipes::RecipeIndex const& index, Materials::Bot const& killer,
                                           std::function<double(std::uint32_t)> const& sellCopper)
{
    std::map<std::pair<std::uint32_t, std::uint32_t>, Skinnable> kinds;  // (zone, creature entry)
    for (Recipes::DropRow const& row : index.Drops())
    {
        if (row.kind != Recipes::DropKind::Skin ||
            row.skill != static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning))
            continue;
        Materials::Kill const kill = Materials::KillOf(row, killer);
        if (kill.cause != Materials::Cause::None)
            continue;
        Skinnable& kind = kinds[{row.zone, row.entry}];
        kind.zone = row.zone;
        kind.level = row.maxLevel;
        kind.minutesPerKill = static_cast<float>(kill.minutes);
        kind.copperPerSkin += static_cast<float>(row.perKill * (sellCopper ? sellCopper(row.item) : 0.0));
    }
    // more copper per minute wins, then the shorter kill, then the lower entry (the map's order)
    auto const better = [](Skinnable const& a, Skinnable const& b)
    {
        double const left = static_cast<double>(a.copperPerSkin) * b.minutesPerKill;
        double const right = static_cast<double>(b.copperPerSkin) * a.minutesPerKill;
        return left != right ? left > right : a.minutesPerKill < b.minutesPerKill;
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, Skinnable> best;  // (zone, level)
    for (auto const& [key, kind] : kinds)
    {
        auto const [at, added] = best.try_emplace({kind.zone, kind.level}, kind);
        if (!added && better(kind, at->second))
            at->second = kind;
    }
    std::vector<Skinnable> skinnables;
    skinnables.reserve(best.size());
    for (auto const& [key, skinnable] : best)
        skinnables.push_back(skinnable);
    return skinnables;
}

struct PathBot
{
    std::uint32_t level{1};
    std::uint8_t side{Materials::BOTH_SIDES};  // its side's bit (Materials::SideBit); both: not known
    std::uint8_t cls{0};
    std::uint64_t money{0};  // copper
    Materials::Rates rates;
    Materials::PlaceRisk anyZone;
    std::unordered_map<std::uint32_t, Materials::PlaceRisk> risks;
    std::vector<std::uint32_t> zones;  // the zones it plays in; empty: every zone
    std::vector<SkillLevel> skills;
    // WPC.21 (WPC29): each profession's reference, what the bot's own situation asks (SessionRules.h; the bridge fills
    // it from the zones it plays in and its level's products), held or not; one without: nothing asks for it
    std::vector<std::pair<std::uint16_t, std::uint32_t>> references;
    std::vector<std::uint32_t> knownRecipes;
    std::vector<std::uint32_t> toolsHeld;
    std::vector<std::uint32_t> categoriesHeld;  // totem categories its tools cover
    std::vector<Recipes::ItemCount> held;       // bags and bank
    std::vector<Recipes::ItemCount> banked;     // of them, the units in the bank (WPC7e)
    std::vector<std::uint32_t> recipeItems;     // recipe items held that it has not learned
    std::vector<Recipes::Standing> standings;   // its rank with the factions recipe items name, sorted (WPC41)
    std::vector<std::uint32_t> cooling;         // the known recipes whose wait runs (WPC42, Recipes::Waits)
    std::vector<ConsumableWant> consumables;
    std::vector<UseWant> uses;
    // a test's fixture (constraint anypath): every learnable recipe is a milestone and an open stretch is worth one
    // minute per point it climbs, so the fastest climb is taken whatever it brings
    bool anyStretch{false};
    // WPC29f: the professions the path climbs (SkillPathBridge::LagClimbs), anypath's rule for them alone: a crafter
    // far behind its reference has low recipes that bring nothing at its level, and the climb is what makes its later
    // products (WPC.21: its worth is the profession's whole later use). Every plan's since economy EC17
    std::vector<std::uint16_t> climbs;
    QuestBill::BotQuests quests;  // WPC7b: what the bill of a quest that teaches reads of the bot
    std::uint32_t keptQuest{0};   // WPC7e: the quest the plan before chose, 0 none
};

// A tool the recipes ask for (WR.12, PLAN 3.4): the item, the totem category it covers (0: asked for as the item), and
// its vendor price; 0: no vendor sells it, a recipe of the profession makes it when the index has one
struct ToolSource
{
    std::uint32_t item{0};
    std::uint32_t category{0};
    std::uint32_t copper{0};
};

// What a part made by a recipe the bot does not know counts as (WPC50). A test seam: only the selftest sets another
// than Learned
enum class PartsWay : std::uint8_t
{
    Learned,  // makeable where the recipe can be learned, its fee paid once and the recipe a step of the stretch
    Rank,     // makeable at the recipe's first rank, whoever teaches it (the mutant: the rule before WPC50)
    NoFee,    // the mutant that leaves the fee out
    NoNeed    // the mutant that leaves the learning out
};

// How the weigh climbs a skill's milestones (logic cost LG20). A test seam: only the selftest sets another than Shared
enum class ClimbWay : std::uint8_t
{
    Shared,  // one climb per skill to its farthest milestone, each nearer milestone's capped last skill-up its own
    Each,    // a climb per milestone from the skill, nothing kept across calls (the old way: the equality's reference)
    FarCap   // one climb, the capped last skill-ups left out (the mutant the equality check must fail)
};

// How the second profession's weigh reads the skills (logic cost LG21). A test seam: only the selftest sets another
// than Subset
enum class SecondWay : std::uint8_t
{
    Subset,  // only the craft and the gatherers the choice reads, the bot's full skill set kept for the materials
    All,     // every skill of the bot weighed, the claims too (the old way: the equality's reference)
    Narrow   // the subset weighed over a bot that holds only those skills (the mutant the equality must fail)
};

// Which recipes the bot could learn at its skill are bought for their own worth (WPC50)
enum class WorthWay : std::uint8_t
{
    Net,    // those worth more than their materials and fees that the money left pays for
    Gross,  // the fees left out (a mutant)
    Never   // none, the rule before WPC50 (a mutant)
};

struct PathWorld
{
    Recipes::RecipeIndex const& index;
    std::function<bool(std::uint32_t)> mayLearn;      // the lock seam (WR.11); empty: everything may be learned
    std::function<double(std::uint32_t)> sellCopper;  // what one unit fetches at a vendor; empty: nothing
    std::vector<Skinnable> skinnables;
    std::vector<Water> waters;
    std::vector<ToolSource> tools;  // empty: a missing tool has no source
    Market::View market;            // the typical prices (auction house WA7a); empty: only vendors buy and sell
    GatherRate::View gatherRates;   // minutes per take as bots get them (WPC13b); empty: the static rule
    OwnSales own{};                 // the bot's own listings (AH11g); empty: none standing, nothing unsold
    // WPC29: the references' world (SkillPathBridge::FillReferences): a product item's level (0: none known) and the
    // fishing skill a zone's waters ask (none: no fishing there); empty: no crafter's or fisher's reference
    std::function<std::uint32_t(std::uint32_t)> itemLevel{};
    std::function<std::optional<std::int32_t>(std::uint32_t)> fishSkill{};
    ClimbWay climb{ClimbWay::Shared};  // the selftest's reference and mutant arms (LG20); Shared everywhere else
    // LG21: the tables of this index (immutable, shared by the planner's workers); null: the weigher builds its own.
    // The caller guarantees they were built from `index` (SkillPathLive's TablesFor keeps them per published index)
    std::shared_ptr<Tables const> tables{};
    SecondWay second{SecondWay::Subset};  // the selftest's reference and mutant arms (LG21); Subset everywhere else
    // WPC7b: what the quest index says of a quest for the bot's side (SkillPathBridge::QuestWorkOf); empty: no recipe
    // is learned by a quest
    std::function<QuestBill::Work(std::uint32_t)> questWork{};
    PartsWay parts{PartsWay::Learned};  // the selftest's mutant arms (WPC50); Learned everywhere else
    WorthWay worth{WorthWay::Net};      // alike; Net everywhere else
    // Economy ED5a: whether a product item has a required level (SessionRules::CraftReference); empty: every one has
    std::function<bool(std::uint32_t)> requiresLevel{};
};

// A recipe item's skill: the skill its recipe is learned at, the item's own rank (WPC49) and at least the recipe's
// base; an item without one (rank 0) is guessed, the yellow less ITEM_RECIPE_YELLOW_GAP (LearnOf)
inline std::uint32_t ItemRecipeSkill(Recipes::Recipe const& recipe, std::uint32_t rank = 0)
{
    std::uint32_t const base = std::max<std::uint32_t>(recipe.minRank, 1);
    if (rank)
        return std::max(base, rank);
    return std::max(base, recipe.yellow > ITEM_RECIPE_YELLOW_GAP ? recipe.yellow - ITEM_RECIPE_YELLOW_GAP : 1u);
}

// WPC29d: the skill a recipe is first learned and made at by anyone, its orange (LearnOf's ranks without the bot):
// learned with the skill, its minimum rank; else the lowest of its trainer's rank and its recipe items' skill. None:
// no trainer and no item teaches it. The index's minRank is 1 for nearly every crafting ability, no orange on its own
// side: only that side's trainers count (Materials::SideBit)
inline std::optional<std::uint32_t> FirstSkill(Recipes::Recipe const& recipe, std::uint8_t side = Materials::BOTH_SIDES)
{
    std::uint32_t const base = std::max<std::uint32_t>(recipe.minRank, 1);
    if (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_LEARN ||
        (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_VALUE && !recipe.trainers && recipe.items.empty()))
        return base;
    std::optional<std::uint32_t> first;
    if (recipe.trainers && (recipe.trainerSides & side))
        first = std::max(base, recipe.trainerRank);
    for (Recipes::RecipeSource const& source : recipe.items)
    {
        std::uint32_t const skill = ItemRecipeSkill(recipe, source.rank);
        first = first ? std::min(*first, skill) : skill;
    }
    return first;
}

// A missing tool an option gets before its cast, in full: bought (maker 0) or made by a recipe of the profession,
// learned first when learn is set
struct ToolGet
{
    std::uint32_t item{0};
    std::uint32_t maker{0};
    std::uint32_t learn{0};
    std::uint32_t quest{0};    // the quest that teaches it (WPC7b)
    double learnMinutes{0.0};  // of the minutes below, that quest's bill
    std::uint32_t fee{0};      // the learn's price
    double materials{0.0};     // value units: the maker's reagents
    double time{0.0};          // its cast
    double fees{0.0};          // the vendor's price and the learn's
    double copper{0.0};
    double minutes{0.0};
    std::vector<Recipes::Recipe const*>
        parts{};  // recipes to learn for its reagents (WPC50); their fees: Option::parts

    [[nodiscard]] double Value() const { return materials + time + fees; }
};

// The tools a climb has got so far, the waits its casts have taken (WPC42, Recipes::WaitKey) and what is left to pay
// of the recipes it learned, 1 to 0 of each fee (WPC50); a recipe not listed is unpaid
struct Acquired
{
    std::set<std::uint32_t> items;
    std::set<std::uint32_t> categories;
    std::set<std::uint64_t> waits;
    std::map<std::uint32_t, double> feesLeft;

    [[nodiscard]] double FeeLeft(std::uint32_t spell) const
    {
        auto const found = feesLeft.find(spell);
        return found == feesLeft.end() ? 1.0 : found->second;
    }
    void PayFee(std::uint32_t spell, double share) { feesLeft[spell] = std::max(FeeLeft(spell) - share, 0.0); }
};

// A recipe an option learns for one of its parts (WPC50), and the share of its fee the option carries
struct PartLearn
{
    std::uint32_t spell{0};
    std::uint32_t fee{0};
    double share{0.0};
};

// One way to make the next skill-up: its fields count what one skill-up costs (the casts or takes it takes), which
// gives `points` skill points (WR29: the server's step, at most to the cap)
struct Option
{
    StepKind kind{StepKind::Craft};
    std::uint32_t id{0};
    std::uint32_t zone{0};
    int chance{0};          // per mille
    double value{0.0};      // value units: materials + time + the fee's share
    double materials{0.0};  // materials less what the product fetches
    double time{0.0};
    double share{0.0};   // the fee's share (value units)
    double copper{0.0};  // copper paid less copper the product fetches, the fee's share included
    double minutes{0.0};
    std::uint32_t learn{0};        // the recipe to learn first
    std::uint32_t fee{0};          // its full price
    std::uint32_t quest{0};        // the quest that teaches it (WPC7b)
    double learnMinutes{0.0};      // that quest's bill in minutes; their share is in the fields above
    double learnShare{0.0};        // the part of the fee and the bill in the fields above, 0 to 1
    std::vector<PartLearn> parts;  // the recipes to learn for its parts, their shares in the fields above (WPC50)
    std::vector<ToolGet> tools;    // missing tools got first; their cost is in the fields above, once
    std::uint32_t points{1};       // the points the skill-up gives
    std::uint64_t wait{0};         // the wait its one cast takes (WPC42); 0: none

    // The casts or takes of one skill-up
    [[nodiscard]] double Casts() const { return chance > 0 ? static_cast<double>(PER_MILLE) / chance : 0.0; }
};

// How a recipe is learned by this bot: the skill it can be learned at, the price, whether a step is needed
struct Learning
{
    bool ok{false};
    bool known{false};
    bool step{false};  // bought or used from a recipe item (not taught with the skill)
    std::uint32_t skill{0};
    std::uint32_t fee{0};
    double value{0.0};       // the price in value units: the fee at the bot's need factor, a quest's minutes too
    double minutes{0.0};     // a quest's bill (WPC7b)
    std::uint32_t quest{0};  // the quest that teaches it
};

// WPC43: what a quest teaches at the end of a stretch, a recipe or a specialisation, with its whole bill
struct Lesson
{
    std::uint32_t spell{0};
    std::uint32_t quest{0};
    std::uint32_t skill{0};  // it is learned at
    std::uint32_t copper{0};
    double value{0.0};  // the bill, value units
    double minutes{0.0};
    Brings brings;  // what it brings by itself, by its nearness
};

// What the claims of the next stop take from the bags
struct Claims
{
    std::vector<Craft> queue;                          // in cast order: the quest's, uses, then skill
    std::map<std::uint32_t, std::uint32_t> reserved;   // units taken from what is held
    std::map<std::uint32_t, std::uint32_t> useCasts;   // casts for uses and their intermediates, by spell
    std::map<std::uint32_t, std::uint32_t> afterUses;  // held units the skill crafts may take
    double useWorth{0.0};                              // value units: what the uses' crafts make is worth (WR15)
    std::uint32_t foodUnits{0};                        // units of upkeep's food the uses' crafts make (WR15)
    // held units a consumable want keeps for direct use, up to its stock (auction item 10), and one of each piece to
    // wear (WPC51): no craft takes them, and they are no path material (item use keeps them)
    std::map<std::uint32_t, std::uint32_t> keptForUse;
    // WPC31: held units each other held profession's next stretch keeps, after the uses and the chosen stretch, at most
    // OTHER_KEPT_STACKS stacks of an item over all of them; they are path materials of that profession's skill
    struct Kept
    {
        std::uint16_t skill{0};
        std::uint32_t units{0};
    };
    std::map<std::uint32_t, Kept> keptForOthers;
    // item use WI22e (WI.16): the reagents a perk's cast lacks beyond what the bags hold once the uses have claimed
    // theirs; the path wants them like its next materials (Wants)
    std::map<std::uint32_t, std::uint32_t> useWanted;
    std::set<std::uint32_t> useLearns;  // the recipes to learn that make them (WPC50)
    std::vector<PerkNote> perks;        // each perk use weighed, with its outcome (the path print)
    // WPC7e: the held units the chosen quest's hand-ins and their materials take, and the units it still wants
    std::map<std::uint32_t, std::uint32_t> questHeld;
    std::map<std::uint32_t, std::uint32_t> questWanted;
};

// Where the weigher's netting records the path's materials (WR12): the map, the stretch's skill and the skill they are
// due at
struct MaterialRecord
{
    std::map<std::uint32_t, Material>* used{nullptr};
    std::uint16_t skill{0};
    std::uint16_t dueSkill{0};
};

class Weigher
{
public:
    Weigher(PathBot const& bot, PathWorld const& world) : _bot(bot), _world(world), _rates(bot.rates)
    {
        _known.insert(bot.knownRecipes.begin(), bot.knownRecipes.end());
        // WPC35: a known enchant spell knows its scroll's recipe too (keyed apart, Recipes::ScrollKey)
        for (std::uint32_t const spell : bot.knownRecipes)
            if (_world.index.ScrollOf(spell))
                _known.insert(Recipes::ScrollKey(spell));
        for (std::uint32_t const spell : bot.cooling)
            if (Recipes::Recipe const* recipe = _world.index.RecipeOf(spell))
                if (std::uint64_t const wait = WaitOf(*recipe))
                    _cooling.insert(wait);
        _recipeItems.insert(bot.recipeItems.begin(), bot.recipeItems.end());
        _tools.insert(bot.toolsHeld.begin(), bot.toolsHeld.end());
        _categories.insert(bot.categoriesHeld.begin(), bot.categoriesHeld.end());
        _zones.insert(bot.zones.begin(), bot.zones.end());
        for (Recipes::ItemCount const& item : bot.held)
            _held[item.item] += item.count;
        // the wants by item, so nothing depends on the order of the lists
        _consumables = bot.consumables;
        std::sort(_consumables.begin(), _consumables.end(),
                  [](ConsumableWant const& a, ConsumableWant const& b)
                  {
                      // a slot's stock is made of what is worth most to the bot first (economy EC59a: an
                      // alchemist's best potion, not its first), then the lowest item
                      float const worthA = a.group ? -a.worthCopperEach : 0.0f;
                      float const worthB = b.group ? -b.worthCopperEach : 0.0f;
                      return std::tie(a.group, worthA, a.item, a.wantedStock, a.held, a.worthCopperEach, a.food) <
                             std::tie(b.group, worthB, b.item, b.wantedStock, b.held, b.worthCopperEach, b.food);
                  });
        _uses = bot.uses;
        std::sort(_uses.begin(), _uses.end(),
                  [](UseWant const& a, UseWant const& b)
                  {
                      return std::tie(a.item, a.spell, a.level, a.worthCopperEach, a.slots) <
                             std::tie(b.item, b.spell, b.level, b.worthCopperEach, b.slots);
                  });
        _skills = bot.skills;
        std::sort(_skills.begin(), _skills.end(),
                  [](SkillLevel const& a, SkillLevel const& b) { return a.skill < b.skill; });

        if (_world.tables)
        {
            // LG21: the grouping and the order come from the index's tables, built once; only what the job's prices
            // decide (the sum over a group's rows, in the rows' order) is worked out here
            _recipesOf = &_world.tables->recipesOf;
            std::vector<Recipes::NodeRow> const& rows = _world.index.Nodes();
            for (auto const& [skill, groups] : _world.tables->nodesOf)
            {
                std::vector<NodeKind>& kinds = _nodesOf[skill];
                kinds.reserve(groups.size());
                for (Tables::NodeGroup const& group : groups)
                {
                    NodeKind kind;
                    kind.zone = group.zone;
                    kind.entry = group.entry;
                    kind.reqSkill = group.reqSkill;
                    kind.spacing = group.spacing;
                    for (std::size_t const at : group.rows)
                        kind.sellCopper += rows[at].perNode * Sell(rows[at].item);
                    kinds.push_back(kind);
                }
            }
            return;
        }
        std::vector<Recipes::Recipe> const& recipes = _world.index.Recipes();
        for (std::size_t at = 0; at < recipes.size(); ++at)
            _ownRecipesOf[recipes[at].skill].push_back(at);
        for (auto& [skill, positions] : _ownRecipesOf)
            std::sort(positions.begin(), positions.end(),
                      [&recipes](std::size_t a, std::size_t b) { return recipes[a].spell < recipes[b].spell; });
        std::map<std::tuple<std::uint16_t, std::uint32_t, std::uint32_t>, NodeKind> kinds;
        for (Recipes::NodeRow const& row : _world.index.Nodes())
        {
            NodeKind& kind = kinds[{row.skill, row.zone, row.entry}];
            kind.zone = row.zone;
            kind.entry = row.entry;
            kind.reqSkill = row.reqSkill;
            kind.spacing = row.spacing;
            kind.sellCopper += row.perNode * Sell(row.item);
        }
        for (auto const& [key, kind] : kinds)
            _nodesOf[std::get<0>(key)].push_back(kind);
    }

    Weigher(Weigher const&) = delete;
    Weigher& operator=(Weigher const&) = delete;

    // Whose recipes make a part (WPC50): those the bot knows or gets with the skill, or also those it can learn
    enum class Makers : std::uint8_t
    {
        Known,
        Learnable
    };

    // The material rules' bot at a skill of one profession
    [[nodiscard]] Materials::Bot MaterialBot(std::uint16_t skill, std::uint32_t at, Makers makers = Makers::Known) const
    {
        Materials::Bot materials;
        for (SkillLevel const& level : _skills)
            materials.skills[level.skill] = level.value;
        materials.skills[skill] = at;
        materials.known = &_known;
        materials.rates = _rates;
        materials.anyZone = _bot.anyZone;
        materials.zones = _bot.risks;
        materials.reach.assign(_zones.begin(), _zones.end());  // a std::set: sorted
        materials.level = _bot.level;
        materials.side = _bot.side;
        materials.auctionCopper = _world.market.BuyCopperOf();
        if (materials.auctionCopper)
            materials.askedInVain = [this](std::uint32_t item) { return _world.market.OpenAsks(item) > 0; };
        materials.greenCopper = _world.market.GreenCopperOf();
        materials.gatherRates = _world.gatherRates;
        if (_world.parts != PartsWay::Rank)
            materials.teaches = [this, makers](Recipes::Recipe const& recipe)
            {
                Learning const learning = DirectOf(recipe);
                return Materials::Teaching{learning.ok && (makers == Makers::Learnable || !learning.step),
                                           learning.step, learning.skill};
            };
        return materials;
    }

    // MaterialBot whose parts are also made by the recipes the path learns (`learning` outlives it): what it wants and
    // the price of it (WPC50)
    [[nodiscard]] Materials::Bot MaterialBotOf(std::uint16_t skill, std::uint32_t at,
                                               std::set<std::uint32_t> const& learning) const
    {
        Materials::Bot materials = MaterialBot(skill, at);
        if (materials.teaches)
            materials.teaches = [&learning, own = materials.teaches](Recipes::Recipe const& recipe)
            {
                return learning.count(Recipes::CastSpell(recipe.spell)) ? Materials::Teaching{true, false, 0}
                                                                        : own(recipe);
            };
        return materials;
    }

    // MaterialBot kept per skill and makers across calls with only that skill's level set: no other field reads the
    // skill or the level (LG20). Valid until the next call for the skill; the reference arm builds it anew in scratch
    [[nodiscard]] Materials::Bot const& MaterialBotAt(std::uint16_t skill, std::uint32_t at, Makers makers,
                                                      std::optional<Materials::Bot>& scratch) const
    {
        if (_world.climb == ClimbWay::Each)
            return scratch.emplace(MaterialBot(skill, at, makers));
        auto const [found, added] = _materialBots.try_emplace({skill, makers});
        if (added)
            found->second = MaterialBot(skill, at, makers);
        found->second.skills[skill] = at;
        return found->second;
    }

    // How the bot learns a recipe of the index, worked out once per weigher (it reads the bot, the world's lock seam
    // and the recipe only, LG20); a recipe from elsewhere and the reference arm work it out each time
    [[nodiscard]] Learning LearnOf(Recipes::Recipe const& recipe) const
    {
        return Kept(_learnings, recipe, [this, &recipe]() { return LearnAnew(recipe); });
    }

    // LearnDirect's answer, kept like LearnOf's (WPC50: the pricer asks it for every maker)
    [[nodiscard]] Learning DirectOf(Recipes::Recipe const& recipe) const
    {
        return Kept(_directs, recipe, [this, &recipe]() { return LearnDirect(recipe); });
    }

    template <class Work>
    [[nodiscard]] Learning Kept(std::vector<std::optional<Learning>>& kept, Recipes::Recipe const& recipe,
                                Work const& work) const
    {
        std::vector<Recipes::Recipe> const& recipes = _world.index.Recipes();
        std::less<Recipes::Recipe const*> const before;
        if (_world.climb == ClimbWay::Each || recipes.empty() || before(&recipe, recipes.data()) ||
            !before(&recipe, recipes.data() + recipes.size()))
            return work();
        if (kept.empty())
            kept.resize(recipes.size());
        std::optional<Learning>& learning = kept[static_cast<std::size_t>(&recipe - recipes.data())];
        if (!learning)
            learning = work();
        return *learning;
    }

    // A trainer, a recipe item or a quest, whichever is worth the least to the bot (WPC7b); a tie keeps the trainer's
    // or the item's
    [[nodiscard]] Learning LearnAnew(Recipes::Recipe const& recipe) const
    {
        Learning learning = LearnDirect(recipe);
        if (learning.known || (learning.ok && !learning.step) || !_world.questWork || !Learnable(recipe))
            return learning;
        std::vector<std::size_t> const& teaching = _world.index.QuestsTeaching(Recipes::CastSpell(recipe.spell));
        QuestBill::Learn const terms = TermsOf(recipe, learning);
        for (std::size_t const at : teaching)
        {
            Recipes::QuestSource const& quest = _world.index.Quests()[at];
            std::uint32_t skill = 0;
            if (!QuestBill::Biller::Teaches(quest, recipe, terms, RankOf(), Knows(), skill))
                continue;
            QuestBill::Bill const& bill = BillOf(quest.quest, recipe.skill);
            skill = std::max(skill, bill.skill);
            if (!bill.Open() ||
                (learning.ok && std::tie(learning.value, learning.skill) <= std::tie(bill.value, skill)))
                continue;
            learning = {true, false, true, skill, CopperUp(bill.copper), bill.value, bill.minutes, quest.quest};
        }
        return learning;
    }

    // The bill of a quest for the bot (QuestBill.h), worked out once per weigher; line: the profession that learns by
    // it
    [[nodiscard]] QuestBill::Bill const& BillOf(std::uint32_t quest, std::uint16_t line) const
    {
        auto const [found, added] = _bills.try_emplace({quest, line});
        if (!added)
            return found->second;
        if (!_billBot)
        {
            _billBot.emplace(MaterialBot(line, SkillValue(line)));
            _billBot->knownOnly = true;
            _billKnown = _known;
            for (Recipes::Recipe const& recipe : _world.index.Recipes())
                if (recipe.acquire && WithSkill(recipe, LearnDirect(recipe)))
                    _billKnown.insert(Recipes::CastSpell(recipe.spell));
            _billBot->known = &_billKnown;
            _billPricer.emplace(_world.index, *_billBot);
        }
        QuestBill::World const world{_world.index,
                                     _bot.quests,
                                     _bot.level,
                                     _bot.side,
                                     _bot.cls,
                                     _rates.factor,
                                     _rates.minuteValue,
                                     _rates.runSpeed,
                                     [this](std::uint16_t skill) { return SkillValue(skill); },
                                     RankOf(),
                                     [this](std::uint32_t item)
                                     {
                                         auto const held = _held.find(item);
                                         return held == _held.end() ? 0u : held->second;
                                     },
                                     _world.questWork,
                                     [this](std::uint32_t item) { return HandInPrice(item); },
                                     [this](Recipes::Recipe const& recipe)
                                     { return TermsOf(recipe, LearnDirect(recipe)); },
                                     Knows()};
        found->second = QuestBill::BillOf(quest, world, line);
        return found->second;
    }

    // How the bot learns a recipe without a quest; also: a specialisation it is taken to know (WPC43)
    [[nodiscard]] Learning LearnDirect(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        Learning learning;
        if (_known.count(recipe.spell))
        {
            learning.ok = learning.known = true;
            return learning;
        }
        if (!Learnable(recipe))
            return learning;
        std::uint32_t const base = std::max<std::uint32_t>(recipe.minRank, 1);
        if (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_LEARN ||
            (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_VALUE && !recipe.trainers && recipe.items.empty()))
        {
            learning.ok = true;
            learning.skill = base;
            return learning;
        }
        auto const offer = [&learning](std::uint32_t skill, std::uint32_t fee)
        {
            if (!learning.ok || std::tie(fee, skill) < std::tie(learning.fee, learning.skill))
            {
                learning.ok = learning.step = true;
                learning.skill = skill;
                learning.fee = fee;
            }
        };
        if (Trains(recipe, also))
            offer(std::max(base, recipe.trainerRank), recipe.trainerCopper);
        for (Recipes::RecipeSource const& source : recipe.items)
        {
            if (!MayUse(source, also))
                continue;
            std::uint32_t const itemSkill = ItemRecipeSkill(recipe, source.rank);
            if (_recipeItems.count(source.item))
                offer(itemSkill, 0);
            else if (CanBuyRecipe(source) && source.buyCopper)
                offer(itemSkill, source.buyCopper);
            else if (std::uint32_t const listed = AuctionRecipeCopper(source, also))
                offer(itemSkill, listed);
        }
        learning.value = learning.fee * static_cast<double>(_rates.factor);
        return learning;
    }

    // Every way to make the next skill-up from at with the tools got so far, in no particular order; max is the cap
    // its points stop at (0: none known, the full step)
    [[nodiscard]] std::vector<Option> Options(std::uint16_t skill, std::uint32_t at,
                                              Acquired const& acquired = Acquired{}, std::uint32_t max = 0) const
    {
        std::vector<Option> options;
        // the parts' prices with every maker the bot can learn, and with those it has: asked only where a part's recipe
        // has a fee to pay (CraftOption)
        struct Prices
        {
            std::optional<Materials::Bot> scratch;
            std::optional<Materials::Pricer> pricer;
            std::unordered_map<std::uint32_t, Materials::Cost> costs;
        };
        Prices learnable;
        Prices known;
        auto const costBy = [&](Prices& prices, Makers makers, std::uint32_t item) -> Materials::Cost const&
        {
            auto found = prices.costs.find(item);
            if (found == prices.costs.end())
            {
                if (!prices.pricer)
                    prices.pricer.emplace(_world.index, MaterialBotAt(skill, at, makers, prices.scratch));
                found = prices.costs.emplace(item, prices.pricer->UnitCost(item)).first;
            }
            return found->second;
        };
        auto const cost = [&](std::uint32_t item) -> Materials::Cost const&
        { return costBy(learnable, Makers::Learnable, item); };
        auto const ownCost = [&](std::uint32_t item) -> Materials::Cost const&
        { return costBy(known, Makers::Known, item); };
        if (auto const found = _recipesOf->find(skill); found != _recipesOf->end())
            for (std::size_t const position : found->second)
            {
                Option option;
                if (CraftOption(_world.index.Recipes()[position], at, cost, ownCost, acquired, Points(true, at, max),
                                option))
                    options.push_back(std::move(option));
            }
        GatherOptions(skill, at, Points(false, at, max), options);
        return options;
    }

    // The points a skill-up gives at a skill: the server's step of crafts or of gathering, at most to the cap (0: none)
    [[nodiscard]] std::uint32_t Points(bool craft, std::uint32_t at, std::uint32_t max) const
    {
        std::uint32_t const step = std::max<std::uint32_t>(_world.index.Rates().Step(craft), 1);
        return max > at ? std::min(step, max - at) : step;
    }

    // The cheapest way to make the next points; false when there is none
    [[nodiscard]] bool Best(std::uint16_t skill, std::uint32_t at, Option& best, Acquired const& acquired = Acquired{},
                            std::uint32_t max = 0) const
    {
        bool found = false;
        for (Option const& option : Options(skill, at, acquired, max))
            if (!found || Better(option, best))
            {
                best = option;
                found = true;
            }
        return found;
    }

    // The cheapest climb from one skill to another: ranks at the cap, recipes learned when first used
    [[nodiscard]] Stretch Climb(std::uint16_t skill, std::uint32_t from, std::uint32_t to) const
    {
        Climbing climb = StartClimb(skill, from, to);
        if (Beyond(from, to))
        {
            climb.stretch.reason = Reason::Bound;
            climb.stretch.blockedAt = from;
            return std::move(climb.stretch);
        }
        std::vector<Recipes::Rung> const ladder = _world.index.Ladder(skill);
        while (climb.at < to)
            if (!ClimbOn(climb, skill, ladder, to))
                break;
        return std::move(climb.stretch);
    }

    // anypath's rule for this skill: a test's fixture, or a profession session's climb (WPC29f, PathBot::climbs)
    [[nodiscard]] bool Climbs(std::uint16_t skill) const
    {
        return _bot.anyStretch || std::find(_bot.climbs.begin(), _bot.climbs.end(), skill) != _bot.climbs.end();
    }

    // What the stretch from one skill to another brings, weighted by the nearness of its end
    // The skill's reference (WPC.21, filled by the bridge); where nothing in the bot's situation asks for the skill,
    // the skill it holds (0 when not held): the next rank fades
    [[nodiscard]] std::uint32_t ReferenceOf(std::uint16_t skill) const
    {
        for (auto const& [id, reference] : _bot.references)
            if (id == skill && reference)
                return reference;
        for (SkillLevel const& level : _skills)
            if (level.skill == skill)
                return level.value;
        return 0;
    }

    // What a recipe the bot learns at a skill brings, by the parts of WR.5, over the price `less` and by `weight`;
    // also: a specialisation it is taken to know (WPC43)
    void AddRecipe(Brings& brings, Recipes::Recipe const& recipe, std::uint32_t at, double weight = 1.0,
                   std::uint32_t also = 0, double less = 0.0) const
    {
        double const use = UseWorth(recipe, also);
        bool const held = HeldRecipe(recipe, also);
        double const income = held || !(use > 0.0) ? IncomeWorth(recipe, at, also) : 0.0;
        double& part = held ? brings.recipesHeld : use > 0.0 ? brings.useSoon : brings.income;
        part += std::max(std::max(use, income) - less, 0.0) * weight;
    }

    // steps: the stretch's. A recipe a quest teaches counts only where one of them learns it, at its bill (WPC43), then
    // also one whose skill the bot has already reached (WPC50)
    [[nodiscard]] Brings BringsOf(std::uint16_t skill, std::uint32_t from, std::uint32_t to,
                                  std::vector<PathStep> const& steps) const
    {
        Brings brings;
        std::set<std::uint32_t> counted;
        std::set<std::uint32_t> taught;
        for (PathStep const& step : steps)
            if (step.quest)
                taught.insert(step.id);
        if (auto const found = _recipesOf->find(skill); found != _recipesOf->end())
            for (std::size_t const position : found->second)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                Learning const learning = LearnOf(recipe);
                bool const lesson = learning.quest && taught.count(Recipes::CastSpell(recipe.spell));
                if (!learning.ok || learning.known || learning.skill > to ||
                    (!lesson && (learning.quest || learning.skill <= from)))
                    continue;
                if (counted.insert(recipe.product ? recipe.product : recipe.spell).second)
                    AddRecipe(brings, recipe, std::max(learning.skill, from));
            }
        // a node kind or a creature level counts once, at the most one fetches in the zones the bot plays in, however
        // many of them it is found in (the WR10/WR11 review)
        std::map<std::uint32_t, double> kinds;
        if (auto const found = _nodesOf.find(skill); found != _nodesOf.end())
            for (NodeKind const& kind : found->second)
                if (Plays(kind.zone) && kind.reqSkill > from && kind.reqSkill <= to)
                    kinds[kind.entry] = std::max(kinds[kind.entry], kind.sellCopper);
        std::map<std::uint32_t, double> levels;
        if (skill == static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning))
            for (Skinnable const& creature : _world.skinnables)
            {
                std::uint32_t const need = SkinRequirement(creature.level);
                if (Plays(creature.zone) && need > from && need <= to)
                    levels[creature.level] =
                        std::max(levels[creature.level], static_cast<double>(creature.copperPerSkin));
            }
        for (auto const* counted : {&kinds, &levels})
            for (auto const& [id, copper] : *counted)
                brings.access += copper * _rates.factor * ACCESS_GATHERS;
        double const nearWeight = Nearness(to, ReferenceOf(skill));
        brings.useSoon *= nearWeight;
        brings.recipesHeld *= nearWeight;
        brings.access *= nearWeight;
        brings.income *= nearWeight;
        return brings;
    }

    // WPC43: what a specialisation of a skill brings by itself, each recipe by its own nearness: the recipes only a
    // specialist learns, over their price, and its extra items on what the bot makes: the casts they save on its own
    // stock, else what they fetch. Pieces for one slot do not add up: the bot wears one and makes one (Claim)
    [[nodiscard]] Brings SpecialisationBrings(Recipes::Specialisation const& specialisation) const
    {
        Brings brings;
        auto const found = _recipesOf->find(specialisation.skill);
        if (found == _recipesOf->end())
            return brings;
        std::uint32_t const spell = specialisation.spell;
        std::uint32_t const reference = ReferenceOf(specialisation.skill);
        std::set<std::uint32_t> counted;
        std::map<std::uint32_t, double> saved;                 // by the wants' group: its entries share one stock
        std::vector<std::pair<std::uint32_t, Brings>> pieces;  // the slots each opened piece takes, what it brings
        for (std::size_t const position : found->second)
        {
            Recipes::Recipe const& recipe = _world.index.Recipes()[position];
            Learning const now = LearnOf(recipe);
            Learning const learning = now.ok ? now : LearnDirect(recipe, spell);
            double const weight = learning.ok ? Nearness(learning.skill, reference) : 0.0;
            if (!(weight > 0.0))
                continue;
            std::uint32_t const at = std::max(learning.skill, SkillValue(recipe.skill));
            if (!now.ok)
            {
                if (!counted.insert(recipe.product ? recipe.product : recipe.spell).second)
                    continue;
                Brings opened;
                AddRecipe(opened, recipe, at, weight, spell, learning.value);
                if (std::uint32_t const slots = SlotsOf(recipe))
                    pieces.emplace_back(slots, opened);
                else
                    brings.Add(opened);
                continue;
            }
            double const plain = UnitsPerCast(recipe);
            double const more = UnitsPerCast(recipe, spell);
            if (!(more > plain))
                continue;
            bool own = false;
            for (ConsumableWant const& want : _consumables)
                if (want.item == recipe.product && want.wantedStock > want.held)
                {
                    own = true;
                    std::optional<CastCost> const cost = CastCostOf(recipe, at);
                    double const casts = (want.wantedStock - want.held) * (1.0 / plain - 1.0 / more);
                    double const worth = cost ? cost->value * casts * weight : 0.0;
                    if (want.group)
                        saved[want.group] = std::max(saved[want.group], worth);
                    else
                        brings.useSoon += worth;
                }
            if (!own)
                brings.income += (IncomeWorth(recipe, at, spell) - IncomeWorth(recipe, at)) * weight;
        }
        for (auto const& [group, worth] : saved)
            brings.useSoon += worth;
        // the piece that brings most takes its slots
        std::stable_sort(pieces.begin(), pieces.end(),
                         [](auto const& a, auto const& b) { return a.second.Total() > b.second.Total(); });
        std::uint32_t filled = 0;
        for (auto const& [slots, opened] : pieces)
            if (!(slots & filled))
            {
                filled |= slots;
                brings.Add(opened);
            }
        return brings;
    }

    // WPC43: the specialisations of a skill the bot can still take, each by its cheapest quest: not one it has, nor one
    // beside another of its set, nor one whose parent it lacks. One that brings nothing is priced no bill
    [[nodiscard]] std::map<std::uint32_t, Lesson> SpecialisationsOf(
        std::uint16_t skill, std::vector<SpecialisationNote>* notes = nullptr) const
    {
        std::map<std::uint32_t, Lesson> lessons;
        if (!_world.questWork)
            return lessons;
        std::function<bool(std::uint32_t)> const knows = Knows();
        for (Recipes::Specialisation const& specialisation : _world.index.Specialisations())
        {
            if (specialisation.skill != skill || !Recipes::OpenTo(specialisation, knows) ||
                !MayLearn(specialisation.spell))
                continue;
            std::vector<std::size_t> const& teaching = _world.index.QuestsTeaching(specialisation.spell);
            Brings const brings = teaching.empty() ? Brings{} : SpecialisationBrings(specialisation);
            if (!(brings.Total() > 0.0))
            {
                if (notes)
                    notes->push_back({specialisation.spell, 0, teaching.empty() ? "no_quest" : "no_worth"});
                continue;
            }
            for (std::size_t const at : teaching)
            {
                std::uint32_t const quest = _world.index.Quests()[at].quest;
                QuestBill::Bill const& bill = BillOf(quest, skill);
                if (notes)
                    notes->push_back(
                        {specialisation.spell, quest, QuestBill::WhyWord(bill.why), bill.at, bill.value, brings});
                if (!bill.Open())
                    continue;
                auto const [lesson, added] = lessons.try_emplace(specialisation.spell);
                if (added || bill.value < lesson->second.value)
                    lesson->second = {specialisation.spell, quest,        bill.skill, CopperUp(bill.copper),
                                      bill.value,           bill.minutes, brings};
            }
        }
        return lessons;
    }

    // WPC43: the lesson of a milestone recipe a quest teaches
    [[nodiscard]] std::optional<Lesson> LessonOf(std::uint32_t spell, std::uint32_t reference) const
    {
        Recipes::Recipe const* const recipe = _world.index.RecipeOf(spell);
        Learning const learning = recipe ? LearnOf(*recipe) : Learning{};
        if (!learning.quest)
            return std::nullopt;
        Lesson lesson{Recipes::CastSpell(spell),
                      learning.quest,
                      learning.skill,
                      learning.fee,
                      learning.value,
                      learning.minutes,
                      {}};
        AddRecipe(lesson.brings, *recipe, std::max(learning.skill, SkillValue(recipe->skill)),
                  Nearness(learning.skill, reference));
        return lesson;
    }

    // The milestones above a skill, lowest first: skill -> (kind, id). A recipe a quest teaches is one of its own
    // beside another at its skill, so neither hides the other (WPC43); one whose skill is reached stands at the skill
    // held, unless the bot makes its product already (WPC50: a quest is no need, so nothing else would ever offer it)
    [[nodiscard]] std::vector<std::tuple<std::uint32_t, Milestone, std::uint32_t>> Milestones(std::uint16_t skill,
                                                                                              std::uint32_t from) const
    {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::pair<Milestone, std::uint32_t>> at;
        auto const offer =
            [&at, from](std::uint32_t skillAt, Milestone kind, std::uint32_t id, std::uint32_t taught = 0)
        {
            if (skillAt < from || (skillAt == from && !taught))
                return;
            auto const [found, added] = at.try_emplace({skillAt, taught}, kind, id);
            if (!added)
                found->second = std::min(found->second, std::make_pair(kind, id));
        };
        if (auto const found = _recipesOf->find(skill); found != _recipesOf->end())
            for (std::size_t const position : found->second)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                Learning const learning = LearnOf(recipe);
                if (!learning.ok || learning.known ||
                    (learning.skill <= from && (!learning.quest || (recipe.product && KnownMaker(recipe.product)))))
                    continue;
                std::uint32_t const taught = learning.quest ? recipe.spell : 0;
                std::uint32_t const to = std::max(learning.skill, from);
                if (HeldRecipe(recipe))
                    offer(to, Milestone::HeldRecipe, recipe.spell, taught);
                else if ((Climbs(skill) && !taught) || UseWorth(recipe) > 0.0 || IncomeWorth(recipe, to) > 0.0)
                    offer(to, Milestone::Recipe, recipe.spell, taught);
            }
        if (auto const found = _nodesOf.find(skill); found != _nodesOf.end())
            for (NodeKind const& kind : found->second)
                if (Plays(kind.zone))
                    offer(kind.reqSkill, Milestone::Node, kind.entry);
        if (skill == static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning))
            for (Skinnable const& creature : _world.skinnables)
                if (Plays(creature.zone))
                    offer(SkinRequirement(creature.level), Milestone::Skinnable, creature.level);
        std::vector<std::tuple<std::uint32_t, Milestone, std::uint32_t>> milestones;
        std::size_t skills = 0;
        for (auto const& [key, what] : at)
        {
            // those at the skill held take no climb and no other's place
            if (key.first > from && (milestones.empty() || std::get<0>(milestones.back()) != key.first) &&
                ++skills > MAX_STRETCHES)
                break;
            milestones.emplace_back(key.first, what.first, what.second);
        }
        return milestones;
    }

    // The stretches of every profession weighed, the one taken and what follows from it
    [[nodiscard]] Path Weigh() const
    {
        Path path;
        WeighStretches(path, nullptr);
        return Settle(std::move(path));
    }

    // Only the stretches of the listed skills, weighed as Weigh does over the bot's full skill set (the materials and
    // the claims read it): nothing chosen, no needs, wants or queue (logic cost LG21). A stretch of one skill reads
    // no other skill's stretch, so each is the stretch Weigh gives, bar a Chosen reason, which reads as Open
    [[nodiscard]] Path WeighOnly(std::vector<std::uint16_t> const& skills) const
    {
        Path path;
        WeighStretches(path, &skills);
        return path;
    }

    // The stretches of every skill held (or of the listed ones) into the path's weighed list
    void WeighStretches(Path& path, std::vector<std::uint16_t> const* only) const
    {
        for (SkillLevel const& level : _skills)
        {
            if (!level.value || (only && std::find(only->begin(), only->end(), level.skill) == only->end()))
                continue;
            std::vector<std::tuple<std::uint32_t, Milestone, std::uint32_t>> milestones =
                Milestones(level.skill, level.value);
            std::map<std::uint32_t, Lesson> const specialisations =
                SpecialisationsOf(level.skill, &path.specialisations);
            for (auto const& [spell, lesson] : specialisations)
                milestones.emplace_back(std::max(lesson.skill, level.value), Milestone::Specialisation, spell);
            std::stable_sort(milestones.begin(), milestones.end(),
                             [](auto const& a, auto const& b) { return std::get<0>(a) < std::get<0>(b); });
            std::uint32_t const reference = ReferenceOf(level.skill);
            std::vector<Stretch> climbs = ClimbMilestones(level.skill, level.value, milestones);
            for (std::size_t index = 0; index < milestones.size(); ++index)
            {
                auto const& [to, kind, id] = milestones[index];
                Stretch stretch = std::move(climbs[index]);
                stretch.milestone = kind;
                stretch.milestoneId = id;
                stretch.nearness = Nearness(to, reference);
                std::optional<Lesson> lesson;
                if (kind == Milestone::Specialisation)
                    lesson = specialisations.at(id);
                else if (kind == Milestone::Recipe || kind == Milestone::HeldRecipe)
                    lesson = LessonOf(id, reference);
                if (lesson && stretch.reason == Reason::Open)
                    Learn(stretch, *lesson);
                stretch.brings = BringsOf(level.skill, level.value, to, stretch.steps);
                if (kind == Milestone::Specialisation)
                    stretch.brings.Add(lesson->brings);
                // a blocked climb's cost stops where it stops: it has no net worth
                if (stretch.reason == Reason::Open)
                {
                    stretch.netWorth = Climbs(level.skill) && !lesson
                                           ? static_cast<double>(stretch.to - stretch.from) *
                                                 std::max(static_cast<double>(_rates.minuteValue), 1.0)
                                           : stretch.brings.Total() - stretch.cost.Total();
                    // a quest is no better for the climb to it, which pays without it
                    if (lesson)
                        stretch.netWorth = std::min(stretch.netWorth, lesson->brings.Total() - lesson->value);
                    stretch.perMinute = stretch.netWorth / std::max(stretch.minutes, MIN_MINUTES);
                }
                if (stretch.reason == Reason::Open && lesson && !(stretch.netWorth > 0.0))
                    stretch.reason = Reason::NotWorthIt;
                if (stretch.reason == Reason::Open && Spends(stretch) > static_cast<double>(_bot.money))
                    stretch.reason = Reason::GoldShort;
                if (stretch.reason == Reason::Open && !(stretch.netWorth > 0.0))
                    stretch.reason = Reason::NotWorthIt;
                path.weighed.push_back(std::move(stretch));
            }
        }
    }

    // The full prices of what a stretch buys: recipes, ranks and the tools a vendor sells; first: only what it buys
    // before its first cast
    [[nodiscard]] static double Purchases(Stretch const& stretch, bool first = false)
    {
        double copper = 0.0;
        for (PathStep const& step : stretch.steps)
            if (IsPurchase(step))
                copper += step.copper;
            else if (first)
                break;
        return copper;
    }

    [[nodiscard]] static bool IsPurchase(PathStep const& step)
    {
        return step.kind == StepKind::Learn || step.kind == StepKind::Rank ||
               (step.kind == StepKind::Tool && !(step.casts > 0.0));
    }

    // The copper a stretch takes from the bot: its cost counts a recipe's price by the points it serves, but what it
    // buys before its first cast is paid in full while nothing is sold yet (WPC50)
    [[nodiscard]] static double Spends(Stretch const& stretch)
    {
        return std::max(stretch.copper, Purchases(stretch, true));
    }

    // The stretches weighed: the one taken, its needs and what follows from it
    [[nodiscard]] Path Settle(Path path) const
    {
        for (std::size_t at = 0; at < path.weighed.size(); ++at)
        {
            Stretch const& stretch = path.weighed[at];
            if (stretch.reason != Reason::Open || !stretch.Climbs())
                continue;
            if (path.chosen == NONE || stretch.perMinute > path.weighed[path.chosen].perMinute)
                path.chosen = static_cast<int>(at);
        }
        ChooseQuest(path);
        // Supply before skill (WR15, PLAN 3.11): the uses are claimed with no chosen stretch too
        if (path.chosen == NONE)
        {
            path.reason = Reason::NoStretch;
            for (Stretch const& stretch : path.weighed)
                if (stretch.Climbs() && (path.reason == Reason::NoStretch || stretch.reason == Reason::NotWorthIt))
                    path.reason = stretch.reason;
            NeedQuestRecipe(path);
            Claims const claims = Claim(path);
            TakeClaims(path, claims);
            NeedWorthwhile(path);
            NoteMissed(path);
            return path;
        }
        Stretch& taken = path.weighed[path.chosen];
        taken.reason = Reason::Chosen;
        path.reason = Reason::Chosen;
        // the needs: recipes and ranks, and the tools a vendor sells (a made tool is a cast, its inputs are wants); a
        // recipe priced at a recipe item names that item (WR14b: the shop buys a vendor's; EC20: the auction visit one
        // only the house lists)
        std::set<std::uint32_t> cast;
        for (PathStep const& step : taken.steps)
            if (step.kind == StepKind::Craft)
                cast.insert(Recipes::CastSpell(step.id));
        for (PathStep const& step : taken.steps)
            if (IsPurchase(step))
            {
                // a part's recipe may be another profession's (WPC50: the smith's smelt)
                std::uint16_t skill = taken.skill;
                if (step.kind == StepKind::Learn && !RecipeOf(skill, step.id))
                    if (Recipes::Recipe const* const recipe = _world.index.RecipeOf(step.id))
                        skill = recipe->skill;
                path.needs.push_back({step.kind, step.id, static_cast<std::uint32_t>(step.copper),
                                      step.kind == StepKind::Learn ? BoughtRecipeItem(skill, step) : 0u, skill,
                                      step.quest,
                                      step.kind != StepKind::Learn || cast.count(step.id) ? NeedCause::Climb
                                      : step.quest                                        ? NeedCause::Worth
                                                                                          : NeedCause::Part});
            }
        NeedQuestRecipe(path);
        Claims const claims = Claim(path);
        TakeClaims(path, claims);
        NeedWorthwhile(path);
        NoteMissed(path);
        return path;
    }

    // WPC7e: at most one quest for the path to work on: that of the chosen stretch, else that of the open stretch worth
    // the most. The one the plan before chose stays while a stretch that learns by it is worth more than nothing (also
    // one short of gold: its hand-ins cost the gold) and the other is not worth KEPT_QUEST_SHARE of it
    void ChooseQuest(Path& path) const
    {
        struct Worth
        {
            double value{0.0};
            std::uint16_t skill{0};
        };
        std::map<std::uint32_t, Worth> worths;
        auto const firstQuest = [](Stretch const& stretch) -> std::uint32_t
        {
            for (PathStep const& step : stretch.steps)
                if (step.quest)
                    return step.quest;
            return 0;
        };
        std::uint32_t take = path.chosen == NONE ? 0 : firstQuest(path.weighed[path.chosen]);
        bool const chosen = take != 0;
        double best = 0.0;
        for (Stretch const& stretch : path.weighed)
        {
            if ((stretch.reason != Reason::Open && stretch.reason != Reason::GoldShort) || !(stretch.netWorth > 0.0))
                continue;
            for (PathStep const& step : stretch.steps)
                if (step.quest)
                    if (Worth& worth = worths[step.quest]; stretch.netWorth > worth.value)
                        worth = {stretch.netWorth, stretch.skill};
            if (std::uint32_t const quest = firstQuest(stretch);
                !chosen && quest && stretch.reason == Reason::Open && stretch.netWorth > best)
            {
                take = quest;
                best = stretch.netWorth;
            }
        }
        if (auto const kept = worths.find(_bot.keptQuest);
            kept != worths.end() && (!worths.count(take) || worths[take].value < KEPT_QUEST_SHARE * kept->second.value))
            take = kept->first;
        auto const taken = worths.find(take);
        if (taken == worths.end())
            return;
        QuestBill::Bill const& bill = BillOf(take, taken->second.skill);
        if (!bill.Open())
            return;
        PathQuest& quest = path.quest;
        quest.id = take;
        quest.skill = taken->second.skill;
        quest.worth = taken->second.value;
        quest.copper = bill.copper;
        quest.minutes = quest.worth / std::max(static_cast<double>(_rates.minuteValue), 1.0);
        quest.first = bill.first;
        quest.firstId = bill.firstId;
        quest.quests = bill.quests;
        for (QuestBill::Lack const& lack : bill.lacks)
            quest.lacking.push_back({lack.item, lack.units});
        quest.ready = bill.first == QuestBill::First::Quest && BagsHold(bill.firstId);
    }

    // WPC43: the recipe the chosen quest's bill starts with is one to buy at its own price, as soon as the bot has the
    // skill for it. It names no quest: a trainer or a shop has it
    void NeedQuestRecipe(Path& path) const
    {
        if (path.quest.id && path.quest.first == QuestBill::First::Learn)
            NeedRecipe(path, path.quest.firstId, NeedCause::Part);
    }

    // A recipe to buy now at its own price, once, where the bot has the skill and the gold for it
    void NeedRecipe(Path& path, std::uint32_t spell, NeedCause cause) const
    {
        Recipes::Recipe const* const recipe = _world.index.RecipeOf(spell);
        Learning const learning = recipe ? LearnDirect(*recipe) : Learning{};
        if (!learning.step || SkillValue(recipe->skill) < learning.skill || learning.fee > _bot.money ||
            std::any_of(path.needs.begin(), path.needs.end(), [recipe](Purchase const& need)
                        { return need.kind == StepKind::Learn && !need.quest && need.spell == recipe->spell; }))
            return;
        PathStep step;
        step.kind = StepKind::Learn;
        step.id = recipe->spell;
        step.copper = learning.fee;
        path.needs.push_back({StepKind::Learn, recipe->spell, learning.fee, BoughtRecipeItem(recipe->skill, step),
                              recipe->skill, 0, cause});
    }

    // WPC50: a recipe the bot can learn now, for what its own products bring
    struct Worthwhile
    {
        Recipes::Recipe const* recipe{nullptr};
        double net{0.0};     // value units, over materials and fees
        double copper{0.0};  // its fee and those of the parts' recipes
        bool income{false};  // it is worth it by what its products fetch, not by a use
        std::uint32_t slots{0};
        std::uint32_t group{0};
    };

    // WPC50: the recipes the bot has the skill for and buys for their own worth, the best net worth first, from the
    // money the other needs and the chosen stretch leave: one per product, per slot of gear and per group of
    // consumables (they share a stock), none whose product the bot makes already, and one a profession for income: a
    // young market's guesses do not empty the purse. The path no longer climbs for them, so nothing else would buy them
    void NeedWorthwhile(Path& path) const
    {
        if (_world.worth == WorthWay::Never)
            return;
        double left = static_cast<double>(_bot.money);
        for (Purchase const& need : path.needs)
            left -= need.copper;
        if (path.chosen != NONE)
            left -= std::max(path.weighed[path.chosen].copper - Purchases(path.weighed[path.chosen]), 0.0);
        std::set<std::uint32_t> spells;
        std::set<std::uint32_t> products;
        std::set<std::uint32_t> groups;
        std::set<std::uint16_t> sellers;
        std::uint32_t filled = 0;
        auto const take = [&](Recipes::Recipe const& recipe)
        {
            spells.insert(Recipes::CastSpell(recipe.spell));
            if (recipe.product)
                products.insert(recipe.product);
            filled |= SlotsOf(recipe);
            if (std::uint32_t const group = GroupOf(recipe))
                groups.insert(group);
        };
        for (Purchase const& need : path.needs)
            if (Recipes::Recipe const* const recipe =
                    need.kind == StepKind::Learn ? _world.index.RecipeOf(need.spell) : nullptr)
                take(*recipe);
        for (UseWant const& want : _uses)
            if (want.item && _held.count(want.item))
                filled |= want.slots;
        std::vector<Worthwhile> const made = MadeAlready();
        std::vector<Worthwhile> open;
        for (SkillLevel const& level : _skills)
        {
            auto const found = level.value ? _recipesOf->find(level.skill) : _recipesOf->end();
            if (found == _recipesOf->end())
                continue;
            for (std::size_t const position : found->second)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                Learning const direct = DirectOf(recipe);
                if (!direct.step || direct.skill > level.value || LearnOf(recipe).quest ||
                    (recipe.product && KnownMaker(recipe.product)))
                    continue;
                if (Worthwhile const one = WorthOf(recipe, direct, level.value, made, spells); one.net > 0.0)
                    open.push_back(one);
            }
        }
        std::sort(open.begin(), open.end(), [](Worthwhile const& a, Worthwhile const& b)
                  { return a.net != b.net ? a.net > b.net : a.recipe->spell < b.recipe->spell; });
        for (Worthwhile const& one : open)
        {
            if (one.copper > left || spells.count(Recipes::CastSpell(one.recipe->spell)) ||
                (one.recipe->product && products.count(one.recipe->product)) || (one.slots & filled) ||
                groups.count(one.group) || (one.income && !sellers.insert(one.recipe->skill).second))
                continue;
            take(*one.recipe);
            left -= one.copper;
            NeedRecipe(path, Recipes::CastSpell(one.recipe->spell), NeedCause::Worth);
        }
    }

    // WPC3: the recipes of the held professions that only a standing or tokens keep from the bot: none that a trainer,
    // a quest, a held item, another vendor or the house teaches it, its skill and specialisation reached. A token
    // vendor has no side in the index, so tokens are told to both sides
    void NoteMissed(Path& path) const
    {
        path.wantedStandings.clear();
        path.wantedTokens.clear();
        std::vector<Worthwhile> const made = MadeAlready();
        for (SkillLevel const& level : _skills)
        {
            auto const found = level.value ? _recipesOf->find(level.skill) : _recipesOf->end();
            if (found == _recipesOf->end())
                continue;
            for (std::size_t const position : found->second)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                if (recipe.items.empty() || !Learnable(recipe) || DirectOf(recipe).ok || LearnOf(recipe).quest ||
                    (recipe.product && KnownMaker(recipe.product)))
                    continue;
                Recipes::RecipeSource const* standing = nullptr;
                Recipes::RecipeSource const* tokens = nullptr;
                for (Recipes::RecipeSource const& source : recipe.items)
                {
                    if ((source.ability && !Knows()(source.ability)) ||
                        ItemRecipeSkill(recipe, source.rank) > level.value)
                        continue;
                    if (source.goldVendors && (source.goldSides & _bot.side) && source.buyCopper &&
                        !Recipes::HoldsStanding(source, RankOf()))
                    {
                        if (!standing || source.standingRank < standing->standingRank)
                            standing = &source;
                    }
                    else if (!source.goldVendors && source.tokenVendors)
                        tokens = &source;
                }
                Recipes::RecipeSource const* const source = standing ? standing : tokens;
                if (!source)
                    continue;
                Learning learning;
                learning.fee = standing ? source->buyCopper : 0;
                double const worth = WorthOf(recipe, learning, level.value, made, {}).net;
                if (!(worth > 0.0))
                    continue;
                (standing ? path.wantedStandings : path.wantedTokens)
                    .push_back({source->standingFaction, source->standingRank, recipe.spell, source->item, worth});
            }
        }
        KeepBest(path.wantedStandings, true);
        KeepBest(path.wantedTokens, false);
    }

    // WPC3: the MISSED_MAX worth most, the best first; perFaction: each faction's best alone
    static void KeepBest(std::vector<MissedRecipe>& missed, bool perFaction)
    {
        std::sort(missed.begin(), missed.end(), [](MissedRecipe const& a, MissedRecipe const& b)
                  { return a.worth != b.worth ? a.worth > b.worth : a.spell < b.spell; });
        std::set<std::uint32_t> factions;
        if (perFaction)
            missed.erase(std::remove_if(missed.begin(), missed.end(), [&factions](MissedRecipe const& one)
                                        { return !factions.insert(one.faction).second; }),
                         missed.end());
        if (missed.size() > MISSED_MAX)
            missed.resize(MISSED_MAX);
    }

    // What a recipe learned now brings over its materials, its fee and its parts' recipes not yet in `bought`; over
    // what the best known recipe for its slots or its group brings already. A piece to wear has its parts by recipes
    // the bot can learn too, which its claim then learns (Claims::useLearns); anything else only by those it has
    [[nodiscard]] Worthwhile WorthOf(Recipes::Recipe const& recipe, Learning const& direct, std::uint32_t at,
                                     std::vector<Worthwhile> const& made, std::set<std::uint32_t> const& bought) const
    {
        Worthwhile best;
        double const use = UseWorth(recipe);
        if (!(use > 0.0) && !(recipe.product && (Sell(recipe.product) > 0.0 || !_world.market.Empty())))
            return best;
        if (!ToolsInReach(recipe))
            return best;
        Worthwhile one{&recipe, 0.0, 0.0, false, SlotsOf(recipe), GroupOf(recipe)};
        double already = 0.0;
        for (Worthwhile const& other : made)
            if ((one.slots & other.slots) || (one.group && one.group == other.group))
                already = std::max(already, other.net);
        auto const weigh = [&](Makers makers)
        {
            std::optional<CastCost> const cost = CastCostOf(recipe, at, makers);
            if (!cost)
                return;
            one.copper = direct.fee;
            for (Recipes::Recipe const* const part : cost->learns)
                if (!bought.count(Recipes::CastSpell(part->spell)))
                    one.copper += DirectOf(*part).fee;
            double const fees = _world.worth == WorthWay::Gross ? 0.0 : one.copper * _rates.factor;
            one.income = false;
            one.net = use > 0.0 ? use - cost->value * UseCasts(recipe) - already - fees : 0.0;
            if (!(one.net > 0.0) && makers == Makers::Known)
            {
                one.income = true;
                one.net = IncomeOf(recipe, *cost) - fees;
            }
            if (one.net > best.net)
                best = one;
        };
        weigh(Makers::Known);
        if (UsedOnce(recipe))
            weigh(Makers::Learnable);
        return best;
    }

    // What the bot's known recipes for its slots of gear and its groups of consumables bring over their materials
    [[nodiscard]] std::vector<Worthwhile> MadeAlready() const
    {
        std::vector<Worthwhile> made;
        auto const add = [&](std::uint32_t item)
        {
            Recipes::Recipe const* const recipe = item ? KnownMaker(item) : nullptr;
            std::optional<CastCost> const cost =
                recipe ? CastCostOf(*recipe, SkillValue(recipe->skill), Makers::Known) : std::nullopt;
            if (cost)
                made.push_back({recipe, UseWorth(*recipe) - cost->value * UseCasts(*recipe), 0.0, false,
                                SlotsOf(*recipe), GroupOf(*recipe)});
        };
        for (UseWant const& want : _uses)
            if (want.slots)
                add(want.item);
        for (ConsumableWant const& want : _consumables)
            if (want.group)
                add(want.item);
        return made;
    }

    // The bags hold all a quest asks for, none of it in the bank
    [[nodiscard]] bool BagsHold(std::uint32_t quest) const
    {
        std::map<std::uint32_t, std::uint32_t> asked;
        if (Recipes::QuestSource const* const row = _world.index.QuestOf(quest))
            for (Recipes::QuestAsk const& ask : row->asks)
                if (!ask.given)
                    asked[ask.item] += ask.count;
        for (Recipes::ItemCount const& item : _bot.banked)
            if (auto const found = asked.find(item.item); found != asked.end())
                found->second += item.count;
        return std::all_of(asked.begin(), asked.end(),
                           [this](auto const& ask)
                           {
                               auto const held = _held.find(ask.first);
                               return held != _held.end() && held->second >= ask.second;
                           });
    }

    // The claims' queue, wants and materials into the path, and what its uses bring; then the crafts for sale, the
    // last claim (WA7b, professions WR.6): on the units held beyond what the path uses over its whole stretch and
    // beyond what the queue's crafts take
    void TakeClaims(Path& path, Claims const& claims) const
    {
        for (std::uint32_t const spell : claims.useLearns)
            NeedRecipe(path, spell, NeedCause::Part);
        path.queue = claims.queue;
        std::vector<Material> materials;
        std::map<std::uint32_t, std::uint32_t> forQuest = claims.questHeld;
        path.wants = Wants(path, claims, &materials, &forQuest);
        path.quest.claimed.clear();
        for (auto const& [item, units] : forQuest)
            path.quest.claimed.push_back({item, units});
        path.materials = std::move(materials);
        path.useWorth = claims.useWorth;
        path.foodUnits = claims.foodUnits;
        path.perks = claims.perks;
        path.saleSkips.clear();
        if (_world.market.Empty())
        {
            path.saleSkips.push_back({0, "no_market"});
            return;
        }
        std::map<std::uint32_t, std::uint32_t> spare;
        for (auto const& [item, held] : _held)
        {
            Material const* material = MaterialOf(path, item);
            auto const reserved = claims.reserved.find(item);
            auto const forUse = claims.keptForUse.find(item);
            std::uint32_t const kept =
                std::max(material ? material->used : 0u, reserved == claims.reserved.end() ? 0u : reserved->second) +
                (forUse == claims.keptForUse.end() ? 0u : forUse->second);
            if (held > kept)
                spare[item] = held - kept;
        }
        for (Craft const& craft : SaleCrafts(path, spare, &path.saleSkips))
            path.queue.push_back(craft);
        QueueResearch(path, spare);
        QueueBooks(path);
    }

    // The chosen stretch's wants: what its casts and made tools use beyond what the uses leave, expanded through the
    // bot's own crafts and its prospecting and milling into the materials it gets (PLAN 3.8, Dependencies): the ore,
    // not the bars it smelts. materials (WR12): every material the path uses, by item, the uses' claims included.
    // forQuest (WPC7e): the units wanted for the chosen quest's hand-ins are added to it
    [[nodiscard]] std::vector<Want> Wants(Path const& path, Claims const& claims,
                                          std::vector<Material>* materials = nullptr,
                                          std::map<std::uint32_t, std::uint32_t>* forQuest = nullptr) const
    {
        std::vector<Want> wants;
        std::map<std::uint32_t, Material> used;
        for (auto const& [item, held] : _held)
        {
            auto const after = claims.afterUses.find(item);
            auto const forUse = claims.keptForUse.find(item);
            std::uint32_t const left = (after == claims.afterUses.end() ? 0 : after->second) +
                                       (forUse == claims.keptForUse.end() ? 0 : forUse->second);
            if (held > left)
                Record(used, item, held - left, 0, 0, 0);
        }
        // A material the auction sells cheapest is priced again without the auction (WA7b: its buy line's ceiling);
        // without a market none is, and no second pricer is made. only: those items alone
        auto const price = [&](Materials::Pricer const& pricer, Materials::Bot const& bot, bool wantedOnly,
                               std::set<std::uint32_t> const* only = nullptr)
        {
            Materials::Bot alone;
            std::optional<Materials::Pricer> other;
            for (auto& [item, material] : used)
            {
                if ((wantedOnly && !material.wanted) || (only && !only->count(item)))
                    continue;
                Materials::Cost const unit = HeldCost(pricer, item);
                material.copperEach = CopperOf(unit.value);
                material.paidCopperEach = static_cast<std::uint32_t>(
                    std::min(std::ceil(std::max(unit.copperPaid, 0.0)), static_cast<double>(UINT32_MAX)));
                material.source = static_cast<std::uint8_t>(unit.kind);
                material.via = unit.via;
                if (unit.kind != Materials::Kind::Auction)
                    continue;
                if (!other)
                {
                    alone = bot;
                    alone.auctionCopper = {};
                    other.emplace(_world.index, alone);
                }
                Materials::Cost const otherUnit = other->UnitCost(item);
                material.otherCopperEach = otherUnit.Blocked() ? 0 : CopperOf(otherUnit.value);
            }
        };
        // The reagents the bags lack for an upgrade of the bot's own craft (a perk, WI22e; a piece of gear, EC55a),
        // expanded like the stretch's into what the bot gets and materials of the path as they are, so the bot buys,
        // gathers and keeps them; from what the stretch leaves of the bags
        std::map<std::uint32_t, std::uint32_t> left = claims.afterUses;
        auto const wantFor = [&](Materials::Pricer const& pricer, std::map<std::uint32_t, std::uint32_t> const& lacking,
                                 std::map<std::uint32_t, Material>& record)
        {
            std::map<std::uint32_t, std::uint64_t> wanted;
            for (auto const& [item, units] : lacking)
                Net(pricer, item, units, Materials::MAX_DEPTH, left, wanted, {&record, 0, 0});
            for (auto const& [item, count] : wanted)
            {
                std::uint32_t const units = static_cast<std::uint32_t>(std::min<std::uint64_t>(count, UINT32_MAX));
                auto const same = std::find_if(wants.begin(), wants.end(),
                                               [item = item](Want const& want) { return want.item == item; });
                if (same == wants.end())
                    wants.push_back({item, units, HeldCost(pricer, item).value});
                else
                    same->count = static_cast<std::uint32_t>(
                        std::min<std::uint64_t>(static_cast<std::uint64_t>(same->count) + units, UINT32_MAX));
            }
        };
        auto const useWants = [&](Materials::Pricer const& pricer) { wantFor(pricer, claims.useWanted, used); };
        bool const usesWant = !claims.useWanted.empty();
        // WPC7e: the chosen quest's, by the bill's own prices (only recipes the bot knows make anything), so a hand-in
        // counted at the auction is bought there
        std::set<std::uint32_t> questItems;
        auto const questWants = [&]()
        {
            for (auto const& [item, units] : claims.questHeld)
                questItems.insert(item);
            std::map<std::uint32_t, Material> record;
            if (!claims.questWanted.empty())
                wantFor(*_billPricer, claims.questWanted, record);
            for (auto const& [item, material] : record)
            {
                questItems.insert(item);
                Record(used, item, material.used, material.wanted, 0, 0);
                if (forQuest)
                    (*forQuest)[item] += material.used;
            }
        };
        if (path.chosen != NONE && path.chosen < static_cast<int>(path.weighed.size()))
        {
            Stretch const& taken = path.weighed[path.chosen];
            std::set<std::uint32_t> learning = claims.useLearns;
            std::map<std::uint32_t, std::uint64_t> totals;
            std::map<std::uint32_t, std::uint32_t> firstSkill;  // the skill of the first step that uses an item
            StretchTotals(taken, learning, totals, firstSkill);
            Materials::Bot const bot = MaterialBotOf(taken.skill, taken.from, learning);
            Materials::Pricer const pricer(_world.index, bot);
            std::map<std::uint32_t, std::uint64_t> wanted;
            for (auto const& [item, total] : totals)
            {
                std::uint32_t const due = firstSkill[item] > taken.from ? firstSkill[item] : 0;
                Net(pricer, item, total, Materials::MAX_DEPTH, left, wanted,
                    {&used, ClampSkill(taken.skill), ClampSkill(due)});
            }
            for (auto const& [item, count] : wanted)
                wants.push_back({item, static_cast<std::uint32_t>(std::min<std::uint64_t>(count, UINT32_MAX)),
                                 HeldCost(pricer, item).value});
            // WPC31: what the other held professions keep, due now (no want: they keep held units only)
            for (auto const& [item, kept] : claims.keptForOthers)
                Record(used, item, kept.units, 0, kept.skill, 0);
            if (usesWant)
            {
                Materials::Bot const ownBot = MaterialBotOf(0, 0, learning);
                useWants(Materials::Pricer(_world.index, ownBot));
            }
            questWants();
            price(pricer, bot, false);
        }
        else if (usesWant)
        {
            Materials::Bot const bot = MaterialBotOf(0, 0, claims.useLearns);
            Materials::Pricer const pricer(_world.index, bot);
            useWants(pricer);
            questWants();
            price(pricer, bot, true);
        }
        else
            questWants();
        if (!questItems.empty())
            price(*_billPricer, *_billBot, false, &questItems);
        if (materials)
            for (auto const& [item, material] : used)
                materials->push_back(material);
        return wants;
    }

    // A stretch's reagent units over its steps (a made tool counts one), the recipes it learns and the skill of the
    // first step that uses each item
    void StretchTotals(Stretch const& taken, std::set<std::uint32_t>& learning,
                       std::map<std::uint32_t, std::uint64_t>& totals,
                       std::map<std::uint32_t, std::uint32_t>& firstSkill) const
    {
        auto const first = [&firstSkill](std::uint32_t item, std::uint32_t skill)
        {
            auto const [at, added] = firstSkill.emplace(item, skill);
            if (!added)
                at->second = std::min(at->second, skill);
        };
        for (PathStep const& step : taken.steps)
        {
            if (step.kind == StepKind::Learn)
                learning.insert(step.id);
            if (step.kind == StepKind::Tool && step.casts > 0.0)
            {
                totals[step.id] += 1;
                first(step.id, step.from);
            }
            if (Recipes::Recipe const* recipe = step.kind == StepKind::Craft ? RecipeOf(taken.skill, step.id) : nullptr)
                for (Recipes::ItemCount const& reagent : recipe->reagents)
                {
                    totals[reagent.item] += static_cast<std::uint64_t>(std::ceil(step.casts)) * reagent.count;
                    first(reagent.item, step.from);
                }
        }
    }

    // The held units left once the chosen stretch has netted its whole stretch from them, as Wants nets (WPC31: a
    // shared material goes to the chosen stretch first, beyond the casts the bags allow now)
    [[nodiscard]] std::map<std::uint32_t, std::uint32_t> AfterChosen(Path const& path, Claims const& claims) const
    {
        std::map<std::uint32_t, std::uint32_t> left = claims.afterUses;
        Stretch const& taken = path.weighed[path.chosen];
        std::set<std::uint32_t> learning = claims.useLearns;
        std::map<std::uint32_t, std::uint64_t> totals;
        std::map<std::uint32_t, std::uint32_t> firstSkill;
        StretchTotals(taken, learning, totals, firstSkill);
        Materials::Bot const bot = MaterialBotOf(taken.skill, taken.from, learning);
        Materials::Pricer const pricer(_world.index, bot);
        std::map<std::uint32_t, std::uint64_t> wanted;
        for (auto const& [item, total] : totals)
            Net(pricer, item, total, Materials::MAX_DEPTH, left, wanted);
        return left;
    }

    // The units of an item the other professions keep at most (WPC31): OTHER_KEPT_STACKS stacks, an unknown stack
    // taken as one unit
    [[nodiscard]] std::uint32_t OthersBound(std::uint32_t item) const
    {
        Recipes::ItemFact const* fact = _world.index.Item(item);
        return OTHER_KEPT_STACKS * std::max<std::uint32_t>(fact ? fact->stack : 0, 1);
    }

    static std::uint16_t ClampSkill(std::uint32_t skill)
    {
        return static_cast<std::uint16_t>(std::min<std::uint32_t>(skill, UINT16_MAX));
    }

    // Adds units of an item to the path's materials; the earliest due skill wins
    static void Record(std::map<std::uint32_t, Material>& used, std::uint32_t item, std::uint64_t units,
                       std::uint64_t wanted, std::uint16_t skill, std::uint16_t dueSkill)
    {
        auto const [at, added] = used.emplace(item, Material{item, 0, 0, 0, skill, dueSkill});
        Material& material = at->second;
        if (!added && dueSkill < material.dueSkill)
        {
            material.skill = skill;
            material.dueSkill = dueSkill;
        }
        material.used = static_cast<std::uint32_t>(std::min<std::uint64_t>(material.used + units, UINT32_MAX));
        material.wanted = static_cast<std::uint32_t>(std::min<std::uint64_t>(material.wanted + wanted, UINT32_MAX));
    }

    // A unit's value in copper at the bot's neutral exchange
    [[nodiscard]] std::uint32_t CopperOf(double value) const
    {
        if (!(_rates.exchange > 0.0f) || !(value > 0.0))
            return 0;
        return static_cast<std::uint32_t>(
            std::min(std::ceil(value / static_cast<double>(_rates.exchange)), static_cast<double>(UINT32_MAX)));
    }

    // A unit's cost; one that has no source because its recipe is still to learn (ED5e) keeps the auction's price, so
    // units the bot holds or still wants are never worth nothing
    [[nodiscard]] Materials::Cost HeldCost(Materials::Pricer const& pricer, std::uint32_t item) const
    {
        Materials::Cost unit = pricer.UnitCost(item);
        std::uint32_t const price = unit.Blocked() ? _world.market.Typical(item).unitPrice : 0;
        if (!price)
            return unit;
        unit = {Materials::Kind::Auction, Materials::Cause::None};
        unit.copperPaid = price;
        unit.value = unit.copperPaid * _rates.factor;
        unit.via = item;
        return unit;
    }

    // Nets a quantity of an item against what is left in the bags, and expands the rest through a recipe or through
    // prospecting and milling, as the material rules price it (bounded by their depth and quantity); what stays is
    // wanted. The pricer's bot makes only by what it knows or the path learns (MaterialBotOf)
    void Net(Materials::Pricer const& pricer, std::uint32_t item, std::uint64_t quantity, std::uint32_t depth,
             std::map<std::uint32_t, std::uint32_t>& left, std::map<std::uint32_t, std::uint64_t>& wanted,
             MaterialRecord const& record = {}) const
    {
        std::uint32_t& held = left[item];
        std::uint64_t const fromHeld = std::min<std::uint64_t>(held, quantity);
        held -= static_cast<std::uint32_t>(fromHeld);
        quantity -= fromHeld;
        if (record.used && fromHeld)
            Record(*record.used, item, fromHeld, 0, record.skill, record.dueSkill);
        if (!quantity)
            return;
        if (depth && quantity <= Materials::MAX_QUANTITY)
        {
            Materials::Cost const unit = pricer.UnitCost(item);
            if (Recipes::Recipe const* recipe = unit.kind == Materials::Kind::Made ? MakerOf(item, unit.via) : nullptr)
            {
                std::uint64_t const each = std::max<std::uint32_t>(recipe->productCount, 1);
                std::uint64_t const casts = (quantity + each - 1) / each;
                for (Recipes::ItemCount const& reagent : recipe->reagents)
                    Net(pricer, reagent.item, casts * reagent.count, depth - 1, left, wanted, record);
                return;
            }
            if (unit.kind == Materials::Kind::Processed)
                for (std::size_t const at : _world.index.YieldedBy(item))
                {
                    Recipes::Process const& process = _world.index.Processes()[at];
                    if (process.source != unit.via || process.kind == Recipes::ProcessKind::Disenchant)
                        continue;
                    double expected = 0.0;
                    for (Recipes::Yield const& yield : process.yields)
                        if (yield.item == item)
                            expected += yield.expected;
                    if (!(expected > 0.0))
                        continue;
                    std::uint64_t const casts = static_cast<std::uint64_t>(std::ceil(quantity / expected));
                    Net(pricer, process.source, casts * std::max<std::uint32_t>(process.consumed, 1), depth - 1, left,
                        wanted, record);
                    return;
                }
        }
        wanted[item] += quantity;
        if (record.used)
            Record(*record.used, item, quantity, quantity, record.skill, record.dueSkill);
    }

    // WPC42: the wait a cast of the recipe takes (Recipes::WaitKey); 0: none, it is cast as often as wanted
    [[nodiscard]] std::uint64_t WaitOf(Recipes::Recipe const& recipe) const { return Recipes::WaitKey(recipe); }

    // The tools got with one of the sources' items: the item and the category it covers
    void Acquire(Acquired& acquired, std::uint32_t item) const
    {
        acquired.items.insert(item);
        for (ToolSource const& source : _world.tools)
            if (source.item == item && source.category)
                acquired.categories.insert(source.category);
    }

    // An option's shares of the recipes it learns, paid by the climb that takes it (WPC50); a tool's recipe is paid in
    // full
    static void Pay(Acquired& acquired, Option const& option)
    {
        if (option.learn)
            acquired.PayFee(option.learn, option.learnShare);
        for (PartLearn const& part : option.parts)
            acquired.PayFee(part.spell, part.share);
        for (ToolGet const& tool : option.tools)
            if (tool.learn)
                acquired.PayFee(tool.learn, 1.0);
    }

    // The claims of the next stop on the bags: the chosen quest's hand-ins (WPC7e), what the bot uses (consumables to
    // their wanted stock, then upgrades), the intermediates for those, then the chosen stretch's skill crafts from what
    // is left, then (WPC31, others) what each other held profession's next stretch keeps of what is left and the casts
    // its known recipes make of it
    [[nodiscard]] Claims Claim(Path const& path, bool others = true) const
    {
        Claims claims;
        std::map<std::uint32_t, std::uint32_t> left = _held;
        std::map<std::uint32_t, std::uint32_t> made;
        // WPC42: one cast per wait over the whole queue, whoever asks first, and none while it runs
        std::set<std::uint64_t> waits = _cooling;
        auto const allowed = [&](Recipes::Recipe const& recipe, std::uint32_t wanted)
        {
            std::uint64_t const wait = WaitOf(recipe);
            return !wait ? wanted : waits.count(wait) ? 0u : std::min(wanted, 1u);
        };
        auto const have = [&](std::uint32_t item)
        {
            auto const a = left.find(item);
            auto const b = made.find(item);
            return (a == left.end() ? 0u : a->second) + (b == made.end() ? 0u : b->second);
        };
        auto const possible = [&](Recipes::Recipe const& recipe)
        {
            std::uint32_t casts = CraftRules::CAST_CEILING;
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                casts = std::min(casts, reagent.count ? have(reagent.item) / reagent.count : casts);
            return casts;
        };
        auto const takeItem = [&](std::uint32_t item, std::uint32_t amount)
        {
            std::uint32_t& fresh = made[item];
            std::uint32_t const fromMade = std::min(fresh, amount);
            fresh -= fromMade;
            amount -= fromMade;
            std::uint32_t& held = left[item];
            std::uint32_t const fromHeld = std::min(held, amount);
            held -= fromHeld;
            if (fromHeld)
                claims.reserved[item] += fromHeld;
        };
        auto const take = [&](Recipes::Recipe const& recipe, std::uint32_t casts)
        {
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                takeItem(reagent.item, reagent.count * casts);
        };
        // Up to units of an item by prospecting or milling a held source the bot's skill takes, at the expected
        // yield, as the material rules price the item (PLAN 3.10: a cast on an item in the same visit); a yield is
        // random, so the live stop casts what the bags then hold
        auto const process = [&](std::uint32_t item, std::uint32_t units, bool forSkill)
        {
            for (std::size_t const at : _world.index.YieldedBy(item))
            {
                Recipes::Process const& row = _world.index.Processes()[at];
                double expected = 0.0;
                for (Recipes::Yield const& yield : row.yields)
                    if (yield.item == item)
                        expected += yield.expected;
                if (row.kind == Recipes::ProcessKind::Disenchant || SkillValue(row.skill) < row.rank ||
                    !(expected > 0.0))
                    continue;
                std::uint32_t const consumed = std::max<std::uint32_t>(row.consumed, 1);
                std::uint32_t const casts = static_cast<std::uint32_t>(
                    std::min<double>(std::ceil((units - have(item)) / expected), have(row.source) / consumed));
                if (!casts)
                    continue;
                takeItem(row.source, casts * consumed);
                for (Recipes::Yield const& yield : row.yields)
                    made[yield.item] += static_cast<std::uint32_t>(casts * yield.expected);
                std::uint32_t const spell = Recipes::ProcessSpell(row.kind);
                claims.queue.push_back({spell, casts, forSkill, row.source});
                if (!forSkill)
                    claims.useCasts[spell] += casts;
                if (have(item) >= units)
                    return;
            }
        };
        // Up to units of an item made from what is held by the recipe the bot knows, its own inputs made first
        // (bounded by the material rules' depth), else by processing; each cast queued before the craft that takes
        // its product
        std::function<void(std::uint32_t, std::uint32_t, bool, std::uint32_t)> make;
        make = [&](std::uint32_t item, std::uint32_t units, bool forSkill, std::uint32_t depth)
        {
            if (!depth || have(item) >= units)
                return;
            Recipes::Recipe const* maker = KnownMaker(item);
            if (!maker || !allowed(*maker, 1))
            {
                process(item, units, forSkill);
                return;
            }
            std::uint32_t const each = std::max<std::uint32_t>(maker->productCount, 1);
            std::uint32_t const wanted = allowed(*maker, (units - have(item) + each - 1) / each);
            // the wait is the craft's own while its inputs are made: none of them takes it
            std::uint64_t const wait = WaitOf(*maker);
            if (wait)
                waits.insert(wait);
            if (possible(*maker) < wanted)
                for (Recipes::ItemCount const& reagent : maker->reagents)
                    make(reagent.item, reagent.count * wanted, forSkill, depth - 1);
            std::uint32_t const casts = std::min(wanted, possible(*maker));
            if (!casts)
            {
                waits.erase(wait);
                return;
            }
            take(*maker, casts);
            made[item] += casts * each;
            claims.queue.push_back({maker->spell, casts, forSkill});
            if (!forSkill)
                claims.useCasts[maker->spell] += casts;
        };
        // A recipe's casts: its intermediates first, then as many casts as the bags then allow
        auto const cast = [&](Recipes::Recipe const& recipe, std::uint32_t asked, bool forSkill)
        {
            std::uint32_t const wanted = allowed(recipe, asked);
            if (!wanted)
                return;
            std::uint64_t const wait = WaitOf(recipe);
            if (wait)
                waits.insert(wait);
            if (possible(recipe) < wanted)
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                    make(reagent.item, reagent.count * wanted, forSkill, Materials::MAX_DEPTH);
            std::uint32_t const casts = std::min(wanted, possible(recipe));
            if (!casts)
            {
                waits.erase(wait);
                return;
            }
            take(recipe, casts);
            claims.queue.push_back({recipe.spell, casts, forSkill});
            if (!forSkill)
                claims.useCasts[recipe.spell] += casts;
        };
        // Up to missing units of an item by its known recipe; the units the queued casts make
        auto const forUse = [&](std::uint32_t item, std::uint32_t missing) -> std::uint32_t
        {
            Recipes::Recipe const* recipe = KnownMaker(item);
            if (!recipe || !missing)
                return 0;
            std::uint32_t const perCast = std::max<std::uint32_t>(recipe->productCount, 1);
            std::size_t const before = claims.queue.size();
            cast(*recipe, (missing + perCast - 1) / perCast, false);
            if (claims.queue.size() == before || claims.queue.back().spell != recipe->spell)
                return 0;
            return std::min(missing, claims.queue.back().casts * perCast);
        };
        // WPC7e: the chosen quest's hand-ins, the first claim: every held unit its bill asks for, then what is lacking
        // made from the bags, and the rest wanted: the materials the bags lack where a recipe the bot knows is the
        // cheapest way, else the hand-in itself. One whose recipe the bot still has to learn is not wanted yet, but the
        // held materials for it are claimed (economy ED11b). One without a source is not wanted either
        auto const handIns = [&]()
        {
            if (!path.quest.id)
                return;
            QuestBill::Bill const& bill = BillOf(path.quest.id, path.quest.skill);
            for (Recipes::ItemCount const& ask : bill.asks)
                takeItem(ask.item, std::min(have(ask.item), ask.count));
            // The held materials of a recipe's casts, and of those the bill learns for what these lack
            std::function<void(Recipes::Recipe const&, std::uint32_t, std::uint32_t)> keep;
            keep = [&](Recipes::Recipe const& recipe, std::uint32_t units, std::uint32_t depth)
            {
                std::uint32_t const each = std::max<std::uint32_t>(recipe.productCount, 1);
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                {
                    std::uint32_t const asked = (units + each - 1) / each * reagent.count;
                    std::uint32_t const held = std::min(have(reagent.item), asked);
                    takeItem(reagent.item, held);
                    if (asked == held || !depth)
                        continue;
                    for (std::uint32_t const spell : bill.recipes)
                        if (Recipes::Recipe const* const part = _world.index.RecipeOf(spell);
                            part && part->product == reagent.item)
                        {
                            keep(*part, asked - held, depth - 1);
                            break;
                        }
                }
            };
            std::uint64_t units = 0;
            std::uint64_t makes = 0;
            for (QuestBill::Lack const& lack : bill.lacks)
            {
                std::uint32_t const cast = forUse(lack.item, lack.units);
                std::uint32_t const missing = lack.units - cast;
                units += lack.units;
                makes += cast;
                if (!missing)
                    continue;
                if (lack.recipe)
                {
                    if (Recipes::Recipe const* const recipe = _world.index.RecipeOf(lack.recipe))
                        keep(*recipe, missing, QuestBill::MADE_DEPTH);
                    continue;
                }
                Materials::Cost const unit = _billPricer->UnitCost(lack.item);
                if (unit.Blocked())
                    continue;  // only the quest's executor gets it: nothing would end the want
                Recipes::Recipe const* const maker =
                    unit.kind == Materials::Kind::Made ? MakerOf(lack.item, unit.via) : nullptr;
                if (!maker || !_known.count(maker->spell))
                {
                    claims.questWanted[lack.item] += missing;
                    continue;
                }
                std::uint32_t const each = std::max<std::uint32_t>(maker->productCount, 1);
                for (Recipes::ItemCount const& reagent : maker->reagents)
                {
                    std::uint32_t const asked = (missing + each - 1) / each * reagent.count;
                    std::uint32_t const held = std::min(have(reagent.item), asked);
                    takeItem(reagent.item, held);
                    if (asked > held)
                        claims.questWanted[reagent.item] += asked - held;
                }
            }
            if (units)
                claims.useWorth += path.quest.worth * static_cast<double>(makes) / static_cast<double>(units);
            claims.questHeld = claims.reserved;
        };
        // The wants of one group share its stock (WR15: the slot's entries the bot makes, the dearest to it first)
        auto const uses = [&]()
        {
            handIns();
            // the held units the wants keep first; a group's wants are listed only while the slot holds less than its
            // stock, so each keeps all it holds
            for (ConsumableWant const& want : _consumables)
                if (auto const held = left.find(want.item); held != left.end())
                {
                    std::uint32_t const kept = std::min(held->second, want.wantedStock);
                    held->second -= kept;
                    if (kept)
                        claims.keptForUse[want.item] += kept;
                }
            // a piece it wants to wear is no reagent (WPC51): one held unit of each stays
            for (UseWant const& want : _uses)
                if (auto const held = left.find(want.item); want.item && held != left.end() && held->second)
                {
                    --held->second;
                    ++claims.keptForUse[want.item];
                }
            std::map<std::uint32_t, std::uint32_t> groupMissing;
            for (ConsumableWant const& want : _consumables)
            {
                if (want.wantedStock <= want.held)
                    continue;
                std::uint32_t missing = want.wantedStock - want.held;
                if (want.group)
                    missing = groupMissing.try_emplace(want.group, missing).first->second;
                std::uint32_t const units = forUse(want.item, missing);
                if (want.group)
                    groupMissing[want.group] = missing - units;
                claims.useWorth += static_cast<double>(want.worthCopperEach) * units * _rates.exchange;
                if (want.food)
                    claims.foodUnits += units;
            }
            // An upgrade of the bot's own craft, cast once outside the skill path when its worth beats its reagents at
            // their cheapest source: a perk it knows, on its own gear (item use WI22e, WI.16), or a piece of gear it
            // can make, to wear (economy EC55a, EC.22). The held reagents are its claims, and the units the bags lack
            // are wanted (useWanted), so no cast is queued for them. One short of a reagent no source sells or makes is
            // not wanted: nothing would ever end that want
            struct OwnCost
            {
                double value{0.0};
                bool sourceless{false};
                std::uint64_t fees{0};
                std::set<std::uint32_t> learns;  // the recipes to learn for what the bags lack, their fees in the value
            };
            std::optional<Materials::Bot> ownBot;
            std::optional<Materials::Bot> learnerBot;
            std::optional<Materials::Pricer> ownPricer;
            std::optional<Materials::Pricer> learnerPricer;
            // ED11a: the fees of the recipes the claimed pieces learn; the gold pays all of them together
            std::uint64_t claimedFees = 0;
            auto const costBy = [&](Recipes::Recipe const& recipe, Materials::Pricer const& lacking)
            {
                OwnCost cost;
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                {
                    bool const lacks = have(reagent.item) < reagent.count;
                    Materials::Cost const unit =
                        lacks ? lacking.UnitCost(reagent.item) : HeldCost(*ownPricer, reagent.item);
                    if (!unit.Blocked())
                        cost.value += unit.value * reagent.count;
                    else if (lacks)
                        cost.sourceless = true;
                    for (Recipes::Recipe const* const part : unit.learns)
                        if (std::uint32_t const spell = Recipes::CastSpell(part->spell);
                            !claims.useLearns.count(spell) && cost.learns.insert(spell).second)
                            cost.fees += DirectOf(*part).fee;
                }
                cost.value += static_cast<double>(cost.fees) * _rates.factor;
                cost.sourceless = cost.sourceless || (cost.fees && claimedFees + cost.fees > _bot.money);
                return cost;
            };
            // the cheaper of its parts by the recipes the bot has and by those it can learn and pay (WPC50)
            auto const costOf = [&](Recipes::Recipe const& recipe)
            {
                if (!ownPricer)
                {
                    ownBot.emplace(MaterialBot(0, 0));
                    ownPricer.emplace(_world.index, *ownBot);
                    learnerBot.emplace(MaterialBot(0, 0, Makers::Learnable));
                    learnerPricer.emplace(_world.index, *learnerBot);
                }
                OwnCost const own = costBy(recipe, *ownPricer);
                OwnCost const learner = costBy(recipe, *learnerPricer);
                return !learner.sourceless && (own.sourceless || learner.value < own.value) ? learner : own;
            };
            auto const makeOwn = [&](Recipes::Recipe const& recipe, std::uint32_t item, double worth) -> bool
            {
                OwnCost const cost = costOf(recipe);
                auto const note = [&](char const* word, bool claimed)
                {
                    claims.perks.push_back({recipe.spell, word, worth, cost.value, item, claimed});
                    return claimed;
                };
                if (cost.sourceless)
                    return note("no_source", false);
                if (worth <= cost.value)
                    return note("not_worth", false);
                std::size_t const before = claims.queue.size();
                cast(recipe, 1, false);
                if (claims.queue.size() != before && claims.queue.back().spell == recipe.spell)
                {
                    claims.useWorth += worth;
                    return note("cast", true);
                }
                for (Recipes::ItemCount const& reagent : recipe.reagents)
                {
                    std::uint32_t const held = std::min(have(reagent.item), reagent.count);
                    takeItem(reagent.item, held);
                    if (reagent.count > held)
                        claims.useWanted[reagent.item] += reagent.count - held;
                }
                claims.useLearns.insert(cost.learns.begin(), cost.learns.end());
                claimedFees += cost.fees;
                return note("wanted", true);
            };
            struct OwnPiece
            {
                UseWant const* want{nullptr};
                Recipes::Recipe const* recipe{nullptr};
                double worth{0.0};
                double surplus{0.0};
            };
            std::vector<OwnPiece> pieces;
            std::uint32_t filled = 0;  // a bit per slot a piece the bot holds or makes takes
            for (UseWant const& want : _uses)
            {
                double const worth =
                    static_cast<double>(want.worthCopperEach) * _rates.exchange * UseWeight(want.level, _bot.level);
                if (want.item)
                {
                    Recipes::Recipe const* recipe = KnownMaker(want.item);
                    // a hand-in of the chosen quest is never worn (WPC7e)
                    auto const held = _held.find(want.item);
                    auto const handIn = claims.questHeld.find(want.item);
                    if (held != _held.end() && (handIn == claims.questHeld.end() || held->second > handIn->second))
                        filled |= want.slots;
                    else if (recipe && worth > 0.0)
                        pieces.push_back({&want, recipe, worth, worth - costOf(*recipe).value});
                    continue;
                }
                Recipes::Recipe const* recipe = want.spell ? KnownRecipe(want.spell) : nullptr;
                if (recipe && worth > 0.0)
                    makeOwn(*recipe, 0, worth);
                else
                    claims.perks.push_back({want.spell, recipe ? "no_worth" : "no_recipe", worth, 0.0});
            }
            // the piece most worth above its materials takes its slots, whatever the order of the wants
            std::sort(pieces.begin(), pieces.end(), [](OwnPiece const& a, OwnPiece const& b)
                      { return a.surplus != b.surplus ? a.surplus > b.surplus : a.want->item < b.want->item; });
            for (OwnPiece const& piece : pieces)
                if (piece.want->slots & filled)
                    claims.perks.push_back({piece.recipe->spell, "slot_filled", piece.worth,
                                            piece.worth - piece.surplus, piece.want->item});
                else if (makeOwn(*piece.recipe, piece.want->item, piece.worth))
                    filled |= piece.want->slots;
        };
        auto const skill = [&]()
        {
            if (path.chosen == NONE || path.chosen >= static_cast<int>(path.weighed.size()))
                return;
            Stretch const& taken = path.weighed[path.chosen];
            for (PathStep const& step : taken.steps)
            {
                if (step.kind == StepKind::Tool && step.casts > 0.0)
                    make(step.id, 1, true, Materials::MAX_DEPTH);  // a made tool before the casts that need it
                Recipes::Recipe const* recipe = step.kind == StepKind::Craft ? RecipeOf(taken.skill, step.id) : nullptr;
                if (recipe)
                    cast(*recipe, static_cast<std::uint32_t>(std::ceil(step.casts)), true);
            }
        };
        // WPC31: each other held profession's best open stretch (the most per minute) keeps, from the units the uses,
        // the queue's crafts and the chosen stretch's whole netting leave, what its known recipes use over it, at
        // most OTHER_KEPT_STACKS stacks of an item over all of them; the most per minute first, then by skill. Its
        // casts of those units queue after the skill crafts: they ride on a stop made for the others (QueueWorth)
        auto const keepForOthers = [&]()
        {
            std::uint16_t const chosenSkill =
                path.chosen == NONE || path.chosen >= static_cast<int>(path.weighed.size())
                    ? 0
                    : path.weighed[path.chosen].skill;
            std::map<std::uint16_t, Stretch const*> best;
            for (Stretch const& stretch : path.weighed)
                if (stretch.reason == Reason::Open && stretch.Climbs() && stretch.skill != chosenSkill)
                {
                    Stretch const*& at = best[stretch.skill];
                    if (!at || stretch.perMinute > at->perMinute)
                        at = &stretch;
                }
            std::vector<Stretch const*> order;
            for (auto const& [line, stretch] : best)
                order.push_back(stretch);
            std::stable_sort(order.begin(), order.end(),
                             [](Stretch const* a, Stretch const* b) { return a->perMinute > b->perMinute; });
            std::map<std::uint32_t, std::uint32_t> free = left;
            bool netted = false;
            for (Stretch const* stretch : order)
            {
                std::map<std::uint32_t, std::uint64_t> need;  // direct reagents of the known recipes' casts
                for (PathStep const& step : stretch->steps)
                    if (Recipes::Recipe const* recipe = step.kind == StepKind::Craft && _known.count(step.id)
                                                            ? RecipeOf(stretch->skill, step.id)
                                                            : nullptr)
                        for (Recipes::ItemCount const& reagent : recipe->reagents)
                            need[reagent.item] += static_cast<std::uint64_t>(std::ceil(step.casts)) * reagent.count;
                // the chosen stretch's netting only once some other stretch needs a held unit
                if (!netted && chosenSkill &&
                    std::any_of(need.begin(), need.end(),
                                [&free](auto const& entry) { return free.count(entry.first) && free.at(entry.first); }))
                {
                    netted = true;
                    std::map<std::uint32_t, std::uint32_t> const after = AfterChosen(path, claims);
                    for (auto& [item, units] : free)
                        if (auto const found = after.find(item); found != after.end())
                            units = std::min(units, found->second);
                }
                std::map<std::uint32_t, std::uint32_t> kept;
                for (auto const& [item, units] : need)
                {
                    auto const found = free.find(item);
                    if (found == free.end() || !found->second)
                        continue;
                    Claims::Kept& other = claims.keptForOthers[item];
                    std::uint32_t const bound = OthersBound(item);
                    std::uint32_t const room = other.units < bound ? bound - other.units : 0;
                    std::uint32_t const take =
                        static_cast<std::uint32_t>(std::min<std::uint64_t>({found->second, units, room}));
                    if (!take)
                    {
                        if (!other.units)
                            claims.keptForOthers.erase(item);
                        continue;
                    }
                    found->second -= take;
                    if (!other.units)
                        other.skill = stretch->skill;
                    other.units += take;
                    kept[item] = take;
                }
                for (PathStep const& step : stretch->steps)
                {
                    Recipes::Recipe const* recipe = step.kind == StepKind::Craft && _known.count(step.id)
                                                        ? RecipeOf(stretch->skill, step.id)
                                                        : nullptr;
                    if (!recipe)
                        continue;
                    std::uint32_t casts = static_cast<std::uint32_t>(std::ceil(step.casts));
                    for (Recipes::ItemCount const& reagent : recipe->reagents)
                        if (reagent.count)
                            casts = std::min(casts, kept[reagent.item] / reagent.count);
                    casts = allowed(*recipe, casts);
                    if (!casts)
                        continue;
                    if (std::uint64_t const wait = WaitOf(*recipe))
                        waits.insert(wait);
                    for (Recipes::ItemCount const& reagent : recipe->reagents)
                        kept[reagent.item] -= reagent.count * casts;
                    Craft craft{recipe->spell, casts, true};
                    craft.other = true;
                    claims.queue.push_back(craft);
                }
            }
        };
        uses();
        claims.afterUses = left;
        skill();
        if (others)
            keepForOthers();
        return claims;
    }

    // Crafts for sale (auction house WA7b, PLAN 3.7): casts from spare, the units nothing else claims (taken from it).
    // A recipe the bot knows is cast when the market's proceeds of its products beat its inputs at their cost: a
    // unit's cost by its cheapest source, or what the unit fetches itself when more (selling it is the other way to
    // use it). One recipe per product, the best net per cast first (then the lower spell), at most a lot of products
    // each, and one cast per wait, none the queue took or that runs (WPC42); never a product the path uses or the bot's
    // uses want, nor a spell the queue casts already (a craft row tells a sale cast by its spell). None without a
    // market. A product nobody lists is priced by its first lot (AH11g, SaleProceeds), made once: casts for one lot,
    // none while one stands or is held, while its unsold steps pass the relist limit, or where its floor lies above its
    // first ask. A craft that can find a recipe earns that chance's worth too (WPC2, FindWorth): it may be made for
    // less than its materials then, and is listed for what it fetches
    [[nodiscard]] std::vector<Craft> SaleCrafts(Path const& path, std::map<std::uint32_t, std::uint32_t>& spare,
                                                std::vector<SaleSkip>* skips = nullptr) const
    {
        std::vector<Craft> crafts;
        if (_world.market.Empty())
            return crafts;
        std::set<std::uint32_t> kept;  // products the bot keeps
        for (Material const& material : path.materials)
            kept.insert(material.item);
        for (ConsumableWant const& want : _consumables)
            kept.insert(want.item);
        // a piece of gear the bot does not make for itself (EC55a: not worth its materials, or its slot is taken) is
        // free to be made for a buyer
        std::set<std::uint32_t> refused;
        for (PerkNote const& note : path.perks)
            if (note.item && !note.claimed)
                refused.insert(note.item);
        for (UseWant const& want : _uses)
            if (!refused.count(want.item))
                kept.insert(want.item);
        std::set<std::uint32_t> queued;
        std::set<std::uint64_t> waits = _cooling;
        for (Craft const& craft : path.queue)
        {
            queued.insert(craft.spell);
            if (Recipes::Recipe const* recipe = craft.source ? nullptr : _world.index.RecipeOf(craft.spell))
                if (std::uint64_t const wait = WaitOf(*recipe))
                    waits.insert(wait);
        }
        auto const castable = [&spare](Recipes::Recipe const& recipe)
        {
            std::uint32_t casts =
                std::max<std::uint32_t>(Market::MAX_LOT / std::max<std::uint32_t>(recipe.productCount, 1), 1);
            for (Recipes::ItemCount const& reagent : recipe.reagents)
                if (reagent.count)
                {
                    auto const found = spare.find(reagent.item);
                    casts = std::min(casts, found == spare.end() ? 0u : found->second / reagent.count);
                }
            return casts;
        };
        struct Sale
        {
            double net{0.0};
            Recipes::Recipe const* recipe{nullptr};
            std::uint64_t copperEach{0};
            bool firstLot{false};
            bool forAsks{false};  // the asks price the cast (EC19): its lot holds the units they asked for
        };
        std::vector<Sale> sales;
        std::vector<Recipes::Recipe> const& recipes = _world.index.Recipes();
        for (auto const& [skill, positions] : *_recipesOf)
        {
            std::optional<Materials::Bot> bot;
            std::optional<Materials::Pricer> pricer;
            std::optional<double> skillFinds;  // the skill's own pool, one worth for every craft that rolls on it
            for (std::size_t const position : positions)
            {
                Recipes::Recipe const& recipe = recipes[position];
                if (recipe.effect != Recipes::Effect::Make || !recipe.product || !_known.count(recipe.spell))
                    continue;
                // the path print says why a known recipe made nothing for sale (EC19)
                auto const skip = [&](char const* word, double worth = 0.0, double cost = 0.0)
                {
                    if (skips)
                        skips->push_back({recipe.spell, word, worth, cost});
                };
                char const* const blocked = kept.count(recipe.product)    ? "kept"
                                            : queued.count(recipe.spell)  ? "queued"
                                            : waits.count(WaitOf(recipe)) ? "wait"
                                            : !ToolsHeld(recipe)          ? "no_tools"
                                            : !castable(recipe)           ? "no_spare"
                                                                          : nullptr;
                if (blocked)
                {
                    skip(blocked);
                    continue;
                }
                // Economy EC19 (EC.13, EC.14): only what buyers want, asked for and left unbought or sold in the
                // window; a product priced by its asks alone is a first lot of the units they asked for
                if (!_world.market.Wanted(recipe.product))
                {
                    skip("not_wanted");
                    continue;
                }
                bool const firstLot =
                    _world.market.PricedByAsks(recipe.product) || !_world.market.Typical(recipe.product).unitPrice;
                double proceeds = firstLot ? 0.0 : SaleProceeds(recipe, 0.0);
                if (firstLot ? !FirstLotOpen(recipe.product) : !(proceeds > 0.0))
                {
                    skip(firstLot ? "first_lot_closed" : "no_proceeds");
                    continue;
                }
                if (!pricer)
                {
                    bot.emplace(MaterialBot(skill, SkillValue(skill)));
                    pricer.emplace(_world.index, *bot);
                }
                double const inputs = InputsOf(recipe, *pricer);
                if (firstLot)
                    proceeds = SaleProceeds(recipe, inputs);
                double finds = 0.0;
                if (!recipe.discoversBySkill)
                    finds = FindWorth(recipe, SkillValue(skill), *pricer);
                else
                {
                    if (!skillFinds)
                        skillFinds = FindWorth(recipe, SkillValue(skill), *pricer);
                    finds = *skillFinds;
                }
                double const net = proceeds - inputs + finds;
                if (!(proceeds > 0.0) || !(net > 0.0))
                {
                    skip(proceeds > 0.0 ? "net" : "no_proceeds", proceeds + finds, inputs);
                    continue;
                }
                double const asked = AskedProceeds(recipe);
                double const floor = firstLot ? inputs : std::min(inputs, proceeds);
                sales.push_back({net, &recipe, MaterialsEach(floor, recipe.productCount), firstLot,
                                 asked > 0.0 && !(proceeds > asked)});
            }
        }
        std::sort(sales.begin(), sales.end(), [](Sale const& a, Sale const& b)
                  { return std::make_pair(-a.net, a.recipe->spell) < std::make_pair(-b.net, b.recipe->spell); });
        std::set<std::uint32_t> products;  // each by the best recipe whose wait is free
        for (Sale const& sale : sales)
        {
            std::uint64_t const wait = WaitOf(*sale.recipe);
            if (products.count(sale.recipe->product))
                continue;
            if (waits.count(wait))
            {
                if (skips)
                    skips->push_back({sale.recipe->spell, "wait"});
                continue;
            }
            products.insert(sale.recipe->product);
            std::uint32_t casts = castable(*sale.recipe);
            if (wait)
                casts = std::min(casts, 1u);
            if (sale.forAsks || sale.firstLot)
            {
                // a lot the asks price holds the units they asked for (EC19), another first lot the item's stack
                std::uint32_t const each = std::max<std::uint32_t>(sale.recipe->productCount, 1);
                casts = std::min(casts, sale.forAsks ? AskedCasts(*sale.recipe)
                                                     : (_world.market.LotOf(sale.recipe->product) + each - 1) / each);
            }
            if (!casts)
            {
                if (skips)
                    skips->push_back({sale.recipe->spell, "no_casts"});
                continue;
            }
            if (wait)
                waits.insert(wait);
            for (Recipes::ItemCount const& reagent : sale.recipe->reagents)
                if (reagent.count)
                    spare[reagent.item] -= reagent.count * casts;
            crafts.push_back({sale.recipe->spell, casts, false, 0, true, sale.copperEach});
        }
        return crafts;
    }

    // Economy EC63 (EC.27), WPC2: a research spell finds one recipe of its pool the bot lacks and its skill allows,
    // each as likely. One cast is queued, from the units nothing else claims, when what a find is worth (PoolWorth)
    // beats the reagents. A spell the bot lacks adds its fee once and is a recipe to buy instead, for the asks alone: a
    // find nobody asks for makes no bot travel or buy (WPC.45). The found recipe is a known one at the next plan, whose
    // crafts for sale serve the ask
    void QueueResearch(Path& path, std::map<std::uint32_t, std::uint32_t> const& spare) const
    {
        for (auto const& [skill, positions] : *_recipesOf)
        {
            std::uint32_t const at = SkillValue(skill);
            if (!at)
                continue;
            for (std::size_t const position : positions)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                if (recipe.discovers.empty())
                    continue;
                Learning const learning = LearnOf(recipe);
                if (!learning.ok || at < learning.skill)
                    continue;
                double worth = 0.0;
                double cost = 0.0;
                if (char const* const word = ResearchBlocked(path, recipe, at, learning, spare, worth, cost))
                {
                    path.saleSkips.push_back({recipe.spell, word, worth, cost});
                    continue;
                }
                if (learning.known)
                    path.queue.push_back({recipe.spell, 1, false, 0, true, MaterialsEach(cost, 1)});
                else if (std::none_of(path.needs.begin(), path.needs.end(),
                                      [&recipe](Purchase const& need) { return need.spell == recipe.spell; }))
                    path.needs.push_back(
                        {StepKind::Learn, recipe.spell, learning.fee, 0, skill, learning.quest, NeedCause::Worth});
            }
        }
    }

    // WPC46: a book teaches one recipe of its pool at random. It is bought at the house's typical price when what a
    // find is worth (PoolWorth) beats that, at most one a path, the one with the most to gain. A held one is opened
    // (UseRandomRecipe), not bought again
    void QueueBooks(Path& path) const
    {
        Purchase best;
        double gain = 0.0;
        for (Recipes::Book const& book : _world.index.Books())
        {
            std::uint16_t const skill = static_cast<std::uint16_t>(book.skill);
            std::uint32_t const at = SkillValue(skill);
            if (!at || at < book.rank || _recipeItems.count(book.item) || !CanFind(book.pool, at))
                continue;
            std::uint32_t const price = _world.market.Typical(book.item).unitPrice;
            if (!price || price > _bot.money)
                continue;
            Materials::Bot const bot = MaterialBot(skill, at);
            Materials::Pricer const pricer(_world.index, bot);
            double const margin = PoolWorth(book.pool, skill, at, pricer) - price;
            if (margin > gain)
            {
                gain = margin;
                best = {StepKind::Learn, book.spell, price, book.item, skill, 0, NeedCause::Worth};
            }
        }
        if (best.item)
            path.needs.push_back(best);
    }

    // Why a research spell is not cast (the path print's word), or null; with what a find is worth and the reagents'
    // cost, once both are known
    [[nodiscard]] char const* ResearchBlocked(Path const& path, Recipes::Recipe const& research, std::uint32_t at,
                                              Learning const& learning,
                                              std::map<std::uint32_t, std::uint32_t> const& spare, double& worth,
                                              double& cost) const
    {
        if (!CanFind(research.discovers, at))
            return "nothing_to_find";
        if (std::any_of(path.queue.begin(), path.queue.end(),
                        [&research](Craft const& craft) { return craft.spell == research.spell; }))
            return "queued";
        if (!ToolsHeld(research))
            return "no_tools";
        for (Recipes::ItemCount const& reagent : research.reagents)
            if (auto const units = spare.find(reagent.item);
                reagent.count && (units == spare.end() || units->second < reagent.count))
                return "no_spare";
        Materials::Bot const bot = MaterialBot(research.skill, at);
        Materials::Pricer const pricer(_world.index, bot);
        worth = PoolWorth(research.discovers, research.skill, at, pricer, learning.known ? Finder::Any : Finder::Asked);
        if (!(worth > 0.0))
            return "no_worth";
        cost = InputsOf(research, pricer);
        double const fee = learning.known ? 0.0 : learning.fee;
        if (fee > static_cast<double>(_bot.money))
            return "gold_short";
        return worth > cost + fee ? nullptr : "net";
    }

    // Which worth of a find counts: what the open asks pay for its product, or also what it brings the bot itself
    enum class Finder : std::uint8_t
    {
        Asked,
        Any
    };

    // WPC2 (WPC.31, WPC.45): what one find of a pool is worth, copper as the bot's own need weighs it (Need.factor:
    // reagents, a book's price and a sale's proceeds are plain copper): the mean, over the recipes the bot can still
    // find, of the larger of what the open asks would leave over the materials (AskedCasts, as the crafts for sale
    // count an ask) and what the recipe brings (AddRecipe, by its nearness as BringsOf counts it). A recipe the index
    // leaves out can be found and is worth nothing
    [[nodiscard]] double PoolWorth(std::vector<Recipes::Discovery> const& pool, std::uint16_t skill, std::uint32_t at,
                                   Materials::Pricer const& pricer, Finder finder = Finder::Any) const
    {
        std::uint32_t finds = 0;
        double worth = 0.0;
        for (Recipes::Discovery const& discovery : pool)
        {
            if (!Finds(discovery, at))
                continue;
            ++finds;
            Recipes::Recipe const* const found = _world.index.RecipeOf(discovery.spell);
            if (!found)
                continue;
            double asks = 0.0;
            if (double const asked = found->product ? AskedProceeds(*found) : 0.0; asked > 0.0)
                asks = std::max(asked - InputsOf(*found, pricer), 0.0) * AskedCasts(*found);
            double own = 0.0;
            if (finder == Finder::Any && _rates.factor > 0.0f)
            {
                Brings brings;
                AddRecipe(brings, *found, at, Nearness(discovery.skill, ReferenceOf(skill)));
                own = brings.Total() / static_cast<double>(_rates.factor);
            }
            worth += std::max(asks, own);
        }
        return finds ? worth / finds : 0.0;
    }

    // WPC2: what the recipe one cast may find besides its product is worth, copper: the chance that it finds one times
    // the pool's worth. The core rolls the pool's recipes in turn and teaches the first that hits
    // (GetSkillDiscoverySpell), each at its chance times Rate.Skill.Discovery
    [[nodiscard]] double FindWorth(Recipes::Recipe const& recipe, std::uint32_t at,
                                   Materials::Pricer const& pricer) const
    {
        constexpr double PERCENT = 100.0;
        double const rate = _world.index.Rates().discovery;
        double none = 1.0;
        for (Recipes::Discovery const& discovery : recipe.chanceFinds)
            if (Finds(discovery, at))
                none *= 1.0 - std::clamp(discovery.chance * rate / PERCENT, 0.0, 1.0);
        return none < 1.0 ? (1.0 - none) * PoolWorth(recipe.chanceFinds, recipe.skill, at, pricer) : 0.0;
    }

    // A cast's materials, plain copper (InputCopper)
    [[nodiscard]] double InputsOf(Recipes::Recipe const& recipe, Materials::Pricer const& pricer) const
    {
        double inputs = 0.0;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
            inputs += InputCopper(pricer, reagent.item) * reagent.count;
        return inputs;
    }

    // A cast can still find a recipe of the pool
    [[nodiscard]] bool CanFind(std::vector<Recipes::Discovery> const& pool, std::uint32_t at) const
    {
        return std::any_of(pool.begin(), pool.end(),
                           [this, at](Recipes::Discovery const& discovery) { return Finds(discovery, at); });
    }

    // The core's own test of a recipe a research cast can find (SkillDiscovery.cpp CanDiscover)
    [[nodiscard]] bool Finds(Recipes::Discovery const& discovery, std::uint32_t at) const
    {
        return discovery.skill <= at && !_known.count(discovery.spell);
    }

    // The casts that make the units the open asks ask for of a recipe's product, at most a lot (EC19)
    [[nodiscard]] std::uint32_t AskedCasts(Recipes::Recipe const& recipe) const
    {
        std::uint32_t const each = std::max<std::uint32_t>(recipe.productCount, 1);
        return (_world.market.AskedLot(recipe.product) + each - 1) / each;
    }

    // What one cast's products are expected to fetch listed (WA7b, AH11g): a priced product its proceeds at the
    // market's typical price; a product nobody lists its first lot, its materials' cost per unit the cast's `inputs`
    // over its products. The crafts for sale and the search harness read this one rule
    [[nodiscard]] double SaleProceeds(Recipes::Recipe const& recipe, double inputs, std::uint32_t also = 0) const
    {
        double const each = UnitsPerCast(recipe, also);
        double const vendor = _world.sellCopper ? _world.sellCopper(recipe.product) : 0.0;
        auto const sellPrice = static_cast<std::uint32_t>(std::max(vendor, 0.0));
        // economy EC19: what the asks buyers left unbought offered, read beside the typical price while they stand; a
        // product asked for and not sold in the window is priced by them alone
        double const asked = AskedProceeds(recipe, also);
        if (_world.market.PricedByAsks(recipe.product))
            return asked;
        if (_world.market.Typical(recipe.product).unitPrice)
            return std::max(asked, _world.market.ProceedsOf(recipe.product, sellPrice) * each);
        double const firstLot = _world.market.FirstLotOf(recipe.product, sellPrice,
                                                         MaterialsEach(inputs, recipe.productCount), _world.own.drawId);
        return std::max(asked, firstLot * each);
    }

    // What one cast's products fetch at the asks buyers left unbought (economy EC19): 0 without asks, for a vendor's
    // item
    [[nodiscard]] double AskedProceeds(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        double const vendor = _world.sellCopper ? _world.sellCopper(recipe.product) : 0.0;
        auto const sellPrice = static_cast<std::uint32_t>(std::max(vendor, 0.0));
        return _world.market.AskedOf(recipe.product, sellPrice) * UnitsPerCast(recipe, also);
    }

private:
    struct NodeKind
    {
        std::uint32_t zone{0};
        std::uint32_t entry{0};
        std::uint32_t reqSkill{0};
        float spacing{0.0f};
        double sellCopper{0.0};  // what one node's items fetch
    };

    // A trainer teaches the bot the recipe: it lists it, the bot has the level and knows every ability the trainer
    // asks for (WR.27: a specialisation's recipe is never planned for a bot without the specialisation)
    [[nodiscard]] bool Trains(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        return recipe.trainers && (recipe.trainerSides & _bot.side) && _bot.level >= recipe.trainerLevel &&
               Recipes::TrainerTeaches(recipe, Knows(also));
    }

    // Whether the bot knows an ability; also: one it is taken to know (WPC43), 0: none
    [[nodiscard]] std::function<bool(std::uint32_t)> Knows(std::uint32_t also = 0) const
    {
        return [this, also](std::uint32_t spell) { return (also && spell == also) || _known.count(spell) > 0; };
    }

    // WPC43: the units a cast makes for the bot on average, a specialist's extra items too
    [[nodiscard]] double UnitsPerCast(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        return Recipes::UnitsPerCast(_world.index, recipe, Knows(also));
    }

    // WPC43: a quest's lesson at a stretch's end: a step at its whole bill, which the stretch pays in full
    static void Learn(Stretch& stretch, Lesson const& lesson)
    {
        AddPurchase(stretch, StepKind::Learn, lesson.spell, std::max(stretch.to, stretch.from), lesson.copper,
                    lesson.quest, lesson.minutes);
        stretch.cost.fees += lesson.value;
        stretch.copper += lesson.copper;
        stretch.minutes += lesson.minutes;
    }

    // The bags hold every tool and tool category the recipe asks for (a craft for sale gets none first)
    [[nodiscard]] bool ToolsHeld(Recipes::Recipe const& recipe) const
    {
        return std::all_of(recipe.tools.begin(), recipe.tools.end(),
                           [this](std::uint32_t tool) { return _tools.count(tool) > 0; }) &&
               std::all_of(recipe.toolCategories.begin(), recipe.toolCategories.end(),
                           [this](std::uint32_t category) { return _categories.count(category) > 0; });
    }

    // A product's materials' cost per unit: a cast's inputs over its products, rounded up to the copper
    static std::uint64_t MaterialsEach(double inputs, std::uint32_t productCount)
    {
        return static_cast<std::uint64_t>(
            std::ceil(std::max(inputs, 0.0) / static_cast<double>(std::max<std::uint32_t>(productCount, 1))));
    }

    // A first lot of a product nobody lists is made while none stands (AH11g, AH.17 parts 2 and 3): not while the bot
    // holds a unit of it or has a listing of it standing, nor while the unsold steps it still counts on it pass the
    // relist limit (the way back forgets them)
    [[nodiscard]] bool FirstLotOpen(std::uint32_t product) const
    {
        auto const held = _held.find(product);
        if ((held != _held.end() && held->second) ||
            std::find(_world.own.standing.begin(), _world.own.standing.end(), product) != _world.own.standing.end())
            return false;
        auto const unsold = _world.own.unsold.find(product);
        return unsold == _world.own.unsold.end() || unsold->second <= _world.market.config.RelistLimit;
    }

    // A held input's cost to a craft for sale, plain copper as the proceeds it is weighed against: by its cheapest
    // source the copper paid at its full price and the rest (minutes, risk) at the neutral exchange, or what it fetches
    // itself when more (WA7b). The bot's need for money (Need.factor) weighs neither side
    [[nodiscard]] double InputCopper(Materials::Pricer const& pricer, std::uint32_t item) const
    {
        return InputCopper(HeldCost(pricer, item), item);
    }

    [[nodiscard]] double InputCopper(Materials::Cost const& unit, std::uint32_t item) const
    {
        double cost = 0.0;
        if (!unit.Blocked() && _rates.exchange > 0.0f)
            cost = unit.copperPaid + std::max(unit.value - unit.copperPaid * static_cast<double>(_rates.factor), 0.0) /
                                         static_cast<double>(_rates.exchange);
        return std::max(cost, Sell(item));
    }

    // Its class and the lock let the bot learn the recipe
    [[nodiscard]] bool Learnable(Recipes::Recipe const& recipe) const
    {
        return (!recipe.classMask || (recipe.classMask & ProfessionRules::ClassBit(_bot.cls))) &&
               MayLearn(Recipes::CastSpell(recipe.spell));
    }

    // It came with the skill the bot has
    [[nodiscard]] bool WithSkill(Recipes::Recipe const& recipe, Learning const& direct) const
    {
        return direct.ok && !direct.step && !direct.known && SkillValue(recipe.skill) >= std::max(direct.skill, 1u);
    }

    // WPC7b: a recipe's terms for the bill of a quest, `direct` how it is learned without one
    [[nodiscard]] QuestBill::Learn TermsOf(Recipes::Recipe const& recipe, Learning const& direct) const
    {
        return {direct.known || WithSkill(recipe, direct),
                direct.known || Learnable(recipe),
                direct.ok,
                direct.fee,
                direct.skill,
                std::max<std::uint32_t>(recipe.minRank, 1),
                ItemRecipeSkill(recipe)};
    }

    [[nodiscard]] std::function<std::int32_t(std::uint32_t)> RankOf() const
    {
        return [this](std::uint32_t faction) { return Recipes::RankIn(_bot.standings, faction); };
    }

    // WPC7b: a unit of a hand-in, or of what one is made of, at its cheapest source with what the bot knows now
    [[nodiscard]] QuestBill::Price HandInPrice(std::uint32_t item) const
    {
        auto const [found, added] = _handInPrices.try_emplace(item);
        if (added)
            if (Materials::Cost const unit = _billPricer->UnitCost(item); !unit.Blocked())
                found->second = {true, unit.value, unit.copperPaid, unit.minutes};
        return found->second;
    }

    static std::uint32_t CopperUp(double copper)
    {
        return static_cast<std::uint32_t>(std::min(std::ceil(std::max(copper, 0.0)), static_cast<double>(UINT32_MAX)));
    }

    [[nodiscard]] bool MayLearn(std::uint32_t spell) const { return !_world.mayLearn || _world.mayLearn(spell); }

    // WPC41 (RecipeTerms.h): the bot has the standing a recipe item asks and knows the specialisation it asks (WPC43),
    // without which it is no use, bought or held
    [[nodiscard]] bool MayUse(Recipes::RecipeSource const& source, std::uint32_t also = 0) const
    {
        return Recipes::HoldsStanding(source, RankOf()) && (!source.ability || Knows(also)(source.ability));
    }

    // WPC41: a vendor sells the bot the item for gold alone
    [[nodiscard]] bool CanBuyRecipe(Recipes::RecipeSource const& source) const
    {
        return Recipes::CanBuyRecipe(source, _bot.side, RankOf());
    }

    // What one unit fetches: a vendor's price, or a listing's proceeds where the market pays more (auction house
    // WA7a, PLAN 3.7: the path's income term); the vendor's alone without a market. Kept per item for the weigh
    [[nodiscard]] double Sell(std::uint32_t item) const
    {
        double const vendor = _world.sellCopper ? _world.sellCopper(item) : 0.0;
        if (_world.market.Empty())
            return vendor;
        auto const [at, added] = _sold.try_emplace(item, vendor);
        if (added)
            at->second = _world.market.SaleOf(item, vendor);
        return at->second;
    }

    [[nodiscard]] bool Plays(std::uint32_t zone) const { return _zones.empty() || _zones.count(zone); }

    [[nodiscard]] std::uint32_t SkillValue(std::uint32_t skill) const
    {
        for (SkillLevel const& level : _skills)
            if (level.skill == skill)
                return level.value;
        return 0;
    }

    [[nodiscard]] std::uint32_t SkillMax(std::uint16_t skill) const
    {
        for (SkillLevel const& level : _skills)
            if (level.skill == skill)
                return level.max;
        return 0;
    }

    [[nodiscard]] bool HeldRecipe(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        for (Recipes::RecipeSource const& source : recipe.items)
            if (_recipeItems.count(source.item) && MayUse(source, also))
                return true;
        return false;
    }

    // Economy EC20: a recipe item no vendor sells the bot, at its typical price at the house (the index's, known
    // anywhere, WA.4: listed or sold there in the window); 0 when it can buy it at a vendor, lacks the standing the
    // item asks (WPC41) or the house has no price for it. The auction buy list's recipe line buys it
    // (AuctionBuyList.h RecipeLines)
    [[nodiscard]] std::uint32_t AuctionRecipeCopper(Recipes::RecipeSource const& source, std::uint32_t also = 0) const
    {
        return CanBuyRecipe(source) || !MayUse(source, also) ? 0u : _world.market.Typical(source.item).unitPrice;
    }

    // The recipe item a learn step was priced at (Learning's offers: a trainer at its fee, a sold item at its price, an
    // item only the house lists at its typical price); 0 when a trainer teaches it at that price, the bot holds the
    // item (fee 0), nobody sells one or a quest teaches it (WPC7b)
    [[nodiscard]] std::uint32_t BoughtRecipeItem(std::uint16_t skill, PathStep const& step) const
    {
        if (step.quest)
            return 0;
        Recipes::Recipe const* recipe = RecipeOf(skill, step.id);
        std::uint32_t const fee = static_cast<std::uint32_t>(step.copper);
        if (!recipe || !fee || (Trains(*recipe) && recipe->trainerCopper <= fee))
            return 0;
        for (Recipes::RecipeSource const& source : recipe->items)
            if (CanBuyRecipe(source) && source.buyCopper == fee)
                return source.item;
        for (Recipes::RecipeSource const& source : recipe->items)
            if (AuctionRecipeCopper(source) == fee)
                return source.item;
        return 0;
    }

    [[nodiscard]] Recipes::Recipe const* RecipeOf(std::uint16_t skill, std::uint32_t spell) const
    {
        if (auto const found = _recipesOf->find(skill); found != _recipesOf->end())
            for (std::size_t const position : found->second)
                if (_world.index.Recipes()[position].spell == spell)
                    return &_world.index.Recipes()[position];
        return nullptr;
    }

    // The known recipe with the lowest spell id that makes an item, at the bot's skill; one with a wait only where no
    // other makes it (WPC42)
    [[nodiscard]] Recipes::Recipe const* KnownMaker(std::uint32_t item) const
    {
        Recipes::Recipe const* best = nullptr;
        for (std::size_t const position : _world.index.MadeBy(item))
        {
            Recipes::Recipe const& recipe = _world.index.Recipes()[position];
            if (_known.count(recipe.spell) && (!best || std::make_pair(WaitOf(recipe) != 0, recipe.spell) <
                                                            std::make_pair(WaitOf(*best) != 0, best->spell)))
                best = &recipe;
        }
        return best;
    }

    // The known recipe a spell casts on the bot's own gear (a perk, item use WI22e; never a scroll's key)
    [[nodiscard]] Recipes::Recipe const* KnownRecipe(std::uint32_t spell) const
    {
        return _known.count(spell) && !Recipes::IsScrollKey(spell) ? _world.index.RecipeOf(spell) : nullptr;
    }

    // What the bot's uses make a recipe's product worth, value units at the neutral exchange; also: a specialisation it
    // is taken to know (WPC43), without which a piece only its crafter makes is no use
    [[nodiscard]] double UseWorth(Recipes::Recipe const& recipe, std::uint32_t also = 0) const
    {
        double worth = 0.0;
        for (ConsumableWant const& want : _consumables)
            if (recipe.product && want.item == recipe.product && want.wantedStock > want.held)
                worth += static_cast<double>(want.worthCopperEach) * (want.wantedStock - want.held) * _rates.exchange;
        for (UseWant const& want : _uses)
            if ((!want.specialisation || want.specialisation == also) &&
                ((want.item && want.item == recipe.product) || (want.spell && want.spell == recipe.spell)))
                worth +=
                    static_cast<double>(want.worthCopperEach) * _rates.exchange * UseWeight(want.level, _bot.level);
        return worth;
    }

    // The bot uses what a cast makes once: a piece of gear, an enchant on its own (WPC7c: not one a specialist's)
    [[nodiscard]] static bool Uses(UseWant const& want, Recipes::Recipe const& recipe)
    {
        return !want.specialisation &&
               ((want.item && want.item == recipe.product) || (want.spell && want.spell == recipe.spell));
    }

    [[nodiscard]] bool UsedOnce(Recipes::Recipe const& recipe) const
    {
        return std::any_of(_uses.begin(), _uses.end(), [&recipe](UseWant const& want) { return Uses(want, recipe); });
    }

    // The casts that make what UseWorth counts
    [[nodiscard]] double UseCasts(Recipes::Recipe const& recipe) const
    {
        double units = 0.0;
        for (ConsumableWant const& want : _consumables)
            if (recipe.product && want.item == recipe.product && want.wantedStock > want.held)
                units += want.wantedStock - want.held;
        return std::ceil(units / std::max(UnitsPerCast(recipe), 1.0)) +
               static_cast<double>(std::count_if(_uses.begin(), _uses.end(),
                                                 [&recipe](UseWant const& want) { return Uses(want, recipe); }));
    }

    // The group of the consumable the recipe makes (ConsumableWant::group); 0: none
    [[nodiscard]] std::uint32_t GroupOf(Recipes::Recipe const& recipe) const
    {
        for (ConsumableWant const& want : _consumables)
            if (recipe.product && want.item == recipe.product && want.group)
                return want.group;
        return 0;
    }

    // Every tool the recipe asks for is held or has a source
    [[nodiscard]] bool ToolsInReach(Recipes::Recipe const& recipe) const
    {
        Acquired const none;
        return std::all_of(recipe.tools.begin(), recipe.tools.end(),
                           [&](std::uint32_t tool) { return Holds(tool, 0, none) || SourceOf(tool, 0); }) &&
               std::all_of(recipe.toolCategories.begin(), recipe.toolCategories.end(),
                           [&](std::uint32_t category) { return Holds(0, category, none) || SourceOf(0, category); });
    }

    // The slots of a piece the recipe makes for the bot itself (UseWant::slots); 0: none
    [[nodiscard]] std::uint32_t SlotsOf(Recipes::Recipe const& recipe) const
    {
        for (UseWant const& want : _uses)
            if (want.item && want.item == recipe.product)
                return want.slots;
        return 0;
    }

    // What selling a few casts of a product would bring over its materials and casts, at the bot's copper weight. A
    // product the market holds no typical price for fetches what the crafts for sale expect of it, its first lot
    // (SaleProceeds, AH11g), where that beats the vendor (WPC32-3: a young market priced the herbs and no potion, and
    // alchemy's products fetched the vendor's price alone, so no herbalist learned it and no potion was ever listed)
    [[nodiscard]] double IncomeWorth(Recipes::Recipe const& recipe, std::uint32_t at, std::uint32_t also = 0) const
    {
        if (!recipe.product)
            return 0.0;
        if (!(Sell(recipe.product) > 0.0) && !FirstLot(recipe))
            return 0.0;
        std::optional<CastCost> const cost = CastCostOf(recipe, at);
        return cost ? IncomeOf(recipe, *cost, also) : 0.0;
    }

    [[nodiscard]] bool FirstLot(Recipes::Recipe const& recipe) const
    {
        return !_world.market.Empty() && !_world.market.Typical(recipe.product).unitPrice;
    }

    struct CastCost
    {
        double value{0.0};                             // value units: its materials and the cast
        double inputs{0.0};                            // its materials, plain copper (InputCopper)
        std::vector<Recipes::Recipe const*> learns{};  // the recipes to learn for them, their fees left out (WPC50)
    };

    // IncomeWorth at a cast's cost
    [[nodiscard]] double IncomeOf(Recipes::Recipe const& recipe, CastCost const& cost, std::uint32_t also = 0) const
    {
        if (!recipe.product)
            return 0.0;
        double sold = Sell(recipe.product) * UnitsPerCast(recipe, also);
        if (FirstLot(recipe))
            sold = std::max(sold, SaleProceeds(recipe, cost.inputs, also));
        return std::max(0.0, sold * _rates.factor - cost.value) * (WaitOf(recipe) ? 1.0 : INCOME_CASTS);
    }

    // One cast of a recipe with the skill at `at`, its parts by default by every recipe the bot can learn by then,
    // their fees left out; none when a material has no source
    [[nodiscard]] std::optional<CastCost> CastCostOf(Recipes::Recipe const& recipe, std::uint32_t at,
                                                     Makers makers = Makers::Learnable) const
    {
        std::optional<Materials::Bot> scratch;
        Materials::Pricer const pricer(_world.index, MaterialBotAt(recipe.skill, at, makers, scratch));
        CastCost cost{Materials::CastMinutes(static_cast<float>(recipe.castMs)) * _rates.minuteValue, 0.0};
        Materials::Cost parts;
        for (Recipes::ItemCount const& reagent : recipe.reagents)
        {
            Materials::Cost const unit = pricer.UnitCost(reagent.item);
            if (unit.Blocked())
                return std::nullopt;
            cost.value += unit.value * reagent.count;
            cost.inputs += InputCopper(unit, reagent.item) * reagent.count;
            parts.Learns(unit.learns);
        }
        cost.learns = std::move(parts.learns);
        return cost;
    }

    // The recipe with this spell that makes an item
    [[nodiscard]] Recipes::Recipe const* MakerOf(std::uint32_t item, std::uint32_t spell) const
    {
        for (std::size_t const position : _world.index.MadeBy(item))
            if (_world.index.Recipes()[position].spell == spell)
                return &_world.index.Recipes()[position];
        return nullptr;
    }

    // The source of a tool asked for as an item (category 0) or by its totem category, the lowest item id first
    [[nodiscard]] ToolSource const* SourceOf(std::uint32_t item, std::uint32_t category) const
    {
        ToolSource const* found = nullptr;
        for (ToolSource const& source : _world.tools)
            if ((item ? source.item == item : source.category == category) && (!found || source.item < found->item))
                found = &source;
        return found;
    }

    [[nodiscard]] bool Holds(std::uint32_t item, std::uint32_t category, Acquired const& acquired) const
    {
        return item ? _tools.count(item) || acquired.items.count(item)
                    : _categories.count(category) || acquired.categories.count(category);
    }

    // A tool the cast asks for (WR.12, PLAN 3.4): held or got already, else bought from a vendor at its price, else
    // made by a recipe of the profession the bot may learn at this skill (learned first, its own tools bought); false
    // when it has none of these
    template <class CostOf>
    bool GetTool(std::uint32_t item, std::uint32_t category, std::uint16_t skill, std::uint32_t at,
                 Acquired const& acquired, CostOf const& cost, std::uint32_t depth, std::vector<ToolGet>& gets) const
    {
        if (Holds(item, category, acquired))
            return true;
        ToolSource const* source = SourceOf(item, category);
        if (!source)
            return false;
        if (std::any_of(gets.begin(), gets.end(), [source](ToolGet const& got) { return got.item == source->item; }))
            return true;
        ToolGet get;
        get.item = source->item;
        if (source->copper)
        {
            get.copper = source->copper;
            get.fees = source->copper * static_cast<double>(_rates.factor);
            gets.push_back(get);
            return true;
        }
        Recipes::Recipe const* maker = nullptr;
        if (auto const found = _recipesOf->find(skill); depth && found != _recipesOf->end())
            for (std::size_t const position : found->second)
            {
                Recipes::Recipe const& recipe = _world.index.Recipes()[position];
                if (recipe.product == source->item && recipe.effect == Recipes::Effect::Make && !WaitOf(recipe) &&
                    (!maker || recipe.spell < maker->spell))
                    maker = &recipe;
            }
        Learning const learning = maker ? LearnOf(*maker) : Learning{};
        if (!maker || !learning.ok || at < learning.skill)
            return false;
        std::vector<ToolGet> with = gets;
        for (std::uint32_t const tool : maker->tools)
            if (!GetTool(tool, 0, skill, at, acquired, cost, depth - 1, with))
                return false;
        for (std::uint32_t const needed : maker->toolCategories)
            if (!GetTool(0, needed, skill, at, acquired, cost, depth - 1, with))
                return false;
        for (Recipes::ItemCount const& reagent : maker->reagents)
        {
            Materials::Cost const& unit = cost(reagent.item);
            if (unit.Blocked())
                return false;
            get.materials += unit.value * reagent.count;
            get.minutes += unit.minutes * reagent.count;
            get.copper += unit.copperPaid * reagent.count;
            get.parts.insert(get.parts.end(), unit.learns.begin(), unit.learns.end());
        }
        double const castMinutes = Materials::CastMinutes(static_cast<float>(maker->castMs));
        get.maker = maker->spell;
        get.time = castMinutes * _rates.minuteValue;
        get.minutes += castMinutes;
        if (learning.step)
        {
            get.learn = maker->spell;
            get.quest = learning.quest;
            get.learnMinutes = learning.minutes;
            get.fee = learning.fee;
            get.fees = learning.value;
            get.copper += learning.fee;
            get.minutes += learning.minutes;
        }
        with.push_back(get);
        gets = std::move(with);
        return true;
    }

    // One skill-up by a recipe. Its parts are priced by every recipe the bot can learn (cost), the fees not yet paid
    // counted by their share, or by those it has (own), whichever is cheaper (WPC50)
    template <class CostOf, class OwnCostOf>
    bool CraftOption(Recipes::Recipe const& recipe, std::uint32_t at, CostOf const& cost, OwnCostOf const& own,
                     Acquired const& acquired, std::uint32_t points, Option& option) const
    {
        if (!CraftOptionAt(recipe, at, cost, acquired, points, option))
            return false;
        if (std::any_of(option.parts.begin(), option.parts.end(),
                        [](PartLearn const& part) { return part.fee && part.share > 0.0; }))
        {
            Option without;
            if (CraftOptionAt(recipe, at, own, acquired, points, without) && without.value <= option.value)
                option = std::move(without);
        }
        return true;
    }

    template <class CostOf>
    bool CraftOptionAt(Recipes::Recipe const& recipe, std::uint32_t at, CostOf const& cost, Acquired const& acquired,
                       std::uint32_t points, Option& option) const
    {
        if (recipe.effect != Recipes::Effect::Make && recipe.effect != Recipes::Effect::Enchant)
            return false;
        Learning const learning = LearnOf(recipe);
        if (!learning.ok || at < learning.skill)
            return false;
        int const chance = CraftChancePerMille(at, recipe.grey, recipe.yellow, _world.index.Rates());
        if (chance <= 0)
            return false;
        // WPC42: a recipe with a wait is one cast of the whole path, so only where that cast gives the skill-up for
        // certain, and none while its wait runs
        std::uint64_t const wait = WaitOf(recipe);
        if (wait && (chance < PER_MILLE || _cooling.count(wait) || acquired.waits.count(wait)))
            return false;
        // the core refuses a research cast that finds nothing (EC63)
        if (!recipe.discovers.empty() && !CanFind(recipe.discovers, at))
            return false;
        for (std::uint32_t const tool : recipe.tools)
            if (!GetTool(tool, 0, recipe.skill, at, acquired, cost, TOOL_DEPTH, option.tools))
                return false;
        for (std::uint32_t const category : recipe.toolCategories)
            if (!GetTool(0, category, recipe.skill, at, acquired, cost, TOOL_DEPTH, option.tools))
                return false;
        double sold = recipe.product ? Sell(recipe.product) * UnitsPerCast(recipe) : 0;
        // A product no vendor pays for and nobody lists (a vellum, an enchant's scroll) sells as its crafter's first
        // lot (SaleProceeds, AH11g), as IncomeWorth counts it: at nothing, a cold market's scroll is dearer than the
        // gear enchant by its vellum, no enchanter climbs by it, and no scroll is ever listed (WPC35b)
        bool const firstLot = recipe.product && !(sold > 0.0) && !_world.market.Empty() &&
                              !_world.market.Typical(recipe.product).unitPrice;
        double materials = 0.0;
        double minutes = 0.0;
        double copper = 0.0;
        double inputs = 0.0;    // the first lot's materials, plain copper (InputCopper)
        Materials::Cost parts;  // the recipes to learn for the reagents and the tools' (WPC50)
        for (ToolGet const& tool : option.tools)
            parts.Learns(tool.parts);
        for (Recipes::ItemCount const& reagent : recipe.reagents)
        {
            Materials::Cost const& unit = cost(reagent.item);
            if (unit.Blocked())
                return false;
            materials += unit.value * reagent.count;
            minutes += unit.minutes * reagent.count;
            copper += unit.copperPaid * reagent.count;
            parts.Learns(unit.learns);
            if (firstLot)
                inputs += InputCopper(unit, reagent.item) * reagent.count;
        }
        if (firstLot)
            sold = SaleProceeds(recipe, inputs);
        double const cast = Materials::CastMinutes(static_cast<float>(recipe.castMs));
        double const perSkillUp = static_cast<double>(PER_MILLE) / chance;
        option.kind = StepKind::Craft;
        option.id = recipe.spell;
        option.chance = chance;
        option.points = points;
        option.wait = wait;
        option.materials = (materials - sold * _rates.factor) * perSkillUp;
        option.time = cast * _rates.minuteValue * perSkillUp;
        option.copper = (copper - sold) * perSkillUp;
        option.minutes = (minutes + cast) * perSkillUp;
        if (learning.step)
        {
            option.learn = Recipes::CastSpell(recipe.spell);  // a scroll's recipe is learned as its spell (WPC35)
            option.fee = learning.fee;
            option.quest = learning.quest;
            option.learnMinutes = learning.minutes;
            // the price spread over the points the recipe serves, from where it is learned to grey: a skill-up's
            // points carry their shares; a recipe with a wait serves its one skill-up alone (WPC42)
            double const served = std::max<double>(wait                           ? points
                                                   : recipe.grey > learning.skill ? recipe.grey - learning.skill
                                                                                  : 1,
                                                   1);
            option.learnShare = std::min(points / served, acquired.FeeLeft(option.learn));
            option.share = learning.value * option.learnShare;
            option.copper += learning.fee * option.learnShare;
            option.minutes += learning.minutes * option.learnShare;
        }
        // a part's recipe is paid over the points the option's recipe still serves, once in the whole climb
        for (Recipes::Recipe const* const part : parts.learns)
        {
            std::uint32_t const spell = Recipes::CastSpell(part->spell);
            std::uint32_t const fee = DirectOf(*part).fee;
            double const served = wait || recipe.grey <= at ? points : std::max(recipe.grey - at, points);
            double const share = _world.parts == PartsWay::NoFee ? 0.0 : acquired.FeeLeft(spell) * points / served;
            option.parts.push_back({spell, fee, share});
            option.share += fee * static_cast<double>(_rates.factor) * share;
            option.copper += fee * share;
        }
        // the tools it gets first count in full at this point; the climb has them from here on
        for (ToolGet const& tool : option.tools)
        {
            option.materials += tool.materials;
            option.time += tool.time;
            option.share += tool.fees;
            option.copper += tool.copper;
            option.minutes += tool.minutes;
        }
        option.value = option.materials + option.time + option.share;
        return true;
    }

    void GatherOptions(std::uint16_t skill, std::uint32_t at, std::uint32_t points, std::vector<Option>& options) const
    {
        auto const add =
            [&](StepKind kind, std::uint32_t id, std::uint32_t zone, int chance, double minutes, double sold)
        {
            if (chance <= 0)
                return;
            auto const risk = _bot.risks.find(zone);
            double const minuteCost =
                Materials::MinuteCost(risk == _bot.risks.end() ? _bot.anyZone : risk->second, _rates);
            if (minuteCost < 0.0)
                return;
            double const perSkillUp = static_cast<double>(PER_MILLE) / chance;
            Option option;
            option.kind = kind;
            option.id = id;
            option.zone = zone;
            option.chance = chance;
            option.points = points;
            option.time = minutes * minuteCost * perSkillUp;
            option.materials = -sold * _rates.factor * perSkillUp;
            option.copper = -sold * perSkillUp;
            option.minutes = minutes * perSkillUp;
            option.value = option.materials + option.time;
            options.push_back(option);
        };
        if (auto const found = _nodesOf.find(skill); found != _nodesOf.end())
            for (NodeKind const& kind : found->second)
                if (Plays(kind.zone) && at >= kind.reqSkill)
                    add(StepKind::Gather, kind.entry, kind.zone,
                        GatherChancePerMille(at, kind.reqSkill, skill, _world.index.Rates()),
                        kind.spacing / (std::max(_rates.runSpeed, 1.0f) * Planner::Goals::SECONDS_PER_MINUTE) +
                            Planner::Goals::GATHER_MINUTES,
                        kind.sellCopper);
        if (skill == static_cast<std::uint16_t>(ProfessionRules::Skill::Skinning))
            for (Skinnable const& creature : _world.skinnables)
                if (Plays(creature.zone) && at >= SkinRequirement(creature.level))
                    add(StepKind::Skin, creature.level, creature.zone,
                        GatherChancePerMille(at, SkinRequirement(creature.level), skill, _world.index.Rates()),
                        creature.minutesPerKill, creature.copperPerSkin);
        if (skill == static_cast<std::uint16_t>(ProfessionRules::Skill::Fishing))
            for (Water const& water : _world.waters)
                if (Plays(water.zone))
                    add(StepKind::Fish, 0, water.zone, FishChancePerMille(at), water.minutesPerCast, 0.0);
    }

    // The lower value per point wins; equal values go to the lower kind, id and zone (whatever the order of the lists)
    [[nodiscard]] bool Better(Option const& a, Option const& b) const
    {
        double const left = a.value * b.points;
        double const right = b.value * a.points;
        if (left != right)
            return left < right;
        return std::tie(a.kind, a.id, a.zone) < std::tie(b.kind, b.id, b.zone);
    }

    // A climb under way: its stretch so far, the skill's cap, where it stands, the recipes learned and the tools got
    struct Climbing
    {
        Stretch stretch;
        std::uint32_t max{0};
        std::uint32_t at{0};
        std::set<std::uint32_t> learned;
        Acquired acquired;
    };

    // More points than one climb may take (Reason::Bound)
    static bool Beyond(std::uint32_t from, std::uint32_t to)
    {
        return to > MAX_POINTS || to - std::min(from, to) > MAX_POINTS;
    }

    [[nodiscard]] Climbing StartClimb(std::uint16_t skill, std::uint32_t from, std::uint32_t to) const
    {
        Climbing climb;
        climb.stretch.skill = skill;
        climb.stretch.from = from;
        climb.stretch.to = to;
        climb.max = SkillMax(skill);
        climb.at = from;
        return climb;
    }

    // One turn of a climb below its end: the next rank at the cap, else the next skill-up; false when it is blocked
    // (the stretch says why). Its end reads only as the cap of a skill-up's points
    bool ClimbOn(Climbing& climb, std::uint16_t skill, std::vector<Recipes::Rung> const& ladder, std::uint32_t to) const
    {
        Stretch& stretch = climb.stretch;
        std::uint32_t& max = climb.max;
        std::uint32_t& at = climb.at;
        std::set<std::uint32_t>& learned = climb.learned;
        Acquired& acquired = climb.acquired;
        if (at >= max)
        {
            Recipes::Rung const* next = nullptr;
            for (Recipes::Rung const& rung : ladder)
                if (rung.cap > max && (!next || rung.cap < next->cap))
                    next = &rung;
            Reason const stop = !next || !MayLearn(next->spell) ? Reason::Locked
                                : _bot.level < next->reqLevel   ? Reason::Level
                                                                : Reason::Open;
            if (stop != Reason::Open)
            {
                stretch.reason = stop;
                stretch.blockedAt = at;
                return false;
            }
            AddPurchase(stretch, StepKind::Rank, next->spell, at, next->copper);
            double const fee = next->copper * static_cast<double>(_rates.factor);
            stretch.cost.fees += fee;
            stretch.copper += next->copper;
            max = next->cap;
            return true;
        }
        // a skill-up's points stop at the cap and, for the stretch's costs, at its end: a last skill-up that climbs
        // past it counts the stretch's points (the fee's share), its casts in full
        Option option;
        if (!Best(skill, at, option, acquired, std::min(max, to)))
        {
            stretch.reason = Reason::NoSource;
            stretch.blockedAt = at;
            return false;
        }
        if (option.wait)
            acquired.waits.insert(option.wait);
        if (option.learn && learned.insert(option.learn).second)
            AddPurchase(stretch, StepKind::Learn, option.learn, at, option.fee, option.quest, option.learnMinutes);
        // WPC50: the recipes its parts need are learned here too: needs of the path, and makers of what it wants
        if (_world.parts != PartsWay::NoNeed)
            for (PartLearn const& part : option.parts)
                if (learned.insert(part.spell).second)
                    AddPurchase(stretch, StepKind::Learn, part.spell, at, part.fee);
        Pay(acquired, option);
        // a missing tool is a step of its own before the cast: bought (no casts) or made (one cast)
        double toolCopper = 0.0;
        double toolMinutes = 0.0;
        double toolValue = 0.0;
        for (ToolGet const& tool : option.tools)
        {
            if (tool.learn && learned.insert(tool.learn).second)
                AddPurchase(stretch, StepKind::Learn, tool.learn, at, tool.fee, tool.quest, tool.learnMinutes);
            PathStep got;
            got.kind = StepKind::Tool;
            got.id = tool.item;
            got.from = at;
            got.to = at;
            got.casts = tool.maker ? 1.0 : 0.0;
            got.copper = tool.copper;
            got.minutes = tool.minutes;
            got.value = tool.Value();
            stretch.steps.push_back(got);
            Acquire(acquired, tool.item);
            toolCopper += tool.copper;
            toolMinutes += tool.minutes;
            toolValue += tool.Value();
        }
        PathStep* step = stretch.steps.empty() ? nullptr : &stretch.steps.back();
        if (!step || step->kind != option.kind || step->id != option.id || step->zone != option.zone || step->to != at)
        {
            stretch.steps.push_back({option.kind, option.id, at, at, 0.0, 0.0, 0.0, 0.0, option.zone});
            step = &stretch.steps.back();
        }
        step->to = at + option.points;
        step->casts += option.Casts();
        step->copper += option.copper - toolCopper;
        step->minutes += option.minutes - toolMinutes;
        step->value += option.value - toolValue;
        stretch.cost.materials += option.materials;
        stretch.cost.time += option.time;
        stretch.cost.fees += option.share;
        stretch.copper += option.copper;
        stretch.minutes += option.minutes;
        at += option.points;  // the chance is taken at each skill the bot passes through (WR29)
        return true;
    }

    // Whether a climb's next turn, its points capped at a nearer end, gives other points than capped at the farther
    // one: the only way a climb's end reaches its turn (Options reads it as Points' cap; a rank turn reads none)
    [[nodiscard]] bool Diverges(Climbing const& climb, std::uint32_t to, std::uint32_t farTo) const
    {
        std::uint32_t const nearCap = std::min(climb.max, to);
        std::uint32_t const farCap = std::min(climb.max, farTo);
        return Points(true, climb.at, nearCap) != Points(true, climb.at, farCap) ||
               Points(false, climb.at, nearCap) != Points(false, climb.at, farCap);
    }

    // Climb's stretch for each milestone (ascending) from one climb to the farthest within the bound (LG20): a
    // milestone the climb has reached takes the climb so far; one whose cap gives the next turn other points finishes
    // on a copy of the climb (its capped last skill-ups); a blocked turn ends every milestone not reached alike
    [[nodiscard]] std::vector<Stretch> ClimbMilestones(
        std::uint16_t skill, std::uint32_t from,
        std::vector<std::tuple<std::uint32_t, Milestone, std::uint32_t>> const& milestones) const
    {
        std::vector<Stretch> stretches(milestones.size());
        std::vector<std::size_t> open;  // the milestones one climb serves, lowest first
        for (std::size_t index = 0; index < milestones.size(); ++index)
        {
            std::uint32_t const to = std::get<0>(milestones[index]);
            if (_world.climb == ClimbWay::Each || Beyond(from, to))
                stretches[index] = Climb(skill, from, to);
            else
                open.push_back(index);
        }
        if (open.empty())
            return stretches;
        std::uint32_t const farTo = std::get<0>(milestones[open.back()]);
        Climbing climb = StartClimb(skill, from, farTo);
        std::vector<Recipes::Rung> const ladder = _world.index.Ladder(skill);
        auto const settle = [&stretches, &milestones](std::size_t index, Stretch stretch)
        {
            stretch.to = std::get<0>(milestones[index]);
            stretches[index] = std::move(stretch);
        };
        // a milestone diverges no later than every farther one (a nearer cap gives as few points or fewer), so the
        // lowest open one is the only one to test before each turn
        std::size_t next = 0;
        while (next < open.size())
        {
            std::uint32_t const to = std::get<0>(milestones[open[next]]);
            if (climb.at >= to)
                settle(open[next++], climb.stretch);
            else if (to != farTo && _world.climb != ClimbWay::FarCap && Diverges(climb, to, farTo))
            {
                Climbing own = climb;
                while (own.at < to)
                    if (!ClimbOn(own, skill, ladder, to))
                        break;
                settle(open[next++], std::move(own.stretch));
            }
            else if (!ClimbOn(climb, skill, ladder, farTo))
                for (; next < open.size(); ++next)
                    settle(open[next], climb.stretch);
        }
        return stretches;
    }

    static void AddPurchase(Stretch& stretch, StepKind kind, std::uint32_t spell, std::uint32_t at,
                            std::uint32_t copper, std::uint32_t quest = 0, double minutes = 0.0)
    {
        PathStep step;
        step.kind = kind;
        step.id = spell;
        step.from = at;
        step.to = at;
        step.copper = copper;
        step.quest = quest;
        step.minutes = minutes;
        stretch.steps.push_back(step);
    }

    PathBot const& _bot;
    PathWorld const& _world;
    Materials::Rates _rates;  // the bot's rates
    std::set<std::uint32_t> _known;
    std::set<std::uint64_t> _cooling;  // the waits that run (WPC42)
    std::set<std::uint32_t> _recipeItems;
    std::set<std::uint32_t> _tools;
    std::set<std::uint32_t> _categories;
    std::set<std::uint32_t> _zones;
    std::map<std::uint32_t, std::uint32_t> _held;
    std::vector<ConsumableWant> _consumables;
    std::vector<UseWant> _uses;
    std::vector<SkillLevel> _skills;
    // positions in the index's recipes by skill: the index's tables (LG21) or the weigher's own
    std::map<std::uint16_t, std::vector<std::size_t>> _ownRecipesOf;
    std::map<std::uint16_t, std::vector<std::size_t>> const* _recipesOf{&_ownRecipesOf};
    std::map<std::uint16_t, std::vector<NodeKind>> _nodesOf;  // by zone and entry
    mutable std::unordered_map<std::uint32_t, double> _sold;  // Sell's answers with a market
    mutable std::vector<std::optional<Learning>> _learnings;  // LearnOf's, by the recipe's position (LG20)
    mutable std::vector<std::optional<Learning>> _directs;    // DirectOf's, alike (WPC50)
    mutable std::map<std::pair<std::uint16_t, Makers>, Materials::Bot> _materialBots;  // MaterialBotAt's (LG20)
    // WPC7b: the bills by quest and line, and the bot, its pricer and the prices they are worked out with
    mutable std::map<std::pair<std::uint32_t, std::uint16_t>, QuestBill::Bill> _bills;
    mutable std::set<std::uint32_t> _billKnown;
    mutable std::optional<Materials::Bot> _billBot;
    mutable std::optional<Materials::Pricer> _billPricer;
    mutable std::unordered_map<std::uint32_t, QuestBill::Price> _handInPrices;
};

// The skill path of a bot: every stretch weighed, the one taken, its needs, wants and crafts
inline Path Weigh(PathBot const& bot, PathWorld const& world) { return Weigher(bot, world).Weigh(); }

// The stretches of the listed skills only, over the bot's full skill set (LG21; Weigher::WeighOnly)
inline Path WeighOnly(PathBot const& bot, PathWorld const& world, std::vector<std::uint16_t> const& skills)
{
    return Weigher(bot, world).WeighOnly(skills);
}

// The crafts for the bot's next stop, in the order of claims
inline std::vector<Craft> NextCasts(Path const& path, PathBot const& bot, PathWorld const& world)
{
    return Weigher(bot, world).Claim(path).queue;
}
}  // namespace SkillPath

#endif
