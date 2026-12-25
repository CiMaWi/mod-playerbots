/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone harness of the need factor and sickness in the planner (upkeep WU16): upkeep's needs list
// (UpkeepNeedRules.h) bridged into the goal model (NeedGoalBridge.h, GoalModel.h). Named scenarios print their ranked
// options with the reasons: a bot 12 g short at 39 for journeyman riding values copper more, and quests again once
// the rank is bought; a bot with its reserve covered quests on; a frugal bot saves earlier than a spendthrift; a sick
// bot rests. No bot here is offered a Money option: only strength's earning is one (SG8), and no checkpoint is asked.
// Then an invariant search over generated snapshots (seed and count printed, the first counterexample shown):
//  I1 lowering the gold never lowers an earning option's value per minute and never raises the route's; a broke bot
//     with a shortfall is offered no Money option, and past its first zone keeps the copper-heavy spot as a grind
//  I2 a bot without a shortfall has no Money option and is not short of the reserve
//  I3 a sick bot's first option is Rest, reason sick, and no option fights or walks to a fight
//  I4 every option has a reason and finite values, and the ranking is deterministic
// With `--repo <module root>` the skill path live (professions WR11, SkillPathBridge.h) on the dumped recipe index:
// a worthwhile stretch yields needs and a queue, one that is not yields none; a poorer bot's stretch spends no more
// copper; the same snapshot gives the same path (the worker's and the bot thread's); the cost per plan, timed.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "AuctionBuyList.h"
#include "AuctionRules.h"
#include "BankMailTypes.h"
#include "GoalModel.h"
#include "GoalModelHarness.h"
#include "NeedGoalBridge.h"
#include "SkillPathBridge.h"
#include "upkeep-fixture.h"

namespace
{
using Goals::GoalKind;
using Goals::Option;
using Goals::Ranked;
using Goals::Situation;

constexpr std::uint32_t SPOT_XP = 11;
constexpr std::uint32_t SPOT_GOLD = 12;
constexpr float ROUTE_MINUTES = 20.0f;
constexpr float ROUTE_XP_SHARE = 0.95f;         // the route's rate: this share of the band's XP per minute
constexpr float GOLD_SPOT_XP_SHARE = 0.3f;      // the copper-heavy spot: little XP ...
constexpr float GOLD_SPOT_COPPER_SHARE = 0.6f;  // ... and copper worth 0.6 of the band rate at the reserve
constexpr float XP_SPOT_XP_SHARE = 0.8f;
constexpr float XP_SPOT_COPPER_SHARE = 0.05f;
constexpr std::uint32_t SICK_MS = 5 * 60 * 1000;
constexpr float WALK_MINUTES_PER_HOUR = 50.0f;    // a bot that walks most of its hour ...
constexpr float EARN_COPPER_PER_MINUTE = 250.0f;  // ... and earns well: journeyman riding (60 g) pays for itself at 39
constexpr std::uint64_t DEFAULT_SEED = 0x5EEDC0FFEEULL;
constexpr int DEFAULT_SNAPSHOTS = 20000;
constexpr float TOLERANCE = 1e-4f;

float BandXp(std::uint8_t level) { return Goals::BAND_XP_PER_MINUTE[WorldTravel::LevelBand(level)]; }

// The e the cases were written for: the band estimates before economy EC4 set the measured 80 and 260
float BandEarn(std::uint8_t level)
{
    constexpr std::array<std::uint32_t, WorldTravel::LEVEL_BAND_COUNT> CASE_EARN = {30, 100, 250, 500, 1000};
    return static_cast<float>(CASE_EARN[WorldTravel::LevelBand(level)]);
}

// The named scenarios' rates, as the bot's slot measure would give them
NeedRates Walker(std::uint8_t level)
{
    NeedRates rates = Rates(level, WALK_MINUTES_PER_HOUR);
    rates.earnCopperPerMinute = EARN_COPPER_PER_MINUTE;
    return rates;
}

// A fixture bot placed where the goal model can rank its options
Snapshot PlanBot(UpkeepIndex const& index, std::uint8_t cls, std::uint8_t level, std::uint32_t money,
                 std::uint8_t trainedTo, std::vector<std::uint32_t> const& riding, int thrift)
{
    Snapshot bot = Bot(index, cls, level, money, trainedTo, riding);
    Snapshot const placed = GoalHarness::Bot(level, money);
    bot.bot = placed.bot;
    bot.position = placed.position;
    bot.zone = placed.zone;
    bot.area = placed.area;
    bot.bagSlots = placed.bagSlots;
    bot.bagFree = placed.bagFree;
    bot.runSpeed = placed.runSpeed;
    bot.traits = Traits(thrift, 0, false);
    return bot;
}

Goals::GrindSpot SpotFor(std::uint32_t id, std::uint8_t level, float xpShare, float copperShare)
{
    Goals::GrindSpot spot = GoalHarness::Spot(id, xpShare * BandXp(level), copperShare * BandEarn(level),
                                              level > 1 ? level - 1u : 1u, level + 1u);
    spot.travelMinutes = 0.0f;
    return spot;
}

// The situation every case ranks: an XP near route, an XP spot and a copper-heavy spot, the needs
// bridged in
Ranked Plan(Snapshot const& bot, NeedList const& needs)
{
    Situation situation = GoalHarness::Base();
    NeedBridge::Fill(situation, NeedBridge::InputsOf(needs));
    situation.spots = {SpotFor(SPOT_XP, bot.level, XP_SPOT_XP_SHARE, XP_SPOT_COPPER_SHARE),
                       SpotFor(SPOT_GOLD, bot.level, GOLD_SPOT_XP_SHARE, GOLD_SPOT_COPPER_SHARE)};
    Goals::RoutePlan const nearRoute =
        GoalHarness::NearRoute(bot, situation, ROUTE_XP_SHARE * BandXp(bot.level) * ROUTE_MINUTES, 0.0f, ROUTE_MINUTES);
    situation.route = &nearRoute;
    return Goals::Rank(bot, situation);
}

void Print(std::string const& who, NeedList const& needs, Ranked const& ranked)
{
    std::cout << "  " << who << ": reserve " << Money(needs.reserve) << ", shortfall " << Money(needs.shortfall)
              << (ranked.shortText.empty() ? "" : " (" + ranked.shortText + ")") << "\n    "
              << GoalHarness::Summary(ranked) << "\n";
}

bool Fights(GoalKind kind)
{
    return kind == GoalKind::Quest || kind == GoalKind::Grind || kind == GoalKind::Money || kind == GoalKind::Gather ||
           kind == GoalKind::MoveZone;
}

Option const* Spot(Ranked const& ranked, std::uint32_t id)
{
    for (Option const& option : ranked.options)
        if (option.kind == GoalKind::Grind && option.target == id)
            return &option;
    return nullptr;
}

std::vector<std::uint32_t> const APPRENTICE = {SPELL_APPRENTICE};

// 12 g short at 39 for journeyman riding: the copper-heavy spot is a grind, after the quest route (QU37: the quest
// goal ranks before an interest), no Money option (SG8); at 40 with the rank bought and the reserve covered it quests
void ShortForRiding(UpkeepIndex const& index)
{
    std::cout << "12 g short for riding at 39:\n";
    NeedRates const rates = Walker(39);
    Snapshot bot = PlanBot(index, CLASS_WARRIOR, 39, 0, 39, APPRENTICE, 0);
    NeedList const broke = ComputeNeeds(bot, index, rates);
    bot.money = static_cast<std::uint32_t>(broke.reserve > 12 * GOLD ? broke.reserve - 12 * GOLD : 0);
    NeedList const needs = ComputeNeeds(bot, index, rates);
    Check(needs.reserveRiding > 0 && needs.shortfall == 12 * GOLD,
          "the case: journeyman riding in the reserve, 12 g short (reserve riding " + Money(needs.reserveRiding) + ")");
    Ranked const ranked = Plan(bot, needs);
    Print("short", needs, ranked);
    Option const* const earning = Spot(ranked, SPOT_GOLD);
    Check(earning && !GoalHarness::Has(ranked, GoalKind::Money) && GoalHarness::Top(ranked) &&
              GoalHarness::IsRoute(*GoalHarness::Top(ranked)) && ranked.need.shortOfReserve,
          "a short bot is offered the copper spot as a grind, after its quest route, and no Money option");
    Check(ranked.shortText.find("short for journeyman riding") != std::string::npos && ranked.shortfallCopper > 0,
          "the shortfall is named: " + ranked.shortText);

    Snapshot after = PlanBot(index, CLASS_WARRIOR, 40, 0, 40, {SPELL_APPRENTICE, SPELL_JOURNEYMAN}, 0);
    NeedRates const rates40 = Walker(40);
    after.money = static_cast<std::uint32_t>(ComputeNeeds(after, index, rates40).reserve);
    NeedList const covered = ComputeNeeds(after, index, rates40);
    Ranked const quests = Plan(after, covered);
    Print("rank bought at 40", covered, quests);
    Check(covered.shortfall == 0 && covered.reserveRiding == 0, "the bought rank leaves no shortfall");
    Check(GoalHarness::TopIs(quests, GoalKind::Quest, 0, Goals::ROUTE_REASON) &&
              !GoalHarness::Has(quests, GoalKind::Money) && !quests.need.shortOfReserve && quests.shortText.empty(),
          "the bot quests again");
}

// NR17: the stop planned for a mount ends with a word; money is what the earlier purchases left
void MountStopWords()
{
    std::cout << "the planned mount stop's end:\n";
    RankValue rank;
    rank.known = true;
    std::uint64_t const price = GOLD;
    // A bag of 50 s bought first out of the mount's money
    Check(std::string(MountStopEnd(rank, true, price, price - 50 * 100)) == "money", "money spent before: money");
    Check(std::string(MountStopEnd(rank, false, price, price)) == "not_sold", "no mount of the rank sold: not_sold");
    Check(std::string(MountStopEnd(rank, true, price, price)) == "not_due", "gold there, no purchase due: not_due");
    rank.known = false;
    Check(std::string(MountStopEnd(rank, true, price, price)) == "mount_no_rank", "rank not learned: mount_no_rank");
}

void ReserveCovered(UpkeepIndex const& index)
{
    std::cout << "reserve covered:\n";
    NeedRates const rates = Walker(39);
    Snapshot bot = PlanBot(index, CLASS_WARRIOR, 39, 0, 39, APPRENTICE, 0);
    bot.money = static_cast<std::uint32_t>(2 * ComputeNeeds(bot, index, rates).reserve);
    NeedList const needs = ComputeNeeds(bot, index, rates);
    Ranked const ranked = Plan(bot, needs);
    Print("twice the reserve", needs, ranked);
    Check(GoalHarness::TopIs(ranked, GoalKind::Quest, 0, Goals::ROUTE_REASON) &&
              !GoalHarness::Has(ranked, GoalKind::Money) && !ranked.need.shortOfReserve,
          "a covered bot quests on, not short of its reserve, no Money option");
}

void FrugalSavesEarlier(UpkeepIndex const& index)
{
    std::cout << "frugal and spendthrift with the same gold:\n";
    NeedRates const rates = Walker(39);
    Snapshot frugal = PlanBot(index, CLASS_WARRIOR, 39, 0, 39, APPRENTICE, 100);
    Snapshot spender = PlanBot(index, CLASS_WARRIOR, 39, 0, 39, APPRENTICE, -100);
    std::uint64_t const frugalReserve = ComputeNeeds(frugal, index, rates).reserve;
    frugal.money = spender.money = static_cast<std::uint32_t>(frugalReserve > GOLD ? frugalReserve - GOLD : 0);
    NeedList const frugalNeeds = ComputeNeeds(frugal, index, rates);
    NeedList const spenderNeeds = ComputeNeeds(spender, index, rates);
    Ranked const frugalRanked = Plan(frugal, frugalNeeds);
    Ranked const spenderRanked = Plan(spender, spenderNeeds);
    Print("frugal", frugalNeeds, frugalRanked);
    Print("spendthrift", spenderNeeds, spenderRanked);
    Option const* frugalSpot = Spot(frugalRanked, SPOT_GOLD);
    Option const* spenderSpot = Spot(spenderRanked, SPOT_GOLD);
    Check(frugalNeeds.reserve > spenderNeeds.reserve && frugalNeeds.shortfall > 0 && spenderNeeds.shortfall == 0,
          "the frugal bot's reserve is larger: it is short, the spendthrift is not");
    Check(frugalSpot && spenderSpot && frugalSpot->valuePerMinute > spenderSpot->valuePerMinute &&
              frugalRanked.need.factor > spenderRanked.need.factor && frugalRanked.need.shortOfReserve &&
              !spenderRanked.need.shortOfReserve && !GoalHarness::Has(frugalRanked, GoalKind::Money) &&
              !GoalHarness::Has(spenderRanked, GoalKind::Money),
          "the frugal bot values the copper spot more (its need factor) and is short of its reserve; the spendthrift "
          "is not; neither is offered a Money option");
}

void SickRests(UpkeepIndex const& index)
{
    std::cout << "sick:\n";
    NeedRates const rates = Walker(39);
    Snapshot bot = PlanBot(index, CLASS_WARRIOR, 39, 0, 39, APPRENTICE, 0);
    std::uint64_t const reserve = ComputeNeeds(bot, index, rates).reserve;
    bot.money = static_cast<std::uint32_t>(reserve > 12 * GOLD ? reserve - 12 * GOLD : 0);
    NeedList const needs = ComputeNeeds(bot, index, rates);
    Ranked const well = Plan(bot, needs);
    bot.sickMs = SICK_MS;
    Ranked const sick = Plan(bot, needs);
    Print("sick and short", needs, sick);
    bool fights = false;
    for (Option const& option : sick.options)
        fights = fights || Fights(option.kind);
    Check(GoalHarness::TopIs(sick, GoalKind::SickWait, 0, "sick") && !fights, "a sick bot rests; no option fights");
    bool allDropped = true;
    for (Option const& option : well.options)
    {
        bool dropped = false;
        for (Goals::Dropped const& out : sick.dropped)
            dropped = dropped || (out.kind == option.kind && out.target == option.target && out.reason == "sick");
        allDropped = allDropped && dropped;
    }
    Check(allDropped && !well.options.empty(), "every option the well bot ranks is dropped as sick");
}

struct Search
{
    std::mt19937_64 rng;
    int Pick(int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); }
};

