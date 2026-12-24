/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the skill path (src/Ai/World/Rpg/SkillPathRules.h, professions plan WR10, PLAN 3.8): the
// engine's chances of a skill point, a hand fixture per invariant, a seeded search over random recipe tables, bags,
// skills, gold and zone risks that counts the violations of each invariant, and on the dumped fixture
// (tests/fixtures/recipe-index-dump.txt) the decisions of sample bots and each profession's cheapest path from 1 to
// 300. The tables go to a file (argv[2], else skill-path-printed.md in the temp folder); the console gets summaries.
// WR29: the economy reference's skill stretch as fixed values (economy-cases.h), the search at stock rates and at ours
// with the fourteenth invariant (higher rates never make a stretch dearer); argv[3] "ours" prints the fixture's
// decisions and paths at our rates (the skill-gain step and chances; the yields stay those the fixture was dumped at).
// Auction house WA7b: the crafts for sale, the last claim (a hand case, and invariants 15-17 of the search under a
// market for each random world's items). AH11g: a product nobody lists priced by its first lot (CheckFirstLot).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

#include "AuctionBuyList.h"
#include "CatchUpRules.h"
#include "GearWorthRules.h"
#include "ItemWorthRules.h"
#include "MaterialRules.h"
#include "PortableRandom.h"
#include "ProfessionRules.h"
#include "QuestBill.h"
#include "RecipeIndex.h"
#include "RecipeTerms.h"
#include "ScrollWorthRules.h"
#include "SessionRules.h"
#include "SkillPathBridge.h"
#include "SkillPathRules.h"
#include "SkillPathTypes.h"
#include "SkillPathUpgrades.h"
#include "economy-cases.h"
#include "profession-quest-rows.h"

using namespace SkillPath;
using Recipes::DropKind;
using Recipes::DropRow;
using Recipes::ItemCount;
using Recipes::ItemFact;
using Recipes::NodeRow;
using Recipes::Process;
using Recipes::Recipe;
using Recipes::RecipeIndex;
using Recipes::RecipeSource;
using Recipes::Rung;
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

// Economy 2 ED8a: a catch-up trip goes to a zone the bot plays before a nearer strange one (EC.11)
void CheckPlayedZones()
{
    constexpr std::uint32_t HOME = 10, LOW = 20, FOE = 30, HIGH = 40;
    constexpr std::uint16_t MINING = 186;
    constexpr std::uint32_t LEVEL = 25;
    // zone, low, high, map, open
    std::vector<SkillPathBridge::ZoneBracket> const zones = {{HOME, 20, 30, 0, true},
                                                             {LOW, 5, 15, 0, true},
                                                             {FOE, 5, 15, 0, false},
                                                             {HIGH, LEVEL + 10, LEVEL + 20, 0, true}};
    auto const spot = [](std::uint32_t zone, std::uint32_t required, float x)
    {
        CatchUp::Spot made;
        made.skill = MINING;
        made.required = required;
        made.zone = zone;
        made.at = {x, 0.0f, 0.0f};
        return made;
    };
    SessionRules::SkillState line;
    line.skill = MINING;
    line.value = 1;
    line.max = 75;
    line.reference = 70;
    line.nodesAboveShare = 1.0f;
    CatchUp::Input in;
    in.zone = HOME;
    in.runSpeed = 7.0f;
    in.lines = {line};
    in.spots = {spot(HOME, 65, 500.0f), spot(FOE, 1, 1000.0f), spot(HIGH, 1, 2000.0f), spot(LOW, 1, 4000.0f)};
    std::vector<CatchUp::Plan> const nearest = CatchUp::Plans(in);
    Check(nearest.size() == 1 && nearest[0].zone == FOE, "ED8a control: without played zones the nearest wins");
    in.played = SkillPathBridge::PlayedZones(zones, LEVEL);
    std::vector<CatchUp::Plan> const plans = CatchUp::Plans(in);
    Check(plans.size() == 1 && plans[0].zone == LOW && plans[0].tier == CatchUp::Tier::Played,
          "ED8a: a played zone wins over a nearer zone of the other side and over one too high (zone " +
              std::to_string(plans.empty() ? 0 : plans[0].zone) + ")");
    Check(in.played == std::vector<std::uint32_t>{HOME, LOW}, "ED8a: the own side's zones, lower ones too");
}

bool Near(double a, double b) { return std::abs(a - b) <= 1e-6 * std::max(1.0, std::abs(b)); }
bool NotAbove(double a, double b) { return a <= b + 1e-6 * std::max(1.0, std::abs(b)); }

std::uint16_t Id(Skill skill) { return static_cast<std::uint16_t>(skill); }

constexpr std::uint16_t SMITH = static_cast<std::uint16_t>(Skill::Blacksmithing);
constexpr std::uint16_t MINER = static_cast<std::uint16_t>(Skill::Mining);
constexpr std::uint32_t SEED = 20261120;
constexpr int SEARCH_WORLDS = 1200;
constexpr int QUEST_WORLDS = 400;                  // the quest worlds the older invariants are checked on too
constexpr int HAND_IN_WORLDS = 6 * SEARCH_WORLDS;  // about one in 1,200 has a second quest worth it
constexpr int INVARIANTS = 37;

// ---- a world: the records of an index and the facts the path asks for ----
struct World
{
    std::vector<Recipe> recipes;
    std::vector<Rung> rungs;
    std::vector<Process> processes;
    std::vector<ItemFact> items;
    std::vector<VendorRow> vendors;
    std::vector<NodeRow> nodes;
    std::map<std::uint32_t, double> sell;
    std::set<std::uint32_t> locked;
    std::vector<Skinnable> skinnables;
    std::vector<Water> waters;
    std::vector<ToolSource> tools;
    Recipes::ServerRates rates;                              // the server's (WR29); default: stock
    std::vector<Recipes::QuestSource> quests;                // WPC7b: the quests that teach and those before them
    std::map<std::uint32_t, QuestBill::Work> work{};         // what the quest index says of them
    std::vector<Recipes::Specialisation> specialisations{};  // WPC43
    std::vector<Recipes::ExtraItem> extras{};
    std::vector<Recipes::Book> books{};  // WPC46

    [[nodiscard]] RecipeIndex Index() const
    {
        RecipeIndex index = RecipeIndex::FromRecords(recipes, rungs, processes, items, vendors, nodes, {}, books);
        index.SetRates(rates);
        if (!quests.empty())
            index.SetQuests(quests);
        if (!specialisations.empty())
            index.SetSpecialisations(specialisations, extras);
        return index;
    }
};

PathWorld WorldOf(RecipeIndex const& index, World const& world)
{
    auto const mayLearn = [&world](std::uint32_t spell) { return !world.locked.count(spell); };
    auto const sellCopper = [&world](std::uint32_t item)
    {
        auto const found = world.sell.find(item);
        return found == world.sell.end() ? 0.0 : found->second;
    };
    PathWorld made{index, mayLearn, sellCopper, world.skinnables, world.waters, world.tools, {}, {}};
    if (!world.quests.empty())
        made.questWork = [&world](std::uint32_t quest)
        {
            auto const found = world.work.find(quest);
            return found == world.work.end() ? QuestBill::Work{} : found->second;
        };
    return made;
}

// A market for a world (WA7b): three of four items priced from a hash of the item (nothing drawn from the search's
// generator), at one to five times its sell price plus up to 40 copper, sold steadily: 10 sales in 24 listing hours
// (AH5's record)
Market::View SaleMarket(World const& world)
{
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    for (ItemFact const& fact : world.items)
    {
        std::uint32_t const hash = fact.id * 2654435761u;
        if ((hash >> 28) % 4 == 0)
            continue;
        auto const sell = world.sell.find(fact.id);
        double const copper = sell == world.sell.end() ? 0.0 : sell->second;
        AuctionIndex::TypicalPrice& typical = snapshot->items[fact.id].typical;
        typical.unitPrice = static_cast<std::uint32_t>(copper) * (1 + (hash >> 24) % 5) + (hash >> 16) % 40 + 1;
        typical.sample = 10;
        typical.weight = 10.0;
        snapshot->items[fact.id].record = {10.0, 24.0};
    }
    return {snapshot, {}, {}, {}};
}

Recipe MakeRecipe(std::uint16_t skill, std::uint32_t spell, std::uint32_t product, std::vector<ItemCount> reagents,
                  std::uint32_t yellow, std::uint32_t grey, std::uint32_t castMs)
{
    Recipe recipe;
    recipe.skill = skill;
    recipe.spell = spell;
    recipe.name = "recipe " + std::to_string(spell);
    recipe.minRank = 1;
    recipe.yellow = yellow;
    recipe.grey = grey;
    recipe.acquire = Recipes::ACQUIRE_ON_SKILL_VALUE;
    recipe.effect = Recipes::Effect::Make;
    recipe.product = product;
    recipe.productCount = 1;
    recipe.castMs = castMs;
    recipe.reagents = std::move(reagents);
    return recipe;
}

void Trainer(Recipe& recipe, std::uint32_t rank, std::uint32_t copper, std::uint32_t level = 0)
{
    recipe.acquire = 0;
    recipe.trainers = 1;
    recipe.trainerRank = rank;
    recipe.trainerCopper = copper;
    recipe.trainerLevel = level;
}

std::vector<Rung> Ladder(std::uint16_t skill, std::uint32_t firstSpell)
{
    std::vector<Rung> ladder;
    std::uint32_t const caps[] = {75, 150, 225, 300};
    std::uint32_t const copper[] = {10, 500, 5000, 50000};
    std::uint32_t const levels[] = {0, 10, 20, 35};
    for (std::size_t i = 0; i < std::size(caps); ++i)
    {
        Rung rung;
        rung.skill = skill;
        rung.spell = firstSpell + static_cast<std::uint32_t>(i);
        rung.name = "rank " + std::to_string(i + 1);
        rung.cap = caps[i];
        rung.step = static_cast<std::uint32_t>(i + 1);
        rung.trainers = 1;
        rung.copper = copper[i];
        rung.reqSkill = i ? skill : 0;
        rung.reqRank = i ? caps[i - 1] - 25 : 0;
        rung.reqLevel = levels[i];
        ladder.push_back(rung);
    }
    return ladder;
}

ItemFact Fact(std::uint32_t id)
{
    ItemFact fact;
    fact.id = id;
    fact.known = true;
    fact.name = "item " + std::to_string(id);
    return fact;
}

// ---- the hand world ----
constexpr std::uint32_t ORE = 2770;
constexpr std::uint32_t BAR = 2840;
constexpr std::uint32_t STONE = 2835;
constexpr std::uint32_t THREAD = 2320;
constexpr std::uint32_t HIDE = 9990;
constexpr std::uint32_t SHARP = 2862;
constexpr std::uint32_t BRACERS = 2853;
constexpr std::uint32_t AXE = 3488;
constexpr std::uint32_t BELT = 9991;
constexpr std::uint32_t HELM = 9992;
constexpr std::uint32_t SMELT = 2657;
constexpr std::uint32_t R_SHARP = 2660;
constexpr std::uint32_t R_BRACERS = 2663;
constexpr std::uint32_t R_AXE = 3293;
constexpr std::uint32_t R_BELT = 9001;
constexpr std::uint32_t R_HELM = 9002;
constexpr std::uint32_t SAFE_ZONE = 12;

World HandWorld()
{
    World world;
    world.recipes = {
        MakeRecipe(MINER, SMELT, BAR, {{ORE, 1}}, 25, 70, 1500),
        MakeRecipe(SMITH, R_SHARP, SHARP, {{STONE, 1}}, 15, 55, 1500),
        MakeRecipe(SMITH, R_BRACERS, BRACERS, {{BAR, 2}}, 20, 60, 2000),
        MakeRecipe(SMITH, R_AXE, AXE, {{BAR, 2}, {THREAD, 1}}, 75, 115, 3000),
        MakeRecipe(SMITH, R_BELT, BELT, {{HIDE, 1}}, 40, 80, 1500),
        MakeRecipe(SMITH, R_HELM, HELM, {{THREAD, 1}}, 90, 130, 1500),
    };
    Trainer(world.recipes[3], 35, 250);
    Trainer(world.recipes[5], 50, 100);
    world.rungs = Ladder(SMITH, 2018);
    for (Rung const& rung : Ladder(MINER, 2575))
        world.rungs.push_back(rung);
    for (std::uint32_t const id : {ORE, BAR, STONE, THREAD, HIDE, SHARP, BRACERS, AXE, BELT, HELM})
        world.items.push_back(Fact(id));
    world.vendors = {{THREAD, 50, 5, 3, 0}, {STONE, 5, 1, 1, 0}};
    world.nodes = {{SAFE_ZONE, MINER, 1, 1731, 40, 60.0f, ORE, 2.0},
                   {SAFE_ZONE, MINER, 1, 1731, 40, 60.0f, STONE, 1.0}};
    return world;
}

PathBot HandBot()
{
    PathBot bot;
    bot.level = 20;
    bot.cls = ProfessionRules::WARRIOR;
    bot.money = 100000;
    bot.rates.exchange = 1.0f;
    bot.rates.factor = 1.0f;
    bot.rates.minuteValue = 100.0f;
    bot.skills = {{SMITH, 1, 75}, {MINER, 100, 150}};
    return bot;
}

Stretch const* Find(Path const& path, std::uint16_t skill, std::uint32_t to)
{
    for (Stretch const& stretch : path.weighed)
        if (stretch.skill == skill && stretch.to == to)
            return &stretch;
    return nullptr;
}

std::string Describe(Path const& path)
{
    std::ostringstream out;
    out << std::setprecision(9) << path.chosen << '/' << static_cast<int>(path.reason) << ':';
    for (Stretch const& stretch : path.weighed)
    {
        out << '[' << stretch.skill << ' ' << stretch.from << '-' << stretch.to << ' '
            << static_cast<int>(stretch.reason) << ' ' << stretch.netWorth << ' ' << stretch.copper;
        for (PathStep const& step : stretch.steps)
        {
            out << ' ' << static_cast<int>(step.kind) << ':' << step.id << ':' << step.from << '-' << step.to;
            if (step.quest)
                out << " by " << step.quest;
        }
        out << ']';
    }
    for (Purchase const& need : path.needs)
        out << " n" << need.spell;
    for (Want const& want : path.wants)
        out << " w" << want.item << 'x' << want.count;
    for (Craft const& craft : path.queue)
        out << " q" << craft.spell << 'x' << craft.casts;
    if (path.quest.id)
        out << " quest " << path.quest.id << " first " << path.quest.firstId << (path.quest.ready ? " ready" : "");
    return out.str();
}

// ---- logic cost LG20: one climb per skill against a climb per milestone (the old way), field for field ----
struct EachTally
{
    int paths = 0;            // weighs held against the old way
    int equal = 0;            // of them, the same Path field for field
    int mutantDiffers = 0;    // weighs whose mutant (the capped last skill-ups left out) differs from the old way
    int cappedLast = 0;       // stretches the mutant gets wrong: their last skill-up stops inside the farthest's
    int boundary = 0;         // nearer stretches the mutant gets right: the farthest climb's skill-up ends at them
    int rankAtMilestone = 0;  // nearer stretches at whose end the farthest climb buys a rank
    int ranks = 0;            // stretches that buy a rank
    int tools = 0;            // stretches that get a tool on the way
    int eight = 0;            // skills weighed at MAX_STRETCHES milestones
    int climbs = 0;           // weighs of a bot with a session's climb (PathBot::climbs) or any stretch
    int twoSkills = 0;        // weighs with stretches of two skills or more
    std::map<Reason, int> blocked;  // nearer stretches blocked below a farther milestone, by reason
    int bigWeighs = 0;              // weighs over the recipe index dump (a reading, no check): their times
    double sharedSeconds = 0.0;
    double eachSeconds = 0.0;
};
EachTally eachTally;
constexpr std::size_t BIG_INDEX = 1000;  // recipes: the dump's index, not a generated world

template <class T>
void Same(std::string& diff, std::string const& where, T const& a, T const& b)
{
    if (!diff.empty())
        return;
    bool same = a == b;
    if constexpr (std::is_floating_point_v<T>)
        same = same || (std::isnan(a) && std::isnan(b));
    if (!same)
        diff = where;
}

std::string StretchDiff(Stretch const& a, Stretch const& b)
{
    std::string diff;
    Same(diff, "skill", a.skill, b.skill);
    Same(diff, "from", a.from, b.from);
    Same(diff, "to", a.to, b.to);
    Same(diff, "milestone", a.milestone, b.milestone);
    Same(diff, "milestoneId", a.milestoneId, b.milestoneId);
    Same(diff, "brings.useSoon", a.brings.useSoon, b.brings.useSoon);
    Same(diff, "brings.recipesHeld", a.brings.recipesHeld, b.brings.recipesHeld);
    Same(diff, "brings.access", a.brings.access, b.brings.access);
    Same(diff, "brings.income", a.brings.income, b.brings.income);
    Same(diff, "cost.materials", a.cost.materials, b.cost.materials);
    Same(diff, "cost.time", a.cost.time, b.cost.time);
    Same(diff, "cost.fees", a.cost.fees, b.cost.fees);
    Same(diff, "copper", a.copper, b.copper);
    Same(diff, "minutes", a.minutes, b.minutes);
    Same(diff, "nearness", a.nearness, b.nearness);
    Same(diff, "netWorth", a.netWorth, b.netWorth);
    Same(diff, "perMinute", a.perMinute, b.perMinute);
    Same(diff, "reason", a.reason, b.reason);
    Same(diff, "blockedAt", a.blockedAt, b.blockedAt);
    Same(diff, "steps", a.steps.size(), b.steps.size());
    for (std::size_t at = 0; diff.empty() && at < a.steps.size(); ++at)
    {
        PathStep const& left = a.steps[at];
        PathStep const& right = b.steps[at];
        std::string const step = "steps[" + std::to_string(at) + "].";
        Same(diff, step + "kind", left.kind, right.kind);
        Same(diff, step + "id", left.id, right.id);
        Same(diff, step + "from", left.from, right.from);
        Same(diff, step + "to", left.to, right.to);
        Same(diff, step + "casts", left.casts, right.casts);
        Same(diff, step + "copper", left.copper, right.copper);
        Same(diff, step + "minutes", left.minutes, right.minutes);
        Same(diff, step + "value", left.value, right.value);
        Same(diff, step + "zone", left.zone, right.zone);
        Same(diff, step + "quest", left.quest, right.quest);
    }
    return diff;
}

// The first field two paths differ in; empty: the same Path, field for field (doubles to the bit)
std::string PathDiff(Path const& a, Path const& b)
{
    std::string diff;
    Same(diff, "version", a.version, b.version);
    Same(diff, "weighed", a.weighed.size(), b.weighed.size());
    for (std::size_t at = 0; diff.empty() && at < a.weighed.size(); ++at)
        if (std::string const stretch = StretchDiff(a.weighed[at], b.weighed[at]); !stretch.empty())
            diff = "weighed[" + std::to_string(at) + "]." + stretch;
    Same(diff, "chosen", a.chosen, b.chosen);
    Same(diff, "reason", a.reason, b.reason);
    Same(diff, "needs", a.needs.size(), b.needs.size());
    for (std::size_t at = 0; diff.empty() && at < a.needs.size(); ++at)
    {
        std::string const need = "needs[" + std::to_string(at) + "].";
        Same(diff, need + "kind", a.needs[at].kind, b.needs[at].kind);
        Same(diff, need + "spell", a.needs[at].spell, b.needs[at].spell);
        Same(diff, need + "copper", a.needs[at].copper, b.needs[at].copper);
        Same(diff, need + "item", a.needs[at].item, b.needs[at].item);
        Same(diff, need + "skill", a.needs[at].skill, b.needs[at].skill);
        Same(diff, need + "cause", a.needs[at].cause, b.needs[at].cause);
    }
    Same(diff, "wants", a.wants.size(), b.wants.size());
    for (std::size_t at = 0; diff.empty() && at < a.wants.size(); ++at)
    {
        std::string const want = "wants[" + std::to_string(at) + "].";
        Same(diff, want + "item", a.wants[at].item, b.wants[at].item);
        Same(diff, want + "count", a.wants[at].count, b.wants[at].count);
        Same(diff, want + "worthEach", a.wants[at].worthEach, b.wants[at].worthEach);
    }
    Same(diff, "queue", a.queue.size(), b.queue.size());
    for (std::size_t at = 0; diff.empty() && at < a.queue.size(); ++at)
    {
        Craft const& left = a.queue[at];
        Craft const& right = b.queue[at];
        std::string const craft = "queue[" + std::to_string(at) + "].";
        Same(diff, craft + "spell", left.spell, right.spell);
        Same(diff, craft + "casts", left.casts, right.casts);
        Same(diff, craft + "forSkill", left.forSkill, right.forSkill);
        Same(diff, craft + "source", left.source, right.source);
        Same(diff, craft + "forSale", left.forSale, right.forSale);
        Same(diff, craft + "copperEach", left.copperEach, right.copperEach);
        Same(diff, craft + "other", left.other, right.other);
    }
    Same(diff, "second.craft", a.second.craft, b.second.craft);
    Same(diff, "second.gatherer", a.second.gatherer, b.second.gatherer);
    Same(diff, "second.take", a.second.take, b.second.take);
    Same(diff, "second.reason", a.second.reason, b.second.reason);
    Same(diff, "second.craftWorth", a.second.craftWorth, b.second.craftWorth);
    Same(diff, "second.gathererWorth", a.second.gathererWorth, b.second.gathererWorth);
    Same(diff, "second.brings.useSoon", a.second.brings.useSoon, b.second.brings.useSoon);
    Same(diff, "second.brings.recipesHeld", a.second.brings.recipesHeld, b.second.brings.recipesHeld);
    Same(diff, "second.brings.access", a.second.brings.access, b.second.brings.access);
    Same(diff, "second.brings.income", a.second.brings.income, b.second.brings.income);
    Same(diff, "second.money", a.second.money, b.second.money);
    Same(diff, "materials", a.materials.size(), b.materials.size());
    for (std::size_t at = 0; diff.empty() && at < a.materials.size(); ++at)
    {
        Material const& left = a.materials[at];
        Material const& right = b.materials[at];
        std::string const material = "materials[" + std::to_string(at) + "].";
        Same(diff, material + "item", left.item, right.item);
        Same(diff, material + "used", left.used, right.used);
        Same(diff, material + "wanted", left.wanted, right.wanted);
        Same(diff, material + "copperEach", left.copperEach, right.copperEach);
        Same(diff, material + "skill", left.skill, right.skill);
        Same(diff, material + "dueSkill", left.dueSkill, right.dueSkill);
        Same(diff, material + "source", left.source, right.source);
        Same(diff, material + "via", left.via, right.via);
        Same(diff, material + "otherCopperEach", left.otherCopperEach, right.otherCopperEach);
        Same(diff, material + "paidCopperEach", left.paidCopperEach, right.paidCopperEach);
    }
    Same(diff, "useWorth", a.useWorth, b.useWorth);
    Same(diff, "quest.id", a.quest.id, b.quest.id);
    Same(diff, "quest.skill", a.quest.skill, b.quest.skill);
    Same(diff, "quest.worth", a.quest.worth, b.quest.worth);
    Same(diff, "quest.minutes", a.quest.minutes, b.quest.minutes);
    Same(diff, "quest.firstId", a.quest.firstId, b.quest.firstId);
    Same(diff, "quest.ready", a.quest.ready, b.quest.ready);
    for (auto const units : {&PathQuest::lacking, &PathQuest::claimed})
    {
        std::vector<Units> const& left = a.quest.*units;
        std::vector<Units> const& right = b.quest.*units;
        Same(diff, "quest.units", left.size(), right.size());
        for (std::size_t at = 0; diff.empty() && at < left.size(); ++at)
        {
            Same(diff, "quest.units.item", left[at].item, right[at].item);
            Same(diff, "quest.units.units", left[at].units, right[at].units);
        }
    }
    Same(diff, "foodUnits", a.foodUnits, b.foodUnits);
    Same(diff, "session", a.session.size(), b.session.size());
    for (std::size_t at = 0; diff.empty() && at < a.session.size(); ++at)
    {
        SessionRules::SkillState const& left = a.session[at];
        SessionRules::SkillState const& right = b.session[at];
        std::string const state = "session[" + std::to_string(at) + "].";
        Same(diff, state + "skill", left.skill, right.skill);
        Same(diff, state + "value", left.value, right.value);
        Same(diff, state + "max", left.max, right.max);
        Same(diff, state + "reference", left.reference, right.reference);
        Same(diff, state + "nodesAboveShare", left.nodesAboveShare, right.nodesAboveShare);
        Same(diff, state + "crafter", left.crafter, right.crafter);
        Same(diff, state + "productLevelGap", left.productLevelGap, right.productLevelGap);
    }
    return diff;
}

// ---- logic cost LG21: the index's tables and the second profession's subset, against the old ways ----
struct TablesTally
{
    int paths = 0;          // weighs held over the index's tables
    int equal = 0;          // of them, the same Path field for field as the weigher's own tables
    int sharedEqual = 0;    // a second weigher over the same tables object: the same Path
    int staleDiffers = 0;   // weighs whose out-of-date tables (the mutant) differ
    int second = 0;         // states that weigh a second profession (a fresh craft, and gatherers at their first point)
    int secondEqual = 0;    // of them, the same stretches for the skills read as the full weigh gives
    int narrowDiffers = 0;  // states whose subset weighed without the bot's full skill set (the mutant) differs
    int gatherers[4] = {0, 0, 0, 0};  // second weighs with 0, 1, 2 and 3 gatherers
    int held = 0;                     // of them, with other skills held beside the ones read
};
TablesTally tablesTally;

// The stretches of the skills read, from a Path, a Chosen reason read as Open (what FreshOf does)
std::vector<Stretch> StretchesOf(Path const& path, std::vector<std::uint16_t> const& skills)
{
    std::vector<Stretch> stretches;
    for (Stretch const& stretch : path.weighed)
        if (std::find(skills.begin(), skills.end(), stretch.skill) != skills.end())
        {
            stretches.push_back(stretch);
            if (stretches.back().reason == Reason::Chosen)
                stretches.back().reason = Reason::Open;
        }
    return stretches;
}

std::string StretchesDiff(std::vector<Stretch> const& a, std::vector<Stretch> const& b)
{
    if (a.size() != b.size())
        return "stretches " + std::to_string(a.size()) + " against " + std::to_string(b.size());
    for (std::size_t at = 0; at < a.size(); ++at)
        if (std::string const diff = StretchDiff(a[at], b[at]); !diff.empty())
            return "stretch " + std::to_string(at) + ": " + diff;
    return {};
}

// LG21 item 1: a weigh over the index's tables, and a second weigher over the same tables object, against the weigher's
// own tables; and the mutant, tables out of date (the recipes' spell order and the node groups' order reversed)
void CheckTables(Path const& path, PathBot const& bot, PathWorld const& world)
{
    PathWorld shared = world;
    shared.tables = std::make_shared<Tables const>(IndexTables(world.index));
    Path const first = Weigher(bot, shared).Weigh();
    Path const again = Weigher(bot, shared).Weigh();
    std::string const diff = PathDiff(first, path);
    ++tablesTally.paths;
    tablesTally.equal += diff.empty();
    tablesTally.sharedEqual += PathDiff(again, path).empty();
    Check(diff.empty(),
          "LG21: the index's tables weigh as the weigher's own (level " + std::to_string(bot.level) + "): " + diff);
    Check(PathDiff(again, path).empty(), "LG21: a second weigher over the same tables weighs the same");
    auto stale = std::make_shared<Tables>(*shared.tables);
    for (auto& [skill, positions] : stale->recipesOf)
        std::reverse(positions.begin(), positions.end());
    for (auto& [skill, groups] : stale->nodesOf)
    {
        std::reverse(groups.begin(), groups.end());
        for (Tables::NodeGroup& group : groups)
            std::reverse(group.rows.begin(), group.rows.end());
    }
    shared.tables = stale;
    tablesTally.staleDiffers += !PathDiff(Weigher(bot, shared).Weigh(), path).empty();
}

// LG21 item 2: the second profession's weigh. The bot plus a craft it does not hold and, by the state's turn, none, one
// or several gatherers at their first point (SecondOf's `fresh`): only those skills' stretches weighed, against the
// full weigh's stretches of those skills; and the mutant, the same over a bot without its other skills
void CheckSecond(PathBot const& bot, PathWorld const& world)
{
    std::set<std::uint16_t> gathered;
    for (Recipes::NodeRow const& row : world.index.Nodes())
        gathered.insert(row.skill);
    std::set<std::uint16_t> crafts;
    for (Recipes::Recipe const& recipe : world.index.Recipes())
        if (!gathered.count(recipe.skill))
            crafts.insert(recipe.skill);
    if (crafts.empty())
        return;
    std::size_t const turn = static_cast<std::size_t>(tablesTally.second);
    std::vector<std::uint16_t> read{*std::next(crafts.begin(), static_cast<std::ptrdiff_t>(turn % crafts.size()))};
    std::size_t const gatherers = std::min<std::size_t>(turn % 4, gathered.size());
    for (auto at = gathered.begin(); read.size() < 1 + gatherers; ++at)
        read.push_back(*at);
    // the bot as it stands before the second slot: none of the skills read held
    PathBot fresh = bot;
    fresh.skills.erase(std::remove_if(fresh.skills.begin(), fresh.skills.end(), [&read](SkillLevel const& level)
                                      { return std::find(read.begin(), read.end(), level.skill) != read.end(); }),
                       fresh.skills.end());
    for (std::uint16_t const skill : read)
        fresh.skills.push_back({skill, 1, 75});
    Path const full = Weigher(fresh, world).Weigh();
    Path const subset = Weigher(fresh, world).WeighOnly(read);
    std::string const diff = StretchesDiff(StretchesOf(subset, read), StretchesOf(full, read));
    ++tablesTally.second;
    tablesTally.secondEqual += diff.empty();
    ++tablesTally.gatherers[gatherers];
    tablesTally.held += fresh.skills.size() > read.size();
    Check(diff.empty(), "LG21: the second profession's subset weighs as the full weigh (level " +
                            std::to_string(bot.level) + "): " + diff);
    PathBot narrow = fresh;
    narrow.skills.erase(std::remove_if(narrow.skills.begin(), narrow.skills.end(), [&read](SkillLevel const& level)
                                       { return std::find(read.begin(), read.end(), level.skill) == read.end(); }),
                        narrow.skills.end());
    tablesTally.narrowDiffers +=
        !StretchesDiff(StretchesOf(Weigher(narrow, world).WeighOnly(read), read), StretchesOf(full, read)).empty();
}

// LG20's equality: a weigh against the old way (a climb per milestone, nothing kept across calls) in the same world
// and the mutant (the capped last skill-ups left out), which must differ somewhere over the states
void CheckEach(Path const& path, PathBot const& bot, PathWorld const& world)
{
    PathWorld old = world;
    old.climb = ClimbWay::Each;
    auto const started = std::chrono::steady_clock::now();
    Path const reference = Weigher(bot, old).Weigh();
    if (world.index.Recipes().size() > BIG_INDEX)
    {
        auto const between = std::chrono::steady_clock::now();
        Path const again = Weigher(bot, world).Weigh();
        auto const ended = std::chrono::steady_clock::now();
        ++eachTally.bigWeighs;
        eachTally.eachSeconds += std::chrono::duration<double>(between - started).count();
        eachTally.sharedSeconds += std::chrono::duration<double>(ended - between).count();
        Check(PathDiff(again, path).empty(), "LG20: a weigh over the dump repeats itself");
    }
    std::string const diff = PathDiff(path, reference);
    ++eachTally.paths;
    eachTally.equal += diff.empty();
    Check(diff.empty(), "LG20: one climb per skill weighs as a climb per milestone (level " +
                            std::to_string(bot.level) + "): " + diff);
    PathWorld mutant = world;
    mutant.climb = ClimbWay::FarCap;
    Path const cut = Weigher(bot, mutant).Weigh();
    eachTally.mutantDiffers += !PathDiff(cut, reference).empty();
    std::set<std::uint16_t> skills;
    std::size_t run = 0;  // the stretches of the skill weighed so far
    for (std::size_t at = 0; at < reference.weighed.size(); ++at)
    {
        Stretch const& stretch = reference.weighed[at];
        skills.insert(stretch.skill);
        std::size_t last = at;  // the skill's farthest stretch
        while (last + 1 < reference.weighed.size() && reference.weighed[last + 1].skill == stretch.skill)
            ++last;
        run = at && reference.weighed[at - 1].skill == stretch.skill ? run + 1 : 1;
        eachTally.eight += run == MAX_STRETCHES;
        bool const nearer = last != at;
        bool const wrong = at < cut.weighed.size() && !StretchDiff(cut.weighed[at], stretch).empty();
        eachTally.cappedLast += wrong;
        bool const blocked = stretch.reason == Reason::NoSource || stretch.reason == Reason::Locked ||
                             stretch.reason == Reason::Level || stretch.reason == Reason::Bound;
        eachTally.boundary += nearer && !wrong && !blocked && !stretch.steps.empty();
        if (nearer && blocked)
            ++eachTally.blocked[stretch.reason];
        bool rank = false;
        bool tool = false;
        for (PathStep const& step : stretch.steps)
        {
            rank = rank || step.kind == StepKind::Rank;
            tool = tool || step.kind == StepKind::Tool;
        }
        eachTally.ranks += rank;
        eachTally.tools += tool;
        if (nearer)
            for (PathStep const& step : reference.weighed[last].steps)
                if (step.kind == StepKind::Rank && step.from == stretch.to)
                {
                    ++eachTally.rankAtMilestone;
                    break;
                }
    }
    eachTally.climbs += bot.anyStretch || !bot.climbs.empty();
    eachTally.twoSkills += skills.size() >= 2;
    CheckTables(path, bot, world);
    CheckSecond(bot, world);
}

// A weigh held against the old way (LG20)
Path Weighed(PathBot const& bot, PathWorld const& world)
{
    Path path = Weigher(bot, world).Weigh();
    CheckEach(path, bot, world);
    return path;
}

void CheckEachCoverage()
{
    EachTally const& tally = eachTally;
    auto const blocked = [](Reason reason)
    {
        auto const found = eachTally.blocked.find(reason);
        return found == eachTally.blocked.end() ? 0 : found->second;
    };
    std::cout << "LG20 equality: " << tally.equal << " of " << tally.paths
              << " weighs the same Path field for field as a climb per milestone; the mutant (capped last skill-ups "
                 "left out) differs in "
              << tally.mutantDiffers << " weighs, " << tally.cappedLast << " stretches; states: " << tally.boundary
              << " nearer stretches ending at a skill-up's end, " << tally.rankAtMilestone
              << " with a rank bought at their end, " << tally.ranks << " buying a rank, " << tally.tools
              << " getting a tool, blocked below a farther milestone Locked " << blocked(Reason::Locked) << ", Level "
              << blocked(Reason::Level) << ", NoSource " << blocked(Reason::NoSource) << ", Bound "
              << blocked(Reason::Bound) << "; " << tally.eight << " skills at " << MAX_STRETCHES << " milestones, "
              << tally.climbs << " weighs with a session's climb, " << tally.twoSkills << " with two skills or more\n";
    double const weighs = std::max(tally.bigWeighs, 1);
    std::cout << "LG20 reading over the dump's index: " << tally.bigWeighs << " weighs, one climb per skill "
              << std::fixed << std::setprecision(2) << tally.sharedSeconds * 1000.0 / weighs
              << " ms per weigh, a climb per milestone " << tally.eachSeconds * 1000.0 / weighs << " ms\n"
              << std::defaultfloat << std::setprecision(6);
    Check(tally.paths > 0 && tally.equal == tally.paths, "LG20: every weigh is the old way's Path");
    Check(tally.mutantDiffers > 0, "LG20: the mutant (the capped last skill-ups left out) fails the equality");
    Check(tally.boundary > 0, "LG20: the states hold a milestone at a skill-up's end");
    Check(tally.rankAtMilestone > 0, "LG20: the states hold a rank bought at a nearer milestone");
    Check(tally.tools > 0, "LG20: the states hold a tool got on the way");
    for (Reason const reason : {Reason::Locked, Reason::Level, Reason::NoSource, Reason::Bound})
        Check(blocked(reason) > 0, "LG20: the states hold a climb blocked below a farther milestone (reason " +
                                       std::to_string(static_cast<int>(reason)) + ")");
    Check(tally.eight > 0, "LG20: the states hold a skill at eight milestones");
    Check(tally.climbs > 0, "LG20: the states hold a session's climb");
    Check(tally.twoSkills > 0, "LG20: the states hold a bot with two skills");
    TablesTally const& tables = tablesTally;
    std::cout << "LG21 equality: " << tables.equal << " of " << tables.paths
              << " weighs over the index's tables give the same Path field for field, " << tables.sharedEqual
              << " of a second weigher over the same tables; out-of-date tables (the mutant) differ in "
              << tables.staleDiffers << " weighs; " << tables.secondEqual << " of " << tables.second
              << " second-profession weighs give the full weigh's stretches of the skills read (" << tables.held
              << " beside other held skills; with 0, 1, 2, 3 gatherers: " << tables.gatherers[0] << ", "
              << tables.gatherers[1] << ", " << tables.gatherers[2] << ", " << tables.gatherers[3]
              << "); the subset over a bot without its other skills (the mutant) differs in " << tables.narrowDiffers
              << "\n";
    Check(tables.paths > 0 && tables.equal == tables.paths && tables.sharedEqual == tables.paths,
          "LG21: every weigh over the index's tables is the weigher's own Path");
    Check(tables.staleDiffers > 0, "LG21: out-of-date tables (the mutant) fail the equality");
    Check(tables.second > 0 && tables.secondEqual == tables.second,
          "LG21: every second-profession weigh gives the full weigh's stretches");
    // the generated worlds have two gatherer skills at most (the fourth number of gatherers is the real index's)
    for (int const count : {tables.gatherers[0], tables.gatherers[1], tables.gatherers[2]})
        Check(count > 0, "LG21: the states hold a second weigh with none, one and several gatherers");
    Check(tables.held > 0, "LG21: the states hold a second weigh beside other held skills");
    Check(tables.narrowDiffers > 0,
          "LG21: the subset without the bot's full skill set (the mutant) fails the equality");
}

// LG20's states the generated worlds do not reach, for the equality (Weighed): a locked rank below two milestones past
// the cap, and milestones past the bound beside one within it
void CheckEachEdges()
{
    constexpr std::uint32_t R_NEAR = 990101;    // a helm trained at 90 (past the first cap)
    constexpr std::uint32_t R_FAR = 990102;     // one at 110
    constexpr std::uint32_t R_IN = 990103;      // one at 290, within the bound
    constexpr std::uint32_t R_PAST = 990104;    // one at 460, past it
    constexpr std::uint32_t R_PASTER = 990105;  // one at 470
    World world = HandWorld();
    std::pair<std::uint32_t, std::uint32_t> const trained[] = {
        {R_NEAR, 90}, {R_FAR, 110}, {R_IN, 290}, {R_PAST, 460}, {R_PASTER, 470}};
    for (auto const& [spell, rank] : trained)
    {
        world.recipes.push_back(MakeRecipe(SMITH, spell, HELM, {{THREAD, 1}}, rank + 20, rank + 60, 1500));
        Trainer(world.recipes.back(), rank, 100);
    }
    world.locked = {2019};  // Journeyman: the climb stops at 75
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);
    PathBot bot = HandBot();
    bot.anyStretch = true;
    bot.skills = {{SMITH, 70, 75}};
    Path const locked = Weighed(bot, paths);
    Stretch const* near = Find(locked, SMITH, 90);
    Check(near && near->reason == Reason::Locked && Find(locked, SMITH, 110),
          "LG20: a locked rank blocks a milestone below a farther one");
    bot.skills = {{SMITH, 280, 300}};
    Path const bound = Weighed(bot, paths);
    Stretch const* past = Find(bound, SMITH, 460);
    Check(past && past->reason == Reason::Bound && Find(bound, SMITH, 470) && Find(bound, SMITH, 290),
          "LG20: milestones past the bound are Bound beside one within it");
}

// The craft errand's worth (WR14): the chosen stretch's net worth by the share of its craft casts the queue makes
void CheckQueueWorth()
{
    Path path;
    Stretch stretch;
    stretch.netWorth = 400.0;
    PathStep craft;
    craft.kind = StepKind::Craft;
    craft.casts = 8.0;
    PathStep learn;
    learn.kind = StepKind::Learn;
    learn.casts = 50.0;
    stretch.steps = {craft, learn};
    path.weighed = {stretch};
    Check(QueueWorth(path) == 0.0, "queue worth: nothing without a chosen stretch");
    path.chosen = 0;
    Check(QueueWorth(path) == 0.0, "queue worth: nothing without a queue");
    path.queue = {{1, 2, true}};
    Check(QueueWorth(path) == 100.0, "queue worth: 2 of the stretch's 8 craft casts bring a quarter of its worth");
    path.queue = {{1, 6, true}, {2, 6, true}};
    Check(QueueWorth(path) == 400.0, "queue worth: a queue past the stretch's casts brings its worth, no more");
    path.queue = {{51005, 6, true, 765}, {1, 2, true}};
    Check(QueueWorth(path) == 100.0, "queue worth: a processing cast is no craft cast");
    // WR15: the uses' crafts bring their own worth and are no skill casts
    path.queue = {{1, 6, false}, {2, 2, true}};
    path.useWorth = 50.0;
    Check(QueueWorth(path) == 150.0, "queue worth: the uses' worth plus the skill casts' share (a use cast is none)");
    path.weighed[0].netWorth = -5.0;
    Check(QueueWorth(path) == 50.0, "queue worth: a stretch without worth gives none, the uses still theirs");
    path.chosen = NONE;
    Check(QueueWorth(path) == 50.0, "queue worth: without a chosen stretch the uses' worth (supply before skill)");
}

// ---- WR15: cooking and first aid as supply (PLAN 3.11, WR.6) ----
constexpr std::uint16_t COOK = static_cast<std::uint16_t>(Skill::Cooking);
constexpr std::uint16_t FIRST_AID = static_cast<std::uint16_t>(Skill::FirstAid);
constexpr std::uint16_t TAILOR = static_cast<std::uint16_t>(Skill::Tailoring);
constexpr std::uint32_t MEAT = 769;
constexpr std::uint32_t WOLF_MEAT = 2672;
constexpr std::uint32_t ROAST = 2681;
constexpr std::uint32_t CHARRED = 2679;
constexpr std::uint32_t CLOTH = 2589;
constexpr std::uint32_t BANDAGE = 1251;
constexpr std::uint32_t SHIRT = 2576;
constexpr std::uint32_t R_ROAST = 2540;
constexpr std::uint32_t R_CHARRED = 2538;
constexpr std::uint32_t R_BANDAGE = 3275;
constexpr std::uint32_t R_SHIRT = 2392;
constexpr std::uint32_t FOOD_GROUP = 17;  // ItemUse::DemandSlot::Food + 1
constexpr std::uint32_t HEAL_GROUP = 1;   // ItemUse::DemandSlot::Heal + 1

World SupplyWorld()
{
    World world;
    world.recipes = {
        MakeRecipe(COOK, R_ROAST, ROAST, {{MEAT, 1}}, 45, 65, 1500),
        MakeRecipe(COOK, R_CHARRED, CHARRED, {{WOLF_MEAT, 1}}, 30, 70, 1500),
        MakeRecipe(FIRST_AID, R_BANDAGE, BANDAGE, {{CLOTH, 1}}, 30, 50, 3000),
        MakeRecipe(TAILOR, R_SHIRT, SHIRT, {{CLOTH, 1}}, 15, 55, 1500),
    };
    world.recipes[0].focus = 4;
    world.recipes[1].focus = 4;
    for (std::uint32_t const id : {MEAT, WOLF_MEAT, ROAST, CHARRED, CLOTH, BANDAGE, SHIRT})
        world.items.push_back(Fact(id));
    return world;
}

std::uint32_t QueuedCasts(Path const& path, std::uint32_t spell, bool forSkill)
{
    std::uint32_t casts = 0;
    for (Craft const& craft : path.queue)
        if (craft.spell == spell && craft.forSkill == forSkill)
            casts += craft.casts;
    return casts;
}

void CheckSupply()
{
    World const world = SupplyWorld();
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);

    // A cook with no stretch (no profession weighed): its food is claimed from its meat, up to the food gap
    PathBot cook = HandBot();
    cook.skills.clear();
    cook.knownRecipes = {R_ROAST};
    cook.held = {{MEAT, 10}};
    cook.consumables = {{ROAST, 12, 0, 25.0f, FOOD_GROUP, true}};
    Path const fed = Weighed(cook, paths);
    Check(fed.chosen == NONE && QueuedCasts(fed, R_ROAST, false) == 10 && fed.foodUnits == 10,
          "supply: a cook without a chosen stretch cooks its ten meat for its food (" + Describe(fed) + ")");
    Check(Near(fed.useWorth, 250.0) && Near(QueueWorth(fed), 250.0),
          "supply: the food it cooks is worth what it saves, the queue's worth without a stretch");
    SkillPath::Material const* meat = MaterialOf(fed, MEAT);
    Check(meat && meat->used == 10, "supply: the claimed meat is a material the path uses (kept, not sold)");

    // The gap is shared by every food it makes: twelve of twenty, the lower item first
    PathBot both = cook;
    both.knownRecipes = {R_ROAST, R_CHARRED};
    both.held = {{MEAT, 10}, {WOLF_MEAT, 10}};
    both.consumables = {{ROAST, 12, 0, 25.0f, FOOD_GROUP, true}, {CHARRED, 12, 0, 25.0f, FOOD_GROUP, true}};
    Path const shared = Weighed(both, paths);
    Check(QueuedCasts(shared, R_CHARRED, false) == 10 && QueuedCasts(shared, R_ROAST, false) == 2 &&
              shared.foodUnits == 12,
          "supply: two foods share one gap of twelve (" + Describe(shared) + ")");

    // Economy EC59a: what is worth more to the bot is made first, whatever its id; the claim of the other fills up
    both.consumables[0].worthCopperEach = 40.0f;
    Path const dearest = Weighed(both, paths);
    Check(QueuedCasts(dearest, R_ROAST, false) == 10 && QueuedCasts(dearest, R_CHARRED, false) == 2,
          "supply: the product worth more to the bot is made first (" + Describe(dearest) +
              "); control: at equal worth "
              "the lower item, above");

    // Supply before skill: the chosen stretch's casts take only the meat the food leaves
    PathBot skilled = cook;
    skilled.consumables = {{ROAST, 6, 0, 25.0f, FOOD_GROUP, true}};
    Path skillPath;
    Stretch stretch;
    stretch.skill = COOK;
    PathStep craft;
    craft.kind = StepKind::Craft;
    craft.id = R_ROAST;
    craft.from = 1;
    craft.to = 20;
    craft.casts = 20.0;
    stretch.steps.push_back(craft);
    skillPath.weighed.push_back(stretch);
    skillPath.chosen = 0;
    Claims const claims = Weigher(skilled, paths).Claim(skillPath);
    Check(claims.queue.size() == 2 && !claims.queue[0].forSkill && claims.queue[0].casts == 6 &&
              claims.queue[1].forSkill && claims.queue[1].casts == 4 && claims.foodUnits == 6,
          "supply: the food (six) before the skill casts (the four meat left)");

    // Bandages up to the heal slot's stock from the cloth held; a tailor without first aid claims none (WR.2)
    PathBot medic = HandBot();
    medic.skills.clear();
    medic.knownRecipes = {R_BANDAGE};
    medic.held = {{CLOTH, 10}};
    medic.consumables = {{BANDAGE, 6, 0, 40.0f, HEAL_GROUP, false}};
    Path const bandaged = Weighed(medic, paths);
    Check(QueuedCasts(bandaged, R_BANDAGE, false) == 6 && bandaged.foodUnits == 0,
          "supply: a first aider makes six bandages of its ten cloth (" + Describe(bandaged) + ")");
    PathBot tailor = medic;
    tailor.knownRecipes = {R_SHIRT};
    Path const tailored = Weighed(tailor, paths);
    Check(tailored.queue.empty() && !MaterialOf(tailored, CLOTH),
          "supply: a tailor without first aid has no bandage claim and keeps no cloth for one");
}

// Planner PN8, PN9: w3's bot 189 learned Westfall Stew (2543) from its recipe item at cooking 63, which the item allows
// from 50, below the spell's own first rank 75 (SkillLineAbility's MinSkillLineRank, the index's minRank). The use
// claim queues a known recipe at any skill (KnownMaker) and the core casts it there (pn-craft-loop, 2026-12-14: 2543 at
// cooking 64, 2662 at blacksmithing 25). PN8 found the craft rules refusing it at the station as no skill, a visit
// that made nothing while the next plan queued it again; since PN9 the craft rules and the material rules ask no rank
// of a known recipe, and a refusal for another cause is the failed-attempt record's (craft-rules selftest)
void CheckKnownAboveSkill()
{
    constexpr std::uint32_t STEW = 733;
    constexpr std::uint32_t VULTURE = 729;
    constexpr std::uint32_t EYE = 730;
    constexpr std::uint32_t SNOUT = 731;
    constexpr std::uint32_t R_STEW = 2543;
    constexpr std::uint32_t STEW_RANK = 75;
    constexpr std::uint32_t COOKING_NOW = 64;
    World world = SupplyWorld();
    world.recipes.push_back(MakeRecipe(COOK, R_STEW, STEW, {{VULTURE, 1}, {EYE, 1}, {SNOUT, 1}}, 115, 155, 10000));
    world.recipes.back().minRank = STEW_RANK;
    world.recipes.back().focus = 4;
    for (std::uint32_t const id : {STEW, VULTURE, EYE, SNOUT})
        world.items.push_back(Fact(id));
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);

    PathBot cook = HandBot();
    cook.skills = {{COOK, COOKING_NOW, 75}};
    cook.knownRecipes = {R_STEW};
    cook.held = {{VULTURE, 2}, {EYE, 2}, {SNOUT, 2}};
    cook.consumables = {{STEW, 6, 0, 25.0f, FOOD_GROUP, true}};
    Path const first = Weighed(cook, paths);
    Check(QueuedCasts(first, R_STEW, false) == 2 && QueueWorth(first) > 0.0,
          "known above skill: the food claim queues a known recipe below its first rank (" + Describe(first) + ")");

    Recipe const* stew = index.RecipeOf(R_STEW);
    CraftRules::RecipeView view;
    CraftRules::BagState bags;
    if (stew)
    {
        // as the craft visit's ViewOf and BagsOf read it (CraftVisit.cpp)
        view.spell = stew->spell;
        view.product = stew->product;
        view.productCount = stew->productCount;
        view.focus = stew->focus;
        for (ItemCount const& reagent : stew->reagents)
            view.reagents.push_back({reagent.item, reagent.count});
    }
    bags.items = {{VULTURE, 2}, {EYE, 2}, {SNOUT, 2}};
    bags.capacity = 16;
    bags.focusInReach = {4};
    Check(stew && CraftRules::Check(view, bags) == CraftRules::Verdict::Castable,
          "known above skill: the craft rules cast the queued recipe at the station below its first rank, as the core "
          "does");
    CraftRules::BagState away = bags;
    away.focusInReach.clear();
    Check(stew && CraftRules::Check(view, away) == CraftRules::Verdict::NoStation,
          "known above skill: away from a fire the same bags do not cast it (control)");

    // The material rules price the stew as made by the cook that knows it below its rank, not by one that does not
    // (a world whose vendors sell the reagents, so only the recipe's own gate decides)
    World shop = world;
    for (std::uint32_t const id : {VULTURE, EYE, SNOUT})
        shop.vendors.push_back({id, 10, 1, 1, 0});
    RecipeIndex const shopIndex = shop.Index();
    // (a pricer holds its bot by reference: one bot each)
    Materials::Bot below;
    below.skills[COOK] = COOKING_NOW;
    std::set<std::uint32_t> const known = {R_STEW};
    Materials::Bot knows = below;
    knows.known = &known;
    Materials::Bot ranked = below;
    ranked.skills[COOK] = STEW_RANK;
    Check(Materials::Pricer(shopIndex, below).UnitCost(STEW).Blocked() &&
              Materials::Pricer(shopIndex, knows).UnitCost(STEW).kind == Materials::Kind::Made,
          "known above skill: the material rules make the stew by the known recipe below its rank, an unknown one "
          "stays blocked");
    Check(Materials::Pricer(shopIndex, ranked).UnitCost(STEW).kind == Materials::Kind::Made,
          "known above skill: at its rank any cook may make it (control)");
}

void CheckChances()
{
    Recipes::ServerRates const stock;
    Check(CraftChancePerMille(10, 60, 20, stock) == 1000, "a craft at or below yellow is orange (100 %)");
    Check(CraftChancePerMille(40, 60, 20, stock) == 500,
          "half way from yellow to grey is 50 % (the core's straight line)");
    Check(CraftChancePerMille(60, 60, 20, stock) == 0, "a craft at grey gives no point");
    Check(CraftChancePerMille(5, 10, 10, stock) == 1000 && CraftChancePerMille(10, 10, 10, stock) == 0,
          "equal thresholds keep the core's orange/grey boundary");
    Check(GatherChancePerMille(24, 0, MINER, stock) == 1000 && GatherChancePerMille(25, 0, MINER, stock) == 750 &&
              GatherChancePerMille(50, 0, MINER, stock) == 250 && GatherChancePerMille(100, 0, MINER, stock) == 0,
          "a node: orange below +25, 75 % to +50, 25 % to +100, then never");
    // the server's chances (WR29): SkillChance.* and the mining and skinning steps
    Recipes::ServerRates shifted;
    shifted.orange = 900;
    shifted.grey = 100;
    shifted.yellow = 600;
    shifted.green = 300;
    shifted.miningSteps = 75;
    Check(CraftChancePerMille(10, 60, 20, shifted) == 900 && CraftChancePerMille(40, 60, 20, shifted) == 500 &&
              CraftChancePerMille(60, 60, 20, shifted) == 100,
          "a craft's line runs from the server's orange to its grey");
    Check(GatherChancePerMille(30, 0, MINER, shifted) == 600 && GatherChancePerMille(80, 0, MINER, shifted) == 150 &&
              GatherChancePerMille(160, 100, MINER, shifted) == 75 &&
              GatherChancePerMille(80, 0, Id(Skill::Herbalism), shifted) == 300,
          "mining's chance halves every MiningSteps points; herbalism has no steps");
    Check(FishChancePerMille(1) == 1000 && FishChancePerMille(115) == 1000 && FishChancePerMille(116) == 500 &&
              FishChancePerMille(150) == 330 && FishChancePerMille(0) == 0,
          "fishing: one catch per point to 115, two to 135, three (33 %) to 160");
    Check(SkinRequirement(5) == 0 && SkinRequirement(15) == 50 && SkinRequirement(30) == 150,
          "skinning asks 0 below level 10, (level - 10) x 10 below 20, level x 5 above");
    Check(Near(Nearness(50, 50), 1.0) && Near(Nearness(125, 50), 0.0) && Near(Nearness(87, 50), 1.0 - 37.0 / 75.0) &&
              Near(Nearness(60, 20), 1.0 - 40.0 / 75.0) && Near(Nearness(60, 80), 1.0),
          "nearness: full to the reference, nothing one rank (75) above it, wherever the reference stands (WPC.21)");
    Check(Near(UseWeight(10, 10), 1.0) && UseWeight(10 + ProfessionRules::SoonLevels(10) + 1, 10) == 0.0 &&
              UseWeight(12, 10) < 1.0 && UseWeight(12, 10) > 0.0,
          "a use counts less the further its level lies within the look-ahead");
}

// ---- the economy reference's skill stretch (WR29) ----
// Linen Bandage (3275: yellow 30, grey 60, one Linen Cloth) from First Aid 47 to at least 51, the cloth at its
// template salvage of 13 c and a bandage at 8 c (the case's inputs), against craft_processing.skill_stretch's values
void CheckEconomySkill()
{
    using EconomyCases::At;
    constexpr std::uint16_t FIRST_AID = 129;
    constexpr std::uint32_t LINEN = 2589;
    constexpr std::uint32_t LINEN_BANDAGE = 1251;
    constexpr std::uint32_t R_LINEN_BANDAGE = 3275;
    constexpr double CLOTH_SALE = 13.0;
    constexpr double BANDAGE_SALE = 8.0;
    struct Climbed
    {
        Stretch stretch;
        std::uint32_t capped{0};  // the points of a skill-up at 74 of 75
    };
    auto const climb = [&](Recipes::ServerRates const& rates)
    {
        World world;
        world.rates = rates;
        world.recipes = {MakeRecipe(FIRST_AID, R_LINEN_BANDAGE, LINEN_BANDAGE, {{LINEN, 1}}, 30, 60, 3000)};
        world.items = {Fact(LINEN), Fact(LINEN_BANDAGE)};
        world.vendors = {{LINEN, static_cast<std::uint32_t>(CLOTH_SALE), 1, 1, 0}};
        world.sell[LINEN_BANDAGE] = BANDAGE_SALE;
        PathBot bot = HandBot();
        bot.rates.minuteValue = 0.0f;  // the case counts materials only
        bot.skills = {{FIRST_AID, 47, 75}};
        bot.knownRecipes = {R_LINEN_BANDAGE};
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        Weigher const weigher(bot, paths);
        return Climbed{weigher.Climb(FIRST_AID, 47, 51), weigher.Points(true, 74, 75)};
    };
    std::vector<EconomyCases::Case> const cases = {
        {"skill_stretch",
         {{"47 integer roll threshold", "q47", At::Both, 433.0},
          {"49 integer roll threshold", "q49", At::Both, 366.0},
          {"Base expected casts at +1", "casts", At::Stock, 185492645.0 / 17591058.0},
          {"Configured expected casts and cloth units", "casts", At::Ours, 399500.0 / 79239.0},
          {"Expected casts with no gain, configured", "failed", At::Ours, 241022.0 / 79239.0},
          {"Expected cloth forgone at NPC, configured", "cloth", At::Ours, 5193500.0 / 79239.0},
          {"Expected sale of all resulting bandages", "bandages", At::Ours, 3196000.0 / 79239.0},
          {"Expected net material opportunity cost", "net", At::Ours, 1997500.0 / 79239.0},
          {"Configured finish in minimum two casts", "minimum", At::Ours, 79239.0 / 500000.0},
          {"Rank-cap truncates a +2 gain at 74 of 75", "capped", At::Ours, 1.0}},
         [&](Recipes::ServerRates const& rates)
         {
             Climbed const climbed = climb(rates);
             double casts = 0.0;
             std::uint32_t skillUps = 0;
             for (PathStep const& step : climbed.stretch.steps)
                 if (step.kind == StepKind::Craft)
                 {
                     casts += step.casts;
                     skillUps += (step.to - step.from + rates.craftStep - 1) / rates.craftStep;
                 }
             double const q47 = CraftChancePerMille(47, 60, 30, rates);
             double const q49 = CraftChancePerMille(49, 60, 30, rates);
             return std::map<std::string, double>{{"q47", q47},
                                                  {"q49", q49},
                                                  {"casts", casts},
                                                  {"failed", casts - skillUps},
                                                  {"cloth", casts * CLOTH_SALE},
                                                  {"bandages", casts * BANDAGE_SALE},
                                                  {"net", climbed.stretch.copper},
                                                  {"minimum", q47 * q49 / (PER_MILLE * PER_MILLE)},
                                                  {"capped", static_cast<double>(climbed.capped)}};
         }},
    };
    EconomyCases::Run(cases, Check);
    Climbed const ours = climb(EconomyCases::Ours());
    Check(ours.stretch.reason == Reason::Open && ours.stretch.steps.size() == 1 && ours.stretch.steps[0].from == 47 &&
              ours.stretch.steps[0].to == 51,
          "craft_processing.skill_stretch: at our rates the climb passes 47 and 49 (configured_path) to 51");
}

// ---- the hand fixture: one check per invariant ----
// WR.27: a trainer recipe behind an ability the bot lacks is not learnable, with it it is
void CheckAbilityGuard()
{
    constexpr std::uint32_t SPECIALIST = 20219;
    Recipe recipe;
    recipe.skill = SMITH;
    recipe.spell = 777001;
    recipe.name = "Specialist Bolt";
    recipe.minRank = 50;
    recipe.yellow = 60;
    recipe.grey = 70;
    recipe.effect = Recipes::Effect::Make;
    recipe.product = 777002;
    recipe.productCount = 1;
    Trainer(recipe, 50, 100);
    recipe.trainerAbilities = {SPECIALIST};
    RecipeIndex const index = RecipeIndex::FromRecords({recipe}, {}, {}, {});
    PathWorld const world{index, {}, {}, {}, {}, {}, {}, {}};
    PathBot bot = HandBot();
    Check(!Weigher(bot, world).LearnOf(recipe).ok, "WR.27: a recipe behind an ability the bot lacks is not learnable");
    bot.knownRecipes = {SPECIALIST};
    Learning const learned = Weigher(bot, world).LearnOf(recipe);
    Check(learned.ok && learned.step && learned.fee == 100, "WR.27: with the ability the trainer teaches it");
}

// WR20a: drop rows in the path. A tailor whose cloth had no source was blocked (no_source); with a drop row its
// stretch is weighed and its path's cloth is dropped. A skinner's creatures come from the skin rows (SkinnablesOf), so
// it gets a stretch; a creature friendly to its side or far above it is none. A bot whose materials had sources keeps
// its path when drop rows come that are dearer or for other materials
std::string MaterialsOf(Path const& path)
{
    std::ostringstream out;
    for (Material const& material : path.materials)
        out << material.item << ':' << material.used << ':' << static_cast<int>(material.source) << ':' << material.via
            << ':' << material.copperEach << ' ';
    return out.str();
}

void CheckDropSources()
{
    constexpr std::uint16_t TAILOR = static_cast<std::uint16_t>(Skill::Tailoring);
    constexpr std::uint16_t SKINNER = static_cast<std::uint16_t>(Skill::Skinning);
    constexpr std::uint32_t LINEN = 2589;
    constexpr std::uint32_t BOLT = 2996;
    constexpr std::uint32_t R_BOLT = 2963;
    constexpr std::uint32_t SHIRT = 2576;
    constexpr std::uint32_t R_SHIRT = 3915;
    constexpr std::uint32_t LEATHER = 2318;
    constexpr std::uint32_t DROP_ZONE = 40;
    DropRow const linen{DROP_ZONE, DropKind::Corpse, 1, LINEN, 10, 40.0f, 8, 9, 0.0f, 0, 0, 0.5, 300};

    World tailoring;
    tailoring.recipes = {MakeRecipe(TAILOR, R_BOLT, BOLT, {{LINEN, 2}}, 25, 75, 1500),
                         MakeRecipe(TAILOR, R_SHIRT, SHIRT, {{BOLT, 1}}, 50, 90, 1500)};
    Trainer(tailoring.recipes[1], 40, 100);
    tailoring.rungs = Ladder(TAILOR, 3908);
    tailoring.items = {Fact(LINEN), Fact(BOLT), Fact(SHIRT)};
    PathBot tailor = HandBot();
    tailor.level = 10;
    tailor.side = Materials::SideBit(0);
    tailor.skills = {{TAILOR, 1, 75}};
    RecipeIndex const bare = tailoring.Index();
    Check(Weigher(tailor, WorldOf(bare, tailoring)).Climb(TAILOR, 1, 50).reason == Reason::NoSource,
          "WR20a: without a drop row the tailor's cloth has no source (no_source)");
    RecipeIndex dropped = tailoring.Index();
    dropped.SetDrops({linen}, {});
    Stretch const weighed = Weigher(tailor, WorldOf(dropped, tailoring)).Climb(TAILOR, 1, 50);
    Check(weighed.reason == Reason::Open && weighed.cost.materials > 0.0 && weighed.minutes > 0.0,
          "WR20a: with a drop row the tailor's stretch is weighed, its cloth at the kills' minutes");
    tailor.anyStretch = true;
    Path const tailorPath = Weighed(tailor, WorldOf(dropped, tailoring));
    Material const* cloth = MaterialOf(tailorPath, LINEN);
    Check(tailorPath.chosen != NONE && cloth && cloth->source == static_cast<std::uint8_t>(Materials::Kind::Dropped) &&
              cloth->via == DROP_ZONE,
          "WR20a: the tailor's path takes its cloth from the drop row's zone: " + Describe(tailorPath) + " | " +
              MaterialsOf(tailorPath));
    // WPC15: the looted cloth is a lack the path records (its buy line's units) at its own cost, the kills' minutes at
    // what the bot's minute is worth (a drop pays no copper): the line's ceiling (AuctionBuyList.h PathLines). Control:
    // a bot whose minute is worth twice as much counts the cloth at about twice the copper, so the cost is the time
    PathBot dear = tailor;
    dear.rates.minuteValue = tailor.rates.minuteValue * 2.0f;
    Path const dearPath = Weighed(dear, WorldOf(dropped, tailoring));
    Material const* dearCloth = MaterialOf(dearPath, LINEN);
    std::cout << "  WPC15: looted linen wanted " << (cloth ? cloth->wanted : 0u) << " of " << (cloth ? cloth->used : 0u)
              << " at " << (cloth ? cloth->copperEach : 0u)
              << " c; at a minute worth twice: " << (dearCloth ? dearCloth->copperEach : 0u) << " c\n";
    Check(cloth && cloth->wanted > 0 && cloth->wanted <= cloth->used && cloth->copperEach > 0,
          "WPC15: the looted cloth is a lack of the path, at its kills' minutes as its unit cost");
    Check(cloth && dearCloth && dearCloth->source == cloth->source &&
              dearCloth->copperEach + 1 >= 2 * cloth->copperEach && dearCloth->copperEach <= 2 * cloth->copperEach + 1,
          "control: a minute worth twice counts the looted cloth at twice the copper (the cost is the time, caught)");
    PathBot horde = tailor;
    horde.side = Materials::SideBit(1);
    RecipeIndex friendly = tailoring.Index();
    DropRow alliance = linen;
    alliance.friendlyTo = 2;  // friendly to the Horde
    friendly.SetDrops({alliance}, {});
    Check(Weigher(horde, WorldOf(friendly, tailoring)).Climb(TAILOR, 1, 50).reason == Reason::NoSource,
          "WR20a: a creature friendly to the tailor's side gives it no cloth");

    // a skinner
    World skinning;
    skinning.rungs = Ladder(SKINNER, 8613);
    skinning.items = {Fact(LEATHER)};
    skinning.sell[LEATHER] = 10.0;
    DropRow const low{DROP_ZONE, DropKind::Skin, 1, LEATHER, 10, 40.0f, 8, 9, 0.0f, 0, SKINNER, 1.0, 300};
    DropRow const mid{DROP_ZONE, DropKind::Skin, 2, LEATHER, 10, 40.0f, 14, 15, 0.0f, 0, SKINNER, 1.0, 300};
    DropRow const side{DROP_ZONE, DropKind::Skin, 3, LEATHER, 10, 40.0f, 12, 12, 0.0f, 1, SKINNER, 1.0, 300};
    DropRow const high{DROP_ZONE, DropKind::Skin, 4, LEATHER, 10, 40.0f, 30, 30, 0.0f, 0, SKINNER, 1.0, 300};
    RecipeIndex skins = skinning.Index();
    skins.SetDrops({low, mid, side, high}, {});
    Materials::Bot killer;
    killer.level = 15;
    killer.side = Materials::SideBit(0);
    auto const sell = [&skinning](std::uint32_t item) { return skinning.sell[item]; };
    std::vector<Skinnable> const met = SkinnablesOf(skins, killer, sell);
    Check(met.size() == 2 && met[0].level == 9 && met[1].level == 15 && met[0].zone == DROP_ZONE &&
              Near(met[0].copperPerSkin, 10.0) && Near(met[1].minutesPerKill, Materials::KillOf(mid, killer).minutes),
          "WR20a: a skinner meets the skin rows' creatures, not one friendly to its side nor one far above it");
    PathBot skinner = HandBot();
    skinner.level = 15;
    skinner.side = killer.side;
    skinner.skills = {{SKINNER, 1, 75}};
    Path const without = Weighed(skinner, WorldOf(skins, skinning));
    skinning.skinnables = met;
    Path const with = Weighed(skinner, WorldOf(skins, skinning));
    auto const skinStretch = [](Path const& path)
    {
        return std::any_of(path.weighed.begin(), path.weighed.end(), [](Stretch const& stretch)
                           { return stretch.skill == SKINNER && stretch.milestone == Milestone::Skinnable; });
    };
    Check(!skinStretch(without) && skinStretch(with),
          "WR20a: with its creatures from the skin rows a skinner gets a stretch");

    // a bot whose materials had sources: drop rows of another material and a dearer ore row change nothing
    World hand = HandWorld();
    RecipeIndex const plain = hand.Index();
    RecipeIndex withDrops = hand.Index();
    withDrops.SetDrops({linen, {SAFE_ZONE, DropKind::Corpse, 5, ORE, 3, 300.0f, 20, 20, 0.0f, 0, 0, 0.01, 300}}, {});
    PathBot smith = HandBot();
    smith.side = Materials::SideBit(0);
    smith.anyStretch = true;  // a chosen stretch, so the path has materials
    Path const before = Weighed(smith, WorldOf(plain, hand));
    Path const after = Weighed(smith, WorldOf(withDrops, hand));
    Check(Describe(before) == Describe(after) && MaterialsOf(before) == MaterialsOf(after) && !before.materials.empty(),
          "WR20a: nothing changes for a bot whose materials had sources: " + Describe(after) + " | " +
              MaterialsOf(before) + "| " + MaterialsOf(after));
}

// Economy EC20: a recipe taught only by an item no vendor sells is learnable at the item's typical price at the house,
// and the path's need names that item (the auction buy list's recipe line buys it). Controls: without a price at the
// house nobody can learn it; a vendor-sold item keeps the vendor's price whatever the house asks
void CheckAuctionRecipes()
{
    constexpr std::uint32_t PATTERN = 9500;
    constexpr std::uint32_t LISTED = 150;
    World world = HandWorld();
    Recipe& helm = world.recipes[5];
    helm.acquire = 0;
    helm.trainers = 0;
    helm.trainerCopper = 0;
    helm.trainerRank = 0;
    helm.items = {{PATTERN, 0, 400}};
    world.items.push_back(Fact(PATTERN));
    // a trainer's recipe at 125, the milestone the climb from 100 makes for
    world.recipes.push_back(MakeRecipe(SMITH, 9003, 9993, {{THREAD, 1}}, 140, 180, 1500));
    Trainer(world.recipes.back(), 125, 100);
    world.items.push_back(Fact(9993));
    RecipeIndex const index = world.Index();
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    snapshot->items[PATTERN].typical.unitPrice = LISTED;
    snapshot->items[PATTERN].typical.basis = AuctionIndex::PriceBasis::Offers;
    PathBot bot = HandBot();
    bot.skills = {{SMITH, 100, 150}, {MINER, 100, 150}};
    bot.anyStretch = true;
    auto const helmOption = [](Weigher const& weigher) -> std::optional<Option>
    {
        for (Option const& option : weigher.Options(SMITH, 100))
            if (option.id == R_HELM)
                return option;
        return std::nullopt;
    };

    PathWorld bare = WorldOf(index, world);
    Check(!helmOption(Weigher(bot, bare)), "control: without a price at the house the pattern's recipe has no source");
    PathWorld listed = WorldOf(index, world);
    listed.market = Market::View{snapshot, {}, {}, {}};
    std::optional<Option> const bought = helmOption(Weigher(bot, listed));
    Check(bought && bought->learn == R_HELM && bought->fee == LISTED,
          "EC20: the pattern only the house lists is learned at its typical price (150)");
    Path const path = Weigh(bot, listed);
    auto const need = std::find_if(path.needs.begin(), path.needs.end(),
                                   [](Purchase const& purchase) { return purchase.spell == R_HELM; });
    std::cout << "  EC20 path " << Describe(path) << '\n';
    Check(need != path.needs.end() && need->kind == StepKind::Learn && need->item == PATTERN && need->copper == LISTED,
          "EC20: the path's need names the pattern at the house's price: " + Describe(path));

    World sold = world;
    sold.recipes[5].items = {{PATTERN, 1, 400, 1}};
    RecipeIndex const soldIndex = sold.Index();
    PathWorld vendor = WorldOf(soldIndex, sold);
    vendor.market = Market::View{snapshot, {}, {}, {}};
    std::optional<Option> const shop = helmOption(Weigher(bot, vendor));
    Check(shop && shop->fee == 400, "control: a vendor-sold pattern keeps the vendor's price (400), not the house's");
}

// WPC49: a vendor serves its side, and an item's own rank is when the recipe is learned by it
void CheckSidesAndRanks()
{
    constexpr std::uint32_t PATTERN = 9500;
    constexpr std::uint32_t PRICE = 400;
    constexpr std::uint32_t LISTED = 150;
    constexpr std::uint8_t ALLIANCE = 1;
    constexpr std::uint8_t HORDE = 2;
    // the helm's recipe (orange 90) from one source; the option at 100, its fee, and whether the path buys the item
    auto const run = [&](RecipeSource const& source, std::uint8_t side, std::uint32_t listed, std::uint32_t at)
    {
        World world = HandWorld();
        Recipe& helm = world.recipes[5];
        helm.acquire = helm.trainers = helm.trainerCopper = helm.trainerRank = 0;
        helm.items = {source};
        world.items.push_back(Fact(PATTERN));
        world.recipes.push_back(MakeRecipe(SMITH, 9003, 9993, {{THREAD, 1}}, 140, 180, 1500));
        Trainer(world.recipes.back(), 125, 100);
        world.items.push_back(Fact(9993));
        RecipeIndex const index = world.Index();
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        if (listed)
        {
            snapshot->items[PATTERN].typical.unitPrice = listed;
            snapshot->items[PATTERN].typical.basis = AuctionIndex::PriceBasis::Offers;
        }
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        PathBot bot = HandBot();
        bot.side = side;
        bot.skills = {{SMITH, at, 150}, {MINER, 100, 150}};
        bot.anyStretch = true;
        std::optional<std::uint32_t> fee;
        for (Option const& option : Weigher(bot, paths).Options(SMITH, at))
            if (option.id == R_HELM)
                fee = option.fee;
        Path const path = Weigh(bot, paths);
        bool const needed = std::any_of(path.needs.begin(), path.needs.end(),
                                        [](Purchase const& need) { return need.spell == R_HELM; });
        return std::pair(fee, needed);
    };
    RecipeSource alliance{PATTERN, 1, PRICE, 1};
    alliance.goldSides = ALLIANCE;
    auto const own = run(alliance, ALLIANCE, LISTED, 100);
    auto const other = run(alliance, HORDE, LISTED, 100);
    auto const never = run(alliance, HORDE, 0, 100);
    Check(own.first == PRICE && other.first == LISTED,
          "WPC49: the vendor's side buys the pattern there (400), the other pays the house's price (150)");
    Check(!never.first && !never.second, "WPC49: without a price at the house the other side never has it in its path");
    RecipeSource both = alliance;
    both.goldSides = ALLIANCE | HORDE;
    Check(run(both, HORDE, 0, 100).first == PRICE, "control: with the side ignored the other side buys it too");

    // the guess is the yellow less the gap; an item's rank above it is learned later, one below it earlier
    Recipe const helm = HandWorld().recipes[5];
    std::uint32_t const guess = ItemRecipeSkill(helm);
    RecipeSource later{PATTERN, 1, PRICE, 1};
    later.rank = guess + 20;
    RecipeSource earlier = later;
    earlier.rank = guess - 5;
    Recipe item = helm;
    item.acquire = item.trainers = 0;
    item.items = {later};
    std::optional<std::uint32_t> const late = FirstSkill(item);
    item.items = {earlier};
    std::optional<std::uint32_t> const early = FirstSkill(item);
    item.items = {RecipeSource{PATTERN, 1, PRICE, 1}};
    Check(late == guess + 20 && early == guess - 5 && FirstSkill(item) == guess,
          "WPC49: the item's rank is the skill it is first learned at; rank 0 keeps the guess");
    Check(!run(later, ALLIANCE, 0, guess).first && run(earlier, ALLIANCE, 0, guess - 5).first == PRICE &&
              run(RecipeSource{PATTERN, 1, PRICE, 1}, ALLIANCE, 0, guess).first == PRICE,
          "WPC49: not offered below the item's rank, offered from it (control: rank ignored, offered at the guess)");

    // the upkeep needs: the other side's vendor gets no need for the pattern, a trainer's recipe keeps its own
    World shop = HandWorld();
    shop.recipes[5].items = {alliance};
    RecipeIndex const sold = shop.Index();
    Path buys;
    buys.needs = {{StepKind::Learn, R_HELM, PRICE, PATTERN}, {StepKind::Learn, R_BRACERS, PRICE, 0}};
    auto const needsOf = [&](std::uint8_t side)
    { return SkillPathBridge::WithPath({}, buys, sold, side).pathPurchases.size(); };
    Check(needsOf(ALLIANCE) == 2 && needsOf(HORDE) == 1, "WPC49: no vendor's need for a pattern the side is not sold");
}

// WPC3 (WPC.34): the recipes only a standing or tokens keep from a crafter, told with their worth. A smith at 150 and
// recipes its vendors keep behind four factions, or sell for tokens alone
void CheckMissedRecipes()
{
    constexpr std::uint32_t PATTERN = 9500;
    constexpr std::uint32_t PRICE = 400;
    constexpr std::uint32_t HONORED = 5;
    constexpr std::uint32_t FIRST_FACTION = 529;
    constexpr std::uint32_t MADE = 9950;
    constexpr std::uint32_t SPELL = 9050;
    struct Kept
    {
        std::uint32_t sells;                // what its product fetches
        std::vector<RecipeSource> sources;  // its recipe items
        bool trainer{false};
    };
    auto const asks = [](std::uint32_t item, std::uint32_t faction)
    { return RecipeSource{item, 1, PRICE, 1, 0, 0, faction, HONORED}; };
    auto const tokens = [](std::uint32_t item) { return RecipeSource{item, 1, PRICE, 0, 0, 1, 0, 0}; };

    auto const run = [&](std::vector<Kept> const& kept, std::map<std::uint32_t, std::int32_t> const& ranks = {},
                         std::map<std::uint32_t, std::uint32_t> const& listed = {}, bool crafter = true)
    {
        World world = HandWorld();
        for (std::uint32_t i = 0; i < kept.size(); ++i)
        {
            world.recipes.push_back(MakeRecipe(SMITH, SPELL + i, MADE + i, {{THREAD, 1}}, 140, 180, 1500));
            world.recipes.back().items = kept[i].sources;
            if (kept[i].trainer)
                Trainer(world.recipes.back(), 125, 100);
            world.items.push_back(Fact(MADE + i));
            world.sell[MADE + i] = kept[i].sells;
            for (RecipeSource const& source : kept[i].sources)
                world.items.push_back(Fact(source.item));
        }
        RecipeIndex const index = world.Index();
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        for (auto const& [item, copper] : listed)
        {
            snapshot->items[item].typical.unitPrice = copper;
            snapshot->items[item].typical.basis = AuctionIndex::PriceBasis::Offers;
        }
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        PathBot bot = HandBot();
        bot.skills = {{SMITH, 150, 225}, {MINER, 150, 225}};
        if (!crafter)
            bot.skills.clear();
        bot.anyStretch = true;
        for (auto const& [faction, rank] : ranks)
            bot.standings.push_back({faction, rank});
        return Weigh(bot, paths);
    };
    auto const spells = [](std::vector<MissedRecipe> const& missed)
    {
        std::vector<std::uint32_t> found;
        for (MissedRecipe const& one : missed)
            found.push_back(one.spell);
        return found;
    };
    using Spells = std::vector<std::uint32_t>;

    Kept const one{2000, {asks(PATTERN, FIRST_FACTION)}};
    Path const path = run({one});
    Check(spells(path.wantedStandings) == Spells{SPELL} && path.wantedStandings[0].faction == FIRST_FACTION &&
              path.wantedStandings[0].rank == HONORED && path.wantedStandings[0].item == PATTERN &&
              path.wantedStandings[0].worth > 0.0 && path.wantedTokens.empty(),
          "WPC3: a recipe only a standing keeps from the bot is listed with faction, rank, item and worth");
    Check(std::none_of(path.needs.begin(), path.needs.end(), [](Purchase const& need) { return need.spell == SPELL; }),
          "WPC3: it is told, not planned");
    Check(run({one}, {{FIRST_FACTION, HONORED}}).wantedStandings.empty(), "WPC3: gone once the standing is held");
    Check(run({one}, {}, {}, false).wantedStandings.empty(), "WPC3: empty for a non-crafter");
    Check(run({{2000, {asks(PATTERN, FIRST_FACTION)}, true}}).wantedStandings.empty() &&
              run({{2000, {asks(PATTERN, FIRST_FACTION), RecipeSource{PATTERN + 1, 1, PRICE, 1}}}})
                  .wantedStandings.empty() &&
              run({{2000, {asks(PATTERN, FIRST_FACTION), RecipeSource{PATTERN + 1}}}}, {}, {{PATTERN + 1, 150}})
                  .wantedStandings.empty(),
          "WPC3: not listed when a trainer, a free vendor item or the house teaches it");

    // five recipes of four factions, the first faction with two
    std::vector<Kept> const many = {{1000, {asks(PATTERN, FIRST_FACTION)}},
                                    {3000, {asks(PATTERN + 1, FIRST_FACTION)}},
                                    {4000, {asks(PATTERN + 2, FIRST_FACTION + 1)}},
                                    {2000, {asks(PATTERN + 3, FIRST_FACTION + 2)}},
                                    {1500, {asks(PATTERN + 4, FIRST_FACTION + 3)}}};
    Check(spells(run(many).wantedStandings) == Spells{SPELL + 2, SPELL + 1, SPELL + 3},
          "WPC3: each faction's best recipe, the three worth most, the best first");

    Kept const forTokens{2000, {tokens(PATTERN)}};
    Path const priced = run({forTokens});
    Check(spells(priced.wantedTokens) == Spells{SPELL} && priced.wantedStandings.empty() &&
              run({forTokens}, {}, {{PATTERN, 150}}).wantedTokens.empty(),
          "WPC3: a recipe sold for tokens alone is listed, not when the house lists it");
}

// WPC41 (WPC.41): "a vendor sells it" means this bot can buy it there. The world of CheckAuctionRecipes with the helm's
// sources and the bot's standing varied; each with the case beside it that differs in that one input
void CheckRecipeTerms()
{
    constexpr std::uint32_t PATTERN = 9500;
    constexpr std::uint32_t SECOND = 9501;
    constexpr std::uint32_t FACTION = 529;
    constexpr std::uint32_t OTHER_FACTION = 609;
    constexpr std::uint32_t HONORED = 5;
    constexpr std::uint32_t PRICE = 400;
    constexpr std::uint32_t LISTED = 150;
    RecipeSource const asks{PATTERN, 1, PRICE, 1, 0, 0, FACTION, HONORED};
    RecipeSource const tokens{PATTERN, 1, PRICE, 0, 0, 1, 0, 0};
    RecipeSource const houseAsks{PATTERN, 0, PRICE, 0, 0, 0, FACTION, HONORED};
    std::vector<Recipes::Standing> const friendly = {{FACTION, 4}, {OTHER_FACTION, 7}};
    std::vector<Recipes::Standing> const honored = {{FACTION, 5}, {OTHER_FACTION, 0}};

    struct Result
    {
        bool learned{false};      // the helm's recipe is an option at 100
        std::uint32_t fee{0};     // its fee there
        std::uint32_t item{0};    // the item the path's need names, 0 no need
        std::uint32_t copper{0};  // and its price
        double recipesHeld{0.0};  // the most a weighed stretch brings by recipes held
        std::uint32_t row{0};     // the item its `recipe wanted` row names (NoteWantedRecipes), 0 no row
    };
    auto const run = [&](std::vector<RecipeSource> const& sources, std::vector<Recipes::Standing> const& standings,
                         std::map<std::uint32_t, std::uint32_t> const& listed,
                         std::vector<std::uint32_t> const& heldItems = {})
    {
        World world = HandWorld();
        Recipe& helm = world.recipes[5];
        helm.acquire = helm.trainers = helm.trainerCopper = helm.trainerRank = 0;
        helm.items = sources;
        world.sell[HELM] = 500;  // the helm brings something, so a held recipe counts
        world.items.push_back(Fact(PATTERN));
        world.items.push_back(Fact(SECOND));
        world.recipes.push_back(MakeRecipe(SMITH, 9003, 9993, {{THREAD, 1}}, 140, 180, 1500));
        Trainer(world.recipes.back(), 125, 100);
        world.items.push_back(Fact(9993));
        RecipeIndex const index = world.Index();
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        for (auto const& [item, copper] : listed)
        {
            snapshot->items[item].typical.unitPrice = copper;
            snapshot->items[item].typical.basis = AuctionIndex::PriceBasis::Offers;
        }
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        PathBot bot = HandBot();
        bot.skills = {{SMITH, 100, 150}, {MINER, 100, 150}};
        bot.anyStretch = true;
        bot.standings = standings;
        bot.recipeItems = heldItems;
        Result result;
        for (Option const& option : Weigher(bot, paths).Options(SMITH, 100))
            if (option.id == R_HELM)
            {
                result.learned = true;
                result.fee = option.fee;
            }
        Path const path = Weigh(bot, paths);
        for (Purchase const& need : path.needs)
            if (need.spell == R_HELM)
            {
                result.item = need.item;
                result.copper = need.copper;
            }
        for (Purchase const& wanted : SkillPathBridge::RecipesNotIn(path, nullptr))
            if (wanted.spell == R_HELM)
                result.row = wanted.item;
        // a stretch from below the helm's skill brings the recipe as held
        bot.skills = {{SMITH, 40, 150}, {MINER, 100, 150}};
        for (Stretch const& stretch : Weigh(bot, paths).weighed)
            result.recipesHeld = std::max(result.recipesHeld, stretch.brings.recipesHeld);
        return result;
    };
    auto const buys = [](Result const& result, std::uint32_t item, std::uint32_t copper)
    { return result.learned && result.fee == copper && result.item == item && result.copper == copper; };
    auto const none = [](Result const& result) { return !result.learned && !result.item; };

    // the vendor asks a standing
    Check(none(run({asks}, {}, {})) && none(run({asks}, friendly, {})) &&
              none(run({asks}, friendly, {{PATTERN, LISTED}})),
          "WPC41: without the standing its item asks the recipe is not in the path, at the vendor or the house");
    Check(buys(run({asks}, honored, {{PATTERN, LISTED}}), PATTERN, PRICE),
          "WPC41: with the standing the recipe is in the path at the vendor's price (400)");
    // moved here from the live cases of WPC7c: the row that names the vendor's item, and none for a bot without
    Check(run({asks}, honored, {}).row == PATTERN && !run({asks}, friendly, {}).row && !run({asks}, {}, {}).row,
          "WPC41: with the standing its first path writes the item as wanted, without it no row");

    // the vendor takes tokens alone
    Check(buys(run({tokens}, {}, {{PATTERN, LISTED}}), PATTERN, LISTED) && none(run({tokens}, {}, {})),
          "WPC41: an item sold only for tokens is bought at the house's price (150), never at the vendor's");

    // a second item of the same recipe asks nothing
    RecipeSource const free{SECOND, 0, PRICE};
    Check(buys(run({asks, free}, friendly, {{SECOND, 500}}), SECOND, 500) &&
              buys(run({asks, free}, friendly, {{SECOND, PRICE}}), SECOND, PRICE) &&
              buys(run({asks, free}, honored, {{SECOND, 500}}), PATTERN, PRICE),
          "WPC41: a second item that asks nothing is bought at the house, at the first one's price too");

    // an item no vendor sells asks a standing: the house and the bags
    Check(none(run({houseAsks}, friendly, {{PATTERN, LISTED}})) &&
              buys(run({houseAsks}, honored, {{PATTERN, LISTED}}), PATTERN, LISTED),
          "WPC41: an item that asks a standing the bot lacks is not bought at the house; with it, at 150");
    Result const heldLacks = run({houseAsks}, friendly, {}, {PATTERN});
    Result const heldHas = run({houseAsks}, honored, {}, {PATTERN});
    Check(none(heldLacks) && !(heldLacks.recipesHeld > 0.0), "WPC41: nor is it counted when held");
    Check(heldHas.learned && !heldHas.fee && !heldHas.item && heldHas.recipesHeld > 0.0,
          "WPC41: held with the standing it is learned for nothing");
    Result const heldFree = run({houseAsks, free}, friendly, {{SECOND, 500}}, {PATTERN});
    Check(buys(heldFree, SECOND, 500) && !(heldFree.recipesHeld > 0.0),
          "WPC41: a held item without its standing does not make the other item's recipe a held one");

    // the rows of a path's recipe items (NoteWantedRecipes): one per item that begins or ends
    Path before;
    before.needs = {{StepKind::Learn, 1, 100, PATTERN, SMITH}, {StepKind::Rank, 2, 100, 0, SMITH}};
    Path after;
    after.needs = {{StepKind::Learn, 3, 200, SECOND, SMITH}, {StepKind::Learn, 4, 200, SECOND, SMITH}};
    auto const only = [](std::vector<Purchase> const& found, std::uint32_t item)
    { return found.size() == 1 && found[0].item == item; };
    Check(only(SkillPathBridge::RecipesNotIn(before, nullptr), PATTERN) &&
              only(SkillPathBridge::RecipesNotIn(after, &before), SECOND) &&
              only(SkillPathBridge::RecipesNotIn(before, &after), PATTERN) &&
              SkillPathBridge::RecipesNotIn(before, &before).empty(),
          "WPC41: a recipe item is noted once as the path begins to buy it and once as it no longer does");
}

void CheckHand()
{
    World const world = HandWorld();
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);
    PathBot bot = HandBot();
    Weigher const weigher(bot, paths);

    // 6: the cheapest recipe at a skill; at 1 the stone (5 c bought + a 1.5 s cast at 100 a minute) beats the bracers
    Option first;
    Check(weigher.Best(SMITH, 1, first) && first.id == R_SHARP && Near(first.value, 5.0 + 2.5),
          "at 1 the sharpening stone is the cheapest point (7.5)");
    for (std::uint32_t at = 1; at < 140; ++at)
    {
        Option best;
        if (!weigher.Best(SMITH, at, best))
            continue;
        bool cheapest = true;
        for (Option const& option : weigher.Options(SMITH, at))
            cheapest = cheapest && NotAbove(best.value, option.value);
        Check(cheapest, "6: no cheaper option than the chosen one at " + std::to_string(at));
    }

    // 4 and 5: the belt's hide has no source, so it is never chosen; nothing is chosen at or past grey
    Stretch const climb = weigher.Climb(SMITH, 1, 74);
    bool sourced = true;
    bool coloured = true;
    for (PathStep const& step : climb.steps)
    {
        sourced = sourced && step.id != R_BELT;
        if (step.kind == StepKind::Craft)
            for (Recipe const& recipe : index.Recipes())
                if (recipe.spell == step.id)
                    coloured = coloured && step.to - 1 < recipe.grey;
    }
    Check(sourced, "5: a recipe whose material has no source is never chosen");
    Check(coloured, "4: no point is planned on a grey recipe");
    Check(climb.reason == Reason::Open && climb.to == 74, "the climb from 1 to 74 is open");

    // the rank at the cap: from 74 to 80 the climb buys Journeyman (500 c)
    Stretch const rank = weigher.Climb(SMITH, 70, 80);
    bool bought = false;
    for (PathStep const& step : rank.steps)
        bought = bought || (step.kind == StepKind::Rank && step.id == 2019 && step.from == 75);
    Check(bought, "a climb past the cap buys the next rank at the cap");

    // 9: a locked rank stops the climb; a locked recipe is never chosen
    World lockedWorld = HandWorld();
    lockedWorld.locked = {2019, R_AXE};
    RecipeIndex const lockedIndex = lockedWorld.Index();
    PathWorld const lockedPaths = WorldOf(lockedIndex, lockedWorld);
    Weigher const lockedWeigher(bot, lockedPaths);
    Check(lockedWeigher.Climb(SMITH, 70, 80).reason == Reason::Locked, "9: a locked rank stops the climb (Locked)");
    bool axeUsed = false;
    for (PathStep const& step : lockedWeigher.Climb(SMITH, 36, 74).steps)
        axeUsed = axeUsed || step.id == R_AXE;
    Check(!axeUsed, "9: a locked recipe is never chosen");

    // 1: the bracers as a use: worth it when the use is worth more than the stretch, not when it is worth little
    bot.uses = {{BRACERS, 0, 5000.0f, 20}};
    bot.skills = {{SMITH, 1, 75}, {MINER, 100, 150}};
    World useWorld = HandWorld();
    useWorld.recipes[2].acquire = 0;
    Trainer(useWorld.recipes[2], 10, 50);
    RecipeIndex const useIndex = useWorld.Index();
    PathWorld const usePaths = WorldOf(useIndex, useWorld);
    Path const worth = Weighed(bot, usePaths);
    Stretch const* toBracers = Find(worth, SMITH, 10);
    Check(toBracers && toBracers->milestone == Milestone::Recipe && toBracers->milestoneId == R_BRACERS,
          "the bracers' recipe at 10 is a milestone");
    Check(worth.chosen != NONE && worth.weighed[worth.chosen].netWorth > 0.0, "1: a stretch worth more is taken");
    bot.uses = {{BRACERS, 0, 1.0f, 20}};
    Path const little = Weighed(bot, usePaths);
    Check(little.chosen == NONE && little.reason == Reason::NotWorthIt, "1: a stretch worth less is not taken");

    // the test constraint anypath (WR14b): the same bot takes the fastest climb, worth a minute per point, and weighs
    // at least the stretches it weighs without the constraint
    PathBot anyBot = bot;
    anyBot.anyStretch = true;
    Path const any = Weighed(anyBot, usePaths);
    bool fastest = any.chosen != NONE;
    bool perPoint = fastest;
    for (Stretch const& stretch : any.weighed)
    {
        bool const open = stretch.reason == Reason::Open || stretch.reason == Reason::Chosen;
        perPoint = perPoint && (!open || Near(stretch.netWorth, 100.0 * (stretch.to - stretch.from)));
        fastest = fastest && (!open || NotAbove(stretch.perMinute, any.weighed[any.chosen].perMinute));
    }
    Check(fastest && perPoint && any.weighed.size() >= little.weighed.size() && !any.wants.empty() &&
              any.reason == Reason::Chosen,
          "anypath: the fastest climb is taken, worth a minute per point, with its wants");

    // 2: a dearer stone makes the stretch worth no more
    World dear = useWorld;
    dear.vendors[1].buyCopper = 50;
    RecipeIndex const dearIndex = dear.Index();
    PathWorld const dearPaths = WorldOf(dearIndex, dear);
    bot.uses = {{BRACERS, 0, 5000.0f, 20}};
    Path const cheapPath = Weighed(bot, usePaths);
    Path const dearPath = Weighed(bot, dearPaths);
    Stretch const* cheapStretch = Find(cheapPath, SMITH, 10);
    Stretch const* dearStretch = Find(dearPath, SMITH, 10);
    Check(cheapStretch && dearStretch && dearStretch->netWorth < cheapStretch->netWorth,
          "2: a dearer material lowers the stretch's net worth");

    // 3: a poorer bot gathers the stone where the flush one buys it
    World gatherWorld = HandWorld();
    gatherWorld.vendors[1].buyCopper = 40;
    RecipeIndex const gatherIndex = gatherWorld.Index();
    PathWorld const gatherPaths = WorldOf(gatherIndex, gatherWorld);
    PathBot flush = HandBot();
    flush.rates.factor = 0.1f;
    flush.rates.minuteValue = 300.0f;
    PathBot poor = flush;
    poor.rates.factor = 4.0f;
    poor.money = 1000;
    Stretch const flushClimb = Weigher(flush, gatherPaths).Climb(SMITH, 1, 10);
    Stretch const poorClimb = Weigher(poor, gatherPaths).Climb(SMITH, 1, 10);
    Check(poorClimb.copper < flushClimb.copper, "3: the poor bot spends less copper on the same stretch (" +
                                                    std::to_string(poorClimb.copper) + " against " +
                                                    std::to_string(flushClimb.copper) + ")");

    // 7 and 8: three bars held; the bracers are a use (two bars) and the skill crafts want bars too
    PathBot claims = HandBot();
    claims.knownRecipes = {R_BRACERS};
    claims.held = {{BAR, 3}};
    claims.consumables = {{BRACERS, 1, 0, 100.0f}};
    Path skillPath;
    Stretch stretch;
    stretch.skill = SMITH;
    PathStep craft;
    craft.kind = StepKind::Craft;
    craft.id = R_BRACERS;
    craft.from = 1;
    craft.to = 5;
    craft.casts = 4.0;
    stretch.steps.push_back(craft);
    skillPath.weighed.push_back(stretch);
    skillPath.chosen = 0;
    Weigher const claimer(claims, paths);
    Claims const both = claimer.Claim(skillPath);
    Claims const usesOnly = claimer.Claim(Path{});
    Check(both.useCasts == usesOnly.useCasts && both.useCasts.at(R_BRACERS) == 1,
          "8: the use keeps its cast whatever the skill crafts want");
    Check(both.reserved.at(BAR) <= 3 && both.queue.size() == 1,
          "7: reserved bars never exceed the three held; the skill craft gets none (one bar left)");

    // 10: the same path whatever the order of the recipes and bags
    World reversed = useWorld;
    std::reverse(reversed.recipes.begin(), reversed.recipes.end());
    std::reverse(reversed.nodes.begin(), reversed.nodes.end());
    RecipeIndex const reversedIndex = reversed.Index();
    PathWorld const reversedPaths = WorldOf(reversedIndex, reversed);
    Check(Describe(Weighed(bot, usePaths)) == Describe(Weighed(bot, reversedPaths)),
          "10: the path does not depend on the order of the recipes");

    // a gatherer climbs on nodes: at 100 a node of skill 1 is grey, so mining at 100 needs a node above 0
    PathBot miner = HandBot();
    miner.skills = {{MINER, 1, 75}};
    Stretch const mining = Weigher(miner, paths).Climb(MINER, 1, 60);
    bool gathered = false;
    for (PathStep const& step : mining.steps)
        gathered = gathered || step.kind == StepKind::Gather || step.id == SMELT;
    Check(mining.reason == Reason::Open && gathered, "a miner climbs by nodes and smelting");
    Check(Weigher(miner, paths).Climb(MINER, 100, 110).reason == Reason::NoSource,
          "a miner at 100 with only skill-1 nodes and a grey smelt has no point (NoSource)");
}

// ---- the review's fixes (WR10/WR11 review): intermediates and tools ----
void CheckDependencies()
{
    // the hand world without the stone, belt and helm recipes: the bracers are the smith's only way up to the axe
    World world = HandWorld();
    world.recipes.erase(
        std::remove_if(world.recipes.begin(), world.recipes.end(), [](Recipe const& recipe)
                       { return recipe.spell == R_SHARP || recipe.spell == R_BELT || recipe.spell == R_HELM; }),
        world.recipes.end());
    PathBot smith = HandBot();
    smith.skills = {{SMITH, 20, 75}, {MINER, 30, 75}};
    smith.knownRecipes = {SMELT, R_BRACERS};
    smith.held = {{ORE, 10}};
    smith.uses = {{AXE, 0, 5000.0f, 20}};
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);
    Path const plain = Weighed(smith, paths);
    std::cout << "a smith with 10 ore who knows the smelt and the bracers: " << Describe(plain) << "\n";
    bool const bracers = plain.chosen != NONE && plain.weighed[plain.chosen].skill == SMITH;
    Check(bracers, "11: the smith takes a bracers stretch toward the axe");
    auto const at = [&plain](std::uint32_t spell)
    {
        for (std::size_t i = 0; i < plain.queue.size(); ++i)
            if (plain.queue[i].spell == spell)
                return static_cast<int>(i);
        return NONE;
    };
    bool wantsBar = false;
    bool wantsOre = false;
    for (Want const& wanted : plain.wants)
    {
        wantsBar = wantsBar || wanted.item == BAR;
        wantsOre = wantsOre || wanted.item == ORE;
    }
    Check(bracers && at(SMELT) != NONE && at(R_BRACERS) != NONE && at(SMELT) < at(R_BRACERS) &&
              plain.queue[at(SMELT)].casts == 10 && plain.queue[at(SMELT)].forSkill &&
              plain.queue[at(R_BRACERS)].casts == 5,
          "11: the ten ore are smelted into bars before the five bracers casts they allow");
    Check(bracers && !wantsBar && wantsOre, "11: the stretch wants ore, not the bars it smelts");
    // WR12: the path's materials are what the bot keeps: the ten held ore with the ore it still wants
    Material const* ore = MaterialOf(plain, ORE);
    std::uint32_t oreWanted = 0;
    for (Want const& wanted : plain.wants)
        if (wanted.item == ORE)
            oreWanted = wanted.count;
    std::cout << "the smith's materials:";
    for (Material const& material : plain.materials)
        std::cout << " " << material.item << " used " << material.used << " wanted " << material.wanted << " at "
                  << material.copperEach << " c due at " << material.dueSkill;
    std::cout << "\n";
    Check(ore && ore->used == 10 + oreWanted && ore->wanted == oreWanted && ore->copperEach > 0 && ore->dueSkill == 0,
          "13: the held ore and the ore still wanted are the path's material, due now");
    Check(!MaterialOf(plain, BAR), "13: bars the smith smelts itself and holds none of are no material");
    // tools: the bracers ask for a hammer (totem category 162)
    constexpr std::uint32_t HAMMER = 5956;
    constexpr std::uint32_t HAMMER_CATEGORY = 162;
    constexpr std::uint32_t HAMMER_COPPER = 18;  // item_template.BuyPrice of the Blacksmith Hammer
    constexpr std::uint32_t R_HAMMER = 9003;
    World tooled = world;
    for (Recipe& recipe : tooled.recipes)
        if (recipe.spell == R_BRACERS)
            recipe.toolCategories = {HAMMER_CATEGORY};
    auto const toolSteps = [](Path const& path, std::uint32_t item, bool made)
    {
        int count = 0;
        if (path.chosen != NONE)
            for (PathStep const& step : path.weighed[path.chosen].steps)
                count += step.kind == StepKind::Tool && step.id == item && (step.casts > 0.0) == made;
        return count;
    };
    tooled.tools = {};
    RecipeIndex const noSourceIndex = tooled.Index();
    Path const noSource = Weighed(smith, WorldOf(noSourceIndex, tooled));
    Check(noSource.chosen == NONE, "12: a tool without a source keeps the bracers out of the path");
    tooled.tools = {{HAMMER, HAMMER_CATEGORY, HAMMER_COPPER}};
    RecipeIndex const soldIndex = tooled.Index();
    Path const bought = Weighed(smith, WorldOf(soldIndex, tooled));
    std::cout << "the same smith without a hammer, a vendor selling it: " << Describe(bought) << "\n";
    bool const needed = std::any_of(bought.needs.begin(), bought.needs.end(), [](Purchase const& purchase)
                                    { return purchase.kind == StepKind::Tool && purchase.spell == HAMMER; });
    Check(toolSteps(bought, HAMMER, false) == 1 && needed &&
              Near(plain.weighed[plain.chosen].netWorth - bought.weighed[bought.chosen].netWorth, HAMMER_COPPER),
          "12: a vendor's tool is bought once, at its price, as a step and a need");
    PathBot holds = smith;
    holds.categoriesHeld = {HAMMER_CATEGORY};
    Check(Describe(Weighed(holds, WorldOf(soldIndex, tooled))) == Describe(plain),
          "12: with the hammer held the path is the one without tools");
    // made: a smith recipe of its own makes the hammer from a stone (grey at 20: no skill point of its own)
    Recipe hammer = MakeRecipe(SMITH, R_HAMMER, HAMMER, {{STONE, 1}}, 5, 15, 1500);
    tooled.recipes.push_back(hammer);
    tooled.items.push_back(Fact(HAMMER));
    tooled.tools = {{HAMMER, HAMMER_CATEGORY, 0}};
    PathBot maker = smith;
    maker.knownRecipes.push_back(R_HAMMER);
    maker.held.push_back({STONE, 1});
    RecipeIndex const madeIndex = tooled.Index();
    Path const made = Weighed(maker, WorldOf(madeIndex, tooled));
    std::cout << "the same smith making its hammer from a stone: " << Describe(made) << "\n";
    bool hammerFirst = false;
    for (std::size_t i = 0; i < made.queue.size(); ++i)
        if (made.queue[i].spell == R_HAMMER)
            hammerFirst = std::none_of(made.queue.begin(), made.queue.begin() + static_cast<std::ptrdiff_t>(i),
                                       [](Craft const& craft) { return craft.spell == R_BRACERS; });
    Check(toolSteps(made, HAMMER, true) == 1 && hammerFirst &&
              std::none_of(made.needs.begin(), made.needs.end(),
                           [](Purchase const& purchase) { return purchase.kind == StepKind::Tool; }),
          "12: a made tool is a cast before the casts that need it, no purchase");
}

// WPC50 (items 1 to 3): a part counts as made only by a recipe the bot has or learns. A smith at 170 with mining 150
// climbs to the plate at 185 on axes of two bars each; a trainer teaches the smelt at 125. (a) the smelt is a need of
// mining, the ore is wanted and no bar; its fee is spread over the axe's points and paid once. (b) mining 100: the
// smelt is out of reach, so the bar the house lists is wanted at its price, never at the ore's. (c) bars at a vendor
// for little more than the ore: bought, no smelt learned. (d) a climb that learns its own part on the way. (e) a
// wearable piece it knows: the smelt is a need though no stretch is taken
void CheckPartRecipes()
{
    constexpr std::uint32_t PLATE = 9993;
    constexpr std::uint32_t R_PLATE = 9004;
    constexpr std::uint32_t GRIP = 9994;
    constexpr std::uint32_t R_GRIP = 9005;
    constexpr std::uint32_t FEE = 900;
    World world;
    world.recipes = {MakeRecipe(MINER, SMELT, BAR, {{ORE, 1}}, 155, 185, 1500),
                     MakeRecipe(SMITH, R_AXE, AXE, {{BAR, 2}}, 200, 230, 3000),
                     MakeRecipe(SMITH, R_PLATE, PLATE, {{BAR, 4}}, 220, 250, 3000)};
    Trainer(world.recipes[0], 125, FEE);
    Trainer(world.recipes[2], 185, 100);
    world.rungs = Ladder(SMITH, 2018);
    for (Rung const& rung : Ladder(MINER, 2575))
        world.rungs.push_back(rung);
    for (std::uint32_t const id : {ORE, BAR, AXE, PLATE, GRIP})
        world.items.push_back(Fact(id));
    world.nodes = {{SAFE_ZONE, MINER, 1, 1731, 40, 60.0f, ORE, 2.0}};
    PathBot smith = HandBot();
    smith.level = 40;
    smith.skills = {{SMITH, 170, 225}, {MINER, 150, 225}};
    smith.knownRecipes = {R_AXE};
    smith.uses = {{PLATE, 0, 50000.0f, 40}};
    auto const needOf = [](Path const& path, std::uint32_t spell) -> Purchase const*
    {
        for (Purchase const& need : path.needs)
            if (need.spell == spell)
                return &need;
        return nullptr;
    };
    auto const wants = [](Path const& path, std::uint32_t item)
    {
        return std::any_of(path.wants.begin(), path.wants.end(),
                           [item](Want const& want) { return want.item == item; });
    };
    RecipeIndex const index = world.Index();
    PathWorld paths = WorldOf(index, world);
    Path const path = Weighed(smith, paths);
    std::cout << "a smith at 170 without the smelt: " << Describe(path) << "\n";
    Purchase const* const smelt = needOf(path, SMELT);
    Check(path.chosen != NONE && smelt && smelt->skill == MINER && smelt->copper == FEE && !smelt->item,
          "WPC50 (a): the smith at 170 needs the smelt, a recipe of mining");
    Check(wants(path, ORE) && !wants(path, BAR) && !MaterialOf(path, BAR), "WPC50 (a): and wants ore, no bar");
    PathBot knows = smith;
    knows.knownRecipes.push_back(SMELT);
    Path const without = Weighed(knows, paths);
    // 15 of the 60 points from 170 to the axe's grey at 230
    Check(path.chosen != NONE && without.chosen != NONE &&
              Near(path.weighed[path.chosen].cost.fees - without.weighed[without.chosen].cost.fees, FEE * 15.0 / 60.0),
          "WPC50 (a): the smelt's fee is spread over the points the axe serves");
    Stretch const climb = Weigher(smith, paths).Climb(SMITH, 170, 225);
    double learns = 0.0;
    for (PathStep const& step : climb.steps)
        learns += step.kind == StepKind::Learn && step.id == SMELT;
    Stretch const known = Weigher(knows, paths).Climb(SMITH, 170, 225);
    std::cout << "  the climb to 225: fees " << climb.cost.fees << ", with the smelt known " << known.cost.fees << "\n";
    Check(learns == 1.0 && climb.cost.fees - known.cost.fees > FEE / 2.0 &&
              NotAbove(climb.cost.fees - known.cost.fees, FEE),
          "WPC50 (a): a longer climb learns it once and pays it once");
    for (PartsWay const way : {PartsWay::Rank, PartsWay::NoNeed})
    {
        PathWorld mutant = paths;
        mutant.parts = way;
        Check(!needOf(Weigher(smith, mutant).Weigh(), SMELT),
              "WPC50 control: by the rank alone or with the need left out the smelt is no need (caught)");
    }

    // (b) the house lists bars at 400, the ore costs about 120
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    snapshot->items[BAR].typical.unitPrice = 400;
    snapshot->items[BAR].typical.sample = 10;
    snapshot->items[BAR].typical.weight = 10.0;
    PathWorld listed = paths;
    listed.market = {snapshot, {}, {}, {}};
    auto const lineOf = [&smith](Path const& of, std::uint32_t item) -> std::optional<AuctionRules::BuyLine>
    {
        for (AuctionRules::BuyLine const& line : AuctionRules::PathLines(
                 of.materials, static_cast<std::uint8_t>(Materials::Kind::Auction),
                 {smith.rates.exchange, smith.rates.factor}, [](std::uint32_t) { return 0u; },
                 [](std::uint32_t) { return 0u; }, [](std::uint32_t) { return 0u; }))
            if (line.item == item)
                return line;
        return std::nullopt;
    };
    PathBot novice = smith;
    novice.skills = {{SMITH, 170, 225}, {MINER, 100, 150}};
    Path const buys = Weighed(novice, listed);
    std::optional<AuctionRules::BuyLine> const line = lineOf(buys, BAR);
    std::cout << "  mining 100, bars listed at 400: " << Describe(buys) << ", line "
              << (line ? AuctionRules::CeilingOf(*line) : 0) << "\n";
    Check(!needOf(buys, SMELT) && wants(buys, BAR) && line && AuctionRules::CeilingOf(*line) == 400,
          "WPC50 (b): a smelt out of reach makes no bar: bars are bid for at their own price");
    Path const listedPath = Weighed(smith, listed);
    Check(needOf(listedPath, SMELT) && !lineOf(listedPath, BAR) && lineOf(listedPath, ORE),
          "WPC50 (b): with the smelt in reach no line for bars, one for the ore");
    PathWorld ranked = listed;
    ranked.parts = PartsWay::Rank;
    std::optional<AuctionRules::BuyLine> const low = lineOf(Weigher(novice, ranked).Weigh(), ORE);
    Check(low.has_value(), "WPC50 control: by the rank alone the bot that cannot smelt bids for ore (caught)");

    // (c)
    double const bar = Materials::Pricer(index, Weigher(knows, paths).MaterialBot(MINER, 150)).UnitCost(BAR).value;
    World sold = world;
    sold.vendors = {{BAR, static_cast<std::uint32_t>(bar) + 2, 1, 1, 0}};
    RecipeIndex const soldIndex = sold.Index();
    Path const vendor = Weighed(smith, WorldOf(soldIndex, sold));
    Check(vendor.chosen != NONE && !needOf(vendor, SMELT) && wants(vendor, BAR),
          "WPC50 (c): bars a vendor sells for a little more than the ore are bought, no smelt learned");

    // (d) the axe asks for a grip the smith learns at 180, itself a craft of ore; until then the climb is on grips'
    // first points; from 200 axes give the points
    World chain = world;
    chain.recipes[1] = MakeRecipe(SMITH, R_AXE, AXE, {{GRIP, 1}}, 230, 260, 3000);
    Trainer(chain.recipes[1], 200, 50);
    chain.recipes.push_back(MakeRecipe(SMITH, R_GRIP, GRIP, {{ORE, 1}}, 185, 205, 1500));
    Trainer(chain.recipes[3], 170, 60);
    chain.recipes.erase(chain.recipes.begin() + 2);  // no plate
    PathBot learner = smith;
    learner.knownRecipes.clear();
    learner.uses.clear();
    RecipeIndex const chainIndex = chain.Index();
    PathWorld const chainWorld = WorldOf(chainIndex, chain);
    Stretch const own = Weigher(learner, chainWorld).Climb(SMITH, 170, 220);
    double grips = 0.0;
    double axes = 0.0;
    for (PathStep const& step : own.steps)
    {
        grips += step.kind == StepKind::Learn && step.id == R_GRIP;
        axes += step.kind == StepKind::Craft && step.id == R_AXE;
    }
    std::cout << "  the climb that learns its own part: " << static_cast<int>(own.reason) << ", fees " << own.cost.fees
              << "\n";
    Check(own.reason == Reason::Open && grips == 1.0 && axes > 0.0 && NotAbove(own.cost.fees, 60.0 + 50.0),
          "WPC50 (d): a climb that learns its own part on the way is found, the part's fee paid once");

    // (e)
    PathBot wearer = smith;
    wearer.skills = {{SMITH, 225, 225}, {MINER, 150, 150}};
    wearer.knownRecipes = {R_AXE, R_PLATE};
    Path const worn = Weighed(wearer, paths);
    std::cout << "  a capped smith who can wear its plate: " << Describe(worn) << "\n";
    Check(needOf(worn, SMELT) && wants(worn, ORE) && !wants(worn, BAR),
          "WPC50 (e): the parts of a piece it makes to wear make the smelt a need");
    wearer.money = FEE - 1;
    Path const poor = Weighed(wearer, paths);
    Check(!needOf(poor, SMELT) && !wants(poor, ORE), "WPC50 (e): not one it cannot pay for");
}

// A market where an item sold at `typical`; buyers asked for `asked` units at up to `limit` each and did not get them,
// and `offered` units stand at that limit
void AddAsked(AuctionIndex::Snapshot& snapshot, std::uint32_t item, std::uint32_t typical, std::uint32_t asked,
              std::uint32_t limit = 0, std::uint32_t offered = 0)
{
    AuctionIndex::ItemEntry& entry = snapshot.items[item];
    entry.typical.unitPrice = typical;
    entry.typical.sample = 10;
    entry.typical.weight = 10.0;
    if (asked)
    {
        entry.unmet.asks = 1;
        entry.unmet.units = asked;
        entry.unmet.limits = {limit};
        entry.unmet.topLimit = limit;
    }
    entry.offers.units = offered;
    entry.offers.auctions = offered ? 1 : 0;
    entry.offers.cheapestUnitBuyout = offered ? limit : 0;
}

// ED5e: a part buyers ask for in vain has no auction source for a bot that can learn or knows its recipe. The smith of
// CheckPartRecipes with bars that sold below what their ore costs it
void CheckAskedPart()
{
    constexpr std::uint32_t PLATE = 9993;
    constexpr std::uint32_t R_PLATE = 9004;
    constexpr std::uint32_t FEE = 900;
    constexpr std::uint32_t TYPICAL = 10;
    World world;
    world.recipes = {MakeRecipe(MINER, SMELT, BAR, {{ORE, 1}}, 155, 185, 1500),
                     MakeRecipe(SMITH, R_AXE, AXE, {{BAR, 2}}, 200, 230, 3000),
                     MakeRecipe(SMITH, R_PLATE, PLATE, {{BAR, 4}}, 220, 250, 3000)};
    Trainer(world.recipes[0], 125, FEE);
    Trainer(world.recipes[2], 185, 100);
    world.rungs = Ladder(SMITH, 2018);
    for (Rung const& rung : Ladder(MINER, 2575))
        world.rungs.push_back(rung);
    for (std::uint32_t const id : {ORE, BAR, AXE, PLATE})
        world.items.push_back(Fact(id));
    world.nodes = {{SAFE_ZONE, MINER, 1, 1731, 40, 60.0f, ORE, 2.0}};
    PathBot smith = HandBot();
    smith.level = 40;
    smith.skills = {{SMITH, 170, 225}, {MINER, 150, 225}};
    smith.knownRecipes = {R_AXE};
    smith.uses = {{PLATE, 0, 50000.0f, 40}};
    RecipeIndex const index = world.Index();
    PathBot knows = smith;
    knows.knownRecipes.push_back(SMELT);
    PathWorld const unlisted = WorldOf(index, world);
    double const made = Materials::Pricer(index, Weigher(knows, unlisted).MaterialBot(MINER, 150)).UnitCost(BAR).value;
    std::uint32_t const sells = static_cast<std::uint32_t>(made) - 2;
    std::cout << "a bar made costs " << made << ", sold at " << TYPICAL << ", at the vendor " << sells << "\n";
    Check(TYPICAL < sells, "ED5e: the fixture's bars are cheaper at the auction, then at the vendor, than made");
    auto const pathOf =
        [](PathBot const& bot, RecipeIndex const& of, World const& facts, std::uint32_t asked, std::uint32_t offered)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AddAsked(*snapshot, BAR, TYPICAL, asked, TYPICAL, offered);
        PathWorld paths = WorldOf(of, facts);
        paths.market = {snapshot, {}, {}, {}};
        return Weighed(bot, paths);
    };
    auto const learns = [](Path const& path)
    {
        return std::any_of(path.needs.begin(), path.needs.end(),
                           [](Purchase const& need) { return need.spell == SMELT; });
    };
    auto const wants = [](Path const& path, std::uint32_t item)
    {
        return std::any_of(path.wants.begin(), path.wants.end(),
                           [item](Want const& want) { return want.item == item; });
    };
    auto const buysBars = [&](Path const& path)
    {
        SkillPath::Material const* const bars = MaterialOf(path, BAR);
        return path.chosen != NONE && !learns(path) && wants(path, BAR) && !wants(path, ORE) && bars &&
               bars->source == static_cast<std::uint8_t>(Materials::Kind::Auction);
    };

    Path const vain = pathOf(smith, index, world, 40, 0);
    std::cout << "bars at 10, 40 asked for in vain: " << Describe(vain) << "\n";
    Check(vain.chosen != NONE && learns(vain), "ED5e: a part asked for in vain makes its recipe a need");
    Check(wants(vain, ORE) && !wants(vain, BAR) && !MaterialOf(vain, BAR), "ED5e: and its ore is wanted, no bar");
    Path const few = pathOf(smith, index, world, 40, 2);
    Check(learns(few) && !wants(few, BAR), "ED5e: two bars listed for forty asked for are no source");
    Path const own = pathOf(knows, index, world, 40, 0);
    Check(own.chosen != NONE && !learns(own) && wants(own, ORE) && !wants(own, BAR),
          "ED5e: a bot that knows the recipe makes the part asked for in vain");

    Check(buysBars(pathOf(smith, index, world, 0, 0)), "ED5e control: nobody asked in vain: bought, nothing learned");
    Check(buysBars(pathOf(smith, index, world, 40, 40)), "ED5e control: listed and cheaper: bought, nothing learned");
    PathBot novice = smith;
    novice.skills = {{SMITH, 170, 225}, {MINER, 100, 150}};
    Check(buysBars(pathOf(novice, index, world, 40, 0)),
          "ED5e: a recipe out of reach keeps the auction, so the want and its ask stay");

    World oreless = world;
    oreless.nodes.clear();
    RecipeIndex const orelessIndex = oreless.Index();
    Path const nobody = pathOf(smith, orelessIndex, oreless, 40, 0);
    std::cout << "  no ore anywhere: " << Describe(nobody) << "\n";
    Check(buysBars(nobody), "ED5e: a part nobody can make for want of its ore keeps the auction, and so its ask");
    Check(std::any_of(nobody.wants.begin(), nobody.wants.end(),
                      [](Want const& want) { return want.item == BAR && want.worthEach > 0.0; }),
          "ED5e: and its want has the auction's worth");

    World sold = world;
    sold.vendors = {{BAR, sells, 1, 1, 0}};
    RecipeIndex const soldIndex = sold.Index();
    Path const vendor = pathOf(smith, soldIndex, sold, 40, 0);
    SkillPath::Material const* const bars = MaterialOf(vendor, BAR);
    Check(vendor.chosen != NONE && !learns(vendor) && wants(vendor, BAR) && bars &&
              bars->source == static_cast<std::uint8_t>(Materials::Kind::Bought),
          "ED5e: bars a vendor always sells below their ore are bought there, nothing learned");

    // a miner who climbs by its nodes and holds the bars of the plate it makes to wear: nothing learned, the bars
    // priced
    PathBot holder = smith;
    holder.skills = {{SMITH, 225, 225}, {MINER, 150, 225}};
    holder.knownRecipes = {R_AXE, R_PLATE};
    holder.held = {{BAR, 4}};
    World nodes = world;
    nodes.recipes[0] = MakeRecipe(MINER, SMELT, BAR, {{ORE, 1}}, 126, 140, 1500);  // gives the miner no point
    Trainer(nodes.recipes[0], 125, FEE);
    nodes.nodes[0].reqSkill = 150;
    nodes.nodes.push_back({SAFE_ZONE, MINER, 175, 1732, 40, 60.0f, STONE, 2.0});
    nodes.items.push_back(Fact(STONE));
    nodes.sell[STONE] = 5000;
    RecipeIndex const nodesIndex = nodes.Index();
    for (std::uint32_t const asked : {0u, 40u})
    {
        Path const held = pathOf(holder, nodesIndex, nodes, asked, 0);
        SkillPath::Material const* const kept = MaterialOf(held, BAR);
        std::cout << "  bars held, " << asked << " asked for: " << Describe(held) << ", worth "
                  << (kept ? kept->copperEach : 0) << "\n";
        Check(held.chosen != NONE && !learns(held) && kept && kept->used == 4 && !kept->wanted &&
                  kept->copperEach == TYPICAL,
              "ED5e: held units keep their worth, " + std::to_string(asked) + " asked for in vain");
    }

    PathBot poor = smith;
    poor.money = FEE - 1;
    Path const unpaid = pathOf(poor, index, world, 40, 0);
    std::cout << "  one copper short of the fee: " << Describe(unpaid) << "\n";
    Check(!learns(unpaid) && !unpaid.weighed.empty() &&
              std::any_of(unpaid.weighed.begin(), unpaid.weighed.end(),
                          [](Stretch const& stretch) { return stretch.reason == Reason::GoldShort; }),
          "ED5e: without the fee the stretch is short of gold and the recipe no need");
}

// WPC50 (item 4): a recipe whose skill is reached is bought for its own worth. A smith at 60, its thread at a vendor:
// (a) two helms for one slot, the one that nets more is bought, for its worth; (b) the fee it lacks; (c) worth less
// than fee and thread; (d) known; (e) a helm it makes already leaves the better one only its difference; (f) of two
// wares that sell, one; (g) a flask of a group beside another
void CheckWorthwhile()
{
    constexpr std::uint32_t CAP = 9995;
    constexpr std::uint32_t R_CAP = 9006;
    constexpr std::uint32_t HEAD = 1;
    World world;
    world.recipes = {MakeRecipe(SMITH, R_HELM, HELM, {{THREAD, 2}}, 30, 50, 1500),
                     MakeRecipe(SMITH, R_CAP, CAP, {{THREAD, 1}}, 30, 50, 1500)};
    Trainer(world.recipes[0], 25, 1000);
    Trainer(world.recipes[1], 25, 300);
    for (std::uint32_t const id : {THREAD, HELM, CAP})
        world.items.push_back(Fact(id));
    world.vendors = {{THREAD, 50, 1, 1, 0}};
    PathBot smith = HandBot();
    smith.skills = {{SMITH, 60, 75}};
    smith.uses = {{HELM, 0, 5000.0f, 1, HEAD}, {CAP, 0, 4000.0f, 1, HEAD}};
    auto const pathOf = [&world](PathBot const& bot)
    {
        RecipeIndex const index = world.Index();
        return Weighed(bot, WorldOf(index, world));
    };
    auto const buys = [&pathOf](PathBot const& bot, std::vector<std::uint32_t> const& spells)
    {
        Path const path = pathOf(bot);
        return path.needs.size() == spells.size() &&
               std::equal(spells.begin(), spells.end(), path.needs.begin(),
                          [](std::uint32_t spell, Purchase const& need)
                          { return need.spell == spell && need.cause == NeedCause::Worth && !need.quest; });
    };
    std::cout << "worth its own price (WPC50): " << Describe(pathOf(smith)) << "\n";
    Check(buys(smith, {R_HELM}) && pathOf(smith).chosen == NONE,
          "WPC50 worth (a): the better of two pieces for a slot");
    PathBot poor = smith;
    poor.money = 999;
    Check(buys(poor, {R_CAP}), "WPC50 worth (b): one whose fee it lacks leaves the slot to the other");
    poor.money = 299;
    Check(buys(poor, {}), "WPC50 worth (b): without the gold for either, none");
    PathBot modest = smith;
    modest.uses = {{HELM, 0, 1100.0f, 1, HEAD}};
    Check(buys(modest, {}), "WPC50 worth (c): a piece worth its fee and less than its thread too is not bought");
    PathBot knows = smith;
    knows.knownRecipes = {R_HELM};
    Check(buys(knows, {}), "WPC50 worth (d): learned, it is no need, nor is the lesser one for its slot");
    knows.knownRecipes = {R_CAP};
    knows.uses = {{HELM, 0, 4800.0f, 1, HEAD}, {CAP, 0, 4000.0f, 1, HEAD}};
    Check(buys(knows, {}), "WPC50 worth (e): 800 more than the cap it makes does not pay a fee of 1000");
    knows.uses[0].worthCopperEach = 9000.0f;
    Check(buys(knows, {R_HELM}), "WPC50 worth (e): 5000 more does");
    PathBot seller = smith;
    seller.uses.clear();
    world.sell = {{HELM, 1500.0}, {CAP, 900.0}};
    Check(buys(seller, {R_HELM}), "WPC50 worth (f): one ware a profession and plan, the one that brings most");
    world.sell.clear();
    PathBot drinker = seller;
    drinker.consumables = {{HELM, 5, 0, 1000.0f, 3}, {CAP, 5, 0, 900.0f, 3}};
    Check(buys(drinker, {R_CAP}), "WPC50 worth (g): of a group's two the one that nets more");
    drinker.consumables[0].group = 4;
    Check(buys(drinker, {R_CAP, R_HELM}), "WPC50 worth (g): of two groups both");
}

// ---- the search ----
// Professions WR14d: an unwanted green is kept for disenchanting by an enchanter and sold by a non-enchanter. The
// enchanter's path climbs on the dust of its own gear, so the outlet (ItemUsageValue::DisenchantOutletOf, its pure
// part) prices the yields at what they cost the path and pays for a green below its group's sale; a dearer green is
// sold. A tailor's path uses no dust, so its outlet is worth nothing and the green is sold. Both under the test
// fixture anyStretch (the stretch's choice is not what is checked here)
void CheckDisenchantOutlet()
{
    constexpr std::uint16_t ENCHANTER = static_cast<std::uint16_t>(Skill::Enchanting);
    constexpr std::uint16_t TAILOR = static_cast<std::uint16_t>(Skill::Tailoring);
    constexpr std::uint32_t DUST = 10940;
    constexpr std::uint32_t ESSENCE = 10938;
    constexpr std::uint32_t CLOTH = 2589;
    constexpr std::uint32_t BANDAGE = 2570;
    constexpr std::uint32_t GROUP = 1;
    World world;
    world.recipes = {MakeRecipe(ENCHANTER, 7418, 0, {{DUST, 1}}, 70, 90, 3000),
                     MakeRecipe(ENCHANTER, 7420, 0, {{DUST, 2}}, 70, 90, 3000),
                     MakeRecipe(TAILOR, 2387, BANDAGE, {{CLOTH, 1}}, 70, 90, 3000),
                     MakeRecipe(TAILOR, 2389, BANDAGE + 1, {{CLOTH, 2}}, 70, 90, 3000)};
    world.recipes[0].effect = world.recipes[1].effect = Recipes::Effect::Enchant;
    world.recipes[1].minRank = world.recipes[3].minRank = 40;  // a milestone above the start
    world.rungs = Ladder(ENCHANTER, 7411);
    for (Rung const& rung : Ladder(TAILOR, 3908))
        world.rungs.push_back(rung);
    Process disenchant;
    disenchant.kind = Recipes::ProcessKind::Disenchant;
    disenchant.source = GROUP;
    disenchant.skill = ENCHANTER;
    disenchant.rank = 1;
    disenchant.yields = {{DUST, 1.2}, {ESSENCE, 0.3}};
    disenchant.saleCopper = 187;
    world.processes = {disenchant};
    for (std::uint32_t const id : {DUST, ESSENCE, CLOTH, BANDAGE, BANDAGE + 1})
        world.items.push_back(Fact(id));
    world.vendors = {{CLOTH, 20, 1, 1, 0}};
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);

    auto const keptForDisenchant = [&disenchant](Path const& path, std::uint32_t sale)
    {
        std::vector<WorldTravel::OutletYield> yields;
        for (Recipes::Yield const& yield : disenchant.yields)
        {
            Material const* material = MaterialOf(path, yield.item);
            yields.push_back({yield.expected, WorldTravel::YieldWorthEach(material ? material->copperEach : 0, 0, 0)});
        }
        return WorldTravel::DisenchantPays(WorldTravel::DisenchantWorth(yields), sale);
    };

    PathBot enchanter = HandBot();
    enchanter.skills = {{ENCHANTER, 1, 75}};
    enchanter.anyStretch = true;
    Path const enchanting = Weighed(enchanter, paths);
    Material const* dust = MaterialOf(enchanting, DUST);
    Check(dust && dust->copperEach > 0, "an enchanter's path climbs on the dust of its own gear, at its cost");
    Check(keptForDisenchant(enchanting, 94),
          "an enchanter keeps an unwanted green below its group's sale to disenchant");
    Check(!keptForDisenchant(enchanting, 400), "an enchanter sells a green dearer than its materials");

    PathBot tailor = HandBot();
    tailor.skills = {{TAILOR, 1, 75}};
    tailor.anyStretch = true;
    Path const tailoring = Weighed(tailor, paths);
    Check(!MaterialOf(tailoring, DUST) && !keptForDisenchant(tailoring, 94),
          "a non-enchanter's path uses no dust, so it sells the same green");
    std::cout << "disenchant outlet: enchanter dust " << (dust ? dust->copperEach : 0) << " c each, "
              << Describe(enchanting) << "; tailor " << Describe(tailoring) << '\n';
}

// Processing in the claims (WR14e, PLAN 3.10): an intermediate no known recipe makes is milled (or prospected) from
// a held source the bot's skill takes, queued before the craft that takes it; a disenchant is never queued
std::string QueueText(std::vector<Craft> const& queue)
{
    std::ostringstream out;
    for (Craft const& craft : queue)
        out << (out.tellp() ? ", " : "") << craft.spell << " x" << craft.casts
            << (craft.forSkill  ? " (skill)"
                : craft.forSale ? " (sale)"
                                : "");
    return out.tellp() ? out.str() : "none";
}

// WPC35: an enchant spell that names a scroll gives two recipes, keyed apart: the gear enchant (its dust, nothing
// made) and the scroll's (the dust and one vellum, the scroll made). (a) both are options of a skill-up, the scroll's
// dearer by one vellum a cast. (b) the spell and its scroll never claim the same dust twice: three dust and one vellum
// held, the queue's casts of both take at most what the bags hold. Control: each row claiming from all that is held
// takes more dust than the bags hold. (c) the scroll's recipe is learned as its spell: no purchase names a scroll key
void CheckScrollClaims()
{
    constexpr std::uint16_t ENCH = static_cast<std::uint16_t>(Skill::Enchanting);
    constexpr std::uint32_t DUST = 10940;
    constexpr std::uint32_t VELLUM = 38682;
    constexpr std::uint32_t SCROLL = 38679;
    constexpr std::uint32_t ROD = 6218;
    constexpr std::uint32_t R_ENCHANT = 7418;
    constexpr std::uint32_t R_ROD = 7421;
    World world;
    Recipe enchant = MakeRecipe(ENCH, R_ENCHANT, 0, {{DUST, 1}}, 30, 70, 3000);
    enchant.effect = Recipes::Effect::Enchant;
    enchant.productCount = 0;
    enchant.scroll = SCROLL;
    enchant.vellumClass = Recipes::VELLUM_ARMOR;
    Recipe rod = MakeRecipe(ENCH, R_ROD, ROD, {{DUST, 1}}, 60, 90, 3000);  // a milestone above: a stretch to climb
    rod.minRank = 50;
    Trainer(rod, 50, 100);
    world.recipes = {enchant, rod};
    world.rungs = Ladder(ENCH, 7411);
    for (std::uint32_t const id : {DUST, SCROLL, ROD})
        world.items.push_back(Fact(id));
    ItemFact vellum = Fact(VELLUM);
    vellum.itemClass = Recipes::ITEM_CLASS_TRADE_GOODS;
    vellum.subClass = Recipes::VELLUM_ARMOR;
    vellum.itemLevel = 1;
    world.items.push_back(vellum);
    world.vendors = {{DUST, 20, 1, 1, 0}, {VELLUM, 30, 1, 1, 0}};
    world.sell[ROD] = 500;
    RecipeIndex const index = world.Index();
    Recipe const* gear = index.RecipeOf(R_ENCHANT);
    Recipe const* scroll = index.ScrollOf(R_ENCHANT);
    Check(gear && gear->effect == Recipes::Effect::Enchant && !gear->product && scroll &&
              scroll->effect == Recipes::Effect::Make && scroll->product == SCROLL && scroll->reagents.size() == 2 &&
              scroll->reagents[1].item == VELLUM && scroll->vellum == VELLUM && index.MadeBy(SCROLL).size() == 1,
          "scroll: the enchant row stays the gear enchant; the scroll's row, keyed apart, takes the dust and a vellum");

    PathBot bot = HandBot();
    bot.skills = {{ENCH, 1, 75}};
    bot.knownRecipes = {R_ENCHANT};
    bot.held = {{DUST, 3}, {VELLUM, 1}};
    PathWorld const plain = WorldOf(index, world);
    Weigher const weigher(bot, plain);
    std::vector<Option> const options = weigher.Options(ENCH, 1);
    auto const optionOf = [&options](std::uint32_t id)
    {
        auto const found = std::find_if(options.begin(), options.end(), [id](Option const& o) { return o.id == id; });
        return found == options.end() ? nullptr : &*found;
    };
    Option const* gearOption = optionOf(R_ENCHANT);
    Option const* scrollOption = optionOf(Recipes::ScrollKey(R_ENCHANT));
    double const vellumValue = Materials::Pricer(index, weigher.MaterialBot(ENCH, 1)).UnitCost(VELLUM).value;
    Check(gearOption && scrollOption && vellumValue > 0.0 &&
              Near(scrollOption->materials - gearOption->materials, vellumValue * gearOption->Casts()),
          "scroll: a skill-up by the scroll costs the gear enchant's dust and one vellum a cast more");

    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    AuctionIndex::TypicalPrice& typical = snapshot->items[SCROLL].typical;
    typical.unitPrice = 5000;
    typical.sample = 10;
    typical.weight = 10.0;
    snapshot->items[SCROLL].record = {10.0, 24.0};
    PathWorld sells = WorldOf(index, world);
    sells.market = Market::View{snapshot, {}, {}, {}};
    Path const path = Weighed(bot, sells);
    std::map<std::uint32_t, std::uint64_t> taken;
    bool scrollCast = false;
    for (Craft const& craft : path.queue)
        if (Recipe const* recipe = craft.source ? nullptr : index.RecipeOf(craft.spell))
        {
            scrollCast = scrollCast || craft.spell == Recipes::ScrollKey(R_ENCHANT);
            for (ItemCount const& reagent : recipe->reagents)
                taken[reagent.item] += static_cast<std::uint64_t>(craft.casts) * reagent.count;
        }
    std::uint64_t naive = 0;  // each row on its own, from all that is held
    for (Recipe const* row : {gear, scroll})
    {
        std::uint64_t casts = std::numeric_limits<std::uint64_t>::max();
        for (ItemCount const& reagent : row->reagents)
            for (ItemCount const& held : bot.held)
                if (held.item == reagent.item)
                    casts = std::min<std::uint64_t>(casts, held.count / reagent.count);
        naive += casts;
    }
    std::cout << "scroll claims (WPC35): " << QueueText(path.queue) << "; dust " << taken[DUST] << " of 3, vellum "
              << taken[VELLUM] << " of 1; control: each row alone " << naive << " dust\n";
    Check(scrollCast && taken[DUST] <= 3 && taken[VELLUM] <= 1,
          "scroll: the queue makes a scroll, and its casts of both rows take no more dust or vellum than held");
    Check(naive > 3, "control each_row_alone: both rows claiming from all held take more dust than held (caught)");

    PathBot learner = bot;
    learner.knownRecipes.clear();
    World taught = world;
    Trainer(taught.recipes[0], 1, 100);
    RecipeIndex const taughtIndex = taught.Index();
    Path const learning = Weighed(learner, WorldOf(taughtIndex, taught));
    bool learnsSpell = false;
    bool learnsKey = false;
    for (Stretch const& stretch : learning.weighed)
        for (PathStep const& step : stretch.steps)
            if (step.kind == StepKind::Learn)
            {
                learnsSpell = learnsSpell || step.id == R_ENCHANT;
                learnsKey = learnsKey || Recipes::IsScrollKey(step.id);
            }
    for (Purchase const& need : learning.needs)
        learnsKey = learnsKey || Recipes::IsScrollKey(need.spell);
    Check(learnsSpell && !learnsKey, "scroll: the scroll's recipe is learned as its spell, never by its key");
}

// Item use WI22e (WI.16, PLAN 3.18.5): a perk the bot knows is a use of its own craft (UpgradeUsesOf's spell want),
// cast outside the skill path. An enchanter at its cap (no stretch open) wants its ring enchant: (a) with the reagents
// held the queue casts it once, not for skill (ForOwnUse, the craft row's `perk`), and wants nothing; (b) short of
// reagents nothing is cast, the held dust is the perk's claim (a path material, kept from sale) and the units the bags
// lack are wants like the path's next materials; (c) a perk worth less than its reagents is neither cast nor wanted;
// an item want's claims are the cases above (CheckHand, CheckFirstLot), unchanged; (d) where nothing sells the
// essence (its price blocked), a bot short of it wants no perk reagent at all, while one holding it still casts.
// Controls: no want, no cast; perk_unwanted (before WI22e) wants nothing; perk_unclaimed leaves the held dust unkept;
// perk_any_worth casts the cheap perk; perk_sourceless wants the essence nothing sells (each caught)
void CheckPerkUse()
{
    constexpr std::uint16_t ENCH = static_cast<std::uint16_t>(Skill::Enchanting);
    constexpr std::uint32_t DUST = 34054;
    constexpr std::uint32_t ESSENCE = 34055;
    constexpr std::uint32_t R_RING = 44645;
    World world;
    Recipe ring = MakeRecipe(ENCH, R_RING, 0, {{DUST, 8}, {ESSENCE, 1}}, 400, 415, 5000);
    ring.effect = Recipes::Effect::Enchant;
    ring.productCount = 0;
    world.recipes = {ring};
    for (std::uint32_t const id : {DUST, ESSENCE})
        world.items.push_back(Fact(id));
    world.vendors = {{DUST, 20, 1, 1, 0}, {ESSENCE, 30, 1, 1, 0}};
    RecipeIndex const index = world.Index();

    PathBot bot = HandBot();
    bot.skills = {{ENCH, 450, 450}};
    bot.knownRecipes = {R_RING};
    bot.uses = {{0, R_RING, 50000.0f, 1}};
    auto const pathOf = [&](PathBot const& who)
    {
        PathWorld const paths = WorldOf(index, world);
        return Weigher(who, paths).Weigh();
    };
    auto const castOf = [](Path const& path) -> Craft const*
    {
        for (Craft const& craft : path.queue)
            if (craft.spell == R_RING)
                return &craft;
        return nullptr;
    };
    auto const wantOf = [](Path const& path, std::uint32_t item)
    {
        for (Want const& want : path.wants)
            if (want.item == item)
                return want.count;
        return 0u;
    };
    auto const usedOf = [](Path const& path, std::uint32_t item)
    {
        for (Material const& material : path.materials)
            if (material.item == item)
                return material.used - material.wanted;  // of the bags
        return 0u;
    };

    PathBot holds = bot;
    holds.held = {{DUST, 8}, {ESSENCE, 1}};
    Path const cast = pathOf(holds);
    Craft const* perk = castOf(cast);
    PathBot plain = holds;
    plain.uses.clear();
    Path const none = pathOf(plain);
    std::cout << "perk use (WI22e): held reagents " << QueueText(cast.queue) << ", wants " << cast.wants.size()
              << ", use worth " << cast.useWorth << "; control no want " << QueueText(none.queue) << "\n";
    Check(cast.chosen == NONE && perk && perk->casts == 1 && !perk->forSkill && !perk->other && !perk->forSale &&
              SkillPath::ForOwnUse(cast, R_RING) && cast.wants.empty() && cast.useWorth > 0.0,
          "perk (a): a known perk with its reagents held is cast once outside the skill path, wanting nothing");
    Check(!castOf(none) && !SkillPath::ForOwnUse(none, R_RING),
          "control no_want: without the perk's want the capped enchanter casts nothing (caught)");

    PathBot shortOf = bot;
    shortOf.held = {{DUST, 3}};
    Path const lacking = pathOf(shortOf);
    std::cout << "perk use (WI22e): 3 dust held " << QueueText(lacking.queue) << ", wants dust "
              << wantOf(lacking, DUST) << " essence " << wantOf(lacking, ESSENCE) << ", dust kept "
              << usedOf(lacking, DUST) << "\n";
    Check(!castOf(lacking) && wantOf(lacking, DUST) == 5 && wantOf(lacking, ESSENCE) == 1 && usedOf(lacking, DUST) == 3,
          "perk (b): short of reagents nothing is cast; the held dust is kept, the lacking units are wants");

    PathBot cheap = holds;
    cheap.uses = {{0, R_RING, 1.0f, 1}};
    PathBot cheapShort = shortOf;
    cheapShort.uses = cheap.uses;
    Path const cheapCast = pathOf(cheap);
    Path const cheapWant = pathOf(cheapShort);
    Check(!castOf(cheapCast) && !wantOf(cheapWant, DUST) && !wantOf(cheapWant, ESSENCE),
          "perk (c): a perk worth less than its reagents is neither cast nor wanted");

    // Economy 2 ED2c: 2 strength on the ring of a level 80 bot (a gain of 0.4 percent) with 100,000 gold to spend. Its
    // reagents cost 200 gold: more than the time the enchant saves, less than its share of the purse
    ScrollWorth::Piece finger;
    finger.piece.slot = 10;
    finger.piece.fits = true;
    finger.piece.score = 2.0f;
    finger.itemLevel = 200;
    ScrollWorth::Bot wearer;
    wearer.summedScore = 500.0f;
    wearer.level = 80;
    wearer.earnCopperPerMinute = 500.0f;
    wearer.hoursPerLevel = GearWorth::HoursPerLevel(80);
    wearer.spendable = 1000000000;
    ScrollWorth::Value const value = ScrollWorth::ValueOf(ScrollWorth::InputOf(finger, wearer), wearer);
    World dear = world;
    dear.vendors = {{DUST, 200000, 1, 1, 0}, {ESSENCE, 400000, 1, 1, 0}};
    RecipeIndex const dearIndex = dear.Index();
    // the path's word on the ring: "not_worth" or "cast"
    auto const wordAt = [&](std::uint32_t worth) -> std::string
    {
        PathBot owner = holds;
        owner.uses = {{0, R_RING, static_cast<float>(worth), 1}};
        PathWorld const paths = WorldOf(dearIndex, dear);
        Path const path = Weigher(owner, paths).Weigh();
        for (SkillPath::PerkNote const& one : path.perks)
            if (one.spell == R_RING)
                return one.word;
        return "";
    };
    std::cout << "perk use (ED2c): time worth " << value.time << ", worth " << value.worth << ", bound " << value.bound
              << "\n";
    Check(value.time && value.bound && wordAt(value.time) == "not_worth",
          "perk (e): control, by the time it saves the ring's enchant is not worth its reagents");
    Check(wordAt(value.worth) == "cast", "perk (e): by the share of the purse the same enchant is cast");

    World noEssence = world;
    noEssence.vendors = {{DUST, 20, 1, 1, 0}};
    RecipeIndex const bare = noEssence.Index();
    auto const bareOf = [&](PathBot const& who)
    {
        PathWorld const paths = WorldOf(bare, noEssence);
        return Weigher(who, paths).Weigh();
    };
    Path const sourcelessShort = bareOf(shortOf);
    Path const sourcelessHeld = bareOf(holds);
    std::cout << "perk use (WI22e): essence unsold, 3 dust held: wants " << sourcelessShort.wants.size()
              << ", dust kept " << usedOf(sourcelessShort, DUST) << "; all held " << QueueText(sourcelessHeld.queue)
              << "\n";
    Check(sourcelessShort.wants.empty() && !castOf(sourcelessShort) && usedOf(sourcelessShort, DUST) == 0,
          "perk (d): short of a reagent nothing sells, the perk is not wanted (no want waits forever)");
    Check(castOf(sourcelessHeld) != nullptr && SkillPath::ForOwnUse(sourcelessHeld, R_RING),
          "perk (d): with that reagent held the perk is still cast");
}

// Economy EC55a (EC.22): a known recipe whose piece of gear beats its materials is cast once to wear, as a perk is. Two
// chests and a pair of gloves a capped smith can make: the chest most worth above its bars takes the slot, the gloves
// theirs; short of bars the lacking ones are wanted; a piece not worth its bars is neither made nor wanted
void CheckOwnPiece()
{
    constexpr std::uint32_t BARS = 2840;
    constexpr std::uint32_t CHEST_A = 2851;
    constexpr std::uint32_t CHEST_B = 2852;
    constexpr std::uint32_t GLOVES = 2853;
    constexpr std::uint32_t R_CHEST_A = 9101;
    constexpr std::uint32_t R_CHEST_B = 9102;
    constexpr std::uint32_t R_GLOVES = 9103;
    constexpr std::uint32_t SLOT_CHEST = 1u << 4;
    constexpr std::uint32_t SLOT_HANDS = 1u << 9;
    World world;
    world.recipes = {MakeRecipe(SMITH, R_CHEST_A, CHEST_A, {{BARS, 4}}, 20, 40, 3000),
                     MakeRecipe(SMITH, R_CHEST_B, CHEST_B, {{BARS, 6}}, 20, 40, 3000),
                     MakeRecipe(SMITH, R_GLOVES, GLOVES, {{BARS, 2}}, 20, 40, 3000)};
    for (std::uint32_t const id : {BARS, CHEST_A, CHEST_B, GLOVES})
        world.items.push_back(Fact(id));
    world.vendors = {{BARS, 20, 1, 1, 0}};
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.skills = {{SMITH, 450, 450}};
    bot.knownRecipes = {R_CHEST_A, R_CHEST_B, R_GLOVES};
    bot.held = {{BARS, 20}};
    bot.uses = {{CHEST_A, 0, 40000.0f, 1, SLOT_CHEST},
                {CHEST_B, 0, 50000.0f, 1, SLOT_CHEST},
                {GLOVES, 0, 30000.0f, 1, SLOT_HANDS}};
    auto const pathOf = [&](PathBot const& who)
    {
        PathWorld const paths = WorldOf(index, world);
        return Weigher(who, paths).Weigh();
    };
    auto const castsOf = [](Path const& path, std::uint32_t spell)
    {
        std::uint32_t casts = 0;
        for (Craft const& craft : path.queue)
            if (craft.spell == spell && !craft.forSale)
                casts += craft.casts;
        return casts;
    };
    auto const wordOf = [](Path const& path, std::uint32_t item) -> std::string
    {
        for (SkillPath::PerkNote const& note : path.perks)
            if (note.item == item)
                return note.word;
        return "";
    };
    auto const barsWanted = [](Path const& path)
    {
        std::uint32_t count = 0;
        for (Want const& want : path.wants)
            count += want.item == BARS ? want.count : 0;
        return count;
    };
    Path const made = pathOf(bot);
    std::cout << "own piece (EC55a): " << QueueText(made.queue) << "\n";
    Check(castsOf(made, R_CHEST_B) == 1 && castsOf(made, R_GLOVES) == 1 && !castsOf(made, R_CHEST_A) &&
              SkillPath::ForOwnUse(made, R_CHEST_B) && made.wants.empty(),
          "own piece (a): one piece for each slot, the one most worth above its materials, once");
    Check(wordOf(made, CHEST_A) == "slot_filled" && wordOf(made, CHEST_B) == "cast", "own piece (a): the notes say so");

    PathBot holds = bot;
    holds.held.push_back({CHEST_A, 1});
    Path const held = pathOf(holds);
    Check(!castsOf(held, R_CHEST_A) && !castsOf(held, R_CHEST_B) && castsOf(held, R_GLOVES) == 1,
          "own piece (b): a held upgrade takes its slot until it is worn; no second one is made");

    PathBot shortOf = bot;
    shortOf.held = {{BARS, 3}};
    shortOf.uses = {{CHEST_B, 0, 50000.0f, 1, SLOT_CHEST}};
    Path const lacking = pathOf(shortOf);
    Check(!castsOf(lacking, R_CHEST_B) && barsWanted(lacking) == 3 && wordOf(lacking, CHEST_B) == "wanted",
          "own piece (c): three of six bars held, the other three are wanted");
    SkillPath::Material const* const bars = MaterialOf(lacking, BARS);
    Check(bars && bars->used == 6 && bars->wanted == 3 && bars->copperEach > 0 && bars->source,
          "own piece (c): the bars are a material of the path, with their source and price, so the bot gets them");

    PathBot cheap = bot;
    cheap.uses = {{CHEST_B, 0, 1.0f, 1, SLOT_CHEST}};
    PathBot cheapShort = cheap;
    cheapShort.held = {};
    Check(!castsOf(pathOf(cheap), R_CHEST_B) && !barsWanted(pathOf(cheapShort)),
          "own piece (d): a piece worth less than its materials is neither made nor wanted");
    PathBot dearer = bot;
    dearer.uses = {{CHEST_A, 0, 1.0f, 1, SLOT_CHEST}, {CHEST_B, 0, 50000.0f, 1, SLOT_CHEST}};
    std::reverse(dearer.uses.begin(), dearer.uses.end());
    Check(castsOf(pathOf(dearer), R_CHEST_B) == 1,
          "own piece (e): a refused piece leaves its slot to another, whatever the wants' order");

    // ED11a: two pieces for two slots, each short of a part of its own that a trainer teaches for 600 copper
    constexpr std::uint32_t PLATES = 2854;
    constexpr std::uint32_t STUDS = 2855;
    constexpr std::uint32_t R_PLATES = 9104;
    constexpr std::uint32_t R_STUDS = 9105;
    world.recipes[0].reagents = {{PLATES, 1}};
    world.recipes[2].reagents = {{STUDS, 1}};
    for (auto const& [spell, item] : {std::pair{R_PLATES, PLATES}, std::pair{R_STUDS, STUDS}})
    {
        Recipe part = MakeRecipe(SMITH, spell, item, {{BARS, 1}}, 20, 40, 3000);
        Trainer(part, 20, 600);
        world.recipes.push_back(part);
        world.items.push_back(Fact(item));
    }
    RecipeIndex const parted = world.Index();
    PathBot two = bot;
    two.knownRecipes = {R_CHEST_A, R_GLOVES};
    two.uses = {{CHEST_A, 0, 40000.0f, 1, SLOT_CHEST}, {GLOVES, 0, 30000.0f, 1, SLOT_HANDS}};
    auto const wanted = [&](std::uint32_t money)
    {
        two.money = money;
        PathWorld const paths = WorldOf(parted, world);
        Path const path = Weigher(two, paths).Weigh();
        return std::pair{wordOf(path, CHEST_A), wordOf(path, GLOVES)};
    };
    using Words = std::pair<std::string, std::string>;
    Check(wanted(1199) == Words{"wanted", "no_source"},
          "own piece (f): two fees that together pass the gold give one piece, the one most worth");
    Check(wanted(1200) == Words{"wanted", "wanted"} && wanted(599) == Words{"no_source", "no_source"},
          "own piece (f): gold for both gives both, gold for none gives none");

    // ED5e: the same when the parts sold cheaply but buyers now ask for them in vain; without asks both are bought
    auto const listed = [&](std::uint32_t money, std::uint32_t asked)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AddAsked(*snapshot, PLATES, 1, asked, 1);
        AddAsked(*snapshot, STUDS, 1, asked, 1);
        two.money = money;
        PathWorld paths = WorldOf(parted, world);
        paths.market = {snapshot, {}, {}, {}};
        Path const path = Weigher(two, paths).Weigh();
        return std::pair{wordOf(path, CHEST_A), wordOf(path, GLOVES)};
    };
    Check(listed(1199, 40) == Words{"wanted", "no_source"} && listed(1200, 40) == Words{"wanted", "wanted"} &&
              listed(599, 40) == Words{"no_source", "no_source"},
          "ED5e: parts asked for in vain cost their pieces the fees, which add up over the pieces");
    Check(listed(599, 0) == Words{"wanted", "wanted"}, "ED5e control: parts nobody asks for in vain are bought");

    // a held part whose recipe is still to learn costs the piece the auction's price, asked for in vain or not
    for (std::uint32_t const asked : {0u, 40u})
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AddAsked(*snapshot, PLATES, 1000000, asked, 1000000);
        PathBot has = two;
        has.held = {{PLATES, 1}};
        has.uses = {{CHEST_A, 0, 40000.0f, 1, SLOT_CHEST}};
        PathWorld paths = WorldOf(parted, world);
        paths.market = {snapshot, {}, {}, {}};
        Check(
            wordOf(Weigher(has, paths).Weigh(), CHEST_A) == "not_worth",
            "ED5e: a held part dearer than its piece is not used up, " + std::to_string(asked) + " asked for in vain");
    }
}

// WPC35b: a product no vendor pays for and nobody lists sells in a climb as its crafter's first lot (AH11g), as
// IncomeWorth counts it. An enchanter at 1 with dust held, vellum at auction only and no scroll listed: the scroll's
// skill-up is cheaper than the gear enchant's, the climb takes it and keeps vellum as a material. Controls: the rule
// before (the scroll sold for nothing) leaves it dearer by a vellum and no climb makes a scroll; a scroll the market
// never lists (the view's vendorOnly: no vendor price and no reference value) gets no first lot either
void CheckScrollFirstLot()
{
    constexpr std::uint16_t ENCH = static_cast<std::uint16_t>(Skill::Enchanting);
    constexpr std::uint32_t DUST = 10940;
    constexpr std::uint32_t VELLUM = 38682;
    constexpr std::uint32_t SCROLL = 38679;
    constexpr std::uint32_t ROD = 6218;
    constexpr std::uint32_t R_ENCHANT = 7418;
    constexpr std::uint32_t R_ROD = 7421;
    World world;
    Recipe enchant = MakeRecipe(ENCH, R_ENCHANT, 0, {{DUST, 1}}, 30, 70, 3000);
    enchant.effect = Recipes::Effect::Enchant;
    enchant.productCount = 0;
    enchant.scroll = SCROLL;
    enchant.vellumClass = Recipes::VELLUM_ARMOR;
    Recipe rod = MakeRecipe(ENCH, R_ROD, ROD, {{DUST, 1}}, 60, 90, 3000);
    rod.minRank = 50;
    Trainer(rod, 50, 100);
    world.recipes = {enchant, rod};
    world.rungs = Ladder(ENCH, 7411);
    for (std::uint32_t const id : {DUST, SCROLL, ROD})
        world.items.push_back(Fact(id));
    ItemFact vellum = Fact(VELLUM);
    vellum.itemClass = Recipes::ITEM_CLASS_TRADE_GOODS;
    vellum.subClass = Recipes::VELLUM_ARMOR;
    vellum.itemLevel = 1;
    world.items.push_back(vellum);
    // dust at 2 silver, vellum at 40 copper: a scroll's inputs above the 1 silver minimum deposit, so its first lot
    // lists (a scroll of 60 copper does not: its floor lies above its ask). No vendor sells vellum (npc_vendor)
    world.vendors = {{DUST, 200, 1, 1, 0}};
    world.sell[ROD] = 500;
    RecipeIndex const index = world.Index();

    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    AuctionIndex::TypicalPrice& typical = snapshot->items[VELLUM].typical;  // the scribes' lots stood (wpc-scroll)
    typical.unitPrice = 40;
    typical.sample = 10;
    typical.weight = 10.0;
    snapshot->items[VELLUM].record = {10.0, 24.0};
    PathBot bot = HandBot();
    bot.skills = {{ENCH, 1, 75}};
    bot.knownRecipes = {R_ENCHANT};
    bot.held = {{DUST, 20}};
    bot.climbs = {ENCH};  // a profession session's climb (WPC29f): the cheapest skill-ups, whatever the stretch brings
    auto const run = [&](bool listed)
    {
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        paths.own.drawId = 1;  // the crafter's mark-up draw
        if (!listed)
            paths.market.vendorOnly = [](std::uint32_t item) { return item == SCROLL; };
        Weigher const weigher(bot, paths);
        std::vector<Option> const options = weigher.Options(ENCH, 1);
        double gear = 0.0;
        double scroll = 0.0;
        bool both = false;
        for (Option const& option : options)
            if (option.id == R_ENCHANT)
                gear = option.value;
            else if (option.id == Recipes::ScrollKey(R_ENCHANT))
            {
                scroll = option.value;
                both = true;
            }
        Path const path = Weighed(bot, paths);
        bool scrollStep = false;
        if (path.chosen != NONE)
            for (PathStep const& step : path.weighed[path.chosen].steps)
                scrollStep = scrollStep || (step.kind == StepKind::Craft && step.id == Recipes::ScrollKey(R_ENCHANT));
        std::cout << "scroll first lot (WPC35b" << (listed ? "" : ", never listed") << "): gear " << gear << ", scroll "
                  << scroll << "; "
                  << (path.chosen == NONE ? std::string("none chosen (") + ReasonWord(path.reason) + ")"
                                          : "chosen " + std::to_string(path.weighed[path.chosen].from) + "->" +
                                                std::to_string(path.weighed[path.chosen].to))
                  << (scrollStep ? ", scroll step" : "") << (MaterialOf(path, VELLUM) ? ", vellum kept" : "")
                  << "; queue " << QueueText(path.queue) << "\n";
        return std::make_tuple(both && scroll < gear, path.chosen != NONE && scrollStep && MaterialOf(path, VELLUM));
    };
    auto const [cheaper, climbs] = run(true);
    Check(cheaper && climbs,
          "scroll first lot: the scroll's skill-up is cheaper than the gear enchant's, the climb "
          "makes scrolls and keeps vellum as a material");
    auto const [unlistedCheaper, unlistedClimbs] = run(false);
    Check(!unlistedCheaper && !unlistedClimbs,
          "control never_listed: a scroll the market never lists gets no first lot, no climb makes one (caught)");

    // WPC35d: a flush bot (need factor a tenth of the exchange) counts the dust its vendor sells at 2 silver at 20
    // neutral copper; the material keeps the 200 it pays, which a made scroll's cost reads (SkillPathLive.cpp
    // MaterialCopperEach, AH.17: a first lot starts at what it cost to make). Control: the neutral number alone (the
    // rule before) puts the scroll's dust at a tenth of its price
    PathBot flush = bot;
    flush.rates.factor = 0.1f;
    PathWorld paths = WorldOf(index, world);
    paths.market = Market::View{snapshot, {}, {}, {}};
    paths.own.drawId = 1;
    Path const flushPath = Weighed(flush, paths);
    Material const* const kept = MaterialOf(flushPath, DUST);
    std::uint32_t const neutral = kept ? kept->copperEach : 0;
    std::uint32_t const paid = kept ? kept->paidCopperEach : 0;
    std::cout << "scroll dust's copper (WPC35d, flush bot): "
              << (flushPath.chosen == NONE ? std::string("none chosen (") + ReasonWord(flushPath.reason) + ")"
                                           : "chosen " + std::to_string(flushPath.weighed[flushPath.chosen].from) +
                                                 "->" + std::to_string(flushPath.weighed[flushPath.chosen].to))
              << ", dust neutral " << neutral << ", paid " << paid << "\n";
    Check(kept && paid == 200 && std::max(neutral, paid) == 200,
          "made cost: a flush bot's dust keeps the 200 copper it pays beside the path's neutral number");
    Check(kept && neutral < 200, "control neutral_only: the path's neutral copper alone is under the price (caught)");
}

// WA7b (PLAN 3.7, professions WR.6): a craft for sale is the last claim. Five bars held; the bracers are a use (two
// bars), the chain sells at the auction: the chain takes the three bars the use leaves. None where the bars fetch more
// than the chains, none without a market
void CheckSaleClaim()
{
    constexpr std::uint32_t CHAIN = 9302;
    constexpr std::uint32_t R_CHAIN = 9301;
    World world = HandWorld();
    world.recipes.push_back(MakeRecipe(SMITH, R_CHAIN, CHAIN, {{BAR, 1}}, 15, 50, 1000));
    world.items.push_back(Fact(CHAIN));
    world.sell[CHAIN] = 5;
    world.sell[BAR] = 2;
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.knownRecipes = {R_BRACERS, R_CHAIN};
    bot.held = {{BAR, 5}};
    bot.consumables = {{BRACERS, 1, 0, 100.0f}};
    auto const marketOf = [=](std::uint32_t chain, std::uint32_t bar)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        for (auto const& [item, price] : {std::pair{CHAIN, chain}, std::pair{BAR, bar}})
            if (price)
            {
                AuctionIndex::TypicalPrice& typical = snapshot->items[item].typical;
                typical.unitPrice = price;
                typical.sample = 10;
                typical.weight = 10.0;
                snapshot->items[item].record = {10.0, 24.0};
            }
        return Market::View{snapshot, {}, {}, {}};
    };
    auto const queueOf = [&](Market::View const& market)
    {
        PathWorld paths = WorldOf(index, world);
        paths.market = market;
        Weigher const weigher(bot, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path.queue;
    };
    Market::View const sells = marketOf(20000, 0);
    Market::View const dearBars = marketOf(20000, 100000);
    std::vector<Craft> const sold = queueOf(sells);
    std::vector<Craft> const kept = queueOf(dearBars);
    std::vector<Craft> const plain = queueOf({});
    std::cout << "sale claim (WA7b): market " << QueueText(sold) << "; bars dearer than chains " << QueueText(kept)
              << "; no market " << QueueText(plain) << "\n";
    Check(sold.size() == 2 && sold[0].spell == R_BRACERS && sold[0].casts == 1 && !sold[0].forSale &&
              sold[1].spell == R_CHAIN && sold[1].casts == 3 && sold[1].forSale && !sold[1].forSkill,
          "sale: the use's bracers first, then three chains for sale from the bars the use leaves");
    Check(kept.size() == 1 && !kept[0].forSale, "sale: no chain where the bars fetch more than the chains");
    Check(plain.size() == 1 && !plain[0].forSale, "sale: no craft for sale without a market");

    // ED5e: held bars a smelt still to learn would make cost the sale the auction's price, asked for in vain or not
    World smelts = world;
    Trainer(smelts.recipes[0], 25, 100);
    RecipeIndex const smeltsIndex = smelts.Index();
    std::vector<std::uint64_t> costs;
    for (std::uint32_t const asked : {0u, 40u})
    {
        Market::View const market = marketOf(20000, 0);
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>(*market.snapshot);
        AddAsked(*snapshot, BAR, 3000, asked, 3000);
        PathWorld paths = WorldOf(smeltsIndex, smelts);
        paths.market = {snapshot, {}, {}, {}};
        Weigher const weigher(bot, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        for (Craft const& craft : path.queue)
            if (craft.forSale)
                costs.push_back(craft.copperEach);
    }
    std::cout << "  a chain's bars cost the sale, asked for in vain or not:";
    for (std::uint64_t const cost : costs)
        std::cout << " " << cost;
    std::cout << "\n";
    Check(costs.size() == 2 && costs[0] == 3000 && costs[1] == costs[0],
          "ED5e: a sale's held bars keep the auction's price when buyers ask for them in vain");

    // The need for money decides no sale: a stud bought at 1 gold counts 1 gold at every share, as the proceeds do. At
    // the need factor alone a flush bot sold the band under its studs and a poor one never made it
    constexpr std::uint32_t STUD = 9303;
    constexpr std::uint32_t BAND = 9304;
    constexpr std::uint32_t R_BAND = 9305;
    world.recipes.push_back(MakeRecipe(SMITH, R_BAND, BAND, {{STUD, 1}}, 15, 50, 1000));
    world.items.push_back(Fact(STUD));
    world.items.push_back(Fact(BAND));
    world.vendors.push_back({STUD, 10000, 1, 1, 0});
    RecipeIndex const studded = world.Index();
    for (float const share : {0.1f, 1.0f, 4.0f})
        for (std::uint32_t const price : {5000u, 20000u})
        {
            PathBot maker = HandBot();
            maker.knownRecipes = {R_BAND};
            maker.held = {{STUD, 1}};
            maker.rates.factor = maker.rates.exchange * share;
            auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
            snapshot->items[BAND].typical.unitPrice = price;
            snapshot->items[BAND].typical.sample = 10;
            snapshot->items[BAND].typical.weight = 10.0;
            snapshot->items[BAND].record = {10.0, 24.0};
            PathWorld paths = WorldOf(studded, world);
            paths.market = Market::View{snapshot, {}, {}, {}};
            Weigher const weigher(maker, paths);
            Path path;
            weigher.TakeClaims(path, weigher.Claim(path));
            bool const made = path.queue.size() == 1 && path.queue[0].forSale && path.queue[0].copperEach >= 10000;
            Check(price > 10000 ? made : path.queue.empty(), "sale: a band at " + std::to_string(price) +
                                                                 " of a stud at 10000, need share " +
                                                                 std::to_string(share) + ": " + QueueText(path.queue));
        }
}

// WPC42 (WPC.35): a craft with a wait is made once per wait. Two transmutes of one category (310, 20 h) and a plain
// recipe. (a) for sale: one cast, the better net; the other's product by a recipe without a wait. (b) for skill: one
// cast in the climb, the cheaper, a plain recipe the rest. (c) none while either cools. (d) no stretch of transmutes
// alone. (e) none where a cast may give no skill-up. (f) a wait of the spell's own. (g) no material priced or expanded
// by a transmute. Controls: the same
// world with the waits taken off, or with a wait of its own on each
void CheckWaits()
{
    constexpr std::uint32_t AIR = 7082;
    constexpr std::uint32_t FIRE = 7078;
    constexpr std::uint32_t WATER = 7080;
    constexpr std::uint32_t UNDEATH = 12808;
    constexpr std::uint32_t PLAIN = 9321;
    constexpr std::uint32_t MILE = 9323;
    constexpr std::uint32_t R_FIRE = 17559;
    constexpr std::uint32_t R_UNDEATH = 17564;
    constexpr std::uint32_t R_PLAIN = 9320;
    constexpr std::uint32_t R_MILE = 9322;
    constexpr std::uint32_t TRANSMUTE = 310;
    constexpr std::uint32_t TWENTY_HOURS = 72000;
    World world = HandWorld();
    world.recipes = {MakeRecipe(SMITH, R_FIRE, FIRE, {{AIR, 1}}, 60, 100, 1500),
                     MakeRecipe(SMITH, R_UNDEATH, UNDEATH, {{WATER, 1}}, 60, 100, 1500),
                     MakeRecipe(SMITH, R_PLAIN, PLAIN, {{THREAD, 1}}, 60, 100, 1500),
                     MakeRecipe(SMITH, R_MILE, MILE, {{HIDE, 1}}, 60, 100, 1500)};
    for (std::size_t at = 0; at < 2; ++at)
    {
        world.recipes[at].cooldownCategory = TRANSMUTE;
        world.recipes[at].categorySeconds = TWENTY_HOURS;
    }
    Trainer(world.recipes[3], 40, 100);
    for (std::uint32_t const id : {AIR, FIRE, WATER, UNDEATH, PLAIN, MILE})
        world.items.push_back(Fact(id));
    world.vendors = {{THREAD, 50, 1, 3, 0}, {AIR, 2, 1, 1, 0}, {WATER, 1, 1, 1, 0}};
    World plain = world;  // no waits
    World own = world;    // each its own wait (Brilliant Glass)
    for (std::size_t at = 0; at < 2; ++at)
    {
        plain.recipes[at].cooldownCategory = plain.recipes[at].categorySeconds = 0;
        own.recipes[at].cooldownCategory = own.recipes[at].categorySeconds = 0;
        own.recipes[at].cooldownSeconds = TWENTY_HOURS;
    }
    PathBot bot = HandBot();
    bot.skills = {{SMITH, 30, 75}};
    bot.knownRecipes = {R_FIRE, R_UNDEATH, R_PLAIN};
    auto const castsOf = [](std::vector<Craft> const& queue, std::uint32_t spell)
    {
        std::uint32_t casts = 0;
        for (Craft const& craft : queue)
            casts += craft.spell == spell ? craft.casts : 0;
        return casts;
    };

    // (a) for sale: undeath sells dearer than fire; ten of each input held
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    for (auto const& [item, price] : {std::pair{FIRE, 5000u}, {UNDEATH, 9000u}, {AIR, 2u}, {WATER, 1u}})
    {
        AuctionIndex::TypicalPrice& typical = snapshot->items[item].typical;
        typical.unitPrice = price;
        typical.sample = 10;
        typical.weight = 10.0;
        snapshot->items[item].record = {10.0, 24.0};
    }
    Market::View const market{snapshot, {}, {}, {}};
    auto const saleOf = [&](World const& from, PathBot const& seller)
    {
        RecipeIndex const index = from.Index();
        PathWorld paths = WorldOf(index, from);
        paths.market = market;
        Weigher const weigher(seller, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path.queue;
    };
    PathBot seller = bot;
    seller.held = {{AIR, 10}, {WATER, 10}, {THREAD, 10}};
    PathBot cools = seller;
    cools.cooling = {R_FIRE};
    std::vector<Craft> const sold = saleOf(world, seller);
    std::vector<Craft> const each = saleOf(own, seller);
    std::vector<Craft> const often = saleOf(plain, seller);
    std::vector<Craft> const none = saleOf(world, cools);
    std::vector<Craft> const other = saleOf(own, cools);
    World second = world;  // fire by a recipe without a wait too, dearer by its thread
    second.recipes.push_back(MakeRecipe(SMITH, 17999, FIRE, {{THREAD, 1}}, 60, 100, 1500));
    PathBot two = seller;
    two.knownRecipes.push_back(17999);
    std::vector<Craft> const both = saleOf(second, two);
    std::cout << "waits (WPC42) sale: " << QueueText(sold) << "; fire cools " << QueueText(none)
              << "; fire made plainly " << QueueText(both) << "; waits of their own " << QueueText(each) << ", cooling "
              << QueueText(other) << "; without waits " << QueueText(often) << "\n";
    Check(sold.size() == 1 && castsOf(sold, R_UNDEATH) == 1 && sold[0].forSale,
          "waits (a): two transmutes of one category, one cast for sale, the better");
    Check(none.empty(), "waits (c): no transmute for sale while one of its category cools");
    Check(castsOf(both, R_UNDEATH) == 1 && !castsOf(both, R_FIRE) && castsOf(both, 17999) > 1,
          "waits (a): the product whose transmute lost the wait is made by its other recipe");
    Check(castsOf(each, R_FIRE) == 1 && castsOf(each, R_UNDEATH) == 1 && !castsOf(other, R_FIRE) &&
              castsOf(other, R_UNDEATH) == 1,
          "waits (f): spells with waits of their own are cast once each, and one cools alone");
    Check(castsOf(often, R_UNDEATH) > 1, "waits (a) control: without the waits many casts of one transmute");

    // (b) to (e): the climb from 30 to 50 and its casts of the bags
    auto const climbOf = [&](World const& from, PathBot const& climber, std::uint32_t at = 30, std::uint32_t to = 50)
    {
        RecipeIndex const index = from.Index();
        PathWorld const paths = WorldOf(index, from);
        return Weigher(climber, paths).Climb(SMITH, at, to);
    };
    auto const stepsOf = [](Stretch const& stretch, std::uint32_t spell)
    {
        double casts = 0.0;
        for (PathStep const& step : stretch.steps)
            casts += step.kind == StepKind::Craft && step.id == spell ? step.casts : 0.0;
        return casts;
    };
    PathBot cooling = bot;
    cooling.cooling = {R_FIRE};
    PathBot alone = bot;
    alone.knownRecipes = {R_FIRE, R_UNDEATH};
    World bare = world;
    bare.recipes.erase(bare.recipes.begin() + 2, bare.recipes.end());
    World barePlain = plain;
    barePlain.recipes.erase(barePlain.recipes.begin() + 2, barePlain.recipes.end());
    Stretch const climb = climbOf(world, bot);
    Stretch const blocked = climbOf(world, cooling);
    Stretch const only = climbOf(bare, alone);
    Stretch const late = climbOf(world, bot, 65, 75);
    Stretch const apiece = climbOf(own, bot);
    Stretch const free = climbOf(plain, bot);
    Stretch const freeOnly = climbOf(barePlain, alone);
    std::cout << "waits climb 30-50, casts undeath/fire/plain: " << stepsOf(climb, R_UNDEATH) << "/"
              << stepsOf(climb, R_FIRE) << "/" << stepsOf(climb, R_PLAIN) << "; cooling " << stepsOf(blocked, R_UNDEATH)
              << "/" << stepsOf(blocked, R_FIRE) << "/" << stepsOf(blocked, R_PLAIN) << "; transmutes alone "
              << ReasonWord(only.reason) << " at " << only.blockedAt << "; controls " << stepsOf(apiece, R_UNDEATH)
              << "/" << stepsOf(apiece, R_FIRE) << ", " << stepsOf(free, R_UNDEATH) << "/" << stepsOf(free, R_FIRE)
              << "\n";
    Check(climb.reason == Reason::Open && Near(stepsOf(climb, R_UNDEATH), 1.0) && Near(stepsOf(climb, R_FIRE), 0.0) &&
              Near(stepsOf(climb, R_PLAIN), 19.0),
          "waits (b): one transmute in the climb, the cheaper; the plain recipe the rest");
    Check(blocked.reason == Reason::Open && Near(stepsOf(blocked, R_UNDEATH) + stepsOf(blocked, R_FIRE), 0.0),
          "waits (c): no transmute in the climb while the category cools");
    Check(only.reason == Reason::NoSource && only.blockedAt == 31,
          "waits (d): a stretch of transmutes alone is blocked");
    Check(late.reason == Reason::Open && Near(stepsOf(late, R_UNDEATH) + stepsOf(late, R_FIRE), 0.0),
          "waits (e): no transmute where one cast may give no skill-up");
    Check(Near(stepsOf(apiece, R_UNDEATH), 1.0) && Near(stepsOf(apiece, R_FIRE), 1.0),
          "waits (f): the climb casts each transmute with a wait of its own once");
    Check(stepsOf(free, R_UNDEATH) > 1.0 && freeOnly.reason == Reason::Open,
          "waits (b), (d) control: without the waits one transmute again and again, and a climb of them alone");

    // the whole path of a climber: the queue holds the one cast, the wants one unit; a use takes the wait first
    PathBot climber = bot;
    climber.climbs = {SMITH};
    climber.held = {{WATER, 10}, {AIR, 10}};
    RecipeIndex const index = world.Index();
    Path const path = Weigh(climber, WorldOf(index, world));
    PathBot user = climber;
    user.consumables = {{FIRE, 5, 0, 100.0f}};
    Path const used = Weigh(user, WorldOf(index, world));
    RecipeIndex const plainIndex = plain.Index();
    Path const usedFree = Weigh(user, WorldOf(plainIndex, plain));
    std::cout << "waits path: " << QueueText(path.queue) << "; five fires used " << QueueText(used.queue)
              << "; without waits " << QueueText(usedFree.queue) << "\n";
    Check(path.chosen >= 0 && castsOf(path.queue, R_UNDEATH) == 1 && !castsOf(path.queue, R_FIRE),
          "waits (b): the queue casts the climb's one transmute");
    Check(castsOf(used.queue, R_FIRE) == 1 && !castsOf(used.queue, R_UNDEATH),
          "waits: a use takes the wait, the climb's transmute is not queued beside it");
    Check(castsOf(usedFree.queue, R_FIRE) > 1, "waits control: without the waits a use casts as often as it wants");

    // (g) the material rules
    Materials::Bot pricing;
    pricing.skills = {{SMITH, 30u}};
    std::set<std::uint32_t> const known = {R_FIRE, R_UNDEATH};
    pricing.known = &known;
    Check(Materials::Pricer(index, pricing).UnitCost(FIRE).Blocked() &&
              Materials::Pricer(plainIndex, pricing).UnitCost(FIRE).kind == Materials::Kind::Made,
          "waits (g): no material is priced by a transmute; the same recipe without its wait is");
}

// Economy EC19 (EC.13, EC.14): a craft for sale makes what buyers want. Ninety bars held; a bag (three bars) buyers
// asked for and found no lot of, a pouch (one bar) others list and nobody buys or asks for (w7's cooked food). (a) bags
// for sale, a lot of the four units asked for, priced at the asks' median limit; no pouch. (b) the lot stays within
// MAX_LOT where the asks ask for more. (c) none where the asks offered less than the bars cost. (d) a pouch sold in the
// window is made without an ask. (e) offers within the asks' limits answer them: no bag; dearer offers leave them open.
// (f) a bag that sold under its bars' cost while asks stand is made at the asks, a lot of the units asked
void CheckSaleAsks()
{
    constexpr std::uint32_t BAG = 9306;
    constexpr std::uint32_t R_BAG = 9305;
    constexpr std::uint32_t POUCH = 9308;
    constexpr std::uint32_t R_POUCH = 9307;
    World world = HandWorld();
    world.recipes.push_back(MakeRecipe(SMITH, R_BAG, BAG, {{BAR, 3}}, 15, 50, 1000));
    world.recipes.push_back(MakeRecipe(SMITH, R_POUCH, POUCH, {{BAR, 1}}, 15, 50, 1000));
    world.items.push_back(Fact(BAG));
    world.items.push_back(Fact(POUCH));
    world.sell[BAG] = 5;
    world.sell[POUCH] = 5;
    world.sell[BAR] = 2;
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.knownRecipes = {R_BAG, R_POUCH};
    bot.held = {{BAR, 90}};
    // the bars priced at 100 and selling; the bag's asks (limits per unit, units in all); the pouch's sales
    enum class Pouch
    {
        None,
        Standing,
        Sells
    };
    auto const marketOf = [&](std::vector<std::uint32_t> const& limits, std::uint32_t units, Pouch pouchState,
                              std::uint32_t bagOffered = 0, std::uint32_t bagCheapest = 0, std::uint32_t bagSold = 0)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AuctionIndex::TypicalPrice& bar = snapshot->items[BAR].typical;
        bar.unitPrice = 100;
        bar.sample = 10;
        bar.weight = 10.0;
        snapshot->items[BAR].record = {10.0, 24.0};
        if (!limits.empty())
        {
            AuctionIndex::UnmetAsks& asks = snapshot->items[BAG].unmet;
            asks.asks = static_cast<std::uint32_t>(limits.size());
            asks.units = units;
            asks.limits = limits;
            asks.topLimit = *std::max_element(limits.begin(), limits.end());
        }
        snapshot->items[BAG].offers.units = bagOffered;
        snapshot->items[BAG].offers.auctions = bagOffered;
        snapshot->items[BAG].offers.cheapestUnitBuyout = bagCheapest;
        if (bagSold)
        {
            AuctionIndex::TypicalPrice& bag = snapshot->items[BAG].typical;
            bag.unitPrice = bagSold;
            bag.sample = 5;
            bag.weight = 5.0;
            bag.basis = AuctionIndex::PriceBasis::Sales;
            snapshot->items[BAG].record = {5.0, 24.0};
        }
        if (pouchState != Pouch::None)
        {
            bool const sells = pouchState == Pouch::Sells;
            AuctionIndex::TypicalPrice& pouch = snapshot->items[POUCH].typical;
            pouch.unitPrice = sells ? 400 : 2000;
            pouch.sample = sells ? 10 : 0;
            pouch.weight = sells ? 10.0 : 0.0;
            pouch.basis = sells ? AuctionIndex::PriceBasis::Sales : AuctionIndex::PriceBasis::Offers;
            snapshot->items[POUCH].record = sells ? AuctionIndex::Record{10.0, 24.0} : AuctionIndex::Record{0.0, 1.0};
        }
        Market::View view{snapshot, {}, {}, [](std::uint32_t) { return 5u; }};
        return view;
    };
    auto const queueOf = [&](Market::View const& market)
    {
        PathWorld paths = WorldOf(index, world);
        paths.market = market;
        paths.own.drawId = 1;
        Weigher const weigher(bot, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path.queue;
    };
    auto const castsOf = [](std::vector<Craft> const& queue, std::uint32_t spell)
    {
        for (Craft const& craft : queue)
            if (craft.spell == spell && craft.forSale)
                return craft.casts;
        return 0u;
    };
    std::vector<std::uint32_t> const limits = {1500, 1200, 1800};
    Market::View const asked = marketOf(limits, 4, Pouch::Standing);
    std::vector<Craft> const made = queueOf(asked);
    std::uint32_t const median = Market::AskedEach(asked.snapshot->Find(BAG)->unmet);
    double const each = asked.AskedOf(BAG, 5);
    std::cout << "sale by asks (EC19): asks 3 for 4 bags " << QueueText(made) << " (median limit " << median
              << ", proceeds " << each << " each)\n";
    Check(castsOf(made, R_BAG) == 4 && !castsOf(made, R_POUCH) && median == 1500 && each > 300.0,
          "sale by asks (a): four bags for the four units asked at the asks' median 1500, no pouch nobody asks for");

    std::vector<Craft> const many = queueOf(marketOf(limits, 50, Pouch::None));
    std::vector<Craft> const cheap = queueOf(marketOf({50, 60}, 4, Pouch::None));
    std::vector<Craft> const sold = queueOf(marketOf({}, 0, Pouch::Sells));
    std::vector<Craft> const none = queueOf(marketOf({}, 0, Pouch::None));
    std::cout << "sale by asks (b-d): 50 units asked " << QueueText(many) << "; asks at 50-60 c " << QueueText(cheap)
              << "; the pouch sells, no ask " << QueueText(sold) << "; nothing asked nor sold " << QueueText(none)
              << "\n";
    Check(castsOf(many, R_BAG) == Market::MAX_LOT,
          "sale by asks (b): 50 units asked make a lot of MAX_LOT (" + std::to_string(Market::MAX_LOT) + ") bags");
    Check(!castsOf(cheap, R_BAG), "sale by asks (c): no bag where the asks offered less than its three bars cost");
    Check(
        castsOf(sold, R_POUCH) > 0 && !castsOf(sold, R_BAG),
        "sale by asks (d): the pouch sold in the window is made without an ask; the bag neither asked nor sold is not");
    Check(none.empty(), "sale by asks (d): nothing asked nor sold, nothing made for sale");

    std::vector<Craft> const answered = queueOf(marketOf(limits, 4, Pouch::None, 4, 1000));
    std::vector<Craft> const dearer = queueOf(marketOf(limits, 4, Pouch::None, 4, 3000));
    Market::View const soldLow = marketOf(limits, 4, Pouch::None, 0, 0, 200);
    std::vector<Craft> const atAsks = queueOf(soldLow);
    std::cout << "sale by asks (e-f): 4 bags offered at 1000 " << QueueText(answered) << ", at 3000 "
              << QueueText(dearer) << "; the bag sold at 200 with asks " << QueueText(atAsks) << "\n";
    Check(!castsOf(answered, R_BAG) && castsOf(dearer, R_BAG) == 4,
          "sale by asks (e): offers within the asks' limits answer them (no bag); dearer offers leave them open");
    Check(castsOf(atAsks, R_BAG) == 4,
          "sale by asks (f): a bag sold under its bars' cost while asks stand is made at the asks, four units");

    // Profession coverage WPC48: one ask for an unlisted cut gem is served by the crafter that holds the uncut one
    constexpr std::uint32_t CUT = 9310;
    constexpr std::uint32_t UNCUT = 9311;
    constexpr std::uint32_t R_CUT = 9309;
    World gems = HandWorld();
    gems.recipes.push_back(MakeRecipe(SMITH, R_CUT, CUT, {{UNCUT, 1}}, 15, 50, 1000));
    gems.items.push_back(Fact(CUT));
    gems.items.push_back(Fact(UNCUT));
    gems.sell[CUT] = 5;
    gems.sell[UNCUT] = 2;
    RecipeIndex const gemIndex = gems.Index();
    PathBot cutter = HandBot();
    cutter.knownRecipes = {R_CUT};
    cutter.held = {{UNCUT, 3}};
    auto const cutsAt = [&](bool asked)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AuctionIndex::TypicalPrice& uncut = snapshot->items[UNCUT].typical;
        uncut.unitPrice = 100;
        uncut.sample = 10;
        uncut.weight = 10.0;
        if (asked)
        {
            AuctionIndex::UnmetAsks& asks = snapshot->items[CUT].unmet;
            asks.asks = asks.units = 1;
            asks.limits = {1500};
            asks.topLimit = 1500;
        }
        PathWorld paths = WorldOf(gemIndex, gems);
        paths.market = Market::View{snapshot, {}, {}, [](std::uint32_t) { return 5u; }};
        paths.own.drawId = 1;
        Weigher const weigher(cutter, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return castsOf(path.queue, R_CUT);
    };
    Check(cutsAt(true) == 1 && cutsAt(false) == 0, "sale by asks (g): the asked gem is cut, none without the ask");
}

// Economy EC63 (EC.27): a research spell finds one of the recipes of its pool the bot lacks and its skill allows. A
// scribe at 90 knows it, holds its ink and two parchments; its pool holds two recipes at 75 and one at 100, buyers ask
// for the first's glyph. (a) asks whose worth over two recipes beats the reagents: one cast, last in the queue. (b)
// asks that pay less: none. (c) nobody asks or pays, or only for the glyph found at 100: none. (d) every recipe known:
// none, and no climb casts it either. (e) a scribe without the spell buys it when the asks pay its fee too, with no
// stretch chosen; none where they pay the reagents alone, nor below its trainer's rank. (f) reagents a use claims:
// none; a reagent short: none
void CheckResearch()
{
    constexpr std::uint16_t SCRIBE = static_cast<std::uint16_t>(Skill::Inscription);
    constexpr std::uint32_t RESEARCH = 61288;
    constexpr std::uint32_t R_FIRST = 58342;
    constexpr std::uint32_t R_SECOND = 58343;
    constexpr std::uint32_t R_LATER = 58305;
    constexpr std::uint32_t R_TONIC = 9310;
    constexpr std::uint32_t FIRST = 43395;
    constexpr std::uint32_t SECOND = 43396;
    constexpr std::uint32_t LATER = 43357;
    constexpr std::uint32_t TONIC = 9311;
    constexpr std::uint32_t INK = 39469;
    constexpr std::uint32_t PARCHMENT = 39354;
    constexpr std::uint32_t FEE = 950;
    World world;
    Recipe research = MakeRecipe(SCRIBE, RESEARCH, 0, {{INK, 1}, {PARCHMENT, 2}}, 125, 150, 3000);
    Trainer(research, 75, FEE);
    research.discovers = {{R_FIRST, 75}, {R_SECOND, 75}, {R_LATER, 100}};
    world.recipes = {research, MakeRecipe(SCRIBE, R_TONIC, TONIC, {{INK, 1}}, 80, 90, 1000)};
    for (auto const& [spell, glyph] :
         {std::pair{R_FIRST, FIRST}, std::pair{R_SECOND, SECOND}, std::pair{R_LATER, LATER}})
    {
        world.recipes.push_back(MakeRecipe(SCRIBE, spell, glyph, {{PARCHMENT, 1}}, 80, 90, 3000));
        world.recipes.back().acquire = 0;
    }
    for (std::uint32_t const id : {INK, PARCHMENT, FIRST, SECOND, LATER, TONIC})
        world.items.push_back(Fact(id));
    world.vendors = {{INK, 100, 1, 1, 0}, {PARCHMENT, 15, 1, 1, 0}};
    RecipeIndex const index = world.Index();
    PathBot knows = HandBot();
    knows.skills = {{SCRIBE, 90, 90}};
    knows.knownRecipes = {RESEARCH, R_TONIC};
    knows.held = {{INK, 1}, {PARCHMENT, 2}};
    auto const pathOf = [&](PathBot const& bot, std::uint32_t glyph, std::uint32_t limit)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        snapshot->items[INK].offers.units = 0;  // a market
        if (glyph)
        {
            AuctionIndex::UnmetAsks& asks = snapshot->items[glyph].unmet;
            asks.asks = asks.units = 2;
            asks.limits = {limit, limit};
            asks.topLimit = limit;
        }
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        paths.own.drawId = 1;
        Weigher const weigher(bot, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path;
    };
    auto const casts = [](Path const& path)
    {
        std::uint32_t sum = 0;
        for (Craft const& craft : path.queue)
            sum += craft.spell == RESEARCH && craft.forSale ? craft.casts : 0;
        return sum;
    };
    auto const word = [](Path const& path) -> std::string
    {
        for (SaleSkip const& skip : path.saleSkips)
            if (skip.spell == RESEARCH)
                return skip.word;
        return "";
    };
    auto const says = [&](std::string const& what, Path const& path)
    {
        std::cout << "research (EC63) " << what << ": queue " << QueueText(path.queue) << ", buys " << path.needs.size()
                  << ", skip " << (word(path).empty() ? "none" : word(path)) << "\n";
    };
    constexpr std::uint32_t DEAR = 5000;
    constexpr std::uint32_t CHEAP = 100;  // two glyphs at a silver over two recipes: under the 130 of the reagents

    Path const asked = pathOf(knows, FIRST, DEAR);
    says("asks at 50 silver", asked);
    Check(casts(asked) == 1 && asked.queue.back().spell == RESEARCH && !SkillPath::ForOwnUse(asked, RESEARCH) &&
              SkillPath::QueueWorth(asked) == 0.0 && asked.needs.empty(),
          "research (a): one cast for the asks, which adds no worth to a stop");
    Path const cheap = pathOf(knows, FIRST, CHEAP);
    says("asks at 1 silver", cheap);
    Check(!casts(cheap) && word(cheap) == "net", "research (b): none where the asks pay less than its reagents");
    Path const quiet = pathOf(knows, 0, 0);
    says("no asks", quiet);
    Check(!casts(quiet) && word(quiet) == "no_worth", "research (c): none without an ask or a price");
    Path const later = pathOf(knows, LATER, DEAR);
    Check(!casts(later) && word(later) == "no_worth", "research (c): a glyph found at a higher skill does not count");

    PathBot full = knows;
    full.knownRecipes = {RESEARCH, R_TONIC, R_FIRST, R_SECOND};
    full.held = {{INK, 1}, {PARCHMENT, 10}};  // the glyph it knows is made for the asks first
    Path const found = pathOf(full, FIRST, DEAR);
    says("every recipe known", found);
    Check(!casts(found) && word(found) == "nothing_to_find", "research (d): none with nothing left to find");
    auto const climbs = [&](PathBot const& bot)
    {
        PathWorld const paths = WorldOf(index, world);
        std::vector<Option> const options = Weigher(bot, paths).Options(SCRIBE, 90);
        return std::any_of(options.begin(), options.end(), [](Option const& option) { return option.id == RESEARCH; });
    };
    Check(climbs(knows) && !climbs(full), "research (d): a skill-up by it only while it finds something");

    PathBot lacks = knows;
    lacks.knownRecipes = {R_TONIC};
    Path const buys = pathOf(lacks, FIRST, DEAR);
    says("the spell unknown", buys);
    std::vector<UpkeepNeeds::PathPurchase> const purchases = SkillPathBridge::PurchasesOf(buys);
    Check(!casts(buys) && buys.chosen == NONE && purchases.size() == 1 && purchases[0].spell == RESEARCH &&
              purchases[0].skill == SCRIBE && purchases[0].copper == FEE && !purchases[0].rank,
          "research (e): the unknown spell is a recipe to buy, with no stretch chosen");
    // two glyphs at 6 silver over two recipes: over the 130 of the reagents, under them and the fee of 950
    constexpr std::uint32_t MIDDLING = 600;
    Path const short_ = pathOf(lacks, FIRST, MIDDLING);
    says("the spell unknown, asks at 6 silver", short_);
    Check(casts(pathOf(knows, FIRST, MIDDLING)) == 1 && short_.needs.empty() && word(short_) == "net",
          "research (e): asks that pay the reagents but not the fee buy no spell");
    PathBot young = lacks;
    young.skills = {{SCRIBE, 74, 75}};
    Check(pathOf(young, FIRST, DEAR).needs.empty(), "research (e): not below its trainer's rank");

    PathBot claims = knows;
    claims.consumables = {{TONIC, 1, 0, 5000.0f}};
    Path const claimed = pathOf(claims, FIRST, DEAR);
    says("a tonic claims the ink", claimed);
    Check(!casts(claimed) && word(claimed) == "no_spare" && claimed.queue.size() == 1 &&
              claimed.queue[0].spell == R_TONIC,
          "research (f): the ink the bot's own tonic takes is not cast away");
    PathBot lacking = knows;
    lacking.held = {{INK, 1}, {PARCHMENT, 1}};
    Check(word(pathOf(lacking, FIRST, DEAR)) == "no_spare", "research (f): one parchment short, no cast");
}

// Profession coverage WPC2 (WPC.31, WPC.45): what a find is worth, also where nobody asked. A scribe at 90 knows the
// research and holds its reagents (130 copper); a find's own glyph costs 15 copper of parchment. One copper is worth
// `COPPER` value units, so a worth read in value units shows. A glyph's price counts as a typical price with sales.
void CheckFinds(std::string const& root)
{
    constexpr std::uint16_t SCRIBE = static_cast<std::uint16_t>(Skill::Inscription);
    constexpr std::uint32_t RESEARCH = 61288;
    constexpr std::uint32_t R_FIRST = 58342;
    constexpr std::uint32_t R_SECOND = 58343;
    constexpr std::uint32_t R_LATER = 58305;
    constexpr std::uint32_t R_CARD = 9310;
    constexpr std::uint32_t FIRST = 43395;
    constexpr std::uint32_t SECOND = 43396;
    constexpr std::uint32_t LATER = 43357;
    constexpr std::uint32_t CARD = 9311;
    constexpr std::uint32_t INK = 39469;
    constexpr std::uint32_t PARCHMENT = 39354;
    constexpr std::uint32_t FEE = 950;
    constexpr double REAGENTS = 130.0;
    constexpr double GLYPH = 15.0;
    constexpr float COPPER = 4.0f;
    constexpr std::uint32_t DEAR = 5000;
    using Prices = std::map<std::uint32_t, std::uint32_t>;
    World world;
    Recipe research = MakeRecipe(SCRIBE, RESEARCH, 0, {{INK, 1}, {PARCHMENT, 2}}, 125, 150, 3000);
    Trainer(research, 75, FEE);
    research.discovers = {{R_FIRST, 75}, {R_SECOND, 75}, {R_LATER, 100}};
    world.recipes = {research, MakeRecipe(SCRIBE, R_CARD, CARD, {{INK, 1}}, 80, 90, 1000)};
    for (auto const& [spell, glyph] :
         {std::pair{R_FIRST, FIRST}, std::pair{R_SECOND, SECOND}, std::pair{R_LATER, LATER}})
    {
        world.recipes.push_back(MakeRecipe(SCRIBE, spell, glyph, {{PARCHMENT, 1}}, 80, 90, 3000));
        world.recipes.back().acquire = 0;
    }
    for (std::uint32_t const id : {INK, PARCHMENT, FIRST, SECOND, LATER, CARD})
        world.items.push_back(Fact(id));
    world.vendors = {{INK, 100, 1, 1, 0}, {PARCHMENT, 15, 1, 1, 0}};
    RecipeIndex const index = world.Index();
    PathBot knows = HandBot();
    knows.rates.exchange = COPPER;
    knows.rates.factor = COPPER;
    knows.skills = {{SCRIBE, 90, 90}};
    knows.knownRecipes = {RESEARCH};
    knows.held = {{INK, 1}, {PARCHMENT, 2}};
    auto const marketOf = [&](Prices const& prices)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        snapshot->items[INK].offers.units = 0;  // a market
        for (auto const& [item, price] : prices)
        {
            AuctionIndex::ItemEntry& entry = snapshot->items[item];
            entry.typical.unitPrice = price;
            entry.typical.sample = 10;
            entry.typical.weight = 10.0;
            entry.record = {10.0, 24.0};
        }
        return snapshot;
    };
    auto const worldOf = [&](RecipeIndex const& of, std::shared_ptr<AuctionIndex::Snapshot> const& snapshot)
    {
        PathWorld paths = WorldOf(of, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        paths.own.drawId = 1;
        return paths;
    };
    auto const pathIn = [](PathBot const& bot, PathWorld const& paths)
    {
        Weigher const weigher(bot, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path;
    };
    auto const pathOf = [&](PathBot const& bot, Prices const& prices)
    { return pathIn(bot, worldOf(index, marketOf(prices))); };
    auto const casts = [](Path const& path, std::uint32_t spell)
    {
        std::uint32_t sum = 0;
        for (Craft const& craft : path.queue)
            sum += craft.spell == spell && craft.forSale ? craft.casts : 0;
        return sum;
    };
    auto const word = [](Path const& path, std::uint32_t spell) -> std::string
    {
        for (SaleSkip const& skip : path.saleSkips)
            if (skip.spell == spell)
                return skip.word;
        return "";
    };
    auto const refused = [&](Path const& path, char const* why)
    { return !casts(path, RESEARCH) && word(path, RESEARCH) == why; };

    // Research without an ask
    Path const dear = pathOf(knows, {{FIRST, DEAR}});
    Check(casts(dear, RESEARCH) == 1 && dear.needs.empty(), "finds (a): a find that sells dear is researched unasked");
    // the glyph's five casts bring about 80 copper over two finds: more than 130 only when read as value units
    Path const cheap = pathOf(knows, {{FIRST, 60}});
    Check(refused(cheap, "net"), "finds (b): one that brings less than the reagents is not; got " +
                                     word(cheap, RESEARCH) + " " + QueueText(cheap.queue));
    Check(refused(pathOf(knows, {}), "no_worth"), "finds (c): control, the find's worth left out, no cast (caught)");
    Check(refused(pathOf(knows, {{LATER, DEAR}}), "no_worth"), "finds (c): a find above the skill does not count");
    PathBot full = knows;
    full.knownRecipes = {RESEARCH, R_FIRST, R_SECOND};
    Check(refused(pathOf(full, {{FIRST, DEAR}, {LATER, DEAR}}), "nothing_to_find"),
          "finds (d): a pool with nothing left to find is not researched");
    PathBot user = knows;
    user.consumables = {{FIRST, 2, 0, 500.0f}};
    Check(casts(pathOf(user, {}), RESEARCH) == 1, "finds (e): the bot's own use of a find counts");
    PathBot far = knows;
    far.skills = {{SCRIBE, 100, 100}};
    far.references = {{SCRIBE, 25}};
    Check(refused(pathOf(far, {{LATER, DEAR}}), "no_worth"),
          "finds (f): a find a rank above the bot's reference brings nothing");
    far.references = {{SCRIBE, 100}};
    Check(casts(pathOf(far, {{LATER, DEAR}}), RESEARCH) == 1, "finds (f) control: at its reference it does");
    PathBot lacks = knows;
    lacks.knownRecipes = {};
    Path const unasked = pathOf(lacks, {{FIRST, DEAR}});
    Check(unasked.needs.empty() && word(unasked, RESEARCH) == "no_worth",
          "finds (g): the unknown spell is not bought for a find nobody asks for (WPC.45)");

    // With asks every cast of EC63 is still made: its rule worked out here from the vendors' prices
    std::mt19937 random(20261224);
    auto const draw = [&random](std::uint32_t from, std::uint32_t to)
    { return from + static_cast<std::uint32_t>(random() % (to - from + 1)); };
    std::uint32_t before = 0;
    std::uint32_t lost = 0;
    std::uint32_t more = 0;
    for (int run = 0; run < 2000; ++run)
    {
        auto snapshot = marketOf({});
        for (std::uint32_t const glyph : {FIRST, SECOND, LATER})
        {
            if (draw(0, 2) == 0)
                snapshot->items[glyph] = marketOf({{glyph, draw(1, 400)}})->items[glyph];
            if (draw(0, 1) == 0)
                continue;
            AuctionIndex::UnmetAsks& asks = snapshot->items[glyph].unmet;
            asks.asks = asks.units = draw(1, 4);
            asks.topLimit = draw(10, 600);
            asks.limits.assign(asks.units, asks.topLimit);
        }
        PathBot bot = draw(0, 3) ? knows : lacks;
        bot.skills = {{SCRIBE, draw(80, 110), 150}};
        PathWorld const paths = worldOf(index, snapshot);
        Weigher const weigher(bot, paths);
        double worth = 0.0;
        std::uint32_t finds = 0;
        for (Recipes::Discovery const& find : research.discovers)
            if (weigher.Finds(find, bot.skills[0].value))
            {
                Recipe const& glyph = *index.RecipeOf(find.spell);
                double const asked = weigher.AskedProceeds(glyph);
                worth += asked > 0.0 ? std::max(asked - GLYPH, 0.0) * weigher.AskedCasts(glyph) : 0.0;
                ++finds;
            }
        bool const known = !bot.knownRecipes.empty();
        bool const old = worth / finds > REAGENTS + (known ? 0.0 : FEE);
        Path const path = pathIn(bot, paths);
        bool const now = known ? casts(path, RESEARCH) == 1 : !path.needs.empty();
        before += old;
        lost += old && !now;
        more += !old && now;
        if (!known && now && !old)
            ++lost;  // the spell is bought for the asks alone
    }
    std::cout << "finds (WPC2): EC63 casts or buys in " << before << " of 2000 worlds, lost " << lost << ", more "
              << more << "\n";
    Check(before > 200 && !lost && more > 100, "finds (h): every cast EC63 made for the asks is still made");

    // A craft for sale that may find a recipe: the card sells under its ink
    auto const cardIndex = [&](float chance, bool bySkill, float rate)
    {
        World with = world;
        with.recipes[1].discoversBySkill = bySkill;
        if (chance >= 0.0f)
            with.recipes[1].chanceFinds = {{R_FIRST, 75, chance}, {R_LATER, 100, chance}};
        RecipeIndex made = with.Index();
        Recipes::ServerRates rates;
        rates.discovery = rate;
        made.SetRates(rates);
        return made;
    };
    PathBot crafter = knows;
    crafter.knownRecipes = {R_CARD};
    auto const cardPath = [&](PathBot const& bot, float chance, bool bySkill = false, float rate = 1.0f)
    {
        RecipeIndex const of = cardIndex(chance, bySkill, rate);
        return pathIn(bot, worldOf(of, marketOf({{CARD, 60}, {FIRST, DEAR}})));
    };
    auto const same = [](Path const& a, Path const& b)
    {
        return QueueText(a.queue) == QueueText(b.queue) && a.saleSkips.size() == b.saleSkips.size() &&
               std::equal(a.queue.begin(), a.queue.end(), b.queue.begin(),
                          [](Craft const& one, Craft const& two) { return one.copperEach == two.copperEach; });
    };
    Path const plain = cardPath(crafter, -1.0f);
    Path const lucky = cardPath(crafter, 30.0f);
    std::cout << "finds (WPC2): the card without a pool " << QueueText(plain.queue) << " (" << word(plain, R_CARD)
              << "), with one " << QueueText(lucky.queue) << " at "
              << (lucky.queue.empty() ? 0 : lucky.queue[0].copperEach) << " each\n";
    Check(!casts(plain, R_CARD) && word(plain, R_CARD) == "net" && casts(lucky, R_CARD) == 1,
          "finds (i): a craft under its cost is made for what it may find");
    Check(!lucky.queue.empty() && lucky.queue[0].copperEach && lucky.queue[0].copperEach < 60,
          "finds (i): and is listed for what it fetches, not for its materials");
    Check(casts(cardPath(crafter, 30.0f, true), R_CARD) == 1, "finds (i): the same by its skill's pool");
    PathBot found = crafter;
    found.knownRecipes = {R_CARD, R_FIRST};
    Check(!casts(cardPath(found, 30.0f), R_CARD), "finds (j): not when the pool holds nothing it can find");
    Check(same(cardPath(crafter, 0.0f), plain) && same(cardPath(crafter, 30.0f, false, 0.0f), plain),
          "finds (k): a chance or a rate of zero changes nothing");
    Check(!casts(cardPath(crafter, 0.1f), R_CARD) && casts(cardPath(crafter, 0.1f, false, 300.0f), R_CARD) == 1,
          "finds (k) control: the chance left out, a find in a thousand casts pays the ink (caught); the rate counts");
    auto const climb = [&](float chance)
    {
        RecipeIndex const of = cardIndex(chance, false, 1.0f);
        PathWorld const paths = worldOf(of, marketOf({{CARD, 60}, {FIRST, DEAR}}));
        for (Option const& option : Weigher(crafter, paths).Options(SCRIBE, 85))
            if (option.id == R_CARD)
                return option.materials;
        return -1.0;
    };
    Check(climb(30.0f) == climb(-1.0f) && climb(30.0f) != -1.0, "finds (l): the climb does not count the find");

    // The real index, as wct-research's alchemy cases set it up: an alchemist of 80 at 450 of 450 that lacks the last
    // recipe of its research's pool, whose product and materials the house prices. Its reference is the live one of its
    // level (FillReferences): 375 at 80; at 70 it is 325 (item 31080), a rank below the pool's 400 (finds (f))
    constexpr std::uint32_t ALCHEMY_RESEARCH = 60893;
    constexpr std::uint32_t R_LAST = 62410;
    constexpr std::uint32_t LAST = 8827;
    constexpr std::uint32_t LAST_HERB = 44958;
    std::ifstream in(root + "/tests/fixtures/recipe-index-dump.txt", std::ios::binary);
    std::string const text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    RecipeIndex real;
    std::string error;
    Check(RecipeIndex::Parse(text, real, error) && real.Rates().discovery == 1.0f,
          "finds (m): a dump without the discovery rate parses: " + error);
    PathBot alchemist = HandBot();
    alchemist.level = 80;
    alchemist.money = 10000;
    alchemist.skills = {{static_cast<std::uint16_t>(Skill::Alchemy), 450, 450}};
    alchemist.references = {{static_cast<std::uint16_t>(Skill::Alchemy), 375}};
    alchemist.held = {{36901, 20}, {36903, 20}, {36907, 8}, {40411, 8}};
    alchemist.knownRecipes = {ALCHEMY_RESEARCH};
    for (Recipes::Discovery const& find : real.RecipeOf(ALCHEMY_RESEARCH)->discovers)
        if (find.spell != R_LAST)
            alchemist.knownRecipes.push_back(find.spell);
    PathWorld const house = worldOf(real, marketOf({{LAST, 500000}, {LAST_HERB, 100}}));
    Path const one = pathIn(alchemist, house);
    std::cout << "finds (WPC2): the alchemist " << QueueText(one.queue) << " " << word(one, ALCHEMY_RESEARCH) << "\n";
    Check(casts(one, ALCHEMY_RESEARCH) == 1, "finds (m): the alchemist researches its last recipe");
    // Its need for money does not decide it: the find and the reagents are both money. The live prices and the least
    // and the most share the lab's bots had; the find's worth over the exchange alone was 28884 against 33000 at the
    // least
    PathWorld live = worldOf(real, marketOf({{LAST, 344296}, {LAST_HERB, 100}}));
    live.sellCopper = [](std::uint32_t item) -> double
    {
        return item == 36903 ? 1250.0 : item == 40411 ? 2500.0 : item == 36901 || item == 36907 ? 750.0 : 0.0;
    };
    for (float const share : {0.027f, 0.179f})
    {
        PathBot rich = alchemist;
        rich.rates.exchange = 2.2f;
        rich.rates.factor = rich.rates.exchange * share;
        Path const cast = pathIn(rich, live);
        Check(casts(cast, ALCHEMY_RESEARCH) == 1,
              "finds (n): cast at a need share of " + std::to_string(share) + "; got " + word(cast, ALCHEMY_RESEARCH));
    }
    PathBot early = alchemist;
    early.level = 70;
    early.references = {{static_cast<std::uint16_t>(Skill::Alchemy), 325}};
    Check(!casts(pathIn(early, house), ALCHEMY_RESEARCH) && word(pathIn(early, house), ALCHEMY_RESEARCH) == "no_worth",
          "finds (m): at 70 the find lies a rank above its reference");
    alchemist.knownRecipes.push_back(R_LAST);
    Check(!casts(pathIn(alchemist, house), ALCHEMY_RESEARCH) &&
              word(pathIn(alchemist, house), ALCHEMY_RESEARCH) == "nothing_to_find",
          "finds (m): and none with the full pool");
}

// WPC46: a book (item 45912, pool of glyphs, rank 425) the house lists. Bought when a find is worth more than its
// price, not above it, not with an empty pool, not below its rank, not while one is held; a book whose glyphs are all
// known is not listed as a buy
void CheckBooks()
{
    constexpr std::uint16_t SCRIBE = static_cast<std::uint16_t>(Skill::Inscription);
    constexpr std::uint32_t BOOK = 45912;
    constexpr std::uint32_t BOOK_SPELL = 64323;
    constexpr std::uint32_t R_FIRST = 58342;
    constexpr std::uint32_t R_SECOND = 58343;
    constexpr std::uint32_t FIRST = 43395;
    constexpr std::uint32_t SECOND = 43396;
    constexpr std::uint32_t PARCHMENT = 39354;
    constexpr std::uint32_t CHEAP = 100;
    constexpr std::uint32_t DEAR = 10000000;
    constexpr std::uint32_t GLYPH = 5000;
    World world;
    for (auto const& [spell, glyph] : {std::pair{R_FIRST, FIRST}, std::pair{R_SECOND, SECOND}})
    {
        world.recipes.push_back(MakeRecipe(SCRIBE, spell, glyph, {{PARCHMENT, 1}}, 80, 90, 3000));
        world.recipes.back().acquire = 0;
    }
    for (std::uint32_t const id : {PARCHMENT, FIRST, SECOND, BOOK})
        world.items.push_back(Fact(id));
    world.vendors = {{PARCHMENT, 15, 1, 1, 0}};
    world.books = {{BOOK, BOOK_SPELL, SCRIBE, 425, {{R_FIRST, 0, 100.0f}, {R_SECOND, 0, 100.0f}}}};
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.money = 100000000;
    bot.skills = {{SCRIBE, 425, 450}};
    auto const buys = [&](PathBot const& of, std::uint32_t price)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        for (auto const& [item, unit] :
             std::map<std::uint32_t, std::uint32_t>{{BOOK, price}, {FIRST, GLYPH}, {SECOND, GLYPH}})
        {
            AuctionIndex::ItemEntry& entry = snapshot->items[item];
            entry.typical.unitPrice = unit;
            entry.typical.sample = 10;
            entry.typical.weight = 10.0;
            entry.record = {10.0, 24.0};
        }
        PathWorld paths = WorldOf(index, world);
        paths.market = Market::View{snapshot, {}, {}, {}};
        paths.own.drawId = 1;
        Weigher const weigher(of, paths);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return std::count_if(
            path.needs.begin(), path.needs.end(), [](Purchase const& need)
            { return need.item == BOOK && need.spell == BOOK_SPELL && need.cause == NeedCause::Worth; });
    };
    Check(buys(bot, CHEAP) == 1, "books (a): the book whose pool is worth more than its price is bought");
    Check(!buys(bot, DEAR), "books (b): and not above its worth");
    PathBot full = bot;
    full.knownRecipes = {R_FIRST, R_SECOND};
    Check(!buys(full, CHEAP), "books (c): nor with an empty pool");
    PathBot low = bot;
    low.skills = {{SCRIBE, 424, 450}};
    Check(!buys(low, CHEAP), "books (d): nor below its rank");
    PathBot holds = bot;
    holds.recipeItems = {BOOK};
    Check(!buys(holds, CHEAP), "books (e): a held one is not bought again");
    PathBot poor = bot;
    poor.money = CHEAP - 1;
    Check(!buys(poor, CHEAP), "books (f): nor beyond its gold");
    Check(!index.ShopsToSide(BOOK, 1), "books (g): no vendor's need holds gold for it");
}

// AH11g (AH.17, AH.32): a product nobody lists (no typical price) is a craft for sale when its first lot would pay,
// at the empty shelf's chance from its own record: the materials' cost raised by the crafter's mark-up is its first
// ask. Eight bars held, a ring of one bar listed in lots of five. (a) one lot of rings for sale, the same under another
// draw and where only its kind does not sell; none where its own record is unsold. (b) none while a lot of it stands
// or a ring is held. (c) none past the relist limit, again once the way back forgot the steps. (d) none where its
// floor (the vendor) lies above the first ask. (e) a priced ring follows its proceeds: none in a glut. (f) the skill
// casts and the uses claim before it
void CheckFirstLot()
{
    constexpr std::uint32_t RING = 9304;
    constexpr std::uint32_t R_RING = 9303;
    AuctionIndex::KindKey const kind = AuctionIndex::KindOf(4, 2, 20, 25);
    World world = HandWorld();
    world.recipes.push_back(MakeRecipe(SMITH, R_RING, RING, {{BAR, 1}}, 15, 50, 1000));
    world.items.push_back(Fact(RING));
    world.sell[RING] = 5;
    world.sell[BAR] = 2;
    World dearVendor = world;
    dearVendor.sell[RING] = 100000;
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.knownRecipes = {R_RING};
    bot.held = {{BAR, 8}};
    // The ring's own record where it has no price (AH.42: the sale chance reads it alone), its kind's record beside it
    auto const marketOf =
        [&](std::uint32_t ring, AuctionIndex::Record const& ringRecord, AuctionIndex::Record const& kindRecord = {})
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        for (auto const& [item, price] : {std::pair{BAR, 100u}, std::pair{RING, ring}})
            if (price)
            {
                AuctionIndex::TypicalPrice& typical = snapshot->items[item].typical;
                typical.unitPrice = price;
                typical.sample = 10;
                typical.weight = 10.0;
                snapshot->items[item].record = {10.0, 24.0};
            }
        if (!ring && !ringRecord.Empty())
            snapshot->items[RING].record = ringRecord;
        if (!kindRecord.Empty())
            snapshot->kinds[kind.code] = kindRecord;
        Market::View view{snapshot, {}, {}, [](std::uint32_t) { return 5u; }};
        return view;
    };
    auto const queueOf =
        [&](World const& facts, Market::View const& market, OwnSales const& own, PathBot const& who, Path path)
    {
        PathWorld paths = WorldOf(index, facts);
        paths.market = market;
        paths.own = own;
        Weigher const weigher(who, paths);
        weigher.TakeClaims(path, weigher.Claim(path));
        return path.queue;
    };
    auto const ringOf = [](std::vector<Craft> const& queue, bool forSale) -> Craft const*
    {
        for (Craft const& craft : queue)
            if (craft.spell == R_RING && craft.forSale == forSale)
                return &craft;
        return nullptr;
    };
    AuctionIndex::Record const sells{10.0, 24.0};    // AH5's record: 10 sales in 24 listing hours
    AuctionIndex::Record const unsold{0.0, 2000.0};  // no sale in 2000 listing hours
    Market::View const market = marketOf(0, sells);
    std::uint32_t const limit = market.config.RelistLimit;
    OwnSales own;
    own.drawId = 1;
    OwnSales otherDraw = own;
    otherDraw.drawId = 2;
    OwnSales standing = own;
    standing.standing = {RING};
    OwnSales atLimit = own;
    atLimit.unsold[RING] = limit;
    OwnSales pastLimit = own;
    pastLimit.unsold[RING] = limit + 1;
    PathBot holder = bot;
    holder.held.push_back({RING, 1});

    // (a) to (d)
    std::vector<Craft> const first = queueOf(world, market, own, bot, {});
    std::vector<Craft> const drawn = queueOf(world, market, otherDraw, bot, {});
    std::vector<Craft> const slow = queueOf(world, marketOf(0, unsold), own, bot, {});
    std::vector<Craft> const noRecord = queueOf(world, marketOf(0, {}), own, bot, {});
    std::vector<Craft> const kindUnsold = queueOf(world, marketOf(0, sells, unsold), own, bot, {});
    Craft const* const made = ringOf(first, true);
    std::uint64_t const copper = made ? made->copperEach : 0;
    double const each = market.FirstLotOf(RING, 5, copper, own.drawId);
    double const markUp = AuctionRules::MarkUp(own.drawId, RING);
    double const otherMarkUp = AuctionRules::MarkUp(otherDraw.drawId, RING);
    std::cout << "first lot (AH11g): " << QueueText(first) << ", materials " << copper << " each, first lot " << each
              << " each, mark-up " << markUp << "; other draw " << QueueText(drawn) << " (mark-up " << otherMarkUp
              << "); its own record unsold " << QueueText(slow) << "; no record (the start rate) "
              << QueueText(noRecord) << "; its kind's record unsold " << QueueText(kindUnsold) << "\n";
    Check(made && made->casts == 5 && !made->forSkill && copper > 0 && each > static_cast<double>(copper) &&
              first.size() == 1,
          "first lot (a): one lot of five rings for sale from the eight bars, its first lot beats the materials");
    Craft const* const madeDrawn = ringOf(drawn, true);
    Check(madeDrawn && madeDrawn->casts == 5 && madeDrawn->copperEach == copper && markUp >= 0.2 && markUp <= 0.6 &&
              otherMarkUp >= 0.2 && otherMarkUp <= 0.6 && markUp != otherMarkUp,
          "first lot (a) control: another crafter's mark-up (20-60 %) keeps the decision and the materials' cost");
    Check(made && !ringOf(slow, true), "first lot (a) control: no ring for sale where its own record shows it unsold");
    Craft const* const madeKindUnsold = ringOf(kindUnsold, true);
    Check(made && madeKindUnsold && madeKindUnsold->casts == made->casts &&
              madeKindUnsold->copperEach == made->copperEach,
          "first lot (a): a kind that does not sell leaves the decision as it was: the ring's own record decides "
          "(AH.42)");

    std::vector<Craft> const whileStanding = queueOf(world, market, standing, bot, {});
    std::vector<Craft> const whileHeld = queueOf(world, market, own, holder, {});
    std::cout << "first lot (b): a lot standing " << QueueText(whileStanding) << "; a ring held "
              << QueueText(whileHeld) << "\n";
    Check(!ringOf(whileStanding, true), "first lot (b): no ring for sale while a lot of it stands");
    Check(!ringOf(whileHeld, true), "first lot (b): no ring for sale while the bot holds one");

    AuctionMemory::ItemMemory memory{RING, limit + 1, 0, 0};
    std::int64_t const forget = AuctionRules::ForgetSeconds(own.drawId);
    OwnSales remembered = own;
    remembered.unsold[RING] = AuctionRules::StepsOf(memory, forget - 1, own.drawId).all;
    OwnSales forgotten = own;
    forgotten.unsold[RING] = AuctionRules::StepsOf(memory, forget, own.drawId).all;
    std::vector<Craft> const pastQueue = queueOf(world, market, pastLimit, bot, {});
    std::vector<Craft> const atQueue = queueOf(world, market, atLimit, bot, {});
    std::vector<Craft> const rememberedQueue = queueOf(world, market, remembered, bot, {});
    std::vector<Craft> const forgottenQueue = queueOf(world, market, forgotten, bot, {});
    std::cout << "first lot (c): " << limit + 1 << " unsold steps " << QueueText(pastQueue) << "; " << limit << " "
              << QueueText(atQueue) << "; a second before the forget (" << remembered.unsold[RING] << " steps) "
              << QueueText(rememberedQueue) << "; at the forget (" << forgotten.unsold[RING] << ") "
              << QueueText(forgottenQueue) << "\n";
    Check(!ringOf(pastQueue, true) && ringOf(atQueue, true),
          "first lot (c): no ring for sale past the relist limit; control: at the limit it is made");
    Check(!ringOf(rememberedQueue, true) && ringOf(forgottenQueue, true),
          "first lot (c): the way back makes it again once the steps are forgotten, not a second before");

    std::vector<Craft> const vendorQueue = queueOf(dearVendor, market, own, bot, {});
    double const vendorEach = market.FirstLotOf(RING, 100000, copper, own.drawId);
    std::cout << "first lot (d): the vendor pays 100000 " << QueueText(vendorQueue) << " (first lot " << vendorEach
              << ")\n";
    Check(!ringOf(vendorQueue, true) && vendorEach == 0.0,
          "first lot (d): no ring for sale where its floor (the vendor) lies above its first ask");

    // (e) a priced ring: its proceeds, not a first lot
    auto const half = static_cast<std::uint32_t>(std::max<std::uint64_t>(copper / 2, 6));
    Market::View const glut = marketOf(half, sells);
    Market::View const cheap = marketOf(1, sells);
    Market::View const dear = marketOf(static_cast<std::uint32_t>(copper * 4), sells);
    double const glutEach = glut.ProceedsOf(RING, 5);
    double const cheapEach = cheap.ProceedsOf(RING, 5);
    std::vector<Craft> const glutQueue = queueOf(world, glut, own, bot, {});
    std::vector<Craft> const cheapQueue = queueOf(world, cheap, own, bot, {});
    std::vector<Craft> const dearQueue = queueOf(world, dear, own, bot, {});
    std::cout << "first lot (e): priced at " << half << " (proceeds " << glutEach << ") " << QueueText(glutQueue)
              << "; at 1 (proceeds " << cheapEach << ") " << QueueText(cheapQueue) << "; at " << copper * 4 << " "
              << QueueText(dearQueue) << "\n";
    Check(glutEach > 0.0 && glutEach < static_cast<double>(copper) && !ringOf(glutQueue, true),
          "first lot (e): a priced ring whose proceeds lie under the materials is not made for sale");
    Check(cheapEach == 0.0 && !ringOf(cheapQueue, true),
          "first lot (e): a priced ring the vendor pays more for is no first lot");
    Craft const* const dearRing = ringOf(dearQueue, true);
    Check(dearRing && dearRing->casts == 8,
          "first lot (e) control: a priced ring that pays is made from all eight "
          "bars, not one lot");

    // (f) the skill casts and the uses claim first; own sales bind only the crafts for sale
    OwnSales blocking = pastLimit;
    blocking.standing = {RING};
    Path skillPath;
    Stretch stretch;
    stretch.skill = SMITH;
    PathStep step;
    step.kind = StepKind::Craft;
    step.id = R_RING;
    step.from = 1;
    step.to = 3;
    step.casts = 3.0;
    stretch.steps.push_back(step);
    skillPath.weighed.push_back(stretch);
    skillPath.chosen = 0;
    std::vector<Craft> const skillQueue = queueOf(world, market, blocking, bot, skillPath);
    Craft const* const skillCast = ringOf(skillQueue, false);
    PathBot user = bot;
    user.consumables = {{RING, 1, 0, 100.0f}};
    PathBot upgrader = bot;
    upgrader.uses = {{RING, 0, 100.0f, 1}};
    std::vector<Craft> const useQueue = queueOf(world, market, own, user, {});
    std::vector<Craft> const upgradeQueue = queueOf(world, market, own, upgrader, {});
    std::cout << "first lot (f): skill stretch with the ring's sale blocked " << QueueText(skillQueue)
              << "; the ring a consumable want " << QueueText(useQueue) << "; an upgrade " << QueueText(upgradeQueue)
              << "\n";
    Check(skillCast && skillCast->forSkill && skillCast->casts == 3 && !ringOf(skillQueue, true),
          "first lot (f1): the stretch's skill casts of an unpriced ring stand while its sale is blocked");
    Check(ringOf(useQueue, false) && !ringOf(useQueue, true) && !ringOf(upgradeQueue, true),
          "first lot (f2): a ring the bot keeps for use or upgrade is never a craft for sale");
    PathBot refuser = bot;
    refuser.uses = {{RING, 0, 0.5f, 1}};
    Check(ringOf(queueOf(world, market, own, refuser, {}), true),
          "first lot (f3): a ring not worth making for itself is still made for a buyer (EC55a)");
}

// Auction item 10 (profession coverage WPC11): a held food the bot keeps for its own use is also a recipe's reagent;
// neither the skill casts nor the crafts for sale take the units it keeps, nor is it a path material (item use keeps
// it); the control without the want shows the crafts take them
void CheckKeptReagent()
{
    constexpr std::uint32_t RAW_FISH = 6291;
    constexpr std::uint32_t FISH = 6290;
    constexpr std::uint32_t R_FISH = 7751;
    World world = SupplyWorld();
    world.recipes.push_back(MakeRecipe(COOK, R_FISH, FISH, {{RAW_FISH, 1}}, 45, 65, 1500));
    for (std::uint32_t const id : {RAW_FISH, FISH})
        world.items.push_back(Fact(id));
    world.sell[RAW_FISH] = 1;
    world.sell[FISH] = 2;
    RecipeIndex const index = world.Index();
    PathBot cook = HandBot();
    cook.skills.clear();
    cook.knownRecipes = {R_FISH};
    cook.held = {{RAW_FISH, 10}};
    PathBot keeper = cook;
    keeper.consumables = {{RAW_FISH, 6, 10, 5.0f}};
    auto const castsOf = [&](std::vector<Craft> const& queue, bool forSale)
    {
        std::uint32_t casts = 0;
        for (Craft const& craft : queue)
            if (craft.spell == R_FISH && craft.forSale == forSale)
                casts += craft.casts;
        return casts;
    };

    // The skill casts: a chosen cooking stretch of twenty casts
    PathWorld const paths = WorldOf(index, world);
    Path skillPath;
    Stretch stretch;
    stretch.skill = COOK;
    PathStep step;
    step.kind = StepKind::Craft;
    step.id = R_FISH;
    step.from = 1;
    step.to = 20;
    step.casts = 20.0;
    stretch.steps.push_back(step);
    skillPath.weighed.push_back(stretch);
    skillPath.chosen = 0;
    std::uint32_t const skillKept = castsOf(Weigher(keeper, paths).Claim(skillPath).queue, false);
    std::uint32_t const skillAll = castsOf(Weigher(cook, paths).Claim(skillPath).queue, false);

    // The crafts for sale: no stretch, a market that buys the cooked fish
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    AuctionIndex::TypicalPrice& typical = snapshot->items[FISH].typical;
    typical.unitPrice = 20000;
    typical.sample = 10;
    typical.weight = 10.0;
    snapshot->items[FISH].record = {10.0, 24.0};
    PathWorld market = WorldOf(index, world);
    market.market = Market::View{snapshot, {}, {}, {}};
    auto const sold = [&market](PathBot const& bot)
    {
        Weigher const weigher(bot, market);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return path;
    };
    Path const saleKept = sold(keeper);
    Path const saleAll = sold(cook);
    std::cout << "kept reagent (auction item 10): skill casts " << skillKept << " kept, " << skillAll
              << " without the want; sale " << QueueText(saleKept.queue) << " kept, " << QueueText(saleAll.queue)
              << " without the want\n";
    Check(skillKept == 4, "kept reagent: the skill casts take only the four raw fish the kept six leave");
    Check(castsOf(saleKept.queue, true) == 4 && !MaterialOf(saleKept, RAW_FISH),
          "kept reagent: the crafts for sale take only the four left, the kept six are no path material");
    Check(skillAll == 10 && castsOf(saleAll.queue, true) == 10,
          "kept reagent control: without the want the skill casts and the sale take all ten");
}

// WPC51: held potions and pieces count. Minor Healing Potion is the reagent of the Lesser one; a piece of armour the
// bot wants to wear is one too
void CheckHeldGoods()
{
    constexpr std::uint32_t MINOR = 118;
    constexpr std::uint32_t LESSER = 858;
    constexpr std::uint32_t PIECE = 9750;
    constexpr std::uint32_t TRIM = 9751;
    constexpr std::uint32_t R_LESSER = 2337;
    constexpr std::uint32_t R_MINOR = 2330;
    constexpr std::uint32_t R_TRIM = 9752;
    constexpr std::uint32_t CONSUMABLE = 0;  // the core's item class
    constexpr std::uint16_t ALCHEMY = static_cast<std::uint16_t>(Skill::Alchemy);
    World world = SupplyWorld();
    world.recipes = {MakeRecipe(ALCHEMY, R_LESSER, LESSER, {{MINOR, 2}}, 55, 85, 1500),
                     MakeRecipe(ALCHEMY, R_MINOR, MINOR, {{MEAT, 1}}, 1, 30, 1500),
                     MakeRecipe(ALCHEMY, R_TRIM, TRIM, {{PIECE, 1}}, 45, 65, 1500)};
    for (std::uint32_t const id : {MINOR, LESSER, PIECE, TRIM})
        world.items.push_back(Fact(id));
    world.sell[MINOR] = 1;
    world.sell[PIECE] = 1;
    world.sell[MEAT] = 1;
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);

    Check(Recipes::HeldAsMaterial(CONSUMABLE, MINOR, &index) && Recipes::HeldAsMaterial(CONSUMABLE, LESSER, &index) &&
              Recipes::HeldAsMaterial(4, PIECE, &index) && !Recipes::HeldAsMaterial(CONSUMABLE, 4540, &index),
          "held goods: a recipe's reagent or product is a material whatever its class, another item is none");
    auto const bot = [](RecipeIndex const* counted)
    {
        PathBot alchemist = HandBot();
        alchemist.skills = {{ALCHEMY, 60, 150}};
        alchemist.knownRecipes = {R_LESSER, R_TRIM};
        if (Recipes::HeldAsMaterial(CONSUMABLE, MINOR, counted))
            alchemist.held = {{MINOR, 20}};
        return alchemist;
    };
    auto const chosenOf = [](std::uint32_t recipe)
    {
        Path path;
        Stretch stretch;
        stretch.skill = ALCHEMY;
        PathStep step;
        step.kind = StepKind::Craft;
        step.id = recipe;
        step.from = 60;
        step.to = 90;
        step.casts = 30.0;
        stretch.steps.push_back(step);
        path.weighed.push_back(stretch);
        path.chosen = 0;
        return path;
    };
    auto const castsOf = [&](PathBot const& who, std::uint32_t recipe)
    {
        std::uint32_t casts = 0;
        for (Craft const& craft : Weigher(who, paths).Claim(chosenOf(recipe)).queue)
            if (craft.spell == recipe)
                casts += craft.casts;
        return casts;
    };
    Check(castsOf(bot(&index), R_LESSER) == 10, "held goods: twenty potions held give ten casts");
    Check(castsOf(bot(nullptr), R_LESSER) == 0, "held goods control: the class filter back records none");
    PathBot drinker = bot(&index);
    drinker.consumables = {{MINOR, 6, 20, 5.0f}};
    Check(castsOf(drinker, R_LESSER) == 7, "held goods: the potions the bot keeps to drink stay");

    PathBot wearer = bot(&index);
    wearer.held = {{PIECE, 1}};
    PathBot const careless = wearer;
    wearer.uses = {{PIECE, 0, 500.0f, 20}};
    Check(castsOf(careless, R_TRIM) == 1, "held goods control: a piece nobody wants to wear is a reagent");
    Check(castsOf(wearer, R_TRIM) == 0, "held goods: a piece that is an upgrade is not used up");

    // no first lot of a potion while one is held: the market lists none
    PathBot brewer = bot(&index);
    brewer.knownRecipes = {R_MINOR};
    brewer.held = {{MEAT, 8}};
    PathBot holder = brewer;
    holder.held.push_back({MINOR, 1});
    PathWorld market = WorldOf(index, world);
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    snapshot->items[MINOR].record = {10.0, 24.0};
    AuctionIndex::TypicalPrice& meat = snapshot->items[MEAT].typical;
    meat.unitPrice = 100;
    meat.sample = 10;
    meat.weight = 10.0;
    market.market = Market::View{snapshot, {}, {}, [](std::uint32_t) { return 5u; }};
    market.own.drawId = 1;
    auto const lotOf = [&market](PathBot const& who)
    {
        Weigher const weigher(who, market);
        Path path;
        weigher.TakeClaims(path, weigher.Claim(path));
        return std::count_if(path.queue.begin(), path.queue.end(),
                             [](Craft const& craft) { return craft.spell == R_MINOR && craft.forSale; });
    };
    Check(lotOf(brewer) == 1, "held goods: a first lot of a potion nobody lists is made");
    Check(lotOf(holder) == 0, "held goods: none while one is held");
}

// WPC51: which pieces a smith of 40 is asked about, over the fixture's recipes
void CheckUpgradeSplit(std::string const& root)
{
    std::ifstream in(root + "/tests/fixtures/recipe-index-dump.txt", std::ios::binary);
    std::string const text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    RecipeIndex index;
    std::string error;
    Check(RecipeIndex::Parse(text, index, error), "held goods: the fixture parses: " + error);
    constexpr std::uint32_t LEVEL = 40;
    auto const gear = [&index](Recipe const& recipe)
    {
        ItemFact const* fact = recipe.product ? index.Item(recipe.product) : nullptr;
        return recipe.skill == SMITH && recipe.effect == Recipes::Effect::Make && fact &&
               (fact->itemClass == GEAR_ARMOR || fact->itemClass == GEAR_WEAPON) && fact->requiredLevel <= LEVEL;
    };
    // the smith knows what it could first learn up to `learned`
    auto const ask = [&index](std::uint32_t skill, std::uint32_t learned, bool split)
    {
        UpgradeBot const bot{LEVEL,
                             [skill](std::uint16_t of) { return of == SMITH ? skill : 0u; },
                             [&index, learned](std::uint32_t spell)
                             {
                                 Recipe const* const recipe = index.RecipeOf(spell);
                                 return recipe && FirstSkill(*recipe).value_or(1000) <= learned;
                             },
                             [](std::uint16_t) { return 0u; },
                             Materials::BOTH_SIDES,
                             split};
        std::set<std::uint32_t> items;
        for (UpgradeCandidate const& candidate : UpgradeCandidates(index, bot))
            if (!candidate.specialisation)
                items.insert(candidate.item);
        return items;
    };
    // how many of them a recipe within the skill makes
    auto const within = [&index, &gear](std::set<std::uint32_t> const& items, std::uint32_t skill)
    {
        std::set<std::uint32_t> made;
        for (Recipe const& recipe : index.Recipes())
            if (gear(recipe) && items.count(recipe.product) && FirstSkill(recipe).value_or(1000) <= skill)
                made.insert(recipe.product);
        return made.size();
    };
    // the choice before: the highest required levels within the index's minRank, 1 for nearly every recipe
    auto const before = [&index, &gear](std::uint32_t skill)
    {
        std::set<std::pair<int, std::uint32_t>> ordered;
        for (Recipe const& recipe : index.Recipes())
            if (gear(recipe) && recipe.minRank <= skill + UPGRADE_SKILL_REACH &&
                !SkillPath::ByOwnSpecialisation(recipe, Materials::BOTH_SIDES, [](std::uint32_t) { return true; }))
                ordered.insert({-static_cast<int>(index.Item(recipe.product)->requiredLevel), recipe.product});
        std::set<std::uint32_t> items;
        for (auto at = ordered.begin(); at != ordered.end() && items.size() < UPGRADE_CANDIDATES; ++at)
            items.insert(at->second);
        return items;
    };
    std::set<std::uint32_t> const lagging = ask(150, 150, true);
    std::set<std::uint32_t> const par = ask(200, 200, true);
    std::set<std::uint32_t> const was = before(200);
    std::size_t const same =
        std::count_if(par.begin(), par.end(), [&was](std::uint32_t item) { return was.count(item) > 0; });
    std::size_t const made = within(lagging, 150);
    std::size_t const oneList = within(ask(150, 150, false), 150);
    std::cout << "upgrade split: at 150 asks " << lagging.size() << ", " << made << " made now, before "
              << within(before(150), 150) << ", one list " << oneList << "; on par " << same << " of " << par.size()
              << " as before\n";
    Check(lagging.size() == UPGRADE_CANDIDATES && made >= UPGRADE_CANDIDATES / 2 && !within(before(150), 150),
          "held goods: a smith of 40 at 150 is asked about pieces it can make");
    Check(oneList < made, "held goods control: without the split the higher pieces crowd out its own");
    Check(same == 20 && par.size() == UPGRADE_CANDIDATES, "held goods: on par it is asked 20 of the 24 as before");
}

void CheckProcessingClaims()
{
    constexpr std::uint16_t SCRIBE = static_cast<std::uint16_t>(Skill::Inscription);
    constexpr std::uint32_t HERB = 765;
    constexpr std::uint32_t PIGMENT = 39151;
    constexpr std::uint32_t INK = 37101;
    constexpr std::uint32_t R_INK = 52738;
    constexpr std::uint32_t MILL = 51005;
    World world;
    world.recipes = {MakeRecipe(SCRIBE, R_INK, INK, {{PIGMENT, 1}}, 15, 35, 3000)};
    world.rungs = Ladder(SCRIBE, 45357);
    Process mill;
    mill.kind = Recipes::ProcessKind::Mill;
    mill.source = HERB;
    mill.skill = SCRIBE;
    mill.rank = 1;
    mill.consumed = Recipes::PROSPECT_MILL_COUNT;
    mill.yields = {{PIGMENT, 3.0}};
    world.processes = {mill};
    for (std::uint32_t const id : {HERB, PIGMENT, INK})
        world.items.push_back(Fact(id));
    RecipeIndex const index = world.Index();
    PathWorld const paths = WorldOf(index, world);

    Path path;
    Stretch stretch;
    stretch.skill = SCRIBE;
    PathStep craft;
    craft.kind = StepKind::Craft;
    craft.id = R_INK;
    craft.from = 1;
    craft.to = 5;
    craft.casts = 5.0;
    stretch.steps.push_back(craft);
    path.weighed.push_back(stretch);
    path.chosen = 0;
    auto const claimsOf = [&](std::uint32_t herbs, std::uint32_t skill)
    {
        PathBot scribe = HandBot();
        scribe.skills = {{SCRIBE, skill, 75}};
        scribe.knownRecipes = {R_INK};
        scribe.held = {{HERB, herbs}};
        return Weigher(scribe, paths).Claim(path);
    };
    Claims const twelve = claimsOf(12, 1);
    Check(twelve.queue.size() == 2 && twelve.queue[0].spell == MILL && twelve.queue[0].source == HERB &&
              twelve.queue[0].casts == 2 && twelve.queue[0].forSkill && twelve.queue[1].spell == R_INK &&
              twelve.queue[1].casts == 5 && !twelve.queue[1].source,
          "processing: 12 herbs are milled twice (6 pigments expected) before the 5 inks that take them");
    Check(twelve.reserved.at(HERB) == 10, "processing: the two mills reserve 10 of the 12 herbs");
    Claims const few = claimsOf(4, 1);
    Check(few.queue.empty() && !few.reserved.count(HERB), "processing: 4 herbs are no mill (it takes 5)");
    Claims const unskilled = claimsOf(12, 0);
    Check(unskilled.queue.empty(), "processing: no mill below its rank");
    Check(NextCasts(path, HandBot(), paths).empty(), "processing: a bot without the source queues nothing");

    Process disenchant = mill;
    disenchant.kind = Recipes::ProcessKind::Disenchant;
    world.processes = {disenchant};
    RecipeIndex const enchantIndex = world.Index();
    PathBot scribe = HandBot();
    scribe.skills = {{SCRIBE, 1, 75}};
    scribe.knownRecipes = {R_INK};
    scribe.held = {{HERB, 12}};
    Check(Weigher(scribe, WorldOf(enchantIndex, world)).Claim(path).queue.empty(),
          "processing: a disenchant is never queued (the item rules' outlet drives it)");
}

// ---- WPC31: every held profession keeps its next materials ----
constexpr std::uint32_t LINEN = 2589;
constexpr std::uint32_t HEAVY_BANDAGE = 2581;
constexpr std::uint32_t R_HEAVY_BANDAGE = 3276;
constexpr std::uint32_t TIN = 2771;

// The hand world with first aid's linen bandage
World AidWorld()
{
    World world = HandWorld();
    world.recipes.push_back(MakeRecipe(FIRST_AID, R_BANDAGE, BANDAGE, {{LINEN, 1}}, 30, 50, 3000));
    // the next first aid recipe, taught at 40: the milestone of first aid's next stretch
    world.recipes.push_back(MakeRecipe(FIRST_AID, R_HEAVY_BANDAGE, HEAVY_BANDAGE, {{LINEN, 2}}, 50, 80, 3000));
    Trainer(world.recipes.back(), 40, 100);
    for (Rung const& rung : Ladder(FIRST_AID, 9100))
        world.rungs.push_back(rung);
    for (std::uint32_t const id : {LINEN, BANDAGE, HEAVY_BANDAGE, TIN})
        world.items.push_back(Fact(id));
    world.items[world.items.size() - 4].stack = 20;  // linen's stack
    // tin veins from 65: the milestone of mining's next stretch
    world.nodes.push_back({SAFE_ZONE, MINER, 65, 1732, 40, 60.0f, TIN, 2.0});
    world.vendors.push_back({LINEN, 10, 1, 1, 0});  // a stand-in for the cloth humanoids drop
    world.sell[LINEN] = 1;
    world.sell[BANDAGE] = 10;
    world.sell[HEAVY_BANDAGE] = 40;
    world.sell[TIN] = 60;
    return world;
}

// A miner with first aid, ore and linen (wr-craft two-lines-A/H): the chosen stretch is mining's, and before WPC31 the
// path's materials were that stretch's alone, so the linen was no material and the item rules sold it
void CheckOtherLines()
{
    World const world = AidWorld();
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.rates.minuteValue = 1.0f;
    bot.skills = {{MINER, 30, 75}, {FIRST_AID, 1, 75}};
    bot.knownRecipes = {SMELT, R_BANDAGE};
    bot.held = {{ORE, 10}, {LINEN, 40}};
    Path const path = Weighed(bot, WorldOf(index, world));
    std::cout << "a miner with first aid, 10 ore and 40 linen: " << Describe(path) << "\n";
    std::cout << "  its materials:" << MaterialsOf(path) << "\n";
    bool const mining = path.chosen != NONE && path.weighed[path.chosen].skill == MINER;
    bool aidOpen = false;
    for (Stretch const& stretch : path.weighed)
        aidOpen = aidOpen || (stretch.skill == FIRST_AID && stretch.reason == Reason::Open);
    Check(mining && aidOpen, "WPC31: the miner's chosen stretch is mining's and first aid's stretch is open");
    Material const* linen = MaterialOf(path, LINEN);
    Check(linen && linen->used > 0 && linen->wanted == 0 && linen->dueSkill == 0,
          "WPC31: the held linen is a material of the path (first aid's next stretch), wanted by none");
    std::size_t bandages = path.queue.size();
    for (std::size_t i = 0; i < path.queue.size(); ++i)
        if (path.queue[i].spell == R_BANDAGE)
            bandages = i;
    bool const behind = bandages < path.queue.size() && path.queue[bandages].other &&
                        std::all_of(
                            path.queue.begin(), path.queue.begin() + static_cast<std::ptrdiff_t>(bandages),
                            [](Craft const& craft) { return !craft.other; });
    Check(behind && QueuedCasts(path, R_BANDAGE, true) == linen->used,
          "WPC31: the bandages are queued behind mining's crafts, one cast per kept linen");
    Path alone = path;
    alone.queue.erase(
        std::remove_if(alone.queue.begin(), alone.queue.end(), [](Craft const& craft) { return craft.other; }),
        alone.queue.end());
    Check(Near(QueueWorth(path), QueueWorth(alone)), "WPC31: another profession's casts add no worth to the queue");
    // the bound: two stacks; with a linen stack of 5, ten of the 40 are kept and the rest is stock (WPC33)
    World small = world;
    for (ItemFact& fact : small.items)
        if (fact.id == LINEN)
            fact.stack = 5;
    RecipeIndex const smallIndex = small.Index();
    Path const bounded = Weighed(bot, WorldOf(smallIndex, small));
    Material const* boundedLinen = MaterialOf(bounded, LINEN);
    Check(boundedLinen && boundedLinen->used == 2 * 5 && QueuedCasts(bounded, R_BANDAGE, true) == 2 * 5,
          "WPC31: the other profession keeps two stacks of linen and casts those");
    // a shared material goes to the chosen stretch first: first aid's linen is taken by a chosen tailoring stretch
    std::cout << "  linen kept " << linen->used << ", with a stack of 5 " << (boundedLinen ? boundedLinen->used : 0)
              << "\n";
}

// Two other professions share a held material (WPC31 review): a miner with first aid and tailoring whose stretches
// both use linen keeps the held linen once between them, not once for each (invariant 18's per-profession netting; the
// random worlds seldom give two unchosen stretches one material below the bound)
void CheckSharedOthers()
{
    constexpr std::uint16_t TAILOR = static_cast<std::uint16_t>(Skill::Tailoring);
    constexpr std::uint32_t R_BOLT = 9401;
    constexpr std::uint32_t BOLT = 9411;
    constexpr std::uint32_t R_SHIRT = 9402;
    constexpr std::uint32_t SHIRT = 9412;
    World world = AidWorld();
    world.recipes.push_back(MakeRecipe(TAILOR, R_BOLT, BOLT, {{LINEN, 1}}, 30, 50, 3000));
    world.recipes.push_back(MakeRecipe(TAILOR, R_SHIRT, SHIRT, {{LINEN, 2}}, 50, 80, 3000));
    Trainer(world.recipes.back(), 40, 100);
    for (Rung const& rung : Ladder(TAILOR, 9300))
        world.rungs.push_back(rung);
    for (std::uint32_t const id : {BOLT, SHIRT})
        world.items.push_back(Fact(id));
    world.sell[BOLT] = 10;
    world.sell[SHIRT] = 40;
    RecipeIndex const index = world.Index();
    PathBot bot = HandBot();
    bot.rates.minuteValue = 1.0f;
    bot.skills = {{MINER, 30, 75}, {FIRST_AID, 1, 75}, {TAILOR, 1, 75}};
    bot.knownRecipes = {SMELT, R_BANDAGE, R_BOLT};
    bot.held = {{ORE, 10}, {LINEN, 6}};
    Path const path = Weighed(bot, WorldOf(index, world));
    std::cout << "a miner with first aid and tailoring, 10 ore and 6 linen: " << Describe(path) << "\n";
    bool const mining = path.chosen != NONE && path.weighed[path.chosen].skill == MINER;
    Material const* linen = MaterialOf(path, LINEN);
    std::uint32_t const casts = QueuedCasts(path, R_BANDAGE, true) + QueuedCasts(path, R_BOLT, true);
    Check(mining && linen && linen->used == 6 && casts == 6,
          "WPC31: two other professions keep the six held linen once between them and cast six");
}

struct Tally
{
    std::array<long, INVARIANTS + 1> runs{};
    std::array<long, INVARIANTS + 1> violations{};

    void Add(int invariant, bool violated)
    {
        ++runs[invariant];
        violations[invariant] += violated;
    }
};

struct Case
{
    World world;
    PathBot bot;
    std::vector<std::uint32_t> bases;
};

Case RandomCase(std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    Case one;
    World& world = one.world;
    constexpr std::uint32_t BASE = 1001;
    constexpr std::uint32_t BARS = 1101;
    int const bases = pick(3, 6);
    for (int i = 0; i < bases; ++i)
    {
        std::uint32_t const item = BASE + i;
        one.bases.push_back(item);
        world.items.push_back(Fact(item));
        world.sell[item] = pick(0, 5);
        int const source = pick(0, 9);
        if (source <= 4)
            world.vendors.push_back({item, static_cast<std::uint32_t>(5 * pick(1, 10)), 1, 1, 0});
        if (source >= 3 && source <= 8)
            world.nodes.push_back({static_cast<std::uint32_t>(pick(1, 3)), MINER,
                                   static_cast<std::uint32_t>(1 + 25 * pick(0, 3)), static_cast<std::uint32_t>(500 + i),
                                   static_cast<std::uint32_t>(pick(5, 40)), 20.0f * pick(1, 5), item,
                                   static_cast<double>(pick(1, 3))});
    }
    for (int i = 0; i < 2; ++i)
    {
        std::uint32_t const bar = BARS + i;
        world.items.push_back(Fact(bar));
        std::uint32_t const rank = i ? 65 : 1;
        Recipe smelt =
            MakeRecipe(MINER, 3001 + i, bar, {{BASE + static_cast<std::uint32_t>(i), 1}}, rank + 25, rank + 70, 1500);
        smelt.minRank = rank;
        world.recipes.push_back(smelt);
    }
    std::vector<std::uint32_t> materials = one.bases;
    materials.push_back(BARS);
    materials.push_back(BARS + 1);
    int const crafts = pick(4, 9);
    for (int i = 0; i < crafts; ++i)
    {
        std::uint32_t const spell = 4001 + i;
        std::uint32_t const product = 2001 + i;
        world.items.push_back(Fact(product));
        Recipe recipe;
        if (i && pick(0, 4) == 0)
        {
            // a duplicate: the same reagents, colours, cast and sell price under another spell
            recipe = world.recipes[world.recipes.size() - 1];
            world.sell[product] = world.sell[recipe.product];
            recipe.spell = spell;
            recipe.product = product;
        }
        else
        {
            std::vector<ItemCount> reagents;
            int const count = pick(1, 3);
            std::set<std::uint32_t> used;
            for (int r = 0; r < count; ++r)
            {
                std::uint32_t const item = materials[pick(0, static_cast<int>(materials.size()) - 1)];
                if (used.insert(item).second)
                    reagents.push_back({item, static_cast<std::uint32_t>(pick(1, 3))});
            }
            std::uint32_t const learn = static_cast<std::uint32_t>(pick(1, 120));
            std::uint32_t const yellow = learn + 10 * pick(1, 4);
            // drawn last argument first, as MSVC evaluates them, so that every compiler makes the same cases
            int const price = 500 * pick(0, 6);
            std::uint32_t const green = yellow + 10 * pick(1, 4);
            recipe = MakeRecipe(SMITH, spell, product, reagents, yellow, green, price);
            recipe.productCount = static_cast<std::uint32_t>(pick(1, 2));
            world.sell[product] = 5 * pick(0, 12);
            int const how = pick(0, 9);
            if (how <= 2)
                recipe.minRank = learn;
            else if (how <= 7)
            {
                int const level = pick(0, 30);
                int const cost = 50 * pick(0, 6);
                Trainer(recipe, learn, cost, level);
            }
            else
            {
                recipe.acquire = 0;
                recipe.items.push_back({9000 + spell, static_cast<std::uint32_t>(pick(0, 1)),
                                        static_cast<std::uint32_t>(100 * pick(1, 5))});
                recipe.items.back().goldVendors = recipe.items.back().vendors;
                if (pick(0, 1))
                    one.bot.recipeItems.push_back(9000 + spell);
            }
        }
        world.recipes.push_back(recipe);
        if (pick(0, 6) == 0)
            world.locked.insert(spell);
        if (pick(0, 3) == 0)
            one.bot.knownRecipes.push_back(spell);
    }
    world.rungs = Ladder(SMITH, 2018);
    if (pick(0, 9) == 0)
        world.locked.insert(2020);

    PathBot& bot = one.bot;
    bot.level = static_cast<std::uint32_t>(pick(5, 60));
    bot.cls = ProfessionRules::WARRIOR;
    bot.money = static_cast<std::uint64_t>(pick(0, 20000));
    bot.rates.exchange = 1.0f;
    float const factors[] = {0.5f, 1.0f, 2.0f};
    float const minutes[] = {1.0f, 2.0f, 4.0f};
    bot.rates.factor = factors[pick(0, 2)];
    bot.rates.minuteValue = minutes[pick(0, 2)];
    std::uint32_t const value = static_cast<std::uint32_t>(pick(1, 140));
    std::uint32_t const max = value < 75 ? 75 : value < 150 ? 150 : 225;
    bot.skills = {{SMITH, value, max}, {MINER, static_cast<std::uint32_t>(pick(0, 150)), 300}};
    for (std::uint32_t zone = 1; zone <= 3; ++zone)
    {
        if (pick(0, 1))
            bot.zones.push_back(zone);
        bot.risks[zone] = {static_cast<float>(pick(0, 4)), pick(0, 1) * 0.2f, 0.0f, 0.0f};
    }
    for (std::uint32_t const item : materials)
        if (pick(0, 2) == 0)
            bot.held.push_back({item, static_cast<std::uint32_t>(pick(1, 6))});
    for (int i = 0; i < pick(0, 2); ++i)
        bot.consumables.push_back({static_cast<std::uint32_t>(2001 + pick(0, crafts - 1)),
                                   static_cast<std::uint32_t>(pick(1, 4)), static_cast<std::uint32_t>(pick(0, 1)),
                                   static_cast<float>(10 * pick(1, 8))});
    for (int i = 0; i < pick(0, 2); ++i)
        bot.uses.push_back({static_cast<std::uint32_t>(2001 + pick(0, crafts - 1)), 0,
                            static_cast<float>(50 * pick(1, 20)), static_cast<std::uint32_t>(pick(1, 60))});

    // tools (the WR10/WR11 review): a category a vendor sells, one a smith recipe makes from a base, one without a
    // source; some recipes ask for one, the bot holds some; and the smelts it may know
    constexpr std::uint32_t TOOL_SOLD = 901;
    constexpr std::uint32_t TOOL_ITEM = 3901;
    world.tools = {{TOOL_ITEM, TOOL_SOLD, static_cast<std::uint32_t>(5 * pick(1, 40))},
                   {TOOL_ITEM + 1, TOOL_SOLD + 1, 0}};
    world.items.push_back(Fact(TOOL_ITEM + 1));
    Recipe maker = MakeRecipe(SMITH, 4901, TOOL_ITEM + 1, {{BASE, 1}}, 30, 80, 1500);
    maker.minRank = static_cast<std::uint32_t>(pick(1, 60));
    if (pick(0, 1))
        Trainer(maker, maker.minRank, 50 * pick(0, 4));
    world.recipes.push_back(maker);
    for (Recipe& recipe : world.recipes)
        if (recipe.skill == SMITH && recipe.spell != maker.spell && pick(0, 2) == 0)
            recipe.toolCategories.push_back(TOOL_SOLD + static_cast<std::uint32_t>(pick(0, 2)));
    for (std::uint32_t category = TOOL_SOLD; category <= TOOL_SOLD + 1; ++category)
        if (pick(0, 3) == 0)
            bot.categoriesHeld.push_back(category);
    for (std::uint32_t const smelt : {3001u, 3002u})
        if (pick(0, 1))
            bot.knownRecipes.push_back(smelt);
    // stacks of one to four units, from the id (nothing drawn: the worlds stay those of the earlier invariants)
    for (ItemFact& fact : world.items)
        fact.stack = 1 + fact.id % 4;
    return one;
}

// A case with a third line (WPC31): first aid with a known recipe and one a trainer teaches, from the case's base
// materials and bars, some of the known one's reagents held; the bot holds three professions, so one or two stretches
// are not the chosen one. Its own generator: the worlds of the plain search stay as they were
Case WithOthers(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    World& world = one.world;
    std::vector<std::uint32_t> materials = one.bases;
    materials.push_back(1101);
    materials.push_back(1102);
    for (int i = 0; i < 2; ++i)
    {
        std::uint32_t const spell = 5001 + i;
        std::uint32_t const product = 2101 + i;
        std::vector<ItemCount> reagents;
        std::set<std::uint32_t> used;
        for (int r = 0; r < pick(1, 2); ++r)
        {
            std::uint32_t const item = materials[pick(0, static_cast<int>(materials.size()) - 1)];
            if (used.insert(item).second)
                reagents.push_back({item, static_cast<std::uint32_t>(pick(1, 2))});
        }
        std::uint32_t const learn = i ? static_cast<std::uint32_t>(pick(20, 60)) : 1;
        Recipe recipe = MakeRecipe(FIRST_AID, spell, product, reagents, learn + 30, learn + 60, 3000);
        if (i)
            Trainer(recipe, learn, 50 * pick(0, 4));
        else
            one.bot.knownRecipes.push_back(spell);
        world.recipes.push_back(recipe);
        ItemFact fact = Fact(product);
        fact.stack = 1 + product % 4;
        world.items.push_back(fact);
        world.sell[product] = 5 * pick(2, 12);
        if (!i)
            for (ItemCount const& reagent : reagents)
                one.bot.held.push_back({reagent.item, static_cast<std::uint32_t>(pick(1, 12))});
    }
    for (Rung const& rung : Ladder(FIRST_AID, 9200))
        world.rungs.push_back(rung);
    one.bot.skills.push_back({FIRST_AID, static_cast<std::uint32_t>(pick(1, 15)), 75});
    return one;
}

// The case at a set of server rates: the index's rates, and each node's yield from its loot row at them (an odd node's
// row drops at 50 % twice the stock count, an even node's at 100 %: both give the stock yield at stock rates)
Case AtRates(Case const& one, Recipes::ServerRates const& rates)
{
    Case at = one;
    at.world.rates = rates;
    for (std::size_t i = 0; i < at.world.nodes.size(); ++i)
    {
        NodeRow& node = at.world.nodes[i];
        bool const odd = i % 2;
        auto const count = static_cast<std::uint32_t>(std::lround(one.world.nodes[i].perNode * (odd ? 2.0 : 1.0)));
        Recipes::LootTable table;
        table[1] = {{node.item, 0, odd ? 50.0f : 100.0f, 0, count, count, 1}};
        std::vector<Recipes::Yield> const yields = Recipes::ExpectedYield(table, 1, nullptr, rates);
        node.perNode = yields.empty() ? 0.0 : yields.front().expected;
    }
    return at;
}

// What a quest teaches at a stretch's end (WPC43); 0: nothing
std::uint32_t TaughtAtEnd(Stretch const& stretch)
{
    return !stretch.steps.empty() && stretch.steps.back().quest ? stretch.steps.back().id : 0;
}

// Every stretch matched by skill, target and what a quest teaches at its end in another path
template <class Visit>
void Matched(Path const& a, Path const& b, Visit const& visit)
{
    for (Stretch const& left : a.weighed)
        for (Stretch const& right : b.weighed)
            if (left.skill == right.skill && left.to == right.to && TaughtAtEnd(left) == TaughtAtEnd(right))
            {
                visit(left, right);
                break;
            }
}

bool Spends(Stretch const& stretch) { return stretch.reason != Reason::GoldShort; }

// A stretch whose climb reaches its end (a blocked one is not attractive at all, its cost stops where it stops)
bool Weighable(Stretch const& stretch)
{
    return stretch.reason == Reason::Open || stretch.reason == Reason::Chosen || stretch.reason == Reason::NotWorthIt ||
           stretch.reason == Reason::GoldShort;
}

void CheckCase(Case const& one, std::mt19937& rng, Tally& tally)
{
    RecipeIndex const index = one.world.Index();
    PathWorld const world = WorldOf(index, one.world);
    Weigher const weigher(one.bot, world);
    Path const path = weigher.Weigh();
    CheckEach(path, one.bot, world);

    if (path.chosen != NONE)
        tally.Add(1, !(path.weighed[path.chosen].netWorth > 0.0));

    std::set<std::uint32_t> const toolsHeld(one.bot.toolsHeld.begin(), one.bot.toolsHeld.end());
    std::set<std::uint32_t> const categoriesHeld(one.bot.categoriesHeld.begin(), one.bot.categoriesHeld.end());
    for (Stretch const& stretch : path.weighed)
    {
        Acquired acquired;  // the tools the stretch's earlier steps got
        for (PathStep const& step : stretch.steps)
        {
            if (step.kind == StepKind::Tool)
                weigher.Acquire(acquired, step.id);
            Recipe const* recipe = nullptr;
            for (Recipe const& candidate : index.Recipes())
                if (candidate.spell == step.id && candidate.skill == stretch.skill)
                    recipe = &candidate;
            // the skills a step's skill-ups start at: from, then by the server's step (WR29)
            std::uint32_t const stride = std::max<std::uint32_t>(index.Rates().craftStep, 1);
            if (step.kind == StepKind::Craft && recipe)
                for (std::uint32_t at = step.from; at < step.to; at += stride)
                    tally.Add(4, at >= recipe->grey);
            if (step.kind == StepKind::Craft && recipe)
            {
                Materials::Bot const materials =
                    weigher.MaterialBot(stretch.skill, step.from, Weigher::Makers::Learnable);
                Materials::Pricer const pricer(index, materials);
                bool blocked = false;
                for (ItemCount const& reagent : recipe->reagents)
                    blocked = blocked || pricer.UnitCost(reagent.item).Blocked();
                tally.Add(5, blocked);
            }
            if (step.kind == StepKind::Craft)
                for (std::uint32_t at = step.from; at < step.to; at += stride)
                {
                    Option chosen;
                    double cheapest = 0.0;
                    bool any = false;
                    // the climb's cap for a skill-up's points: the rank's cap or the stretch's end, where the step ends
                    for (Option const& option : weigher.Options(stretch.skill, at, acquired, step.to))
                    {
                        if (option.kind == step.kind && option.id == step.id)
                            chosen = option;
                        double const perPoint = option.value / option.points;
                        cheapest = any ? std::min(cheapest, perPoint) : perPoint;
                        any = true;
                    }
                    tally.Add(6, !NotAbove(chosen.value / chosen.points, cheapest));
                    Weigher::Pay(acquired, chosen);  // what the climb has paid of its recipes (WPC50)
                }
            bool const known = std::find(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end(), step.id) !=
                               one.bot.knownRecipes.end();
            if ((step.kind == StepKind::Rank || step.kind == StepKind::Learn ||
                 (step.kind == StepKind::Craft && !known)))
                tally.Add(9, one.world.locked.count(step.id) > 0);
            if (step.kind == StepKind::Craft && recipe)
            {
                bool missing = false;
                for (std::uint32_t const category : recipe->toolCategories)
                    missing = missing || !(categoriesHeld.count(category) || acquired.categories.count(category));
                for (std::uint32_t const tool : recipe->tools)
                    missing = missing || !(toolsHeld.count(tool) || acquired.items.count(tool));
                tally.Add(12, missing);
            }
        }
    }

    if (path.chosen != NONE)
    {
        // every want is a material with that count wanted, the materials are sorted by item, and every reagent of a
        // planned craft that the bot holds is a material the path keeps
        bool wrong = !std::is_sorted(path.materials.begin(), path.materials.end(),
                                     [](Material const& a, Material const& b) { return a.item < b.item; });
        for (Want const& wanted : path.wants)
        {
            Material const* material = MaterialOf(path, wanted.item);
            wrong = wrong || !material || material->wanted != wanted.count || material->used < material->wanted;
        }
        std::set<std::uint32_t> held;
        for (ItemCount const& item : one.bot.held)
            if (item.count)
                held.insert(item.item);
        Stretch const& taken = path.weighed[path.chosen];
        for (PathStep const& step : taken.steps)
            for (Recipe const& recipe : index.Recipes())
                if (step.kind == StepKind::Craft && recipe.spell == step.id && recipe.skill == taken.skill)
                    for (ItemCount const& reagent : recipe.reagents)
                        wrong = wrong || (held.count(reagent.item) && !MaterialOf(path, reagent.item));
        tally.Add(13, wrong);
    }

    if (path.chosen != NONE)
    {
        // a want is what the bot gets, never an item it makes by a recipe it knows or learns, or processes
        Stretch const& taken = path.weighed[path.chosen];
        std::set<std::uint32_t> knows(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end());
        for (PathStep const& step : taken.steps)
            if (step.kind == StepKind::Learn)
                knows.insert(step.id);
        Materials::Bot const materials = weigher.MaterialBotOf(taken.skill, taken.from, knows);
        Materials::Pricer const pricer(index, materials);
        for (Want const& wanted : path.wants)
        {
            // a hand-in of the quest that teaches its recipe is got elsewhere
            if (wanted.count > Materials::MAX_QUANTITY || wanted.count <= SkillPath::HandInUnits(path, wanted.item))
                continue;
            Materials::Cost const unit = pricer.UnitCost(wanted.item);
            tally.Add(11, (unit.kind == Materials::Kind::Made && knows.count(unit.via)) ||
                              unit.kind == Materials::Kind::Processed);
        }
    }

    {
        Claims const claims = weigher.Claim(path);
        std::map<std::uint32_t, std::uint32_t> held;
        for (ItemCount const& item : one.bot.held)
            held[item.item] += item.count;
        for (auto const& [item, reserved] : claims.reserved)
            tally.Add(7, reserved > held[item]);
        if (path.chosen != NONE)
        {
            Path unchosen;
            unchosen.quest = path.quest;  // its hand-ins come before the uses (WPC7e)
            tally.Add(8, claims.useCasts != weigher.Claim(unchosen).useCasts);
        }
    }

    {
        // WPC31, the other held professions' keeps. 18: no unit is claimed twice (an item's units kept for use, taken
        // by the queue's crafts and kept by the others are at most what is held). 19: the chosen stretch never loses a
        // unit to another: the claims without the others give the same queue before the others' casts and the same
        // wants, and each material's units from the bags for the uses and the chosen stretch, with the others' keeps,
        // fit in what is held. 20: the others keep at most OTHER_KEPT_STACKS stacks of an item
        Claims const full = weigher.Claim(path);
        std::map<std::uint32_t, std::uint32_t> held;
        for (ItemCount const& item : one.bot.held)
            held[item.item] += item.count;
        auto const units = [](std::map<std::uint32_t, std::uint32_t> const& map, std::uint32_t item) -> std::uint64_t
        {
            auto const found = map.find(item);
            return found == map.end() ? 0 : found->second;
        };
        auto const others = [&full](std::uint32_t item) -> std::uint64_t
        {
            auto const found = full.keptForOthers.find(item);
            return found == full.keptForOthers.end() ? 0 : found->second.units;
        };
        if (!full.keptForOthers.empty())
            for (auto const& [item, count] : held)
                tally.Add(18, units(full.keptForUse, item) + units(full.reserved, item) + others(item) > count);
        if (path.chosen != NONE && !full.keptForOthers.empty())
        {
            Claims const plain = weigher.Claim(path, false);
            std::vector<Craft> before;
            for (Craft const& craft : full.queue)
                if (!craft.other)
                    before.push_back(craft);
            bool wrong = before.size() != plain.queue.size();
            for (std::size_t i = 0; !wrong && i < before.size(); ++i)
                wrong = before[i].spell != plain.queue[i].spell || before[i].casts != plain.queue[i].casts ||
                        before[i].forSkill != plain.queue[i].forSkill || before[i].source != plain.queue[i].source;
            std::vector<Material> without;
            std::vector<Want> const wantsWith = weigher.Wants(path, full);
            std::vector<Want> const wantsWithout = weigher.Wants(path, plain, &without);
            wrong = wrong || wantsWith.size() != wantsWithout.size();
            for (std::size_t i = 0; !wrong && i < wantsWith.size(); ++i)
                wrong = wantsWith[i].item != wantsWithout[i].item || wantsWith[i].count != wantsWithout[i].count;
            for (Material const& material : without)
                wrong = wrong || static_cast<std::uint64_t>(material.used - material.wanted) +
                                         units(plain.keptForUse, material.item) + others(material.item) >
                                     units(held, material.item);
            tally.Add(19, wrong);
        }
        for (auto const& [item, kept] : full.keptForOthers)
        {
            ItemFact const* fact = index.Item(item);
            tally.Add(20, kept.units > OTHER_KEPT_STACKS * std::max<std::uint32_t>(fact ? fact->stack : 0, 1));
        }
    }

    {
        // the crafts for sale (WA7b) under a market for the world's items; the reference: the claims of the
        // same path, which hold no sale. 15: no sale without a market; a sale takes only units held beyond what the
        // path uses and the other crafts take. 16: the other crafts, the uses' casts and worth equal the reference's.
        // 17: a sale's proceeds beat its inputs at their cost; its product is no path material, its spell no other
        // craft's, its tools held, at most a lot of products
        for (Craft const& craft : path.queue)
            tally.Add(15, craft.forSale);
        PathWorld marketWorld = WorldOf(index, one.world);
        marketWorld.market = SaleMarket(one.world);
        Path const sold = Weighed(one.bot, marketWorld);
        PathWorld referenceWorld = WorldOf(index, one.world);
        referenceWorld.market = marketWorld.market;
        Weigher const reference(one.bot, referenceWorld);
        Claims const claims = reference.Claim(sold);
        std::vector<Material> materials;
        static_cast<void>(reference.Wants(sold, claims, &materials));
        std::map<std::uint32_t, std::uint32_t> held;
        for (ItemCount const& item : one.bot.held)
            held[item.item] += item.count;
        std::map<std::uint32_t, std::uint64_t> taken;
        std::vector<Craft> others;
        std::map<std::uint32_t, std::uint32_t> useCasts;
        Market::View const& market = marketWorld.market;
        for (Craft const& craft : sold.queue)
        {
            if (!craft.forSale)
            {
                others.push_back(craft);
                if (!craft.forSkill)
                    useCasts[craft.spell] += craft.casts;
                continue;
            }
            Recipe const* recipe = index.RecipeOf(craft.spell);
            if (!recipe)
            {
                tally.Add(17, true);
                continue;
            }
            for (ItemCount const& reagent : recipe->reagents)
                taken[reagent.item] += static_cast<std::uint64_t>(reagent.count) * craft.casts;
            std::uint32_t skill = 0;
            for (SkillLevel const& level : one.bot.skills)
                if (level.skill == recipe->skill)
                    skill = level.value;
            Materials::Bot const bot = reference.MaterialBot(recipe->skill, skill);
            Materials::Pricer const pricer(index, bot);
            double inputs = 0.0;
            for (ItemCount const& reagent : recipe->reagents)
            {
                Materials::Cost const unit = pricer.UnitCost(reagent.item);
                double const paid = unit.copperPaid * static_cast<double>(one.bot.rates.factor);
                double const cost = unit.Blocked() ? 0.0
                                                   : unit.copperPaid + (unit.value - paid) /
                                                                           static_cast<double>(one.bot.rates.exchange);
                inputs +=
                    std::max(cost, market.SaleOf(reagent.item, marketWorld.sellCopper(reagent.item))) * reagent.count;
            }
            double const proceeds = reference.SaleProceeds(*recipe, inputs);
            bool wrong = !(proceeds > inputs) || craft.casts * std::max<std::uint32_t>(recipe->productCount, 1) >
                                                     std::max<std::uint32_t>(Market::MAX_LOT, recipe->productCount);
            for (Material const& material : materials)
                wrong = wrong || material.item == recipe->product;
            for (Craft const& other : claims.queue)
                wrong = wrong || other.spell == craft.spell;
            for (std::uint32_t const tool : recipe->tools)
                wrong = wrong ||
                        std::find(one.bot.toolsHeld.begin(), one.bot.toolsHeld.end(), tool) == one.bot.toolsHeld.end();
            for (std::uint32_t const category : recipe->toolCategories)
                wrong = wrong || std::find(one.bot.categoriesHeld.begin(), one.bot.categoriesHeld.end(), category) ==
                                     one.bot.categoriesHeld.end();
            tally.Add(17, wrong);
        }
        for (auto const& [item, units] : taken)
        {
            auto const reserved = claims.reserved.find(item);
            std::uint64_t kept = reserved == claims.reserved.end() ? 0 : reserved->second;
            for (Material const& material : materials)
                if (material.item == item)
                    kept = std::max<std::uint64_t>(kept, material.used);
            tally.Add(15, units + kept > held[item]);
        }
        {
            bool same = others.size() == claims.queue.size() && useCasts == claims.useCasts &&
                        sold.useWorth == claims.useWorth && sold.foodUnits == claims.foodUnits;
            for (std::size_t i = 0; same && i < others.size(); ++i)
                same = others[i].spell == claims.queue[i].spell && others[i].casts == claims.queue[i].casts &&
                       others[i].forSkill == claims.queue[i].forSkill && others[i].source == claims.queue[i].source;
            tally.Add(16, !same);
        }
    }

    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    // 2 and 14 not on the quest worlds: the climb takes the best option of each skill, not the best whole climb, so
    // there a price can turn it to a recipe whose tool or lesson pays off later (about one in 200 checks)
    if (one.world.quests.empty())
    {
        // a dearer material: its price raised, or the zones of its nodes made more dangerous
        Case dear = one;
        std::uint32_t const item = one.bases[pick(0, static_cast<int>(one.bases.size()) - 1)];
        for (VendorRow& vendor : dear.world.vendors)
            if (vendor.item == item)
                vendor.buyCopper = vendor.buyCopper * 2 + 10;
        for (NodeRow const& node : dear.world.nodes)
            if (node.item == item)
                dear.bot.risks[node.zone].levelsAbove += 2.0f;
        RecipeIndex const dearIndex = dear.world.Index();
        PathWorld const dearWorld = WorldOf(dearIndex, dear.world);
        Matched(path, Weighed(dear.bot, dearWorld),
                [&tally](Stretch const& before, Stretch const& after)
                {
                    if (Weighable(before) && Weighable(after))
                        tally.Add(2, !NotAbove(after.netWorth, before.netWorth));
                });
    }
    {
        // a poorer bot in the same state: its copper weighs twice as much, it holds half the gold
        PathBot poor = one.bot;
        poor.rates.factor *= 2.0f;
        poor.money /= 2;
        Matched(Weighed(poor, world), path,
                [&tally](Stretch const& poorer, Stretch const& richer)
                {
                    if (!Weighable(poorer) || !Weighable(richer))
                        return;
                    tally.Add(3, Spends(poorer) && !NotAbove(poorer.copper, richer.copper));
                });
    }
    if (one.world.rates == Recipes::ServerRates{} && one.world.quests.empty())
    {
        // higher skill-gain and loot rates (ours) never make a stretch dearer: every stretch reachable at both whose
        // stock climb's skill-ups each cost something costs at most its stock cost (a skill-up that pays for itself
        // is a gain the faster climb makes fewer of)
        Case const higher = AtRates(one, EconomyCases::Ours());
        RecipeIndex const higherIndex = higher.world.Index();
        PathWorld const higherWorld = WorldOf(higherIndex, higher.world);
        Matched(path, Weighed(higher.bot, higherWorld),
                [&tally](Stretch const& before, Stretch const& after)
                {
                    bool const eachCosts = std::all_of(before.steps.begin(), before.steps.end(),
                                                       [](PathStep const& step) { return step.value >= 0.0; });
                    if (Weighable(before) && Weighable(after) && eachCosts)
                        tally.Add(14, !NotAbove(after.cost.Total(), before.cost.Total()));
                });
    }
    {
        Case shuffled = one;
        PortableRandom::Shuffle(shuffled.world.recipes.begin(), shuffled.world.recipes.end(), rng);
        PortableRandom::Shuffle(shuffled.world.nodes.begin(), shuffled.world.nodes.end(), rng);
        PortableRandom::Shuffle(shuffled.world.vendors.begin(), shuffled.world.vendors.end(), rng);
        PortableRandom::Shuffle(shuffled.bot.held.begin(), shuffled.bot.held.end(), rng);
        PortableRandom::Shuffle(shuffled.bot.knownRecipes.begin(), shuffled.bot.knownRecipes.end(), rng);
        PortableRandom::Shuffle(shuffled.bot.consumables.begin(), shuffled.bot.consumables.end(), rng);
        PortableRandom::Shuffle(shuffled.bot.uses.begin(), shuffled.bot.uses.end(), rng);
        std::reverse(shuffled.bot.skills.begin(), shuffled.bot.skills.end());
        RecipeIndex const shuffledIndex = shuffled.world.Index();
        PathWorld const shuffledWorld = WorldOf(shuffledIndex, shuffled.world);
        tally.Add(10, Describe(path) != Describe(Weighed(shuffled.bot, shuffledWorld)));
    }
}

// ---- WPC50: parts whose recipes are still to learn ----
// A case whose parts have recipes to learn: the two smelts are a trainer's or on a recipe item, unknown to the bot, and
// a smith's product is a part of other crafts, so a climb meets parts of its own profession and of the miner's
Case WithParts(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    std::vector<std::uint32_t>& known = one.bot.knownRecipes;
    known.erase(
        std::remove_if(known.begin(), known.end(), [](std::uint32_t spell) { return spell == 3001 || spell == 3002; }),
        known.end());
    std::vector<Recipe>& recipes = one.world.recipes;
    std::uint32_t part = 0;
    for (Recipe& recipe : recipes)
    {
        if (recipe.skill == MINER)
        {
            std::uint32_t const rank = recipe.minRank;
            std::uint32_t const fee = static_cast<std::uint32_t>(50 * pick(0, 8));
            recipe.minRank = 1;  // as the index has it: the rank says nothing of who teaches it
            if (pick(0, 3))
                Trainer(recipe, rank, fee);
            else
            {
                recipe.acquire = 0;
                recipe.items = {{9000 + recipe.spell, 1, fee + 10}};
                recipe.items.back().goldVendors = 1;
            }
            continue;
        }
        if (recipe.spell == 4901)
            continue;
        if (part && pick(0, 1) &&
            std::none_of(recipe.reagents.begin(), recipe.reagents.end(),
                         [part](ItemCount const& reagent) { return reagent.item == part; }))
            recipe.reagents.push_back({part, 1});
        if (!part || !pick(0, 3))
            part = recipe.product;
    }
    return one;
}

// The recipes the bot makes by at the skills it holds, `skill` at `at`: those it knows and those that come with a skill
std::set<std::uint32_t> Makes(Case const& one, RecipeIndex const& index, std::uint16_t skill, std::uint32_t at)
{
    std::set<std::uint32_t> makes(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end());
    for (Recipe const& recipe : index.Recipes())
    {
        std::uint32_t value = recipe.skill == skill ? at : 0;
        for (SkillLevel const& level : one.bot.skills)
            if (level.skill == recipe.skill && recipe.skill != skill)
                value = level.value;
        if (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_VALUE && !recipe.trainers && recipe.items.empty() &&
            !one.world.locked.count(recipe.spell) && value >= recipe.minRank)
            makes.insert(recipe.spell);
    }
    return makes;
}

int partsLearned = 0;  // stretches that learn a recipe for a part alone
int partsBought = 0;   // paths that take one

// Invariants 34 and 35 on a case, by the rule or by one of its mutants
void CheckParts(Case const& one, PartsWay way, Tally& tally)
{
    RecipeIndex const index = one.world.Index();
    PathWorld world = WorldOf(index, one.world);
    world.parts = way;
    Weigher const weigher(one.bot, world);
    Path const path = weigher.Weigh();
    if (way == PartsWay::Learned)
        CheckEach(path, one.bot, world);

    PathBot knowing = one.bot;  // the same bot with the parts' recipes known
    std::map<std::pair<std::uint16_t, std::uint32_t>, double> fees;
    for (Stretch const& stretch : path.weighed)
    {
        std::set<std::uint32_t> learned;
        std::set<std::uint32_t> cast;
        double& fee = fees[{stretch.skill, stretch.to}];
        fee = 0.0;
        for (PathStep const& step : stretch.steps)
        {
            if (step.kind == StepKind::Learn)
                learned.insert(step.id);
            Recipe const* const recipe = step.kind == StepKind::Craft ? index.RecipeOf(step.id) : nullptr;
            if (!recipe)
                continue;
            cast.insert(step.id);
            // every reagent has a source for a bot that makes only by what it has at this skill or learned before
            std::set<std::uint32_t> makes = Makes(one, index, stretch.skill, step.from);
            makes.insert(learned.begin(), learned.end());
            Materials::Bot materials = weigher.MaterialBot(stretch.skill, step.from);
            materials.knownOnly = true;
            materials.known = &makes;
            Materials::Pricer const pricer(index, materials);
            tally.Add(34,
                      std::any_of(recipe->reagents.begin(), recipe->reagents.end(), [&pricer](ItemCount const& reagent)
                                  { return pricer.UnitCost(reagent.item).Blocked(); }));
        }
        for (PathStep const& step : stretch.steps)
            if (step.kind == StepKind::Learn && !cast.count(step.id) && !step.quest && step.id != 4901)
            {
                fee += step.copper;
                knowing.knownRecipes.push_back(step.id);
            }
        partsLearned += way == PartsWay::Learned && fee > 0.0;
    }
    // what the path wants and keeps as made is made by a recipe it has, learns or needs, and each recipe the chosen
    // stretch learns is a need of the recipe's own profession
    std::set<std::uint32_t> makes = Makes(one, index, 0, 0);
    for (Purchase const& need : path.needs)
        if (need.kind == StepKind::Learn)
            makes.insert(need.spell);
    for (Material const& material : path.materials)
        if (material.source == static_cast<std::uint8_t>(Materials::Kind::Made))
            tally.Add(34, !makes.count(material.via));
    if (path.chosen != NONE)
    {
        bool part = false;
        for (PathStep const& step : path.weighed[path.chosen].steps)
        {
            Recipe const* const recipe = step.kind == StepKind::Learn ? index.RecipeOf(step.id) : nullptr;
            if (!recipe)
                continue;
            part = part || recipe->skill != path.weighed[path.chosen].skill;
            tally.Add(34, std::none_of(path.needs.begin(), path.needs.end(), [recipe](Purchase const& need)
                                       { return need.spell == recipe->spell && need.skill == recipe->skill; }));
        }
        partsBought += way == PartsWay::Learned && part;
    }
    if (knowing.knownRecipes.size() == one.bot.knownRecipes.size())
        return;
    auto const work = [](Stretch const& stretch)
    {
        std::vector<std::tuple<StepKind, std::uint32_t, std::uint32_t, std::uint32_t>> steps;
        for (PathStep const& step : stretch.steps)
            if (step.kind == StepKind::Learn)
                continue;
            else if (!steps.empty() && std::get<0>(steps.back()) == step.kind && std::get<1>(steps.back()) == step.id &&
                     std::get<3>(steps.back()) == step.from)
                std::get<3>(steps.back()) = step.to;  // a run a learn step cut in two
            else
                steps.emplace_back(step.kind, step.id, step.from, step.to);
        return steps;
    };
    Path const without = Weigher(knowing, world).Weigh();
    for (Stretch const& stretch : path.weighed)
    {
        double const fee = fees[{stretch.skill, stretch.to}] * static_cast<double>(one.bot.rates.factor);
        Stretch const* const free = Find(without, stretch.skill, stretch.to);
        // the same work, or the climbs are not comparable; a tool step carries its own fees
        if (!(fee > 0.0) || !free || work(stretch) != work(*free))
            continue;
        double const paid = stretch.cost.fees - free->cost.fees;
        tally.Add(35, !(paid > 1e-6) || !NotAbove(paid, fee));
    }
}

// ---- WPC50: recipes bought for their own worth ----
// A case at a skill that has reached most of its recipes, their products worth something: gear for shared slots,
// consumables of shared groups, wares that sell; some recipes on items, some known
Case WithWorth(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    std::uint32_t const value = static_cast<std::uint32_t>(pick(60, 225));
    one.bot.skills[0] = {SMITH, value, value <= 75 ? 75u : value <= 150 ? 150u : 225u};
    if (!pick(0, 3))
        one.bot.money = static_cast<std::uint64_t>(pick(0, 600));
    one.bot.consumables.clear();
    one.bot.uses.clear();
    std::uint32_t const top = static_cast<std::uint32_t>(pick(1, 40)) * 100;
    for (Recipe const& recipe : one.world.recipes)
    {
        if (recipe.skill != SMITH || recipe.spell == 4901)
            continue;
        std::uint32_t const worth = static_cast<std::uint32_t>(pick(1, 100)) * top / 100;
        switch (pick(0, 3))
        {
            case 0:
                one.bot.uses.push_back({recipe.product, 0, static_cast<float>(worth),
                                        static_cast<std::uint32_t>(pick(1, 60)), 1u << pick(0, 2)});
                break;
            case 1:
                one.bot.consumables.push_back({recipe.product, static_cast<std::uint32_t>(pick(1, 5)), 0,
                                               static_cast<float>(worth) / 5.0f,
                                               static_cast<std::uint32_t>(pick(0, 2))});
                break;
            case 2:
                one.world.sell[recipe.product] = worth;
                break;
            default:
                break;
        }
    }
    return one;
}

// What a recipe learned now brings over what it costs, worked out from the rule's text beside the weigher's own code
struct WorthTerms
{
    double net{0.0};
    double copper{0.0};
    bool income{false};
};

WorthTerms WorthTermsOf(Case const& one, RecipeIndex const& index, Weigher const& weigher, Recipe const& recipe,
                        std::uint32_t at, std::set<std::uint32_t> const& bought, bool known = false)
{
    double use = 0.0;
    double units = 0.0;
    double casts = 0.0;
    bool wearable = false;
    std::uint32_t slots = 0;
    std::uint32_t group = 0;
    for (ConsumableWant const& want : one.bot.consumables)
        if (want.item == recipe.product && want.wantedStock > want.held)
        {
            use += static_cast<double>(want.worthCopperEach) * (want.wantedStock - want.held) * one.bot.rates.exchange;
            units += want.wantedStock - want.held;
            group = want.group;
        }
    casts = std::ceil(units / std::max<std::uint32_t>(recipe.productCount, 1));
    for (UseWant const& want : one.bot.uses)
        if (want.item == recipe.product)
        {
            use += static_cast<double>(want.worthCopperEach) * one.bot.rates.exchange *
                   UseWeight(want.level, one.bot.level);
            casts += 1.0;
            wearable = true;
            slots = want.slots;
        }
    double already = 0.0;  // what a recipe it has for the same slot or group brings
    if (!known && (slots || group))
        for (Recipe const& other : index.Recipes())
        {
            bool const has = std::count(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end(), other.spell) > 0;
            bool shares = false;
            for (UseWant const& want : one.bot.uses)
                shares = shares || (want.item == other.product && (want.slots & slots));
            for (ConsumableWant const& want : one.bot.consumables)
                shares = shares || (group && want.item == other.product && want.group == group);
            if (has && shares && other.skill == recipe.skill)
                already = std::max(already, WorthTermsOf(one, index, weigher, other, at, bought, true).net);
        }
    WorthTerms best;
    for (Weigher::Makers const makers : {Weigher::Makers::Known, Weigher::Makers::Learnable})
    {
        if (makers == Weigher::Makers::Learnable && (!wearable || known))
            continue;
        Materials::Bot const bot = weigher.MaterialBot(recipe.skill, at, makers);
        Materials::Pricer const pricer(index, bot);
        double cost = Materials::CastMinutes(static_cast<float>(recipe.castMs)) * one.bot.rates.minuteValue;
        double copper = known ? 0.0 : weigher.LearnDirect(recipe).fee;
        std::set<std::uint32_t> learns;
        bool blocked = false;
        for (ItemCount const& reagent : recipe.reagents)
        {
            Materials::Cost const unit = pricer.UnitCost(reagent.item);
            blocked = blocked || unit.Blocked();
            cost += unit.value * reagent.count;
            for (Recipe const* const part : unit.learns)
                if (!bought.count(part->spell) && learns.insert(part->spell).second)
                    copper += weigher.LearnDirect(*part).fee;
        }
        if (blocked)
            continue;
        double const fees = copper * one.bot.rates.factor;
        double const used = use > 0.0 ? use - cost * casts - already - fees : 0.0;
        if (used > best.net)
            best = {used, copper, false};
        auto const sell = one.world.sell.find(recipe.product);
        double const fetched = sell == one.world.sell.end() ? 0.0 : sell->second * recipe.productCount;
        double const sold = std::max(fetched * one.bot.rates.factor - cost, 0.0) * INCOME_CASTS - fees;
        if (!known && makers == Weigher::Makers::Known && !(used > 0.0) && sold > best.net)
            best = {sold, copper, true};
    }
    return best;
}

int worthBought = 0;    // recipes bought for a use
int incomesBought = 0;  // and for their sale
int worthPoor = 0;      // left for want of gold

// Invariants 36 and 37 on a case, by the rule or by one of its mutants
void CheckWorth(Case const& one, WorthWay way, Tally& tally)
{
    RecipeIndex const index = one.world.Index();
    PathWorld world = WorldOf(index, one.world);
    world.worth = way;
    Weigher const weigher(one.bot, world);
    Path const path = weigher.Weigh();
    if (way == WorthWay::Net)
        CheckEach(path, one.bot, world);
    auto const heldAt = [&one](std::uint16_t skill)
    {
        for (SkillLevel const& level : one.bot.skills)
            if (level.skill == skill)
                return level.value;
        return 0u;
    };
    std::set<std::uint32_t> later;  // bought once the climb is under way
    double left = static_cast<double>(one.bot.money);
    if (path.chosen != NONE)
    {
        bool cast = false;
        double bought = 0.0;
        for (PathStep const& step : path.weighed[path.chosen].steps)
        {
            bool const buys = step.kind == StepKind::Learn || step.kind == StepKind::Rank ||
                              (step.kind == StepKind::Tool && !(step.casts > 0.0));
            cast = cast || !buys;
            bought += buys ? step.copper : 0.0;
            if (buys && cast)
                later.insert(step.id);
        }
        left -= std::max(path.weighed[path.chosen].copper - bought, 0.0);
    }
    std::set<std::uint32_t> others;  // bought for another reason than their worth
    std::set<std::uint32_t> spells;
    std::set<std::uint32_t> products;
    std::set<std::uint32_t> groups;
    std::set<std::uint16_t> sellers;
    std::uint32_t filled = 0;
    for (Purchase const& need : path.needs)
        if (need.cause != NeedCause::Worth)
            others.insert(need.spell);
    for (Purchase const& need : path.needs)
    {
        left -= need.copper;
        Recipe const* const recipe = need.kind == StepKind::Learn ? index.RecipeOf(need.spell) : nullptr;
        if (!recipe)
            continue;
        if (!later.count(need.spell))
            tally.Add(36, need.copper > one.bot.money);
        spells.insert(need.spell);
        products.insert(recipe->product);
        for (UseWant const& want : one.bot.uses)
            filled |= want.item == recipe->product ? want.slots : 0u;
        for (ConsumableWant const& want : one.bot.consumables)
            if (want.item == recipe->product && want.group)
                groups.insert(want.group);
        if (need.cause != NeedCause::Worth)
            continue;
        WorthTerms const terms = WorthTermsOf(one, index, weigher, *recipe, heldAt(recipe->skill), others);
        tally.Add(36, !(terms.net > 0.0) || weigher.LearnDirect(*recipe).skill > heldAt(recipe->skill));
        left -= std::max(terms.copper - need.copper, 0.0);  // its parts' recipes
        if (terms.income)
            tally.Add(36, !sellers.insert(recipe->skill).second);
        if (way == WorthWay::Net)
            ++(terms.income ? incomesBought : worthBought);
    }
    tally.Add(36, std::any_of(path.needs.begin(), path.needs.end(),
                              [](Purchase const& need) { return need.cause == NeedCause::Worth; }) &&
                      left < -1e-6);
    // nothing is left out that the money left would pay for and no need stands in for
    std::uint32_t sample = 0;
    for (Recipe const& recipe : index.Recipes())
    {
        std::uint32_t const at = heldAt(recipe.skill);
        Learning const learning = weigher.LearnDirect(recipe);
        std::uint32_t slots = 0;
        std::uint32_t group = 0;
        for (UseWant const& want : one.bot.uses)
            slots |= want.item == recipe.product ? want.slots : 0u;
        for (ConsumableWant const& want : one.bot.consumables)
            group = want.item == recipe.product && want.group ? want.group : group;
        bool const made =
            std::any_of(index.Recipes().begin(), index.Recipes().end(),
                        [&](Recipe const& other)
                        {
                            return other.product == recipe.product &&
                                   std::count(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end(), other.spell);
                        });
        bool const source = std::all_of(
            recipe.toolCategories.begin(), recipe.toolCategories.end(),
            [&one](std::uint32_t category)
            {
                return std::count(one.bot.categoriesHeld.begin(), one.bot.categoriesHeld.end(), category) ||
                       std::any_of(one.world.tools.begin(), one.world.tools.end(),
                                   [category](ToolSource const& tool) { return tool.category == category; });
            });
        if (!learning.step || !at || learning.skill > at || made || !source || recipe.spell == 4901)
            continue;
        WorthTerms const terms = WorthTermsOf(one, index, weigher, recipe, at, others);
        if (!(terms.net > 1e-6))
            continue;
        if (spells.count(recipe.spell))
        {
            sample = recipe.spell;
            tally.Add(37, false);
            continue;
        }
        bool const taken = products.count(recipe.product) || (slots & filled) || groups.count(group) ||
                           (terms.income && sellers.count(recipe.skill));
        worthPoor += way == WorthWay::Net && !taken && terms.copper > left;
        if (!taken)
            tally.Add(37, terms.copper <= left);
    }
    // learned, it is no need any more
    if (sample && way == WorthWay::Net)
    {
        PathBot knows = one.bot;
        knows.knownRecipes.push_back(sample);
        Path const after = Weigher(knows, world).Weigh();
        tally.Add(37, std::any_of(after.needs.begin(), after.needs.end(),
                                  [sample](Purchase const& need) { return need.spell == sample; }));
    }
}

// ---- WPC7b: quests that teach ----
constexpr std::uint32_t FIRST_QUEST = 6001;
constexpr std::uint32_t NOWHERE_ITEM = 1901;  // nothing gives it
constexpr std::uint8_t HUMAN = 1;

// A case with two to six quests: some of its smith recipes are taught by them alone, their hand-ins are the case's
// materials and products (some at a vendor, some only made, one nowhere), and they wait on each other at random, in
// circles too; some ask for more than the bot has, some are done, in the log, given up or refused
Case WithQuests(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    World& world = one.world;
    PathBot& bot = one.bot;
    bot.side = Recipes::SIDE_ALLIANCE;
    bot.quests.race = HUMAN;
    bot.quests.at = {true, 0, 0.0f, 0.0f};
    std::vector<std::uint32_t> asked = one.bases;
    std::vector<std::uint32_t> taught;
    for (Recipe& recipe : world.recipes)
    {
        if (recipe.spell < 4001 || recipe.spell > 4100)
            continue;
        asked.push_back(recipe.product);
        asked.push_back(recipe.product);
        if (pick(0, 2) == 0)
            world.vendors.push_back({recipe.product, static_cast<std::uint32_t>(100 * pick(1, 20)), 1, 1, 0});
        if (recipe.spell > 4001 && pick(0, 3) == 0)
            recipe.reagents.push_back({static_cast<std::uint32_t>(recipe.product - pick(1, recipe.spell - 4001)), 1});
        if (pick(0, 2) == 0)
            continue;
        recipe.trainers = 0;
        recipe.items.clear();
        recipe.acquire = 0;
        taught.push_back(recipe.spell);
        std::erase(bot.knownRecipes, recipe.spell);
    }
    asked.push_back(NOWHERE_ITEM);
    world.items.push_back(Fact(NOWHERE_ITEM));
    int const quests = pick(2, 6);
    std::uint32_t const value = bot.skills.front().value;
    for (int i = 0; i < quests; ++i)
    {
        Recipes::QuestSource quest;
        quest.quest = FIRST_QUEST + static_cast<std::uint32_t>(i);
        for (int teaches = pick(0, 2); !taught.empty() && teaches > 0; --teaches)
            quest.teaches.push_back({taught[pick(0, static_cast<int>(taught.size()) - 1)], 0, false});
        std::set<std::uint32_t> used;
        for (int asks = pick(0, 3); asks > 0; --asks)
            if (std::uint32_t const item = asked[pick(0, static_cast<int>(asked.size()) - 1)]; used.insert(item).second)
                quest.asks.push_back({item, static_cast<std::uint32_t>(pick(1, 4)), pick(0, 9) == 0});
        std::set<int> before;
        for (int befores = pick(0, 5) - 3; befores > 0; --befores)
            if (int const other = pick(0, quests - 1); other != i && before.insert(other).second)
                quest.before.push_back(static_cast<std::int32_t>(FIRST_QUEST) + other);
        if (pick(0, 3) == 0)
            quest.group = -9;
        else if (pick(0, 5) == 0)
            quest.group = 9;
        quest.races = pick(0, 15) ? 0 : pick(0, 1) ? Recipes::HORDE_RACES : 4u;
        quest.classes = pick(0, 19) ? 0 : 2;
        quest.minLevel = static_cast<std::uint32_t>(pick(0, 9) ? 1 : pick(1, 70));
        quest.skill = pick(0, 1) ? SMITH : 0;
        quest.points = quest.skill ? static_cast<std::uint32_t>(pick(1, 150)) : 0;
        if (pick(0, 24) == 0)
        {
            quest.skill = Id(Skill::Tailoring);
            quest.points = 50;
        }
        world.quests.push_back(quest);
        QuestBill::Work work;
        work.known = pick(0, 29) != 0;
        work.listed = pick(0, 29) == 0;
        work.refused = pick(0, 29) == 0;
        work.minutes = pick(1, 10);
        work.giver = {true, static_cast<std::uint32_t>(pick(0, 4) == 0), 100.0f * pick(0, 60), 0.0f};
        work.ender = {true, work.giver.map, 100.0f * pick(0, 60), 0.0f};
        world.work[quest.quest] = work;
        int const state = pick(0, 19);
        if (state == 0)
            bot.quests.rewarded.push_back(quest.quest);
        else if (state == 1)
            bot.quests.active.push_back(quest.quest);
        else if (state == 2)
            bot.quests.givenUp.push_back(quest.quest);
    }
    bot.skills.front().value = value;
    return one;
}

// WPC7e: a case whose quests are likelier chosen: half of the smith recipes are a tailor's, a second profession the bot
// holds with its own quests; it has the gold and holds some of what the quests ask for, and nothing closes a quest
Case WithHandIns(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    for (Recipe& recipe : one.world.recipes)
        if (recipe.spell >= 4001 && recipe.spell <= 4100 && recipe.spell % 2)
            recipe.skill = TAILOR;
    for (Rung const& rung : Ladder(TAILOR, 3908))
        one.world.rungs.push_back(rung);
    one.bot.skills.push_back({TAILOR, one.bot.skills.front().value, one.bot.skills.front().max});
    one.bot.money = 1000000;
    one.bot.level = 60;
    one.bot.quests.givenUp.clear();
    std::set<std::uint32_t> given;
    for (Recipes::QuestSource& quest : one.world.quests)
    {
        quest.races = quest.classes = quest.skill = quest.points = 0;
        for (Recipes::QuestAsk const& ask : quest.asks)
            if (pick(0, 1) && given.insert(ask.item).second)
                one.bot.held.push_back({ask.item, static_cast<std::uint32_t>(pick(1, 5))});
    }
    return one;
}

// ---- WPC43: specialisations ----
constexpr std::uint32_t ARMORSMITH = 9788;
constexpr std::uint32_t WEAPONSMITH = 9787;
constexpr std::uint32_t HAMMERSMITH = 17040;  // asks for the weaponsmith
constexpr std::uint32_t SPELLFIRE = 26797;
constexpr std::uint32_t MOONCLOTH = 26798;
long specialised = 0;      // paths of the search whose quest teaches a specialisation
long specialisedAway = 0;  // specialisation stretches not worth their bill
long gatedLearned = 0;     // steps of a recipe behind a specialisation the bot has
long questMilestones = 0;  // stretches to a recipe only a quest teaches
long lessonsBought = 0;    // paths that buy the recipe their quest's bill starts with

// A hand-in case with specialisations: up to four quests of their own teach them, some smith and tailor recipes are
// taught only to a specialist, by a trainer or by a recipe item, some give one extra items; the bot may have one
Case WithSpecialisations(Case one, std::mt19937& rng)
{
    auto pick = [&rng](int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); };
    World& world = one.world;
    for (std::uint32_t const spell : {ARMORSMITH, WEAPONSMITH, HAMMERSMITH})
        world.specialisations.push_back(Recipes::SpecialisationOfRules(spell, SMITH));
    for (std::uint32_t const spell : {SPELLFIRE, MOONCLOTH})
        world.specialisations.push_back(Recipes::SpecialisationOfRules(spell, TAILOR));
    if (pick(0, 3) == 0)
        one.bot.knownRecipes.push_back(world.specialisations[pick(0, 4)].spell);
    for (Recipe& recipe : world.recipes)
    {
        if (recipe.spell < 4001 || recipe.spell > 4100)
            continue;
        std::uint32_t const spell =
            recipe.skill == SMITH ? world.specialisations[pick(0, 2)].spell : world.specialisations[pick(3, 4)].spell;
        int const kind = pick(0, 4);
        if (kind <= 1)
        {
            Trainer(recipe, static_cast<std::uint32_t>(pick(1, 170)), static_cast<std::uint32_t>(50 * pick(0, 20)));
            recipe.trainerAbilities = {spell};
            recipe.items.clear();
        }
        else if (kind == 2)
        {
            RecipeSource source{7000 + recipe.spell, 1, static_cast<std::uint32_t>(50 * pick(1, 20))};
            source.goldVendors = 1;
            source.ability = spell;
            recipe.items = {source};
            recipe.trainers = 0;
            recipe.acquire = 0;
        }
        if (kind <= 2 && pick(0, 4))
            std::erase(one.bot.knownRecipes, recipe.spell);
        if (pick(0, 2) == 0)
            world.extras.push_back(
                {recipe.spell, spell, static_cast<float>(pick(1, 20) * 5), static_cast<std::uint32_t>(pick(1, 4))});
        world.sell[recipe.product] += 20 * pick(0, 60);
    }
    for (std::size_t i = 0; i < world.specialisations.size(); ++i)
    {
        if (pick(0, 3) == 0)
            continue;
        Recipes::QuestSource quest;
        quest.quest = FIRST_QUEST + 100 + static_cast<std::uint32_t>(i);
        quest.teaches = {{world.specialisations[i].spell, 0, false}};
        for (int asks = pick(0, 2); asks > 0; --asks)
        {
            Recipe const& asked = world.recipes[pick(0, static_cast<int>(world.recipes.size()) - 1)];
            std::uint32_t const item = pick(0, 1) ? one.bases[asks] : asked.product;
            if (item && (quest.asks.empty() || quest.asks[0].item != item))
                quest.asks.push_back({item, static_cast<std::uint32_t>(pick(1, 4)), false});
        }
        quest.skill = world.specialisations[i].skill;
        quest.points = static_cast<std::uint32_t>(pick(1, 170));
        world.quests.push_back(quest);
        QuestBill::Work work;
        work.known = true;
        work.minutes = pick(1, 10);
        work.giver = work.ender = {true, 0, 100.0f * pick(0, 30), 0.0f};
        world.work[quest.quest] = work;
    }
    return one;
}

// The specialisations a list of quests teaches
std::vector<std::uint32_t> SpecialisationsBy(RecipeIndex const& index, std::vector<std::uint32_t> const& quests)
{
    std::vector<std::uint32_t> taught;
    for (std::uint32_t const quest : quests)
        for (Recipes::QuestTeach const& teach : index.QuestOf(quest)->teaches)
            if (index.SpecialisationOf(teach.spell))
                taught.push_back(teach.spell);
    return taught;
}

void CheckSpecialisedCase(Case const& one, Tally& tally)
{
    RecipeIndex const index = one.world.Index();
    PathWorld const world = WorldOf(index, one.world);
    Weigher const weigher(one.bot, world);
    Path const path = weigher.Weigh();
    CheckEach(path, one.bot, world);
    std::set<std::uint32_t> const known(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end());

    // 29: the rules' own table, not the index's lists
    auto const wrongSet = [&known](std::vector<std::uint32_t> const& taught)
    {
        bool wrong = taught.size() > 1;
        for (std::uint32_t const spell : taught)
        {
            Recipes::SpecialisationRule const& rule = *Recipes::SpecialisationRuleOf(spell);
            wrong = wrong || (rule.parent && !known.count(rule.parent));
            for (Recipes::SpecialisationRule const& other : Recipes::SPECIALISATION_RULES)
                wrong = wrong || (other.set == rule.set && known.count(other.spell));
        }
        return wrong;
    };
    std::vector<std::uint32_t> const taken = SpecialisationsBy(index, path.quest.quests);
    specialised += !taken.empty();
    tally.Add(29, wrongSet(taken));
    for (Stretch const& stretch : path.weighed)
    {
        std::vector<std::uint32_t> taught;
        for (PathStep const& step : stretch.steps)
            if (index.SpecialisationOf(step.id) && step.kind == StepKind::Learn)
                taught.push_back(step.id);
        tally.Add(29, wrongSet(taught));

        // 30: a recipe the bot lacks is learned or cast only by a way whose ability it has
        for (PathStep const& step : stretch.steps)
        {
            if ((step.kind != StepKind::Learn && step.kind != StepKind::Craft) || known.count(step.id))
                continue;
            Recipe const* const recipe = index.RecipeOf(step.id);
            if (!recipe || step.quest)
                continue;
            bool const byQuest =
                std::any_of(stretch.steps.begin(), stretch.steps.end(),
                            [&step](PathStep const& learned) { return learned.quest && learned.id == step.id; });
            bool open = byQuest || recipe->acquire != 0;
            bool gated = false;
            if (recipe->trainers)
            {
                bool const has = std::all_of(recipe->trainerAbilities.begin(), recipe->trainerAbilities.end(),
                                             [&known](std::uint32_t ability) { return known.count(ability) > 0; });
                gated = gated || (has && !recipe->trainerAbilities.empty());
                open = open || has;
            }
            for (RecipeSource const& source : recipe->items)
            {
                bool const has = !source.ability || known.count(source.ability);
                gated = gated || (has && source.ability);
                open = open || has;
            }
            gatedLearned += gated;
            tally.Add(30, !open);
        }

        // 31: a specialisation open to the path is worth more than its bill; 32: so is a recipe only a quest teaches,
        // its whole bill in the stretch
        bool const open = stretch.reason == Reason::Open || stretch.reason == Reason::Chosen;
        if (stretch.milestone == Milestone::Specialisation && (open || stretch.reason == Reason::NotWorthIt))
        {
            PathStep const& step = stretch.steps.back();
            double const over = weigher.SpecialisationBrings(*index.SpecialisationOf(step.id)).Total() -
                                weigher.BillOf(step.quest, stretch.skill).value;
            specialisedAway += !open;
            tally.Add(31,
                      step.id != stretch.milestoneId || (open && !(over > 0.0)) || !NotAbove(stretch.netWorth, over));
        }
        if (stretch.milestone == Milestone::Recipe && Weighable(stretch) &&
            !weigher.LearnDirect(*index.RecipeOf(stretch.milestoneId)).ok)
        {
            ++questMilestones;
            bool paid = false;
            for (PathStep const& step : stretch.steps)
                paid = paid || (step.id == stretch.milestoneId && step.quest &&
                                NotAbove(weigher.BillOf(step.quest, stretch.skill).value, stretch.cost.fees));
            tally.Add(32, !paid);
        }
    }
    {
        // 31, the control: the same world whose specialisations open nothing and give no extra items takes none
        Case empty = one;
        for (Recipes::ExtraItem& extra : empty.world.extras)
            extra.most = 0;
        for (Recipe& recipe : empty.world.recipes)
        {
            for (std::uint32_t& ability : recipe.trainerAbilities)
                ability = 1;
            for (RecipeSource& source : recipe.items)
                source.ability = source.ability ? 1 : 0;
        }
        RecipeIndex const emptyIndex = empty.world.Index();
        PathWorld const emptyWorld = WorldOf(emptyIndex, empty.world);
        tally.Add(31, !SpecialisationsBy(emptyIndex, Weigher(empty.bot, emptyWorld).Weigh().quest.quests).empty());
    }
    // 33: the recipe the chosen quest's bill starts with is bought, at its own fee and by no quest
    if (path.quest.id && path.quest.first == QuestBill::First::Learn)
    {
        Recipe const& recipe = *index.RecipeOf(path.quest.firstId);
        Learning const learning = weigher.LearnDirect(recipe);
        auto const level = std::find_if(one.bot.skills.begin(), one.bot.skills.end(),
                                        [&recipe](SkillLevel const& held) { return held.skill == recipe.skill; });
        bool const able = level != one.bot.skills.end() && level->value >= learning.skill;
        int bought = 0;
        for (Purchase const& need : path.needs)
            bought += need.kind == StepKind::Learn && need.spell == recipe.spell && !need.quest &&
                      need.copper == learning.fee;
        lessonsBought += able;
        tally.Add(33, able ? bought != 1 : bought > 1);
    }
}

// Whether the bot could be offered the quest, by the core's own tests, worked out apart from the bill
bool Offered(Case const& one, Recipes::QuestSource const& quest)
{
    PathBot const& bot = one.bot;
    auto const in = [&quest](std::vector<std::uint32_t> const& list)
    { return std::find(list.begin(), list.end(), quest.quest) != list.end(); };
    QuestBill::Work const& work = one.world.work.at(quest.quest);
    if (in(bot.quests.rewarded) || in(bot.quests.givenUp) || !work.known || work.listed || work.refused)
        return false;
    if (in(bot.quests.active))
        return true;
    if ((quest.races && !(quest.races & 1)) || (quest.classes && !(quest.classes & 1)) || bot.level < quest.minLevel)
        return false;
    return !quest.skill || quest.skill == SMITH;  // the bot holds smithing and mining, no other
}

long oraclePlans = 0;  // plans the exhaustive search below looked at

// The recipes the bot casts: known, or come with the skill it has
std::set<std::uint32_t> Casts(Case const& one, Weigher const& weigher, RecipeIndex const& index)
{
    std::set<std::uint32_t> known(one.bot.knownRecipes.begin(), one.bot.knownRecipes.end());
    for (Recipe const& recipe : index.Recipes())
        for (SkillLevel const& level : one.bot.skills)
            if (Learning const learning = weigher.LearnDirect(recipe); level.skill == recipe.skill && level.value &&
                                                                       learning.ok && !learning.step &&
                                                                       learning.skill <= level.value)
                known.insert(recipe.spell);
    return known;
}

// The cheapest plan of a quest by trying every one: for each item one way (its cheapest source, or a recipe, learned
// from a trainer, by an item or by a quest), for each quest one of its earlier ones; none: no plan. For worlds whose
// bags hold no hand-in
std::optional<double> CheapestPlan(Case const& one, Weigher const& weigher, RecipeIndex const& index,
                                   std::uint32_t target)
{
    std::vector<Recipes::QuestSource> const& quests = index.Quests();
    PathBot const& bot = one.bot;
    auto const has = [](std::vector<std::uint32_t> const& list, std::uint32_t id)
    { return std::find(list.begin(), list.end(), id) != list.end(); };
    Materials::Bot materials = weigher.MaterialBot(SMITH, bot.skills.front().value);
    materials.knownOnly = true;
    std::set<std::uint32_t> const casts = Casts(one, weigher, index);
    materials.known = &casts;
    Materials::Pricer const pricer(index, materials);
    // a recipe learned without a quest: a smith's skill still grows, a miner's counts as it stands
    auto const direct = [&](Recipe const& recipe)
    {
        Learning const learning = weigher.LearnDirect(recipe);
        return learning.ok && (recipe.skill == SMITH || (bot.skills[1].value && learning.skill <= bot.skills[1].value));
    };
    // a choice per quest (which earlier one) and per item asked (0: no quest, else the n-th teaching pair)
    struct ItemWays
    {
        std::uint32_t item{0};
        std::vector<std::pair<Recipe const*, std::uint32_t>> taught;
    };
    std::vector<ItemWays> items;
    for (Recipes::QuestSource const& quest : quests)
        for (Recipes::QuestAsk const& ask : quest.asks)
        {
            if (ask.given || std::any_of(items.begin(), items.end(),
                                         [&ask](ItemWays const& known) { return known.item == ask.item; }))
                continue;
            ItemWays ways{ask.item, {}};
            for (Recipe const& recipe : index.Recipes())
                if (recipe.product == ask.item)
                {
                    if (direct(recipe))
                        ways.taught.emplace_back(&recipe, 0);
                    if (has(bot.knownRecipes, recipe.spell) || one.world.locked.count(recipe.spell))
                        continue;
                    for (Recipes::QuestSource const& teacher : quests)
                        if (teacher.sides && std::any_of(teacher.teaches.begin(), teacher.teaches.end(),
                                                         [&recipe](Recipes::QuestTeach const& teach)
                                                         { return teach.spell == recipe.spell; }))
                            ways.taught.emplace_back(&recipe, teacher.quest);
                }
            items.push_back(std::move(ways));
        }
    std::vector<std::size_t> choice(quests.size() + items.size(), 0);
    auto const options = [&](std::size_t at)
    {
        return at < quests.size() ? std::max<std::size_t>(quests[at].before.size(), 1)
                                  : items[at - quests.size()].taught.size() + 1;
    };
    double const factor = bot.rates.factor;
    double const minute = bot.rates.minuteValue;
    // a unit's materials and casts, and the fees of what is learned for its materials, by recipe
    using Fees = std::map<std::uint32_t, double>;
    std::function<std::optional<double>(Recipe const&, Fees&, int)> const unitOf =
        [&](Recipe const& recipe, Fees& fees, int depth) -> std::optional<double>
    {
        double value = Materials::CastMinutes(static_cast<float>(recipe.castMs)) * minute;
        for (ItemCount const& reagent : recipe.reagents)
        {
            std::optional<double> each;
            if (Materials::Cost const unit = pricer.UnitCost(reagent.item); !unit.Blocked())
                each = unit.value;
            for (std::size_t at = 0; !each && depth && at < index.Recipes().size(); ++at)
                if (Recipe const& maker = index.Recipes()[at]; maker.product == reagent.item)
                    if (Learning const learning = weigher.LearnDirect(maker); direct(maker))
                    {
                        Fees with = fees;
                        each = unitOf(maker, with, depth - 1);
                        with[maker.spell] = learning.fee * factor;
                        if (each)
                            fees = with;
                    }
            if (!each)
                return std::nullopt;
            value += *each * reagent.count;
        }
        return value / recipe.productCount;
    };
    auto const plan = [&]() -> std::optional<double>
    {
        std::vector<std::uint32_t> done;      // each quest once, after everything it waits on
        std::vector<std::uint32_t> visiting;  // a quest met again while it is visited waits on itself
        std::map<std::uint32_t, std::uint32_t> units;
        double value = 0.0;
        std::function<bool(std::uint32_t)> const visit = [&](std::uint32_t id)
        {
            if (has(done, id))
                return true;
            Recipes::QuestSource const* quest = index.QuestOf(id);
            if (has(visiting, id) || !quest || !Offered(one, *quest) || !quest->sides)
                return false;
            if (quest->group > 0 && !has(bot.quests.active, id))
                for (Recipes::QuestSource const& other : quests)
                    if (other.group == quest->group && other.quest != id &&
                        (has(bot.quests.rewarded, other.quest) || has(bot.quests.active, other.quest) ||
                         has(done, other.quest) || has(visiting, other.quest)))
                        return false;
            visiting.push_back(id);
            QuestBill::Work const& work = one.world.work.at(id);
            QuestBill::Spot from = bot.quests.at;
            std::size_t const at = static_cast<std::size_t>(quest - quests.data());
            bool open = has(bot.quests.active, id) || quest->before.empty();
            auto const waits = [&](std::int32_t before)
            {
                std::vector<std::uint32_t> list;
                Recipes::QuestSource const* earlier = index.QuestOf(static_cast<std::uint32_t>(before));
                for (Recipes::QuestSource const& member : quests)
                    if (member.quest != earlier->quest && earlier->group < 0 && member.group == earlier->group &&
                        !has(bot.quests.rewarded, member.quest))
                        list.push_back(member.quest);
                if (!has(bot.quests.rewarded, earlier->quest))
                    list.push_back(earlier->quest);
                return list;
            };
            for (std::int32_t const before : quest->before)
                open = open || waits(before).empty();
            if (!open)
                for (std::uint32_t const earlier : waits(quest->before[choice[at]]))
                {
                    if (!visit(earlier))
                        return false;
                    from = one.world.work.at(earlier).ender;
                }
            for (Recipes::QuestAsk const& ask : quest->asks)
            {
                if (ask.given)
                    continue;
                units[ask.item] += ask.count;
                for (std::size_t i = 0; i < items.size(); ++i)
                    if (std::size_t const way = choice[quests.size() + i];
                        items[i].item == ask.item && way && items[i].taught[way - 1].second)
                        if (!visit(items[i].taught[way - 1].second))
                            return false;
            }
            double minutes = work.minutes + QuestBill::WayMinutes(from, work.ender, bot.rates.runSpeed);
            if (!has(bot.quests.active, id))
                minutes = work.minutes + QuestBill::WayMinutes(from, work.giver, bot.rates.runSpeed) +
                          QuestBill::WayMinutes(work.giver, work.ender, bot.rates.runSpeed);
            value += minutes * minute;
            done.push_back(id);
            return true;
        };
        if (!visit(target))
            return std::nullopt;
        Fees fees;
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            std::uint32_t const count = units[items[i].item];
            if (!count)
                continue;
            if (std::size_t const way = choice[quests.size() + i])
            {
                auto const& [recipe, teacher] = items[i].taught[way - 1];
                std::optional<double> const unit = unitOf(*recipe, fees, QuestBill::MADE_DEPTH);
                if (!unit)
                    return std::nullopt;
                value += *unit * count;
                if (!teacher)
                    fees[recipe->spell] = weigher.LearnDirect(*recipe).fee * factor;
            }
            else if (Materials::Cost const unit = pricer.UnitCost(items[i].item); !unit.Blocked())
                value += unit.value * count;
            else
                return std::nullopt;
        }
        for (auto const& [spell, fee] : fees)
            value += fee;
        return value;
    };
    std::optional<double> best;
    while (true)
    {
        ++oraclePlans;
        if (std::optional<double> const value = plan(); value && (!best || *value < *best))
            best = value;
        std::size_t at = 0;
        while (at < choice.size() && ++choice[at] == options(at))
            choice[at++] = 0;
        if (at == choice.size())
            return best;
    }
}

int oracleOpen = 0;  // plans the exhaustive search found, and those it shows impossible
int oracleClosed = 0;
int oracleQuestWays = 0;  // of the bills, those that learn a hand-in's recipe

long questsChosen = 0;     // paths of the search with a chosen quest
long questsHeld = 0;       // of them, with a hand-in held
long questsContested = 0;  // keeps tried against another quest

// WPC7e: a path's chosen quest against its queue and its materials, each hand-in's held units apart. The queue's casts
// take from the rest of the bags and from what earlier casts made
bool TakesHandIns(Case const& one, Path const& path, QuestBill::Bill const& bill, RecipeIndex const& index)
{
    std::map<std::uint32_t, std::int64_t> free;
    for (ItemCount const& item : one.bot.held)
        free[item.item] += item.count;
    bool wrong = false;
    for (ItemCount const& ask : bill.asks)
    {
        std::int64_t const held = std::min<std::int64_t>(free[ask.item], ask.count);
        free[ask.item] -= held;
        questsHeld += held > 0;
        Material const* const material = MaterialOf(path, ask.item);
        wrong = wrong || (held && (!material || material->used < held || HandInUnits(path, ask.item) < held));
    }
    for (Craft const& craft : path.queue)
    {
        if (craft.source)
            continue;
        Recipe const& recipe = *index.RecipeOf(craft.spell);
        for (ItemCount const& reagent : recipe.reagents)
            wrong = wrong || (free[reagent.item] -= static_cast<std::int64_t>(reagent.count) * craft.casts) < 0;
        free[recipe.product] += static_cast<std::int64_t>(recipe.productCount) * craft.casts;
    }
    return wrong;
}

// WPC7e: what each quest a path learns by is worth, and the one it takes without a kept one, worked out apart
void CheckKept(Case const& one, PathWorld const& world, Path const& path, Tally& tally)
{
    std::map<std::uint32_t, double> worth;
    for (Stretch const& stretch : path.weighed)
        if (stretch.reason == Reason::Open || stretch.reason == Reason::Chosen || stretch.reason == Reason::GoldShort)
            for (PathStep const& step : stretch.steps)
                if (step.quest && stretch.netWorth > 0.0)
                    worth[step.quest] = std::max(worth[step.quest], stretch.netWorth);
    for (auto const& [kept, value] : worth)
    {
        PathBot bot = one.bot;
        bot.keptQuest = kept;
        std::uint32_t const taken = Weigher(bot, world).Weigh().quest.id;
        bool const beaten = path.quest.id && worth[path.quest.id] >= 1.25 * value;
        questsContested += path.quest.id && path.quest.id != kept;
        tally.Add(28, taken != (beaten ? path.quest.id : kept));
    }
}

void CheckQuestCase(Case const& one, Tally& tally, int only)
{
    auto want = [only](int invariant) { return !only || only == invariant; };
    RecipeIndex const index = one.world.Index();
    PathWorld const world = WorldOf(index, one.world);
    Weigher const weigher(one.bot, world);
    Path const path = weigher.Weigh();
    if (!only)
        CheckEach(path, one.bot, world);
    Materials::Bot materials = weigher.MaterialBot(SMITH, one.bot.skills.front().value);
    materials.knownOnly = true;
    Materials::Pricer const pricer(index, materials);

    std::vector<std::uint32_t> open;
    for (Recipes::QuestSource const& quest : index.Quests())
        if (quest.Open())
            open.push_back(quest.quest);
    auto const recipeOf = [&index](std::uint32_t spell) { return index.RecipeOf(spell); };
    // what the bot can get once it knows the bill's recipes too
    auto const blocked = [&](QuestBill::Bill const& bill)
    {
        std::set<std::uint32_t> known = Casts(one, weigher, index);
        known.insert(bill.recipes.begin(), bill.recipes.end());
        Materials::Bot learned = materials;
        learned.known = &known;
        Materials::Pricer const after(index, learned);
        // or make of what the bags hold beside the hand-ins, each unit once
        std::map<std::uint32_t, std::uint64_t> free;
        for (ItemCount const& item : one.bot.held)
            free[item.item] += item.count;
        for (ItemCount const& ask : bill.asks)
            free[ask.item] -= std::min<std::uint64_t>(free[ask.item], ask.count);
        std::function<bool(std::uint32_t, std::uint64_t, int)> const gets =
            [&](std::uint32_t item, std::uint64_t units, int depth)
        {
            if (!after.UnitCost(item).Blocked())
                return true;
            if (free[item] >= units)
            {
                free[item] -= units;
                return true;
            }
            for (Recipe const& recipe : index.Recipes())
            {
                if (!depth || recipe.product != item || !known.count(recipe.spell))
                    continue;
                std::map<std::uint32_t, std::uint64_t> const before = free;
                std::uint64_t const casts = (units + recipe.productCount - 1) / recipe.productCount;
                if (std::all_of(recipe.reagents.begin(), recipe.reagents.end(), [&](ItemCount const& reagent)
                                { return gets(reagent.item, casts * reagent.count, depth - 1); }))
                    return true;
                free = before;
            }
            return false;
        };
        return !std::all_of(bill.lacks.begin(), bill.lacks.end(), [&gets](QuestBill::Lack const& lack)
                            { return gets(lack.item, lack.units, QuestBill::MADE_DEPTH + 1); });
    };
    for (std::uint32_t const quest : open)
    {
        QuestBill::Bill const& bill = weigher.BillOf(quest, SMITH);
        if (!bill.Open())
            continue;
        oracleQuestWays += !bill.recipes.empty();
        if (want(21))
            for (std::uint32_t const id : bill.quests)
                tally.Add(21, !Offered(one, *index.QuestOf(id)));
        if (want(23))
            tally.Add(23, blocked(bill));
        if (want(24))
        {
            // done one by one: one of its earlier quests is done (its whole group too), and the recipes for its
            // hand-ins are learned by then
            std::set<std::uint32_t> done(one.bot.quests.rewarded.begin(), one.bot.quests.rewarded.end());
            bool wrong =
                bill.quests.empty() || bill.quests.back() != quest || bill.quests.size() > QuestBill::MAX_QUESTS;
            std::set<std::uint32_t> seen;
            std::map<std::uint32_t, std::uint32_t> held;
            for (ItemCount const& item : one.bot.held)
                held[item.item] += item.count;
            bool const bagsEmpty = held.empty();
            auto const recipeKnown = [&one](std::uint32_t spell)
            {
                auto const& known = one.bot.knownRecipes;
                return std::find(known.begin(), known.end(), spell) != known.end();
            };
            for (std::uint32_t const id : bill.quests)
            {
                Recipes::QuestSource const& row = *index.QuestOf(id);
                bool opens = row.before.empty() || QuestBill::Has(one.bot.quests.active, id);
                for (std::int32_t const before : row.before)
                {
                    Recipes::QuestSource const& earlier = *index.QuestOf(static_cast<std::uint32_t>(before));
                    bool all = done.count(earlier.quest) > 0;
                    for (Recipes::QuestSource const& member : index.Quests())
                        if (earlier.group < 0 && member.group == earlier.group)
                            all = all && done.count(member.quest);
                    opens = opens || all;
                }
                for (Recipes::QuestAsk const& ask : row.asks)
                    for (QuestBill::Lack const& lack : bill.lacks)
                        if (bagsEmpty && !ask.given && lack.item == ask.item && lack.recipe &&
                            !recipeKnown(lack.recipe) && !weigher.LearnDirect(*recipeOf(lack.recipe)).ok)
                            opens =
                                opens && std::any_of(done.begin(), done.end(),
                                                     [&](std::uint32_t earlier)
                                                     {
                                                         auto const& teaches = index.QuestOf(earlier)->teaches;
                                                         return std::any_of(teaches.begin(), teaches.end(),
                                                                            [&lack](Recipes::QuestTeach const& teach)
                                                                            { return teach.spell == lack.recipe; });
                                                     });
                wrong = wrong || !opens || !seen.insert(id).second;
                done.insert(id);
            }
            tally.Add(24, wrong);
        }
    }
    // a learn step names a quest whose bill is open and a recipe it teaches
    if (want(21))
        for (Stretch const& stretch : path.weighed)
            for (PathStep const& step : stretch.steps)
                if (step.quest)
                    tally.Add(21, !Offered(one, *index.QuestOf(step.quest)) ||
                                      !weigher.BillOf(step.quest, stretch.skill).Open());

    questsChosen += path.quest.id != 0;
    if (want(27))
        tally.Add(27, path.quest.id ? TakesHandIns(one, path, weigher.BillOf(path.quest.id, path.quest.skill), index)
                                    : !path.quest.claimed.empty());
    if (want(28))
        CheckKept(one, world, path, tally);

    if (want(22) && !open.empty())
    {
        // a dearer hand-in: one asked item's price at the vendor, or that of a material, raised
        std::vector<std::uint32_t> vendors;
        for (VendorRow const& vendor : one.world.vendors)
            vendors.push_back(vendor.item);
        std::sort(vendors.begin(), vendors.end());
        vendors.erase(std::unique(vendors.begin(), vendors.end()), vendors.end());
        for (std::uint32_t const item : vendors)
        {
            Case dear = one;
            for (VendorRow& vendor : dear.world.vendors)
                if (vendor.item == item)
                    vendor.buyCopper = vendor.buyCopper * 2 + 10;
            RecipeIndex const dearIndex = dear.world.Index();
            PathWorld const dearWorld = WorldOf(dearIndex, dear.world);
            Weigher const dearWeigher(dear.bot, dearWorld);
            for (std::uint32_t const quest : open)
            {
                QuestBill::Bill const& before = weigher.BillOf(quest, SMITH);
                QuestBill::Bill const& after = dearWeigher.BillOf(quest, SMITH);
                if (before.Open() || after.Open())
                    tally.Add(22, before.Open() != after.Open() || !NotAbove(before.value, after.value));
            }
        }
    }
    if (want(25))
    {
        // without the quests nobody teaches their recipes, and quests closed to every bot leave the path as it is
        Case bare = one;
        bare.world.quests.clear();
        Case closed = one;
        for (Recipes::QuestSource& quest : closed.world.quests)
            quest.minLevel = 255;
        closed.bot.quests.active.clear();
        RecipeIndex const bareIndex = bare.world.Index();
        RecipeIndex const closedIndex = closed.world.Index();
        PathWorld const bareWorld = WorldOf(bareIndex, bare.world);
        PathWorld closedWorld = WorldOf(closedIndex, closed.world);
        Weigher const closedWeigher(closed.bot, closedWorld);
        std::string const before = Describe(Weigher(bare.bot, bareWorld).Weigh());
        bool wrong = Describe(closedWeigher.Weigh()) != before;
        for (Recipe const& recipe : closedIndex.Recipes())
            wrong = wrong || closedWeigher.LearnOf(recipe).ok != closedWeigher.LearnDirect(recipe).ok;
        tally.Add(25, wrong);
    }
    if (want(26))
    {
        Case empty = one;  // the exhaustive search does not share out what is held
        empty.bot.held.clear();
        RecipeIndex const emptyIndex = empty.world.Index();
        PathWorld const emptyWorld = WorldOf(emptyIndex, empty.world);
        Weigher const emptyWeigher(empty.bot, emptyWorld);
        for (std::uint32_t const quest : open)
        {
            QuestBill::Bill const& bill = emptyWeigher.BillOf(quest, SMITH);
            std::optional<double> const cheapest = CheapestPlan(empty, emptyWeigher, emptyIndex, quest);
            ++(cheapest ? oracleOpen : oracleClosed);
            bool const wrong = bill.Open() != cheapest.has_value() || (cheapest && !Near(bill.value, *cheapest));
            tally.Add(26, wrong);
        }
    }
}

char const* const INVARIANT_NAMES[INVARIANTS + 1] = {
    "",
    "1 no stretch taken whose net worth is not above zero",
    "2 a dearer or more dangerous material never raises a stretch's net worth",
    "3 a poorer bot never spends more copper on a stretch than a richer one",
    "4 no grey recipe planned for skill",
    "5 no material without a source",
    "6 no cheaper option at a skill than the chosen one",
    "7 reserved never exceeds held",
    "8 a use is never starved by a skill craft",
    "9 a locked spell is never chosen",
    "10 the same input gives the same path",
    "11 a want is never an item the bot makes or processes itself",
    "12 a craft is planned only with its tools held or got by an earlier step",
    "13 every want and every held reagent of a planned craft is a material the path keeps",
    "14 higher skill-gain or loot rates never make a stretch dearer (WR.28)",
    "15 a craft for sale takes only units held beyond the path's use and the other crafts (WA7b)",
    "16 a use or skill craft is never starved by a craft for sale (WA7b)",
    "17 a craft for sale's proceeds beat its inputs at their cost (WA7b)",
    "18 no unit is claimed twice by the uses, the queue's crafts and the other professions (WPC31)",
    "19 the chosen stretch never loses a unit to another profession (WPC31)",
    "20 the other professions keep at most two stacks of an item (WPC31)",
    "21 a quest the bot does not fit is on no bill (WPC7b)",
    "22 a dearer hand-in never makes a quest cheaper (WPC7b)",
    "23 a quest with a hand-in nobody can get is never chosen (WPC7b)",
    "24 a bill's quests can be done in its order: no circle (WPC7b)",
    "25 without quests every recipe is learned as before (WPC7b)",
    "26 a bill is the cheapest plan, each part once (WPC7b)",
    "27 no craft takes a held hand-in of the chosen quest (WPC7e)",
    "28 the kept quest stays until another is worth a quarter more (WPC7e)",
    "29 never two specialisations that exclude each other, none without its parent (WPC43)",
    "30 no recipe behind a specialisation the bot lacks is planned (WPC43)",
    "31 no specialisation taken that is worth less than its bill (WPC43)",
    "32 a milestone recipe only a quest teaches carries its whole bill (WPC43)",
    "33 the recipe a chosen quest's bill starts with is bought at its own fee (WPC43)",
    "34 no part counted as made unless its recipe is known, learned before it or a need (WPC50)",
    "35 a part's recipe costs a stretch more than nothing and at most its fee (WPC50)",
    "36 no recipe bought now whose fee the bot lacks, none for its own worth that brings no more than it costs (WPC50)",
    "37 a recipe the bot can learn, pay for and gain by is a need until it is known (WPC50)",
};

void Search(std::ostream& file)
{
    std::mt19937 rng(SEED);
    Tally tally;
    for (int i = 0; i < SEARCH_WORLDS; ++i)
        CheckCase(RandomCase(rng), rng, tally);
    // WPC31: as many worlds again with a third line (first aid), each on its own generator
    std::mt19937 othersRng(SEED + 31);
    for (int i = 0; i < SEARCH_WORLDS; ++i)
        CheckCase(WithOthers(RandomCase(othersRng), othersRng), othersRng, tally);
    // the same worlds at our rates (WR29): every invariant but the fourteenth, which compares the two
    std::mt19937 oursRng(SEED);
    Tally ours;
    for (int i = 0; i < SEARCH_WORLDS; ++i)
        CheckCase(AtRates(RandomCase(oursRng), EconomyCases::Ours()), oursRng, ours);
    std::mt19937 oursOthersRng(SEED + 31);
    for (int i = 0; i < SEARCH_WORLDS; ++i)
        CheckCase(AtRates(WithOthers(RandomCase(oursOthersRng), oursOthersRng), EconomyCases::Ours()), oursOthersRng,
                  ours);
    // WPC7b: worlds with quests that teach, for the quests' invariants and for the others
    for (Tally* const counted : {&tally, &ours})
    {
        std::mt19937 questRng(SEED + 7);
        for (int i = 0; i < SEARCH_WORLDS; ++i)
        {
            Case const quests = WithQuests(RandomCase(questRng), questRng);
            Case const one = counted == &ours ? AtRates(quests, EconomyCases::Ours()) : quests;
            CheckQuestCase(one, *counted, 0);
            if (i < QUEST_WORLDS)
                CheckCase(one, questRng, *counted);
        }
    }
    // WPC7e: and worlds whose quests are often chosen, for its two and for the others
    std::mt19937 handInRng(SEED + 27);
    std::mt19937 handInCaseRng(SEED + 28);
    for (int i = 0; i < HAND_IN_WORLDS; ++i)
    {
        Case const one = WithHandIns(WithQuests(RandomCase(handInRng), handInRng), handInRng);
        for (int const invariant : {27, 28})
            CheckQuestCase(one, tally, invariant);
        if (i < QUEST_WORLDS)
            CheckCase(one, handInCaseRng, tally);
    }

    // WPC43: and worlds with specialisations, for its five and for the others
    for (Tally* const counted : {&tally, &ours})
    {
        std::mt19937 specialRng(SEED + 43);
        std::mt19937 specialCaseRng(SEED + 44);
        for (int i = 0; i < SEARCH_WORLDS; ++i)
        {
            Case const made = WithSpecialisations(
                WithHandIns(WithQuests(RandomCase(specialRng), specialRng), specialRng), specialRng);
            Case const one = counted == &ours ? AtRates(made, EconomyCases::Ours()) : made;
            CheckSpecialisedCase(one, *counted);
            if (i < QUEST_WORLDS / 4)
                CheckCase(one, specialCaseRng, *counted);
        }
    }

    // WPC50: and worlds whose parts have recipes to learn, for its two and for the others; then the rule's mutants
    std::array<Tally, 3> mutants{};
    for (Tally* const counted : {&tally, &ours})
    {
        std::mt19937 partsRng(SEED + 50);
        std::mt19937 partsCaseRng(SEED + 51);
        for (int i = 0; i < SEARCH_WORLDS; ++i)
        {
            Case const made = WithParts(RandomCase(partsRng), partsRng);
            Case const one = counted == &ours ? AtRates(made, EconomyCases::Ours()) : made;
            CheckParts(one, PartsWay::Learned, *counted);
            if (i < QUEST_WORLDS)
                CheckCase(one, partsCaseRng, *counted);
            if (counted == &tally)
                for (std::size_t mutant = 0; mutant < mutants.size(); ++mutant)
                    CheckParts(one, static_cast<PartsWay>(mutant + 1), mutants[mutant]);
        }
    }
    std::cout << "parts: " << partsLearned << " stretches learn a part's recipe, " << partsBought
              << " paths buy another profession's; caught: the rank alone " << mutants[0].violations[34]
              << ", the fee left out " << mutants[1].violations[35] << ", the need left out "
              << mutants[2].violations[34] << "\n";
    Check(partsLearned > 100 && partsBought > 20, "WPC50: the search met parts whose recipes are learned");
    Check(mutants[0].violations[34] > 0, "control: every recipe of the rank a maker, a part has no source (caught)");
    Check(mutants[1].violations[35] > 0, "control: the fee left out, a part's recipe costs nothing (caught)");
    Check(mutants[2].violations[34] > 0, "control: the need left out, a part has no source (caught)");

    // WPC50: and worlds whose recipes are worth something at the skill held, half of them with parts to learn
    std::array<Tally, 2> worthMutants{};
    for (Tally* const counted : {&tally, &ours})
    {
        std::mt19937 worthRng(SEED + 52);
        std::mt19937 worthCaseRng(SEED + 53);
        for (int i = 0; i < SEARCH_WORLDS; ++i)
        {
            Case const base = RandomCase(worthRng);
            Case const made = WithWorth(i % 2 ? WithParts(base, worthRng) : base, worthRng);
            Case const one = counted == &ours ? AtRates(made, EconomyCases::Ours()) : made;
            CheckWorth(one, WorthWay::Net, *counted);
            if (i < QUEST_WORLDS)
                CheckCase(one, worthCaseRng, *counted);
            if (counted == &tally)
                for (std::size_t mutant = 0; mutant < worthMutants.size(); ++mutant)
                    CheckWorth(one, static_cast<WorthWay>(mutant + 1), worthMutants[mutant]);
        }
    }
    std::cout << "worth: " << worthBought << " recipes bought for a use, " << incomesBought << " for their sale, "
              << worthPoor << " left for want of gold; caught: the fees left out " << worthMutants[0].violations[36]
              << ", the need left out " << worthMutants[1].violations[37] << "\n";
    Check(worthBought > 100 && incomesBought > 50 && worthPoor > 10,
          "WPC50: the search met recipes bought for a use, for their sale, and some the bot cannot pay");
    Check(worthMutants[0].violations[36] > 0,
          "control: the fees left out, a recipe brings less than it costs (caught)");
    Check(worthMutants[1].violations[37] > 0, "control: the need left out, the wanted recipe is never bought (caught)");

    file << "## 3. The search\n\nSeed " << SEED << ", " << SEARCH_WORLDS << " random worlds (3-6 base materials "
         << "bought, gathered in three zones of random danger or without a source, two smelts, 4-9 recipes with "
         << "trainers, recipe items and duplicates, a rank ladder, random skills, gold, need factor, bags, uses, "
         << "locks, and tools: one sold, one made by a smith recipe, one without a source).\n\n"
         << "The search runs at stock rates and again on the same worlds at our rates ("
         << RatesText(EconomyCases::Ours()) << "); the fourteenth invariant compares the two.\n\n"
         << "| invariant | checks | violations | at our rates: checks | violations |\n|---|---|---|---|---|\n";
    long total = 0;
    for (int invariant = 1; invariant <= INVARIANTS; ++invariant)
    {
        total += tally.runs[invariant];
        file << "| " << INVARIANT_NAMES[invariant] << " | " << tally.runs[invariant] << " | "
             << tally.violations[invariant] << " | " << ours.runs[invariant] << " | " << ours.violations[invariant]
             << " |\n";
        Check(tally.runs[invariant] > 0, std::string("the search checked invariant ") + INVARIANT_NAMES[invariant]);
        Check(tally.violations[invariant] == 0, std::string("no violation of ") + INVARIANT_NAMES[invariant]);
        Check(invariant == 14 || ours.runs[invariant] > 0,
              std::string("the search at our rates checked invariant ") + INVARIANT_NAMES[invariant]);
        Check(ours.violations[invariant] == 0,
              std::string("no violation at our rates of ") + INVARIANT_NAMES[invariant]);
        std::cout << "invariant " << INVARIANT_NAMES[invariant] << ": " << tally.runs[invariant] << " checks, "
                  << tally.violations[invariant] << " violations; at our rates " << ours.runs[invariant] << " checks, "
                  << ours.violations[invariant] << " violations\n";
    }
    file << "\n";
    Check(oracleOpen > 200 && oracleClosed > 200 && oracleQuestWays > 100,
          "WPC7b: the search met bills with and without a plan, and hand-ins whose recipe is learned");
    std::cout << "bills against every plan: " << oracleOpen << " with a plan, " << oracleClosed << " without; "
              << oracleQuestWays << " bills learn a recipe; " << oraclePlans << " plans\n";
    Check(questsChosen > 100 && questsHeld > 20 && questsContested > 0,
          "WPC7e: the search met chosen quests, held hand-ins and a kept quest against another");
    std::cout << "chosen quests: " << questsChosen << " paths, " << questsHeld << " hand-ins held, " << questsContested
              << " keeps against another\n";
    std::cout << "specialisations: taken on " << specialised << " paths, " << specialisedAway << " not worth it, "
              << gatedLearned << " steps behind one held, " << questMilestones << " milestones only a quest teaches, "
              << lessonsBought << " bills' first recipes bought\n";
    Check(specialised > 100 && specialisedAway > 20 && gatedLearned > 10 && questMilestones > 20 && lessonsBought > 2,
          "WPC43: the search met specialisations taken and left, recipes behind one, quest milestones and lessons");
    std::cout << "search: " << SEARCH_WORLDS << " worlds, " << total << " checks\n";
}

// ---- the real fixture: stand-ins for what WR11 fills live, stated in the printed assumptions ----
constexpr double SELL_COPPER_PER_LEVEL_SQUARED = 0.06;  // [E] harness stand-in for the vendor sell price
constexpr float UPGRADE_COPPER_PER_ITEM_LEVEL = 20.0f;  // [E] harness stand-in for travel's worth of an upgrade
constexpr std::uint32_t CONSUMABLE_STOCK = 5;           // [E] harness stand-in for item use's wanted stock
constexpr float CONSUMABLE_SELL_MULTIPLE = 4.0f;        // [E] a consumable used is worth 4x its sell price
constexpr std::uint32_t ITEM_CLASS_CONSUMABLE = 0;
constexpr std::uint32_t ITEM_CLASS_WEAPON = 2;
constexpr std::uint32_t ITEM_CLASS_ARMOR = 4;
constexpr std::uint32_t MIDDLE_LEVEL = 60;       // trains every rank to 300
constexpr std::uint32_t MIDDLE_RATE_LEVEL = 30;  // the rates of a level-30 bot
constexpr std::uint32_t PATH_TOP = 300;
constexpr float KILL_MINUTES = 1.0f;        // [E] a creature killed for its skin
constexpr float FISH_CAST_MINUTES = 0.25f;  // [E] one cast and its catch
constexpr float POOR_SHARE = 3.0f;          // money at a third of the reserve (GoalModel NEED_BROKE..NEED_AT_RESERVE)
constexpr std::uint64_t POOR_COPPER_PER_LEVEL = 100;
constexpr std::uint64_t FLUSH_COPPER_PER_LEVEL = 10000;

double SellStandIn(ItemFact const* fact)
{
    if (!fact)
        return 0.0;
    double const level = fact->itemLevel;
    return std::floor(level * level * SELL_COPPER_PER_LEVEL_SQUARED * std::max<std::uint32_t>(fact->quality, 1));
}

Materials::Rates RatesOf(std::uint32_t level, float share)
{
    using namespace Planner::Goals;
    std::uint32_t const band = WorldTravel::LevelBand(level);
    Materials::Rates rates;
    rates.exchange =
        BAND_XP_PER_MINUTE[band] / static_cast<float>(WorldTravel::DEFAULT_SLOT_BANDS[band].EarnCopperPerMinute);
    rates.factor = rates.exchange * share;
    rates.minuteValue = BAND_XP_PER_MINUTE[band];
    return rates;
}

std::string NameOf(RecipeIndex const& index, std::uint32_t spell)
{
    for (Recipe const& recipe : index.Recipes())
        if (recipe.spell == spell)
            return recipe.name;
    for (Rung const& rung : index.Rungs())
        if (rung.spell == spell)
            return rung.name;
    return "?";
}

std::string ProfessionName(std::uint16_t skill)
{
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        if (Id(info.Which) == skill)
            return std::string(info.Name);
    return std::to_string(skill);
}

std::string Copper(double value, Materials::Rates const& rates)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(0) << (rates.exchange > 0.0f ? value / rates.exchange : 0.0) << " c";
    return out.str();
}

std::string Fixed(double value, int digits = 1)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

// The sources of a stretch's materials (bought, gathered, made, processed, loot) by its craft steps' reagents
std::string Mix(RecipeIndex const& index, Weigher const& weigher, std::uint16_t skill, PathStep const& step,
                std::set<std::uint32_t> const& loot)
{
    if (step.kind != StepKind::Craft)
        return "-";
    std::map<std::string, int> kinds;
    Materials::Bot const materials = weigher.MaterialBot(skill, step.from, Weigher::Makers::Learnable);
    Materials::Pricer const pricer(index, materials);
    for (Recipe const& recipe : index.Recipes())
        if (recipe.spell == step.id && recipe.skill == skill)
            for (ItemCount const& reagent : recipe.reagents)
                ++kinds[loot.count(reagent.item) ? "loot" : Materials::KindWord(pricer.UnitCost(reagent.item).kind)];
    std::string mix;
    for (auto const& [kind, count] : kinds)
        mix += (mix.empty() ? "" : ", ") + kind + (count > 1 ? " x" + std::to_string(count) : "");
    return mix.empty() ? "none" : mix;
}

void AllTools(RecipeIndex const& index, PathBot& bot)
{
    std::set<std::uint32_t> tools;
    std::set<std::uint32_t> categories;
    for (Recipe const& recipe : index.Recipes())
    {
        tools.insert(recipe.tools.begin(), recipe.tools.end());
        categories.insert(recipe.toolCategories.begin(), recipe.toolCategories.end());
    }
    bot.toolsHeld.assign(tools.begin(), tools.end());
    bot.categoriesHeld.assign(categories.begin(), categories.end());
}

// The cheapest path from 1 to 300 of every profession for a middle bot
void Paths(std::ostream& file, RecipeIndex const& index, World const& facts, std::string const& title,
           std::set<std::uint32_t> const& loot)
{
    Materials::Rates const rates = RatesOf(MIDDLE_RATE_LEVEL, Planner::Goals::NEED_AT_RESERVE);
    file << "### " << title << "\n\n";
    int open = 0;
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
    {
        std::uint16_t const skill = Id(info.Which);
        PathBot bot;
        bot.level = MIDDLE_LEVEL;
        bot.cls = ProfessionRules::WARRIOR;
        bot.money = FLUSH_COPPER_PER_LEVEL * MIDDLE_LEVEL * 100;
        bot.rates = rates;
        bot.skills = {{skill, 1, 75}};
        for (ProfessionRules::Craft const& craft : ProfessionRules::CRAFTS)
            if (craft.Which == info.Which && craft.Gatherer != Skill::None)
                bot.skills.push_back({Id(craft.Gatherer), PATH_TOP, PATH_TOP});
        AllTools(index, bot);
        PathWorld const world = WorldOf(index, facts);
        Weigher const weigher(bot, world);
        Stretch const climb = weigher.Climb(skill, 1, PATH_TOP);
        file << "#### " << info.Name << ": " << ReasonWord(climb.reason);
        if (climb.reason != Reason::Open)
            file << " at " << climb.blockedAt;
        file << "; " << Copper(climb.cost.Total(), rates) << " in all (materials "
             << Copper(climb.cost.materials, rates) << ", time " << Copper(climb.cost.time, rates) << ", fees "
             << Copper(climb.cost.fees, rates) << "), " << Fixed(climb.copper, 0) << " c paid, " << Fixed(climb.minutes)
             << " min\n\n"
             << "| skill | step | casts | materials from | copper paid | minutes |\n|---|---|---|---|---|---|\n";
        for (PathStep const& step : climb.steps)
        {
            std::string what;
            switch (step.kind)
            {
                case StepKind::Rank:
                    what = "rank: " + NameOf(index, step.id) + " (" + std::to_string(step.id) + ")";
                    break;
                case StepKind::Learn:
                    what = "learn: " + NameOf(index, step.id) + " (" + std::to_string(step.id) + ")";
                    break;
                case StepKind::Gather:
                    what = "gather node " + std::to_string(step.id) + " in zone " + std::to_string(step.zone);
                    break;
                case StepKind::Skin:
                    what = "skin level-" + std::to_string(step.id) + " creatures";
                    break;
                case StepKind::Fish:
                    what = "fish";
                    break;
                default:
                    what = NameOf(index, step.id) + " (" + std::to_string(step.id) + ")";
            }
            file << "| " << step.from << (step.to > step.from ? "-" + std::to_string(step.to) : "") << " | " << what
                 << " | " << Fixed(step.casts) << " | " << Mix(index, weigher, skill, step, loot) << " | "
                 << Fixed(step.copper, 0) << " | " << Fixed(step.minutes) << " |\n";
        }
        file << "\n";
        open += climb.reason == Reason::Open;
    }
    std::cout << title << ": " << open << " of " << ProfessionRules::PROFESSION_COUNT << " professions reach 300\n";
}

constexpr std::uint32_t HELD_RECIPE_ITEM = 6053;  // Recipe: Holy Protection Potion (alchemy, spell 7255)

struct Sample
{
    std::string name;
    std::uint8_t cls;
    std::uint32_t level;
    std::vector<SkillLevel> skills;
    std::vector<std::uint32_t> zones;  // where it plays and has played: materials are gathered only there (WR11)
    std::vector<std::uint32_t> recipeItems{};  // recipe items in its bags that it has not learned
};

// Stand-ins for item use's demand answer and travel's worth: the consumables the bot's crafts make for its level band
// and one upgrade per equipment slot within its look-ahead
void Wants(RecipeIndex const& index, PathBot& bot)
{
    std::uint32_t const soon = ProfessionRules::SoonLevels(bot.level);
    std::map<std::uint32_t, ItemFact const*> slots;
    std::set<std::uint32_t> seen;
    for (Recipe const& recipe : index.Recipes())
    {
        bool mine = false;
        for (SkillLevel const& skill : bot.skills)
            mine = mine || skill.skill == recipe.skill;
        ItemFact const* fact = recipe.product ? index.Item(recipe.product) : nullptr;
        if (!mine || !fact || !seen.insert(fact->id).second)
            continue;
        bool const forClass = !fact->allowableClass || (fact->allowableClass & ProfessionRules::ClassBit(bot.cls));
        if (fact->itemClass == ITEM_CLASS_CONSUMABLE && fact->requiredLevel <= bot.level + soon &&
            fact->requiredLevel + soon >= bot.level)
            bot.consumables.push_back(
                {fact->id, CONSUMABLE_STOCK, 0, static_cast<float>(SellStandIn(fact)) * CONSUMABLE_SELL_MULTIPLE});
        if ((fact->itemClass == ITEM_CLASS_WEAPON || fact->itemClass == ITEM_CLASS_ARMOR) && forClass &&
            fact->requiredLevel > bot.level && fact->requiredLevel <= bot.level + soon)
        {
            ItemFact const*& best = slots[fact->inventoryType];
            if (!best || fact->itemLevel > best->itemLevel)
                best = fact;
        }
    }
    for (auto const& [slot, fact] : slots)
        bot.uses.push_back({fact->id, 0, fact->itemLevel * UPGRADE_COPPER_PER_ITEM_LEVEL, fact->requiredLevel});
}

void Decisions(std::ostream& file, RecipeIndex const& index, World const& facts)
{
    std::vector<Sample> const samples = {
        {"level-8 warrior, mining and blacksmithing",
         ProfessionRules::WARRIOR,
         8,
         {{MINER, 40, 75}, {SMITH, 25, 75}},
         {12, 40}},
        {"level-8 warrior, blacksmithing without its gatherer yet",
         ProfessionRules::WARRIOR,
         8,
         {{SMITH, 15, 75}},
         {12, 40}},
        {"level-20 rogue, herbalism and alchemy",
         ProfessionRules::ROGUE,
         20,
         {{Id(Skill::Herbalism), 90, 150}, {Id(Skill::Alchemy), 70, 150}},
         {12, 40, 38, 44, 10, 11}},
        {"level-20 rogue, herbalism only (a gatherer)",
         ProfessionRules::ROGUE,
         20,
         {{Id(Skill::Herbalism), 70, 150}},
         {12, 40, 38, 44, 10, 11}},
        {"level-20 rogue, herbalism and alchemy, holding Recipe: Holy Protection Potion",
         ProfessionRules::ROGUE,
         20,
         {{Id(Skill::Herbalism), 90, 150}, {Id(Skill::Alchemy), 70, 150}},
         {12, 40, 38, 44, 10, 11},
         {HELD_RECIPE_ITEM}},
        {"level-35 mage, tailoring and enchanting",
         ProfessionRules::MAGE,
         35,
         {{Id(Skill::Tailoring), 150, 225}, {Id(Skill::Enchanting), 140, 225}},
         {33, 405, 45}},
        {"level-50 paladin, mining and jewelcrafting",
         ProfessionRules::PALADIN,
         50,
         {{MINER, 230, 300}, {Id(Skill::Jewelcrafting), 210, 300}},
         {33, 45, 47, 440, 51, 361, 28, 490}},
    };
    struct Variant
    {
        char const* name;
        float share;
        std::uint64_t copperPerLevel;
        bool danger;
    };
    Variant const variants[] = {{"poor", POOR_SHARE, POOR_COPPER_PER_LEVEL, false},
                                {"flush", Planner::Goals::NEED_FLUSH, FLUSH_COPPER_PER_LEVEL, false},
                                {"poor, dangerous zones", POOR_SHARE, POOR_COPPER_PER_LEVEL, true}};
    PathWorld const world = WorldOf(index, facts);
    int chosen = 0;
    int blocks = 0;
    bool heldCounted = false;
    file << "## 1. Decisions for the sample bots\n\nOne block per bot, one line per stretch weighed. Brings (the four "
            "questions of WR.5): use = what it could then make and would use soon, held = recipes it holds and could "
            "then learn, access = nodes or creatures in its zones that become usable (at what they fetch), income = "
            "what it could sell over the materials. All in neutral copper (value / exchange), weighted by nearness. "
            "Costs: materials (with their sources), time (casts, gathering, walking), fees (recipes by their share "
            "of the points they serve, ranks in full).\n\n";
    for (Sample const& sample : samples)
        for (Variant const& variant : variants)
        {
            if (variant.danger && (sample.level != 20 || !sample.recipeItems.empty()))
                continue;
            PathBot bot;
            bot.level = sample.level;
            bot.cls = sample.cls;
            bot.money = variant.copperPerLevel * sample.level;
            bot.rates = RatesOf(sample.level, variant.share);
            bot.skills = sample.skills;
            bot.zones = sample.zones;
            bot.recipeItems = sample.recipeItems;
            for (std::uint32_t const zone : sample.zones)
                bot.risks[zone] =
                    variant.danger ? Materials::PlaceRisk{3.0f, 0.3f, 0.0f, 0.0f} : Materials::PlaceRisk{};
            AllTools(index, bot);
            Wants(index, bot);
            Weigher const weigher(bot, world);
            Path const path = weigher.Weigh();
            CheckEach(path, bot, world);
            Materials::Rates const& rates = bot.rates;
            file << "### " << sample.name << " (" << variant.name << ": " << bot.money << " c, need factor "
                 << Fixed(rates.factor / rates.exchange, 2) << " x exchange, a minute "
                 << Copper(rates.minuteValue, rates) << "; " << bot.consumables.size() << " consumables and "
                 << bot.uses.size() << " upgrades wanted)\n\n";
            for (Stretch const& stretch : path.weighed)
            {
                heldCounted = heldCounted || stretch.brings.recipesHeld > 0.0;
                std::map<std::string, int> sources;
                for (PathStep const& step : stretch.steps)
                    if (step.kind == StepKind::Craft)
                        ++sources[Mix(index, weigher, stretch.skill, step, {})];
                std::string mix;
                for (auto const& [kind, count] : sources)
                    mix += (mix.empty() ? "" : "; ") + kind;
                file << "- " << ProfessionName(stretch.skill) << " " << stretch.from << "->" << stretch.to << " "
                     << MilestoneWord(stretch.milestone) << " " << stretch.milestoneId << " ("
                     << (stretch.milestone == Milestone::Node || stretch.milestone == Milestone::Skinnable
                             ? std::string("node")
                             : NameOf(index, stretch.milestoneId))
                     << "), near " << Fixed(stretch.nearness, 2) << " | use " << Copper(stretch.brings.useSoon, rates)
                     << ", held " << Copper(stretch.brings.recipesHeld, rates) << ", access "
                     << Copper(stretch.brings.access, rates) << ", income " << Copper(stretch.brings.income, rates)
                     << " | materials " << Copper(stretch.cost.materials, rates) << " (" << (mix.empty() ? "-" : mix)
                     << "), time " << Copper(stretch.cost.time, rates) << ", fees " << Copper(stretch.cost.fees, rates)
                     << " | net " << Copper(stretch.netWorth, rates) << ", per minute "
                     << Copper(stretch.perMinute, rates) << " over " << Fixed(stretch.minutes) << " min, "
                     << Fixed(stretch.copper, 0) << " c paid | " << ReasonWord(stretch.reason);
                if (stretch.reason == Reason::NoSource || stretch.reason == Reason::Locked ||
                    stretch.reason == Reason::Level)
                    file << " at " << stretch.blockedAt;
                file << "\n";
            }
            file << "- choice: ";
            if (path.chosen == NONE)
                file << "none (" << ReasonWord(path.reason) << ")\n";
            else
            {
                Stretch const& taken = path.weighed[path.chosen];
                ++chosen;
                file << ProfessionName(taken.skill) << " " << taken.from << "->" << taken.to << "; needs";
                for (Purchase const& need : path.needs)
                    file << " " << NameOf(index, need.spell) << " (" << need.copper << " c)";
                file << "; wants";
                for (Want const& want : path.wants)
                {
                    ItemFact const* fact = index.Item(want.item);
                    file << " " << want.count << "x " << (fact ? fact->name : std::to_string(want.item));
                }
                file << "; queue";
                for (Craft const& craft : path.queue)
                    file << " " << craft.casts << "x " << NameOf(index, craft.spell)
                         << (craft.forSkill ? "" : " (use)");
                file << "\n";
            }
            blocks += path.weighed.empty() ? 0 : 1;
            file << "\n";
        }
    std::cout << "sample decisions: " << chosen << " bots take a stretch, " << blocks << " weighed at least one\n";
    Check(blocks > 0, "the sample bots weighed stretches");
    Check(heldCounted, "a sample bot's held recipe counts in what a stretch brings (WR.5's second question)");
}

void Assumptions(std::ostream& file, Recipes::ServerRates const& server)
{
    Materials::Rates const rates = RatesOf(MIDDLE_RATE_LEVEL, Planner::Goals::NEED_AT_RESERVE);
    file << "## 4. Assumptions\n\n"
         << "- The server's rates (WR29) of the decisions and paths: " << RatesText(server)
         << " (chances in per mille: orange/yellow/green/grey; a skill-up gives the gain step's points, at most to the "
            "cap, and the chance is taken at each skill the climb passes through).\n"
         << "- A recipe item's skill is not in the dump: it is taken as its yellow less " << ITEM_RECIPE_YELLOW_GAP
         << " [E]; a trainer recipe is learnable at the trainer's skill.\n"
         << "- Nearness: full to the profession's reference (what the zones it plays in and its level's products ask, "
            "else the skill it holds), nothing "
         << NEARNESS_SPAN
         << " points above [E]; a use counts less the further its level lies in the look-ahead (SoonLevels).\n"
         << "- Income counts " << INCOME_CASTS << " casts of a product sold, access " << ACCESS_GATHERS
         << " nodes or skins of a newly usable kind [E]; at most " << MAX_STRETCHES << " stretches per profession.\n"
         << "- Harness stand-ins (WR11 fills these live): sell price = item level squared x "
         << SELL_COPPER_PER_LEVEL_SQUARED << " x quality copper; an upgrade is worth item level x "
         << UPGRADE_COPPER_PER_ITEM_LEVEL << " c; item use wants " << CONSUMABLE_STOCK
         << " of each consumable the bot's crafts make for its band, each worth " << CONSUMABLE_SELL_MULTIPLE
         << "x its sell price; every tool held; a skin takes " << KILL_MINUTES << " min, a fishing cast "
         << FISH_CAST_MINUTES << " min, in any zone.\n"
         << "- The paths' middle bot: level " << MIDDLE_LEVEL << " (trains every rank), the rates of level "
         << MIDDLE_RATE_LEVEL << ": exchange " << Fixed(rates.exchange, 3) << " value per copper, need factor 1.0 x "
         << "exchange (money at its reserve), a minute worth " << Copper(rates.minuteValue, rates)
         << "; every zone open and safe; the paired gatherer at 300 (mining for blacksmithing, engineering and "
            "jewelcrafting, herbalism for alchemy and inscription, skinning for leatherworking); products counted "
            "at nothing (a guide's view: what the climb costs). The loot table prices every material without a "
            "source (cloth, leather, meat, dust: the dropped kind, WR20) at its stand-in sell price as if looted.\n"
         << "- Sample bots: rates of their level's band; poor = need factor " << POOR_SHARE << " x exchange and "
         << POOR_COPPER_PER_LEVEL << " c per level, flush = " << Planner::Goals::NEED_FLUSH << " x exchange and "
         << FLUSH_COPPER_PER_LEVEL << " c per level; dangerous zones 3 levels above with 30 % elites.\n\n";
}

// WPC29f: a crafter far behind its reference (skill 1 at level 20 and 40) on the dumped recipes. Its low recipes bring
// nothing at its level, so the path weighs no stretch worth it and queues no craft of the line (control, WPC29e live).
// With the climb (every plan's since economy EC17) the path climbs it (anypath's rule for that profession alone): a
// queue of the line's crafts from the materials it carries, which its town run reads (economy EC42: no session crafts,
// the verdict stays nothing_possible). A poor bot's chosen climb is one it can pay (the path's gold rule)
void CheckSessionClimb(RecipeIndex const& index, World const& facts)
{
    PathWorld world = WorldOf(index, facts);
    world.itemLevel = [&index](std::uint32_t item)
    {
        ItemFact const* fact = index.Item(item);
        return fact ? fact->requiredLevel : 0u;
    };
    for (Skill const which : {Skill::Tailoring, Skill::Leatherworking, Skill::Alchemy})
        for (std::uint32_t const level : {20u, 40u})
            for (std::uint64_t const money : {std::uint64_t{0}, std::uint64_t{2000} * level})
            {
                std::uint16_t const skill = Id(which);
                PathBot bot;
                bot.level = level;
                bot.cls = ProfessionRules::MAGE;
                bot.money = money;
                bot.rates = RatesOf(level, Planner::Goals::NEED_AT_RESERVE);
                bot.skills = {{skill, 1, 75}};
                Planner::Snapshot snapshot;
                snapshot.level = level;
                snapshot.skills = {{skill, 1, 75}};
                std::map<std::uint32_t, std::uint32_t> bags;
                for (Recipe const& recipe : index.Recipes())
                    if (recipe.skill == skill && recipe.minRank <= 1 &&
                        (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_LEARN ||
                         (recipe.acquire == Recipes::ACQUIRE_ON_SKILL_VALUE && !recipe.trainers &&
                          recipe.items.empty())))
                    {
                        snapshot.knownRecipes.push_back(recipe.spell);
                        for (ItemCount const& reagent : recipe.reagents)
                            bags[reagent.item] = std::max(bags[reagent.item], reagent.count * 10);
                    }
                std::sort(snapshot.knownRecipes.begin(), snapshot.knownRecipes.end());
                bot.knownRecipes = snapshot.knownRecipes;
                for (auto const& [item, count] : bags)
                {
                    bot.held.push_back({item, count});
                    snapshot.materials.push_back({item, count, 0});
                }
                std::vector<SessionRules::SkillState> const states = SkillPathBridge::FillReferences(bot, world, 0);
                auto const decide = [&](bool due, Path& path)
                {
                    PathBot climber = bot;
                    if (due)
                        climber.climbs = SkillPathBridge::LagClimbs(states);
                    path = Weighed(climber, world);
                    SessionRules::SessionInput in;
                    in.level = level;
                    in.ordersSinceSession = 9;
                    in.skills = states;
                    return SessionRules::Decide(in);
                };
                // The line's craft without a station the path queues (a recipe of the skill the bot knows)
                auto const queued = [&](Path const& path)
                {
                    return std::any_of(path.queue.begin(), path.queue.end(),
                                       [&](SkillPath::Craft const& craft)
                                       {
                                           Recipe const* recipe = craft.source ? nullptr : index.RecipeOf(craft.spell);
                                           return recipe && !recipe->focus && recipe->skill == skill;
                                       });
                };
                Path before;
                Path after;
                SessionRules::SessionVerdict const control = decide(false, before);
                SessionRules::SessionVerdict const verdict = decide(true, after);
                std::uint32_t const reference = states.empty() ? 0 : states.front().reference;
                std::string const name = std::string(which == Skill::Tailoring        ? "tailor"
                                                     : which == Skill::Leatherworking ? "leatherworker"
                                                                                      : "alchemist") +
                                         " at 1, level " + std::to_string(level) + ", " + std::to_string(money) + " c";
                std::cout << "  WPC29f: " << name << ": reference " << reference << ", without the climb "
                          << SessionRules::ReasonWord(control.reason) << " (" << ReasonWord(before.reason)
                          << "), with it " << SessionRules::ReasonWord(verdict.reason) << " ("
                          << ReasonWord(after.reason) << ", queue " << after.queue.size() << ")\n";
                Check(reference > 1 && control.reason == SessionRules::Reason::NothingPossible && !queued(before),
                      "WPC29f control: " + name + " lags and queues no craft of the line without the climb");
                // a poor bot whose climb buys what it does not carry (an alchemist's vials) is refused it: gold_short
                Check((verdict.reason == SessionRules::Reason::NothingPossible && queued(after)) ||
                          (!money && after.reason == Reason::GoldShort),
                      "WPC29f: " + name + " queues the line's crafts with the climb, and no session (EC42)");
                Check(after.chosen == NONE || after.weighed[after.chosen].copper <= static_cast<double>(money),
                      "WPC29f: " + name + "'s chosen climb is one it can pay");
            }
}

// The fixture's decisions and paths; at the given rates when set (their skill-gain step and chances: the yields stay
// those the fixture was dumped at)
// WPC7b: a bill's bounds, and what the quest index says of a quest
// WPC7e (WPC.42): the chosen quest's hand-ins are the first claim. A smith at 50 casts bracers (two bars) and a chain
// (one pair of bracers) for skill until 62; the climb to the plate at 70 needs the belt, which only quest 6001 teaches,
// for four bracers. A tailor's quest 6002 asks for thread and teaches what its climb to the robe needs. (a) nothing
// held: the bars for four bracers are wanted. (b) bars for them: four bracers cast first, not for skill. (c) four
// bracers held: ready, no cast takes one. (d) two of them in the bank: held, not made again, not ready. (e) a worn pair
// is in neither list, so it is made. (f) a hand-in with no known recipe is wanted itself. (g) no quest, no claim. (h)
// what the claim is to other quests. (i) the kept quest
void CheckQuestHandIns()
{
    constexpr std::uint32_t CHAIN = 9993;
    constexpr std::uint32_t PLATE = 9994;
    constexpr std::uint32_t ROBE = 9995;
    constexpr std::uint32_t R_CHAIN = 9003;
    constexpr std::uint32_t R_PLATE = 9004;
    constexpr std::uint32_t R_ROBE = 9005;
    constexpr std::uint32_t SECOND_QUEST = FIRST_QUEST + 1;
    World world = HandWorld();
    world.recipes = {MakeRecipe(SMITH, R_BRACERS, BRACERS, {{BAR, 2}}, 55, 62, 2000),
                     MakeRecipe(SMITH, R_CHAIN, CHAIN, {{BRACERS, 1}}, 55, 62, 2000),
                     MakeRecipe(SMITH, R_BELT, BELT, {{THREAD, 1}}, 90, 130, 2000),
                     MakeRecipe(TAILOR, R_HELM, HELM, {{THREAD, 1}}, 90, 130, 2000),
                     MakeRecipe(SMITH, R_PLATE, PLATE, {{THREAD, 1}}, 90, 130, 2000),
                     MakeRecipe(TAILOR, R_ROBE, ROBE, {{THREAD, 1}}, 90, 130, 2000)};
    for (std::uint32_t const item : {CHAIN, PLATE, ROBE})
        world.items.push_back(Fact(item));
    world.recipes[2].acquire = world.recipes[3].acquire = 0;
    world.recipes[4].minRank = world.recipes[5].minRank = 70;
    world.nodes.clear();
    world.vendors = {{THREAD, 50, 1, 1, 0}, {BAR, 20, 1, 1, 0}};
    auto const quest = [&world](std::uint32_t id, std::uint32_t recipe, ItemCount ask)
    {
        Recipes::QuestSource source;
        source.quest = id;
        source.teaches = {{recipe, 0, false}};
        source.asks = {{ask.item, ask.count, false}};
        world.quests.push_back(source);
        QuestBill::Work work;
        work.known = true;
        work.minutes = 1.0;
        work.giver = work.ender = {true, 0, 0.0f, 0.0f};
        world.work[id] = work;
    };
    quest(FIRST_QUEST, R_BELT, {BRACERS, 4});
    PathBot bot = HandBot();
    bot.quests.at = {true, 0, 0.0f, 0.0f};
    bot.skills = {{SMITH, 50, 75}};
    bot.knownRecipes = {R_BRACERS, R_CHAIN};
    bot.uses = {{PLATE, 0, 60000.0f, 20}};
    auto const pathOf = [&](PathBot const& who)
    {
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        return Weigher(who, paths).Weigh();
    };
    auto const wantOf = [](Path const& path, std::uint32_t item)
    {
        for (Want const& want : path.wants)
            if (want.item == item)
                return want.count;
        return 0u;
    };
    auto const takenOf = [](Path const& path, std::uint32_t spell, bool forSkill)
    {
        std::uint32_t casts = 0;
        for (Craft const& craft : path.queue)
            casts += craft.spell == spell && craft.forSkill == forSkill ? craft.casts : 0;
        return casts;
    };

    Path const nothing = pathOf(bot);
    std::cout << "hand-ins (WPC7e): " << Describe(nothing) << '\n';
    Material const* const bars = MaterialOf(nothing, BAR);
    Check(nothing.quest.id == FIRST_QUEST && nothing.quest.first == QuestBill::First::Get &&
              nothing.quest.firstId == BRACERS && !nothing.quest.ready && nothing.quest.lacking.size() == 1 &&
              nothing.quest.lacking[0].units == 4,
          "hand-ins (a): the chosen stretch's quest, its first step to get the four bracers it lacks");
    Check(HandInUnits(nothing, BAR) == 8 && wantOf(nothing, BAR) >= 8 && bars && bars->wanted >= 8 && bars->source &&
              nothing.queue.empty(),
          "hand-ins (a): the eight bars for them are wanted, with their source");

    PathBot withBars = bot;
    withBars.held = {{BAR, 9}};
    Path const making = pathOf(withBars);
    Check(!making.queue.empty() && making.queue[0].spell == R_BRACERS && making.queue[0].casts == 4 &&
              !making.queue[0].forSkill && making.useWorth > 0.0,
          "hand-ins (b): the four bracers are made before any skill craft, and the craft stop has a worth");
    PathBot halfBars = bot;
    halfBars.held = {{BAR, 3}};
    Path const half = pathOf(halfBars);
    Check(takenOf(half, R_BRACERS, false) == 1 && HandInUnits(half, BAR) == 8 && !takenOf(half, R_BRACERS, true),
          "hand-ins (b): bars for one: it is made, the odd bar kept, the other five wanted");

    // bars nothing sells, gives or makes: what the bags hold of them is their source, at no cost, each unit once
    {
        World const sold = world;
        std::erase_if(world.vendors, [](VendorRow const& row) { return row.item == BAR; });
        world.nodes.clear();
        auto const billOf = [&](std::uint32_t bars, std::uint32_t bracers = 0)
        {
            PathBot holder = bot;
            holder.held = {{BAR, bars}, {BRACERS, bracers}};
            RecipeIndex const index = world.Index();
            PathWorld const paths = WorldOf(index, world);
            return QuestBill::Bill(Weigher(holder, paths).BillOf(FIRST_QUEST, SMITH));
        };
        QuestBill::Bill const held = billOf(8);
        Check(held.Open() && held.copper == 0.0 && held.lacks.size() == 1 && held.lacks[0].units == 4,
              "hand-ins (b): bars nothing prices are taken from the bags, for nothing");
        Check(billOf(7).why == QuestBill::Why::NoWay && billOf(7).at == BAR && billOf(0).why == QuestBill::Why::NoWay,
              "hand-ins (b): one bar short, or none held, there is no way");
        Check(billOf(6, 1).Open() && !billOf(5, 1).Open(), "hand-ins (b): only the bracers it lacks take bars");
        world.quests[0].asks.push_back({BAR, 2, false});
        Check(billOf(10).Open() && !billOf(9).Open(),
              "hand-ins (b): a bar handed in itself is not worked into bracers too");
        world.quests[0].asks.pop_back();
        PathBot capped = bot;
        capped.skills = {{SMITH, 62, 75}};  // the climb is the belt's alone
        capped.held = {{BAR, 8}};
        Path const makes = pathOf(capped);
        Check(makes.quest.id == FIRST_QUEST && takenOf(makes, R_BRACERS, false) == 4,
              "hand-ins (b): and the quest is taken, the four made");
        world = sold;
    }

    PathBot full = bot;
    full.held = {{BRACERS, 4}};
    Path const ready = pathOf(full);
    Check(ready.quest.ready && ready.quest.first == QuestBill::First::Quest && ready.quest.firstId == FIRST_QUEST &&
              ready.quest.lacking.empty(),
          "hand-ins (c): all in the bags: the quest is its own first step, ready");
    Check(ReadyQuest(ready) == FIRST_QUEST && ReadyQuest(half) == 0 && ReadyQuest(Path{}) == 0,
          "hand-ins (c): the path's quest is named once it is ready, not before (WPC45a)");
    PathBot slower = full;
    slower.rates.minuteValue = full.rates.minuteValue * 2.0f;
    Path const slow = pathOf(slower);
    Check(ready.quest.minutes > 0.0 && Near(ready.quest.minutes * full.rates.minuteValue, ready.quest.worth) &&
              slow.quest.id == FIRST_QUEST && Near(slow.quest.minutes * slower.rates.minuteValue, slow.quest.worth),
          "hand-ins (c): the quest may still cost its net worth in the bot's minutes (WPC45b)");
    PathBot stranded = full;
    stranded.quests.noWay = {FIRST_QUEST};
    Check(!pathOf(stranded).quest.id, "hand-ins (c): a quest no way leads to is on no bill (WPC45b)");
    Check(!takenOf(ready, R_CHAIN, true) && MaterialOf(ready, BRACERS) && MaterialOf(ready, BRACERS)->used >= 4 &&
              MaterialOf(ready, BRACERS)->copperEach > 0,
          "hand-ins (c): no skill craft takes one, and they are a material the bot keeps");
    PathBot more = full;
    more.held = {{BRACERS, 6}};
    Check(takenOf(pathOf(more), R_CHAIN, true) <= 2, "hand-ins (c): the two beyond them are the skill craft's");
    PathBot chainWorn = full;
    chainWorn.uses.push_back({CHAIN, 0, 50000.0f, 1, 1u});
    Check(!takenOf(pathOf(chainWorn), R_CHAIN, false), "hand-ins (c): nor does a piece the bot makes for itself");

    PathBot banked = full;
    banked.banked = {{BRACERS, 2}};
    Path const inBank = pathOf(banked);
    Check(!inBank.quest.ready && inBank.quest.first == QuestBill::First::Quest && inBank.quest.lacking.empty() &&
              !takenOf(inBank, R_BRACERS, false) && HandInUnits(inBank, BRACERS) == 4,
          "hand-ins (d): units in the bank are held: none is made again, and the quest waits for them");

    PathBot worn = withBars;
    worn.held.push_back({BRACERS, 3});
    worn.uses.push_back({BRACERS, 0, 1.0f, 1, 1u});
    Path const wearing = pathOf(worn);
    Check(takenOf(wearing, R_BRACERS, false) == 1 && wearing.quest.lacking.size() == 1 &&
              wearing.quest.lacking[0].units == 1,
          "hand-ins (e): three in the bags and one worn, which the held list leaves out: the fourth is made");
    auto const snapshotBot = [](std::uint32_t bags, std::uint32_t bank)
    {
        Planner::Snapshot snapshot;
        snapshot.level = 20;
        snapshot.materials = {{BRACERS, bags, bank}};
        PathInputs inputs;
        inputs.keptQuest = FIRST_QUEST;
        inputs.noWayQuests = {SECOND_QUEST};
        return SkillPathBridge::BotOf(snapshot, inputs, {}, {}, {}, 1.0f);
    };
    PathBot const bridged = snapshotBot(3, 2);
    Check(bridged.held[0].count == 5 && bridged.banked.size() == 1 && bridged.banked[0].count == 2 &&
              bridged.keptQuest == FIRST_QUEST && bridged.quests.noWay == std::vector<std::uint32_t>{SECOND_QUEST} &&
              snapshotBot(3, 0).banked.empty(),
          "hand-ins (d): the bridge hands on the bank's units, the kept quest and the ones without a way");
    Check(world.Index().IsHandIn(BRACERS) && !world.Index().IsHandIn(THREAD),
          "hand-ins (e): the index names the items its quests ask for");

    // (f) bracers the bot cannot make, a vendor sells them
    PathBot buyer = bot;
    buyer.knownRecipes = {R_CHAIN};
    buyer.skills = {{SMITH, 62, 75}};  // the climb is the belt's alone
    world.recipes[0].acquire = 0;
    world.vendors.push_back({BRACERS, 30, 1, 1, 0});
    Path const buying = pathOf(buyer);
    Check(buying.quest.id == FIRST_QUEST && HandInUnits(buying, BRACERS) == 4 && wantOf(buying, BRACERS) >= 4,
          "hand-ins (f): one no known recipe makes is wanted itself");
    world.vendors.pop_back();
    world.work[FIRST_QUEST].itemMinutes = 1.0;
    Path const looting = pathOf(buyer);
    Check(looting.quest.id == FIRST_QUEST && looting.quest.lacking.size() == 1 && !wantOf(looting, BRACERS),
          "hand-ins (f): one that only the quest's executor gets is lacking, not wanted");
    world.work[FIRST_QUEST].itemMinutes = 0.0;
    world.recipes[0].acquire = Recipes::ACQUIRE_ON_SKILL_VALUE;

    PathBot done = full;
    done.quests.rewarded = {FIRST_QUEST};
    Path const none = pathOf(done);
    Check(!none.quest.id && none.quest.claimed.empty() && none.quest.quests.empty(),
          "hand-ins (g): no claim without a chosen quest");
    Path const poor = [&]
    {
        PathBot few = full;
        few.money = 0;
        few.keptQuest = FIRST_QUEST;
        return pathOf(few);
    }();
    Check(poor.quest.id == FIRST_QUEST && HandInUnits(poor, BRACERS) == 4,
          "hand-ins (g): a kept quest whose stretch is short of gold keeps its hand-ins");

    Check(UsedBeside(ready, FIRST_QUEST, BRACERS) == ready.materials[0].used - 4 || ready.materials[0].item != BRACERS,
          "hand-ins (h): the claim is no other use against the quest itself");
    Path shared;
    shared.materials = {{BRACERS, 5}, {CHAIN, 2}};
    shared.quest.id = FIRST_QUEST;
    shared.quest.quests = {SECOND_QUEST, FIRST_QUEST};
    shared.quest.claimed = {{BRACERS, 4}};
    Check(UsedBeside(shared, FIRST_QUEST, BRACERS) == 1 && UsedBeside(shared, SECOND_QUEST, BRACERS) == 1 &&
              UsedBeside(shared, 7777, BRACERS) == 5 && UsedBeside(shared, FIRST_QUEST, CHAIN) == 2 &&
              !UsedBeside(shared, FIRST_QUEST, BELT),
          "hand-ins (h): nor against another quest of its bill; against any other it is");

    // (i) two quests, each its own profession's; the tailor's is worth what the robe is worth to the bot
    quest(SECOND_QUEST, R_HELM, {THREAD, 1});
    auto const chosen = [&](float robeWorth, std::uint32_t kept)
    {
        PathBot two = bot;
        two.skills = {{SMITH, 50, 75}, {TAILOR, 50, 75}};
        two.uses = {{PLATE, 0, 60000.0f, 20}, {ROBE, 0, robeWorth, 20}};
        two.keptQuest = kept;
        return pathOf(two);
    };
    auto const worthOf = [](Path const& path, std::uint32_t id)
    {
        double best = 0.0;
        for (Stretch const& stretch : path.weighed)
            for (PathStep const& step : stretch.steps)
                if (step.quest == id)
                    best = std::max(best, stretch.netWorth);
        return best;
    };
    int near = 0;
    int clear = 0;
    bool stays = true;
    bool falls = true;
    for (float robe = 1000.0f; robe < 1000000.0f; robe *= 1.05f)
    {
        Path const fresh = chosen(robe, 0);
        double const share = worthOf(fresh, SECOND_QUEST) / std::max(worthOf(fresh, FIRST_QUEST), 1.0);
        if (fresh.quest.id != SECOND_QUEST || share <= 1.0)
            continue;
        std::uint32_t const kept = chosen(robe, FIRST_QUEST).quest.id;
        (share < 1.25 ? near : clear) += 1;
        if (share < 1.25)
            stays = stays && kept == FIRST_QUEST;
        else
            falls = falls && kept == SECOND_QUEST;
    }
    std::cout << "kept quest (WPC7e): " << near << " worths just above the kept one's, " << clear << " clearly\n";
    Check(near && stays, "hand-ins (ED11b): the kept quest stays while the other is worth less than a quarter more");
    Check(clear && falls, "hand-ins (ED11b): it falls to one worth a quarter more");
}

// WPC43, by hand: a smith at 50 of 75 with two quests that teach the smiths' specialisations. The armour smith's asks
// for four bracers and opens a plate the bot would wear, the weapon smith's for a thread
void CheckSpecialisations()
{
    constexpr std::uint32_t PLATE = 9994;
    constexpr std::uint32_t BLADE = 9995;
    constexpr std::uint32_t R_PLATE = 9004;
    constexpr std::uint32_t R_BLADE = 9005;
    constexpr std::uint32_t BLADE_PLANS = 9996;
    constexpr std::uint32_t WEAPON_QUEST = FIRST_QUEST + 1;
    World world = HandWorld();
    world.recipes = {MakeRecipe(SMITH, R_BRACERS, BRACERS, {{BAR, 2}}, 55, 62, 2000),
                     MakeRecipe(SMITH, R_PLATE, PLATE, {{THREAD, 1}}, 90, 130, 2000),
                     MakeRecipe(SMITH, R_BLADE, BLADE, {{THREAD, 1}}, 60, 130, 2000)};
    for (std::uint32_t const item : {PLATE, BLADE})
        world.items.push_back(Fact(item));
    world.nodes.clear();
    world.vendors = {{THREAD, 50, 1, 1, 0}, {BAR, 20, 1, 1, 0}};
    Trainer(world.recipes[1], 60, 500);
    world.recipes[1].trainerAbilities = {ARMORSMITH};
    world.recipes[2].acquire = 0;
    RecipeSource plans{BLADE_PLANS, 1, 300};
    plans.goldVendors = 1;
    plans.ability = WEAPONSMITH;
    world.recipes[2].items = {plans};
    for (std::uint32_t const spell : {ARMORSMITH, WEAPONSMITH, HAMMERSMITH})
        world.specialisations.push_back(Recipes::SpecialisationOfRules(spell, SMITH));
    auto const quest = [&world](std::uint32_t id, std::uint32_t spell, ItemCount ask)
    {
        Recipes::QuestSource source;
        source.quest = id;
        source.skill = SMITH;
        source.points = 40;
        source.teaches = {{spell, 0, false}};
        source.asks = {{ask.item, ask.count, false}};
        world.quests.push_back(source);
        QuestBill::Work work;
        work.known = true;
        work.minutes = 1.0;
        work.giver = work.ender = {true, 0, 0.0f, 0.0f};
        world.work[id] = work;
    };
    quest(FIRST_QUEST, ARMORSMITH, {BRACERS, 4});
    quest(WEAPON_QUEST, WEAPONSMITH, {THREAD, 1});
    PathBot bot = HandBot();
    bot.quests.at = {true, 0, 0.0f, 0.0f};
    bot.skills = {{SMITH, 50, 75}};
    bot.knownRecipes = {R_BRACERS};
    bot.uses = {{PLATE, 0, 60000.0f, 20}};
    auto const pathOf = [&](PathBot const& who)
    {
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        return Weigher(who, paths).Weigh();
    };
    auto const stretchOf = [](Path const& path, std::uint32_t spell) -> Stretch const*
    {
        for (Stretch const& stretch : path.weighed)
            if (stretch.milestone == Milestone::Specialisation && stretch.milestoneId == spell)
                return &stretch;
        return nullptr;
    };
    auto const buys = [](Path const& path, std::uint32_t spell)
    {
        return std::any_of(path.needs.begin(), path.needs.end(),
                           [spell](Purchase const& need) { return need.spell == spell; });
    };

    Path const armour = pathOf(bot);
    std::cout << "specialisations (WPC43): " << Describe(armour) << '\n';
    Stretch const* const taken = stretchOf(armour, ARMORSMITH);
    Check(taken && taken->from == 50 && taken->to == 50 && taken->reason == Reason::Open && taken->steps.size() == 1 &&
              taken->steps[0].quest == FIRST_QUEST && armour.quest.id == FIRST_QUEST && !stretchOf(armour, HAMMERSMITH),
          "specialisations (a): the armour smith's quest is the path's, at the smith's own skill");
    // the plate at 60 weighs 0.8 (ten points of 75 above the skill), less the 500 c its trainer asks
    Check(taken && Near(taken->brings.useSoon, (60000.0 - 500.0) * (1.0 - 10.0 / NEARNESS_SPAN)),
          "specialisations (a): it brings the plate it opens, over the trainer's price, by its nearness");
    Check((armour.chosen == NONE || armour.weighed[armour.chosen].Climbs()) && !buys(armour, R_PLATE) &&
              !armour.queue.size(),
          "specialisations (a): the path climbs by another stretch, and buys nothing behind it");

    {
        // a second plate its trainer teaches armour smiths alone, worth less: nothing more for the same slot
        World const before = world;
        constexpr std::uint32_t SECOND = 9997;
        world.items.push_back(Fact(SECOND));
        Recipe second = world.recipes[1];
        second.spell = 9006;
        second.product = SECOND;
        world.recipes.push_back(second);
        PathBot dressed = bot;
        dressed.uses[0].slots = 1;
        dressed.uses.push_back({SECOND, 0, 40000.0f, 20, 1u});
        double const one = taken ? taken->brings.useSoon : 0.0;
        Path const same = pathOf(dressed);
        dressed.uses[1].slots = 2;
        Path const other = pathOf(dressed);
        Stretch const* const shared = stretchOf(same, ARMORSMITH);
        Stretch const* const apart = stretchOf(other, ARMORSMITH);
        Check(shared && Near(shared->brings.useSoon, one) && apart &&
                  Near(apart->brings.useSoon, one + (40000.0 - 500.0) * (1.0 - 10.0 / NEARNESS_SPAN)),
              "specialisations (a): of two pieces for one slot the better counts, for two slots both");
        world = before;
    }

    {
        // WPC7c: a use marked with the specialisation it needs counts for that lesson alone
        PathBot marked = bot;
        marked.uses[0].specialisation = ARMORSMITH;
        Path const own = pathOf(marked);
        Stretch const* const lesson = stretchOf(own, ARMORSMITH);
        Check(taken && lesson && Near(lesson->brings.useSoon, taken->brings.useSoon) && own.quest.id == FIRST_QUEST &&
                  own.specialisations.size() >= 2,
              "specialisations (h): a piece marked with it is worth the same to its own lesson");
        marked.uses[0].specialisation = WEAPONSMITH;
        Check(!stretchOf(pathOf(marked), ARMORSMITH) && !pathOf(marked).quest.id,
              "specialisations (h): one marked with another is worth nothing to it");
        // a plate any smith learns, marked: no milestone without the lesson, one when it is not
        World const before = world;
        world.recipes[1].trainerAbilities.clear();
        marked.uses[0].specialisation = 0;
        Path const plain = pathOf(marked);
        Stretch const* const free = Find(plain, SMITH, 60);
        bool const worn = free && free->brings.useSoon > 0.0;
        marked.uses[0].specialisation = WEAPONSMITH;
        Path const without = pathOf(marked);
        Stretch const* const none = Find(without, SMITH, 60);
        Check(worn && (!none || none->brings.useSoon == 0.0),
              "specialisations (h): nor is it worth anything on the way, without the lesson");
        world = before;
    }

    PathBot modest = bot;
    modest.uses[0].worthCopperEach = 700.0f;
    Path const left = pathOf(modest);
    Check(stretchOf(left, ARMORSMITH) && stretchOf(left, ARMORSMITH)->reason == Reason::NotWorthIt && !left.quest.id,
          "specialisations (b): for a plate worth less than the bill it is not worth it");
    PathBot none = bot;
    none.uses.clear();
    Check(!stretchOf(pathOf(none), ARMORSMITH), "specialisations (b): one that brings nothing is no milestone");

    PathBot armourer = bot;
    armourer.knownRecipes.push_back(ARMORSMITH);
    armourer.uses.push_back({BLADE, 0, 90000.0f, 20});
    Path const learned = pathOf(armourer);
    Check(!stretchOf(learned, ARMORSMITH) && !stretchOf(learned, WEAPONSMITH) && !learned.quest.id,
          "specialisations (c): an armour smith takes none again, nor the weapon smith's");
    Stretch const* const toPlate = Find(learned, SMITH, 60);
    Check(toPlate && toPlate->milestoneId == R_PLATE && toPlate->reason != Reason::NotWorthIt,
          "specialisations (c): the plate is a milestone like any other for it");
    PathBot weaponer = bot;
    weaponer.knownRecipes.push_back(WEAPONSMITH);
    Path const weaponerPath = pathOf(weaponer);
    Check(!stretchOf(weaponerPath, ARMORSMITH) && !stretchOf(weaponerPath, HAMMERSMITH) && !weaponerPath.quest.id,
          "specialisations (c): a weapon smith takes no armour smithing, and no hammer smithing without a quest");

    PathBot both = bot;
    both.uses.push_back({BLADE, 0, 200000.0f, 20});
    Path const blade = pathOf(both);
    Check(stretchOf(blade, ARMORSMITH) && stretchOf(blade, WEAPONSMITH) && blade.quest.id == WEAPON_QUEST &&
              blade.quest.quests.size() == 1,
          "specialisations (d): of two of a set the one worth more over its bill is the path's quest");
    both.keptQuest = FIRST_QUEST;
    Check(pathOf(both).quest.id == WEAPON_QUEST, "specialisations (d): also against a kept one worth clearly less");

    {
        // a recipe item only a specialist may use
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        PathBot holder = both;
        holder.recipeItems = {BLADE_PLANS};
        PathBot smith = weaponer;
        Check(!Weigher(both, paths).LearnOf(*index.RecipeOf(R_BLADE)).ok &&
                  !Weigher(holder, paths).LearnOf(*index.RecipeOf(R_BLADE)).ok &&
                  Weigher(smith, paths).LearnOf(*index.RecipeOf(R_BLADE)).fee == 300,
              "specialisations (e): plans that ask a specialisation are bought and held for by its smith alone");
    }

    // (f) extra items: rolled again after each one, at most so many; a hundred percent once is twice the cast
    Check(Near(Recipes::ExtraItem{1, 1, 14.0f, 4}.Mean(), 0.14 + 0.0196 + 0.002744 + 0.00038416) &&
              Near(Recipes::ExtraItem{1, 1, 100.0f, 1}.Mean(), 1.0) &&
              Near(Recipes::ExtraItem{1, 1, 100.0f, 3}.Mean(), 3.0) && Recipes::ExtraItem{1, 1, 0.0f, 3}.Mean() == 0.0,
          "specialisations (f): the extra items of a cast on average");
    world.extras = {{R_BRACERS, WEAPONSMITH, 100.0f, 1}};
    world.sell[BRACERS] = 100.0;
    {
        RecipeIndex const index = world.Index();
        PathWorld paths = WorldOf(index, world);
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        AuctionIndex::TypicalPrice& typical = snapshot->items[BRACERS].typical;
        typical.unitPrice = 500;
        typical.sample = 10;
        typical.weight = 10.0;
        snapshot->items[BRACERS].record = {10.0, 24.0};
        paths.market = {snapshot, {}, {}, {}};
        Recipe const& bracers = *index.RecipeOf(R_BRACERS);
        Weigher const plain(bot, paths);
        Weigher const special(weaponer, paths);
        Check(Near(special.SaleProceeds(bracers, 0.0), 2.0 * plain.SaleProceeds(bracers, 0.0)) &&
                  plain.SaleProceeds(bracers, 0.0) > 0.0,
              "specialisations (f): a craft for sale counts them");
        Option once;
        Option twice;
        paths.market = {};
        Check(Weigher(bot, paths).Best(SMITH, 50, once) && Weigher(weaponer, paths).Best(SMITH, 50, twice) &&
                  once.id == R_BRACERS && Near(once.materials - twice.materials, 100.0),
              "specialisations (f): so does a craft for skill");
        Materials::Bot const plainBot = plain.MaterialBot(SMITH, 50);
        Materials::Bot const specialBot = special.MaterialBot(SMITH, 50);
        Materials::Pricer const before(index, plainBot);
        Materials::Pricer const after(index, specialBot);
        Check(Near(before.UnitCost(BRACERS).value, 2.0 * after.UnitCost(BRACERS).value),
              "specialisations (f): and a made material costs half");
        PathBot potions = none;
        potions.consumables = {{BRACERS, 10, 0, 1.0f}};
        double const cast = 2.0 * 20.0 + Materials::CastMinutes(2000.0f) * 100.0;
        Weigher const drinker(potions, paths);
        Brings const saved = drinker.SpecialisationBrings(*index.SpecialisationOf(WEAPONSMITH));
        Check(Near(saved.useSoon, 5.0 * cast) && saved.income == 0.0,
              "specialisations (f): ten units of its own stock take five casts less");
        Weigher const seller(none, paths);
        Brings const more = seller.SpecialisationBrings(*index.SpecialisationOf(WEAPONSMITH));
        double const without = std::max(100.0 - cast, 0.0);
        Check(Near(more.income, 5.0 * (200.0 - cast - without)) && more.useSoon == 0.0,
              "specialisations (f): for sale they are worth what they fetch");
    }
    world.extras.clear();
    world.sell.erase(BRACERS);

    // (g) the bill's first step is a lesson: four bracers whose recipe a trainer teaches
    world.recipes[0].acquire = 0;
    Trainer(world.recipes[0], 45, 250);
    PathBot learner = bot;
    learner.knownRecipes.clear();
    Path const lesson = pathOf(learner);
    std::vector<UpkeepNeeds::PathPurchase> const purchases = SkillPathBridge::PurchasesOf(lesson);
    Check(lesson.quest.id == FIRST_QUEST && lesson.quest.first == QuestBill::First::Learn &&
              lesson.quest.firstId == R_BRACERS &&
              std::count_if(purchases.begin(), purchases.end(), [](UpkeepNeeds::PathPurchase const& purchase)
                            { return purchase.spell == R_BRACERS && purchase.copper == 250; }) == 1,
          "specialisations (g): the recipe the bill starts with is bought from its trainer");
    // ED11b: what the bags hold for the bracers is claimed before their recipe is learned
    auto const wantsBars = [](Path const& path)
    { return std::any_of(path.wants.begin(), path.wants.end(), [](Want const& want) { return want.item == BAR; }); };
    PathBot holder = learner;
    holder.held = {{BAR, 9}};
    Path const before = pathOf(holder);
    Check(before.quest.id == FIRST_QUEST && HandInUnits(before, BAR) == 8 && !wantsBars(before) &&
              MaterialOf(before, BAR) && MaterialOf(before, BAR)->used >= 8,
          "hand-ins (ED11b): the held bars of a recipe still to learn are kept, none is wanted");
    PathBot few = holder;
    few.held = {{BAR, 3}};
    Check(HandInUnits(pathOf(few), BAR) == 3 && !wantsBars(pathOf(few)),
          "hand-ins (ED11b): so are the few it has, the rest is not wanted yet");
    PathBot after = holder;
    after.quests.rewarded = {FIRST_QUEST};
    Path const freed = pathOf(after);
    Check(!freed.quest.id && !HandInUnits(freed, BAR) && freed.quest.claimed.empty(),
          "hand-ins (ED11b): and freed when the quest leaves the plan");
    {
        // the bars nobody sells, made of thread by a recipe to learn too
        World const sold = world;
        std::erase_if(world.vendors, [](VendorRow const& row) { return row.item == BAR; });
        Recipe bars = MakeRecipe(SMITH, R_HELM, BAR, {{THREAD, 3}}, 55, 62, 2000);
        Trainer(bars, 45, 250);
        world.recipes.push_back(bars);
        PathBot threads = learner;
        threads.held = {{BAR, 2}, {THREAD, 30}};
        Path const deep = pathOf(threads);
        Check(deep.quest.id == FIRST_QUEST && HandInUnits(deep, BAR) == 2 && HandInUnits(deep, THREAD) == 18,
              "hand-ins (ED11b): the two bars held, and the thread for the six that are made");
        world = sold;
    }
    world.recipes.push_back(MakeRecipe(SMITH, R_HELM, HELM, {{THREAD, 1}}, 55, 62, 2000));
    learner.knownRecipes = {R_HELM};
    learner.skills = {{SMITH, 44, 75}};
    Path const early = pathOf(learner);
    Check(early.quest.id == FIRST_QUEST && early.quest.first == QuestBill::First::Learn &&
              !std::count_if(early.needs.begin(), early.needs.end(),
                             [](Purchase const& need) { return need.spell == R_BRACERS && !need.quest; }),
          "specialisations (g): not below the skill its trainer asks");
}

// WPC7c: which pieces the wear check is asked for (SkillPathUpgrades.h). Thirty pieces of level 40 any smith makes, an
// armour smith's plate and a weapon smith's blade (its plans ask it) of level 30, a hammer smith's of level 30
void CheckUpgradeCandidates()
{
    constexpr std::uint32_t COMMON = 9700;
    constexpr std::uint32_t COMMONS = 30;
    constexpr std::uint32_t PLATE = 9740;
    constexpr std::uint32_t BLADE = 9741;
    constexpr std::uint32_t HAMMER = 9742;
    constexpr std::uint32_t REFERENCE = 200;
    World world = HandWorld();
    world.recipes.clear();
    auto const piece = [&world](std::uint32_t item, std::uint32_t level, std::uint32_t rank)
    {
        ItemFact fact = Fact(item);
        fact.itemClass = GEAR_ARMOR;
        fact.requiredLevel = level;
        world.items.push_back(fact);
        world.recipes.push_back(MakeRecipe(SMITH, item + 1000, item, {{THREAD, 1}}, rank + 30, rank + 60, 2000));
        Trainer(world.recipes.back(), rank, 500);
        return world.recipes.size() - 1;
    };
    for (std::uint32_t at = 0; at < COMMONS; ++at)
        piece(COMMON + at, 40, 190);
    std::size_t const plate = piece(PLATE, 30, 210);
    world.recipes[plate].trainerAbilities = {ARMORSMITH};
    std::size_t const blade = piece(BLADE, 30, 210);
    world.recipes[blade].trainers = 0;
    RecipeSource plans{9743, 1, 300};
    plans.ability = WEAPONSMITH;
    world.recipes[blade].items = {plans};
    std::size_t const hammer = piece(HAMMER, 30, 210);
    world.recipes[hammer].trainerAbilities = {HAMMERSMITH};
    for (std::uint32_t const spell : {ARMORSMITH, WEAPONSMITH, HAMMERSMITH})
        world.specialisations.push_back(Recipes::SpecialisationOfRules(spell, SMITH));

    using Found = std::map<std::uint32_t, std::uint32_t>;  // item -> its specialisation
    auto const ask = [&world](std::set<std::uint32_t> const& known, std::uint32_t reference, std::uint32_t level = 45,
                              std::uint8_t side = Materials::BOTH_SIDES)
    {
        RecipeIndex const index = world.Index();
        UpgradeBot const bot{level, [](std::uint16_t skill) { return skill == SMITH ? 215u : 0u; },
                             [&known](std::uint32_t spell) { return known.count(spell) > 0; },
                             [reference](std::uint16_t) { return reference; }, side};
        std::vector<UpgradeCandidate> const list = UpgradeCandidates(index, bot);
        Found found;
        for (UpgradeCandidate const& candidate : list)
            found[candidate.item] = candidate.specialisation;
        Check(found.size() == list.size(), "upgrade pieces: each item once");
        return found;
    };
    auto const special = [](Found const& found)
    {
        Found only;
        for (auto const& [item, specialisation] : found)
            if (specialisation)
                only[item] = specialisation;
        return only;
    };
    Found const open = ask({}, REFERENCE);
    Check(open.size() == UPGRADE_CANDIDATES + 2 && special(open) == Found{{PLATE, ARMORSMITH}, {BLADE, WEAPONSMITH}},
          "upgrade pieces: a smith without a lesson is asked the plate and the blade beside the 24, not the hammer");
    Found const armourer = ask({ARMORSMITH}, REFERENCE);
    Check(armourer.size() == UPGRADE_CANDIDATES + 1 && special(armourer).empty() && armourer.count(PLATE),
          "upgrade pieces: an armour smith is asked its own plate beside the 24 and no other lesson's piece");
    Check(ask({ARMORSMITH, PLATE + 1000}, 210 - NEARNESS_SPAN).count(PLATE) &&
              !ask({ARMORSMITH}, 210 - NEARNESS_SPAN).count(PLATE),
          "upgrade pieces: the plate it knows at any reference, the one to learn within the path's nearness");
    Check(special(ask({WEAPONSMITH}, REFERENCE)) == Found{{HAMMER, HAMMERSMITH}},
          "upgrade pieces: a weapon smith is asked the hammer smith's");
    Check(special(ask({}, 210 - NEARNESS_SPAN)).empty() &&
              special(ask({}, 211 - NEARNESS_SPAN)) == Found{{PLATE, ARMORSMITH}},
          "upgrade pieces: none one rank above the reference (the plate's 210, the plans' 215)");
    Check(special(ask({}, 0)).size() == 2, "upgrade pieces: without a reference the skill stands in");
    Check(special(ask({}, REFERENCE, 29)).empty(), "upgrade pieces: none above the bot's level");
    world.recipes[plate].trainerSides = Materials::SideBit(0);
    Check(!special(ask({}, REFERENCE, 45, Materials::SideBit(1))).count(PLATE) &&
              special(ask({}, REFERENCE, 45, Materials::SideBit(0))).count(PLATE),
          "upgrade pieces: a lesson whose trainer is the other side's asks nothing");
    world.recipes[plate].trainerSides = Materials::BOTH_SIDES;
    // any trainer teaches the plate too: a piece like any other
    Recipe again = world.recipes[plate];
    again.spell = 9999;
    again.trainerAbilities.clear();
    world.recipes.push_back(again);
    Check(!ask({}, REFERENCE).count(PLATE), "upgrade pieces: what a smith learns without a lesson is among the 24");
}

// WPC43: a milestone recipe only a quest teaches, reached at 55: its bill is in the stretch, once
void CheckQuestMilestones()
{
    constexpr std::uint32_t PLATE = 9994;
    constexpr std::uint32_t R_PLATE = 9004;
    World world = HandWorld();
    world.recipes = {MakeRecipe(SMITH, R_BRACERS, BRACERS, {{BAR, 2}}, 55, 62, 2000),
                     MakeRecipe(SMITH, R_HELM, HELM, {{THREAD, 1}}, 60, 130, 2000),
                     MakeRecipe(SMITH, R_PLATE, PLATE, {{THREAD, 1}}, 60, 130, 2000)};
    world.items.push_back(Fact(PLATE));
    world.nodes.clear();
    world.vendors = {{THREAD, 50, 1, 1, 0}, {BAR, 20, 1, 1, 0}};
    Trainer(world.recipes[1], 55, 100);
    world.recipes[2].acquire = 0;
    world.recipes[2].minRank = 55;
    Recipes::QuestSource source;
    source.quest = FIRST_QUEST;
    source.teaches = {{R_PLATE, 0, false}};
    source.asks = {{THREAD, 10, false}};
    world.quests = {source};
    QuestBill::Work work;
    work.known = true;
    work.minutes = 2.0;
    work.giver = work.ender = {true, 0, 0.0f, 0.0f};
    world.work[FIRST_QUEST] = work;
    PathBot bot = HandBot();
    bot.quests.at = {true, 0, 0.0f, 0.0f};
    bot.skills = {{SMITH, 50, 75}};
    bot.knownRecipes = {R_BRACERS};
    bot.uses = {{HELM, 0, 5000.0f, 20}, {PLATE, 0, 60000.0f, 20}};
    auto const plateOf = [&](PathBot const& who, Path& path) -> Stretch const*
    {
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        path = Weigher(who, paths).Weigh();
        for (Stretch const& stretch : path.weighed)
            if (stretch.milestoneId == R_PLATE)
                return &stretch;
        return nullptr;
    };
    double const billed = 10.0 * 50.0 + 2.0 * 100.0;  // ten threads and two minutes
    Path path;
    Stretch const* const plate = plateOf(bot, path);
    std::cout << "quest milestones (WPC43): " << Describe(path) << '\n';
    Stretch const* const helm = Find(path, SMITH, 55);
    Check(plate && plate->to == 55 && helm && helm->milestoneId == R_HELM && helm != plate,
          "quest milestones (a): it stands beside the trainer's recipe at the same skill");
    Check(plate && helm && !plate->steps.empty() && plate->steps.back().quest == FIRST_QUEST &&
              Near(plate->cost.Total() - helm->cost.Total(), billed) && Near(plate->copper - helm->copper, 500.0),
          "quest milestones (a): its stretch carries the quest's whole bill, in value and in copper");
    Check(plate && helm && Near(helm->brings.Total(), 5000.0 * plate->nearness) &&
              Near(plate->brings.Total(), 65000.0 * plate->nearness) && path.quest.id == FIRST_QUEST,
          "quest milestones (a): only that stretch counts the plate's worth, and the quest is the path's");
    PathBot modest = bot;
    modest.uses[1].worthCopperEach = 600.0f;
    Stretch const* const poor = plateOf(modest, path);
    Check(poor && poor->reason == Reason::NotWorthIt && poor->brings.Total() > poor->cost.Total() && !path.quest.id,
          "quest milestones (b): the climb's worth does not carry a quest worth less than its bill");
    PathBot lagging = modest;
    lagging.climbs = {SMITH};
    Stretch const* const lags = plateOf(lagging, path);
    Check(lags && lags->reason == Reason::NotWorthIt && !path.quest.id,
          "quest milestones (b): nor does a session's climb, which counts points alone");
    // WPC50 (item 5): its skill reached, the quest is still offered, at the skill held; no need, it is no purchase
    for (std::uint32_t const at : {55u, 60u})
    {
        PathBot there = bot;
        there.skills = {{SMITH, at, 75}};
        Stretch const* const now = plateOf(there, path);
        Check(now && now->from == at && now->to == at && now->reason == Reason::Open &&
                  Near(now->cost.Total(), billed) && Near(now->brings.Total(), 60000.0) &&
                  path.quest.id == FIRST_QUEST &&
                  std::none_of(path.needs.begin(), path.needs.end(),
                               [](Purchase const& need) { return need.spell == R_PLATE; }),
              "quest milestones (c): reached, its quest is the path's at the skill held");
    }
    PathBot has = bot;
    has.skills = {{SMITH, 60, 75}};
    has.knownRecipes.push_back(R_PLATE);
    Check(!plateOf(has, path) && !path.quest.id, "quest milestones (c): learned, it is offered no more");
}

void CheckQuestBounds()
{
    World world = HandWorld();
    PathBot bot = HandBot();
    bot.quests.at = {true, 0, 0.0f, 0.0f};
    Recipe const& helm = world.recipes[5];
    world.recipes[5].trainers = 0;
    // a chain of `length` quests, the last teaches the helm; `loop`: the first asks for the helm
    auto const billOf = [&](std::uint32_t length, bool loop)
    {
        world.quests.clear();
        for (std::uint32_t i = 0; i < length; ++i)
        {
            Recipes::QuestSource quest;
            quest.quest = FIRST_QUEST + i;
            if (i)
                quest.before = {static_cast<std::int32_t>(FIRST_QUEST + i - 1)};
            if (!i && loop)
                quest.asks = {{HELM, 1, false}};
            if (i + 1 == length)
                quest.teaches = {{helm.spell, 0, false}};
            world.quests.push_back(quest);
            QuestBill::Work work;
            work.known = true;
            work.minutes = 1.0;
            work.giver = work.ender = {true, i ? 1u : 0u, 420.0f, 0.0f};
            world.work[quest.quest] = work;
        }
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        return Weigher(bot, paths).BillOf(FIRST_QUEST + length - 1, SMITH);
    };
    QuestBill::Bill const twenty = billOf(20, false);
    Check(twenty.Open() && twenty.quests.size() == 20 && twenty.first == QuestBill::First::Quest &&
              twenty.firstId == FIRST_QUEST,
          "WPC7b: twenty quests make a bill, the first of them its first step");
    // a minute each; the first giver 420 yards off at 7 yards a second, the second on another map, the rest on the spot
    Check(Near(twenty.minutes, 20.0 + 1.0 + QuestBill::OTHER_MAP_MINUTES) && Near(twenty.value, twenty.minutes * 100.0),
          "WPC7b: its minutes are the quests' own and the ways between them: " + std::to_string(twenty.minutes));
    Check(billOf(21, false).why == QuestBill::Why::TooMany, "WPC7b: twenty-one do not");
    QuestBill::Bill const circle = billOf(3, true);
    Check(circle.why == QuestBill::Why::Circle && !circle.Open(),
          std::string("WPC7b: a hand-in whose recipe the quest itself teaches is a circle: ") +
              QuestBill::WhyWord(circle.why));
    // an item the quest's own executor gets, asked for again by the one that teaches what an earlier quest asks for
    auto const looted = [&](double teacherMinutes)
    {
        world.quests.clear();
        world.quests.resize(3);
        for (std::uint32_t i = 0; i < 3; ++i)
            world.quests[i].quest = FIRST_QUEST + i;
        world.quests[0].asks = {{NOWHERE_ITEM, 1, false}};
        world.quests[0].before = {static_cast<std::int32_t>(FIRST_QUEST + 1)};
        world.quests[1].asks = {{HELM, 1, false}};
        world.quests[2].asks = {{NOWHERE_ITEM, 1, false}};
        world.quests[2].teaches = {{helm.spell, 0, false}};
        for (Recipes::QuestSource const& quest : world.quests)
        {
            QuestBill::Work& work = world.work[quest.quest];
            work.known = true;
            work.itemMinutes = quest.quest == FIRST_QUEST ? 1.0 : quest.quest == FIRST_QUEST + 2 ? teacherMinutes : 0.0;
        }
        RecipeIndex const index = world.Index();
        PathWorld const paths = WorldOf(index, world);
        return Weigher(bot, paths).BillOf(FIRST_QUEST, SMITH);
    };
    Check(looted(1.0).Open() && looted(1.0).quests.size() == 3,
          "WPC7b: an item both quests' executors get is a way for both");
    QuestBill::Bill const unlooted = looted(0.0);
    Check(unlooted.why == QuestBill::Why::NoWay && unlooted.at == NOWHERE_ITEM,
          std::string("WPC7b: one that only the first quest's gets is none for the other: ") +
              QuestBill::WhyWord(unlooted.why));

    using namespace Planner;
    auto const refusedAs = [](QuestExec::Work work) { return static_cast<std::uint8_t>(static_cast<int>(work) + 1); };
    QuestIndex index;
    QuestPlace place;
    place.x = 700.0f;
    index.places.push_back(place);  // 0: far
    place.x = 70.0f;
    index.places.push_back(place);  // 1: near
    place.x = 7.0f;
    place.hostileTo = 1;
    index.places.push_back(place);  // 2: nearest, the Horde's
    QuestObjective kills{ObjectiveKind::Kill, 100, 4, 0, {}};
    QuestObjective items{ObjectiveKind::Item, 200, 6, POI_FIRST_ITEM, {}};
    auto const add = [&index](std::uint32_t id, std::vector<QuestObjective> objectives, std::uint8_t refused,
                              std::string const& listed)
    {
        QuestRecord record;
        record.id = id;
        record.objectives = std::move(objectives);
        record.refused = {refused, refused};
        record.impossible = listed;
        record.givers = {0, 1, 2};
        record.enders = {0};
        index.quests.push_back(std::move(record));
    };
    add(1, {kills, items}, 0, "");
    add(2, {items}, refusedAs(QuestExec::Work::Item), "");
    add(3, {items}, refusedAs(QuestExec::Work::Item), ITEMS_CAUSE);
    add(4, {items}, refusedAs(QuestExec::Work::Item), "no_ender");
    add(5, {kills, items}, refusedAs(QuestExec::Work::Item), "");
    add(6, {kills}, refusedAs(QuestExec::Work::Event), "");
    QuestObjective sold = items;
    sold.bring.how = BringHow::Buy;
    QuestObjective traded = items;
    traded.trade = true;
    add(8, {sold}, 0, "");
    add(9, {kills, traded}, 0, "");
    auto const workOf = [&index](std::uint32_t quest)
    { return SkillPathBridge::QuestWorkOf(index, quest, 0, Planner::Place{0, 0.0f, 0.0f, 0.0f}); };
    QuestBill::Work const both = workOf(1);
    Check(both.known && !both.listed && !both.refused &&
              Near(both.minutes, (4 * QuestPlan::KILL_SECONDS + QuestPlan::TURNIN_SECONDS) / 60.0) &&
              Near(both.itemMinutes, QuestPlan::ITEM_SECONDS / 60.0) && both.giver.x == 70.0f && both.ender.x == 700.0f,
          "WPC7b: the executor's kills and hand-in are minutes, its items apart, the nearest giver of the side counts");
    QuestBill::Work const brought = workOf(2);
    Check(brought.known && !brought.listed && !brought.refused && brought.itemMinutes == 0.0 &&
              Near(brought.minutes, QuestPlan::TURNIN_SECONDS / 60.0),
          "WPC7b: a quest refused for its items alone is open, its items the bill's");
    QuestBill::Work const word = workOf(3);
    Check(!word.listed && !word.refused && word.itemMinutes == 0.0, "WPC7b: one listed as `items` is open too");
    Check(workOf(4).listed && workOf(5).refused && workOf(6).refused && !workOf(7).known,
          "WPC7b: another list word, work beside the items it refuses, and an unknown quest are closed");
    for (std::uint32_t const quest : {8u, 9u})
        Check(!workOf(quest).listed && !workOf(quest).refused && workOf(quest).itemMinutes == 0.0,
              "WPC7b: an item bought from a vendor or from players is the bill's to price, at its gold");
}

// The fixture's index with what its older dump lacks (WPC43): the extra items, the recipe items that ask for a
// specialisation, and the specialisations as the index's own gather finds them
RecipeIndex Specialised(std::string const& root, RecipeIndex index)
{
    std::ifstream in(root + "/tests/fixtures/profession-specialisations.tsv", std::ios::binary);
    std::map<std::uint32_t, std::uint32_t> abilities;
    std::vector<Recipes::ExtraItem> extras;
    std::set<std::uint32_t> spells;
    std::string row;
    while (std::getline(in, row))
    {
        std::vector<std::string> const f = ProfessionQuestRows::Fields(row, '\t');
        if (f[0] == "I")
            abilities[static_cast<std::uint32_t>(std::stoul(f.at(1)))] =
                static_cast<std::uint32_t>(std::stoul(f.at(2)));
        if (f[0] == "E")
            for (std::string const& recipe : ProfessionQuestRows::Fields(f.at(4), ','))
                extras.push_back({static_cast<std::uint32_t>(std::stoul(recipe)),
                                  static_cast<std::uint32_t>(std::stoul(f.at(1))), std::stof(f.at(2)),
                                  static_cast<std::uint32_t>(std::stoul(f.at(3)))});
    }
    Check(abilities.size() > 10 && extras.size() > 200, "WPC43: the specialisations' rows are read");
    std::vector<Recipe> recipes;
    for (Recipe const& recipe : index.Recipes())
        if (!Recipes::IsScrollKey(recipe.spell))
            recipes.push_back(recipe);
    for (Recipes::ExtraItem const& extra : extras)
        spells.insert(extra.specialisation);
    for (Recipe& recipe : recipes)
    {
        spells.insert(recipe.trainerAbilities.begin(), recipe.trainerAbilities.end());
        for (RecipeSource& source : recipe.items)
            if (auto const found = abilities.find(source.item); found != abilities.end())
                source.ability = found->second;
    }
    std::vector<Recipes::Specialisation> specialisations;
    for (std::uint32_t const spell : spells)
        if (Recipe const* const named = index.RecipeOf(spell))
            specialisations.push_back(Recipes::SpecialisationOfRules(spell, named->skill));
    Check(specialisations.size() >= 13, "WPC43: the specialisations are found");
    RecipeIndex made = RecipeIndex::FromRecords(std::move(recipes), index.Rungs(), index.Processes(), index.Items(),
                                                index.Vendors(), index.Nodes(), index.Drops());
    made.SetRates(index.Rates());
    made.SetQuests(index.Quests());
    made.SetSpecialisations(std::move(specialisations), std::move(extras));
    return made;
}

// WPC7b: the bills of the real chains (tests/fixtures/profession-quests.tsv) over the dumped recipes. A market that
// lists every material and trade good stands in for the house; the quests' places are not in the fixture: each takes a
// minute at the bot's own place
struct ChainRun
{
    QuestBill::Bill bill;
    std::string text;
};

void CheckQuestChains(std::string const& root, std::ostream& file, std::string const& dump, World const& facts)
{
    constexpr std::uint16_t LEATHER = static_cast<std::uint16_t>(Skill::Leatherworking);
    constexpr std::uint16_t ENGINEER = static_cast<std::uint16_t>(Skill::Engineering);
    constexpr std::uint8_t ORC = 2;
    constexpr std::uint32_t MADE_COPPER = 1000000;  // a listed hand-in beyond what learning it costs
    RecipeIndex index;
    std::string error;
    Check(RecipeIndex::Parse(dump, index, error), "WPC7b: the dump parses again: " + error);
    std::ifstream in(root + "/tests/fixtures/profession-quests.tsv", std::ios::binary);
    std::string const rows((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    index.SetQuests(ProfessionQuestRows::Rows(rows));
    Check(index.Quests().size() > 30, "WPC7b: the profession quests' rows are read");

    std::set<std::uint32_t> made;
    for (Recipe const& recipe : index.Recipes())
    {
        ItemFact const* const fact = recipe.product ? index.Item(recipe.product) : nullptr;
        if (fact && (recipe.skill == SMITH || recipe.skill == ENGINEER ||
                     (recipe.skill == LEATHER && fact->itemClass == ITEM_CLASS_ARMOR)))
            made.insert(recipe.product);
        for (RecipeSource const& source : recipe.items)
            made.insert(source.item);
    }
    // listed: materials at their stand-in price; a made piece or a recipe item only when `pieces` names its price
    auto const marketOf = [&](std::map<std::uint32_t, std::uint32_t> const& pieces)
    {
        auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
        auto const list = [&snapshot](std::uint32_t item, std::uint32_t copper)
        {
            AuctionIndex::TypicalPrice& typical = snapshot->items[item].typical;
            typical.unitPrice = std::max(copper, 1u);
            typical.sample = 10;
            typical.weight = 10.0;
        };
        for (ItemFact const& fact : index.Items())
            if (!made.count(fact.id))
                list(fact.id, static_cast<std::uint32_t>(4 * SellStandIn(&fact)));
        for (auto const& [item, copper] : pieces)
            list(item, copper);
        return Market::View{snapshot, {}, {}, {}};
    };
    auto const botOf = [&](std::uint8_t race, std::uint32_t level, std::uint16_t skill, std::uint32_t value)
    {
        PathBot bot;
        bot.level = level;
        bot.cls = ProfessionRules::WARRIOR;
        bot.side = Recipes::SidesOfRaces(1u << (race - 1));
        bot.money = 10000000;
        bot.rates = RatesOf(level, Planner::Goals::NEED_AT_RESERVE);
        bot.skills = {{skill, value, 300}};
        bot.quests.race = race;
        bot.quests.at = {true, 0, 0.0f, 0.0f};
        // what its trainers teach by then
        for (Recipe const& recipe : index.Recipes())
            if (recipe.skill == skill && recipe.trainers && recipe.trainerRank <= value &&
                recipe.trainerAbilities.empty())
                bot.knownRecipes.push_back(recipe.spell);
        return bot;
    };
    auto const worldOf = [&](Market::View market)
    {
        PathWorld world = WorldOf(index, facts);
        world.market = std::move(market);
        world.questWork = [](std::uint32_t)
        {
            QuestBill::Work work;
            work.known = true;
            work.minutes = 1.0;
            work.giver = work.ender = {true, 0, 0.0f, 0.0f};
            return work;
        };
        return world;
    };
    auto const billOf = [&](PathBot const& bot, Market::View const& market, std::uint32_t quest)
    {
        PathWorld const world = worldOf(market);
        return Weigher(bot, world).BillOf(quest, bot.skills.front().skill);
    };
    auto const text = [](QuestBill::Bill const& bill)
    {
        std::ostringstream out;
        out << QuestBill::WhyWord(bill.why) << (bill.at ? " at " + std::to_string(bill.at) : std::string()) << ", "
            << static_cast<std::uint64_t>(bill.copper) << " c, " << Fixed(bill.minutes) << " min, skill " << bill.skill
            << ", quests";
        for (std::uint32_t const quest : bill.quests)
            out << ' ' << quest;
        out << ", recipes";
        for (std::uint32_t const recipe : bill.recipes)
            out << ' ' << recipe;
        out << ", lacks";
        for (QuestBill::Lack const& lack : bill.lacks)
            out << ' ' << lack.item << 'x' << lack.units;
        out << ", first " << static_cast<int>(bill.first) << ' ' << bill.firstId << ", " << bill.states << " states";
        return out.str();
    };
    auto const sorted = [](std::vector<std::uint32_t> list)
    {
        std::sort(list.begin(), list.end());
        return list;
    };
    using Ids = std::vector<std::uint32_t>;
    Market::View const plain = marketOf({});
    PathBot const smith = botOf(HUMAN, 55, SMITH, 265);
    PathBot const orc = botOf(ORC, 55, SMITH, 265);

    // the armour smith's whole chain, where nobody lists a mithril order piece
    QuestBill::Bill const armour = billOf(smith, plain, 5283);
    Check(armour.Open() && sorted(armour.quests) == Ids({2758, 2759, 2760, 2761, 2762, 2763, 2771, 2772, 2773, 5283}) &&
              armour.quests.back() == 5283,
          "WPC7b: the alliance armour smith's bill names nine earlier quests: " + text(armour));
    Check(sorted(armour.recipes) == Ids({9945, 9950, 9952, 9972, 9979, 9980}),
          "WPC7b: and the six recipes quests teach: " + text(armour));
    Check(armour.first == QuestBill::First::Get && armour.firstId == 6040 && armour.quests.front() == 2758,
          "WPC7b: its first step is the first quest's hand-in: " + text(armour));
    PathBot holds = smith;
    holds.held = {{6040, 6}};
    QuestBill::Bill const ready = billOf(holds, plain, 5283);
    Check(ready.first == QuestBill::First::Quest && ready.firstId == 2758 && ready.copper < armour.copper,
          "WPC7b: with the hand-in held it is the quest itself: " + text(ready));
    PathBot unlearned = smith;
    std::erase(unlearned.knownRecipes, 7223u);
    QuestBill::Bill const learns = billOf(unlearned, plain, 5283);
    Check(learns.first == QuestBill::First::Learn && learns.firstId == 7223 && learns.copper > armour.copper,
          "WPC7b: a recipe a trainer teaches comes before the hand-in it makes: " + text(learns));
    QuestBill::Bill const horde = billOf(orc, plain, 5301);
    Check(horde.Open() && sorted(horde.quests) == Ids({2756, 2757, 2760, 2761, 2762, 2763, 2771, 2772, 2773, 5301}),
          "WPC7b: the horde armour smith's by its own first two: " + text(horde));
    // bought where that is cheaper
    QuestBill::Bill const bought = billOf(smith, marketOf({{7935, 2000}, {7936, 2000}, {7937, 2000}}), 5283);
    Check(bought.quests == Ids({5283}) && bought.recipes.empty() && bought.lacks.size() == 3 &&
              bought.first == QuestBill::First::Get && bought.value < armour.value,
          "WPC7b: or three pieces bought at the auction house: " + text(bought));
    QuestBill::Bill const dear =
        billOf(smith, marketOf({{7935, MADE_COPPER}, {7936, MADE_COPPER}, {7937, MADE_COPPER}}), 5283);
    Check(dear.quests.size() == 10 && Near(dear.value, armour.value),
          "WPC7b: pieces listed dearer than the chain leave it: " + text(dear));
    // done and left
    PathBot half = smith;
    half.quests.rewarded = {2758, 2759, 2760, 2761, 2762, 2763};
    for (std::uint32_t const spell : {9945u, 9950u, 9952u})
        half.knownRecipes.push_back(spell);
    QuestBill::Bill const rest = billOf(half, plain, 5283);
    Check(sorted(rest.quests) == Ids({2771, 2772, 2773, 5283}) && rest.value < armour.value,
          "WPC7b: rewarded quests and known recipes are off the bill: " + text(rest));
    PathBot gave = smith;
    gave.quests.givenUp = {2760};
    QuestBill::Bill const given = billOf(gave, plain, 5283);
    Check(!given.Open(), "WPC7b: a given-up quest of the chain closes it: " + text(given));
    PathBot weapon = smith;
    weapon.quests.rewarded = {5284};
    QuestBill::Bill const other = billOf(weapon, plain, 5283);
    Check(other.why == QuestBill::Why::Group, "WPC7b: the weaponsmith learns no armour smithing: " + text(other));
    Check(billOf(smith, plain, 5301).why == QuestBill::Why::Side, "WPC7b: the other side's quest is not the bot's");
    Check(billOf(botOf(HUMAN, 39, SMITH, 265), plain, 5283).why == QuestBill::Why::Level,
          "WPC7b: below its level the quest is closed");

    // the goblin engineer's first step is the delivery
    PathBot const engineer = botOf(HUMAN, 40, ENGINEER, 225);
    QuestBill::Bill const goblin = billOf(engineer, plain, 3639);
    Check(goblin.Open() && goblin.quests.size() == 2 && goblin.first == QuestBill::First::Quest &&
              goblin.firstId == goblin.quests.front() && goblin.firstId != 3639,
          "WPC7b: the goblin engineer's first step is the delivery: " + text(goblin));

    // the tribal leatherworker's two patterns are quests' rewards; the dragonscale's come from no vendor and no quest
    for (auto const& [race, quest, first] : {std::tuple{HUMAN, 5143u, 2847u}, std::tuple{ORC, 5148u, 2854u}})
    {
        QuestBill::Bill const tribal = billOf(botOf(race, 55, LEATHER, 250), plain, quest);
        Check(tribal.Open() && sorted(tribal.quests) == Ids({first, first + 2, first + 3, quest}) &&
                  sorted(tribal.recipes) == Ids({10509, 10544, 10546}) && tribal.quests.front() == first,
              "WPC7b: the tribal leatherworker's bill names three earlier quests: " + text(tribal));
    }
    PathBot const leather = botOf(HUMAN, 55, LEATHER, 250);
    QuestBill::Bill const scales = billOf(leather, plain, 5141);
    Check(scales.why == QuestBill::Why::NoWay && scales.at == 8203,
          "WPC7b: the dragonscale's hand-in has no way where nobody lists it: " + text(scales));
    QuestBill::Bill const patterns = billOf(leather, marketOf({{8395, 8000}, {8398, 9000}}), 5141);
    Check(patterns.Open() && patterns.recipes == Ids({10525, 10542}) && patterns.first == QuestBill::First::Learn,
          "WPC7b: with its patterns listed it is learned and made: " + text(patterns));

    // a level-55 smith may choose the level-40 quest: the ornate boots are learned by 2772
    PathWorld const world = worldOf(plain);
    Weigher const weigher(smith, world);
    Learning const boots = weigher.LearnOf(*index.RecipeOf(9979));
    Check(boots.ok && boots.step && boots.quest == 2772 && boots.fee && boots.minutes > 0.0,
          "WPC7b: a level-55 smith learns the ornate boots by the level-40 quest");
    PathBot younger = smith;
    younger.level = 39;
    Check(!Weigher(younger, world).LearnOf(*index.RecipeOf(9979)).ok, "WPC7b: a level-39 smith does not");
    Path const weighed = weigher.Weigh();
    for (Purchase const& need : weighed.needs)
        Check(!need.quest || !need.item, "WPC7b: a quest's recipe is no item to buy");

    // a reading, no check: a smith's weigh with the bills and without
    for (bool const bills : {false, true})
    {
        PathWorld timed = world;
        if (!bills)
            timed.questWork = {};
        auto const started = std::chrono::steady_clock::now();
        for (int i = 0; i < 10; ++i)
            (void)Weigher(smith, timed).Weigh();
        std::cout << "a smith's weigh " << (bills ? "with" : "without") << " the bills: "
                  << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 10
                  << " ms\n";
    }

    file << "## 1b. The bills of the specialisation quests (WPC7b)\n\nA level-55 bot (engineers 40) at skill 265 "
            "(leather 250, engineers 225) with its trainers' recipes; materials listed at four times their stand-in "
            "sell price, made pieces not listed, a minute per quest and no way.\n\n";
    struct Row
    {
        std::uint32_t quest;
        std::uint8_t race;
        std::uint32_t level;
        std::uint16_t skill;
        std::uint32_t value;
    };
    std::uint32_t most = 0;
    for (Row const& row : std::vector<Row>{{5283, HUMAN, 55, SMITH, 265},
                                           {5301, ORC, 55, SMITH, 265},
                                           {5284, HUMAN, 55, SMITH, 265},
                                           {5302, ORC, 55, SMITH, 265},
                                           {5141, HUMAN, 55, LEATHER, 250},
                                           {5145, ORC, 55, LEATHER, 250},
                                           {5143, HUMAN, 55, LEATHER, 250},
                                           {5148, ORC, 55, LEATHER, 250},
                                           {5144, HUMAN, 55, LEATHER, 250},
                                           {5146, ORC, 55, LEATHER, 250},
                                           {3639, HUMAN, 40, ENGINEER, 225},
                                           {3641, HUMAN, 40, ENGINEER, 225},
                                           {3643, ORC, 40, ENGINEER, 225}})
    {
        QuestBill::Bill const bill = billOf(botOf(row.race, row.level, row.skill, row.value), plain, row.quest);
        most = std::max(most, bill.states);
        file << "- " << row.quest << ": " << text(bill) << '\n';
        std::cout << "bill " << row.quest << ": " << text(bill) << '\n';
    }
    file << '\n';
    Check(most && most < QuestBill::MAX_STATES / 4,
          "WPC7b: the real chains stay far below the search's bound: " + std::to_string(most));

    // WPC43: the specialisation each sample bot takes. What a piece it makes is worth to it is the gear rule's own
    // (GearWorth::Worth) in one of sixteen equal slots, scored by item level alone, over a worn one three levels below
    // the bot, up to the profession's look-ahead of levels; the armour it wears is given
    file << "## 1c. The specialisations of the sample bots (WPC43)\n\nMaterials listed at four times their stand-in "
            "sell "
            "price; what a piece is worth to the bot by the gear rule, scored by item level alone.\n\n";
    index = Specialised(root, std::move(index));
    {
        // WPC7c: the pieces a smith of level 52 at 260 would learn by a lesson stand behind hundreds of others, those
        // of the master smiths behind a second one
        std::set<std::uint32_t> asked;
        for (UpgradeCandidate const& candidate :
             UpgradeCandidates(index, {52, [](std::uint16_t skill) { return skill == SMITH ? 260u : 0u; },
                                       [](std::uint32_t) { return false; }, [](std::uint16_t) { return 255u; }}))
            if (candidate.specialisation)
                asked.insert(candidate.item);
        Check(asked == std::set<std::uint32_t>{30069, 30070, 30071, 30072, 30073},
              "WPC7c: a real smith of level 52 is asked the two leggings and the three weapons of the first lessons");
        // the lesson taken, its pieces stay uses: what the quest was chosen for is still learned and made
        std::set<std::uint32_t> own;
        for (UpgradeCandidate const& candidate : UpgradeCandidates(
                 index, {52, [](std::uint16_t skill) { return skill == SMITH ? 260u : 0u; },
                         [](std::uint32_t spell) { return spell == WEAPONSMITH; }, [](std::uint16_t) { return 255u; }}))
            own.insert(candidate.item);
        Check(own.count(30071) && own.count(30072) && own.count(30073),
              "WPC7c: a real weapon smith of level 52 is still asked the three weapons its lesson opened");
    }
    auto const everything = [&]
    {
        std::map<std::uint32_t, std::uint32_t> pieces;
        for (std::uint32_t const item : made)
            if (ItemFact const* const fact = index.Item(item); fact && fact->quality < 4)
                pieces[item] = static_cast<std::uint32_t>(4 * SellStandIn(fact));
        return marketOf(pieces);
    }();
    struct Choice
    {
        char const* name;
        std::uint8_t race;
        std::uint8_t cls;
        std::uint32_t level;
        std::uint16_t skill;
        std::uint32_t value;
        std::uint32_t armour;  // the subclass it wears
    };
    constexpr std::uint8_t MAIL = 3;
    constexpr std::uint8_t LEATHER_ARMOUR = 2;
    constexpr std::uint8_t PLATE_ARMOUR = 4;
    constexpr std::uint8_t CLOTH = 1;
    constexpr double SLOTS = 16.0;
    constexpr std::uint32_t WORN_BELOW =
        3;  // what upgrades replaced lay 2 to 4 levels below the bot (GearWorthRules.h)
    constexpr std::uint16_t ALCHEMY = static_cast<std::uint16_t>(Skill::Alchemy);
    int choices = 0;
    for (Choice const& choice : std::vector<Choice>{
             {"smith in plate, alliance", HUMAN, ProfessionRules::WARRIOR, 42, SMITH, 225, PLATE_ARMOUR},
             {"smith in plate, horde", ORC, ProfessionRules::WARRIOR, 42, SMITH, 225, PLATE_ARMOUR},
             {"smith in mail, horde", ORC, ProfessionRules::SHAMAN, 42, SMITH, 225, MAIL},
             {"smith in mail, horde, at 60", ORC, ProfessionRules::SHAMAN, 60, SMITH, 290, MAIL},
             {"smith in plate, alliance, at 60", HUMAN, ProfessionRules::WARRIOR, 60, SMITH, 290, PLATE_ARMOUR},
             {"smith in plate, alliance, at 65", HUMAN, ProfessionRules::WARRIOR, 65, SMITH, 330, PLATE_ARMOUR},
             {"smith in mail, horde, at 65", ORC, ProfessionRules::SHAMAN, 65, SMITH, 330, MAIL},
             {"leatherworker in leather, alliance, at 65", HUMAN, ProfessionRules::ROGUE, 65, LEATHER, 330,
              LEATHER_ARMOUR},
             {"leatherworker in mail, horde, at 65", ORC, ProfessionRules::HUNTER, 65, LEATHER, 330, MAIL},
             {"smith in plate, alliance, at 70", HUMAN, ProfessionRules::WARRIOR, 70, SMITH, 360, PLATE_ARMOUR},
             {"smith in mail, horde, at 70", ORC, ProfessionRules::SHAMAN, 70, SMITH, 360, MAIL},
             {"leatherworker in leather, alliance, at 70", HUMAN, ProfessionRules::ROGUE, 70, LEATHER, 360,
              LEATHER_ARMOUR},
             {"leatherworker in mail, horde, at 70", ORC, ProfessionRules::HUNTER, 70, LEATHER, 360, MAIL},
             {"engineer, horde, at 70", ORC, ProfessionRules::WARRIOR, 70, ENGINEER, 360, PLATE_ARMOUR},
             {"engineer, alliance, at 60", HUMAN, ProfessionRules::WARRIOR, 60, ENGINEER, 300, PLATE_ARMOUR},
             {"leatherworker in leather, alliance", HUMAN, ProfessionRules::ROGUE, 45, LEATHER, 235, LEATHER_ARMOUR},
             {"leatherworker in leather, horde", ORC, ProfessionRules::ROGUE, 45, LEATHER, 235, LEATHER_ARMOUR},
             {"leatherworker in mail, horde", ORC, ProfessionRules::HUNTER, 45, LEATHER, 235, MAIL},
             {"engineer, alliance", HUMAN, ProfessionRules::WARRIOR, 35, ENGINEER, 205, MAIL},
             {"engineer, horde", ORC, ProfessionRules::WARRIOR, 35, ENGINEER, 205, MAIL},
             {"alchemist, alliance", HUMAN, ProfessionRules::MAGE, 68, ALCHEMY, 350, CLOTH},
             {"tailor, alliance", HUMAN, ProfessionRules::MAGE, 70, TAILOR, 370, CLOTH}})
        for (bool const listed : {false, true})
        {
            PathBot bot = botOf(choice.race, choice.level, choice.skill, choice.value);
            bot.cls = choice.cls;
            bot.skills = {{choice.skill, choice.value, choice.value <= 300 ? 300u : 375u}};
            AllTools(index, bot);
            Wants(index, bot);
            bot.uses.clear();
            std::uint32_t const band = WorldTravel::LevelBand(choice.level);
            std::uint32_t const soon = choice.level + ProfessionRules::SoonLevels(choice.level);
            float const worn = static_cast<float>(choice.level - WORN_BELOW);
            std::set<std::uint32_t> seen;
            for (Recipe const& recipe : index.Recipes())
            {
                ItemFact const* const fact = recipe.product ? index.Item(recipe.product) : nullptr;
                if (recipe.skill != choice.skill || !fact || fact->requiredLevel > soon ||
                    (fact->itemClass != ITEM_CLASS_WEAPON && fact->itemClass != ITEM_CLASS_ARMOR) ||
                    (fact->itemClass == ITEM_CLASS_ARMOR && fact->subClass && fact->subClass != choice.armour) ||
                    (fact->allowableClass && !(fact->allowableClass & ProfessionRules::ClassBit(choice.cls))))
                    continue;
                GearWorth::WorthInput in;
                in.itemScore = static_cast<float>(fact->itemLevel);
                in.wornScore = worn;
                in.summedScore = static_cast<float>(SLOTS) * worn;
                in.level = choice.level;
                in.itemLevel = fact->itemLevel;
                in.earnCopperPerMinute = WorldTravel::DEFAULT_SLOT_BANDS[band].EarnCopperPerMinute;
                in.hoursPerLevel = GearWorth::HoursPerLevel(choice.level);
                if (std::uint32_t const worth = GearWorth::Worth(in); worth && seen.insert(fact->id).second)
                    bot.uses.push_back(
                        {fact->id, 0, static_cast<float>(worth), fact->requiredLevel, 1u << fact->inventoryType});
            }
            PathWorld const paths = worldOf(listed ? everything : plain);
            Weigher const taker(bot, paths);
            Path const path = taker.Weigh();
            std::ostringstream line;
            line << choice.name << " (level " << choice.level << ", skill " << choice.value << ", pieces "
                 << (listed ? "listed" : "not listed") << "): ";
            std::vector<std::uint32_t> const taught = SpecialisationsBy(index, path.quest.quests);
            line << (taught.empty() ? std::string("none") : NameOf(index, taught.front()));
            choices += !taught.empty();
            line << (path.quest.id ? " (its quest " + std::to_string(path.quest.id) + ")" : std::string());
            for (Recipes::Specialisation const& specialisation : index.Specialisations())
            {
                if (specialisation.skill != choice.skill || specialisation.parent)
                    continue;
                Brings const brings = taker.SpecialisationBrings(specialisation);
                line << "; " << NameOf(index, specialisation.spell) << " brings " << Copper(brings.Total(), bot.rates)
                     << " (use " << Copper(brings.useSoon, bot.rates) << ", income " << Copper(brings.income, bot.rates)
                     << ") for a bill of ";
                std::string bills;
                std::string closed = "no quest";
                for (std::size_t const at : index.QuestsTeaching(specialisation.spell))
                {
                    QuestBill::Bill const& bill = taker.BillOf(index.Quests()[at].quest, choice.skill);
                    if (bill.Open())
                        bills = Copper(bill.value, bot.rates) + " (" + std::to_string(index.Quests()[at].quest) + ", " +
                                Fixed(bill.copper, 0) + " c, " + Fixed(bill.minutes) + " min)";
                    else if (bill.why != QuestBill::Why::Side)
                        closed = QuestBill::WhyWord(bill.why) + std::string(" at ") + std::to_string(bill.at);
                }
                line << (bills.empty() ? closed : bills);
                for (Stretch const& stretch : path.weighed)
                    if (stretch.milestoneId == specialisation.spell)
                        line << ", " << stretch.from << "->" << stretch.to << ", net "
                             << Copper(stretch.netWorth, bot.rates) << ", " << ReasonWord(stretch.reason);
            }
            file << "- " << line.str() << '\n';
            std::cout << "sample specialisation: " << line.str() << '\n';
        }
    file << '\n';
    std::cout << "sample specialisations: " << choices << " bots take one\n";
}

// WPC7d: how many paths plan a recipe item no vendor sells the bot, by the rule before WPC41 (any vendor that lists it,
// no standing asked) and by the index's own terms. The before side is a second index that says so
void CheckVendorTerms(std::ostream& file, RecipeIndex const& index, World const& facts)
{
    constexpr float SLOW_EARNER = 3.0f;        // times the band's time a copper takes to earn
    constexpr float WANTED_WORTH = 100000.0f;  // copper: more than any such recipe and its materials
    std::vector<Recipe> recipes;
    for (Recipe const& recipe : index.Recipes())
        if (!Recipes::IsScrollKey(recipe.spell))
            recipes.push_back(recipe);
    auto const built = [&index](std::vector<Recipe> from, std::vector<VendorRow> vendors)
    {
        RecipeIndex made = RecipeIndex::FromRecords(std::move(from), index.Rungs(), index.Processes(), index.Items(),
                                                    std::move(vendors), index.Nodes());
        made.SetRates(index.Rates());
        return made;
    };
    RecipeIndex const real = built(recipes, index.Vendors());
    // for the bots that want one piece: their materials on sale, or the sample world blocks the climb for lack of them
    std::vector<VendorRow> stocked = index.Vendors();
    for (Recipe const& recipe : recipes)
        if (!recipe.trainers && !recipe.items.empty())
            for (ItemCount const& reagent : recipe.reagents)
                if (std::none_of(stocked.begin(), stocked.end(),
                                 [&reagent](VendorRow const& row) { return row.item == reagent.item; }))
                    stocked.push_back({reagent.item,
                                       static_cast<std::uint32_t>(std::max(1.0, SellStandIn(index.Item(reagent.item)))),
                                       1, 1, 0});
    RecipeIndex const realStocked = built(recipes, stocked);
    for (Recipe& recipe : recipes)
        for (RecipeSource& source : recipe.items)
        {
            source.goldVendors = source.vendors;
            source.standingFaction = 0;
            source.standingRank = 0;
        }
    RecipeIndex const before = built(recipes, index.Vendors());
    RecipeIndex const beforeStocked = built(std::move(recipes), stocked);
    auto const refused = [&real](PathBot const& bot, Path const& path)
    {
        auto const rankOf = [&bot](std::uint32_t faction) { return Recipes::RankIn(bot.standings, faction); };
        // a learn step of any stretch weighed, or a need: no trainer lists the recipe and no vendor sells it the bot
        auto const unsold = [&](std::uint32_t spell)
        {
            for (Recipe const& recipe : real.Recipes())
                if (recipe.spell == spell)
                    return !recipe.trainers && !recipe.items.empty() &&
                           std::none_of(recipe.items.begin(), recipe.items.end(), [&rankOf](RecipeSource const& source)
                                        { return Recipes::CanBuyRecipe(source, Materials::BOTH_SIDES, rankOf); });
            return false;
        };
        for (Purchase const& need : path.needs)
            if (need.kind == StepKind::Learn && !need.quest && unsold(need.spell))
                return true;
        for (Stretch const& stretch : path.weighed)
            for (PathStep const& step : stretch.steps)
                if (step.kind == StepKind::Learn && !step.quest && unsold(step.id))
                    return true;
        return false;
    };
    PathWorld const oldWorld = WorldOf(before, facts);
    PathWorld const newWorld = WorldOf(real, facts);
    PathWorld const stockedOld = WorldOf(beforeStocked, facts);
    PathWorld const stockedNew = WorldOf(realStocked, facts);
    int bots = 0;
    int old = 0;
    int now = 0;
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        for (std::uint32_t skill = 50; skill <= PATH_TOP; skill += 10)
        {
            PathBot bot;
            bot.level = std::max<std::uint32_t>(10, skill / 5);
            bot.cls = ProfessionRules::WARRIOR;
            bot.money = FLUSH_COPPER_PER_LEVEL * bot.level;
            bot.rates = RatesOf(bot.level, Planner::Goals::NEED_FLUSH);
            bot.skills = {{Id(info.Which), skill, std::min<std::uint32_t>(PATH_TOP, (skill / 75 + 1) * 75)}};
            bot.zones = {12, 40, 38, 44, 10, 11, 33, 405, 45, 47, 440, 51, 361, 28, 490};
            AllTools(real, bot);
            Wants(real, bot);
            Path const first = Weigher(bot, oldWorld).Weigh();
            Path const second = Weigher(bot, newWorld).Weigh();
            if (first.weighed.empty() && second.weighed.empty())
                continue;
            ++bots;
            old += refused(bot, first);
            now += refused(bot, second);
        }
    // the sample bots' own wants reach none of them, so one bot more for each such recipe: it wants what it makes
    int wanting = 0;
    int oldWanting = 0;
    int nowWanting = 0;
    for (Recipe const& recipe : real.Recipes())
    {
        ItemFact const* const made = recipe.product ? real.Item(recipe.product) : nullptr;
        if (!made || recipe.trainers || recipe.items.empty() || recipe.yellow > PATH_TOP ||
            std::any_of(recipe.items.begin(), recipe.items.end(),
                        [](RecipeSource const& source) { return source.goldVendors && !source.standingFaction; }) ||
            std::none_of(recipe.items.begin(), recipe.items.end(),
                         [](RecipeSource const& source) { return source.vendors && source.buyCopper; }))
            continue;
        // below the skill the recipe item asks, so the recipe is a milestone ahead
        std::uint32_t const skill = std::max<std::uint32_t>(11, ItemRecipeSkill(recipe)) - 10;
        PathBot bot;
        bot.level = 60;
        bot.cls = ProfessionRules::WARRIOR;
        bot.money = FLUSH_COPPER_PER_LEVEL * bot.level;
        // a slow earner: with dear time a dearer recipe never pays
        bot.rates = RatesOf(bot.level, Planner::Goals::NEED_FLUSH);
        bot.rates.exchange *= SLOW_EARNER;
        bot.rates.factor *= SLOW_EARNER;
        bot.skills = {{recipe.skill, skill, std::min<std::uint32_t>(PATH_TOP, (skill / 75 + 1) * 75)}};
        bot.zones = {12, 40, 38, 44, 10, 11, 33, 405, 45, 47, 440, 51, 361, 28, 490};
        AllTools(real, bot);
        bot.uses = {{made->id, 0, WANTED_WORTH, 1, 1u << made->inventoryType}};
        ++wanting;
        oldWanting += refused(bot, Weigher(bot, stockedOld).Weigh());
        nowWanting += refused(bot, Weigher(bot, stockedNew).Weigh());
    }
    std::ostringstream line;
    line << "vendor terms (WPC41): of " << bots << " sample paths " << old
         << " planned a recipe no vendor sells the bot before, " << now << " after; of " << wanting
         << " bots that want such a recipe's piece " << oldWanting << " before, " << nowWanting << " after";
    file << "## WPC7d\n\n" << line.str() << "\n\n";
    std::cout << line.str() << '\n';
    Check(oldWanting > 0, "WPC7d control: by the rule before WPC41 some path holds a recipe the index refuses");
    Check(!now && !nowWanting, "WPC7d: no path holds a recipe item no vendor sells the bot");
}

// WPC50: Heavy Mithril Boots on the dump, a trainer's at 235 (M8-1): the smith that climbed for them buys them there
// and at any skill above, until it knows them
void CheckBoots(RecipeIndex const& index, World const& facts)
{
    constexpr std::uint32_t R_BOOTS = 9968;
    constexpr std::uint32_t BOOTS = 7933;
    constexpr std::uint32_t MITHRIL_BAR = 3860;
    constexpr std::uint32_t THICK_LEATHER = 4304;
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    for (std::uint32_t const item : {MITHRIL_BAR, THICK_LEATHER})
    {
        snapshot->items[item].typical.unitPrice = 300;
        snapshot->items[item].typical.sample = 10;
        snapshot->items[item].typical.weight = 10.0;
    }
    PathWorld world = WorldOf(index, facts);
    world.market = {snapshot, {}, {}, {}};
    PathBot smith = HandBot();
    smith.level = 45;
    smith.skills = {{SMITH, 230, 300}, {MINER, 230, 300}};
    smith.rates.minuteValue = 1.0f;
    smith.uses = {{BOOTS, 0, 60000.0f, 45}};
    AllTools(index, smith);
    auto const needOf = [&](PathBot const& bot, WorthWay way) -> std::optional<Purchase>
    {
        PathWorld by = world;
        by.worth = way;
        Path const path = Weigher(bot, by).Weigh();
        for (Purchase const& need : path.needs)
            if (need.spell == R_BOOTS)
                return need;
        return std::nullopt;
    };
    Check(!needOf(smith, WorthWay::Net), "WPC50 boots: not a need below their skill");
    for (std::uint32_t const at : {235u, 240u, 245u})
    {
        smith.skills[0].value = at;
        std::optional<Purchase> const need = needOf(smith, WorthWay::Net);
        std::cout << "boots (WPC50) at " << at << ": " << (need ? static_cast<int>(need->cause) : 0) << ", "
                  << (need ? need->copper : 0) << " c\n";
        Check(need && need->copper == 20000 && !need->item, "WPC50 boots: a need at " + std::to_string(at));
    }
    Check(!needOf(smith, WorthWay::Never), "WPC50 control: before, a smith at 245 never bought them (caught)");
    smith.money = 19999;
    Check(!needOf(smith, WorthWay::Net), "WPC50 boots: not with less gold than their fee");
    smith.money = 100000;
    smith.knownRecipes = {R_BOOTS};
    Check(!needOf(smith, WorthWay::Net), "WPC50 boots: known, no need");
}

Recipes::ServerRates Fixture(std::string const& root, std::ostream& file, Recipes::ServerRates const* rates)
{
    std::ifstream in(root + "/tests/fixtures/recipe-index-dump.txt", std::ios::binary);
    std::string const text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    RecipeIndex index;
    std::string error;
    Check(RecipeIndex::Parse(text, index, error), "the dumped fixture parses: " + error);
    file << "Fixture: `" << text.substr(0, text.find('\n')) << "`; its yields at `" << RatesText(index.Rates())
         << "`\n\n";
    if (rates)
        index.SetRates(*rates);
    file << "Rates of the decisions and paths: `" << RatesText(index.Rates()) << "`\n\n";

    World facts;
    for (ItemFact const& fact : index.Items())
        facts.sell[fact.id] = SellStandIn(&fact);
    for (std::uint32_t level = 1; level <= 80; ++level)
        facts.skinnables.push_back({0, level, KILL_MINUTES, 0.0f});
    facts.waters.push_back({0, FISH_CAST_MINUTES});

    Decisions(file, index, facts);
    CheckSessionClimb(index, facts);
    CheckBoots(index, facts);
    CheckQuestChains(root, file, text, facts);
    CheckVendorTerms(file, index, facts);

    World pathFacts = facts;
    pathFacts.sell.clear();
    file << "## 2. Cheapest path from 1 to 300 per profession\n\n";
    Paths(file, index, pathFacts, "2a. At vendor and gathering costs", {});

    // the loot table: every base material without a source, priced as if looted at its stand-in sell price
    std::vector<VendorRow> vendors = index.Vendors();
    std::set<std::uint32_t> loot;
    Materials::Bot all;
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        all.skills[Id(info.Which)] = PATH_TOP;
    all.rates = RatesOf(MIDDLE_RATE_LEVEL, Planner::Goals::NEED_AT_RESERVE);
    Materials::Pricer const pricer(index, all);
    for (Recipe const& recipe : index.Recipes())
        for (ItemCount const& reagent : recipe.reagents)
            if (!loot.count(reagent.item) && pricer.UnitCost(reagent.item).Blocked())
            {
                loot.insert(reagent.item);
                auto const price = static_cast<std::uint32_t>(std::max(1.0, SellStandIn(index.Item(reagent.item))));
                auto const row = std::find_if(vendors.begin(), vendors.end(), [&reagent](VendorRow const& vendor)
                                              { return vendor.item == reagent.item; });
                if (row == vendors.end())
                    vendors.push_back({reagent.item, price, 1, 1, 0});
                else
                    *row = {reagent.item, price, 1, 1, row->limited};
            }
    RecipeIndex looted = RecipeIndex::FromRecords(index.Recipes(), index.Rungs(), index.Processes(), index.Items(),
                                                  vendors, index.Nodes());
    looted.SetRates(index.Rates());
    Paths(file, looted, pathFacts,
          "2b. With looted materials (" + std::to_string(loot.size()) + " materials without a source priced as loot)",
          loot);
    return index.Rates();
}
}  // namespace

int main(int argc, char** argv)
{
    std::string const root = argc > 1 ? argv[1] : ".";
    std::string const out =
        argc > 2 ? argv[2] : (std::filesystem::temp_directory_path() / "skill-path-printed.md").string();
    Recipes::ServerRates const ours = EconomyCases::Ours();
    bool const atOurs = argc > 3 && std::string(argv[3]) == "ours";
    std::ostringstream file;
    file << (atOurs ? "# WR29: the skill path's printed decisions and paths at our rates"
                    : "# WR10: the skill path's printed decisions and paths")
         << "\n\nGenerated by `tests/skill-path-selftest.cpp` (seed " << SEED << ").\n\n";
    CheckChances();
    CheckEconomySkill();
    CheckQueueWorth();
    CheckSupply();
    CheckKnownAboveSkill();
    CheckHand();
    CheckAuctionRecipes();
    CheckRecipeTerms();
    CheckMissedRecipes();
    CheckSidesAndRanks();
    CheckAbilityGuard();
    CheckDropSources();
    CheckDependencies();
    CheckPartRecipes();
    CheckAskedPart();
    CheckWorthwhile();
    CheckDisenchantOutlet();
    CheckProcessingClaims();
    CheckSaleClaim();
    CheckWaits();
    CheckFirstLot();
    CheckSaleAsks();
    CheckResearch();
    CheckFinds(root);
    CheckBooks();
    CheckKeptReagent();
    CheckOtherLines();
    CheckSharedOthers();
    CheckScrollClaims();
    CheckPerkUse();
    CheckOwnPiece();
    CheckScrollFirstLot();
    CheckQuestBounds();
    CheckQuestHandIns();
    CheckSpecialisations();
    CheckUpgradeCandidates();
    CheckUpgradeSplit(root);
    CheckHeldGoods();
    CheckQuestMilestones();
    CheckPlayedZones();
    std::ostringstream search;
    Search(search);
    std::ostringstream fixture;
    Recipes::ServerRates const printed = Fixture(root, fixture, atOurs ? &ours : nullptr);
    std::ostringstream assumptions;
    Assumptions(assumptions, printed);
    file << fixture.str();
    file << search.str() << assumptions.str();
    std::ofstream written(out, std::ios::binary);
    written << file.str();
    CheckEachEdges();
    CheckEachCoverage();
    std::cout << "tables: " << out << '\n';
    std::cout << "SKILL path selftest: " << passed + failed << " checks, " << failed << " failed ("
              << (failed ? "FAIL" : "PASS") << ")\n";
    return failed ? 1 : 0;
}