std::string Dump(Snapshot const& bot, NeedList const& needs, Ranked const& ranked)
{
    return "level " + std::to_string(bot.level) + " class " + std::to_string(bot.cls) + " money " + Money(bot.money) +
           " reserve " + Money(needs.reserve) + " shortfall " + Money(needs.shortfall) + " scale " +
           std::to_string(needs.reserveScale) + " sick " + std::to_string(bot.sickMs) + " ms | " +
           GoalHarness::Summary(ranked);
}

void InvariantSearch(UpkeepIndex const& index, std::uint64_t seed, int count)
{
    std::cout << "invariant search: seed " << seed << ", " << count << " snapshots\n";
    constexpr std::array<std::uint8_t, 7> CLASSES = {1, 2, 3, 5, 8, 9, 11};
    constexpr std::array<std::uint32_t, 4> RANKS = {SPELL_APPRENTICE, SPELL_JOURNEYMAN, SPELL_EXPERT, SPELL_ARTISAN};
    Search search{std::mt19937_64(seed)};
    std::array<int, 4> violations{};
    std::array<int, 4> reached{};
    int brokeCases = 0;
    bool shown = false;
    auto const fail = [&violations, &shown](int invariant, std::string const& text)
    {
        ++violations[invariant];
        if (shown)
            return;
        shown = true;
        std::cout << "  first counterexample, I" << invariant + 1 << ": " << text << "\n";
    };
    for (int n = 0; n < count; ++n)
    {
        std::uint8_t const level = static_cast<std::uint8_t>(search.Pick(1, 80));
        std::uint8_t const cls = CLASSES[static_cast<std::size_t>(search.Pick(0, CLASSES.size() - 1))];
        std::uint8_t const trained = static_cast<std::uint8_t>(std::max(1, level - search.Pick(0, 6)));
        std::vector<std::uint32_t> riding(RANKS.begin(), RANKS.begin() + search.Pick(0, RANKS.size()));
        Snapshot bot = PlanBot(index, cls, level, 0, trained, riding, search.Pick(-100, 100));
        bot.traits->Values[TraitRules::Index(TraitRules::Trait::Orderliness)] =
            static_cast<std::int8_t>(search.Pick(-100, 100));
        bot.traits->Values[TraitRules::Index(TraitRules::Trait::Generosity)] =
            static_cast<std::int8_t>(search.Pick(-100, 100));
        if (search.Pick(0, 1))
        {
            bot.repairCost = static_cast<std::uint32_t>(search.Pick(0, level * 300));
            bot.lowestDurabilityPercent = static_cast<std::uint8_t>(search.Pick(0, 100));
            bot.durabilityPercent = static_cast<std::uint8_t>(search.Pick(bot.lowestDurabilityPercent, 100));
            bot.brokenItems = bot.lowestDurabilityPercent ? 0 : 1;
        }
        SetStock(bot, UpkeepStock::Food, static_cast<std::uint32_t>(search.Pick(0, 40)));
        if (!search.Pick(0, 3))
            bot.sickMs = static_cast<std::uint32_t>(search.Pick(1, 600000));
        NeedRates const rates = Rates(level, static_cast<float>(search.Pick(5, 40)));
        std::uint64_t const reserve = ComputeNeeds(bot, index, rates).reserve;
        std::uint64_t const top = std::min<std::uint64_t>(reserve ? 3 * reserve : 50ull * level * level,
                                                          std::numeric_limits<std::int32_t>::max());
        bot.money = static_cast<std::uint32_t>(std::uniform_int_distribution<std::uint64_t>(0, top)(search.rng));

        NeedList const needs = ComputeNeeds(bot, index, rates);
        Ranked const ranked = Plan(bot, needs);

        // I4: reasons, finite values, determinism
        ++reached[3];
        bool sound = ranked.ok;
        for (Option const& option : ranked.options)
            sound =
                sound && !option.reason.empty() && std::isfinite(option.value) && std::isfinite(option.valuePerMinute);
        if (!sound || !GoalHarness::SameList(ranked, Plan(bot, needs)))
            fail(3, Dump(bot, needs, ranked));

        if (bot.sickMs)
        {
            // I3
            ++reached[2];
            bool fights = false;
            for (Option const& option : ranked.options)
                fights = fights || Fights(option.kind);
            if (!GoalHarness::TopIs(ranked, GoalKind::SickWait, 0, "sick") || fights)
                fail(2, Dump(bot, needs, ranked));
            continue;
        }

        // I1: half the gold never lowers an earning option and never raises the route
        ++reached[0];
        Snapshot half = bot;
        half.money = bot.money / 2;
        NeedList const halfNeeds = ComputeNeeds(half, index, rates);
        Ranked const halfRanked = Plan(half, halfNeeds);
        for (Option const& option : ranked.options)
        {
            Option const* other = nullptr;
            if (option.copper > 0.0f)
                other = Spot(halfRanked, option.target);
            else if (option.kind == GoalKind::Quest)
                other = GoalHarness::Find(halfRanked, GoalKind::Quest, option.target);
            if (!other)
                continue;
            float const slack = TOLERANCE * std::max(1.0f, option.valuePerMinute);
            bool const ok = option.copper > 0.0f ? other->valuePerMinute + slack >= option.valuePerMinute
                                                 : other->valuePerMinute <= option.valuePerMinute + slack;
            if (!ok)
                fail(0, Dump(bot, needs, ranked) + " || half: " + Dump(half, halfNeeds, halfRanked));
        }
        Snapshot broke = bot;
        broke.money = 0;
        NeedList const brokeNeeds = ComputeNeeds(broke, index, rates);
        if (brokeNeeds.shortfall)
        {
            ++brokeCases;
            Ranked const brokeRanked = Plan(broke, brokeNeeds);
            // SG8: no Money option without strength's earning; LT1a: in its first zone a broke bot farms nothing, its
            // quests pay; past it the copper-heavy spot stays offered as a grind
            bool const earns = !GoalHarness::Has(brokeRanked, GoalKind::Money) &&
                               (FarTaste::InFirstZone(broke.level) || Spot(brokeRanked, SPOT_GOLD));
            if (!earns)
                fail(0, "broke: " + Dump(broke, brokeNeeds, brokeRanked));
        }

        // I2: no shortfall, no Money option
        if (!needs.shortfall)
        {
            ++reached[1];
            if (GoalHarness::Has(ranked, GoalKind::Money) || ranked.need.shortOfReserve || ranked.shortfallCopper)
                fail(1, Dump(bot, needs, ranked));
        }
    }
    std::cout << "  reached: I1 " << reached[0] << " (broke with a shortfall " << brokeCases << "), I2 " << reached[1]
              << ", I3 " << reached[2] << ", I4 " << reached[3] << "\n";
    Check(violations[0] == 0 && brokeCases > 0,
          "I1 the gold's worth is monotone; a broke short bot is offered no Money option, past 10 the copper spot");
    Check(violations[1] == 0 && reached[1] > 0, "I2 no shortfall, no Money option");
    Check(violations[2] == 0 && reached[2] > 0, "I3 a sick bot rests first and nothing fights");
    Check(violations[3] == 0, "I4 reasons, finite values, a deterministic ranking");
}

// ---- the skill path live (WR11) ----
using ProfessionRules::Skill;
constexpr std::uint32_t PATH_REPAIR = 2000;  // a reserve to be poor against: the repair bill
constexpr std::array<std::uint32_t, 6> PATH_MONEY = {300, 1000, 3000, 10000, 40000, 200000};
constexpr int TIMED_RUNS = 3;
constexpr double SELL_COPPER_PER_LEVEL_SQUARED = 0.06;  // [E] as WR10's harness
constexpr std::uint8_t CLASS_ROGUE_ID = 4;
constexpr std::uint8_t CLASS_MAGE_ID = 8;
constexpr std::size_t TIMED_BOTS = 2 * ProfessionRules::PROFESSION_COUNT;

struct PathSample
{
    char const* name;
    std::uint8_t level;
    std::uint8_t cls;
    Skill first;
    std::uint16_t firstValue;
    Skill second;
    std::uint16_t secondValue;
    std::vector<std::uint32_t> known;
    std::vector<std::uint32_t> tools;
    std::vector<std::uint32_t> categories;                 // what the tools cover (162 hammer, 165 pick)
    std::vector<SkillPath::ConsumableWant> consumables{};  // item use's wants
    std::vector<SkillPath::UseWant> uses{};                // upgrades it would use (travel's worth)
};

std::uint16_t CapOf(std::uint16_t value) { return value < 75 ? 75 : value < 150 ? 150 : value < 225 ? 225 : 300; }

Snapshot PathSnapshot(UpkeepIndex const& index, PathSample const& sample, std::uint32_t money)
{
    Snapshot bot = Bot(index, sample.cls, sample.level, money, sample.level);
    bot.repairCost = PATH_REPAIR;
    bot.brokenItems = 1;
    ProfessionRules::BotProfessions person;
    person.Mains = {sample.first, sample.second};
    bot.person = person;
    for (std::pair<Skill, std::uint16_t> const held :
         {std::pair{sample.first, sample.firstValue}, std::pair{sample.second, sample.secondValue}})
        if (held.first != Skill::None && held.second)
            bot.skills.push_back({static_cast<std::uint16_t>(held.first), held.second, CapOf(held.second)});
    bot.knownRecipes = sample.known;
    std::sort(bot.knownRecipes.begin(), bot.knownRecipes.end());
    bot.toolsHeld = sample.tools;
    return bot;
}

// sells: products and nodes fetch WR10's stand-in price; false: nothing fetches anything
// A vendor's price for the tools of ProfessionRules::TOOLS: the world DB's item_template.BuyPrice (2026-11-20)
std::uint32_t ToolPrice(std::uint32_t item)
{
    static std::map<std::uint32_t, std::uint32_t> const prices = {{2901, 81},   {5956, 18},     {7005, 82},  {6256, 23},
                                                                  {20815, 800}, {20824, 25000}, {39505, 750}};
    auto const found = prices.find(item);
    return found == prices.end() ? 0 : found->second;
}

// WR10's harness stand-in for the vendor's sell price (live: the item template's)
double StandInSell(Recipes::RecipeIndex const& recipes, std::uint32_t item)
{
    Recipes::ItemFact const* fact = recipes.Item(item);
    double const level = fact ? fact->itemLevel : 0.0;
    return fact ? std::floor(level * level * SELL_COPPER_PER_LEVEL_SQUARED * std::max<std::uint32_t>(fact->quality, 1))
                : 0.0;
}

std::string Serial(SkillPathBridge::Computed const& computed);

// Logic cost LG21: the second choice and the path of every PathOf, against the old ways (every skill weighed for the
// second profession; the weigher's own tables), and the mutant (the second weigh over a bot without its other skills)
struct SecondTally
{
    int paths = 0;
    int equal = 0;          // second weighs (and paths) the same as the old way, the choice field for field
    int tabled = 0;         // the same over the index's tables
    int narrowDiffers = 0;  // choices whose mutant differs
    int withCraft = 0;      // a second craft was weighed
    int gatherer = 0;       // a gatherer was taken instead
    int goldShort = 0;      // the take waits for gold
};
SecondTally secondTally;

std::string SecondDiff(SkillPathBridge::Computed const& a, SkillPathBridge::Computed const& b)
{
    SkillPath::SecondChoice const& x = a.path.second;
    SkillPath::SecondChoice const& y = b.path.second;
    bool const same = Serial(a) == Serial(b) && x.brings.useSoon == y.brings.useSoon &&
                      x.brings.recipesHeld == y.brings.recipesHeld && x.brings.access == y.brings.access &&
                      x.brings.income == y.brings.income && x.money == y.money;
    return same ? std::string() : Serial(a) + " | " + Serial(b);
}

// market: the typical prices the path sees (WA7a); empty: only vendors buy and sell
SkillPathBridge::Computed PathOf(Snapshot const& bot, UpkeepIndex const& index, PathSample const& sample,
                                 Recipes::RecipeIndex const& recipes, bool sells = true, Market::View market = {})
{
    SkillPath::PathWorld world{recipes,
                               [](std::uint32_t spell) { return MayLearn(spell); },
                               [&recipes](std::uint32_t item) { return StandInSell(recipes, item); },
                               {},
                               {},
                               SkillPathBridge::ToolSourcesOf(ToolPrice),
                               std::move(market),
                               {}};
    if (!sells)
        world.sellCopper = nullptr;
    SkillPath::PathInputs inputs;
    inputs.consumables = sample.consumables;
    inputs.uses = sample.uses;
    SkillPathBridge::Computed computed =
        SkillPathBridge::Compute(bot, index, Rates(bot.level), inputs, world, {}, sample.categories);
    SkillPath::PathWorld old = world;
    old.second = SkillPath::SecondWay::All;
    SkillPathBridge::Computed const was =
        SkillPathBridge::Compute(bot, index, Rates(bot.level), inputs, old, {}, sample.categories);
    SkillPath::PathWorld tabled = world;
    tabled.tables = SkillPathBridge::BuildTables(recipes, world.itemLevel);
    SkillPathBridge::Computed const over =
        SkillPathBridge::Compute(bot, index, Rates(bot.level), inputs, tabled, {}, sample.categories);
    SkillPath::PathWorld narrow = world;
    narrow.second = SkillPath::SecondWay::Narrow;
    SkillPathBridge::Computed const cut =
        SkillPathBridge::Compute(bot, index, Rates(bot.level), inputs, narrow, {}, sample.categories);
    ++secondTally.paths;
    std::string const diff = SecondDiff(computed, was);
    secondTally.equal += diff.empty();
    secondTally.tabled += SecondDiff(over, was).empty();
    secondTally.narrowDiffers += !SecondDiff(cut, was).empty();
    secondTally.withCraft += computed.path.second.craft != 0;
    secondTally.gatherer += computed.path.second.gatherer != 0;
    secondTally.goldShort += computed.path.second.reason == SkillPath::Reason::GoldShort;
    Check(diff.empty(), "LG21: the second profession weighed on its subset is the old way's choice: " + diff);
    return computed;
}

void SecondCoverage()
{
    SecondTally const& tally = secondTally;
    std::cout << "LG21 equality: " << tally.equal << " of " << tally.paths
              << " computed paths give the old way's choice for the second profession field for field, " << tally.tabled
              << " of them over the index's tables; the second weigh over a bot without its other "
                 "skills (the mutant) differs in "
              << tally.narrowDiffers << "; states: " << tally.withCraft << " with a second craft weighed, "
              << tally.gatherer << " taking a gatherer instead, " << tally.goldShort << " waiting for gold\n";
    Check(tally.paths > 0 && tally.equal == tally.paths && tally.tabled == tally.paths,
          "LG21: every computed path is the old way's, subset and tables");
    Check(tally.withCraft > 0 && tally.gatherer > 0 && tally.goldShort > 0,
          "LG21: the states hold a second craft, a gatherer taken instead and a take waiting for gold");
    Check(tally.narrowDiffers > 0, "LG21: the second weigh without the bot's full skill set (the mutant) fails");
}

// A harness market (WA7a): the items `priced` picks at MARKET_TIMES x the stand-in sell price (at least
// MARKET_FLOOR_COPPER), sold steadily (10 sales in the window, no expiry), listed by the stack (Market::MAX_LOT) at
// the shared house's fees (5/5). unpriced: the same entries without a sale (a market that prices nothing)
constexpr std::uint32_t MARKET_TIMES = 3;
constexpr std::uint32_t MARKET_FLOOR_COPPER = 200;

Market::View MarketOf(Recipes::RecipeIndex const& recipes, std::function<bool(std::uint32_t)> const& priced,
                      bool unpriced = false)
{
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    auto const add = [&](std::uint32_t item)
    {
        if (!item || !priced(item) || snapshot->items.count(item))
            return;
        AuctionIndex::TypicalPrice& typical = snapshot->items[item].typical;
        if (unpriced)
            return;
        typical.unitPrice =
            std::max(static_cast<std::uint32_t>(StandInSell(recipes, item)) * MARKET_TIMES, MARKET_FLOOR_COPPER);
        typical.sample = 10;
        typical.weight = 10.0;
    };
    for (Recipes::NodeRow const& row : recipes.Nodes())
        add(row.item);
    for (Recipes::DropRow const& row : recipes.Drops())
        add(row.item);
    for (Recipes::ItemFact const& fact : recipes.Items())
        add(fact.id);
    return {snapshot, {}, {}, [](std::uint32_t) { return Market::MAX_LOT; }};
}

// What the gatherers yield: a node's item of herbalism or mining, a skin
std::function<bool(std::uint32_t)> GatheredBy(Recipes::RecipeIndex const& recipes)
{
    auto items = std::make_shared<std::set<std::uint32_t>>();
    for (Recipes::NodeRow const& row : recipes.Nodes())
        if (row.skill == static_cast<std::uint16_t>(Skill::Herbalism) ||
            row.skill == static_cast<std::uint16_t>(Skill::Mining))
            items->insert(row.item);
    for (Recipes::DropRow const& row : recipes.Drops())
        if (row.kind == Recipes::DropKind::Skin)
            items->insert(row.item);
    return [items](std::uint32_t item) { return items->count(item) > 0; };
}

constexpr std::uint32_t LINEN_CLOTH = 2589;
constexpr std::uint32_t WOOL_CLOTH = 2592;

std::string Serial(SkillPathBridge::Computed const& computed)
{
    std::ostringstream out;
    SkillPath::Path const& path = computed.path;
    out << path.chosen << ' ' << static_cast<int>(path.reason);
    for (SkillPath::Stretch const& stretch : path.weighed)
        out << " s" << stretch.skill << ':' << stretch.to << ':' << stretch.netWorth << ':' << stretch.copper;
    for (SkillPath::Purchase const& purchase : path.needs)
        out << " p" << purchase.spell << ':' << purchase.copper;
    for (SkillPath::Want const& want : path.wants)
        out << " w" << want.item << ':' << want.count;
    for (SkillPath::Craft const& craft : path.queue)
        out << " q" << craft.spell << ':' << craft.casts << (craft.forSale ? "s" : "");
    SkillPath::SecondChoice const& second = path.second;
    out << " c" << second.craft << ':' << second.gatherer << ':' << second.take << ':'
        << static_cast<int>(second.reason) << ':' << second.craftWorth << ':' << second.gathererWorth;
    for (Need const& need : computed.needs.needs)
        out << " n" << static_cast<int>(need.order) << ':' << need.item << ':' << need.copper << ':' << need.funded;
    out << " r" << computed.needs.reserve;
    return out.str();
}

std::size_t RecipeNeeds(NeedList const& list)
{
    return static_cast<std::size_t>(std::count_if(
        list.needs.begin(), list.needs.end(), [](Need const& need) { return need.step == ProfessionStep::Recipe; }));
}

std::string ChoiceText(SkillPath::Path const& path)
{
    if (path.chosen < 0)
        return std::string("none (") + SkillPath::ReasonWord(path.reason) + ")";
    SkillPath::Stretch const& stretch = path.weighed[static_cast<std::size_t>(path.chosen)];
    return "skill " + std::to_string(stretch.skill) + " " + std::to_string(stretch.from) + "->" +
           std::to_string(stretch.to);
}

std::vector<PathSample> PathSamples()
{
    return {
        {"level-8 warrior, mining 40 and blacksmithing 25",
         8,
         CLASS_WARRIOR,
         Skill::Mining,
         40,
         Skill::Blacksmithing,
         25,
         {2657, 2660, 2663, 3320},
         {2901, 5956},
         {162, 165}},
        {"level-20 rogue, herbalism 90 and alchemy 70",
         20,
         CLASS_ROGUE_ID,
         Skill::Herbalism,
         90,
         Skill::Alchemy,
         70,
         {2329, 2330, 3170, 7934},
         {},
         {}},
        {"level-25 warrior, mining 110 and engineering 90",
         25,
         CLASS_WARRIOR,
         Skill::Mining,
         110,
         Skill::Engineering,
         90,
         {2657, 2659, 3918, 3919, 3920, 3922},
         {2901, 5956},
         {162, 165}},
        {"level-45 mage, tailoring 225 and enchanting 200",
         45,
         CLASS_MAGE_ID,
         Skill::Tailoring,
         225,
         Skill::Enchanting,
         200,
         {2387, 3914, 7421, 7418},
         {6218},
         {}},
        {"level-20 rogue, herbalism only (a gatherer)",
         20,
         CLASS_ROGUE_ID,
         Skill::Herbalism,
         70,
         Skill::None,
         0,
         {},
         {},
         {}},
        {"level-20 rogue, herbalism 90 and alchemy 70, potions wanted",
         20,
         CLASS_ROGUE_ID,
         Skill::Herbalism,
         90,
         Skill::Alchemy,
         70,
         {2329, 2330, 3170, 7934},
         {},
         {},
         {{858, 10, 0, 40.0f}, {929, 10, 0, 100.0f}, {3385, 10, 0, 80.0f}}},
    };
}

// The chosen stretch's first craft with its reagents in bags and bank and its recipe known: true when crafts queue
bool QueuesWithReagents(Snapshot const& bot, UpkeepIndex const& index, PathSample const& sample,
                        Recipes::RecipeIndex const& recipes, SkillPath::Stretch const& stretch)
{
    for (SkillPath::PathStep const& step : stretch.steps)
    {
        if (step.kind != SkillPath::StepKind::Craft)
            continue;
        auto const recipe = std::find_if(recipes.Recipes().begin(), recipes.Recipes().end(),
                                         [&step](Recipes::Recipe const& r) { return r.spell == step.id; });
        if (recipe == recipes.Recipes().end())
            continue;
        Snapshot stocked = bot;
        for (Recipes::ItemCount const& reagent : recipe->reagents)
            stocked.materials.push_back({reagent.item, reagent.count * 10, reagent.count * 5});
        std::sort(stocked.materials.begin(), stocked.materials.end(),
                  [](Planner::MaterialHeld const& a, Planner::MaterialHeld const& b) { return a.item < b.item; });
        stocked.knownRecipes.push_back(step.id);
        std::sort(stocked.knownRecipes.begin(), stocked.knownRecipes.end());
        SkillPathBridge::Computed const queued = PathOf(stocked, index, sample, recipes);
        std::cout << "    with the reagents of " << recipe->spell << " in bags and bank: " << queued.path.queue.size()
                  << " crafts queued, choice " << ChoiceText(queued.path) << "\n";
        return !queued.path.queue.empty();
    }
    return false;
}

std::size_t LearnsOf(NeedList const& list, Skill skill)
{
    return static_cast<std::size_t>(std::count_if(
        list.needs.begin(), list.needs.end(), [skill](Need const& need)
        { return need.step == ProfessionStep::Learn && need.skill == static_cast<std::uint16_t>(skill); }));
}

std::string SkillWord(std::uint16_t skill);

std::string SecondText(SkillPath::SecondChoice const& second)
{
    std::ostringstream out;
    out << "craft " << second.craft << " worth " << second.craftWorth << ", gatherer " << second.gatherer << " worth "
        << second.gathererWorth << ", take " << second.take << " (" << SkillPath::ReasonWord(second.reason) << "), "
        << second.money << " c above the reserve";
    return out.str();
}

// (d) the second profession when it is due (PLAN 3.2, 3.3): a flush bot takes its craft; a bot short of gold with a
// craft worth little takes a second gatherer in its place (stored as its person on the bot's thread); not due while
// the first main is unlearned, the gatherer's level not reached or the second slot learned (WR.7)
void SecondChoices(UpkeepIndex const& index, Recipes::RecipeIndex const& recipes)
{
    std::cout << "Scenario: the second profession (WR11 d)\n";
    // named fixtures (the dumped index, WR10's stand-in sell prices): an engineer's gadgets and ammunition pay at any
    // gold; enchanting from its first point makes nothing that fetches anything
    PathSample const engineer{"level-20 warrior, mining 90, engineering unlearned",
                              20,
                              CLASS_WARRIOR,
                              Skill::Mining,
                              90,
                              Skill::Engineering,
                              0,
                              {},
                              {2901, 5956},
                              {162, 165}};
    PathSample const enchanter{"level-20 mage, tailoring 90, enchanting unlearned",
                               20,
                               CLASS_MAGE_ID,
                               Skill::Tailoring,
                               90,
                               Skill::Enchanting,
                               0,
                               {},
                               {},
                               {}};
    PathSample const smith{"level-20 warrior, mining 90, blacksmithing unlearned",
                           20,
                           CLASS_WARRIOR,
                           Skill::Mining,
                           90,
                           Skill::Blacksmithing,
                           0,
                           {},
                           {2901, 5956},
                           {162, 165}};
    std::uint32_t const flush = PATH_MONEY[5];
    std::uint32_t const poor = PATH_MONEY[0];  // below the repair reserve: short of gold

    Snapshot const flushEngineer = PathSnapshot(index, engineer, flush);
    SkillPathBridge::Computed const tookCraft = PathOf(flushEngineer, index, engineer, recipes);
    std::cout << "  " << engineer.name << ", " << Money(flush) << ": " << SecondText(tookCraft.path.second) << "\n";
    Check(tookCraft.path.second.craft == static_cast<std::uint16_t>(Skill::Engineering) &&
              tookCraft.path.second.take == static_cast<std::uint16_t>(Skill::Engineering) &&
              tookCraft.path.second.reason == SkillPath::Reason::Chosen && tookCraft.path.second.craftWorth > 0.0 &&
              !tookCraft.path.second.gatherer,
          std::string(engineer.name) + ", flush: takes its craft");
    Check(LearnsOf(tookCraft.needs, Skill::Engineering) ==
              LearnsOf(UpkeepNeeds::ComputeNeeds(flushEngineer, index, Rates(flushEngineer.level)), Skill::Engineering),
          "a craft taken keeps its learn need as without the path");

    // without a market only vendors buy materials (WR11's hold): no gatherer takes the craft's place, the craft's
    // learn waits
    Snapshot const poorEnchanter = PathSnapshot(index, enchanter, poor);
    SkillPathBridge::Computed const held = PathOf(poorEnchanter, index, enchanter, recipes);
    std::cout << "  " << enchanter.name << ", " << Money(poor)
              << " (short of gold), no market: " << SecondText(held.path.second) << "\n";
    Check(held.path.second.craft && !held.path.second.gatherer && !held.path.second.take,
          std::string(enchanter.name) + ", short of gold, no market: no second gatherer, the craft waits");
    // a market that buys no gatherer's yields (cloth only, WA7a): the craft still waits
    Market::View const cloth =
        MarketOf(recipes, [](std::uint32_t item) { return item == LINEN_CLOTH || item == WOOL_CLOTH; });
    SkillPath::SecondChoice const clothOnly = PathOf(poorEnchanter, index, enchanter, recipes, true, cloth).path.second;
    std::cout << "  " << enchanter.name << ", " << Money(poor)
              << " (short of gold), a market for cloth only: " << SecondText(clothOnly) << "\n";
    Check(clothOnly.craft && !clothOnly.gatherer && !clothOnly.take,
          std::string(enchanter.name) + ", a market for no gatherer's yields: no second gatherer, the craft waits");
    // a market that buys the gatherers' yields above the vendors (WR23, WA7a): the gatherer weighed with its proceeds
    Market::View const gathered = MarketOf(recipes, GatheredBy(recipes));
    SkillPathBridge::Computed const tookGatherer = PathOf(poorEnchanter, index, enchanter, recipes, true, gathered);
    SkillPath::SecondChoice const& replaced = tookGatherer.path.second;
    std::cout << "  " << enchanter.name << ", " << Money(poor)
              << " (short of gold), a market for gathered yields: " << SecondText(replaced) << "\n";
    Check(replaced.craft == static_cast<std::uint16_t>(Skill::Enchanting) && replaced.take == replaced.gatherer &&
              ProfessionRules::Is(static_cast<Skill>(replaced.take), ProfessionRules::Kind::Gatherer) &&
              replaced.reason == SkillPath::Reason::GoldShort && replaced.gathererWorth > 0.0 &&
              replaced.gathererWorth > replaced.craftWorth,
          std::string(enchanter.name) + ", short of gold: a second gatherer worth more than its craft");
    Check(!LearnsOf(tookGatherer.needs, Skill::Enchanting), "the craft a gatherer replaces is no learn need");
    // the person stored with the gatherer (BotProfessionMgr::ChooseSecond): no choice is due any more
    Snapshot stored = poorEnchanter;
    stored.person->Mains[1] = static_cast<Skill>(replaced.take);
    stored.person->From = ProfessionRules::Origin::Chosen;
    SkillPathBridge::Computed const after = PathOf(stored, index, enchanter, recipes, true, gathered);
    std::cout << "    stored as the person: " << SecondText(after.path.second) << ", "
              << LearnsOf(after.needs, static_cast<Skill>(replaced.take)) << " learn needs of the gatherer\n";
    Check(!after.path.second.craft, "once the gatherer is stored as the person no second choice is due");

    // the same enchanter with gold weighs no gatherer: enchanting is not worth it yet, its learn waits
    Snapshot const flushEnchanter = PathSnapshot(index, enchanter, flush);
    SkillPathBridge::Computed const waits = PathOf(flushEnchanter, index, enchanter, recipes);
    std::cout << "  " << enchanter.name << ", " << Money(flush) << ": " << SecondText(waits.path.second) << "\n";
    Check(waits.path.second.craft && !waits.path.second.gatherer && !waits.path.second.take &&
              waits.path.second.reason == SkillPath::Reason::NotWorthIt,
          "a bot with gold weighs no second gatherer; a craft not worth it waits");
    Check(!LearnsOf(waits.needs, Skill::Enchanting), "a craft that waits is no learn need");

    // where nothing sells (no vendor, a market without a sale), no gatherer brings anything either: the craft waits,
    // nothing replaces it. The market lists nothing either (vendorOnly): a product nobody listed would otherwise sell
    // its first lot in the climb (WPC35b), and that is not a market where nothing sells
    Market::View nothingSells = MarketOf(recipes, GatheredBy(recipes), true);
    nothingSells.vendorOnly = [](std::uint32_t) { return true; };
    SkillPathBridge::Computed const unsold =
        PathOf(PathSnapshot(index, enchanter, poor), index, enchanter, recipes, false, std::move(nothingSells));
    std::cout << "  " << enchanter.name << ", " << Money(poor) << ", nothing sold: " << SecondText(unsold.path.second)
              << "\n";
    Check(unsold.path.second.craft && !unsold.path.second.take, "where nothing sells no gatherer replaces the craft");

    // not due: the first main unlearned, below the gatherer's level, the second slot learned, a gatherer second
    PathSample unlearned = smith;
    unlearned.firstValue = 0;
    PathSample learned = smith;
    learned.secondValue = 10;
    Snapshot young = PathSnapshot(index, smith, flush);
    young.level = 4;
    Check(!PathOf(PathSnapshot(index, unlearned, flush), index, unlearned, recipes).path.second.craft &&
              !PathOf(PathSnapshot(index, learned, poor), index, learned, recipes).path.second.craft &&
              !PathOf(young, index, smith, recipes).path.second.craft &&
              !PathOf(PathSnapshot(index, PathSamples()[4], poor), index, PathSamples()[4], recipes).path.second.craft,
          "no second choice before the first main, below the gatherer's level, once learned, or without a craft");

    // the cost of a due bot's plan: three more weighs at most (the craft and two gatherers)
    double best = std::numeric_limits<double>::max();
    for (int run = 0; run < TIMED_RUNS; ++run)
    {
        auto const started = std::chrono::steady_clock::now();
        SkillPathBridge::Computed const computed = PathOf(poorEnchanter, index, enchanter, recipes);
        double const us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
        best = std::min(best, computed.path.second.craft ? us : -1.0);
    }
    std::cout << "  cost per plan of a due bot (the short enchanter): " << static_cast<long long>(best) << " us\n";
    Check(best > 0.0, "a due bot's compute is timed");
}

// The review's probes (WR10/WR11 review): a smith's bars made from its ore, an engineer with and without a hammer, a
// young herbalist short of gold
void ReviewProbes(UpkeepIndex const& index, Recipes::RecipeIndex const& recipes)
{
    std::cout << "Scenario: the review's probes (WR10/WR11 review)\n";
    constexpr std::uint32_t COPPER_ORE = 2770;
    constexpr std::uint32_t COPPER_BAR = 2840;
    constexpr std::uint32_t SMELT_COPPER = 2657;
    // the probe's case on the dumped index: a smith with 40 copper ore who knows the smelt and the bracers, its chosen
    // stretch 38 casts of the bracers (76 bars); before the review it wanted 76 bars and queued nothing
    constexpr std::uint32_t COPPER_BRACERS = 2663;
    SkillPath::PathBot smith;
    smith.level = 8;
    smith.cls = CLASS_WARRIOR;
    smith.money = PATH_MONEY[5];
    smith.rates.exchange = 1.0f;
    smith.rates.factor = 1.0f;
    smith.rates.minuteValue = BandXp(8);
    smith.skills = {{static_cast<std::uint16_t>(Skill::Mining), 40, 75},
                    {static_cast<std::uint16_t>(Skill::Blacksmithing), 25, 75}};
    smith.knownRecipes = {SMELT_COPPER, COPPER_BRACERS};
    smith.toolsHeld = {2901, 5956};
    smith.categoriesHeld = {162, 165};
    smith.held = {{COPPER_ORE, 40}};
    SkillPath::Path bracers;
    SkillPath::Stretch stretch;
    stretch.skill = static_cast<std::uint16_t>(Skill::Blacksmithing);
    stretch.from = 25;
    stretch.to = 60;
    stretch.reason = SkillPath::Reason::Chosen;
    SkillPath::PathStep casts;
    casts.kind = SkillPath::StepKind::Craft;
    casts.id = COPPER_BRACERS;
    casts.from = 25;
    casts.to = 60;
    casts.casts = 38.0;
    stretch.steps.push_back(casts);
    bracers.weighed.push_back(stretch);
    bracers.chosen = 0;
    SkillPath::PathWorld const world{
        recipes, [](std::uint32_t spell) { return MayLearn(spell); }, nullptr, {}, {}, {}, {}, {}};
    SkillPath::Weigher const weigher(smith, world);
    SkillPath::Claims const claims = weigher.Claim(bracers);
    std::vector<SkillPath::Want> const wants = weigher.Wants(bracers, claims);
    std::ostringstream shown;
    for (SkillPath::Want const& want : wants)
        shown << " want " << want.item << " x" << want.count;
    for (SkillPath::Craft const& craft : claims.queue)
        shown << " craft " << craft.spell << " x" << craft.casts << (craft.forSkill ? " (skill)" : "");
    std::cout << "  a smith with 40 copper ore, 38 bracers casts chosen:" << shown.str() << "\n";
    bool const wantsBar =
        std::any_of(wants.begin(), wants.end(), [](SkillPath::Want const& want) { return want.item == COPPER_BAR; });
    bool const wantsOre = std::any_of(wants.begin(), wants.end(), [](SkillPath::Want const& want)
                                      { return want.item == COPPER_ORE && want.count == 36; });
    Check(!wantsBar && wantsOre, "the smith wants 36 more ore, not the 76 bars it smelts");
    Check(claims.queue.size() == 2 && claims.queue[0].spell == SMELT_COPPER && claims.queue[0].casts == 40 &&
              claims.queue[0].forSkill && claims.queue[1].spell == COPPER_BRACERS && claims.queue[1].casts == 20,
          "its queue smelts the 40 ore first, then the 20 bracers casts the bars allow");

    // a flush level-20 miner with engineering unlearned, with and without a hammer in its bags
    PathSample const hammer{"level-20 warrior, mining 90, engineering unlearned, a hammer",
                            20,
                            CLASS_WARRIOR,
                            Skill::Mining,
                            90,
                            Skill::Engineering,
                            0,
                            {},
                            {2901, 5956},
                            {162, 165}};
    PathSample noHammer = hammer;
    noHammer.name = "level-20 warrior, mining 90, engineering unlearned, no hammer";
    noHammer.tools = {2901};
    noHammer.categories = {165};
    std::uint32_t const flush = PATH_MONEY[5];
    SkillPath::SecondChoice const with = PathOf(PathSnapshot(index, hammer, flush), index, hammer, recipes).path.second;
    SkillPath::SecondChoice const without =
        PathOf(PathSnapshot(index, noHammer, flush), index, noHammer, recipes).path.second;
    std::cout << "  " << hammer.name << ": " << SecondText(with) << "\n  " << noHammer.name << ": "
              << SecondText(without) << "\n";
    Check(with.take == static_cast<std::uint16_t>(Skill::Engineering) &&
              without.take == static_cast<std::uint16_t>(Skill::Engineering) && without.craftWorth > 0.0 &&
              without.craftWorth <= with.craftWorth + 1e-6,
          "a flush miner takes engineering with or without a hammer; the hammer to buy is worth no more");
    PathSample engineer = noHammer;
    engineer.name = "level-20 warrior, mining 90, engineering 1, no hammer";
    engineer.secondValue = 1;
    SkillPathBridge::Computed const climbs = PathOf(PathSnapshot(index, engineer, flush), index, engineer, recipes);
    bool toolStep = false;
    for (SkillPath::Stretch const& stretch : climbs.path.weighed)
        for (SkillPath::PathStep const& step : stretch.steps)
            toolStep = toolStep || (step.kind == SkillPath::StepKind::Tool && step.id == 5956);
    std::cout << "  " << engineer.name << ": " << ChoiceText(climbs.path) << ", " << climbs.path.needs.size()
              << " path needs\n";
    Check(toolStep && climbs.path.chosen != SkillPath::NONE,
          std::string(engineer.name) + ": the hammer is a step of its climb, and a stretch is chosen");

    // a level-6 herbalist with alchemy unlearned, short of gold: never a second gatherer without a market
    PathSample const herbalist{"level-6 rogue, herbalism 20, alchemy unlearned",
                               6,
                               CLASS_ROGUE_ID,
                               Skill::Herbalism,
                               20,
                               Skill::Alchemy,
                               0,
                               {},
                               {},
                               {}};
    bool gatherer = false;
    Market::View const gathered = MarketOf(recipes, GatheredBy(recipes));
    for (std::uint32_t const money : {PATH_MONEY[0], PATH_MONEY[1], PATH_MONEY[2]})
    {
        Snapshot const young = PathSnapshot(index, herbalist, money);
        SkillPath::SecondChoice const second = PathOf(young, index, herbalist, recipes).path.second;
        SkillPath::SecondChoice const priced = PathOf(young, index, herbalist, recipes, true, gathered).path.second;
        std::cout << "  " << herbalist.name << ", " << Money(money) << ": " << SecondText(second)
                  << "; with a market for gathered yields: " << SecondText(priced) << "\n";
        gatherer =
            gatherer || second.gatherer || (second.take && second.take != static_cast<std::uint16_t>(Skill::Alchemy));
    }
    Check(!gatherer, std::string(herbalist.name) + " at 3s, 10s and 30s: no second gatherer without a market");
}

std::string SkillWord(std::uint16_t skill)
{
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        if (static_cast<std::uint16_t>(info.Which) == skill)
            return std::string(info.Name);
    return skill ? "skill " + std::to_string(skill) : std::string("none");
}

// One line of the printed paths (WA7a-paths.txt): the stretch taken and the second-profession choice, in words
std::string PathWords(SkillPath::Path const& path)
{
    std::ostringstream out;
    if (path.chosen < 0)
        out << "no stretch taken (" << SkillPath::ReasonWord(path.reason) << ")";
    else
    {
        SkillPath::Stretch const& stretch = path.weighed[static_cast<std::size_t>(path.chosen)];
        double const copper = static_cast<double>(stretch.copper);
        out << SkillWord(stretch.skill) << " " << stretch.from << " to " << stretch.to << ", "
            << (copper < 0.0 ? "earns " : "spends ") << Money(static_cast<std::uint32_t>(std::fabs(copper)))
            << " net, net worth " << std::lround(stretch.netWorth);
    }
    SkillPath::SecondChoice const& second = path.second;
    out << "; second profession: ";
    if (!second.craft)
        out << "not due";
    else
    {
        out << (second.take ? "takes " + SkillWord(second.take) : std::string("waits")) << " ("
            << SkillPath::ReasonWord(second.reason) << "; craft " << SkillWord(second.craft) << " worth "
            << std::lround(second.craftWorth);
        if (second.gatherer)
            out << ", gatherer " << SkillWord(second.gatherer) << " worth " << std::lround(second.gathererWorth);
        out << ")";
    }
    return out.str();
}

// The queue's crafts for sale (WA7b), in words
std::string SaleWords(SkillPath::Path const& path)
{
    std::ostringstream out;
    for (SkillPath::Craft const& craft : path.queue)
        if (craft.forSale)
            out << (out.tellp() ? ", " : "") << craft.spell << " x" << craft.casts;
    return out.tellp() ? out.str() : "none";
}

std::size_t SaleCrafts(SkillPath::Path const& path)
{
    return static_cast<std::size_t>(std::count_if(path.queue.begin(), path.queue.end(),
                                                  [](SkillPath::Craft const& craft) { return craft.forSale; }));
}

// WA7a (PLAN 3.7): sample bots' paths and second choices without and with a market, and the empty-market equality: a
// view with an empty snapshot and one whose entries carry no sale give the vendor-only path and needs byte for byte
// (Serial)
void MarketPaths(UpkeepIndex const& index, Recipes::RecipeIndex const& recipes)
{
    std::cout << "Scenario: paths and second choices without and with a market (WA7a)\n";
    std::vector<PathSample> samples = PathSamples();
    samples.push_back({"level-20 mage, tailoring 90, enchanting unlearned",
                       20,
                       CLASS_MAGE_ID,
                       Skill::Tailoring,
                       90,
                       Skill::Enchanting,
                       0,
                       {},
                       {},
                       {}});
    samples.push_back({"level-20 warrior, mining 90, engineering unlearned",
                       20,
                       CLASS_WARRIOR,
                       Skill::Mining,
                       90,
                       Skill::Engineering,
                       0,
                       {},
                       {2901, 5956},
                       {162, 165}});
    Market::View const gathered = MarketOf(recipes, GatheredBy(recipes));
    Market::View const everything = MarketOf(recipes, [](std::uint32_t) { return true; });
    Market::View const emptySnapshot{std::make_shared<AuctionIndex::Snapshot>(), {}, {}, {}};
    Market::View const unsold = MarketOf(recipes, [](std::uint32_t) { return true; }, true);
    // WA7b: a market that sells every item at a sixth of the stand-in's price, under the vendors' and often under the
    // gathering's cost, so the auction is the cheapest source of some materials
    auto cheapSnapshot = std::make_shared<AuctionIndex::Snapshot>(*everything.snapshot);
    for (auto& [item, entry] : cheapSnapshot->items)
        entry.typical.unitPrice = std::max<std::uint32_t>(entry.typical.unitPrice / (MARKET_TIMES * 2), 1);
    Market::View cheap = everything;
    cheap.snapshot = cheapSnapshot;
    std::size_t compared = 0;
    std::size_t differ = 0;
    std::size_t unsoldDiffer = 0;
    std::size_t changed = 0;
    // The path's buy lines (WA7b, WPC15): exactly the wanted materials, each at most what getting it otherwise costs
    // (the other way's cost where the auction sells it cheapest, not below the auction's; the planned source's own cost
    // for any other); without a market none is the auction's
    std::uint8_t const auctionKind = static_cast<std::uint8_t>(Materials::Kind::Auction);
    std::size_t plainLines = 0;
    std::size_t marketLines = 0;
    std::size_t lineViolations = 0;
    std::size_t controlCaught = 0;
    std::size_t auctionLines = 0;
    std::size_t plainAuctionLines = 0;
    std::size_t marketAuctionLines = 0;
    std::size_t plainSales = 0;  // crafts for sale (WA7b): none without a market
    std::size_t marketSales = 0;
    auto const linesOf = [&](SkillPath::Path const& path)
    {
        // the sample bots hold nothing, as when their paths were computed: every want stands. At the reserve (the
        // need factor equal to the exchange) a line's ceiling is the path's copper
        auto const none = [](std::uint32_t) { return 0u; };
        AuctionRules::CopperWeight const atReserve{1.0f, 1.0f};
        std::vector<AuctionRules::BuyLine> const lines =
            AuctionRules::BuyList(AuctionRules::PathLines(path.materials, auctionKind, atReserve, none, none, none));
        std::size_t expected = 0;
        for (SkillPath::Material const& material : path.materials)
        {
            lineViolations += material.source != auctionKind && material.otherCopperEach != 0;
            if (!material.wanted || !material.copperEach)
                continue;
            ++expected;
            auto const line = std::find_if(lines.begin(), lines.end(), [&material](AuctionRules::BuyLine const& l)
                                           { return l.item == material.item; });
            // the cheapest other way's cost, or (AH8) what the path counted at the auction, its only source
            std::uint32_t const ceiling = material.otherCopperEach ? material.otherCopperEach : material.copperEach;
            lineViolations += line == lines.end() || line->units != material.wanted ||
                              AuctionRules::CeilingOf(*line) != ceiling ||
                              (material.otherCopperEach && material.otherCopperEach < material.copperEach);
            if (material.source != auctionKind)
                continue;
            ++auctionLines;
            // control: a ceiling at the auction's own cost is never above that cost
            controlCaught +=
                AuctionRules::CeilingOf(AuctionRules::PathLine(material.item, material.wanted, material.copperEach, 0,
                                                               atReserve, 0, 0)) <= material.copperEach;
        }
        lineViolations += lines.size() != expected;
        return lines.size();
    };
    for (PathSample const& sample : samples)
        for (std::uint32_t const money : PATH_MONEY)
        {
            Snapshot const bot = PathSnapshot(index, sample, money);
            SkillPathBridge::Computed const plain = PathOf(bot, index, sample, recipes);
            std::string const serial = Serial(plain);
            // WPC32-3: a market whose items never sold is a market still: its products are weighed at their first
            // lots (AH11g), as the crafts for sale list them, so only the empty one must give the vendor-only path
            bool const same = serial == Serial(PathOf(bot, index, sample, recipes, true, emptySnapshot));
            ++compared;
            differ += same ? 0 : 1;
            unsoldDiffer += serial == Serial(PathOf(bot, index, sample, recipes, true, unsold)) ? 0 : 1;
            std::size_t const auctionBefore = auctionLines;
            plainLines += linesOf(plain.path);
            plainAuctionLines += auctionLines - auctionBefore;
            plainSales += SaleCrafts(plain.path);
            if (money != PATH_MONEY[0] && money != PATH_MONEY[4])
                continue;
            SkillPathBridge::Computed const sold = PathOf(bot, index, sample, recipes, true, gathered);
            SkillPathBridge::Computed const all = PathOf(bot, index, sample, recipes, true, everything);
            changed += Serial(sold) != serial || Serial(all) != serial ? 1 : 0;
            SkillPathBridge::Computed const bargain = PathOf(bot, index, sample, recipes, true, cheap);
            std::size_t const auctionMarket = auctionLines;
            std::size_t const bargainLines = linesOf(bargain.path);
            marketLines += linesOf(sold.path) + linesOf(all.path) + bargainLines;
            marketAuctionLines += auctionLines - auctionMarket;
            marketSales += SaleCrafts(sold.path) + SaleCrafts(all.path) + SaleCrafts(bargain.path);
            std::cout << "  " << sample.name << ", " << Money(money) << "\n"
                      << "    no market:                  " << PathWords(plain.path) << "\n"
                      << "    market for gathered yields: " << PathWords(sold.path) << "\n"
                      << "    market for every item:      " << PathWords(all.path) << "\n"
                      << "    an empty market gives the no-market path and needs: " << (same ? "yes" : "NO") << "\n"
                      << "    a market at a sixth of the price: " << PathWords(bargain.path) << "; " << bargainLines
                      << " path buy lines\n"
                      << "    crafts for sale: gathered yields " << SaleWords(sold.path) << "; every item "
                      << SaleWords(all.path) << "; a sixth of the price " << SaleWords(bargain.path) << "\n";
        }
    std::cout << "  empty-market equality: " << compared << " bots compared, " << differ
              << " differ; a market that sold nothing (first lots): " << unsoldDiffer << " differ; " << changed
              << " printed bots change with a market\n";
    Check(compared > 0 && differ == 0, "an empty market gives every sample the vendor-only path and needs");
    std::cout << "  path buy lines (WA7b, WPC15): " << plainLines << " without a market (" << plainAuctionLines
              << " the auction's), " << marketLines << " with one (" << marketAuctionLines << " the auction's); "
              << "violations " << lineViolations << "; control auction-cost ceilings: " << controlCaught << '\n';
    Check(plainLines > 0 && plainAuctionLines == 0 && marketAuctionLines > 0 && lineViolations == 0,
          "a path line for each wanted material, at most what getting it otherwise costs; the auction's only with a "
          "market");
    Check(controlCaught == auctionLines, "control: a ceiling at the auction's own cost bounds nothing (caught)");
    std::cout << "  crafts for sale (WA7b): " << plainSales << " without a market, " << marketSales
              << " in the printed bots' markets\n";
    Check(plainSales == 0, "no craft for sale without a market");
}

// A market priced by the reference table (auction house WA2a, AH14a, the real fixtures): every valued item at its
// reference value, sold steadily as MarketOf's. Empty when a fixture is missing
Market::View ReferenceMarket(Recipes::RecipeIndex const& recipes, std::string const& root)
{
    std::ifstream in(root + "/tests/fixtures/auction-reference-inputs.txt", std::ios::binary);
    std::string const text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<AuctionRules::ItemInput> inputs;
    std::string core;
    std::string error;
    if (!AuctionRules::ParseInputs(text, inputs, core, error))
        return {};
    AuctionRules::Table const table = AuctionRules::Build(inputs, recipes);
    auto snapshot = std::make_shared<AuctionIndex::Snapshot>();
    for (AuctionRules::ItemReference const& row : table.rows)
    {
        if (!row.copper)
            continue;
        AuctionIndex::TypicalPrice& typical = snapshot->items[row.id].typical;
        typical.unitPrice = row.copper;
        typical.sample = 10;
        typical.weight = 10.0;
    }
    return {snapshot, {}, {}, [](std::uint32_t) { return Market::MAX_LOT; }};
}

// WPC32-3: the learn worth (the craft's best net worth from its first point, SecondChoice::craftWorth) of every craft
// at levels 5, 10 and 20, beside its gatherer at level x 5, for a bot w6 shows (reserve + 500 c: its learn and skip
// rows' median gold above the reserve) and one at 4 gold; no market, every item priced (MarketOf) and the reference
// table's market. A pure print
void LearnWorths(UpkeepIndex const& index, Recipes::RecipeIndex const& recipes, std::string const& root)
{
    struct CraftPair
    {
        Skill gatherer;
        Skill craft;
    };
    constexpr std::uint32_t ABOVE_RESERVE = 500;
    Market::View const everything = MarketOf(recipes, [](std::uint32_t) { return true; });
    Market::View const reference = ReferenceMarket(recipes, root);
    Market::View const gathered = MarketOf(recipes, GatheredBy(recipes));
    Check(!reference.Empty(), "the reference market: the fixtures parse");
    for (CraftPair const& pair :
         {CraftPair{Skill::Herbalism, Skill::Alchemy}, CraftPair{Skill::Mining, Skill::Blacksmithing},
          CraftPair{Skill::Mining, Skill::Engineering}, CraftPair{Skill::Skinning, Skill::Leatherworking},
          CraftPair{Skill::Skinning, Skill::Tailoring}, CraftPair{Skill::Herbalism, Skill::Inscription},
          CraftPair{Skill::Mining, Skill::Jewelcrafting}})
        for (std::uint8_t const level : {5, 10, 20})
        {
            PathSample const sample{"learn worth",
                                    level,
                                    CLASS_ROGUE_ID,
                                    pair.gatherer,
                                    static_cast<std::uint16_t>(level * 5),
                                    pair.craft,
                                    0,
                                    {},
                                    {},
                                    {}};
            Snapshot poor = PathSnapshot(index, sample, 0);
            poor.money = SkillPathBridge::ReserveBeforeProfession(
                             UpkeepNeeds::ComputeNeeds(poor, index, SkillPathBridge::WithoutPath(Rates(level)))) +
                         ABOVE_RESERVE;
            Snapshot const rich = PathSnapshot(index, sample, PATH_MONEY[4]);
            std::ostringstream line;
            line << "  learn worth, level " << static_cast<int>(level) << ", "
                 << SkillWord(static_cast<std::uint16_t>(sample.second)) << " (with "
                 << SkillWord(static_cast<std::uint16_t>(sample.first)) << " " << sample.firstValue << ")";
            for (Snapshot const* bot : {static_cast<Snapshot const*>(&poor), &rich})
                for (Market::View const* market :
                     {static_cast<Market::View const*>(nullptr), &gathered, &everything, &reference})
                {
                    SkillPath::SecondChoice const second =
                        market ? PathOf(*bot, index, sample, recipes, true, *market).path.second
                               : PathOf(*bot, index, sample, recipes).path.second;
                    line << " | " << (bot == &poor ? "poor " : "4 gold ")
                         << (!market                 ? "no market"
                             : market == &gathered   ? "gathered"
                             : market == &everything ? "priced"
                                                     : "reference")
                         << " " << std::lround(second.craftWorth) << " " << SkillPath::ReasonWord(second.reason);
                }
            std::cout << line.str() << "\n";
            // WPC32-3: a product nobody has listed yet is weighed as the sale side lists it, its first lot (AH11g);
            // w6's young market priced the herbs but no potion, and alchemy's learn worth was 0. Control: without a
            // market only vendors buy, and no first lot is counted
            if (pair.craft == Skill::Alchemy && level <= 10)
            {
                SkillPath::SecondChoice const young = PathOf(poor, index, sample, recipes, true, gathered).path.second;
                SkillPath::SecondChoice const bare = PathOf(poor, index, sample, recipes).path.second;
                Check(young.craftWorth > 0.0 && young.take == young.craft,
                      "alchemy at level " + std::to_string(level) +
                          ", herbs priced and no potion: its products' first lots give it a learn worth");
                Check(!(bare.craftWorth > 0.0),
                      "alchemy at level " + std::to_string(level) + " without a market: no first lot, no learn worth");
            }
        }
}

// WPC29d: a crafter's reference (SkillPathBridge::FillReferences) on the dumped index with the products' real levels
// (tests/fixtures/product-levels.tsv: item_template's RequiredLevel, else ItemLevel, as SkillPathLive's ProductLevel):
// a tailor, blacksmith, cook or first aider at skill 1 whose products of its level exist lags them. The index's
// minRank is 1 for nearly every crafting ability: read as the orange, it put every crafter at its reference
void CraftReferencesLive(Recipes::RecipeIndex const& recipes, std::string const& root)
{
    std::cout << "Scenario: a crafter's reference on the dumped index and the products' levels (WPC29d)\n";
    std::map<std::uint32_t, std::uint32_t> levels;
    std::set<std::uint32_t> worn;  // the products with a required level
    std::ifstream in(root + "/tests/fixtures/product-levels.tsv", std::ios::binary);
    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream row(line);
        std::uint32_t entry = 0;
        std::uint32_t required = 0;
        std::uint32_t itemLevel = 0;
        if (row >> entry >> required >> itemLevel)
        {
            levels[entry] = required ? required : itemLevel;
            if (required)
                worn.insert(entry);
        }
    }
    Check(levels.size() > 3000, "the product levels fixture reads (" + std::to_string(levels.size()) + " items)");
    auto const productLevel = [&levels](std::uint32_t item) -> std::uint32_t
    {
        auto const found = levels.find(item);
        return found != levels.end() ? found->second : 0;
    };
    auto const requiresLevel = [&worn](std::uint32_t item) { return worn.count(item) != 0; };
    SkillPath::PathWorld world{recipes, {}, {}, {}, {}, {}, {}, {}, {}, productLevel, {}};
    SkillPath::PathWorld const unfiltered = world;  // every product counted, as before ED5a
    world.requiresLevel = requiresLevel;
    SkillPath::PathWorld const blind{recipes, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}};
    auto const stateOf =
        [](SkillPath::PathWorld const& paths, std::uint16_t skill, std::uint32_t level, std::uint32_t value)
    {
        SkillPath::PathBot bot;
        bot.level = level;
        bot.skills = {{skill, value, 75}};
        for (SessionRules::SkillState const& state : SkillPathBridge::FillReferences(bot, paths, 12))
            if (state.skill == skill)
                return state;
        return SessionRules::SkillState{};
    };
    auto const verdictOf = [](SessionRules::SkillState const& state)
    {
        SessionRules::SessionInput input;
        input.ordersSinceSession = 9;
        input.skills = {state};
        return SessionRules::Decide(input).reason;
    };
    using ProfessionRules::Skill;
    struct Case
    {
        Skill skill;
        std::uint32_t level;
    };
    for (Case const& c : {Case{Skill::Tailoring, 20}, Case{Skill::Tailoring, 40}, Case{Skill::Blacksmithing, 20},
                          Case{Skill::Blacksmithing, 40}, Case{Skill::Cooking, 20}, Case{Skill::Cooking, 40},
                          Case{Skill::FirstAid, 20}})
    {
        auto const skill = static_cast<std::uint16_t>(c.skill);
        SessionRules::SkillState const state = stateOf(world, skill, c.level, 1);
        std::string const what = "skill line " + std::to_string(skill) + " at level " + std::to_string(c.level);
        std::cout << "  " << what << ", skill 1: reference " << state.reference << ", lag "
                  << SessionRules::Lag(state.reference, state.value) << "\n";
        Check(state.reference > SessionRules::MIN_LAG && SessionRules::Lags(state),
              what + ": products of its level make a reference above skill 1, and the crafter lags");
        // control: the same bot at its reference lags no more
        SessionRules::SkillState const at = stateOf(world, skill, c.level, state.reference);
        Check(at.reference == state.reference && !SessionRules::Lags(at) &&
                  verdictOf(at) == SessionRules::Reason::AtReference,
              what + ": control: at the reference, no lag, at_reference");
    }
    // ED5a: the reference per craft, before (every product) and after (products without a required level only when the
    // window has no other); no craft's reference falls
    {
        std::pair<Skill, char const*> const crafts[] = {{Skill::Blacksmithing, "blacksmith"},
                                                        {Skill::Engineering, "engineer"},
                                                        {Skill::Jewelcrafting, "jewelcraft"},
                                                        {Skill::Tailoring, "tailoring"},
                                                        {Skill::Leatherworking, "leatherwork"},
                                                        {Skill::Alchemy, "alchemy"},
                                                        {Skill::Enchanting, "enchanting"},
                                                        {Skill::Inscription, "inscription"},
                                                        {Skill::Cooking, "cooking"},
                                                        {Skill::FirstAid, "first aid"}};
        std::map<std::pair<std::string, std::uint32_t>, std::pair<std::uint32_t, std::uint32_t>> rows;
        int fallen = 0;
        for (auto const& [craft, name] : crafts)
        {
            std::ostringstream before;
            std::ostringstream after;
            for (std::uint32_t level = 5; level <= 80; level += 5)
            {
                auto const id = static_cast<std::uint16_t>(craft);
                std::uint32_t const was = stateOf(unfiltered, id, level, 1).reference;
                std::uint32_t const is = stateOf(world, id, level, 1).reference;
                rows[{name, level}] = {was, is};
                fallen += is < was;
                before << ' ' << was;
                after << ' ' << is;
            }
            std::cout << "  reference " << name << " 5..80 before:" << before.str() << "\n  reference " << name
                      << " 5..80 after: " << after.str() << "\n";
        }
        Check(!fallen, "ED5a: no craft's reference falls at levels 5 to 80 (" + std::to_string(fallen) + " fall)");
        Check(rows[{"jewelcraft", 20}].second == 30 && rows[{"blacksmith", 20}].second == 100 &&
                  rows[{"tailoring", 10}].second == 30,
              "ED5a: a cheap part without a required level no longer sets the reference (jewelcrafting and "
              "blacksmithing at 20, tailoring at 10)");
    }
    // LG21: the references over the index's tables (the products' rows built once, with the item levels) against the
    // old way, every profession's state and the bot's references, with held skills and known recipes; and the mutant,
    // tables built with out-of-date item levels
    {
        SkillPath::PathWorld tabled = world;
        tabled.tables = SkillPathBridge::BuildTables(recipes, productLevel, requiresLevel);
        SkillPath::PathWorld stale = world;
        stale.tables = SkillPathBridge::BuildTables(
            recipes, [&productLevel](std::uint32_t item) { return productLevel(item) ? productLevel(item) + 5 : 0u; },
            requiresLevel);
        SkillPath::PathWorld tablesBlind = blind;
        tablesBlind.tables = SkillPathBridge::BuildTables(recipes, {});  // no item levels in the tables: its own work
        auto const everyState = [&recipes](SkillPath::PathWorld const& paths, std::uint32_t level)
        {
            SkillPath::PathBot bot;
            bot.level = level;
            bot.skills = {{static_cast<std::uint16_t>(Skill::Tailoring), 150, 225},
                          {static_cast<std::uint16_t>(Skill::Blacksmithing), 60, 75},
                          {static_cast<std::uint16_t>(Skill::Cooking), 1, 75},
                          {static_cast<std::uint16_t>(Skill::FirstAid), 100, 150},
                          {static_cast<std::uint16_t>(Skill::Mining), 50, 75}};
            for (std::size_t at = 0; at < recipes.Recipes().size(); at += 3)
                bot.knownRecipes.push_back(recipes.Recipes()[at].spell);
            std::ostringstream out;
            for (SessionRules::SkillState const& state : SkillPathBridge::FillReferences(bot, paths, 12))
                out << state.skill << ':' << state.value << ':' << state.max << ':' << state.reference << ':'
                    << state.nodesAboveShare << ':' << state.crafter << ':' << state.productLevelGap << ' ';
            for (auto const& [skill, reference] : bot.references)
                out << 'r' << skill << ':' << reference << ' ';
            return out.str();
        };
        int same = 0;
        int blindSame = 0;
        int staleDiffers = 0;
        int const levels[] = {5, 20, 40, 60, 80};
        for (int const level : levels)
        {
            std::string const old = everyState(world, level);
            same += old == everyState(tabled, level);
            blindSame += everyState(blind, level) == everyState(tablesBlind, level);
            staleDiffers += old != everyState(stale, level);
            Check(
                old == everyState(tabled, level),
                "LG21: the references over the index's tables are the old way's (level " + std::to_string(level) + ")");
        }
        std::cout << "LG21 equality: " << same << " of " << std::size(levels)
                  << " reference sets over the index's tables equal the old way's field for field, " << blindSame
                  << " without item levels; out-of-date tables (the mutant) differ in " << staleDiffers << "\n";
        Check(staleDiffers > 0, "LG21: tables with out-of-date item levels (the mutant) fail the references' equality");
        Check(blindSame == static_cast<int>(std::size(levels)),
              "LG21: tables built without item levels leave the references their own work");
    }
    // a first aider at 40 has no bandage of its level (bandages are not leveled items in this band): no reference,
    // said as no_reference, not at_reference; so is any crafter in a world that knows no product level
    SessionRules::SkillState const bandages = stateOf(world, static_cast<std::uint16_t>(Skill::FirstAid), 40, 1);
    Check(!bandages.reference && verdictOf(bandages) == SessionRules::Reason::NoReference &&
              std::string(SessionRules::ReasonWord(SessionRules::Reason::NoReference)) == "no_reference",
          "first aid at level 40: no product of its level, no reference, said as no_reference");
    SessionRules::SkillState const unknown = stateOf(blind, static_cast<std::uint16_t>(Skill::Tailoring), 20, 1);
    Check(!unknown.reference && verdictOf(unknown) == SessionRules::Reason::NoReference,
          "a world without product levels: no reference, no_reference (no silent at_reference)");
    // the fault's evidence: the index's minimum rank of the tailor's products is 1 almost everywhere
    std::size_t craftRecipes = 0;
    std::size_t rankOne = 0;
    for (Recipes::Recipe const& recipe : recipes.Recipes())
        if (recipe.product && recipe.skill == static_cast<std::uint16_t>(Skill::Tailoring))
        {
            ++craftRecipes;
            rankOne += recipe.minRank <= 1;
        }
    Check(craftRecipes && rankOne * 10 > craftRecipes * 9,
          "the dumped index: the minimum rank is 1 for over 90 % of the tailor's recipes (" + std::to_string(rankOne) +
              " of " + std::to_string(craftRecipes) + "): the orange comes from the learn");
}

void PathLive(UpkeepIndex const& index, std::string const& root)
{
    std::cout << "Scenario: the skill path live (WR11) on the dumped recipe index\n";
    std::ifstream in(root + "/tests/fixtures/recipe-index-dump.txt", std::ios::binary);
    std::string const text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Recipes::RecipeIndex recipes;
    std::string error;
    Check(Recipes::RecipeIndex::Parse(text, recipes, error), "the dumped recipe index parses " + error);
    CraftReferencesLive(recipes, root);

    // zones: the bracket stands for the danger until WR13b; Outland and Northrend wait for their levels
    Check(SkillPathBridge::Plays({12, 1, 10, 0, true}, 8) && !SkillPathBridge::Plays({40, 18, 30, 0, true}, 8) &&
              !SkillPathBridge::Plays({3483, 58, 63, 530, true}, 57) &&
              SkillPathBridge::Plays({3483, 58, 63, 530, true}, 60) &&
              !SkillPathBridge::Plays({14, 1, 10, 1, false}, 8),
          "a bot plays in open zones whose bracket starts at most 5 levels above it, on a continent it reaches");
    Check(SkillPathBridge::Plays({3430, 1, 10, 530, true}, 12) &&
              SkillPathBridge::Plays({3433, 10, 20, 530, true}, 12) &&
              SkillPathBridge::Plays({3524, 1, 10, 530, true}, 12) &&
              SkillPathBridge::Plays({3525, 10, 20, 530, true}, 12) &&
              !SkillPathBridge::Plays({3483, 58, 63, 530, true}, 12) &&
              !SkillPathBridge::Plays({3483, 1, 70, 530, true}, 12) &&
              SkillPathBridge::Plays({3483, 58, 63, 530, true}, 58),
          "Eversong, Ghostlands, Azuremyst and Bloodmyst play by their own levels, Outland proper from 58 (WPC27)");
    Check(SkillPathBridge::BracketRisk({40, 10, 20, 0, true}, 8).levelsAbove == 2.0f &&
              SkillPathBridge::BracketRisk({12, 1, 10, 0, true}, 8).levelsAbove == 0.0f,
          "a zone's risk is the levels its bracket starts above the bot");

    bool worthFound = false;
    bool noneFound = false;
    bool queueFound = false;
    int copperChecks = 0;
    int copperViolations = 0;
    for (PathSample const& sample : PathSamples())
    {
        std::vector<SkillPathBridge::Computed> byMoney;
        for (std::uint32_t const money : PATH_MONEY)
        {
            Snapshot const bot = PathSnapshot(index, sample, money);
            SkillPathBridge::Computed const computed = PathOf(bot, index, sample, recipes);
            SkillPath::Path const& path = computed.path;
            std::cout << "  " << sample.name << ", " << Money(money) << ": " << ChoiceText(path) << ", "
                      << path.needs.size() << " purchases, " << RecipeNeeds(computed.needs) << " recipe needs, "
                      << path.wants.size() << " wants, " << path.queue.size() << " crafts\n";
            std::size_t learns = 0;
            for (SkillPath::Purchase const& purchase : path.needs)
                learns += purchase.kind == SkillPath::StepKind::Learn && purchase.copper &&
                          !std::binary_search(bot.knownRecipes.begin(), bot.knownRecipes.end(), purchase.spell);
            if (path.chosen >= 0 && learns)
            {
                worthFound = true;
                Check(RecipeNeeds(computed.needs) == learns,
                      std::string(sample.name) + " at " + Money(money) + ": each recipe the path buys is a need");
                if (!queueFound)
                    queueFound = QueuesWithReagents(bot, index, sample, recipes,
                                                    path.weighed[static_cast<std::size_t>(path.chosen)]);
            }
            // the same bot where nothing it makes or gathers fetches anything: its stretches bring less than they cost
            SkillPathBridge::Computed const unsold = PathOf(bot, index, sample, recipes, false);
            if (unsold.path.chosen < 0 && unsold.path.reason == SkillPath::Reason::NotWorthIt)
            {
                noneFound = true;
                Check(unsold.path.needs.empty() && unsold.path.queue.empty() && unsold.path.wants.empty() &&
                          !RecipeNeeds(unsold.needs),
                      std::string(sample.name) + " at " + Money(money) +
                          ", nothing sold: a stretch not worth it yields nothing");
            }
            byMoney.push_back(computed);
        }
        // the same stretch costs a poorer bot no more copper (WR10's invariant 3, through the live rates)
        for (std::size_t poorer = 0; poorer + 1 < byMoney.size(); ++poorer)
            for (SkillPath::Stretch const& a : byMoney[poorer].path.weighed)
                for (SkillPath::Stretch const& b : byMoney[poorer + 1].path.weighed)
                    if (a.skill == b.skill && a.from == b.from && a.to == b.to && a.blockedAt == 0 &&
                        b.blockedAt == 0 && a.reason != SkillPath::Reason::NoSource &&
                        b.reason != SkillPath::Reason::NoSource)
                    {
                        ++copperChecks;
                        if (a.copper > b.copper + 0.5)
                        {
                            ++copperViolations;
                            std::cout << "    copper rose for the poorer bot: skill " << a.skill << " " << a.from
                                      << "->" << a.to << ": " << a.copper << " > " << b.copper << "\n";
                        }
                    }
        // determinism: the same snapshot, also with its lists in another order, gives the same path and needs
        Snapshot const bot = PathSnapshot(index, sample, PATH_MONEY[1]);
        Snapshot shuffled = bot;
        shuffled.materials = {{2589, 2, 3}, {2770, 4, 0}};
        Snapshot const sorted = shuffled;
        std::reverse(shuffled.materials.begin(), shuffled.materials.end());
        Check(Serial(PathOf(bot, index, sample, recipes)) == Serial(PathOf(Snapshot(bot), index, sample, recipes)) &&
                  Serial(PathOf(sorted, index, sample, recipes)) == Serial(PathOf(shuffled, index, sample, recipes)),
              std::string(sample.name) + ": the same snapshot gives the same path and needs (worker = bot thread)");
    }
    Check(worthFound, "a worthwhile stretch with recipes to buy is found among the samples");
    Check(queueFound, "with its reagents held, the chosen stretch queues crafts for the next stop");
    Check(noneFound, "a stretch not worth it is found among the samples and yields no need");
    std::cout << "  copper by money: " << copperChecks << " stretch pairs, " << copperViolations << " rises\n";
    Check(copperChecks > 0 && copperViolations == 0, "a poorer bot's stretch spends no more copper");

    SecondChoices(index, recipes);
    ReviewProbes(index, recipes);
    LearnWorths(index, recipes, root);
    MarketPaths(index, recipes);

    // the cost per plan: the whole compute (needs, path, needs) for each profession at two skills
    std::cout << "  cost per plan (microseconds per compute, best of " << TIMED_RUNS << "):\n";
    double worst = 0.0;
    double total = 0.0;
    std::size_t timed = 0;
    for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
        for (std::uint16_t const value : {std::uint16_t{1}, std::uint16_t{150}})
        {
            PathSample const sample{"timed",
                                    static_cast<std::uint8_t>(value == 1 ? 10 : 35),
                                    CLASS_WARRIOR,
                                    info.Which,
                                    value,
                                    Skill::None,
                                    0,
                                    {},
                                    {2901, 5956},
                                    {162, 165}};
            Snapshot const bot = PathSnapshot(index, sample, PATH_MONEY[2]);
            double best = std::numeric_limits<double>::max();
            for (int run = 0; run < TIMED_RUNS; ++run)
            {
                auto const started = std::chrono::steady_clock::now();
                SkillPathBridge::Computed const computed = PathOf(bot, index, sample, recipes);
                double const us =
                    std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
                best = std::min(best, computed.path.version == SkillPath::PATH_VERSION ? us : -1.0);
            }
            std::cout << "    skill " << static_cast<int>(info.Which) << " at " << value << ": "
                      << static_cast<long long>(best) << " us\n";
            worst = std::max(worst, best);
            total += best;
            ++timed;
        }
    std::cout << "  cost per plan: mean " << static_cast<long long>(total / static_cast<double>(timed)) << " us, worst "
              << static_cast<long long>(worst) << " us over " << timed << " bots\n";
    Check(timed == TIMED_BOTS && worst > 0.0 && std::isfinite(worst),
          "the path's compute is timed for the 14 professions");
}
}  // namespace

// Needs and errands NR.7: units waiting in the mail count as had, for the path's line and the use line
void WaitingInMail()
{
    constexpr std::uint32_t ITEM = 2589;
    std::vector<BankMail::WaitingUnits> waiting;
    BankMail::AddUnits(waiting, ITEM, 12);
    BankMail::AddUnits(waiting, ITEM, 8);
    std::vector<SkillPath::Material> materials(1);
    materials[0].item = ITEM;
    materials[0].used = 20;
    materials[0].wanted = 20;
    materials[0].copperEach = 100;
    materials[0].source = static_cast<std::uint8_t>(Materials::Kind::Auction);
    auto const none = [](std::uint32_t) { return 0u; };
    auto const held = [&waiting](std::uint32_t item) { return BankMail::UnitsOf(waiting, item); };
    AuctionRules::CopperWeight const atReserve{1.0f, 1.0f};
    auto const pathLines = [&](auto const& heldNow)
    {
        return AuctionRules::BuyList(
            AuctionRules::PathLines(materials, materials[0].source, atReserve, heldNow, none, none));
    };
    Check(pathLines(none).size() == 1, "control: without the mail the path line asks for the 20 units");
    Check(pathLines(held).empty(), "a path line of 20 units with 20 in the mail asks for 0");
    auto const useLines = [&](std::uint32_t units)
    { return AuctionRules::BuyList({AuctionRules::UseLine(ITEM, units, 100, 0, 0, atReserve)}); };
    Check(useLines(20).size() == 1, "control: without the mail the use line asks for the 20 units");
    Check(useLines(BankMail::UnitsLacking(20, BankMail::UnitsOf(waiting, ITEM))).empty(),
          "a use line of 20 units with 20 in the mail asks for 0");
}

int main(int argc, char** argv)
{
    std::string root;
    if (argc > 2 && std::string(argv[1]) == "--repo")
    {
        root = argv[2];
        argv += 2;
        argc -= 2;
    }
    std::uint64_t const seed = argc > 1 ? std::strtoull(argv[1], nullptr, 0) : DEFAULT_SEED;
    int const count = argc > 2 ? std::atoi(argv[2]) : DEFAULT_SNAPSHOTS;
    UpkeepIndex const index = Fixture();
    if (!root.empty())
        PathLive(index, root);
    ShortForRiding(index);
    MountStopWords();
    ReserveCovered(index);
    FrugalSavesEarlier(index);
    SickRests(index);
    WaitingInMail();
    InvariantSearch(index, seed, count);
    if (!root.empty())
        SecondCoverage();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
