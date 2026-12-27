/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALMODELHARNESS_H
#define _PLAYERBOT_GOALMODELHARNESS_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "ClassQuestJoin.h"
#include "FishRules.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "GoalModel.h"
#include "GoalModelLog.h"
#include "InterludeInputs.h"
#include "NeedGoalBridge.h"
#include "QuestTakeFixture.h"
#include "StallNet.h"
#include "UpkeepRules.h"

// The goal model's scenarios (travel plan WT14): synthetic bots and places, one check per decision. Proof is
// functional (WT.21): each check is about the chosen goal and its reason word, never a number of our own. Run by
// tests/goal-model-selftest.cpp. Player-free
namespace Planner
{
namespace GoalHarness
{
using namespace Goals;

constexpr std::uint32_t EASTERN = 0;
constexpr std::uint32_t ELWYNN = 12;
constexpr std::uint32_t WESTFALL = 40;
constexpr std::uint32_t GOLDSHIRE_AREA = 87;
constexpr std::uint8_t HUMAN = 1;
constexpr std::uint8_t WARRIOR = 1;
constexpr std::uint32_t HOME_HUB = 1;
constexpr std::uint32_t FLUSH = 100000;  // copper
constexpr int STRONG_TRAIT = 80;
constexpr std::uint16_t HERBALISM = 182;
constexpr std::uint16_t MINING = 186;
constexpr std::uint32_t TIMING_RUNS = 200;
constexpr std::uint32_t GIVER = 90001;
constexpr std::uint32_t PLAIN_QUEST = 501;
constexpr std::uint32_t ELITE_QUEST = 502;
constexpr float ELITE_DEATHS = 0.4f;  // per completion: neutral and daring take it, careful skips it (Risky)
constexpr std::uint32_t DRY_CAMP = 55;
constexpr std::uint32_t DELIVERY_QUEST = 600;
constexpr std::uint32_t RICH_DELIVERY = 601;
constexpr std::uint32_t FAR_DELIVERY = 602;
constexpr std::uint32_t DONE_CARRIED = 610;  // carried quests: done in the log
constexpr std::uint32_t OPEN_CARRIED = 611;  // in the log with its objective left
constexpr std::uint32_t BARE_TAKE = 612;     // a take with no objective but the turn-in
constexpr std::uint32_t OPEN_TAKE = 613;     // a take with an objective, carried for later
constexpr std::uint32_t CARRIED_ENDER = 90002;
constexpr std::uint32_t INSIDE_QUEST = 620;   // every ender inside a dungeon
constexpr std::uint32_t ELITE_CARRIED = 621;  // elite, its ender on an open map
constexpr std::uint32_t MIXED_QUEST = 622;    // an ender inside and one outside
constexpr std::uint32_t INSIDE_ENDER = 90003;
constexpr std::uint32_t DUNGEON_MAP = 36;
constexpr std::uint32_t OUTSIDE_TARGET = 700;
constexpr std::uint32_t KALIMDOR = 1;
constexpr std::uint32_t WETLANDS = 11;
constexpr std::uint32_t REDRIDGE = 44;
constexpr std::uint32_t LOCH_MODAN = 38;
constexpr std::uint32_t SILVERPINE = 130;
constexpr std::uint32_t DARKSHORE = 148;
constexpr std::uint32_t ASHENVALE = 331;
constexpr std::uint32_t STONETALON = 406;
constexpr std::uint32_t HORDE_RACES = 690;          // orc, undead, tauren, troll, blood elf
constexpr std::uint32_t NEXT_ZONE_QUESTS = 800;     // quest ids of the next-zone world
constexpr std::uint32_t NEXT_ZONE_ENTRIES = 91000;  // its creature entries
constexpr float BOT_X = -9465.0f;                   // Bot()'s spot
constexpr float BOT_Y = 40.0f;

struct Check
{
    std::string name;
    bool pass{false};
    std::string text;
};

// A route worth taking: one field order 150 yd from the bot
inline RoutePlan SampleRoute(Snapshot const& bot, float worth = 50000.0f)
{
    QuestOrder order;
    order.mapId = bot.position.map;
    order.x = bot.position.x + 150.0f;
    order.y = bot.position.y;
    order.cell = 1;
    order.expected = {{PLAIN_QUEST, 0, 5}};
    order.minutes = 5.0f;
    RoutePlan route;
    route.orders = {order};
    route.worth = worth;
    route.minutes = 6.0f;
    return route;
}

inline bool IsRoute(Option const& option)
{
    return option.kind == GoalKind::Quest && option.targetType == TargetType::Route;
}

inline bool SameOptions(Ranked const& a, Ranked const& b)
{
    return a.ok == b.ok && a.failure == b.failure &&
           std::equal(a.options.begin(), a.options.end(), b.options.begin(), b.options.end(),
                      [](Option const& x, Option const& y)
                      {
                          return SameTarget(x, y) && x.reason == y.reason && x.value == y.value &&
                                 x.valuePerMinute == y.valuePerMinute && x.minutes == y.minutes;
                      });
}

inline bool SameRanked(Ranked const& a, Ranked const& b)
{
    return SameOptions(a, b) && a.considered == b.considered &&
           std::equal(a.dropped.begin(), a.dropped.end(), b.dropped.begin(), b.dropped.end(),
                      [](Dropped const& x, Dropped const& y)
                      { return x.kind == y.kind && x.target == y.target && std::string(x.reason) == y.reason; });
}

// The harness's Rank and PlanGoals: objects, so argument-dependent lookup never finds Goals' own beside them; the
// plan answers the take fixture's questions (the fixtures' bots are no players, WQ41b)
struct RankPlain
{
    Ranked operator()(Snapshot const& bot, Situation const& situation, TripFor tripFor = {}) const
    {
        return Goals::Rank(bot, situation, std::move(tripFor));
    }
};

struct PlanAnswered
{
    GoalPlan operator()(Snapshot const& bot, RouteContext const& context, Situation const& situation) const
    {
        return Goals::PlanGoals(TakeFixture::Answered(bot, context), context, situation);
    }
};

inline constexpr RankPlain Rank{};
inline constexpr PlanAnswered PlanGoals{};

inline TraitRules::BotTraits Traits(std::initializer_list<std::pair<TraitRules::Trait, int>> values)
{
    TraitRules::BotTraits traits;
    for (auto const& [trait, value] : values)
        traits.Values[TraitRules::Index(trait)] = static_cast<int8_t>(value);
    return traits;
}

inline Snapshot Bot(std::uint8_t level, std::uint32_t money)
{
    Snapshot bot;
    bot.bot = 1;
    bot.level = level;
    bot.race = HUMAN;
    bot.cls = WARRIOR;
    bot.position = {EASTERN, -9465.0f, 40.0f, 0.0f};
    bot.zone = ELWYNN;
    bot.area = GOLDSHIRE_AREA;
    bot.money = money;
    bot.bagSlots = 16;
    bot.bagFree = 8;
    bot.runSpeed = 7.0f;
    bot.hasHearthstone = true;
    bot.hearth = bot.position;
    return bot;
}

// The reserve a bot of this level keeps (copper): upkeep's real value is its own, the harness uses level^2 x 15
inline std::uint64_t ReserveAt(std::uint32_t level) { return static_cast<std::uint64_t>(level) * level * 15; }

inline Situation Reserved(Situation situation, std::uint32_t level)
{
    situation.reserveCopper = ReserveAt(level);
    return situation;
}

inline Situation Base(std::uint32_t level = 10)
{
    Situation situation;
    situation.reserveCopper = ReserveAt(level);
    return situation;
}

// The bot's quest goal: a near route of one order beside it, worth xp + copper x the band's exchange
// (RouteWeightsFor; questing-3 QT.9) over its minutes: a figure of the harness's own, since a route counts quests
// (questing-4 QU38) and the goal model ranks it by its kind (QU37)
inline RoutePlan NearRoute(Snapshot const& bot, Situation const& situation, float xp, float copper, float minutes)
{
    RoutePlan route = SampleRoute(bot, xp + copper * RouteWeightsFor(Prepare(bot, situation)).copper);
    route.minutes = minutes;
    return route;
}

inline GrindSpot Spot(std::uint32_t id, float xpPerKill, float copperPerKill, std::uint32_t minLevel = 9,
                      std::uint32_t maxLevel = 11)
{
    GrindSpot spot;
    spot.id = id;
    spot.zone = ELWYNN;
    spot.place = {EASTERN, -9400.0f, 100.0f, 0.0f};
    spot.minLevel = minLevel;
    spot.maxLevel = maxLevel;
    spot.xpPerKill = xpPerKill;
    spot.copperPerKill = copperPerKill;
    spot.killsPerMinute = 1.0f;
    spot.travelMinutes = 2.0f;
    return spot;
}

inline Option Made(GoalKind kind, std::uint32_t target, float rate, float minutes = 60.0f)
{
    Option option;
    option.kind = kind;
    option.target = target;
    option.minutes = minutes;
    option.valuePerMinute = rate;
    option.value = rate * minutes;
    option.reason = "made";
    return option;
}

inline Ranked Fresh(std::vector<Option> options)
{
    Ranked ranked;
    ranked.ok = true;
    std::sort(options.begin(), options.end(), RankBefore);
    ranked.options = std::move(options);
    return ranked;
}

inline std::string Summary(Ranked const& ranked)
{
    if (!ranked.ok)
        return "failed: " + ranked.failure;
    std::string text;
    for (Option const& option : ranked.options)
    {
        text += text.empty() ? "" : "; ";
        text +=
            ChoiceWord(option) + " " + option.reason + " " + std::to_string(static_cast<int>(option.valuePerMinute));
        for (std::string const& note : option.traitNotes)
            text += " " + note;
    }
    return text.empty() ? "no options" : text;
}

inline Option const* Top(Ranked const& ranked) { return ranked.options.empty() ? nullptr : &ranked.options.front(); }

inline Option const* Find(Ranked const& ranked, GoalKind kind, std::uint32_t target)
{
    for (Option const& option : ranked.options)
        if (option.kind == kind && option.target == target)
            return &option;
    return nullptr;
}

inline bool Has(Ranked const& ranked, GoalKind kind)
{
    return std::any_of(ranked.options.begin(), ranked.options.end(),
                       [kind](Option const& option) { return option.kind == kind; });
}

inline bool HasNote(Option const& option, char const* note)
{
    return std::find(option.traitNotes.begin(), option.traitNotes.end(), note) != option.traitNotes.end();
}

inline bool TopIs(Ranked const& ranked, GoalKind kind, std::uint32_t target, char const* reason = nullptr)
{
    Option const* top = Top(ranked);
    return top && top->kind == kind && top->target == target && (!reason || top->reason == reason);
}

inline bool SameList(Ranked const& a, Ranked const& b)
{
    if (a.ok != b.ok || a.options.size() != b.options.size())
        return false;
    for (std::size_t i = 0; i < a.options.size(); ++i)
        if (ChoiceWord(a.options[i]) != ChoiceWord(b.options[i]) || a.options[i].reason != b.options[i].reason ||
            a.options[i].valuePerMinute != b.options[i].valuePerMinute)
            return false;
    return true;
}

inline void Add(std::vector<Check>& checks, std::string name, bool pass, std::string text)
{
    checks.push_back({std::move(name), pass, std::move(text)});
}

inline void Broke(std::vector<Check>& checks)
{
    for (std::uint32_t const money : {0u, FLUSH})
    {
        Snapshot bot = Bot(10, money);
        Situation situation = Base();
        RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
        situation.route = &nearRoute;
        situation.spots = {Spot(11, 75.0f, 10.0f), Spot(12, 45.0f, 50.0f)};
        Ranked const ranked = Rank(bot, situation);
        if (!money)
        {
            // QU37: the quest goal ranks before an interest; without a route the bot grinds the spot whose copper it
            // weighs most. Strength SG8: only an earning Choose names is a money goal, no spot or node is relabelled
            situation.route = nullptr;
            Ranked const routeless = Rank(bot, situation);
            Add(checks,
                "money (SG8): a broke bot keeps its quest route, its copper spot a grind, and without a route grinds "
                "that spot (reason xp); no money option",
                Top(ranked) && IsRoute(*Top(ranked)) && Find(ranked, GoalKind::Grind, 12) &&
                    !Has(ranked, GoalKind::Money) && TopIs(routeless, GoalKind::Grind, 12, "xp") &&
                    !Has(routeless, GoalKind::Money),
                Summary(ranked) + " | " + Summary(routeless));
        }
        else
        {
            Option const* spot = Find(ranked, GoalKind::Grind, 12);
            Add(checks, "money: a flush bot does not choose money-making, the same spot is a grind",
                Top(ranked) && !Has(ranked, GoalKind::Money) && spot, Summary(ranked));
        }
    }
}

// LT1a (the user's rules, 2026-12-10): below level 10 a bot is in its first zone. It quests and does not farm: broke,
// with an unfunded need, a kill circuit, a herb node of its skill and a grind spot beside its quest route, at 1 and 5
// it takes the route, is offered no money option, the circuit and the spot are dropped `first_zone` and the herb node
// stays; at 12 the same bot farms its circuit or spot as before, short of its reserve (no money option outside
// strength, SG8). It moves only home: a human at 3 gets no far option to
// Stormwind, Teldrassil or Westfall, and standing in Stormwind one to Elwynn; at 12 Westfall and Stormwind stay
// candidates, Teldrassil and Dun Morogh do not, and a night elf of 12 may go to Teldrassil
inline void FirstZone(std::vector<Check>& checks)
{
    constexpr std::uint32_t STORMWIND = 1519;
    constexpr std::uint32_t TELDRASSIL = 141;
    constexpr std::uint32_t DUN_MOROGH = 1;
    constexpr std::uint8_t NIGHT_ELF = 4;
    constexpr std::uint8_t GNOME = 7;
    constexpr std::uint8_t TROLL = 8;
    constexpr std::uint32_t KILLS = Gather::CREATURE_STOP | 80013u;
    constexpr std::uint32_t HERB_NODE = 82;
    constexpr std::uint32_t GRIND_SPOT = 13;
    auto const dropped = [](Ranked const& ranked, GoalKind kind, std::uint32_t target)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [kind, target](Dropped const& drop)
                           { return drop.kind == kind && drop.target == target && drop.reason == FIRST_ZONE_REASON; });
    };
    auto const farOf = [](Ranked const& ranked) -> Option const*
    {
        auto const it = std::find_if(ranked.options.begin(), ranked.options.end(),
                                     [](Option const& one) { return IsRoute(one) && one.target != 0; });
        return it == ranked.options.end() ? nullptr : &*it;
    };

    bool quests = true;
    bool farms = false;
    std::string text;
    for (std::uint8_t const level : {1, 5, 12})
    {
        Snapshot bot = Bot(level, 0);
        bot.skills = {{HERBALISM, 75, 75}};  // no skill points: the node is worth its herbs
        Situation situation = Base(level);
        situation.shortfallCopper = 40;
        situation.shortKind = "Food";
        RoutePlan const nearRoute = NearRoute(bot, situation, 100.0f * level, 50.0f, 15.0f);
        situation.route = &nearRoute;
        GatherNode kills;
        kills.id = KILLS;
        kills.place = {EASTERN, -9420.0f, 60.0f, 0.0f};
        kills.gatherMinutes = 10.0f;
        kills.copperWorth = 5000.0f;
        kills.xpWorth = 20.0f * level;
        kills.stops = {KILLS, KILLS + 1};
        kills.fightMinutes = 4.0f;
        GatherNode herb;
        herb.id = HERB_NODE;
        herb.skill = HERBALISM;
        herb.required = 25;
        herb.walkMinutes = 0.5f;
        herb.copperWorth = 2.0f;  // offered, worth less than the route
        situation.nodes = {kills, herb};
        situation.spots = {Spot(GRIND_SPOT, 75.0f, 10.0f, level, level + 1u)};
        Ranked const ranked = Rank(bot, situation);
        text += "level " + std::to_string(level) + ": " + Summary(ranked) + " | ";
        Need const& need = ranked.need;
        if (FarTaste::InFirstZone(level))
            quests = quests && Top(ranked) && IsRoute(*Top(ranked)) && Top(ranked)->target == 0 &&
                     !Has(ranked, GoalKind::Money) && !Has(ranked, GoalKind::Grind) &&
                     !Find(ranked, GoalKind::Gather, KILLS) && dropped(ranked, GoalKind::Gather, KILLS) &&
                     dropped(ranked, GoalKind::Grind, GRIND_SPOT) && Find(ranked, GoalKind::Gather, HERB_NODE) &&
                     !need.shortOfReserve &&
                     std::abs(need.factor - need.exchange * NeedShare(need.reserve, need.reserve, need.flush)) <=
                         1e-4f * need.exchange;
        else
            farms = !Has(ranked, GoalKind::Money) && need.shortOfReserve && !dropped(ranked, GoalKind::Gather, KILLS) &&
                    (Find(ranked, GoalKind::Gather, KILLS) || Find(ranked, GoalKind::Grind, GRIND_SPOT));
    }
    Add(checks,
        "first zone (LT1a): a broke bot at 1 and 5 takes its quest route, no money option, its kill circuit and grind "
        "spot dropped first_zone, its herb node kept, a copper at the reserve's weight; at 12 it farms its circuit or "
        "spot, short of its reserve",
        quests && farms, text);

    auto const farTo = [](Snapshot const& bot, std::uint32_t node, std::uint32_t zone, float perMinute)
    {
        RoutePlan plan = SampleRoute(bot, 900.0f);
        plan.orders.front().node = node;
        plan.move.zone = zone;
        plan.move.contentMinutes = 60.0f;
        plan.move.countedTrip = 10.0f;
        plan.move.perMinute = perMinute;
        return plan;
    };
    Snapshot young = Bot(3, FLUSH);
    Situation home = Base(3);
    RoutePlan homeRoute = NearRoute(young, home, 300.0f, 50.0f, 15.0f);
    homeRoute.farRoutes = {farTo(young, 9201, STORMWIND, 900.0f), farTo(young, 9202, TELDRASSIL, 800.0f),
                           farTo(young, 9203, WESTFALL, 700.0f)};
    home.route = &homeRoute;
    Ranked const stays = Rank(young, home);
    Snapshot displaced = young;
    displaced.zone = STORMWIND;
    Situation away = Base(3);
    RoutePlan awayRoute = NearRoute(displaced, away, 300.0f, 50.0f, 15.0f);
    awayRoute.farRoutes = {farTo(displaced, 9202, TELDRASSIL, 800.0f), farTo(displaced, 9204, ELWYNN, 500.0f)};
    away.route = &awayRoute;
    Ranked const returns = Rank(displaced, away);
    Add(checks,
        "first zone (LT1a): a human at 3 gets no far option to Stormwind, Teldrassil or Westfall; standing in "
        "Stormwind it gets the one home to Elwynn",
        !farOf(stays) && farOf(returns) && farOf(returns)->target == 9204, Summary(stays) + " | " + Summary(returns));

    // Events WHE3d: the constraint nofar keeps the near option alone, where the same bot had a far one
    away.noFar = true;
    Ranked const held = Rank(displaced, away);
    Add(checks, "nofar: the bot that had a far option keeps its near route alone", !farOf(held) && Top(held),
        Summary(held));

    // Planner-4 PW5: the ranking that keeps no far option says why in its option rows: three candidates with worth,
    // each to a zone a human at 3 may not move to
    RoutePlan refused = homeRoute;
    for (RoutePlan& place : refused.farRoutes)
        place.move.plainPerMinute = place.move.perMinute;
    std::vector<GoalLog::OptionRow> const dropRows = GoalLog::RouteOptionRows(stays, refused, young.race, young.level);
    auto const dropRow = std::find_if(dropRows.begin(), dropRows.end(), [](GoalLog::OptionRow const& row)
                                      { return std::string(row.word) == GoalLog::FAR_DROP_WORD; });
    bool const dropSays = dropRow != dropRows.end() && dropRow->value == 3.0f && dropRow->figures.size() == 5 &&
                          dropRow->figures[0].value == 0.0f && dropRow->figures[1].value == 0.0f &&
                          dropRow->figures[2].value == 3.0f;
    Add(checks,
        "far drop (PW5): a ranking with the near option and three far places a human at 3 may not move to writes "
        "far_drop with 3 candidates, all 3 dropped for their destination",
        dropSays, std::to_string(dropRows.size()) + " rows");

    Snapshot const grown = Bot(12, FLUSH);
    RoutePlan wide;
    wide.farRoutes = {farTo(grown, 9202, TELDRASSIL, 900.0f), farTo(grown, 9205, DUN_MOROGH, 850.0f),
                      farTo(grown, 9201, STORMWIND, 800.0f), farTo(grown, 9203, WESTFALL, 700.0f)};
    RoutePlan noCapital;
    noCapital.farRoutes = {wide.farRoutes[0], wide.farRoutes[1], wide.farRoutes[3]};
    auto const nodeOf = [](RoutePlan const* plan) { return plan ? plan->orders.front().node : 0u; };
    std::uint32_t const human = nodeOf(BestFarRoute(wide, HUMAN, 12));
    std::uint32_t const humanNoCapital = nodeOf(BestFarRoute(noCapital, HUMAN, 12));
    std::uint32_t const nightElf = nodeOf(BestFarRoute(wide, NIGHT_ELF, 12));
    bool const table = FarTaste::FarDestination(ELWYNN, HUMAN, 3) && !FarTaste::FarDestination(STORMWIND, HUMAN, 3) &&
                       !FarTaste::FarDestination(WESTFALL, HUMAN, 9) && FarTaste::FarDestination(WESTFALL, HUMAN, 10) &&
                       FarTaste::FarDestination(DUN_MOROGH, GNOME, 3) && FarTaste::FarDestination(14, TROLL, 60) &&
                       !FarTaste::FarDestination(215, HUMAN, 60) && FarTaste::FarDestination(ELWYNN, HUMAN, 55);
    Add(checks,
        "first zone (LT1a): at 12 a human may move to Stormwind or Westfall, never to Teldrassil or Dun Morogh; a "
        "night elf may go home to Teldrassil; the start zone table",
        human == 9201 && humanNoCapital == 9203 && nightElf == 9202 && table,
        std::to_string(human) + " " + std::to_string(humanNoCapital) + " " + std::to_string(nightElf) + " table " +
            std::to_string(table));

    // NQ21: every race's services below 10 stand in its start zone and capital only
    struct Home
    {
        std::uint8_t race;
        std::uint32_t zone;
        std::uint32_t neighbour;
        std::uint32_t capital;
    };
    constexpr std::array<Home, 10> HOMES{{{HUMAN, ELWYNN, WESTFALL, STORMWIND},
                                          {3, DUN_MOROGH, 38, 1537},
                                          {GNOME, DUN_MOROGH, 38, 1537},
                                          {NIGHT_ELF, TELDRASSIL, 148, 1657},
                                          {11, 3524, 3525, 3557},
                                          {2, 14, 17, 1637},
                                          {TROLL, 14, 17, 1637},
                                          {6, 215, 17, 1638},
                                          {5, 85, 130, 1497},
                                          {10, 3430, 3433, 3487}}};
    std::string foreign;
    for (Home const& home : HOMES)
        if (!FarTaste::HomeService(home.zone, home.race, 9) || !FarTaste::HomeService(home.capital, home.race, 9) ||
            FarTaste::HomeService(home.neighbour, home.race, 9) ||
            !FarTaste::HomeService(home.neighbour, home.race, 10))
            foreign += " " + std::to_string(home.race);
    // Another race's capital is not home: a human of 9 in Ironforge
    Add(checks, "home services (NQ21): start zone and own capital yes, the neighbour zone no at 9 and yes at 10",
        foreign.empty() && !FarTaste::HomeService(1537, HUMAN, 9), "wrong races:" + foreign);
}

inline void Errands(std::vector<Check>& checks)
{
    Snapshot bot = Bot(10, FLUSH);
    bot.bagFree = 0;
    Situation situation = Base();
    RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
    situation.route = &nearRoute;
    situation.bags.sellableSlots = 10;
    situation.bags.vendor = {77, 1.0f, true};
    Ranked const ranked = Rank(bot, situation);
    Add(checks, "errand: full bags near a vendor sell", TopIs(ranked, GoalKind::Errand, 77, "bags_full_vendor_near"),
        Summary(ranked));

    // Economy EC56: a lap needs room for one take (a free slot or a held stack of a node's main yield), not a share
    // of free bags; without it no circuit is planned (GatherLive FillGatherCircuit) and the errand then ranks
    auto const lapStarts = [](std::uint32_t free, std::vector<std::uint32_t> const& stacks)
    {
        Gather::Node node;
        node.yields = {{2770, 2.0, 0, 5, 0}};
        std::vector<Gather::Node> nodes{node};
        Gather::KeepRoomy(nodes, free, stacks);
        return !nodes.empty();
    };
    Snapshot almost = bot;
    almost.bagSlots = 20;
    almost.bagFree = 2;
    std::uint32_t const used = Gather::BagUsedPercent(almost.bagSlots, almost.bagFree);
    // NQ29: the bags are wanted, so the sale rides on a vendor at hand
    Situation handy = situation;
    handy.bags.vendor.walkMinutes = WorldTravel::WalkMinutes(20.0f, almost.runSpeed);
    Ranked const almostRanked = Rank(almost, handy);
    Add(checks, "errand (EC56): a gatherer at 90 % starts its lap and its sale at hand ranks",
        used == 90 && lapStarts(almost.bagFree, {}) && Has(almostRanked, GoalKind::Errand),
        Summary(almostRanked) + " " + std::to_string(used));
    // the control: the old limit held this lap back above 80 % used bags
    auto const oldLimit = [](std::uint32_t percent) { return percent <= 80; };
    Add(checks, "errand (EC56): control: the old 80 % limit refuses the lap at 90 %",
        !oldLimit(used) && oldLimit(used) != lapStarts(almost.bagFree, {}), std::to_string(used));
    Add(checks, "errand (EC56): without a free slot or a held stack no lap starts, on a held stack one does",
        !lapStarts(0, {}) && !lapStarts(0, {765}) && lapStarts(0, {2770}), "");

    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
    in.fresh = &ranked;
    in.delta.needAtHand = true;
    Replan const replan = ReplanDecision(in);
    Add(checks, "errand (NQ29): full bags press, the vendor stop replaces the route goal",
        replan.verdict == ReplanVerdict::Switch && replan.chosen && replan.chosen->kind == GoalKind::Errand &&
            replan.chosen->level == NeedLevel::Pressing,
        std::string(ReplanWord(replan.verdict)) + " " + replan.reason);

    Situation distant = situation;
    distant.bags.vendor.walkMinutes = WorldTravel::ERRAND_MAX_WALK_MINUTES + 5.0f;
    Ranked const farRanked = Rank(bot, distant);
    Add(checks, "errand: no trip to a vendor beyond the walk limit", !Has(farRanked, GoalKind::Errand),
        Summary(farRanked));

    Snapshot half = bot;
    half.bagFree = 8;
    Ranked const halfRanked = Rank(half, situation);
    Add(checks, "errand: half-full bags make no trip", !Has(halfRanked, GoalKind::Errand), Summary(halfRanked));

    // NQ8 (NQ.10), NQ29: a vendor at hand needs no full bags, wanted ones (80 % used). 2 free slots of 16 (87 %) and 5
    // sellable stacks beside a vendor 20 yd away: the sale is offered and the replan picks it up over the route; the
    // same vendor 300 yd away makes no option (wanted bags make no trip of their own); at 11 free slots (31 %) no sale
    // is offered and the route goes on (QU37: an offered need ranks above the quest goal, so the offer decides).
    // The route is a hub's: its next hand-ins 5 minutes away (1500 XP, 200 c)
    RoutePlan const hubRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 5.0f);
    auto const atHand = [&bot, &hubRoute](std::uint32_t free, float yards, Ranked& ranked)
    {
        Snapshot shopper = bot;
        shopper.bagFree = free;
        Situation place = Base();
        place.route = &hubRoute;
        place.bags.sellableSlots = 5;
        place.bags.vendor = {77, WorldTravel::WalkMinutes(yards, shopper.runSpeed), false};
        ranked = Rank(shopper, place);
        ReplanInput replanIn;
        replanIn.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
        replanIn.fresh = &ranked;
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Errand)
                replanIn.delta.needAtHand = NeedAtHand(option, shopper.runSpeed);
        Replan const decided = ReplanDecision(replanIn);
        return decided.verdict != ReplanVerdict::Stay && decided.chosen && decided.chosen->kind == GoalKind::Errand;
    };
    Ranked twoNear;
    Ranked twoFar;
    Ranked elevenNear;
    bool const twoNearTaken = atHand(2, 20.0f, twoNear);
    bool const twoFarTaken = atHand(2, 300.0f, twoFar);
    bool const elevenNearTaken = atHand(11, 20.0f, elevenNear);
    Add(checks,
        "errand (NQ8, NQ29): a vendor at 20 yd with 2 free slots of 16 and 5 sellable stacks is taken; at 300 yd not; "
        "with 11 free slots not",
        twoNearTaken && Has(twoNear, GoalKind::Errand) && !twoFarTaken && !Has(twoFar, GoalKind::Errand) &&
            !elevenNearTaken,
        "2 free 20 yd: " + Summary(twoNear) + "; 2 free 300 yd: " + Summary(twoFar) +
            "; 11 free 20 yd: " + Summary(elevenNear));

    // NQ8 invariant: over generated bags, vendors and measured trip minutes, a sale the planner offers is one the
    // errand trip takes (the same rates, slots and vendor), so the planner never switches to a sale the trip then
    // refuses. (The former "not offered again after the sale" could not fail: the sale empties exactly the stacks the
    // planner reads, SellAction::ReadSale, and without any no sale is offered.)
    std::uint32_t generated = 0;
    std::uint32_t offered = 0;
    std::uint32_t refused = 0;
    std::string firstRefused;
    auto const sells = [](Ranked const& ranked)
    {
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Errand && std::string_view(option.reason).starts_with("bags_full"))
                return true;
        return false;
    };
    for (std::uint8_t const level : {5, 25, 45, 75})
        for (std::uint32_t const slots : {16u, 36u, 76u})
            for (std::uint32_t free = 0; free <= slots; free += slots / 8)
                for (std::uint32_t const share : {1u, 2u, 4u})
                    for (float const yards : {5.0f, 20.0f, 39.0f, 60.0f, 300.0f, 1500.0f})
                        for (float const tripMinutes : {0.1f, 3.0f, 10.0f})
                        {
                            std::uint32_t const sellable = (slots - free) / share;
                            if (!sellable)
                                continue;
                            Snapshot shopper = Bot(level, FLUSH);
                            shopper.bagSlots = slots;
                            shopper.bagFree = free;
                            Situation place = Base(level);
                            WorldTravel::SlotMeasure measured;  // a measured t, read as the bot reads it
                            measured.HasTrip = true;
                            measured.TripMinutes = tripMinutes;
                            place.bags.ratesSet = true;
                            place.bags.rates = WorldTravel::CurrentRates(
                                measured, WorldTravel::DEFAULT_SLOT_BANDS[WorldTravel::LevelBand(level)]);
                            place.bags.sellableSlots = sellable;
                            place.bags.vendor = {77, WorldTravel::WalkMinutes(yards, shopper.runSpeed), false};
                            ++generated;
                            if (!sells(Rank(shopper, place)))
                                continue;
                            ++offered;
                            WorldTravel::ErrandSnapshot trip;
                            trip.Level = level;
                            trip.Money = FLUSH;
                            trip.Rates = place.bags.rates;
                            trip.FreeSlots = free;
                            trip.SellableSlots = sellable;
                            trip.MinutesToNextStop = place.bags.minutesToNextStop;
                            trip.Stops = {{77, {0, yards, 0.0f, 0.0f}, WorldTravel::SERVICE_VENDOR}};
                            WorldTravel::TripRequest request;
                            request.Start = {0, 0.0f, 0.0f, 0.0f};
                            request.YardsPerSecond = shopper.runSpeed;
                            request.Rates = trip.Rates;
                            WorldTravel::TripPlan const plan = WorldTravel::PlanTrip(
                                request, trip.Stops, WorldTravel::CollectOffers(trip, WorldTravel::TravelProviders()));
                            bool const takes = std::any_of(
                                plan.Stops.begin(), plan.Stops.end(),
                                [](WorldTravel::TripStop const& stop)
                                {
                                    return std::any_of(stop.Errands.begin(), stop.Errands.end(),
                                                       [](WorldTravel::ErrandOffer const& errand)
                                                       { return errand.Kind == WorldTravel::ErrandKind::Sell; });
                                });
                            if (takes)
                                continue;
                            ++refused;
                            if (firstRefused.empty())
                                firstRefused = "; first: level " + std::to_string(level) + ", " + std::to_string(free) +
                                               " free of " + std::to_string(slots) + ", " + std::to_string(sellable) +
                                               " sellable, " + std::to_string(yards) + " yd, t " +
                                               std::to_string(tripMinutes);
                        }
    Add(checks, "errand (NQ8): a sale the planner offers the errand trip takes", offered && !refused,
        std::to_string(generated) + " bags, " + std::to_string(offered) + " offered, " + std::to_string(refused) +
            " refused by the trip" + firstRefused);

    // The craft queue (professions WR14b): worth its walk to the station, a trip of its own naming no vendor; no
    // worth, a worth below the errand rules' detour, or a station beyond the walk limit, makes none
    auto const crafts = [](Ranked const& ranked)
    {
        return std::any_of(
            ranked.options.begin(), ranked.options.end(), [](Option const& option)
            { return option.kind == GoalKind::Errand && option.target == 0 && option.reason == "craft"; });
    };
    Situation queued = situation;
    queued.stationCraft = {1000000.0f, 3.0f, 2.0f};
    Ranked const queuedRanked = Rank(half, queued);
    Add(checks, "errand: a craft queue worth its walk makes a craft trip", crafts(queuedRanked), Summary(queuedRanked));
    Situation worthless = queued;
    worthless.stationCraft.worth = 0.0f;
    Ranked const worthlessRanked = Rank(half, worthless);
    Add(checks, "errand: a craft queue worth nothing makes no trip", !Has(worthlessRanked, GoalKind::Errand),
        Summary(worthlessRanked));
    Situation little = queued;
    little.stationCraft.worth = 1.0f;
    Ranked const littleRanked = Rank(half, little);
    Add(checks, "errand: a craft queue worth less than the errand rules' detour makes no trip", !crafts(littleRanked),
        Summary(littleRanked));
    Situation farStation = queued;
    farStation.stationCraft.walkMinutes = WorldTravel::ERRAND_MAX_WALK_MINUTES + 5.0f;
    Ranked const farStationRanked = Rank(half, farStation);
    Add(checks, "errand: no craft trip to a station beyond the walk limit", !crafts(farStationRanked),
        Summary(farStationRanked));

    // Three quarters full: an orderly bot's bags are wanted (its share 65 %) and it sells at a vendor at hand now, an
    // untidy one (95 %) waits (NQ29: wanted bags ride on a stop at hand, the trait shifts the share)
    for (int const order : {STRONG_TRAIT, -STRONG_TRAIT})
    {
        Snapshot fill = bot;
        fill.bagFree = 4;
        fill.traits = Traits({{TraitRules::Trait::Orderliness, order}});
        Situation some = situation;
        some.bags.sellableSlots = 8;
        some.bags.vendor.walkMinutes = WorldTravel::WalkMinutes(20.0f, fill.runSpeed);
        Ranked const orderRanked = Rank(fill, some);
        bool const errand = Has(orderRanked, GoalKind::Errand);
        Add(checks, order > 0 ? "errand: an orderly bot sells three quarters full" : "errand: an untidy bot waits",
            order > 0 ? errand : !errand, Summary(orderRanked));
    }

    // Strength SG8: a running earning waits at the gather limit, so there an untidy bot's bags press too and the
    // needs' trip is offered; without a held earning the untidy bot still waits
    {
        Snapshot untidy = bot;
        untidy.bagSlots = 16;
        untidy.bagFree = 3;
        untidy.traits = Traits({{TraitRules::Trait::Orderliness, -STRONG_TRAIT}});
        Situation full = situation;
        full.bags.sellableSlots = 8;
        Ranked const waits = Rank(untidy, full);
        full.bags.earningHeld = true;
        Ranked const earning = Rank(untidy, full);
        auto const sells = [](Ranked const& ranked)
        {
            return std::any_of(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                               { return option.kind == GoalKind::Errand && option.reason.rfind("bags_full", 0) == 0; });
        };
        Add(checks,
            "errand (SG8): an untidy bot earning at 81 % is offered the sell trip (the earning waits there), not "
            "earning it waits",
            sells(earning) && !sells(waits), Summary(earning) + " | " + Summary(waits));
    }

    // A bag: bought by a flush bot, not by a broke one (WT2's ShouldBuyBag)
    for (std::uint32_t const money : {FLUSH, 300u})
    {
        Snapshot buyer = Bot(10, money);
        buyer.bagFree = 2;
        Situation offer = Base();
        offer.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}};
        Ranked const bagRanked = Rank(buyer, offer);
        bool const buys = Has(bagRanked, GoalKind::BuyBag);
        Add(checks, money == FLUSH ? "bag: a flush bot buys a bag worth its price" : "bag: a broke bot does not",
            money == FLUSH ? buys : !buys, Summary(bagRanked));
    }

    // Consolidation-4 CN21f1: a goal's order names its trainer, its runeforge, its vendors or the need any vendor
    // serves
    {
        auto const order = [](GoalKind kind, ErrandPurpose purpose, bool targetOnly = false)
        {
            Option option;
            option.kind = kind;
            option.SetErrand(purpose);
            option.target = 5;
            option.place = {1, 2.0f, 3.0f, 4.0f};
            option.trainerEntry = 6;
            option.bagSellers = {7, 8};
            option.targetOnly = targetOnly;
            WorldTravel::TripOrder const made = TripOrderOf(option);
            auto const placed = [](WorldTravel::ErrandPlace const& at)
            { return at.MapId == 1 && at.X == 2.0f && at.Y == 3.0f && at.Z == 4.0f; };
            std::string vendors = made.VendorNeed ? WorldTravel::ErrandKindName(*made.VendorNeed) : "";
            for (std::uint32_t const vendor : made.Vendors)
                vendors += std::to_string(vendor);
            return vendors + "/" + std::to_string(made.Trainer) + (placed(made.TrainerPlace) ? "@" : "") + "/" +
                   std::to_string(made.Forge) + (placed(made.ForgePlace) ? "@" : "");
        };
        using enum ErrandPurpose;
        std::string const orders = order(GoalKind::Errand, BagsFull) + " " + order(GoalKind::Errand, Repair) + " " +
                                   order(GoalKind::Errand, Repair, true) + " " + order(GoalKind::Errand, Training) +
                                   " " + order(GoalKind::Errand, Rune) + " " + order(GoalKind::Errand, Pet) + " " +
                                   order(GoalKind::BuyBag, Bag);
        Add(checks, "errand trip: a goal's order names its need, vendors, class trainer or runeforge",
            orders == "sell/0/0 repair/0/0 5/0/0 /6@/0 /0/6@ /0/0 78/0/0", orders);
    }

    // CN21f1: an option holds the trip that serves its purpose, or is none; its price and vendor are the trip's
    {
        std::vector<Goals::Goal> asked;
        TripOffer give;
        ErrandPurpose none = ErrandPurpose::None;
        auto const tripFor = [&](Goals::Goal const& goal)
        {
            asked.push_back(goal);
            TripOffer refused;
            refused.refused = "route_too_far";
            return goal.errand == none ? refused : give;
        };
        auto const dropped = [](Ranked const& ranked, std::string const& reason)
        {
            return std::any_of(ranked.dropped.begin(), ranked.dropped.end(),
                               [&reason](Dropped const& drop) { return drop.reason == reason; });
        };
        Snapshot full = Bot(10, FLUSH);
        full.bagFree = 0;
        full.lowestDurabilityPercent = 0;
        full.brokenItems = 2;
        full.repairCheapest = 100;
        Situation town = Base();
        town.bags.sellableSlots = 10;
        town.bags.vendor = {77, 1.0f, true};
        town.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}, {4496, 78, 3.0f, 400, 6, 0}};
        give = {.trip = nullptr,
                .refused = nullptr,
                .minutes = 9.0f,
                .needMinutes = 3.0f,
                .vendor = 88,
                .place = {0, 5.0f, 6.0f, 7.0f}};
        Ranked const sale = Rank(full, town, tripFor);
        Option const* const sells = Find(sale, GoalKind::Errand, 88);
        Add(checks, "errand trip: the sale's target and price are those of the vendor its trip visits",
            sells && sells->errand == ErrandPurpose::BagsFull && sells->minutes == 9.0f && sells->needMinutes == 3.0f,
            Summary(sale));
        Option const* const bag = Find(sale, GoalKind::BuyBag, 4496);
        auto const bagAsk = std::find_if(asked.begin(), asked.end(),
                                         [](Goals::Goal const& goal) { return goal.kind == GoalKind::BuyBag; });
        Add(checks, "errand trip: a bag asks one trip for all its sellers and takes the trip's place",
            bag && bag->place.x == 5.0f && bag->minutes == 9.0f && bagAsk != asked.end() &&
                bagAsk->bagSellers == std::vector<std::uint32_t>{77, 78} &&
                std::count_if(asked.begin(), asked.end(),
                              [](Goals::Goal const& goal) { return goal.kind == GoalKind::BuyBag; }) == 1,
            Summary(sale));

        none = ErrandPurpose::BagsFull;
        Ranked const repairs = Rank(full, town, tripFor);
        Option const* const worn = Find(repairs, GoalKind::Errand, 88);
        Add(checks, "errand trip: a sale without a trip leaves the errand to the repair",
            worn && worn->errand == ErrandPurpose::Repair && dropped(repairs, "route_too_far"), Summary(repairs));

        Snapshot bare = full;
        bare.brokenItems = 0;
        bare.lowestDurabilityPercent = 100;
        bare.repairCheapest = 0;
        town.bagOffers.clear();
        Ranked const nothing = Rank(bare, town, tripFor);
        Add(checks, "errand trip: no trip, no errand option", !Has(nothing, GoalKind::Errand), Summary(nothing));

        // Sick: the stone when no trip serves
        Snapshot sick = bare;
        sick.sickMs = 600000;
        sick.sickErrandOpen = true;
        sick.hasHearthstone = true;
        sick.hearthCooldownMs = 0;
        Situation safe = town;
        safe.bags.vendor.safe = true;
        Ranked const stone = Rank(sick, safe, tripFor);
        Add(checks, "errand trip: a sick bot without a trip goes by its stone",
            std::any_of(stone.options.begin(), stone.options.end(),
                        [](Option const& option) { return option.errand == ErrandPurpose::SickHearth; }),
            Summary(stone));

        // The next vendor is judged by its own walk
        none = ErrandPurpose::None;
        give.needMinutes = 1000.0f;
        Ranked const far = Rank(bare, town, tripFor);
        Add(checks, "errand trip: another vendor too far for the sale's worth makes no errand",
            !Has(far, GoalKind::Errand) && dropped(far, "not_worth"), Summary(far));

        // At hand is read from the stop, not from the tour
        Option hand;
        hand.kind = GoalKind::Errand;
        hand.level = NeedLevel::Wanted;
        hand.minutes = 12.0f;
        hand.needMinutes = 0.0f;
        Add(checks, "errand trip: a need at hand stays at hand on a long tour", Goals::NeedAtHand(hand, bare.runSpeed),
            "");
    }

    // PN32: the offer keeps back what the stop keeps back (bagKept), not the model's reserve alone: a purse a copper
    // short of price and kept offers no bag trip the stop would refuse (mutant: the reserve alone)
    {
        Snapshot buyer = Bot(10, FLUSH);
        buyer.bagFree = 2;
        Situation offer = Base();
        offer.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}};
        offer.bagKept = FLUSH - 399;
        Ranked const short_ = Rank(buyer, offer);
        offer.bagKept = ReserveAt(10);
        Ranked const paid = Rank(buyer, offer);
        Add(checks, "bag: no offer a copper short of the price over what the stop keeps back",
            !Has(short_, GoalKind::BuyBag) && Has(paid, GoalKind::BuyBag), Summary(short_) + " | " + Summary(paid));
    }

    // Planner-8 PQ7: a bag waits while the near route's first stop is work in the bot's own area; the vendor stop's
    // errand does not change (mutant: AddBagOffers without the condition)
    {
        Snapshot buyer = Bot(10, FLUSH);
        buyer.bagFree = 2;
        Situation offer = Base();
        offer.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}};
        offer.bags.sellableSlots = 10;
        offer.bags.vendor = {77, WorldTravel::WalkMinutes(20.0f, buyer.runSpeed), true};  // at hand (NQ29)
        RoutePlan route = NearRoute(buyer, offer, 1500.0f, 200.0f, 20.0f);
        offer.route = &route;
        Ranked const away = Rank(buyer, offer);
        route.ownArea = true;
        Ranked const own = Rank(buyer, offer);
        Add(checks, "bag (PQ7): the bag is offered while the first stop is not own-area work",
            Has(away, GoalKind::BuyBag), Summary(away));
        Add(checks, "bag (PQ7): the quest wins over the bag while the first stop is own-area work",
            !Has(own, GoalKind::BuyBag) && Has(own, GoalKind::Quest), Summary(own));
        Option const* const sale = Find(away, GoalKind::Errand, 77);
        Option const* const kept = Find(own, GoalKind::Errand, 77);
        Add(checks, "bag (PQ7): the vendor errand with that bag is unchanged",
            sale && kept && sale->reason == kept->reason && sale->level == kept->level &&
                sale->minutes == kept->minutes && sale->expected == kept->expected,
            Summary(away) + " | " + Summary(own));
    }

    // The live Situation's inputs (WT63c, InterludeInputs.h): the nearest vendor, the nearest repairer behind it, and
    // the bags larger than the smallest one carried within the walk limit
    constexpr float RUN_YARDS_PER_SECOND = 7.0f;
    Situation live = Base();
    FillErrandInputs(
        live, {{77, 60.0f, false}, {78, 400.0f, true}, {79, 9000.0f, true}},
        {{4496, 80, 120.0f, 400, 6, {1, 2.0f, 3.0f}}, {4497, 80, 120.0f, 300, 4}, {4498, 81, 9000.0f, 400, 10}},
        RUN_YARDS_PER_SECOND, 4);
    bool const filled = live.bags.vendor.id == 77 && !live.bags.vendor.repairs && live.bags.vendor.walkMinutes > 0.0f &&
                        live.bags.repairer.id == 78 && live.bags.repairer.repairs && live.bagOffers.size() == 1 &&
                        live.bagOffers[0].item == 4496 && live.bagOffers[0].vendor == 80 &&
                        live.bagOffers[0].replacedSlots == 4 && live.bagOffers[0].place.map == 1 &&
                        live.bagOffers[0].place.x == 2.0f && live.bagOffers[0].place.y == 3.0f;
    Add(checks, "live inputs: the nearest vendor, the nearest repairer and the bag offers in reach", filled,
        std::to_string(live.bags.vendor.id) + " " + std::to_string(live.bags.repairer.id) + " " +
            std::to_string(live.bagOffers.size()));
    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Ranked const wornRanked = Rank(worn, live);
    bool const repairs =
        std::any_of(wornRanked.options.begin(), wornRanked.options.end(), [](Option const& option)
                    { return option.kind == GoalKind::Errand && option.target == 78 && option.reason == "repair"; });
    Add(checks, "live inputs: worn gear goes to the repairer, not to the nearer vendor that does not repair", repairs,
        Summary(wornRanked));
    Snapshot buyer = Bot(10, FLUSH);
    buyer.bagFree = 2;
    Ranked const liveBags = Rank(buyer, live);
    Add(checks, "live inputs: the bag offer is weighed", Has(liveBags, GoalKind::BuyBag), Summary(liveBags));
    // NQ20: a vendor whose place is refused is not picked: the next one is priced by its own distance
    Situation second = Base();
    FillErrandInputs(second, {{78, 60.0f, true, false, true}, {79, 400.0f, true}}, {}, RUN_YARDS_PER_SECOND, 4);
    Add(checks, "live inputs: the nearest vendor refused, the second picked",
        second.bags.vendor.id == 79 && second.bags.repairer.id == 79 &&
            second.bags.vendor.walkMinutes == WorldTravel::WalkMinutes(400.0f, RUN_YARDS_PER_SECOND),
        std::to_string(second.bags.vendor.id) + " " + std::to_string(second.bags.repairer.id));
    Situation none = Base();
    FillErrandInputs(none, {{78, 60.0f, true, false, true}, {79, 400.0f, true, false, true}}, {}, RUN_YARDS_PER_SECOND,
                     4);
    Ranked const noneRanked = Rank(worn, none);
    Add(checks, "live inputs: every vendor refused, no errand",
        none.bags.vendor.walkMinutes < 0.0f && none.bags.repairer.walkMinutes < 0.0f &&
            !Has(noneRanked, GoalKind::Errand),
        Summary(noneRanked));
    // Planner PN10 (cause A, today's behaviour, not a rule): Flandy's two repairers by straight yards from its start,
    // the camp's (1669, 911 yd) and the town's (1668, 916 yd): the nearer is the goal's whatever stands around it
    // (VendorSeen holds no danger; `safe` is a sick bot's only); once the trip's third death refuses the camp's place
    // (NQ20), the town's is the goal's
    auto const repairsAt = [](Ranked const& ranked, std::uint32_t target)
    {
        return std::any_of(
            ranked.options.begin(), ranked.options.end(), [target](Option const& option)
            { return option.kind == GoalKind::Errand && option.target == target && option.reason == "repair"; });
    };
    Situation camp = Base();
    FillErrandInputs(camp, {{1669, 911.2f, true}, {1668, 915.9f, true}}, {}, RUN_YARDS_PER_SECOND, 4);
    Ranked const campRanked = Rank(worn, camp);
    Situation campRefused = Base();
    FillErrandInputs(campRefused, {{1669, 911.2f, true, false, true}, {1668, 915.9f, true}}, {}, RUN_YARDS_PER_SECOND,
                     4);
    Ranked const townRanked = Rank(worn, campRefused);
    Add(checks,
        "PN10: worn gear goes to the nearest repairer, a camp's 5 yd nearer than a town's; the camp refused, the "
        "town's",
        repairsAt(campRanked, 1669) && !repairsAt(campRanked, 1668) && repairsAt(townRanked, 1668),
        Summary(campRanked) + " | " + Summary(townRanked));
}

inline void Careful(std::vector<Check>& checks)
{
    // The same weight at the goal level: an elite grinding spot is refused by the careful bot, the daring one goes
    for (int const caution : {STRONG_TRAIT, -STRONG_TRAIT})
    {
        Snapshot bot = Bot(10, FLUSH);
        bot.traits = Traits({{TraitRules::Trait::Caution, caution}});
        Situation situation = Base();
        GrindSpot elite = Spot(21, 150.0f, 5.0f);
        elite.eliteShare = 0.8f;
        elite.killsPerMinute = 0.8f;
        situation.spots = {elite, Spot(22, 60.0f, 5.0f)};
        Ranked const ranked = Rank(bot, situation);
        bool const refused = std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [](Dropped const& dropped)
                                         { return dropped.target == 21 && dropped.reason == "too_risky:careful"; });
        if (caution > 0)
            Add(checks, "careful: a careful bot refuses the elite spot", refused && TopIs(ranked, GoalKind::Grind, 22),
                Summary(ranked));
        else
            Add(checks, "careful: a daring bot grinds the elite spot", TopIs(ranked, GoalKind::Grind, 21),
                Summary(ranked));
    }
}

inline void MidTrip(std::vector<Check>& checks)
{
    ReplanInput in;
    in.current = {GoalKind::Quest, 30, 100.0f, false, true};

    Ranked const same = Fresh({Made(GoalKind::Quest, 30, 100.0f)});
    in.fresh = &same;
    in.delta.giver = PassingGiver{900, 601, 1.0f, 600.0f, true};
    Replan const pick = ReplanDecision(in);
    Add(checks, "mid-trip: the bot picks up a quest from a giver it passes and goes on",
        pick.verdict == ReplanVerdict::PickUp && pick.reason == "opportunity_giver" && pick.giver &&
            pick.giver->quest == 601,
        std::string(ReplanWord(pick.verdict)) + " " + pick.reason);

    Ranked const better = Fresh({Made(GoalKind::Quest, 31, 200.0f), Made(GoalKind::Quest, 30, 100.0f)});
    in.fresh = &better;
    Replan const breakOff = ReplanDecision(in);
    Add(checks, "mid-trip: the bot breaks off its trip for a clearly better quest",
        breakOff.verdict == ReplanVerdict::Switch && breakOff.reason == "opportunity_better" && breakOff.chosen &&
            breakOff.chosen->target == 31,
        std::string(ReplanWord(breakOff.verdict)) + " " + breakOff.reason);

    Ranked const slightly = Fresh({Made(GoalKind::Quest, 31, 115.0f), Made(GoalKind::Quest, 30, 100.0f)});
    in.fresh = &slightly;
    in.delta.giver.reset();
    in.delta.situation = true;
    Replan const stay = ReplanDecision(in);
    Add(checks, "mid-trip: a slightly better quest does not break the trip",
        stay.verdict == ReplanVerdict::Stay && stay.reason == "current_best", std::string(ReplanWord(stay.verdict)));

    in.delta.situation = false;
    in.fresh = &same;
    in.delta.giver = PassingGiver{901, 602, 3.0f, 50.0f, true};
    Replan const detour = ReplanDecision(in);
    Add(checks, "mid-trip: a giver whose detour costs more than its quest is passed by",
        detour.verdict == ReplanVerdict::Stay, std::string(ReplanWord(detour.verdict)) + " " + detour.reason);

    in.delta.giver = PassingGiver{902, 603, 0.5f, 600.0f, false};
    Replan const refused = ReplanDecision(in);
    Add(checks, "mid-trip: a quest the bot would not take is not picked up", refused.verdict == ReplanVerdict::Stay,
        std::string(ReplanWord(refused.verdict)));

    in.delta.giver.reset();
    Replan const quiet = ReplanDecision(in);
    Add(checks, "replan: no trigger, no re-planning",
        quiet.verdict == ReplanVerdict::Stay && quiet.reason == "no_trigger", quiet.reason);

    // Questing-4 QU35: no clock ranks a goal again, however long it ran (no input says its age); a moment does
    in.fresh = &better;
    in.current.travelling = false;
    Replan const old = ReplanDecision(in);
    Add(checks, "replan: a goal 20 minutes old without a moment is not ranked again (mutant: a re-rank every 3 min)",
        old.verdict == ReplanVerdict::Stay && old.reason == "no_trigger", old.reason);
    in.delta.checkpoint = true;
    Replan const checkpoint = ReplanDecision(in);
    in.delta.checkpoint = false;
    in.delta.stall = true;
    Replan const stall = ReplanDecision(in);
    in.delta.stall = false;
    Add(checks, "replan: a checkpoint or a stall ranks the goal again (mutant: only a crossing or an opportunity)",
        checkpoint.verdict == ReplanVerdict::Switch && checkpoint.reason == "checkpoint" &&
            stall.verdict == ReplanVerdict::Switch && stall.reason == "stall",
        checkpoint.reason + " " + stall.reason);

    in.current.ended = true;
    Replan const ended = ReplanDecision(in);
    Add(checks, "replan: a goal that ended always re-plans",
        ended.verdict == ReplanVerdict::Switch && ended.reason == "goal_ended" && ended.chosen &&
            ended.chosen->target == 31,
        ended.reason);
}

// Questing-4 QU35 (3.6 rule 3): the stall net asks at a full window without progress, once, and again only after
// another; progress or an arrival starts the window anew; it runs only while watched, and a fight delays its ask
inline void StallNetRules(std::vector<Check>& checks)
{
    constexpr std::uint32_t T0 = 1000;
    ProgressMark const still{7, 100, 50};
    StallNet net;
    bool const begins = StepStall(net, true, false, false, T0) == StallStep::Begin;
    net.mark = still;
    bool const early = StepStall(net, true, false, false, T0 + STALL_MS - 1) == StallStep::None;
    bool const full = StepStall(net, true, false, false, T0 + STALL_MS) == StallStep::Judge;
    bool const asks = JudgeStall(net, still, false, false, T0 + STALL_MS);
    bool const once = StepStall(net, true, false, false, T0 + STALL_MS + 1) == StallStep::None &&
                      StepStall(net, true, false, false, T0 + 2 * STALL_MS - 1) == StallStep::None;
    bool const again = StepStall(net, true, false, false, T0 + 2 * STALL_MS) == StallStep::Judge &&
                       JudgeStall(net, still, false, false, T0 + 2 * STALL_MS);
    Add(checks,
        "stall net: a run without progress asks at a full window, once, and again only after another window (mutant: "
        "it asks at every tick past the window)",
        begins && early && full && asks && once && again, "");

    auto const asksAt = [&still](ProgressMark const& now, bool xpCounts, bool gainCounts)
    {
        StallNet judged;
        StepStall(judged, true, false, false, T0);
        judged.mark = still;
        return StepStall(judged, true, false, false, T0 + STALL_MS) == StallStep::Judge &&
               JudgeStall(judged, now, xpCounts, gainCounts, T0 + STALL_MS);
    };
    bool const progress = !asksAt({8, 100, 50}, false, false) && !asksAt({7, 101, 50}, true, false) &&
                          asksAt({7, 101, 50}, false, false) && !asksAt({7, 100, 51}, false, true) &&
                          asksAt({7, 100, 51}, true, false);
    Add(checks,
        "stall net: a changed log or level is progress for every kind, more XP only for a kind judged by it, a gain "
        "only for one judged by it (mutant: XP lifts a quest goal's stall)",
        progress, "");

    StallNet arrived;
    StepStall(arrived, true, false, false, T0);
    RestartStall(arrived);  // an order's arrival, half a window in
    bool const anew = StepStall(arrived, true, false, false, T0 + STALL_MS / 2) == StallStep::Begin &&
                      StepStall(arrived, true, false, false, T0 + STALL_MS) == StallStep::None &&
                      StepStall(arrived, true, false, false, T0 + STALL_MS / 2 + STALL_MS) == StallStep::Judge;
    StallNet held;
    StepStall(held, true, false, false, T0);
    bool const off = StepStall(held, false, false, false, T0 + STALL_MS) == StallStep::None &&  // an interlude, a trip
                     StepStall(held, true, false, false, T0 + STALL_MS + 5) == StallStep::Begin &&
                     StepStall(held, true, false, false, T0 + 2 * STALL_MS) == StallStep::None;
    StallNet fight;
    StepStall(fight, true, false, false, T0);
    bool const delayed = StepStall(fight, true, false, true, T0 + STALL_MS) == StallStep::None &&
                         StepStall(fight, true, false, true, T0 + 3 * STALL_MS) == StallStep::None &&
                         StepStall(fight, true, false, false, T0 + 3 * STALL_MS) == StallStep::Judge;
    // A flight, a trip or a respawn wait inside the run (StallHeld) a whole window long: the window keeps the half
    // it counted before and counts on after it, and judges nothing while held
    constexpr std::uint32_t HALF = STALL_MS / 2;
    StallNet flown;
    StepStall(flown, true, false, false, T0);
    bool const kept = StepStall(flown, true, true, false, T0 + HALF) == StallStep::None &&
                      StepStall(flown, true, true, false, T0 + HALF + STALL_MS) == StallStep::None &&
                      StepStall(flown, true, false, false, T0 + HALF + STALL_MS + 1) == StallStep::None &&
                      StepStall(flown, true, false, false, T0 + 2 * STALL_MS) == StallStep::None &&
                      StepStall(flown, true, false, false, T0 + 2 * STALL_MS + 1) == StallStep::Judge;
    Add(checks,
        "stall net: a flight, a trip or a respawn wait in the run holds the window: its time does not count and the "
        "time before it stays (mutant: a whole window of flight asks)",
        kept, "");
    Add(checks,
        "stall net: an arrival starts the window anew; a run not watched (an interlude, a trip, death) runs none and "
        "starts it anew on resuming; a fight delays the ask (mutant: the window counts through an interlude)",
        anew && off && delayed, "");
}

// Two goals of one kind (QU37: the margin ranks only inside a kind's place)
inline void NoFlapping(std::vector<Check>& checks)
{
    ReplanInput in;
    in.current = {GoalKind::Quest, 40, 100.0f, false, false};
    in.delta.situation = true;
    std::uint32_t switches = 0;
    for (std::uint32_t round = 0; round < 20; ++round)
    {
        bool const odd = round % 2;
        Ranked const fresh =
            Fresh({Made(GoalKind::Quest, 40, odd ? 100.0f : 108.0f), Made(GoalKind::Quest, 41, odd ? 110.0f : 95.0f)});
        in.fresh = &fresh;
        Replan const replan = ReplanDecision(in);
        if (replan.verdict == ReplanVerdict::Switch && replan.chosen)
        {
            ++switches;
            in.current = {replan.chosen->kind, replan.chosen->target, replan.chosen->valuePerMinute, false, false};
        }
    }
    Add(checks, "hysteresis: goals within the margin never flap", !switches,
        std::to_string(switches) + " switches in 20 rounds");

    Ranked const clear = Fresh({Made(GoalKind::Quest, 41, 140.0f), Made(GoalKind::Quest, 40, 100.0f)});
    in.fresh = &clear;
    Replan const first = ReplanDecision(in);
    in.current = {GoalKind::Quest, 41, 140.0f, false, false};
    Ranked const back = Fresh({Made(GoalKind::Quest, 40, 150.0f), Made(GoalKind::Quest, 41, 140.0f)});
    in.fresh = &back;
    Replan const second = ReplanDecision(in);
    Add(checks, "hysteresis: a clear gain switches once and does not switch back",
        first.verdict == ReplanVerdict::Switch && second.verdict == ReplanVerdict::Stay,
        std::string(ReplanWord(first.verdict)) + ", then " + ReplanWord(second.verdict));

    Weights patient;
    patient.patience = 0.8f;
    Weights driven;
    driven.drive = 0.8f;
    in.current = {GoalKind::Quest, 40, 100.0f, false, false};
    Ranked const gain = Fresh({Made(GoalKind::Quest, 41, 130.0f), Made(GoalKind::Quest, 40, 100.0f)});
    in.fresh = &gain;
    in.weights = patient;
    Replan const patientReplan = ReplanDecision(in);
    in.weights = Weights{};
    Replan const neutralReplan = ReplanDecision(in);
    Add(checks, "hysteresis: patience widens the margin, drive narrows it",
        ReplanMargin(patient) > ReplanMargin(Weights{}) && ReplanMargin(Weights{}) > ReplanMargin(driven) &&
            patientReplan.verdict == ReplanVerdict::Stay && neutralReplan.verdict == ReplanVerdict::Switch,
        std::string("patient ") + ReplanWord(patientReplan.verdict) + ", neutral " + ReplanWord(neutralReplan.verdict));

    in.delta.situation = false;
    in.delta.group = true;
    Ranked const group = Fresh({Made(GoalKind::Quest, 42, 120.0f), Made(GoalKind::Quest, 40, 100.0f)});
    in.fresh = &group;
    Replan const joined = ReplanDecision(in);
    Add(checks, "replan: a group doing the same quest lowers the margin",
        joined.verdict == ReplanVerdict::Switch && joined.reason == "opportunity_group", joined.reason);
}

// Questing-4 QU34 (rule 1): a route order under way runs to its own end. A margin switch waits for it, a due option
// too when the order's quests have little work left, a forced one never; a need waits for it too (QU37, Top 2), and
// the order's end is a moment of its own (order_end)
inline void OrderToItsEnd(std::vector<Check>& checks)
{
    auto const said = [](Replan const& replan)
    { return std::string(ReplanWord(replan.verdict)) + " " + replan.reason + (replan.deferred ? " deferred" : ""); };
    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta.situation = true;
    in.orderRuns = true;
    Option route = Made(GoalKind::Quest, 0, 100.0f);
    route.targetType = TargetType::Route;

    // a far route node: the quest goal's own place, better by the margin (QU37)
    Option farRoute = Made(GoalKind::Quest, 41, 300.0f);
    farRoute.targetType = TargetType::Route;
    Ranked const better = Fresh({farRoute, route});
    in.fresh = &better;
    Replan const waits = ReplanDecision(in);
    in.orderRuns = false;
    Replan const free = ReplanDecision(in);
    in.orderRuns = true;
    in.delta.situation = false;
    in.delta.orderEnd = true;
    Replan const atEnd = ReplanDecision(in);
    Add(checks, "order: a clearly better goal waits for the order under way and starts at its end (P1, P3)",
        waits.verdict == ReplanVerdict::Stay && waits.deferred && waits.reason == "order_first" &&
            free.verdict == ReplanVerdict::Switch && !free.deferred && atEnd.verdict == ReplanVerdict::Switch &&
            atEnd.reason == "order_end" && atEnd.chosen && atEnd.chosen->target == 41,
        said(waits) + ", " + said(free) + ", " + said(atEnd));

    Option errand = Made(GoalKind::Errand, 7, 50.0f, 5.0f);
    errand.level = NeedLevel::Pressing;
    errand.reason = "repair_due";
    Ranked const due = Fresh({errand, route});
    in.fresh = &due;
    in.delta.orderEnd = false;
    in.delta.situation = true;
    Replan const breaks = ReplanDecision(in);
    in.finishFirst = true;
    Replan const finish = ReplanDecision(in);
    in.delta.situation = false;
    in.delta.orderEnd = true;
    Replan const follows = ReplanDecision(in);
    Add(checks,
        "order: a pressing errand breaks an order with much work left, waits for one with little (finish_first) and "
        "starts at its end",
        breaks.verdict == ReplanVerdict::Switch && !breaks.deferred && breaks.chosen && breaks.chosen->target == 7 &&
            finish.verdict == ReplanVerdict::Stay && finish.deferred && finish.reason == "finish_first" &&
            follows.verdict == ReplanVerdict::Switch && follows.chosen && follows.chosen->target == 7,
        said(breaks) + ", " + said(finish) + ", " + said(follows));

    Option sick = Made(GoalKind::SickWait, 8, 10.0f, 5.0f);
    sick.forced = true;
    Ranked const forced = Fresh({sick, route});
    in.fresh = &forced;
    in.delta.orderEnd = false;
    in.delta.situation = true;
    Replan const rest = ReplanDecision(in);
    Ranked const stop = Fresh({Made(GoalKind::Errand, 9, 500.0f, 5.0f), route});
    in.fresh = &stop;
    Replan const pick = ReplanDecision(in);
    Add(checks, "order: a forced option breaks any order; a need worth more waits for it (order_first)",
        rest.verdict == ReplanVerdict::Switch && rest.chosen && rest.chosen->target == 8 &&
            pick.verdict == ReplanVerdict::Stay && pick.deferred && pick.reason == "order_first",
        said(rest) + ", " + said(pick));

    // NQL4a (planner-interludes bag-H): a bag worth its price is no pressing need; it waits for the quest order under
    // way and is picked up as an interlude at the order's end (Brill's first order ran 300 s after the merge)
    Option bag = Made(GoalKind::BuyBag, 4498, 500.0f, 2.0f);
    bag.reason = "bag_worth_price";
    Ranked const bagFirst = Fresh({bag, route});
    in.fresh = &bagFirst;
    Replan const bagWaits = ReplanDecision(in);
    in.delta.situation = false;
    in.delta.orderEnd = true;
    Replan const bagAtEnd = ReplanDecision(in);
    in.delta.orderEnd = false;
    in.delta.situation = true;
    Add(checks, "order: a bag worth its price waits for the order under way (order_first), picked up at its end",
        bagWaits.verdict == ReplanVerdict::Stay && bagWaits.deferred && bagWaits.reason == "order_first" &&
            bagAtEnd.verdict == ReplanVerdict::PickUp && bagAtEnd.chosen && bagAtEnd.chosen->target == 4498,
        said(bagWaits) + ", " + said(bagAtEnd));

    // NQ29: a bind is forced but no need: it waits for an order with little work left, breaks one with much left
    Option bind = Made(GoalKind::Hearth, 6740, 1.0f, 2.0f);
    bind.forced = true;
    bind.reason = "home";
    Ranked const binds = Fresh({bind, route});
    in.fresh = &binds;
    in.finishFirst = true;
    Replan const bindWaits = ReplanDecision(in);
    in.finishFirst = false;
    Replan const bindBreaks = ReplanDecision(in);
    Add(checks,
        "order (NQ29): a bind waits for an order with little work left (finish_first) and breaks one with much left",
        bindWaits.verdict == ReplanVerdict::Stay && bindWaits.deferred && bindWaits.reason == "finish_first" &&
            bindBreaks.verdict == ReplanVerdict::Switch && bindBreaks.chosen &&
            bindBreaks.chosen->kind == GoalKind::Hearth,
        said(bindWaits) + ", " + said(bindBreaks));
}

// NQ29 (NQ.17; plan 3.7 rules 1-2): one field order during which the bags go from 70 to 85 to 100 %. The trigger's
// edge (WorldTravel::LevelRose over BagsLevelOf, as the planner trigger reads the bags) asks once at the wanted share,
// where a vendor 420 yd away makes no option and the order goes on, and once when full, where the order is kept with
// 1 of 8 credits left (finish_first) and ended with 6 of 8 left; no other ask. The need passed over is taken at the
// order's end and at a checkpoint; after the bags fall, the next rise speaks again. A blocking need never waits for
// the order, and a vendor at hand is offered from wanted on, not below it
inline void NeedLevelsCrossings(std::vector<Check>& checks)
{
    constexpr std::uint32_t FIELD_QUEST = 33;
    Snapshot bot = Bot(10, FLUSH);
    bot.bagSlots = 20;
    Weights const weights = FromTraits(bot);
    Situation field = Base();
    RoutePlan const route = NearRoute(bot, field, 1500.0f, 200.0f, 20.0f);
    field.route = &route;
    field.bags.sellableSlots = 10;
    field.bags.vendor = {77, 1.0f, true};
    QuestOrder order;
    order.expected = {{FIELD_QUEST, 0, 8}};
    // the plan's switch as the service asks it, the order's quest at `creditsLeft` of its 8 credits
    auto const decide = [&order](Ranked const& fresh, Delta const& delta, float creditsLeft)
    {
        ReplanInput in;
        in.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
        in.fresh = &fresh;
        in.delta = delta;
        in.orderRuns = true;
        in.finishFirst = GoalApply::FinishesFirst(order, [creditsLeft](std::uint32_t) { return creditsLeft / 8.0f; });
        return ReplanDecision(in);
    };
    Delta situation;
    situation.situation = true;
    Delta orderEnd;
    orderEnd.orderEnd = true;
    Delta checkpoint;
    checkpoint.checkpoint = true;
    auto const takes = [](Replan const& replan, NeedLevel level)
    {
        return replan.verdict != ReplanVerdict::Stay && replan.chosen && replan.chosen->kind == GoalKind::Errand &&
               replan.chosen->level == level;
    };

    // the trigger's looks over the walk, each a bag count; an ask is a rise of the level
    std::uint8_t spoken = 0;
    std::string asks;
    Snapshot shopper = bot;
    auto const look = [&](std::uint32_t free)
    {
        shopper.bagFree = free;
        if (!WorldTravel::LevelRose(spoken, BagsLevelOf(shopper, weights)))
            return;
        asks += (asks.empty() ? "" : " ") + std::to_string(BagsUsedPercent(shopper));
    };
    look(6);  // 70 %
    look(5);  // 75 %
    look(3);  // 85 %: wanted
    Ranked const wanted = Rank(shopper, field);
    Replan const passed = decide(wanted, situation, 6.0f);
    Replan const wantedAtCheckpoint = decide(wanted, checkpoint, 6.0f);
    look(2);  // 90 %
    look(1);  // 95 %
    look(0);  // 100 %: pressing
    Ranked const full = Rank(shopper, field);
    Replan const kept = decide(full, situation, 1.0f);
    Replan const ended = decide(full, situation, 6.0f);
    look(0);
    look(0);
    Replan const atEnd = decide(full, orderEnd, 1.0f);
    Replan const atCheckpoint = decide(full, checkpoint, 1.0f);
    look(8);  // 60 %: sold, silent
    look(3);  // 85 %: speaks again
    Add(checks, "need levels (NQ29): over the bags 70, 75, 85, 90, 95, 100, 100, 100, 60, 85 % the asks are 85 100 85",
        asks == "85 100 85", asks);
    auto const said = [](Replan const& replan)
    { return std::string(ReplanWord(replan.verdict)) + " " + replan.reason + (replan.deferred ? " deferred" : ""); };
    Add(checks,
        "need levels (NQ29): wanted bags and a far vendor make no option, keep the order and win no checkpoint; full "
        "bags keep an order with 1 of 8 credits left (finish_first), end one with 6 of 8 left, and the need passed "
        "over is taken at the order's end and at a checkpoint",
        !Has(wanted, GoalKind::Errand) && passed.verdict == ReplanVerdict::Stay && passed.reason != "finish_first" &&
            !takes(wantedAtCheckpoint, NeedLevel::Wanted) && kept.verdict == ReplanVerdict::Stay && kept.deferred &&
            kept.reason == "finish_first" && takes(ended, NeedLevel::Pressing) && takes(atEnd, NeedLevel::Pressing) &&
            takes(atCheckpoint, NeedLevel::Pressing),
        Summary(wanted) + " | " + said(passed) + ", " + said(wantedAtCheckpoint) + " | " + Summary(full) + " | " +
            said(kept) + ", " + said(ended) + ", " + said(atEnd) + ", " + said(atCheckpoint));

    // a broken piece blocks: the order ends whatever is left; a vendor at hand sells from wanted on
    Snapshot worn = bot;
    worn.bagFree = 6;
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Situation repairs = field;
    repairs.bags.repairer = {78, 1.0f, true};
    Ranked const broken = Rank(worn, repairs);
    Replan const blocking = decide(broken, situation, 1.0f);
    Situation hand = field;
    hand.bags.vendor.walkMinutes = WorldTravel::WalkMinutes(20.0f, bot.runSpeed);
    Snapshot at85 = bot;
    at85.bagFree = 3;
    Snapshot at75 = bot;
    at75.bagFree = 5;
    Ranked const handWanted = Rank(at85, hand);
    Ranked const handBelow = Rank(at75, hand);
    Option const* const sale = Find(handWanted, GoalKind::Errand, 77);
    Add(checks,
        "need levels (NQ29): a broken piece ends an order with 1 of 8 credits left; a vendor at hand is offered at "
        "85 % (wanted), not at 75 %",
        takes(blocking, NeedLevel::Blocking) && sale && sale->level == NeedLevel::Wanted &&
            !Has(handBelow, GoalKind::Errand),
        Summary(broken) + " | " + said(blocking) + " | " + Summary(handWanted) + " | " + Summary(handBelow));
}

// NQ32 (NQ.18, NQ.17): a wanted need whose service stands at hand (Situation::wantedServices within STOP_JOIN_YARDS)
// is an errand at the level wanted, picked up at an order's end with the goal going on; 50 yd away it is no option; an
// order under way is never ended by it. The plan's errand at hand is the replan's own moment (Delta::needAtHand): with
// no order running it is picked up as opportunity_at_hand, and without it nothing triggers (the delta is live, kept)
inline void WantedAtStop(std::vector<Check>& checks)
{
    constexpr std::uint32_t FIELD_QUEST = 33;
    constexpr std::uint32_t REPAIRER = 91;
    constexpr std::uint32_t GROCER = 92;
    constexpr std::uint32_t TRAINER = 93;
    Snapshot worn = Bot(10, FLUSH);
    worn.bagSlots = 20;
    worn.bagFree = 10;  // 50 %: the bags want nothing
    worn.durabilityPercent = 60;
    worn.lowestDurabilityPercent = 45;  // wanted (below 50 %), not pressing
    worn.repairCheapest = 40;
    worn.repairCost = 60;
    Situation field = Base();
    RoutePlan const route = NearRoute(worn, field, 1500.0f, 200.0f, 20.0f);
    field.route = &route;
    auto const at = [&worn](float yards, WorldTravel::ErrandKind kind, std::uint32_t entry)
    {
        return WorldTravel::WantedService{
            kind, {worn.position.map, worn.position.x + yards, worn.position.y, worn.position.z}, entry};
    };
    Situation beside = field;  // not `near`/`far`: the Windows headers define both away
    beside.wantedServices = {at(20.0f, WorldTravel::ErrandKind::Repair, REPAIRER)};
    Situation offHand = field;
    offHand.wantedServices = {at(50.0f, WorldTravel::ErrandKind::Repair, REPAIRER)};
    Ranked const atHand = Rank(worn, beside);
    Ranked const away = Rank(worn, offHand);
    Option const* const repair = Find(atHand, GoalKind::Errand, REPAIRER);

    QuestOrder order;
    order.expected = {{FIELD_QUEST, 0, 8}};
    auto const decide = [&order](Ranked const& fresh, Delta const& delta, bool orderRuns)
    {
        ReplanInput in;
        in.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
        in.fresh = &fresh;
        in.delta = delta;
        in.orderRuns = orderRuns;
        in.finishFirst = GoalApply::FinishesFirst(order, [](std::uint32_t) { return 1.0f; });
        return ReplanDecision(in);
    };
    Delta orderEnd;
    orderEnd.orderEnd = true;
    Delta situation;
    situation.situation = true;
    Delta hand;
    hand.needAtHand = repair && NeedAtHand(*repair, worn.runSpeed);
    Replan const ended = decide(atHand, orderEnd, true);
    Replan const underWay = decide(atHand, situation, true);
    Replan const handUnderWay = decide(atHand, hand, true);
    Replan const handFree = decide(atHand, hand, false);
    Replan const none = decide(atHand, Delta{}, false);
    auto const said = [](Replan const& replan)
    {
        return std::string(ReplanWord(replan.verdict)) + " " + replan.reason + (replan.deferred ? " deferred" : "") +
               (replan.chosen ? " " + replan.chosen->reason : "");
    };
    auto const pickedUp = [](Replan const& replan)
    {
        return replan.verdict == ReplanVerdict::PickUp && replan.chosen && replan.chosen->kind == GoalKind::Errand &&
               replan.chosen->level == NeedLevel::Wanted && replan.chosen->reason == "repair";
    };
    Add(checks,
        "wanted at a stop (NQ32): a wanted repair with the repairer 20 yd away is a wanted errand, picked up at an "
        "order's end; 50 yd away no errand; an order under way is not ended by it (a situation or the moment of the "
        "need at hand); with no order running the need at hand is picked up (opportunity_at_hand), with no moment "
        "nothing triggers",
        repair && repair->level == NeedLevel::Wanted && repair->reason == "repair" && hand.needAtHand &&
            !Has(away, GoalKind::Errand) && pickedUp(ended) && ended.reason == "order_end" &&
            underWay.verdict == ReplanVerdict::Stay && handUnderWay.verdict == ReplanVerdict::Stay &&
            pickedUp(handFree) && handFree.reason == "opportunity_at_hand" && none.verdict == ReplanVerdict::Stay &&
            none.reason == "no_trigger",
        Summary(atHand) + " | " + Summary(away) + " | " + said(ended) + ", " + said(underWay) + ", " +
            said(handUnderWay) + ", " + said(handFree) + ", " + said(none));

    // the stock and the training at hand: each its own word; not wanted, no errand
    Snapshot whole = worn;
    whole.lowestDurabilityPercent = 90;
    whole.durabilityPercent = 95;
    Situation shop = field;
    shop.wantedServices = {at(15.0f, WorldTravel::ErrandKind::Shop, GROCER),
                           at(25.0f, WorldTravel::ErrandKind::Train, TRAINER)};
    Ranked const notWanted = Rank(whole, shop);
    shop.stockWanted = StockBit(UpkeepStock::Food);
    Ranked const stock = Rank(whole, shop);
    shop.stockWanted = 0;
    shop.trainingWanted = true;
    Ranked const training = Rank(whole, shop);
    Option const* const grocer = Find(stock, GoalKind::Errand, GROCER);
    Option const* const trainer = Find(training, GoalKind::Errand, TRAINER);
    Add(checks,
        "wanted at a stop (NQ32): wanted stock with its vendor at hand is the errand stock, wanted training with a "
        "trainer at hand the errand training to that trainer; neither wanted, no errand",
        !Has(notWanted, GoalKind::Errand) && grocer && grocer->level == NeedLevel::Wanted &&
            grocer->reason == "stock" && trainer && trainer->level == NeedLevel::Wanted &&
            trainer->reason == "training" && trainer->trainerEntry == TRAINER,
        Summary(notWanted) + " | " + Summary(stock) + " | " + Summary(training));
    // planner-5 PY14: a due recipe's kind is Tool; the vendor at hand is a stop only if it sells the recipe itself
    Situation recipe = field;
    recipe.wantedServices = {at(15.0f, WorldTravel::ErrandKind::Shop, GROCER)};
    recipe.servicePlaces = recipe.wantedServices;
    recipe.stockWanted = StockBit(UpkeepStock::Tool);
    Situation other = recipe;
    NeedBridge::DropUncoveredShops(other, {});
    NeedBridge::DropUncoveredShops(recipe, {{GROCER, StockBit(UpkeepStock::Tool)}});
    Ranked const noRecipe = Rank(whole, other);
    Ranked const sells = Rank(whole, recipe);
    Option const* const seller = Find(sells, GoalKind::Errand, GROCER);
    Add(checks,
        "a due recipe (PY14): a vendor at hand with another tool is no errand; one with the recipe is the errand stock",
        !Has(noRecipe, GoalKind::Errand) && seller && seller->reason == "stock",
        Summary(noRecipe) + " | " + Summary(sells));
}

// The next-zone world (WT20-b): quest camps east of the bot's Goldshire spot, each with two quests and a services hub
// around it. Every zone lies on the bot's map except Darkshore, at the bot's own coordinates on Kalimdor
struct ZoneCamp
{
    char const* name;
    std::uint32_t map;
    float east;  // yards east of the bot
    std::uint32_t zone;
    std::int32_t questLevel;
    std::uint32_t minLevel;
    std::uint32_t raceMask;
};

constexpr ZoneCamp NEXT_ZONE_CAMPS[] = {
    {"home", EASTERN, 0.0f, ELWYNN, 10, 1, 0},       {"X", EASTERN, 600.0f, WETLANDS, 17, 10, 0},
    {"W1", EASTERN, 1000.0f, WESTFALL, 12, 8, 0},    {"E", EASTERN, 1200.0f, SILVERPINE, 14, 10, 0},
    {"R", EASTERN, 1500.0f, REDRIDGE, 16, 12, 0},    {"L", EASTERN, 2000.0f, LOCH_MODAN, 14, 10, 0},
    {"W2", EASTERN, 2200.0f, WESTFALL, 12, 8, 0},    {"S1", EASTERN, 2500.0f, STONETALON, 16, 12, HORDE_RACES},
    {"S2", EASTERN, 3000.0f, STONETALON, 16, 12, 0}, {"A", EASTERN, 5000.0f, ASHENVALE, 17, 12, 0},
    {"K", KALIMDOR, 0.0f, DARKSHORE, 14, 10, 0}};
constexpr std::size_t HOME_CAMP = 0;
constexpr std::size_t W1_CAMP = 2;
constexpr std::size_t R_CAMP = 4;
constexpr std::size_t L_CAMP = 5;
constexpr std::size_t W2_CAMP = 6;
constexpr std::size_t S2_CAMP = 8;

struct NextZoneWorld
{
    QuestIndex quests;
    PlannerIndexes indexes;
    std::vector<std::uint32_t> hubs;  // per NEXT_ZONE_CAMPS entry
};

inline NextZoneWorld NextZones()
{
    GatherInput services;
    services.zones = {
        {ELWYNN, 1, 10, ZoneSide::Alliance, EASTERN},       {WETLANDS, 20, 30, ZoneSide::Alliance, EASTERN},
        {WESTFALL, 10, 20, ZoneSide::Alliance, EASTERN},    {SILVERPINE, 10, 20, ZoneSide::Horde, EASTERN},
        {REDRIDGE, 15, 25, ZoneSide::Alliance, EASTERN},    {LOCH_MODAN, 10, 20, ZoneSide::Alliance, EASTERN},
        {STONETALON, 15, 27, ZoneSide::Contested, EASTERN}, {ASHENVALE, 15, 30, ZoneSide::Contested, EASTERN},
        {DARKSHORE, 10, 20, ZoneSide::Alliance, KALIMDOR}};
    QuestGather gather;
    std::uint32_t entry = NEXT_ZONE_ENTRIES;
    std::uint32_t questId = NEXT_ZONE_QUESTS;
    for (ZoneCamp const& camp : NEXT_ZONE_CAMPS)
    {
        float const x = BOT_X + camp.east;
        for (float const dx : {-10.0f, 10.0f})
            for (float const dy : {-10.0f, 10.0f})
                services.spawns.push_back(
                    {camp.map, x + dx, BOT_Y + dy, 0.0f, ++entry, NpcFlag::VENDOR, 0, camp.zone, camp.zone, 0, false});
        std::uint32_t const giver = ++entry;
        gather.places.push_back({camp.map, x, BOT_Y + 5.0f, 0.0f, giver, false, camp.zone, camp.zone, NO_CAMP});
        for (float const north : {0.0f, 60.0f})
        {
            QuestRecord quest;
            quest.id = ++questId;
            quest.level = camp.questLevel;
            quest.minLevel = camp.minLevel;
            quest.raceMask = camp.raceMask;
            quest.xpBase = 400;
            std::uint32_t const target = ++entry;
            quest.objectives.push_back({ObjectiveKind::Kill, target, 6u, 0, {}});
            for (float const offset : {-8.0f, 0.0f, 8.0f})
                gather.targets.push_back({target, false, camp.map, x + 60.0f + offset, BOT_Y + north + offset, 0.0f});
            gather.relations.push_back({quest.id, giver, false, false});
            gather.relations.push_back({quest.id, giver, false, true});
            gather.quests.push_back(std::move(quest));
        }
    }
    NextZoneWorld world{QuestIndex::Build(std::move(gather)), PlannerIndexes::Build(std::move(services)), {}};
    for (ZoneCamp const& camp : NEXT_ZONE_CAMPS)
    {
        std::vector<Nearby> const hub = world.indexes.NearestHubs(camp.map, BOT_X + camp.east, BOT_Y, 0.0f, 1);
        world.hubs.push_back(hub.empty() ? NO_HUB : hub.front().index);
    }
    return world;
}

// NQ1: a quest index for the home rating: each quest's ender and its kill objective's area at one place
struct RatedQuest
{
    std::uint32_t id{0};
    Place at;
    bool complete{false};
};

inline QuestIndex RatingIndex(std::vector<RatedQuest> const& quests)
{
    QuestIndex index;
    for (RatedQuest const& rated : quests)
    {
        QuestPlace ender;
        ender.mapId = rated.at.map;
        ender.x = rated.at.x;
        ender.y = rated.at.y;
        ender.z = rated.at.z;
        ender.entry = 90000 + rated.id;
        index.places.push_back(ender);
        QuestRecord quest;
        quest.id = rated.id;
        quest.level = 10;
        quest.minLevel = 1;
        quest.xpBase = 400;
        quest.enders = {static_cast<std::uint32_t>(index.places.size() - 1)};
        QuestObjective objective{ObjectiveKind::Kill, 80000 + rated.id, 5u, 0, {}};
        AreaPoint area;
        area.mapId = rated.at.map;
        area.x = rated.at.x;
        area.y = rated.at.y;
        area.z = rated.at.z;
        area.radius = 20.0f;
        area.points = 3;
        objective.areas.push_back(area);
        quest.objectives.push_back(std::move(objective));
        index.quests.push_back(std::move(quest));
    }
    std::sort(index.quests.begin(), index.quests.end(),
              [](QuestRecord const& a, QuestRecord const& b) { return a.id < b.id; });
    return index;
}

inline std::vector<QuestSlot> RatingLog(std::vector<RatedQuest> const& quests)
{
    std::vector<QuestSlot> log;
    for (RatedQuest const& rated : quests)
    {
        QuestSlot slot;
        slot.quest = rated.id;
        slot.state = rated.complete ? QuestPlan::SLOT_COMPLETE : 0;
        log.push_back(slot);
    }
    return log;
}

// NQ1: the bot in a town after its business there, as the map thread's FillInnSeen lists it: the town's inns rated
// against its home (the job's RateInns), ranked
inline Ranked VisitTown(QuestIndex const& index, std::vector<QuestSlot> const& log, std::vector<InnSeen> const& town,
                        Place const& home, bool homeCapital)
{
    Snapshot bot = Bot(10, FLUSH);
    Place const& at = town.front().place;
    bot.position = {at.map, at.x + 5.0f, at.y, at.z};
    bot.hearth = home;
    bot.quests = log;
    Situation situation = Base();
    situation.inns = InnInputs(town, home, {});
    situation.homeInn = home;
    situation.homeCapital = homeCapital;
    RateInns(index, bot, situation);
    return Rank(bot, situation);
}

// PX13 (PX.8): a lone bot's elite quest: the planner's route filter and home rating list it exactly when the
// executor's needs do, by one strength at full health, so a wounded recount drops no order
inline void LoneElite(std::vector<Check>& checks)
{
    constexpr std::uint8_t LEVEL = 14;
    Place const at{EASTERN, -9700.0f, 120.0f, 0.0f};
    std::vector<RatedQuest> const one = {{176, at}};
    QuestIndex index = RatingIndex(one);
    index.quests[0].flags = QuestFlag::ELITE;
    index.quests[0].foeLevel = 11;
    index.quests[0].foeRank = static_cast<std::uint8_t>(AwarenessRules::Rank::Elite);
    std::vector<QuestSlot> const log = RatingLog(one);
    Situation const situation = Base();
    std::string seen;
    bool same = true;
    int worked = 0;
    for (std::uint32_t const worth : {125u, 200u, 400u})
    {
        QuestFields::Pricing executor;
        executor.level = LEVEL;
        executor.party = EliteQuest::LoneParty(worth, LEVEL);
        for (std::uint8_t const health : {std::uint8_t{100}, std::uint8_t{30}})
        {
            Snapshot bot = Bot(LEVEL, FLUSH);
            bot.worthHundredths = worth;
            bot.healthPct = health;
            bot.quests = log;
            bool const needs = !QuestFields::Needs(index, log, bot.team, executor, bot.groupSize).empty();
            bool const route = RouteWorks(bot, index, situation, log[0]);
            bool const home = HomeRating(index, bot, {}, at, false) == 1;
            same = same && route == needs && home == needs;
            worked += needs && health == 100 ? 1 : 0;
            seen += std::to_string(worth) + "@" + std::to_string(health) + ":" + std::to_string(needs) +
                    std::to_string(route) + std::to_string(home) + " ";
        }
    }
    Add(checks, "lone elite (PX13): planner, home rating and executor agree at three strengths, wounded too",
        same && worked > 0 && worked < 3, seen);
}

inline void RestAndHearth(std::vector<Check>& checks)
{
    for (int const caution : {STRONG_TRAIT, -STRONG_TRAIT})
    {
        Snapshot bot = Bot(10, FLUSH);
        bot.traits = Traits({{TraitRules::Trait::Caution, caution}});
        Situation situation = Base();
        RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
        situation.route = &nearRoute;
        Ranked const ranked = Rank(bot, situation);
        Add(checks,
            caution > 0 ? "rest: a careful bot that rested at 55% health keeps its route; no goal is a rest (NQ31)"
                        : "rest: a daring bot keeps its route; no goal is a rest",
            Top(ranked) && IsRoute(*Top(ranked)) && !Has(ranked, GoalKind::SickWait), Summary(ranked));
    }

    // Needs-and-errands-4 NQ1 (NQ.1, plan 3.2): a bind is a side task of a town visit. Town A (two inns 80 yd apart),
    // town B 1460 yd east of it, a home on another map; quests call the bot back near A or near B
    Place const farHome{1, 9950.0f, 2280.0f, 0.0f};  // Darnassus: another map
    InnSeen const innA{295, {EASTERN, -9460.0f, 20.0f, 0.0f}, 60.0f, true, 12};
    InnSeen const innA2{6740, {EASTERN, -9390.0f, 60.0f, 0.0f}, 75.0f, true, 12};
    InnSeen const innB{5111, {EASTERN, -8000.0f, 20.0f, 0.0f}, 60.0f, true, 40};
    auto const nearA = [](std::uint32_t id, float west)
    { return RatedQuest{id, {EASTERN, -9700.0f - west, 120.0f, 0.0f}, id % 2 == 0}; };
    auto const nearB = [](std::uint32_t id, float east)
    { return RatedQuest{id, {EASTERN, -7700.0f + east, 120.0f, 0.0f}, id % 2 == 0}; };
    auto const visitA = [&](std::vector<RatedQuest> const& quests, Place const& home, InnSeen const& inn)
    { return VisitTown(RatingIndex(quests), RatingLog(quests), {inn}, home, false); };
    auto const rated = [](Ranked const& ranked, std::uint16_t inn, std::uint16_t home)
    {
        Option const* option = Find(ranked, GoalKind::Hearth, ranked.options.empty() ? 0 : ranked.options[0].target);
        return option && option->forced && option->innRating == inn && option->homeRating == home;
    };
    std::vector<RatedQuest> const threeA = {nearA(1, 0.0f), nearA(2, 200.0f), nearA(3, 400.0f)};
    std::vector<RatedQuest> const twoA = {nearA(1, 0.0f), nearA(2, 200.0f)};
    Ranked const three = visitA(threeA, farHome, innA);
    Add(checks, "hearth (NQ1): 3 quests here and 0 at home: bind",
        TopIs(three, GoalKind::Hearth, 295, "home") && rated(three, 3, 0), Summary(three));
    Ranked const two = visitA(twoA, farHome, innA);
    Add(checks, "hearth (NQ1): 2 quests here: none", !Has(two, GoalKind::Hearth), Summary(two));
    InnSeen capitalInn = innA;
    capitalInn.capital = true;
    capitalInn.fits = false;  // a capital has no level bracket
    Ranked const capital = visitA({}, farHome, capitalInn);
    Add(checks, "hearth (NQ1): a capital with none: bind (its zone's level is not asked)",
        TopIs(capital, GoalKind::Hearth, 295, "capital") && rated(capital, 3, 0), Summary(capital));
    std::vector<RatedQuest> homeFour = threeA;
    for (std::uint32_t id = 11; id <= 14; ++id)
        homeFour.push_back(nearB(id, 30.0f * id));
    auto const homeOf = [&innB](std::vector<RatedQuest> const& quests)
    {
        Snapshot bot = Bot(10, FLUSH);
        bot.quests = RatingLog(quests);
        return HomeRating(RatingIndex(quests), bot, {}, innB.place, false);
    };
    Ranked const better = visitA(homeFour, innB.place, innA);
    Add(checks, "hearth (NQ1): home rated 4, this town 3: none",
        homeOf(homeFour) == 4 && !Has(better, GoalKind::Hearth), Summary(better));
    std::vector<RatedQuest> homeThree(homeFour.begin(), homeFour.end() - 1);
    Ranked const equal = visitA(homeThree, innB.place, innA);
    Add(checks, "hearth (NQ1): equal: none", homeOf(homeThree) == 3 && !Has(equal, GoalKind::Hearth), Summary(equal));
    std::vector<RatedQuest> homeTwo(homeFour.begin(), homeFour.end() - 2);
    Ranked const worse = visitA(homeTwo, innB.place, innA);
    Add(checks, "hearth (NQ1): home rated 2, this town 3: bind",
        homeOf(homeTwo) == 2 && TopIs(worse, GoalKind::Hearth, 295, "home") && rated(worse, 3, 2), Summary(worse));
    Ranked const close = visitA(threeA, {EASTERN, -9460.0f + 900.0f, 20.0f, 0.0f}, innA);
    Add(checks, "hearth (NQ1): home 900 yd away: none", !Has(close, GoalKind::Hearth), Summary(close));

    // A town passed without business lists no inn (Planner FillInnSeen asks BusinessHere); business there lists them,
    // the first business of a visit asks the plan once, a town left forgets it, business outside a town marks none
    std::uint32_t mark = NO_HUB;
    bool const passed = !BusinessHere(mark, 7);
    Snapshot passer = Bot(10, FLUSH);
    passer.hearth = farHome;
    passer.quests = RatingLog(threeA);
    Situation untold = Base();
    if (BusinessHere(mark, 7))
        untold.inns = InnInputs({innA}, farHome, {});
    Ranked const passing = Rank(passer, untold);
    bool const begins = BusinessBegins(mark, 7) && !BusinessBegins(mark, 7) && BusinessHere(mark, 7);
    bool const leaves = !BusinessHere(mark, 8) && mark == NO_HUB && !BusinessHere(mark, 7);
    bool const field = !BusinessBegins(mark, NO_HUB) && !BusinessHere(mark, NO_HUB);
    Add(checks, "hearth (NQ1): a town passed without business: none; business there begins once, leaving forgets it",
        passed && !Has(passing, GoalKind::Hearth) && begins && leaves && field, Summary(passing));

    // The rating: a quest counts once (an open quest with two objective areas near), a given-up quest and one whose
    // area or hand-in is beyond 1000 yd or on another map count none; a complete quest counts by its hand-in
    std::vector<RatedQuest> mixed = {nearA(1, 0.0f),
                                     nearA(2, 0.0f),
                                     {3, {EASTERN, -9460.0f - 1010.0f, 20.0f, 0.0f}},
                                     {4, {1, -9460.0f, 20.0f, 0.0f}},
                                     nearA(5, 300.0f)};
    QuestIndex twice = RatingIndex(mixed);
    QuestObjective second = twice.quests[0].objectives[0];
    second.target += 1;
    twice.quests[0].objectives.push_back(second);
    Snapshot rater = Bot(10, FLUSH);
    rater.quests = RatingLog(mixed);
    std::vector<std::uint32_t> const givenUp = {5};
    std::uint32_t counted = 0;
    std::uint32_t const plain = HomeRating(twice, rater, {}, innA.place, false, &counted);
    std::uint32_t const withoutGivenUp = HomeRating(twice, rater, givenUp, innA.place, false);
    std::uint32_t const floor = HomeRating(twice, rater, givenUp, innA.place, true, &counted);
    Add(checks,
        "hearth (NQ1): a quest counts once; a given-up one, one past 1000 yd and one on another map none; a capital "
        "floors at 3",
        plain == 3 && withoutGivenUp == 2 && floor == HOME_RATING_MIN && counted == 2,
        std::to_string(plain) + " " + std::to_string(withoutGivenUp) + " " + std::to_string(floor));

    // Two inns in town: the better rated, then the nearer; a refused one stays out
    Snapshot farBound = Bot(10, FLUSH);
    farBound.hearth = farHome;
    farBound.quests = RatingLog(threeA);
    QuestIndex const indexA = RatingIndex(threeA);
    std::vector<InnSeen> const seen = {innA, innA2};
    auto const inTown =
        [&](std::vector<InnSeen> const& inns, std::vector<FailedAttempts::Entry> const& refused, Snapshot const& bot)
    {
        Situation out = Base();
        out.inns = InnInputs(inns, bot.hearth, refused);
        out.homeInn = bot.hearth;
        RateInns(indexA, bot, out);
        return Rank(bot, out);
    };
    // The record of failed attempts' live not_bound place of an inn spot (its expiry: failed-attempts-selftest)
    auto const notBoundAt = [](WorldTravel::SightPoint const& spot)
    {
        FailedAttempts::Record record;
        FailedAttempts::Failure failure;
        failure.goal = spot;
        FailedAttempts::NoteFailure(record, "abort:not_bound", failure, 900, 600000);
        return FailedAttempts::LiveEntries(record, 1000);
    };
    Ranked const seenFar = inTown(seen, {}, farBound);
    Add(checks, "hearth (NQ1): of two inns rated alike the nearer ranks, its innkeeper the target",
        TopIs(seenFar, GoalKind::Hearth, 295, "home"), Summary(seenFar));
    Snapshot stoneless = farBound;
    stoneless.hasHearthstone = false;
    Ranked const noStone = inTown(seen, {}, stoneless);
    Add(checks, "hearth (NQ1): no hearthstone, no bind", !Has(noStone, GoalKind::Hearth), Summary(noStone));
    Snapshot nearBound = Bot(10, FLUSH);
    nearBound.quests = farBound.quests;
    Ranked const nearBind = inTown(seen, {}, nearBound);
    Add(checks, "hearth (NQ1): a bind in this town, no bind", !Has(nearBind, GoalKind::Hearth), Summary(nearBind));
    std::vector<FailedAttempts::Entry> const avoided = notBoundAt({EASTERN, -9461.0f, 21.0f, 0.0f});
    Ranked const skipped = inTown(seen, avoided, farBound);
    Add(checks, "hearth (NQ1): a spot whose bind found no innkeeper lately is skipped, the next inn ranks",
        TopIs(skipped, GoalKind::Hearth, 6740, "home"), Summary(skipped));

    // The errand goes first: no bind is made beside a due errand, and a due bind waits for a running interlude
    Snapshot worn = farBound;
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Situation repairs = Base();
    repairs.bags.repairer = {78, 1.0f, true};
    repairs.inns = InnInputs(seen, farHome, {});
    RateInns(indexA, worn, repairs);
    Ranked const wornRanked = Rank(worn, repairs);
    bool const errandDue = !wornRanked.options.empty() && wornRanked.options[0].kind == GoalKind::Errand &&
                           wornRanked.options[0].level >= NeedLevel::Pressing;
    ReplanInput onRoute;
    onRoute.current = {GoalKind::Quest, 0, 1.0f, false, false, TargetType::Route};
    onRoute.fresh = &seenFar;
    onRoute.delta.situation = true;
    Replan const breaksIn = ReplanDecision(onRoute);
    ReplanInput onErrand = onRoute;
    onErrand.current = {GoalKind::Errand, 78, 1.0f, false, false, TargetType::Default};
    Replan const waits = ReplanDecision(onErrand);
    Add(checks,
        "hearth (NQ1): no bind beside a due errand; a due bind breaks into the route but waits for a running errand",
        errandDue && !Has(wornRanked, GoalKind::Hearth) && breaksIn.verdict == ReplanVerdict::Switch &&
            breaksIn.chosen && breaksIn.chosen->kind == GoalKind::Hearth &&
            !(waits.chosen && waits.chosen->kind == GoalKind::Hearth),
        Summary(wornRanked) + " | " + ReplanWord(breaksIn.verdict) + " " + breaksIn.reason + " | " +
            ReplanWord(waits.verdict) + " " + waits.reason);

    // NE3: any live failure at an inn's place drops the inn (the inn trip's goal words, a place another goal failed at
    // within PLACE_YARDS), so a failed inn is not ordered again while its entry lives
    auto const failedAt = [](char const* word, WorldTravel::SightPoint const& spot)
    {
        FailedAttempts::Record record;
        FailedAttempts::Failure failure;
        failure.goal = spot;
        FailedAttempts::NoteFailure(record, word, failure, 900, 600000);
        return FailedAttempts::LiveEntries(record, 1000);
    };
    std::string kept;
    for (char const* word : {"abort:no_route", "abort:unreachable_poi", "trip_deaths", "inn_no_walk"})
    {
        std::vector<FailedAttempts::Entry> const refused = failedAt(word, {EASTERN, -9461.0f, 21.0f, 0.0f});
        Ranked const dropped = inTown(seen, refused, farBound);
        if (refused.empty() || !TopIs(dropped, GoalKind::Hearth, 6740, "home") ||
            PickBindInn(InnInputs(seen, farBound.hearth, refused), 295, 1000.0f) != -1)
            kept += std::string(" ") + word;
    }
    Add(checks,
        "hearth (live inputs): an inn with a live no_route, unreachable_poi, trip_deaths or inn_no_walk entry is "
        "dropped, the next inn ranks",
        kept.empty(), kept);
    std::string_view const area = FailedAttempts::AREA_CAUSE;
    Ranked const ground = inTown(seen, failedAt(area.data(), {EASTERN, -9461.0f, 21.0f, 0.0f}), farBound);
    Ranked const farGround = inTown(seen, failedAt(area.data(), {EASTERN, -9861.0f, 21.0f, 0.0f}), farBound);
    Add(checks, "hearth (live inputs): the ground given up because of a player takes its inns along (WP68)",
        !Has(ground, GoalKind::Hearth) && Has(farGround, GoalKind::Hearth),
        Summary(ground) + " | " + Summary(farGround));
    Ranked const beside = inTown(seen, failedAt("abort:no_route", {EASTERN, -9452.0f, 20.0f, 0.0f}), farBound);
    Ranked const apart = inTown(seen, failedAt("abort:no_route", {EASTERN, -9448.0f, 20.0f, 0.0f}), farBound);
    Add(checks, "hearth (live inputs): a failed place 8 yd from an inn's spot drops the inn, one 12 yd off does not",
        TopIs(beside, GoalKind::Hearth, 6740, "home") && TopIs(apart, GoalKind::Hearth, 295, "home"),
        Summary(beside) + " | " + Summary(apart));
    // NE3: an inn is usual when the bind is not far from it (a bind there saves nothing), so a bind that took 12-17 yd
    // off the spot leaves no inn of that town to order
    auto const usualIds = [](std::vector<Inn> const& inns)
    {
        std::string ids;
        for (Inn const& inn : inns)
            if (inn.usual)
                ids += " " + std::to_string(inn.id);
        return ids;
    };
    std::vector<Inn> const boundBeside = InnInputs(seen, {EASTERN, -9475.0f, 20.0f, 0.0f}, {});
    std::vector<Inn> const boundAway = InnInputs(seen, {EASTERN, -8360.0f, 20.0f, 0.0f}, {});
    std::vector<Inn> const boundElsewhere = InnInputs(seen, {1, -9460.0f, 20.0f, 0.0f}, {});
    Add(checks,
        "hearth (live inputs): an inn 15 yd from the bind is usual (and one 95 yd from it), none 1100 yd away or on "
        "another map",
        usualIds(boundBeside) == " 295 6740" && usualIds(boundAway).empty() && usualIds(boundElsewhere).empty(),
        usualIds(boundBeside) + " |" + usualIds(boundAway) + " |" + usualIds(boundElsewhere));
    Add(checks, "hearth (live inputs): the entry never picks a usual inn, ordered or not",
        PickBindInn(boundBeside, 295, 1000.0f) == -1 && PickBindInn(boundBeside, 0, 1000.0f) == -1 &&
            PickBindInn(boundAway, 295, 1000.0f) == 0,
        "pick");
    std::vector<InnSeen> unfit = seen;
    for (InnSeen& inn : unfit)
        inn.fits = false;
    Add(checks,
        "hearth (live inputs): the entry picks the order's innkeeper whatever his zone's level (NQ1), else the nearest "
        "fitting one",
        PickBindInn(InnInputs(seen, farBound.hearth, {}), 6740, 1000.0f) == 1 &&
            PickBindInn(InnInputs(seen, farBound.hearth, {}), 0, 1000.0f) == 0 &&
            PickBindInn(InnInputs(seen, farBound.hearth, {}), 9999, 1000.0f) == -1 &&
            PickBindInn(InnInputs(unfit, farBound.hearth, {}), 295, 1000.0f) == 0 &&
            PickBindInn(InnInputs(unfit, farBound.hearth, {}), 0, 1000.0f) == -1 &&
            PickBindInn(InnInputs(seen, farBound.hearth, {}), 0, 50.0f) == -1,
        "pick");
    // WT63d-b: the bound on a bind that does not take. Its spot goes to the record (the trip's not_bound end,
    // InnEndOf), so the next replan neither ranks that inn nor lets the entry start an order for it while it lives
    std::vector<FailedAttempts::Entry> failed;
    if (WorldTravel::InnEndOf(false, WorldTravel::InnStep::Bind).avoid)
        failed = notBoundAt({EASTERN, -9460.0f, 20.0f, 0.0f});
    Ranked const after = inTown(seen, failed, farBound);
    Add(checks, "hearth (live inputs): after a bind that did not take, that inn is neither ranked nor started again",
        !failed.empty() && !TopIs(after, GoalKind::Hearth, 295) &&
            PickBindInn(InnInputs(seen, farBound.hearth, failed), 295, 1000.0f) == -1,
        Summary(after));
}

// NQ1's invariant: with an unchanged log no sequence of visits binds twice at the same inn. Generated logs (a fixed
// seed): up to 12 quests spread over two towns 1460 yd apart and beyond, open or complete; town A in a capital or not;
// every sequence of five visits from a home on another map. A bind moves the home to the inn (FillInnSeen rates the
// home at the innkeeper it was bound at)
inline void HearthInvariant(std::vector<Check>& checks)
{
    InnSeen const innA{295, {EASTERN, -9460.0f, 20.0f, 0.0f}, 0.0f, true, 12};
    InnSeen const innB{5111, {EASTERN, -8000.0f, 20.0f, 0.0f}, 0.0f, true, 40};
    std::uint32_t seed = 12345;
    auto const next = [&seed](std::uint32_t span)
    {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % span;
    };
    std::uint32_t binds = 0;
    std::uint32_t both = 0;
    std::uint32_t twice = 0;
    std::string first;
    for (std::uint32_t log = 0; log < 60; ++log)
    {
        std::vector<RatedQuest> quests;
        std::uint32_t const count = next(13);
        for (std::uint32_t i = 0; i < count; ++i)
            quests.push_back(
                {i + 1,
                 {EASTERN, -10500.0f + static_cast<float>(next(3500)), -400.0f + static_cast<float>(next(800)), 0.0f},
                 next(2) == 0});
        QuestIndex const index = RatingIndex(quests);
        std::vector<QuestSlot> const slots = RatingLog(quests);
        for (bool const capital : {false, true})
        {
            InnSeen townA = innA;
            townA.capital = capital;
            for (std::uint32_t visits = 0; visits < 32; ++visits)  // bit i: the i-th visit is to town B
            {
                Place home{1, 9950.0f, 2280.0f, 0.0f};
                bool homeCapital = false;
                std::array<std::uint32_t, 2> bound{};
                for (std::uint32_t step = 0; step < 5; ++step)
                {
                    std::size_t const town = (visits >> step) & 1u;
                    InnSeen const& inn = town ? innB : townA;
                    if (!TopIs(VisitTown(index, slots, {inn}, home, homeCapital), GoalKind::Hearth, inn.entry))
                        continue;
                    ++binds;
                    ++bound[town];
                    home = inn.place;
                    homeCapital = inn.capital;
                }
                both += bound[0] && bound[1] ? 1 : 0;
                if (bound[0] > 1 || bound[1] > 1)
                {
                    ++twice;
                    if (first.empty())
                        first = "log " + std::to_string(log) + " capital " + std::to_string(capital) + " visits " +
                                std::to_string(visits);
                }
            }
        }
    }
    Add(checks,
        "hearth invariant (NQ1): with an unchanged log no sequence of visits binds twice at the same inn (60 generated "
        "logs, two towns, a capital or not)",
        twice == 0 && binds > 0 && both > 0,
        "binds " + std::to_string(binds) + " both " + std::to_string(both) + " twice " + std::to_string(twice) + " " +
            first);
}

// WR13b: the planner's gather circuit (GatherRules.h CircuitOption) from a herbalist's place
inline Gather::Node HerbAt(std::uint32_t id, float dx, float dy, std::uint32_t required, std::uint32_t pathCopper,
                           std::uint32_t respawnSecs = 300)
{
    Gather::Node node;
    node.id = id;
    node.skill = HERBALISM;
    node.required = required;
    node.at = {-9465.0f + dx, 40.0f + dy, 0.0f};
    node.respawnSecs = respawnSecs;
    node.yields = {{2447, 1.5, pathCopper, 10u, 0u}};
    return node;
}

inline Gather::Gatherer HerbalistOf(Snapshot const& bot, std::uint32_t value)
{
    Weights const weights = FromTraits(bot);
    Need const need = NeedFor(bot, weights, ReserveAt(bot.level), BandEarnCopperPerMinute(bot.level));
    Gather::Gatherer gatherer;
    gatherer.skills = {{HERBALISM, value, 75}};
    gatherer.rates.exchange = need.exchange;
    gatherer.rates.factor = need.factor;
    gatherer.rates.minuteValue = BAND_XP_PER_MINUTE[WorldTravel::LevelBand(bot.level)];
    gatherer.rates.cautionWeight = CautionWeight(weights);
    return gatherer;
}

inline Option const* Offered(Ranked const& ranked, std::uint32_t target)
{
    for (Option const& option : ranked.options)
        if ((option.kind == GoalKind::Gather || option.kind == GoalKind::Money) && option.target == target)
            return &option;
    return nullptr;
}

inline void GatherCircuits(std::vector<Check>& checks)
{
    Snapshot bot = Bot(10, 0);
    bot.skills = {{HERBALISM, 1, 75}};
    Gather::Gatherer const herbalist = HerbalistOf(bot, 1);
    Planner::QuestPlan::Point const here{bot.position.x, bot.position.y, bot.position.z};
    auto const offer = [&](std::vector<Gather::Node> const& nodes, Gather::Gatherer const& gatherer)
    { return Gather::CircuitOption(Gather::BuildCircuit(here, nodes, gatherer), nodes, gatherer, EASTERN); };
    auto const ranked = [&](GatherNode const& option)
    {
        Situation situation = Base();
        if (option.id)
            situation.nodes = {option};
        return Rank(bot, situation);
    };

    // The path pays more than a vendor: the circuit's worth is item worth, an orange node brings skill points
    std::vector<Gather::Node> const wanted = {HerbAt(201, 60.0f, 0.0f, 1, 200), HerbAt(202, 120.0f, 40.0f, 1, 200),
                                              HerbAt(203, 60.0f, 90.0f, 1, 200)};
    GatherNode const paid = offer(wanted, herbalist);
    Ranked const paidRanked = ranked(paid);
    Option const* paidOption = Offered(paidRanked, paid.id);
    Add(checks, "gather circuit: three herbs offered as one circuit of item worth and skill points, ranked",
        paid.stops.size() == 3 && paid.itemWorth > 0.0f && paid.copperWorth == 0.0f && paid.skillPoints > 0.0f &&
            paid.id == paid.stops.front() && paidOption,
        Summary(paidRanked));

    // A vendor's price only: copper, worth less than the path's price
    std::vector<Gather::Node> sold = wanted;
    for (Gather::Node& node : sold)
        node.yields.front().pathCopper = 0;
    GatherNode const vendor = offer(sold, herbalist);
    Ranked const vendorRanked = ranked(vendor);  // kept alive: Offered points into its options
    Option const* vendorOption = Offered(vendorRanked, vendor.id);
    Add(checks, "gather circuit: at a vendor's price the worth is copper and the circuit is worth less",
        vendor.itemWorth == 0.0f && vendor.copperWorth > 0.0f && vendorOption && paidOption &&
            vendorOption->value < paidOption->value,
        vendorOption ? std::to_string(vendorOption->value) : std::string("not offered"));

    // The same vendor-only circuit is a gather for a broke and a flush bot: only an earning Choose names is a money
    // goal (SG8), the circuit's copper weighs by the need factor
    {
        Ranked const brokeRanked = ranked(vendor);
        Option const* const brokeOption = Offered(brokeRanked, vendor.id);
        Snapshot flushBot = Bot(10, FLUSH);
        flushBot.skills = {{HERBALISM, 1, 75}};
        Gather::Gatherer const flushHerbalist = HerbalistOf(flushBot, 1);
        GatherNode const flushVendor =
            Gather::CircuitOption(Gather::BuildCircuit(here, sold, flushHerbalist), sold, flushHerbalist, EASTERN);
        Situation situation = Base();
        situation.nodes = {flushVendor};
        Ranked const flushRanked = Rank(flushBot, situation);
        Option const* flushOption = Offered(flushRanked, flushVendor.id);
        Add(checks, "gather circuit: a flush bot's vendor-only circuit is a gather, not money",
            flushOption && flushOption->kind == GoalKind::Gather && flushOption->value > 0.0f,
            flushOption ? flushOption->reason + " " + std::to_string(flushOption->value) : std::string("not offered"));
        Add(checks, "gather circuit (SG8): a broke bot's vendor-only circuit is a gather too, not money",
            brokeOption && brokeOption->kind == GoalKind::Gather && !Has(brokeRanked, GoalKind::Money),
            brokeOption ? KindWord(brokeOption->kind) + std::string(" ") + brokeOption->reason
                        : std::string("not offered"));
    }

    // Nodes far above the bot's level: every stop refused, no option
    std::vector<Gather::Node> distant = wanted;
    for (Gather::Node& node : distant)
        node.risk.levelsAbove = 40.0f;
    GatherNode const refused = offer(distant, herbalist);
    Add(checks, "gather circuit: nodes far above the bot's level give no option",
        !refused.id && !Has(ranked(refused), GoalKind::Gather), std::to_string(refused.stops.size()));

    // A mild risk at one stop: offered, the stops' mean risk carried
    std::vector<Gather::Node> mild = wanted;
    mild[1].risk.levelsAbove = 3.0f;
    GatherNode const risky = offer(mild, herbalist);
    Add(checks, "gather circuit: a stop a few levels above keeps the circuit and carries the mean risk",
        risky.id && risky.levelsAbove > 0.0f && risky.levelsAbove < 3.0f, std::to_string(risky.levelsAbove));

    // The skill below every node: no option
    std::vector<Gather::Node> high = wanted;
    for (Gather::Node& node : high)
        node.required = 100;
    GatherNode const unskilled = offer(high, herbalist);
    Add(checks, "gather circuit: the skill below every node gives no option",
        !unskilled.id && !Has(ranked(unskilled), GoalKind::Gather), std::to_string(unskilled.stops.size()));

    // A circuit of kills without a skin (WR20b): it asks no skill, its kills' XP is ranked with its coins
    {
        GatherNode kills;
        kills.id = Gather::StopKey(true, 301);
        kills.skill = 0;
        kills.place = paid.place;
        kills.gatherMinutes = 20.0f;
        kills.copperWorth = 300.0f;
        kills.skillPoints = 0.0f;
        kills.xpWorth = 4000.0f;
        kills.stops = {kills.id};
        Ranked const killRanked = ranked(kills);
        Option const* killOption = Offered(killRanked, kills.id);
        Add(checks, "gather circuit: kills without a skin are offered with no skill, their XP counted",
            killOption && killOption->xp == 4000.0f && killOption->reason != "skill_up",
            killOption ? killOption->reason + " " + std::to_string(killOption->xp) : std::string("not offered"));
    }

    // Few nodes with a long respawn: walked once; quick respawns: laps over the session, their minutes summed
    std::vector<Gather::Node> quick = wanted;
    for (Gather::Node& node : quick)
        node.respawnSecs = 1;
    GatherNode const lapping = offer(quick, herbalist);
    Add(checks, "gather circuit: a lap shorter than the respawn is one pass, quick respawns lap",
        paid.laps == 1 && lapping.laps > 1 &&
            std::abs(lapping.gatherMinutes - lapping.laps * (paid.gatherMinutes / paid.laps)) < 0.01f,
        std::to_string(paid.laps) + " / " + std::to_string(lapping.laps));

    // Creature circuits (professions WR20c): a camp of three spawns of a level-9 to 10 kind beside the bot whose loot
    // sells at a vendor, with cloth the path pays for (wanted) or without; long respawns (one pass each); the gatherer
    // has no gathering skill
    auto const camp = [&](std::uint32_t first, bool cloth, std::uint32_t maxLevel)
    {
        std::vector<Gather::Node> nodes;
        for (std::uint32_t i = 0; i < 3; ++i)
        {
            Gather::Node node;
            node.kind = Gather::StopKind::Creature;
            node.id = first + i;
            node.at = {-9465.0f + 60.0f + 40.0f * static_cast<float>(i), 40.0f + 30.0f * static_cast<float>(i), 0.0f};
            node.respawnSecs = 3600;
            node.creature.minLevel = maxLevel - 1;
            node.creature.maxLevel = maxLevel;
            node.risk.levelsAbove = maxLevel > bot.level ? static_cast<float>(maxLevel - bot.level) : 0.0f;
            node.yields = {{4865, 1.0, 0u, 100u, 0u}};
            if (cloth)
                node.yields.push_back({2589, 1.0, 400u, 13u, 0u});
            nodes.push_back(node);
        }
        return nodes;
    };
    auto const fighterOf = [](Gather::Gatherer gatherer, std::uint32_t level, bool shortOfGold)
    {
        gatherer.skills.clear();
        gatherer.level = level;
        gatherer.shortOfGold = shortOfGold;
        return gatherer;
    };
    {
        Snapshot flushBot = Bot(10, FLUSH);
        Gather::Gatherer const flushFighter = fighterOf(HerbalistOf(flushBot, 1), 10, false);
        Gather::Gatherer const brokeFighter = fighterOf(herbalist, 10, true);
        auto const rankedFor = [&](Snapshot const& who, GatherNode const& option)
        {
            Situation situation = Base();
            if (option.id)
                situation.nodes = {option};
            return Rank(who, situation);
        };
        std::vector<Gather::Node> const cloth = camp(401, true, 10);
        std::vector<Gather::Node> const plain = camp(401, false, 10);
        GatherNode const flushCloth = offer(cloth, flushFighter);
        GatherNode const flushPlain = offer(plain, flushFighter);
        Ranked const flushClothRanked = rankedFor(flushBot, flushCloth);
        Option const* flushClothOption = Offered(flushClothRanked, flushCloth.id);
        Add(checks, "creature circuit: a flush bot goes for a wanted material, never for a camp without one",
            flushClothOption && flushCloth.itemWorth > 0.0f && Gather::IsCreatureStop(flushCloth.id) && !flushPlain.id,
            flushClothOption ? flushClothOption->reason + " " + std::to_string(flushClothOption->value)
                             : std::string("not offered"));
        GatherNode const brokeCloth = offer(cloth, brokeFighter);
        GatherNode const brokePlain = offer(plain, brokeFighter);
        Ranked const brokeClothRanked = ranked(brokeCloth);
        Ranked const brokePlainRanked = ranked(brokePlain);
        Option const* brokeClothOption = Offered(brokeClothRanked, brokeCloth.id);
        Option const* brokePlainOption = Offered(brokePlainRanked, brokePlain.id);
        Add(checks, "creature circuit: a circuit with a wanted material outranks one without",
            brokeClothOption && brokePlainOption && brokeClothOption->value > brokePlainOption->value,
            std::to_string(brokeCloth.stops.size()) + " stops " +
                (brokeClothOption ? std::to_string(brokeClothOption->value) : std::string("none")) + " vs " +
                std::to_string(brokePlain.stops.size()) + " stops " +
                (brokePlainOption ? std::to_string(brokePlainOption->value) : std::string("none")));
        Add(checks, "creature circuit (SG8): a poor bot's circuit without a wanted material is a gather, not money",
            brokePlainOption && brokePlainOption->kind == GoalKind::Gather && !Has(brokePlainRanked, GoalKind::Money),
            brokePlainOption ? KindWord(brokePlainOption->kind) + std::string(" ") + brokePlainOption->reason
                             : std::string("not offered"));
        GatherNode const harder = offer(camp(401, true, 12), flushFighter);
        Ranked const harderRanked = rankedFor(flushBot, harder);
        Option const* harderOption = Offered(harderRanked, harder.id);
        Add(checks, "creature circuit: a dangerous camp loses to a safe one",
            flushClothOption && harderOption && harderOption->value < flushClothOption->value,
            (harderOption ? std::to_string(harderOption->value) : std::string("not offered")) + " vs " +
                (flushClothOption ? std::to_string(flushClothOption->value) : std::string("not offered")));
        GatherNode const above = offer(camp(401, true, 20), flushFighter);
        Add(checks, "creature circuit: a camp far above the bot gives no option", !above.id,
            std::to_string(above.stops.size()));
    }
}

inline void Gathering(std::vector<Check>& checks)
{
    for (bool const skilled : {true, false})
    {
        Snapshot bot = Bot(10, FLUSH);
        if (skilled)
            bot.skills = {{HERBALISM, 40, 75}};
        Situation situation = Base();
        GatherNode node;
        node.id = 81;
        node.skill = HERBALISM;
        node.required = 25;
        node.walkMinutes = 0.5f;
        node.copperWorth = 60.0f;
        situation.nodes = {node};
        Ranked const ranked = Rank(bot, situation);
        if (skilled)
            Add(checks, "gather: an herbalist takes a node on the way", TopIs(ranked, GoalKind::Gather, 81, "skill_up"),
                Summary(ranked));
        else
            Add(checks, "gather: no skill, no node", !Has(ranked, GoalKind::Gather), Summary(ranked));
    }
    GatherCircuits(checks);
}

// Fishing trips (professions WR16b): the fill's option (Fish::TripOption) ranked as a Fish goal, never money
inline void Fishing(std::vector<Check>& checks)
{
    Snapshot bot = Bot(30, FLUSH);
    Weights const weights = FromTraits(bot);
    Need const need = NeedFor(bot, weights, ReserveAt(bot.level), BandEarnCopperPerMinute(bot.level));
    Fish::Fisher fisher;
    fisher.skill = 100;
    fisher.maxSkill = 150;
    fisher.poleHeld = true;
    fisher.rates.exchange = need.exchange;
    fisher.rates.factor = need.factor;
    fisher.rates.minuteValue = BAND_XP_PER_MINUTE[WorldTravel::LevelBand(bot.level)];
    fisher.rates.cautionWeight = CautionWeight(weights);
    Fish::Water water;
    water.area = 40;
    water.baseSkill = 55;
    water.pools = 12;
    water.openYields = {{6291, 1.0, 0u, 1u, 0u}};
    water.poolYields = {{6359, 1.0, 0u, 4u, 0u}};
    Fish::Spot const spot{0, -9800.0f, 1820.0f, 0.0f};
    auto const ranked = [&](GatherNode const& option)
    {
        Situation situation = Base();
        if (option.id)
            situation.waters = {option};
        return Rank(bot, situation);
    };
    auto const offered = [](Ranked const& from) -> Option const*
    {
        for (Option const& option : from.options)
            if (option.kind == GoalKind::Fish)
                return &option;
        return nullptr;
    };

    // A skilled fisher with a pole: the pool is the pick (the sure catch), the trip ranked as a Fish goal
    bool pool = false;
    std::size_t const pick = Fish::Pick({{water, {}}}, fisher, pool);
    GatherNode const trip = Fish::TripOption(water, fisher, {}, pool, spot, 1.0f);
    Ranked const tripRanked = ranked(trip);
    Option const* tripOption = offered(tripRanked);
    Add(checks, "fish: a fisher with a pole takes the pool of its zone's water, a Fish goal at the spot",
        pick == 0 && pool && trip.id == 40 && trip.skill == Fish::FISHING && trip.place.x == spot.x &&
            trip.skillPoints > 0.0f && trip.copperWorth > 0.0f && tripOption && tripOption->reason == "skill_up" &&
            std::abs(tripOption->minutes - (1.0f + Fish::TRIP_MINUTES)) < 0.01f,
        Summary(tripRanked));

    // No pole: no option (the pole is the tool need's purchase, WR5b)
    Fish::Fisher poleless = fisher;
    poleless.poleHeld = false;
    GatherNode const none = Fish::TripOption(water, poleless, {}, true, spot, 1.0f);
    Add(checks, "fish: no pole, no trip", !none.id && !Has(ranked(none), GoalKind::Fish), std::to_string(none.id));

    // Copper alone (the skill at its cap, fish worth a lot): still a Fish goal, never a money goal
    Fish::Fisher capped = fisher;
    capped.skill = 150;
    Fish::Water rich = water;
    rich.poolYields.front().vendorCopper = 4000;
    GatherNode const sold = Fish::TripOption(rich, capped, {}, true, spot, 1.0f);
    Ranked const soldRanked = ranked(sold);
    Option const* soldOption = offered(soldRanked);
    Add(checks, "fish: a trip for its copper stays a Fish goal (income), not money",
        sold.id && sold.skillPoints == 0.0f && soldOption && soldOption->reason == "income" &&
            !Has(soldRanked, GoalKind::Money),
        soldOption ? soldOption->reason : std::string("not offered"));

    // The fishing interest adds its minutes of play: the same trip is worth more to a bot that enjoys it
    Fish::Fisher fond = capped;
    fond.interest = 1.0;
    Fish::Water plain = water;
    GatherNode const pleasure = Fish::TripOption(plain, fond, {}, true, spot, 1.0f);
    GatherNode const chore = Fish::TripOption(plain, capped, {}, true, spot, 1.0f);
    Ranked const fondRanked = ranked(pleasure);
    Ranked const choreRanked = ranked(chore);
    Option const* fondOption = offered(fondRanked);
    Option const* choreOption = offered(choreRanked);
    Add(checks, "fish: the fishing interest makes the trip worth more (interest)",
        pleasure.pleasureMinutes > 0.0f && fondOption && fondOption->reason == "interest" &&
            (!choreOption || choreOption->value < fondOption->value),
        fondOption ? std::to_string(fondOption->value) : std::string("not offered"));

    // Open water below a fair chance and no pool: nothing pays, no option
    Fish::Water open = water;
    open.pools = 0;
    open.baseSkill = 400;
    Fish::Fisher novice = fisher;
    novice.skill = 30;
    bool openPool = true;
    Add(checks, "fish: open water below a fair catch chance without a pool gives no trip",
        Fish::Pick({{open, {}}}, novice, openPool) == Fish::NO_PICK &&
            !Fish::TripOption(open, novice, {}, false, spot, 1.0f).id,
        std::to_string(Fish::CatchChance(30, 400, false)));
}

inline void Robust(std::vector<Check>& checks)
{
    Snapshot bot = Bot(10, FLUSH);
    bot.traits = Traits({{TraitRules::Trait::Curiosity, 50}, {TraitRules::Trait::Sociability, -40}});
    Situation situation = Base();
    RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
    situation.route = &nearRoute;
    situation.spots = {Spot(11, 75.0f, 10.0f), Spot(12, 45.0f, 50.0f), Spot(13, 60.0f, 20.0f)};
    Ranked const first = Rank(bot, situation);
    Ranked const again = Rank(bot, situation);
    Add(checks, "robust: the same input gives the same ranked list", SameList(first, again), Summary(first));

    Situation reversed = situation;
    std::reverse(reversed.spots.begin(), reversed.spots.end());
    Ranked const turned = Rank(bot, reversed);
    Add(checks, "robust: the input order does not change the list", SameList(first, turned), Summary(turned));

    Snapshot plain = Bot(10, FLUSH);
    Weights const neutral = FromTraits(plain);
    RouteWeights const routeWeights = RouteWeightsFor(Prepare(plain, situation));
    Add(checks, "robust: no traits, neutral weights",
        neutral.caution == 0.0f && neutral.curiosity == 0.0f && CautionWeight(neutral) == 1.0f &&
            routeWeights.caution == 1.0f && routeWeights.thoroughness == 1.0f &&
            Factor(neutral.sociability, SOCIAL_SPAN) == 1.0f,
        "caution " + std::to_string(routeWeights.caution));

    float const nan = std::numeric_limits<float>::quiet_NaN();
    float const inf = std::numeric_limits<float>::infinity();
    Snapshot lost = bot;
    lost.position.x = nan;
    Ranked const nowhere = Rank(lost, situation);
    Situation broken = situation;
    broken.spots[0].xpPerKill = nan;
    broken.spots[1].copperPerKill = inf;
    broken.bags.vendor.walkMinutes = inf;
    Ranked const cleaned = Rank(bot, broken);
    bool const droppedBad = std::count_if(cleaned.dropped.begin(), cleaned.dropped.end(),
                                          [](Dropped const& dropped) { return dropped.reason == "bad_input"; }) == 2;
    Add(checks, "robust: nan and inf inputs are rejected, the rest still ranks",
        !nowhere.ok && nowhere.failure == "bad position" && cleaned.ok && droppedBad && !cleaned.options.empty() &&
            !Has(cleaned, GoalKind::SickWait),
        Summary(cleaned));
}

inline void LogRows(std::vector<Check>& checks)
{
    Snapshot bot = Bot(10, 0);
    Situation situation = Base();
    RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
    situation.route = &nearRoute;
    situation.spots = {Spot(11, 75.0f, 10.0f), Spot(12, 45.0f, 50.0f)};
    Ranked const ranked = Rank(bot, situation);
    std::vector<GoalLog::Row> const rows = GoalLog::Rows(ranked);
    bool words = rows.size() == 1;
    for (GoalLog::Row const& row : rows)
    {
        words = words && row.choice == ChoiceWord(ranked.options.front()) && row.reason == LogWord(row.reason) &&
                row.alternatives.size() == std::min<std::size_t>(ranked.options.size() - 1, GoalLog::ALTERNATIVES);
        for (GoalLog::Alt const& alt : row.alternatives)
            words = words && alt.choice == LogWord(alt.choice);
    }
    Add(checks, "log: the top option is the row, the next ones its alternatives, all words", words, Summary(ranked));
    Ranked failed;
    failed.failure = "No index!";
    std::vector<GoalLog::Row> const failedRows = GoalLog::Rows(failed);
    Add(checks, "log: a failed ranking is one none row with the failure as its reason",
        failedRows.size() == 1 && failedRows[0].choice == "none:0" && failedRows[0].reason == "no_index_", "failure");
}

inline std::size_t RankOf(Ranked const& ranked, GoalKind kind, std::uint32_t target)
{
    for (std::size_t i = 0; i < ranked.options.size(); ++i)
        if (ranked.options[i].kind == kind && ranked.options[i].target == target)
            return i;
    return ranked.options.size();
}

// questing-2 QS30: a quest every ender of which is inside a dungeon is marked a dungeon ender
inline void DungeonEnders(std::vector<Check>& checks)
{
    QuestGather gather;
    gather.places.push_back({EASTERN, -9000.0f, 300.0f, 0.0f, CARRIED_ENDER, false, ELWYNN, GOLDSHIRE_AREA, NO_CAMP});
    gather.places.push_back({DUNGEON_MAP, -100.0f, -400.0f, 0.0f, INSIDE_ENDER, false, 0, 0, NO_CAMP});
    for (std::uint32_t const id : {INSIDE_QUEST, ELITE_CARRIED, MIXED_QUEST})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 10;
        quest.minLevel = 7;
        quest.xpBase = 500;
        if (id == ELITE_CARRIED)
            quest.flags = QuestFlag::ELITE;
        if (id != ELITE_CARRIED)
            gather.relations.push_back({id, INSIDE_ENDER, false, true});
        if (id != INSIDE_QUEST)
            gather.relations.push_back({id, CARRIED_ENDER, false, true});
        gather.quests.push_back(std::move(quest));
    }
    MarkDungeonEnders(gather, [](std::uint32_t map) { return map == DUNGEON_MAP; });
    QuestIndex const index = QuestIndex::Build(std::move(gather));
    auto const marked = [&index](std::uint32_t id)
    {
        QuestRecord const* record = index.Find(id);
        return record && record->Has(QuestFlag::DUNGEON_ENDER);
    };
    Add(checks, "dungeon ender: a quest is marked only when every ender is inside",
        marked(INSIDE_QUEST) && !marked(ELITE_CARRIED) && !marked(MIXED_QUEST), "");
}

// Planner PN30: the core refuses a class quest while its breadcrumb is in the log (Player::SatisfyQuestBreadcrumb):
// no camp trip to its giver then, and the near route that hands the breadcrumb in carries the class bonus
inline void ClassBreadcrumb(std::vector<Check>& checks)
{
    constexpr std::uint32_t CHAIN_END = 1471;  // ClassQuests::TABLE: the undead warlock's Voidwalker
    constexpr std::uint32_t FIRST_STEP = 1473;
    constexpr std::uint32_t BREADCRUMB = 1478;
    constexpr std::uint32_t CLASS_GIVER = 90001;
    constexpr std::uint8_t UNDEAD = 5;
    constexpr std::uint8_t WARLOCK = 9;
    QuestGather gather;
    gather.places.push_back({EASTERN, -9100.0f, 40.0f, 0.0f, CLASS_GIVER, false, ELWYNN, GOLDSHIRE_AREA, NO_CAMP});
    for (std::uint32_t const id : {CHAIN_END, FIRST_STEP, BREADCRUMB})
    {
        QuestRecord quest;
        quest.id = id;
        quest.level = 10;
        quest.minLevel = 10;
        quest.xpBase = 500;
        quest.classMask = 1u << (WARLOCK - 1);
        quest.raceMask = 1u << (UNDEAD - 1);
        if (id == CHAIN_END)
            quest.prevAny = {static_cast<std::int32_t>(FIRST_STEP)};
        if (id == BREADCRUMB)
            quest.breadcrumbFor = FIRST_STEP;
        else
            gather.relations.push_back({id, CLASS_GIVER, false, false});
        gather.quests.push_back(std::move(quest));
    }
    QuestIndex index = QuestIndex::Build(std::move(gather));
    ClassQuests::JoinInto(index);
    RouteContext context;
    context.quests = &index;

    Snapshot bot = Bot(10, 0);
    bot.race = UNDEAD;
    bot.cls = WARLOCK;
    auto const plan = [&](bool held, bool handsIn)
    {
        Snapshot with = bot;
        if (held)
        {
            QuestSlot slot;
            slot.quest = BREADCRUMB;
            with.quests.push_back(slot);
        }
        Situation situation = Base();
        situation.governed = true;
        situation.routeMoves = true;
        RoutePlan route = SampleRoute(with, 120.0f);
        if (handsIn)
            route.orders.front().expected.push_back({BREADCRUMB, ORDER_HAND_IN, 0});
        situation.route = &route;
        return PlanAnswered{}(with, context, situation).ranked;
    };
    auto const camp = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(),
                           [](Option const& one) { return one.targetType == TargetType::Camp; });
    };
    auto const routeBonus = [](Ranked const& ranked)
    {
        for (Option const& one : ranked.options)
            if (one.targetType == TargetType::Route && one.target == 0)
                return one.bonus;
        return -1.0f;
    };
    Ranked const open = plan(false, false);
    Ranked const handing = plan(true, true);
    Ranked const elsewhere = plan(true, false);
    Add(checks,
        "class quest (PN30): with its breadcrumb held no camp trip to the class quest, which the core refuses; the "
        "near route that hands the breadcrumb in carries the class bonus, one that does not carries none (mutants: "
        "the trip kept; takes() reading no hand-in)",
        camp(open) && routeBonus(open) == 0.0f && !camp(handing) && routeBonus(handing) > 0.0f && !camp(elsewhere) &&
            routeBonus(elsewhere) == 0.0f,
        Summary(open) + " / " + Summary(handing) + " / " + Summary(elsewhere));
}

// A forced goal (the sick rest, a bridge goal's stand-in) has no value of its own: it stays until it ends, and only a
// stop worth more breaks in
inline void OutsideGoal(std::vector<Check>& checks)
{
    Option outside = Made(GoalKind::TravelElsewhere, OUTSIDE_TARGET, 0.0f, 10.0f);
    outside.forced = true;
    outside.reason = "user_asked";
    Ranked fresh = Fresh({outside, Made(GoalKind::Grind, 41, 120.0f), Made(GoalKind::Quest, 40, 100.0f)});
    ReplanInput in;
    in.current = {GoalKind::TravelElsewhere, OUTSIDE_TARGET, 0.0f, false, true};
    in.fresh = &fresh;
    std::uint32_t switches = 0;
    std::string last;
    for (std::uint32_t round = 0; round < 10; ++round)
    {
        in.delta.checkpoint = round % 2 == 0;  // questing-4 QU35: a moment at every round, no clock
        in.delta.stall = round % 2 == 1;
        Replan const replan = ReplanDecision(in);
        if (replan.verdict == ReplanVerdict::Switch && replan.chosen)
        {
            ++switches;
            in.current = {replan.chosen->kind, replan.chosen->target, replan.chosen->valuePerMinute, false, false};
        }
        last = replan.reason;
    }
    Add(checks, "outside goal: an LLM goal stays at every moment until it ends (mutant: a moment ranks it)",
        !switches && last == "outside_goal", std::to_string(switches) + " switches in 10 moments, last " + last);

    in.current = {GoalKind::TravelElsewhere, OUTSIDE_TARGET, 0.0f, false, true};
    in.delta = {};
    in.delta.situation = true;
    Option other = outside;
    other.target = OUTSIDE_TARGET + 1;
    Ranked const next = Fresh({other, Made(GoalKind::Grind, 41, 120.0f)});
    in.fresh = &next;
    Replan const replaced = ReplanDecision(in);
    Add(checks, "outside goal: a new outside goal replaces it at a situation moment",
        replaced.verdict == ReplanVerdict::Switch && replaced.chosen && replaced.chosen->target == OUTSIDE_TARGET + 1,
        ReplanWord(replaced.verdict));
}

// A goal ranked above a short stop but failing the margin must not hide the stop
inline void HiddenStops(std::vector<Check>& checks)
{
    ReplanInput in;
    in.current = {GoalKind::Quest, 40, 100.0f, false, false};
    in.delta.needAtHand = true;
    Ranked const sell = Fresh({Made(GoalKind::Grind, 41, 120.0f), Made(GoalKind::Errand, 77, 110.0f, 3.0f),
                               Made(GoalKind::Quest, 40, 100.0f)});
    in.fresh = &sell;
    Replan const sold = ReplanDecision(in);
    Add(checks, "replan: full bags near a vendor sell though a grind spot earns more than the errand",
        sold.verdict == ReplanVerdict::PickUp && sold.reason == "opportunity_at_hand" && sold.chosen &&
            sold.chosen->kind == GoalKind::Errand,
        std::string(ReplanWord(sold.verdict)) + " " + sold.reason);

    in.delta = Delta{};
    in.delta.situation = true;
    // QU37, PX2b: the way to its party's meeting place ranks before the quest goal whatever their figures
    Option meeting = Made(GoalKind::Join, 3, 50.0f);
    meeting.reason = GATHERING_REASON;
    meeting.forced = true;
    Ranked const clear = Fresh({meeting, Made(GoalKind::Quest, 40, 100.0f)});
    in.fresh = &clear;
    Replan const switched = ReplanDecision(in);
    Add(checks, "replan: the way to its party's meeting place wins over the quest goal at a situation moment",
        switched.verdict == ReplanVerdict::Switch && switched.chosen && switched.chosen->kind == GoalKind::Join,
        ReplanWord(switched.verdict));
}

// A money goal says what its id is; a repair errand keeps to the vendor walk limit
inline void TargetsAndRepairs(std::vector<Check>& checks)
{
    Snapshot const broke = Bot(10, 0);
    Situation situation = Base();
    situation.spots = {Spot(11, 20.0f, 50.0f)};
    Ranked const ranked = Rank(broke, situation);
    Option const* top = Top(ranked);
    Option earning = Made(GoalKind::Money, 70001, 1.0f);
    earning.targetType = TargetType::Node;
    Add(checks,
        "money: a money goal (strength's earning, SG8) names its circuit's first stop; a broke bot's spot is a grind",
        top && ChoiceWord(*top) == "grind:11" && ChoiceWord(earning) == "money:node_70001",
        Summary(ranked) + " / " + ChoiceWord(earning));

    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Situation repair = Base();
    repair.bags.vendor = {78, WorldTravel::ERRAND_MAX_WALK_MINUTES + 5.0f, true};
    Ranked const farRanked = Rank(worn, repair);
    repair.bags.vendor.walkMinutes = 2.0f;
    Ranked const nearRanked = Rank(worn, repair);
    Add(checks, "errand: a repair keeps to the vendor walk limit",
        !Has(farRanked, GoalKind::Errand) && Has(nearRanked, GoalKind::Errand),
        Summary(farRanked) + " / " + Summary(nearRanked));
}

// A due repair during a quest (WT63c): a near repairer's errand breaks in on the quest; the same repair a long walk
// away (beyond the vendor walk limit) is no option
inline void RepairDuringQuest(std::vector<Check>& checks)
{
    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 11;
    worn.lowestDurabilityPercent = 11;
    worn.repairCheapest = 40;
    Situation situation = Base();
    RoutePlan const nearRoute = NearRoute(worn, situation, 1500.0f, 200.0f, 20.0f);
    situation.route = &nearRoute;
    auto const replanAt = [&](float walkMinutes, std::string& text)
    {
        situation.bags.repairer = {78, walkMinutes, true};
        Ranked const ranked = Rank(worn, situation);
        ReplanInput in;
        in.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
        in.fresh = &ranked;
        in.delta.situation = true;
        Replan const replan = ReplanDecision(in);
        text += (text.empty() ? "" : " / ") + Summary(ranked) + ": " + ReplanWord(replan.verdict) + " " + replan.reason;
        return replan;
    };
    std::string text;
    Replan const close = replanAt(1.0f, text);
    Replan const distant = replanAt(WorldTravel::ERRAND_MAX_WALK_MINUTES + 1.0f, text);
    Add(checks, "errand: a due repair near the quest replaces it, the same repair beyond the walk limit does not",
        close.verdict == ReplanVerdict::Switch && close.chosen && close.chosen->kind == GoalKind::Errand &&
            close.chosen->reason == "repair" && distant.verdict == ReplanVerdict::Stay,
        text);
}

// NE2: one repair rule (upkeep's RepairLevel) and a due repair ranks first, above a quest at a rich hub
inline void RepairFirst(std::vector<Check>& checks)
{
    auto const worn = [](std::uint8_t broken, std::uint8_t lowest, std::uint8_t average, std::uint32_t money)
    {
        Snapshot bot = Bot(10, money);
        bot.brokenItems = broken;
        bot.lowestDurabilityPercent = lowest;
        bot.durabilityPercent = average;
        bot.repairCost = 100;
        bot.repairCheapest = 40;
        return bot;
    };
    Situation situation = Base();
    situation.bags.repairer = {78, 1.0f, true};
    Snapshot const broken = worn(1, 0, 100, FLUSH);
    RoutePlan const rich = NearRoute(broken, situation, 20000.0f, 200.0f, 20.0f);
    situation.route = &rich;
    Ranked const first = Rank(broken, situation);
    Option const* top = Top(first);
    Add(checks, "repair: one broken item, the rest whole, a repairer and a rich quest hub: the repair ranks first",
        top && top->kind == GoalKind::Errand && top->reason == "repair" && top->level >= NeedLevel::Pressing &&
            Has(first, GoalKind::Quest),
        Summary(first));

    auto const due = [&](Snapshot const& bot)
    {
        Ranked const ranked = Rank(bot, situation);
        Option const* best = Top(ranked);
        return best && best->kind == GoalKind::Errand && best->reason == "repair";
    };
    Add(checks, "repair: lowest 25 % with the average at 80 % is due", due(worn(0, 25, 80, FLUSH)), "");
    Add(checks, "repair: lowest 40 %, none broken, is not due", !due(worn(0, 40, 90, FLUSH)), "");
    Add(checks, "repair: gold below the cheapest worn item is not due", !due(worn(1, 0, 90, 10)), "");

    // NR3 (NR.4): a sick bot takes a goal only once recover has handed it over (Snapshot::sickErrandOpen); then the
    // sick gate passes an errand whose stops keep to the safe area it stands in, and the rest is its fallback. Until
    // then, and with nothing the gate passes, it rests (forced) as before
    Snapshot sick = worn(1, 0, 90, FLUSH);
    sick.sickMs = 60000;
    sick.hasHearthstone = false;
    Situation inside = situation;
    inside.bags.repairer.safe = true;
    Ranked const rests = Rank(sick, inside);
    Option const* restTop = Top(rests);
    Add(checks, "repair: a sick bot whose recover is not done (not clear or not restored) rests, no repair option",
        restTop && restTop->kind == GoalKind::SickWait && restTop->forced && !Has(rests, GoalKind::Errand) &&
            !rests.sickGoal,
        Summary(rests));
    Snapshot handed = sick;
    handed.sickErrandOpen = true;
    Ranked const goes = Rank(handed, inside);
    Option const* goTop = Top(goes);
    Add(checks, "repair: a sick bot recover handed over gets the due repair in its safe area, the rest is the fallback",
        goTop && goTop->kind == GoalKind::Errand && goTop->reason == "repair" && goTop->level >= NeedLevel::Pressing &&
            !goTop->forced && goes.sickGoal && Has(goes, GoalKind::SickWait),
        Summary(goes));
    bool const onlyErrandAndRest =
        std::all_of(goes.options.begin(), goes.options.end(), [](Option const& option)
                    { return option.kind == GoalKind::Errand || option.kind == GoalKind::SickWait; });
    bool const questDropped = std::any_of(goes.dropped.begin(), goes.dropped.end(), [](Dropped const& dropped)
                                          { return dropped.kind == GoalKind::Quest && dropped.reason == SICK_REASON; });
    Add(checks, "repair: the sick bot is offered only the errand and the rest: the quest hub is dropped (sick)",
        onlyErrandAndRest && questDropped && Has(goes, GoalKind::SickWait) && Has(first, GoalKind::Quest),
        Summary(goes));
    Ranked const outside = Rank(handed, situation);
    Add(checks, "repair: the same repairer outside the bot's safe area is no errand: the bot rests (forced)",
        Top(outside) && Top(outside)->kind == GoalKind::SickWait && Top(outside)->forced &&
            !Has(outside, GoalKind::Errand),
        Summary(outside));
    Snapshot whole = worn(0, 90, 95, FLUSH);
    whole.sickMs = 60000;
    whole.sickErrandOpen = true;
    Ranked const idle = Rank(whole, inside);
    Option const* idleTop = Top(idle);
    Add(checks, "repair: a sick bot with nothing due rests (forced) and gets no errand",
        idleTop && idleTop->kind == GoalKind::SickWait && idleTop->forced && !Has(idle, GoalKind::Errand),
        Summary(idle));

    ReplanInput running;
    running.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
    Ranked const fresh = Rank(broken, situation);
    running.fresh = &fresh;
    running.delta.situation = true;
    Replan const switched = ReplanDecision(running);
    running.current = {GoalKind::Errand, 78, 0.0f, false, false};
    Replan const staying = ReplanDecision(running);
    Add(checks, "repair: a quest in progress is replaced by the due repair, the running repair stays",
        switched.verdict == ReplanVerdict::Switch && switched.reason == "repair" &&
            staying.verdict == ReplanVerdict::Stay,
        std::string(ReplanWord(switched.verdict)) + " " + switched.reason + " / " + ReplanWord(staying.verdict) + " " +
            staying.reason);
}

// NR3 (NR.4, stage 1): where a sick bot is safe (Upkeep::SafeAreas, as the map thread fills them), the sick gate of
// the goal model on those answers and the sick rest at a clear point
inline void SickSafeAreas(std::vector<Check>& checks)
{
    constexpr std::uint32_t STORMWIND = 1519;
    constexpr std::uint32_t LEVEL_ZONE = 44;  // a zone of the bot's level
    constexpr std::uint32_t SANCTUARY = 3703;
    auto const sickBot = [](std::uint8_t level)
    {
        Snapshot bot = Bot(level, FLUSH);
        bot.sickMs = 300000;
        bot.sickErrandOpen = true;
        return bot;
    };
    auto const city = [](std::uint32_t zone)
    {
        Upkeep::SafeAreas areas;
        areas.city = zone;
        return areas;
    };
    Upkeep::SafeAreas const nowhere;
    // The bot's situation as the map thread fills it: its own areas and those of the vendor's spot
    auto const placed = [](Situation situation, Upkeep::SafeAreas const& here, Upkeep::SafeAreas const& vendor)
    {
        bool const safe = Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, here, vendor);
        situation.bags.vendor.safe = safe;
        situation.bags.repairer.safe = safe;
        return situation;
    };
    auto const onlySafeKinds = [](Ranked const& ranked)
    {
        return std::all_of(ranked.options.begin(), ranked.options.end(),
                           [](Option const& option)
                           {
                               return option.kind == GoalKind::Errand || option.kind == GoalKind::SickWait ||
                                      option.kind == GoalKind::Hearth;
                           });
    };
    auto const droppedSick = [](Ranked const& ranked, GoalKind kind)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [kind](Dropped const& dropped)
                           { return dropped.kind == kind && dropped.reason == SICK_REASON; });
    };

    // The predicate's parts
    Add(checks,
        "safe: a hub of the other side is not safe, nor one without a flight master or an innkeeper, nor one "
        "with a member hostile to the bot; its own or a neutral hub with an inn is",
        !Upkeep::HubSafe(false, true, true, false) && !Upkeep::HubSafe(false, false, false, false) &&
            !Upkeep::HubSafe(false, false, true, true) && Upkeep::HubSafe(false, false, true, false) &&
            Upkeep::HostileMember(false, 0) && Upkeep::HostileMember(false, 1) && !Upkeep::HostileMember(false, 2),
        "");
    Add(checks,
        "safe: a civilian of the other side does not count against its hub, a guard does; the home's hub is safe "
        "with that guard",
        Upkeep::HubSafe(false, false, true, Upkeep::HostileMember(true, 0)) &&
            !Upkeep::HubSafe(false, false, true, Upkeep::HostileMember(false, 0)) &&
            Upkeep::HubSafe(true, false, true, Upkeep::HostileMember(false, 0)),
        "");
    Add(checks, "safe: an own capital and a sanctuary (zone or area) are cities, the other side's capital is not",
        Upkeep::SafeCity(STORMWIND, 0, true, false, false) == STORMWIND &&
            Upkeep::SafeCity(SANCTUARY, 0, false, true, false) == SANCTUARY &&
            Upkeep::SafeCity(LEVEL_ZONE, 7, false, false, true) == 7 && !Upkeep::SafeCity(1637, 0, false, false, false),
        "");
    Upkeep::SafeAreas hubA;
    hubA.hubs = {3};
    Upkeep::SafeAreas hubB;
    hubB.hubs = {4};
    Add(checks, "safe: a walk stays in one safe area; the stone needs only its end safe, a flight both ends",
        Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, hubA, hubA) &&
            !Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, hubA, hubB) &&
            !Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, city(STORMWIND), nowhere) &&
            Upkeep::SafeLeg(Upkeep::SafeLegKind::Hearthstone, nowhere, hubA) &&
            !Upkeep::SafeLeg(Upkeep::SafeLegKind::Flight, nowhere, hubA) &&
            Upkeep::SafeLeg(Upkeep::SafeLegKind::Flight, hubB, hubA),
        "");

    // A capital, a vendor stop due (full bags), no repair due: the errand (NE11 gave it rest)
    Situation base = Base();
    base.bags.sellableSlots = 10;
    base.bags.vendor = {77, 1.0f, false};
    base.spots = {Spot(11, 75.0f, 10.0f)};
    Snapshot full = sickBot(10);
    full.bagFree = 0;
    RoutePlan const nearRoute = NearRoute(full, base, 1500.0f, 200.0f, 20.0f);
    base.route = &nearRoute;
    Situation const capital = placed(base, city(STORMWIND), city(STORMWIND));
    Ranked const sells = Rank(full, capital);
    Option const* sellTop = Top(sells);
    Add(checks, "sick: in a capital with full bags (pressing) and no repair due the bot gets the errand, rest below it",
        sellTop && sellTop->kind == GoalKind::Errand && sellTop->reason.rfind("bags_full", 0) == 0 &&
            sellTop->level == NeedLevel::Pressing && !sellTop->forced && sells.sickGoal &&
            Has(sells, GoalKind::SickWait),
        Summary(sells));
    Add(checks, "sick: quest and grind options stay dropped while sick",
        onlySafeKinds(sells) && droppedSick(sells, GoalKind::Quest) &&
            (droppedSick(sells, GoalKind::Grind) || droppedSick(sells, GoalKind::Money)),
        Summary(sells));

    // A zone of its level outside every hub, a repair due 300 yd away: rest at the clear point recover walks it to
    Snapshot outside = sickBot(20);
    outside.hasHearthstone = false;
    outside.brokenItems = 1;
    outside.lowestDurabilityPercent = 0;
    outside.repairCheapest = 40;
    outside.position = {EASTERN, -9000.0f, -2000.0f, 50.0f};
    Place const clear{EASTERN, -9010.0f, -2004.0f, 51.0f};
    outside.sickRest = clear;
    Situation away = Base(20);
    away.bags.repairer = {78, WorldTravel::WalkMinutes(300.0f, 7.0f), true};
    away = placed(away, nowhere, city(STORMWIND));
    Ranked const rests = Rank(outside, away);
    Option const* restTop = Top(rests);
    bool const atClear =
        restTop && restTop->place.map == clear.map && restTop->place.x == clear.x && restTop->place.y == clear.y;
    Add(checks,
        "sick: outside every hub in a zone of its level the bot rests at a clear point, also with a repair due "
        "300 yd away",
        restTop && restTop->kind == GoalKind::SickWait && restTop->forced && atClear && !Has(rests, GoalKind::Errand) &&
            !rests.sickGoal,
        Summary(rests));

    // The same bot with its stone ready: the stone, then its errand at the inn
    Snapshot stone = outside;
    stone.hasHearthstone = true;
    stone.hearthCooldownMs = 0;
    stone.hearth = {EASTERN, -9460.0f, 42.0f, 0.0f};
    Ranked const hearths = Rank(stone, away);
    Option const* hearthTop = Top(hearths);
    Add(checks, "sick: the same bot with its hearthstone ready takes the stone to its errand",
        hearthTop && hearthTop->kind == GoalKind::Errand && hearthTop->reason == "sick_hearth" &&
            hearthTop->place.x == stone.hearth.x && hearthTop->place.y == stone.hearth.y && hearths.sickGoal,
        Summary(hearths));
    Snapshot cooling = stone;
    cooling.hearthCooldownMs = 600000;
    Snapshot sound = stone;
    sound.brokenItems = 0;
    sound.lowestDurabilityPercent = 100;
    Ranked const cooled = Rank(cooling, away);
    Ranked const nothing = Rank(sound, away);
    Add(checks, "sick: a stone on cooldown, no stone, or nothing due gives no way in: the bot rests",
        Top(cooled) && Top(cooled)->kind == GoalKind::SickWait && Top(cooled)->forced && Top(rests) &&
            Top(rests)->kind == GoalKind::SickWait && Top(nothing) && Top(nothing)->kind == GoalKind::SickWait,
        Summary(cooled) + " / " + Summary(nothing));
    auto const word = [](Snapshot const& bot) { return SickStoneWord(bot, FromTraits(bot)); };
    Add(checks, "sick: the row's stone word is no_stone without one", word(outside) == "no_stone", "");
    Add(checks, "sick: the row's stone word is cooling on cooldown", word(cooling) == "cooling", "");
    Add(checks, "sick: the row's stone word is nothing_due with sound gear and free bags", word(sound) == "nothing_due",
        "");
    Add(checks, "sick: the row's stone word is offered with a ready stone and a repair due",
        word(stone) == SICK_STONE_OFFERED, "");

    // Awareness AW38c, S1 to S5: a road, a safe hub that a quiet way on foot joins to the bot's place (a grave in the
    // open country). The map thread asks a hub when RoadAsked passes it and adds it when the way the search answers is
    // quiet (Awareness::QuietWalk); here that answer is the fact `quietWay`
    std::uint32_t const roadHub = hubA.hubs.front();
    auto const grave = [roadHub](bool quietWay, bool hubSafe, bool holdsBot, bool inOwnArea)
    {
        Upkeep::SafeAreas areas;
        if (Upkeep::RoadAsked(hubSafe, holdsBot, inOwnArea, true) && quietWay)
            areas.roads = {roadHub};
        return areas;
    };
    Upkeep::SafeAreas const road = grave(true, true, false, false);
    Situation const toHub = placed(away, road, hubA);
    Ranked const roadErrand = Rank(outside, toHub);
    Add(checks,
        "S1 road: a grave with a road to hub H is safe, its word is road, a stop in H is a safe foot leg and the "
        "sick gate passes the errand there",
        Upkeep::IsSafe(road) && std::string(Upkeep::SafeAreaWord(road)) == "road" &&
            Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, road, hubA) &&
            Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, hubA, road) && Top(roadErrand) &&
            Top(roadErrand)->kind == GoalKind::Errand && roadErrand.sickGoal && toHub.bags.repairer.safe,
        Summary(roadErrand));
    Situation const toOther = placed(away, road, hubB);
    Ranked const otherHub = Rank(outside, toOther);
    Add(checks, "S2 road: a stop in another hub is no safe foot leg; the bot rests",
        !Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, road, hubB) && !toOther.bags.repairer.safe &&
            !Has(otherHub, GoalKind::Errand) && Top(otherHub) && Top(otherHub)->kind == GoalKind::SickWait,
        Summary(otherHub));
    Add(checks, "S3 road: two places that each have a road to H share nothing",
        !Upkeep::ShareArea(road, road) && !Upkeep::SafeLeg(Upkeep::SafeLegKind::Foot, road, road), "");
    Ranked const roadWithoutRepairer = Rank(stone, toOther);
    Add(checks, "road: to a hub without a repairer the ready stone is offered",
        Top(roadWithoutRepairer) && Top(roadWithoutRepairer)->kind == GoalKind::Errand &&
            Top(roadWithoutRepairer)->reason == "sick_hearth",
        Summary(roadWithoutRepairer));
    Upkeep::SafeAreas const passable = grave(false, true, false, false);
    Ranked const stoneIn = Rank(stone, placed(away, passable, hubA));
    Ranked const roadNoStone = Rank(stone, toHub);
    Add(checks,
        "S4 road: without a road (the way passable) the grave is outside and the stone in is offered as today; with "
        "the road the errand in H comes first",
        !Upkeep::IsSafe(passable) && std::string(Upkeep::SafeAreaWord(passable)) == "outside" && Top(stoneIn) &&
            Top(stoneIn)->kind == GoalKind::Errand && Top(stoneIn)->reason == "sick_hearth" && Top(roadNoStone) &&
            Top(roadNoStone)->kind == GoalKind::Errand && Top(roadNoStone)->reason != "sick_hearth",
        Summary(stoneIn) + " / " + Summary(roadNoStone));
    Add(checks,
        "S5 road: RoadAsked is false for a hub that is not safe (a town of the other side), that holds the bot, that "
        "lies in the bot's own area or beyond the walk's reach",
        Upkeep::RoadAsked(Upkeep::HubSafe(false, false, true, false), false, false, true) &&
            !Upkeep::RoadAsked(Upkeep::HubSafe(false, true, true, false), false, false, true) &&
            !Upkeep::RoadAsked(true, true, false, true) && !Upkeep::RoadAsked(true, false, true, true) &&
            !Upkeep::RoadAsked(true, false, false, false) && !Upkeep::IsSafe(grave(true, false, false, false)) &&
            !Upkeep::IsSafe(grave(true, true, true, false)) && !Upkeep::IsSafe(grave(true, true, false, true)),
        "");

    // A healthy bot's options do not read the sick facts
    Snapshot healthy = full;
    healthy.sickMs = 0;
    healthy.sickErrandOpen = false;
    Ranked const plain = Rank(healthy, base);
    Ranked const flagged = Rank(healthy, capital);
    bool same = plain.options.size() == flagged.options.size() && plain.dropped.size() == flagged.dropped.size();
    for (std::size_t i = 0; same && i < plain.options.size(); ++i)
        same = SameTarget(plain.options[i], flagged.options[i]) &&
               plain.options[i].valuePerMinute == flagged.options[i].valuePerMinute;
    Add(checks, "sick: a healthy bot's options are unchanged by the safe-area facts", same && !plain.sickGoal,
        Summary(plain) + " / " + Summary(flagged));
}

// WN4: no option names the no-hub or no-camp marker (WN3's side fact: rows quest:4294967295). Searched over the
// bot's level and money, the route (none, a near route, a far one beside it) and a grind spot: every option of every
// ranking and every row word
// Economy EC11 (NR.4): a sick bot recover handed over uses its time on a lap or a fishing trip that starts no fight in
// its safe area (GatherNode::safe, SickSafeLap), instead of resting; every other lap stays dropped (sick)
inline void SickGatherFish(std::vector<Check>& checks)
{
    Snapshot sick = Bot(30, FLUSH);
    sick.sickMs = 60000;
    sick.sickErrandOpen = true;
    sick.hasHearthstone = false;
    sick.skills = {{HERBALISM, 60, 75}, {FISHING_SKILL, 100, 150}};
    Snapshot healthy = sick;
    healthy.sickMs = 0;
    healthy.sickErrandOpen = false;
    GatherNode lap;
    lap.id = 11;
    lap.skill = HERBALISM;
    lap.required = 50;
    lap.gatherMinutes = 10.0f;
    lap.copperWorth = 400.0f;
    lap.skillPoints = 2.0f;
    lap.stops = {11, 12, 13};
    GatherNode water;
    water.id = 40;
    water.skill = FISHING_SKILL;
    water.walkMinutes = 1.0f;
    water.gatherMinutes = 10.0f;
    water.copperWorth = 300.0f;
    water.skillPoints = 2.0f;
    // the level-30 bot's grey level is 22: creatures of 20 attack it not, 25 do
    SickStop const quiet{true, 20.0f, 0.0f};
    auto const marked = [](GatherNode node, std::vector<SickStop> const& stops)
    {
        node.safe = SickSafeLap(node, stops, 30);
        return node;
    };
    auto const ranked =
        [](Snapshot const& bot, std::vector<GatherNode> const& nodes, std::vector<GatherNode> const& waters)
    {
        Situation situation = Base(30);
        situation.nodes = nodes;
        situation.waters = waters;
        return Rank(bot, situation);
    };
    auto const droppedSick = [](Ranked const& from, GoalKind kind)
    {
        return std::any_of(from.dropped.begin(), from.dropped.end(), [kind](Dropped const& dropped)
                           { return dropped.kind == kind && dropped.reason == SICK_REASON; });
    };
    auto const goes = [](Ranked const& from, GoalKind kind)
    {
        Option const* top = Top(from);
        return top && top->kind == kind && !top->forced && from.sickGoal && Has(from, GoalKind::SickWait);
    };

    GatherNode safeWater = water;
    safeWater.safe = true;
    Ranked const fishes = ranked(sick, {}, {safeWater});
    Ranked const rests = ranked(sick, {}, {water});
    Add(checks,
        "sick EC11: a handed-over sick bot fishes at a spot in its safe area, the rest is the fallback; a spot outside "
        "it is dropped (sick) and the bot rests (mutant: AddWaters sets no sick facts)",
        goes(fishes, GoalKind::Fish) && droppedSick(rests, GoalKind::Fish) && Top(rests) &&
            Top(rests)->kind == GoalKind::SickWait && Top(rests)->forced,
        Summary(fishes) + " / " + Summary(rests));

    GatherNode const safeLap = marked(lap, {quiet, quiet, quiet});
    GatherNode const oneOutside = marked(lap, {quiet, {false, 20.0f, 0.0f}, quiet});
    GatherNode const notGrey = marked(lap, {quiet, {true, 25.0f, 0.0f}, quiet});
    GatherNode const elite = marked(lap, {quiet, {true, 20.0f, 0.2f}, quiet});
    GatherNode kills = lap;
    kills.stops = {11, Gather::StopKey(true, 12), 13};
    GatherNode const killLap = marked(kills, {quiet, quiet, quiet});
    GatherNode forcedKills = kills;
    forcedKills.safe = true;  // a fill's mistake: the model still never lets a fighting lap pass
    Ranked const gathers = ranked(sick, {safeLap}, {});
    Add(checks,
        "sick EC11: a lap whose stops all lie in the safe area among grey creatures is safe and taken while sick "
        "(mutant: AddNodes sets no sick facts)",
        safeLap.safe && goes(gathers, GoalKind::Gather), Summary(gathers));
    bool allDropped = true;
    std::string text;
    for (GatherNode const& node : {oneOutside, notGrey, elite, killLap, forcedKills})
    {
        Ranked const from = ranked(sick, {node}, {});
        allDropped = allDropped && droppedSick(from, GoalKind::Gather) && !Has(from, GoalKind::Gather) && Top(from) &&
                     Top(from)->kind == GoalKind::SickWait;
        text += (text.empty() ? "" : " / ") + Summary(from);
    }
    Add(checks,
        "sick EC11: a lap with one stop outside the safe area, one among creatures not grey, one with an elite near, "
        "one with a kill (even marked safe) is dropped (sick) and the bot rests",
        !oneOutside.safe && !notGrey.safe && !elite.safe && !killLap.safe && allDropped, text);

    // Control: a healthy bot's options do not read the sick facts
    Ranked const plain = ranked(healthy, {lap}, {water});
    Ranked const flagged = ranked(healthy, {safeLap}, {safeWater});
    Add(checks, "sick EC11: a healthy bot's laps and fishing are unchanged by the safe marks",
        SameList(plain, flagged) && Has(plain, GoalKind::Gather) && Has(plain, GoalKind::Fish) && !plain.sickGoal,
        Summary(plain) + " / " + Summary(flagged));
}

inline void Targets(std::vector<Check>& checks)
{
    std::size_t states = 0;
    std::size_t options = 0;
    std::string bad;
    constexpr std::uint32_t ROUTE_KINDS = 3;
    for (std::uint32_t const level : {10u, 30u})
        for (std::uint32_t const money : {0u, FLUSH})
            for (std::uint32_t routeKind = 0; routeKind < ROUTE_KINDS; ++routeKind)
                for (bool const spot : {false, true})
                {
                    Snapshot const bot = Bot(static_cast<std::uint8_t>(level), money);
                    Situation situation = Base(level);
                    RoutePlan route = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
                    if (routeKind == 2)
                    {
                        RoutePlan onward = SampleRoute(bot, 900.0f);
                        onward.orders.front().node = 9101;
                        onward.move.perMinute = 100.0f;
                        onward.move.contentMinutes = 30.0f;
                        route.farRoutes = {onward};
                    }
                    if (routeKind)
                        situation.route = &route;
                    if (spot)
                        situation.spots = {Spot(11, 75.0f, 10.0f)};
                    Ranked const ranked = Rank(bot, situation);
                    ++states;
                    std::string words;
                    for (Option const& option : ranked.options)
                    {
                        ++options;
                        words += ChoiceWord(option) + " ";
                        if (option.target == NO_HUB || option.target == NO_CAMP)
                            bad += " state " + std::to_string(states) + " " + ChoiceWord(option);
                    }
                    for (GoalLog::Row const& row : GoalLog::Rows(ranked))
                    {
                        words += row.choice + " ";
                        for (GoalLog::Alt const& alt : row.alternatives)
                            words += alt.choice + " ";
                    }
                    if (words.find("4294967295") != std::string::npos)
                        bad += " state " + std::to_string(states) + " words " + words;
                }
    Add(checks, "targets: no option or row names the no-hub or no-camp marker",
        states == 2 * 2 * ROUTE_KINDS * 2 && bad.empty() && options > 0,
        std::to_string(states) + " states, " + std::to_string(options) + " options" + bad);
}

// Questing WQ18a: the route's option (WQ.43 point 4)
inline void Routes(std::vector<Check>& checks)
{
    auto const has = [](Ranked const& ranked, auto const& test)
    { return std::any_of(ranked.options.begin(), ranked.options.end(), test); };
    auto const routeOf = [](Ranked const& ranked) -> Option const*
    {
        auto const it = std::find_if(ranked.options.begin(), ranked.options.end(), IsRoute);
        return it == ranked.options.end() ? nullptr : &*it;
    };
    Snapshot const bot = Bot(10, FLUSH);
    Situation questing = Base();
    RoutePlan const route = SampleRoute(bot);
    questing.route = &route;
    Ranked const routed = Goals::Rank(bot, questing);
    Option const* option = routeOf(routed);
    Add(checks, "route: one option of its own, named route_0, with the route's worth and minutes and no crowd factor",
        option && ChoiceWord(*option) == "quest:route_0" && option->reason == ROUTE_REASON &&
            option->expected == route.worth && option->minutes == route.minutes && option->crowd == 1.0f &&
            option->risk == 1.0f && option->place.x == route.orders.front().x,
        Summary(routed));
    {
        // Questing-3 QT8 (NR.4): a sick bot recover handed over takes a route built of safe hand-ins and takes
        // (safeVisits) past the sick gate; a route with field work is dropped there (sick) and the bot rests
        Snapshot sick = bot;
        sick.sickMs = 60000;
        sick.sickErrandOpen = true;
        RoutePlan safe = route;
        safe.safeVisits = true;
        Situation sickSafe = questing;
        sickSafe.route = &safe;
        Ranked const visits = Goals::Rank(sick, sickSafe);
        Option const* visit = routeOf(visits);
        Add(checks, "route: a sick bot's route of safe visits passes the sick gate, peaceful and in the safe area",
            visit && visit->peaceful && visit->safeStops && Has(visits, GoalKind::SickWait), Summary(visits));
        sickSafe.route = &route;
        Ranked const field = Goals::Rank(sick, sickSafe);
        bool const dropped = std::any_of(field.dropped.begin(), field.dropped.end(), [](Dropped const& one)
                                         { return one.kind == GoalKind::Quest && one.reason == SICK_REASON; });
        Add(checks,
            "route: a sick bot's route built without the safe test is dropped (sick): it rests (mutant: "
            "AddRoute marks every route)",
            !routeOf(field) && dropped && Top(field) && Top(field)->kind == GoalKind::SickWait, Summary(field));
    }

    RoutePlan const none;
    Situation empty = questing;
    empty.route = &none;
    Ranked const emptyRanked = Goals::Rank(bot, empty);
    Add(checks, "route: a route without an order is no option, the ranking that of no route (mutant: AddRoute unread)",
        !routeOf(emptyRanked) && SameRanked(emptyRanked, Goals::Rank(bot, Base())), Summary(emptyRanked));
    Situation dry = empty;
    dry.spots = {Spot(11, 75.0f, 10.0f)};
    Ranked const dryRanked = Goals::Rank(bot, dry);
    Add(checks, "route: a dry hub still ranks goals, a flush bot's route without an order beside a grind spot",
        dryRanked.ok && !routeOf(dryRanked) && Top(dryRanked), Summary(dryRanked));

    // Questing-3 QT3a (QT.31): the far route is an option of its own beside the near route, named by its far node, at
    // its move's worth per minute; of the far routes the best move is the one, a move worth nothing is none
    constexpr std::uint32_t FAR_NODE_A = 9101;
    constexpr std::uint32_t FAR_NODE_B = 9102;
    constexpr std::uint32_t FAR_NODE_C = 9103;
    auto const farRoute = [&bot](std::uint32_t node, float perMinute, float contentMinutes, float countedTrip)
    {
        RoutePlan plan = SampleRoute(bot, 900.0f);
        plan.orders.front().node = node;
        plan.orders.front().mapId = KALIMDOR;
        plan.orders.front().z = 12.0f;
        plan.move.zone = DARKSHORE;
        plan.move.tripMinutes = countedTrip * 2.0f;
        plan.move.countedTrip = countedTrip;
        plan.move.contentMinutes = contentMinutes;
        plan.move.perMinute = perMinute;
        return plan;
    };
    auto const isFar = [](Option const& one) { return IsRoute(one) && one.target != 0; };
    auto const farOf = [&isFar](Ranked const& ranked) -> Option const*
    {
        auto const it = std::find_if(ranked.options.begin(), ranked.options.end(), isFar);
        return it == ranked.options.end() ? nullptr : &*it;
    };
    RoutePlan withFar = route;
    withFar.farRoutes = {farRoute(FAR_NODE_A, 400.0f, 120.0f, 15.0f), farRoute(FAR_NODE_B, 600.0f, 60.0f, 10.0f),
                         farRoute(FAR_NODE_C, 0.0f, 0.0f, 5.0f)};
    Situation both = questing;
    both.route = &withFar;
    Ranked const bothRanked = Goals::Rank(bot, both);
    Option const* farOption = farOf(bothRanked);
    Option const* nearOption = routeOf(bothRanked);
    auto const farCount = std::count_if(bothRanked.options.begin(), bothRanked.options.end(), isFar);
    Add(checks,
        "far route (QT3a): one option of its own beside the near route, the best move's, named route_<node>, "
        "route_far on another map, its minutes the content's and the counted trip's at the move's worth per minute "
        "(mutant: the first far route, or none)",
        farOption && nearOption && nearOption->target == 0 && farCount == 1 &&
            ChoiceWord(*farOption) == "quest:route_9102" &&
            farOption->reason == std::string(ROUTE_FAR_REASON) + "_other_map" &&
            std::abs(farOption->minutes - 70.0f) < 0.01f && std::abs(farOption->valuePerMinute - 600.0f) < 0.01f &&
            farOption->place.map == KALIMDOR && farOption->place.z == 12.0f,
        Summary(bothRanked));
    RoutePlan farOnly;
    farOnly.farRoutes = withFar.farRoutes;
    Situation alone = questing;
    alone.route = &farOnly;
    Ranked const aloneRanked = Goals::Rank(bot, alone);
    RoutePlan worthless = route;
    worthless.farRoutes = {farRoute(FAR_NODE_C, 0.0f, 0.0f, 5.0f)};
    Situation noMove = questing;
    noMove.route = &worthless;
    Ranked const noMoveRanked = Goals::Rank(bot, noMove);
    Add(checks,
        "far route (QT3a): without a near order the far option stands alone; a far route whose move is worth "
        "nothing gives none (mutant: AddRoute returns before the far option)",
        farOf(aloneRanked) && farOf(aloneRanked)->target == FAR_NODE_B &&
            !has(aloneRanked, [](Option const& one) { return IsRoute(one) && one.target == 0; }) &&
            !farOf(noMoveRanked) && routeOf(noMoveRanked),
        Summary(aloneRanked) + " / " + Summary(noMoveRanked));
    // QT5a (QT.46 b): the explorer's factor picks the far route (400 x 1.6 over 600 x 1), the option's worth is the
    // move's without it
    RoutePlan explored = route;
    explored.farRoutes = {farRoute(FAR_NODE_A, 400.0f, 120.0f, 15.0f), farRoute(FAR_NODE_B, 600.0f, 60.0f, 10.0f)};
    explored.farRoutes[0].move.explorer = 1.6f;
    Situation exploring = questing;
    exploring.route = &explored;
    Ranked const exploredRanked = Goals::Rank(bot, exploring);
    Add(checks,
        "far route (QT5a): the explorer's factor chooses the far route, its option is worth the move's worth per "
        "minute without it (mutant: the pick by worth alone, or the worth times the factor)",
        farOf(exploredRanked) && farOf(exploredRanked)->target == FAR_NODE_A &&
            std::abs(farOf(exploredRanked)->valuePerMinute - 400.0f) < 0.01f,
        Summary(exploredRanked));
    if (farOption && nearOption)
    {
        // The margin is the only rule between the two (IsCurrent tells them apart by the far node), and another
        // far node is another goal: a current far goal missing from the ranking keeps its last rate
        CurrentGoal const onFar{GoalKind::Quest, FAR_NODE_B, farOption->valuePerMinute, false, true, TargetType::Route};
        CurrentGoal const onNear{GoalKind::Quest, 0, nearOption->valuePerMinute, false, false, TargetType::Route};
        Ranked same;
        same.ok = true;
        Option sameFar = *farOption;
        Option slightly = *farOption;
        slightly.target = FAR_NODE_A;
        slightly.valuePerMinute = farOption->valuePerMinute * 1.1f;
        same.options = {slightly, sameFar};
        Ranked moved = same;
        moved.options = {slightly};
        Ranked better = same;
        Option twice = slightly;
        twice.valuePerMinute = farOption->valuePerMinute * 2.0f;
        better.options = {twice};
        auto const decide = [](CurrentGoal const& current, Ranked const& fresh)
        {
            ReplanInput in;
            in.current = current;
            in.fresh = &fresh;
            in.delta.situation = true;
            return ReplanDecision(in);
        };
        Replan const keeps = decide(onFar, same);
        Replan const keepsMissing = decide(onFar, moved);
        Replan const leaves = decide(onFar, better);
        Replan const nearToFar = decide(onNear, bothRanked);
        Add(checks,
            "far route (QT3a): IsCurrent tells the near and the far route apart; a far goal stays against a far node "
            "worth 10 % more, present or missing from the ranking, and leaves for one worth twice; the near route "
            "worth more is no switch to the far one",
            IsCurrent(*farOption, onFar) && !IsCurrent(*nearOption, onFar) && IsCurrent(*nearOption, onNear) &&
                !IsCurrent(*farOption, onNear) && keeps.verdict == ReplanVerdict::Stay &&
                keepsMissing.verdict == ReplanVerdict::Stay && leaves.verdict == ReplanVerdict::Switch &&
                leaves.chosen && leaves.chosen->target == FAR_NODE_A && nearToFar.verdict == ReplanVerdict::Stay,
            std::string(ReplanWord(keeps.verdict)) + " " + ReplanWord(keepsMissing.verdict) + " " +
                ReplanWord(leaves.verdict) + " " + ReplanWord(nearToFar.verdict));
    }

    {
        constexpr std::uint32_t CLASS_QUEST = 630;
        constexpr std::uint32_t CLASS_CAMP = 77;
        ClassTrip trip;
        trip.quest = CLASS_QUEST;
        trip.camp = CLASS_CAMP;
        trip.place = {EASTERN, bot.position.x + 400.0f, bot.position.y, bot.position.z};
        trip.travelMinutes = 4.0f;
        trip.count = 1.0f;
        trip.bonus = ClassQuests::CLASS_BONUS_QUESTS;
        auto const lone = [](Option const& one)
        { return one.targetType == TargetType::Camp && one.target == CLASS_CAMP; };

        // Questing-3 QT5a part D (QT5-pingpong.md section 10): under routes the kept near route carries the class
        // quests its orders take: no trip for them, the class quest's worth over the route's minutes its bonus, and
        // the class quest's place in the order of kinds (QU37) ranks it above a grind earning more than the route's
        // own rate, as at the giver's camp; a bot running the grind takes it at a moment. A route that does not take
        // the quest leaves the trip, which wins
        Situation routed = Base();
        routed.routeMoves = true;
        routed.classBonus = {{CLASS_QUEST, ClassQuests::CLASS_BONUS_QUESTS}};
        routed.classTrips = {trip};
        routed.spots = {Spot(11, 75.0f, 10.0f)};
        RoutePlan taking = SampleRoute(bot, 120.0f);
        taking.orders.front().expected.push_back({CLASS_QUEST, ORDER_TAKE, 0});
        routed.route = &taking;
        Ranked const carried = Goals::Rank(bot, routed);
        RoutePlan const notTaking = SampleRoute(bot, 120.0f);
        routed.route = &notTaking;
        Ranked const tripRanked = Goals::Rank(bot, routed);
        auto const spotOf = [](Ranked const& ranked) -> Option const*
        {
            for (Option const& one : ranked.options)
                if (one.kind == GoalKind::Grind || one.kind == GoalKind::Money)
                    return &one;
            return nullptr;
        };
        Option const* const nearFirst = carried.options.empty() ? nullptr : &carried.options.front();
        Option const* const spot = spotOf(carried);
        Option const* const plainSpot = spotOf(tripRanked);
        Option const* const plainRoute = routeOf(tripRanked);
        bool replanTakes = false;
        if (spot)
        {
            ReplanInput in;
            in.current = {spot->kind, spot->target, spot->valuePerMinute, false, false, spot->targetType};
            in.fresh = &carried;
            in.delta.situation = true;
            Replan const taken = Goals::ReplanDecision(in);
            replanTakes = taken.verdict == ReplanVerdict::Switch && taken.chosen && IsRoute(*taken.chosen);
        }
        Add(checks,
            "class quest (QT5a D): under routes the near route that takes it carries it, first with the quest's worth "
            "over its minutes as its bonus and no trip beside it, though a grind earns more than its own rate; a bot "
            "running the grind takes it at a moment (QU37); a route that does not take it leaves the trip, which is "
            "first (mutant: takes() reading no order)",
            nearFirst && IsRoute(*nearFirst) && nearFirst->target == 0 && nearFirst->bonus > 0.0f &&
                !has(carried, lone) && spot && plainSpot && plainRoute &&
                plainSpot->valuePerMinute > plainRoute->valuePerMinute && replanTakes && has(tripRanked, lone) &&
                lone(tripRanked.options.front()) && plainRoute->bonus == 0.0f,
            Summary(carried) + " / " + Summary(tripRanked));

        // Planner 6 PZ1a: a held class step's own orders carry the rank as its take does; an order that takes it (a
        // group's route may) serves no bot that holds it
        Snapshot holder = bot;
        holder.quests = {{CLASS_QUEST, 0, {}}};
        auto const servedBy = [&](std::uint32_t objective)
        {
            RoutePlan serving = SampleRoute(bot, 120.0f);
            serving.orders.front().expected.push_back({CLASS_QUEST, objective, 1});
            routed.route = &serving;
            return Goals::Rank(holder, routed);
        };
        Ranked const field = servedBy(0);
        Ranked const handIn = servedBy(ORDER_HAND_IN);
        Ranked const take = servedBy(ORDER_TAKE);
        auto const carries = [&](Ranked const& ranked)
        {
            Option const* const route = routeOf(ranked);
            return route && route->bonus > 0.0f && IsRoute(ranked.options.front()) && !has(ranked, lone);
        };
        Add(checks,
            "class quest (PZ1a): the near route with a held class step's field or its hand-in carries it, first, no "
            "trip beside it; one that takes the held step carries nothing (mutant: takes() without the field)",
            carries(field) && carries(handIn) && !carries(take) && has(take, lone),
            Summary(field) + " / " + Summary(handIn) + " / " + Summary(take));
    }

    // Questing-3 QT5a part A (QT5-pingpong.md section 1): the six rankings of round 2's zone ping-pong with the near
    // route current (the far goal re-keyed on arrival): each stays at the default margin; with no current goal
    // (ApplyPlan's pick, before QT5a) five of them moved
    {
        struct Row
        {
            float stay;
            float move;
        };
        std::array<Row, 6> const rows{{{171.35f, 142.83f},
                                       {113.31f, 138.89f},
                                       {165.08f, 201.80f},
                                       {141.21f, 146.44f},
                                       {118.27f, 146.42f},
                                       {179.49f, 206.70f}}};
        std::size_t stays = 0;
        std::size_t frontMoves = 0;
        for (Row const& row : rows)
        {
            Option nearOption;
            nearOption.kind = GoalKind::Quest;
            nearOption.targetType = TargetType::Route;
            nearOption.valuePerMinute = row.stay;
            nearOption.minutes = 16.0f;
            Option farOption = nearOption;
            farOption.target = 4242;
            farOption.valuePerMinute = row.move;
            farOption.minutes = 90.0f;
            Ranked ranked;
            ranked.ok = true;
            ranked.options = row.move > row.stay ? std::vector<Option>{farOption, nearOption}
                                                 : std::vector<Option>{nearOption, farOption};
            frontMoves += ranked.options.front().target != 0 ? 1 : 0;
            ReplanInput in;
            in.current = {GoalKind::Quest, 0, row.stay, false, false, TargetType::Route};
            in.fresh = &ranked;
            in.delta.situation = true;
            stays += Goals::ReplanDecision(in).verdict == ReplanVerdict::Stay ? 1 : 0;
        }
        Add(checks,
            "far route (QT5a A): round 2's six rankings after arrival stay at the default margin with the near route "
            "current; ApplyPlan's pick without a current goal moved in five (mutant: the margin not applied)",
            stays == rows.size() && frontMoves == 5,
            std::to_string(stays) + " stay, " + std::to_string(frontMoves) + " front moves");
    }

    // PlanGoals: the build function; a route handed in is taken as it is
    std::uint32_t builds = 0;
    float pricedCopper = 0.0f;
    RouteBuild const build = [&](Snapshot const&, RouteContext const& context, Model const&, Situation const& situation)
    {
        ++builds;
        pricedCopper = context.weights.copper;
        RoutePlan made = SampleRoute(bot, 777.0f);
        made.walkCalls = static_cast<std::uint32_t>(situation.remembered.dry.size() + situation.remembered.shut.size());
        return made;
    };
    Situation job = Base();
    job.remembered = {{7}, {9}, {}, {}};
    GoalPlan const made = Goals::PlanGoals(bot, RouteContext{}, job, build);
    GoalPlan const again = Goals::PlanGoals(bot, RouteContext{}, job, build);
    std::uint32_t const builtTwice = builds;
    Option const* madeOption = routeOf(made.ranked);
    job.route = &route;
    GoalPlan const handed = Goals::PlanGoals(bot, RouteContext{}, job, build);
    std::uint32_t const builtHanded = builds;
    Add(checks,
        "route: PlanGoals builds the route, once, at the route weights' prices and with the situation's remembered "
        "nodes, and the plan carries it",
        builtTwice == 2 && pricedCopper == RouteWeightsFor(Prepare(bot, job)).copper && made.route.walkCalls == 2 &&
            made.route.worth == 777.0f && made.route.orders.size() == 1 && madeOption && madeOption->expected == 777.0f,
        Summary(made.ranked));
    Add(checks, "route: a route handed in is taken as it is, with no build",
        builtHanded == 2 && handed.route.worth == route.worth && routeOf(handed.ranked), Summary(handed.ranked));
    Add(checks, "route: the same input gives the same plan",
        SameRanked(made.ranked, again.ranked) && made.route.orders.size() == again.route.orders.size() &&
            made.route.worth == again.route.worth && SameRanked(routed, Goals::Rank(bot, questing)),
        Summary(again.ranked));

    // questing-3 QT26 (QT.9): the route of a poor bot and of a flush one weigh copper alike, at the band's exchange;
    // the need factor stays with the options about money
    float routeCopper = 0.0f;
    RouteBuild const priceOnly =
        [&](Snapshot const& planned, RouteContext const& context, Model const&, Situation const&)
    {
        routeCopper = context.weights.copper;
        return SampleRoute(planned, 777.0f);
    };
    Snapshot const poor = Bot(10, 10);
    Situation poorJob = Base();
    GoalPlan const poorPlan = Goals::PlanGoals(poor, RouteContext{}, poorJob, priceOnly);
    float const poorCopper = routeCopper;
    GoalPlan const flushPlan = Goals::PlanGoals(bot, RouteContext{}, poorJob, priceOnly);
    Model const poorModel = Prepare(poor, poorJob);
    float const flushFactor = Prepare(bot, poorJob).need.factor;
    Add(checks, "route: a poor and a flush bot's route weigh copper by the band's exchange, the same for both",
        !poorPlan.route.orders.empty() && !flushPlan.route.orders.empty() && poorCopper == poorModel.need.exchange &&
            routeCopper == poorCopper && poorModel.need.factor > flushFactor,
        "copper weight " + std::to_string(poorCopper) + " and " + std::to_string(routeCopper) + ", need factor " +
            std::to_string(poorModel.need.factor) + " (flush " + std::to_string(flushFactor) + ")");

    // QT26's exit: a bot short of its reserve keeps the route of a quest that pays money above a grind spot that earns
    // money (QU37: the quest goal before an interest; QT26 ranked the spot first), priced at the old copper weight (its
    // need factor: before) and at the new one (the exchange: after). Questing-4 QU38: a quest's money counts nothing,
    // so both prices give one worth
    QuestRecord paying;
    paying.id = 1;
    paying.level = 10;
    paying.xpBase = 840;
    paying.copperReward = 500;
    auto const worthAt = [&](float /*copper*/)
    { return Take::Worth(nullptr, paying, poor.level, 0, poor.race, poor.cls, 0, [](std::uint32_t) { return 0.0f; }); };
    float const before = worthAt(poorModel.need.factor);
    float const after = worthAt(RouteWeightsFor(poorModel).copper);
    constexpr std::uint32_t SHORT_SPOT = 31;
    Situation spotJob = Base();
    spotJob.spots = {Spot(SHORT_SPOT, 60.0f, 150.0f)};
    RoutePlan const beforeRoute = SampleRoute(poor, before);
    RoutePlan const afterRoute = SampleRoute(poor, after);
    spotJob.route = &beforeRoute;
    Ranked const beforeRanked = Goals::Rank(poor, spotJob);
    spotJob.route = &afterRoute;
    Ranked const afterRanked = Goals::Rank(poor, spotJob);
    auto const routeAboveSpot = [&](Ranked const& ranked)
    {
        std::size_t const spot =
            std::min(RankOf(ranked, GoalKind::Grind, SHORT_SPOT), RankOf(ranked, GoalKind::Money, SHORT_SPOT));
        auto const route = std::find_if(ranked.options.begin(), ranked.options.end(), IsRoute);
        return route != ranked.options.end() &&
               static_cast<std::size_t>(std::distance(ranked.options.begin(), route)) < spot;
    };
    Add(checks,
        "route: a bot short of its reserve keeps a money quest's route above a money spot, at the need factor's price "
        "(before) and at the exchange's (after), and the quest's money moves its worth at neither (QU38)",
        poorModel.need.shortOfReserve && routeAboveSpot(beforeRanked) && routeAboveSpot(afterRanked) &&
            after == before && after > 0.0f,
        "worth before " + std::to_string(before) + ", after " + std::to_string(after) +
            "; before: " + Summary(beforeRanked) + "; after: " + Summary(afterRanked));
}

// A test bot held from quests (TestConstraints noquest, Situation::questsHeld) is offered no quest goal: the route's
// option (questing WQ18a, WQL5b) is dropped by its kind as noquest, the rest stays
inline void HeldFromQuests(std::vector<Check>& checks)
{
    Snapshot const bot = Bot(10, FLUSH);
    Situation situation = Base();
    RoutePlan const route = SampleRoute(bot);
    situation.route = &route;
    situation.spots = {Spot(11, 75.0f, 10.0f)};
    Ranked const free = Rank(bot, situation);
    situation.questsHeld = true;
    Ranked const held = Rank(bot, situation);
    auto const heldWords = std::count_if(held.dropped.begin(), held.dropped.end(), [](Dropped const& dropped)
                                         { return dropped.kind == GoalKind::Quest && dropped.reason == "noquest"; });
    bool const offered = std::any_of(free.options.begin(), free.options.end(), [](Option const& one)
                                     { return IsRoute(one) && ChoiceWord(one) == "quest:route_0"; });
    Add(checks,
        "held from quests: a free bot is offered the route, a held one no quest goal, the route dropped as noquest and "
        "the rest kept (mutant: the gate keyed on a reason)",
        offered && !Has(held, GoalKind::Quest) && heldWords == 1 && !held.options.empty(), Summary(held));
}

// Questing only (questing WQ37, WQ.50 item 5): the keep list as the test's setting states it, written here and not
// read from the rule. Quests (the route, class quests), a move to another zone, rest,
// the hearthstone, a bag, an errand for full bags or a repair. Money is only strength's earning (SG8), not kept
inline bool QuestingKept(Option const& option)
{
    switch (option.kind)
    {
        case GoalKind::Quest:
        case GoalKind::MoveZone:
        case GoalKind::SickWait:
        case GoalKind::Hearth:
        case GoalKind::BuyBag:
            return true;
        case GoalKind::Errand:
            return option.reason == "bags_full" || option.reason == "bags_full_vendor_near" ||
                   option.reason == "repair";
        default:
            return false;
    }
}

// With the setting no option outside the keep list is ranked, and each one the same bot is ranked without it is named
// dropped as questing_only; over generated bots (money, wear, bags, questing inputs) that every
// forbidden kind is offered without the setting, and every kept one ranked with it, so the check is not vacuous. The
// model builds no TravelElsewhere option (only a bridge order sets one), so none is generated here
inline void QuestingOnly(std::vector<Check>& checks)
{
    constexpr std::size_t KINDS = static_cast<std::size_t>(GoalKind::Count);
    std::array<bool, KINDS> offered{};  // forbidden kinds ranked without the setting
    std::array<bool, KINDS> kept{};     // kinds ranked with it
    bool craftOffered = false;
    bool repairKept = false;
    bool keptOnly = true;
    bool named = true;
    std::string fault;
    std::uint32_t cases = 0;
    std::vector<GoalLog::Row> skippedRows;

    Snapshot const fisherBot = Bot(10, FLUSH);
    Weights const weights = FromTraits(fisherBot);
    Need const need = NeedFor(fisherBot, weights, ReserveAt(fisherBot.level), BandEarnCopperPerMinute(fisherBot.level));
    Fish::Fisher fisher;
    fisher.skill = 100;
    fisher.maxSkill = 150;
    fisher.poleHeld = true;
    fisher.rates.exchange = need.exchange;
    fisher.rates.factor = need.factor;
    fisher.rates.minuteValue = BAND_XP_PER_MINUTE[WorldTravel::LevelBand(fisherBot.level)];
    fisher.rates.cautionWeight = CautionWeight(weights);
    Fish::Water water;
    water.area = 40;
    water.baseSkill = 55;
    water.pools = 12;
    water.openYields = {{6291, 1.0, 0u, 1u, 0u}};
    water.poolYields = {{6359, 1.0, 0u, 4u, 0u}};
    GatherNode const fishing = Fish::TripOption(water, fisher, {}, true, {0, -9800.0f, 1820.0f, 0.0f}, 1.0f);
    GatherNode herb;
    herb.id = 81;
    herb.skill = HERBALISM;
    herb.required = 25;
    herb.walkMinutes = 0.5f;
    herb.copperWorth = 60.0f;

    for (std::uint32_t const money : {0u, 300u, FLUSH})
        for (int const worn : {0, 1, 2})  // none, a repair the gold pays, one it does not
            for (std::uint16_t const free : {std::uint16_t{8}, std::uint16_t{2}, std::uint16_t{0}})
                for (bool const questing : {true, false})  // the route, nothing to quest
                {
                    Snapshot bot = Bot(10, money);
                    bot.skills = {{HERBALISM, 40, 75}};
                    bot.bagFree = free;
                    bot.hearth = {1, 9950.0f, 2280.0f, 0.0f};  // Darnassus: a far bind
                    if (worn)
                    {
                        bot.durabilityPercent = 5;
                        bot.lowestDurabilityPercent = 0;
                        bot.brokenItems = 1;
                        bot.repairCheapest = worn == 1 ? 40 : FLUSH + 1;
                    }
                    Situation situation = Base();
                    RoutePlan const route = SampleRoute(bot);
                    if (questing)
                    {
                        situation.route = &route;
                        // The craft queue and the far bind outrank a grind: only beside the quest inputs
                        situation.stationCraft = {1000000.0f, 3.0f, 2.0f};
                        situation.inns = {{701, {EASTERN, -9460.0f, 20.0f, 0.0f}, 60.0f, true, false}};
                        situation.inns.front().rating = HOME_RATING_MIN;  // NQ1: quests call it back
                    }
                    situation.spots = {Spot(11, 150.0f, 10.0f), Spot(12, 45.0f, 50.0f)};
                    situation.nodes = {herb};
                    situation.waters = {fishing};
                    situation.bags.sellableSlots = 10;
                    situation.bags.vendor = {77, 1.0f, true};
                    situation.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}};
                    Ranked const off = Rank(bot, situation);
                    situation.questingOnly = true;
                    Ranked const on = Rank(bot, situation);
                    ++cases;
                    for (Option const& option : off.options)
                    {
                        if (QuestingKept(option))
                            continue;
                        offered[static_cast<std::size_t>(option.kind)] = true;
                        craftOffered = craftOffered || option.reason == "craft";
                        bool const dropped = std::any_of(on.dropped.begin(), on.dropped.end(),
                                                         [&option](Dropped const& entry)
                                                         {
                                                             return entry.kind == option.kind &&
                                                                    entry.target == option.target &&
                                                                    entry.reason == QUESTING_ONLY_REASON;
                                                         });
                        if (!dropped && named)
                        {
                            named = false;
                            fault += " not named: " + ChoiceWord(option) + " " + option.reason + ";";
                        }
                    }
                    for (Option const& option : on.options)
                    {
                        kept[static_cast<std::size_t>(option.kind)] = true;
                        repairKept = repairKept || (option.kind == GoalKind::Errand && option.reason == "repair");
                        if (!QuestingKept(option) && keptOnly)
                        {
                            keptOnly = false;
                            fault += " ranked: " + Summary(on) + ";";
                        }
                    }
                    if (skippedRows.empty() && !on.dropped.empty())
                    {
                        std::vector<GoalLog::Row> const rows = GoalLog::Rows(on);
                        if (rows.size() > 1)
                            skippedRows = rows;
                    }
                }

    std::string missing;
    for (GoalKind const kind : {GoalKind::Grind, GoalKind::Gather, GoalKind::Fish})
        if (!offered[static_cast<std::size_t>(kind)])
            missing += std::string(" offered ") + KindWord(kind);
    if (!craftOffered)
        missing += " offered craft";
    for (GoalKind const kind : {GoalKind::Quest, GoalKind::Hearth, GoalKind::BuyBag, GoalKind::Errand})
        if (!kept[static_cast<std::size_t>(kind)])
            missing += std::string(" kept ") + KindWord(kind);
    if (!repairKept)
        missing += " kept repair";
    Add(checks, "questing only: no forbidden option is ranked, each one is named dropped as questing_only",
        keptOnly && named, std::to_string(cases) + " bots;" + fault);
    Add(checks, "questing only: every forbidden kind is offered without the setting, every kept one ranked with it",
        missing.empty(), missing.empty() ? std::to_string(cases) + " bots" : missing);

    // The goal rows show the drop: one skipped:questing_only row after the ranking's, also after a none row when
    // the setting dropped every option; without drops there is none (LogRows: one row per ranking)
    bool const skipped = skippedRows.size() == 2 && skippedRows[1].choice == "skipped:questing_only" &&
                         skippedRows[1].reason == QUESTING_ONLY_REASON && skippedRows[1].value >= 1.0f &&
                         !skippedRows[1].alternatives.empty() &&
                         skippedRows[1].alternatives.size() <= GoalLog::ALTERNATIVES &&
                         skippedRows[1].alternatives[0].choice == LogWord(skippedRows[1].alternatives[0].choice);
    Snapshot const grinder = Bot(10, FLUSH);
    Situation only = Base();
    only.spots = {Spot(11, 75.0f, 10.0f)};
    only.questingOnly = true;
    Ranked const none = Rank(grinder, only);
    std::vector<GoalLog::Row> const noneRows = GoalLog::Rows(none);
    bool const noneSkipped = none.options.empty() && noneRows.size() == 2 && noneRows[0].choice == "none:0" &&
                             noneRows[1].choice == "skipped:questing_only" && noneRows[1].value == 1.0f &&
                             noneRows[1].alternatives.size() == 1 && noneRows[1].alternatives[0].choice == "grind:11";
    Add(checks, "questing only: the goal rows name the dropped options in a skipped:questing_only row",
        skipped && noneSkipped,
        std::to_string(skippedRows.size()) + " rows; only forbidden: " + Summary(none) + ", " +
            std::to_string(noneRows.size()) + " rows");
}

// Groups-2 GR1a (GR.3): a questing member's pressing need passes the group. A blocking repair ranks as for the bot
// alone, needs below pressing and the grind stay the group's and are named in one skipped:qgroup row
inline void QuestingMember(std::vector<Check>& checks)
{
    constexpr float RUN = 7.0f;
    Situation live = Base();
    FillErrandInputs(live, {{77, 60.0f, false}, {78, 400.0f, true}}, {}, RUN, 4);
    live.spots = {Spot(11, 75.0f, 10.0f)};
    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    auto const member = [](Snapshot bot)
    {
        bot.purpose = true;
        bot.purposeKind = PURPOSE_KIND_QUESTING;
        bot.purposeState = PURPOSE_READY;
        return bot;
    };
    auto const repairOf = [](Ranked const& ranked) -> Option const*
    {
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Errand && option.reason == "repair")
                return &option;
        return nullptr;
    };
    auto const droppedQgroup = [](Ranked const& ranked, GoalKind kind)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [kind](Dropped const& entry)
                           { return entry.kind == kind && entry.reason == QUESTING_GROUP_REASON; });
    };
    Ranked const alone = Rank(worn, live);
    Ranked const grouped = Rank(member(worn), live);
    Option const* const lone = repairOf(alone);
    Option const* const taken = repairOf(grouped);
    Add(checks, "questing member: a blocking repair ranks as for the bot alone",
        lone && taken && lone->target == taken->target && lone->level == taken->level &&
            lone->level >= NeedLevel::Pressing && lone->valuePerMinute == taken->valuePerMinute,
        Summary(alone) + " | " + Summary(grouped));
    Snapshot const sound = Bot(10, FLUSH);
    Ranked const soundAlone = Rank(sound, live);
    Ranked const soundGrouped = Rank(member(sound), live);
    bool const grindAlone = Has(soundAlone, GoalKind::Grind);
    Add(checks, "questing member: no pressing need, its grind stays the group's (dropped qgroup)",
        grindAlone && !Has(soundGrouped, GoalKind::Grind) && droppedQgroup(soundGrouped, GoalKind::Grind),
        Summary(soundGrouped));
    Snapshot bagless = Bot(10, FLUSH);
    bagless.bagFree = 0;
    Snapshot const baglessMember = member(bagless);
    Ranked const baglessRanked = Rank(baglessMember, live);
    bool const errandsLeft =
        std::none_of(baglessRanked.options.begin(), baglessRanked.options.end(),
                     [](Option const& option)
                     {
                         return (option.kind == GoalKind::Errand || option.kind == GoalKind::BuyBag) &&
                                option.level < NeedLevel::Pressing;
                     });
    Add(checks, "questing member: an errand below pressing stays the group's", errandsLeft, Summary(baglessRanked));
    std::vector<GoalLog::Row> const rows = GoalLog::Rows(soundGrouped);
    bool const row = rows.size() == 2 && rows[1].choice == "skipped:qgroup" &&
                     rows[1].reason == QUESTING_GROUP_REASON && rows[1].value >= 1.0f &&
                     !rows[1].alternatives.empty() && rows[1].alternatives[0].choice == "grind:11";
    std::vector<GoalLog::Row> const groupedRows = GoalLog::Rows(grouped);
    bool const quiet = std::none_of(groupedRows.begin(), groupedRows.end(),
                                    [](GoalLog::Row const& entry) { return entry.choice == "skipped:questing_only"; });
    Add(checks, "questing member: the goal rows name the group's options in one skipped:qgroup row", row && quiet,
        std::to_string(rows.size()) + " rows");
}

// Groups-2 GR14 (GR.7, plan 3.4): a company member starts nothing outside its company set (LeftToCompany): a grind
// and an errand below pressing are dropped with reason company and named in one skipped:company row; GR15: a blocking
// repair too (it is the member's wish until going: CompanyWishes); its share (the near route) is no outside option; a
// questing member is unchanged
inline void CompanyMember(std::vector<Check>& checks)
{
    constexpr float RUN = 7.0f;
    Situation live = Base();
    FillErrandInputs(live, {{77, 60.0f, false}, {78, 400.0f, true}}, {}, RUN, 4);
    live.spots = {Spot(11, 75.0f, 10.0f)};
    auto const company = [](Snapshot bot)
    {
        bot.purpose = true;
        bot.purposeKind = PURPOSE_KIND_COMPANY;
        bot.purposeState = PURPOSE_READY;
        return bot;
    };
    auto const dropped = [](Ranked const& ranked, GoalKind kind, char const* reason)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [kind, reason](Dropped const& entry)
                           { return entry.kind == kind && std::string_view(entry.reason) == reason; });
    };
    Snapshot const sound = Bot(10, FLUSH);
    Ranked const alone = Rank(sound, live);
    Ranked const member = Rank(company(sound), live);
    bool const outsideGone =
        std::all_of(member.options.begin(), member.options.end(), [](Option const& option)
                    { return option.kind == GoalKind::Quest || option.kind == GoalKind::SickWait; });
    Add(checks, "company member: a grind is outside the company set (dropped company)",
        Has(alone, GoalKind::Grind) && !Has(member, GoalKind::Grind) &&
            dropped(member, GoalKind::Grind, COMPANY_REASON) && outsideGone,
        Summary(member));
    Snapshot bagless = Bot(10, FLUSH);
    bagless.bagFree = 0;
    Ranked const baglessRanked = Rank(company(bagless), live);
    bool const errandsLeft =
        std::none_of(baglessRanked.options.begin(), baglessRanked.options.end(),
                     [](Option const& option)
                     {
                         return (option.kind == GoalKind::Errand || option.kind == GoalKind::BuyBag) &&
                                option.level < NeedLevel::Pressing;
                     });
    Add(checks, "company member: an errand below pressing is outside the company set", errandsLeft,
        Summary(baglessRanked));
    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Ranked const wornRanked = Rank(company(worn), live);
    bool const repairs = std::any_of(wornRanked.options.begin(), wornRanked.options.end(), [](Option const& option)
                                     { return option.kind == GoalKind::Errand && option.reason == "repair"; });
    Add(checks, "company member: a blocking repair is outside until its wish goes (GR15)",
        !repairs && dropped(wornRanked, GoalKind::Errand, COMPANY_REASON), Summary(wornRanked));
    std::vector<GoalLog::Row> const rows = GoalLog::Rows(member);
    bool const row = std::any_of(rows.begin(), rows.end(), [](GoalLog::Row const& entry)
                                 { return entry.choice == "skipped:company" && entry.reason == COMPANY_REASON; });
    Snapshot questing = sound;
    questing.purpose = true;
    questing.purposeKind = PURPOSE_KIND_QUESTING;
    questing.purposeState = PURPOSE_READY;
    Ranked const grouped = Rank(questing, live);
    bool const groupKept =
        dropped(grouped, GoalKind::Grind, QUESTING_GROUP_REASON) && !dropped(grouped, GoalKind::Grind, COMPANY_REASON);
    Add(checks, "company member: one skipped:company row; a questing member's drops stay qgroup", row && groupKept,
        std::to_string(rows.size()) + " rows | " + Summary(grouped));
    Option share;
    share.kind = GoalKind::Quest;
    share.targetType = TargetType::Route;
    share.reason = ROUTE_REASON;
    Option farRoute = share;
    farRoute.reason = std::string(ROUTE_FAR_REASON) + "_zone";
    Add(checks, "company member: its share is the company set, a far route is outside",
        CompanyRules::CompanySet(CompanyOptionOf(share)) && !CompanyRules::CompanySet(CompanyOptionOf(farRoute)), "");
}

// Groups-2 GR15 (GR.9, plan 3.3): the hash of CompanyWishes' lone and questing ranks at 473773755 (GR14a), before the
// wishes: a lone bot's and a questing member's plans hash the same after them
constexpr std::uint64_t WISHES_UNCHANGED_HASH = 0x3e88e113007421d5ull;

// Groups-2 GR15 (GR.9, plan 3.3, 3.5): a company member's first-ranked outside option is published as its wish when
// it ranks before every kept option (Ranked::wish), by what it is (WantOf); an own need whose wish is going passes the
// company gate (Situation::wishGoing); a lone bot's and a questing member's ranks are those of before (hash)
inline void CompanyWishes(std::vector<Check>& checks)
{
    constexpr float RUN = 7.0f;
    std::uint64_t hash = 14695981039346656037ull;
    auto const mix = [&hash](std::uint64_t value)
    {
        for (int i = 0; i < 8; ++i)
            hash = (hash ^ ((value >> (8 * i)) & 0xFF)) * 1099511628211ull;
    };
    auto const text = [&mix](std::string const& word)
    {
        mix(word.size());
        for (char const c : word)
            mix(static_cast<unsigned char>(c));
    };
    auto const real = [&mix](float value) { mix(static_cast<std::uint64_t>(std::llround(value * 1000.0))); };
    std::size_t ranks = 0;
    for (bool const routed : {false, true})
        for (std::uint8_t const level : {std::uint8_t{10}, std::uint8_t{20}})
            for (std::uint32_t const money : {0u, 300u, FLUSH})
                for (std::uint16_t const free : {std::uint16_t{8}, std::uint16_t{0}})
                    for (bool const worn : {false, true})
                        for (bool const questing : {false, true})
                        {
                            Snapshot bot = Bot(level, money);
                            bot.bagFree = free;
                            if (worn)
                            {
                                bot.durabilityPercent = 5;
                                bot.lowestDurabilityPercent = 0;
                                bot.brokenItems = 1;
                                bot.repairCheapest = 40;
                            }
                            if (questing)
                            {
                                bot.purpose = true;
                                bot.purposeKind = PURPOSE_KIND_QUESTING;
                                bot.purposeState = PURPOSE_READY;
                            }
                            Situation situation = Base(level);
                            FillErrandInputs(situation, {{77, 60.0f, false}, {78, 400.0f, true}}, {}, RUN, 4);
                            situation.spots = {Spot(11, 75.0f, 10.0f)};
                            RoutePlan const nearRoute = NearRoute(bot, situation, 1500.0f, 200.0f, 20.0f);
                            if (routed)
                                situation.route = &nearRoute;
                            Ranked const ranked = Rank(bot, situation);
                            ++ranks;
                            mix(ranked.ok);
                            mix(ranked.considered);
                            for (Option const& option : ranked.options)
                            {
                                mix(static_cast<std::uint64_t>(option.kind));
                                mix(option.target);
                                mix(static_cast<std::uint64_t>(option.targetType));
                                text(option.reason);
                                real(option.value);
                                real(option.valuePerMinute);
                                mix(static_cast<std::uint64_t>(option.level));
                            }
                            for (Dropped const& entry : ranked.dropped)
                            {
                                mix(static_cast<std::uint64_t>(entry.kind));
                                mix(entry.target);
                                text(entry.reason);
                            }
                        }
    char hex[32];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    Add(checks, "company wishes: a lone bot's and a questing member's ranks are those of before (hash)",
        hash == WISHES_UNCHANGED_HASH && ranks == 96, std::string(hex) + " over " + std::to_string(ranks) + " ranks");

    auto const company = [](Snapshot bot)
    {
        bot.purpose = true;
        bot.purposeKind = PURPOSE_KIND_COMPANY;
        bot.purposeState = PURPOSE_READY;
        return bot;
    };
    Situation live = Base();
    FillErrandInputs(live, {{77, 60.0f, false}, {78, 400.0f, true}}, {}, RUN, 4);
    live.spots = {Spot(11, 75.0f, 10.0f)};
    Snapshot const sound = Bot(10, FLUSH);
    Ranked const alone = Rank(sound, live);
    Ranked const member = Rank(company(sound), live);
    bool const grindFirst = !alone.options.empty() && alone.options.front().kind == GoalKind::Grind;
    Add(checks, "company wishes: the first-ranked outside option (a grind) is the member's wish, wanted as other",
        grindFirst && member.wish && member.wish->kind == GoalKind::Grind &&
            WantOf(*member.wish) == CompanyRules::Want::Other,
        Summary(alone) + " | wish " + (member.wish ? KindWord(member.wish->kind) : "none"));

    Situation routed = live;
    RoutePlan const nearRoute = NearRoute(sound, routed, 1500.0f, 200.0f, 20.0f);
    routed.route = &nearRoute;
    Ranked const shared = Rank(company(sound), routed);
    bool const shareFirst =
        !shared.options.empty() && CompanyRules::CompanySet(CompanyOptionOf(shared.options.front()));
    Add(checks, "company wishes: an outside option behind the share is no wish", shareFirst && !shared.wish,
        Summary(shared));

    Snapshot worn = Bot(10, FLUSH);
    worn.durabilityPercent = 5;
    worn.lowestDurabilityPercent = 0;
    worn.brokenItems = 1;
    worn.repairCheapest = 40;
    Ranked const wished = Rank(company(worn), live);
    bool const repairWish = wished.wish && wished.wish->kind == GoalKind::Errand && wished.wish->reason == "repair" &&
                            wished.wish->level == NeedLevel::Blocking &&
                            WantOf(*wished.wish) == CompanyRules::Want::Errand;
    Situation going = live;
    going.wishGoing.kind = GoalKind::Errand;
    going.wishGoing.reason = "repair";
    Ranked const goes = Rank(company(worn), going);
    bool const repairs = std::any_of(goes.options.begin(), goes.options.end(), [](Option const& option)
                                     { return option.kind == GoalKind::Errand && option.reason == "repair"; });
    Situation otherGoing = live;
    otherGoing.wishGoing.kind = GoalKind::Errand;
    otherGoing.wishGoing.reason = "bags_full";
    Ranked const other = Rank(company(worn), otherGoing);
    bool const otherRepairs = std::any_of(other.options.begin(), other.options.end(), [](Option const& option)
                                          { return option.kind == GoalKind::Errand && option.reason == "repair"; });
    Add(checks, "company wishes: a blocking repair is the wish; going, it passes the gate; another need's going not",
        repairWish && repairs && !otherRepairs,
        (wished.wish ? wished.wish->reason : std::string("none")) + " | " + Summary(goes));

    auto const want = [](GoalKind kind, std::string reason = "", TargetType type = TargetType::Default)
    {
        Option option;
        option.kind = kind;
        option.reason = std::move(reason);
        option.targetType = type;
        return WantOf(option);
    };
    auto const stoneWant = [](ErrandPurpose purpose)
    {
        Option option;
        option.kind = GoalKind::Errand;
        option.SetErrand(purpose);
        return WantOf(option);
    };
    using CompanyRules::Want;
    bool const table =
        want(GoalKind::Errand, "repair") == Want::Errand && want(GoalKind::BuyBag) == Want::Errand &&
        stoneWant(ErrandPurpose::BoundHearth) == Want::Errand && want(GoalKind::Hearth, "home") == Want::Hearth &&
        stoneWant(ErrandPurpose::SickHearth) == Want::Hearth &&
        want(GoalKind::Quest, ClassQuests::REASON_WORD) == Want::ClassQuest &&
        want(GoalKind::Quest, "class_quest_other_map") == Want::ClassQuest &&
        want(GoalKind::Quest, "route_far_other_map", TargetType::Route) == Want::Other &&
        want(GoalKind::Join, "offer") == Want::Offer && want(GoalKind::Dungeon) == Want::Purpose &&
        want(GoalKind::EliteQuest) == Want::Purpose && want(GoalKind::Grind) == Want::Other &&
        want(GoalKind::Gather) == Want::Other && want(GoalKind::Fish) == Want::Other &&
        want(GoalKind::Objective) == Want::Other && want(GoalKind::MoveZone) == Want::Other &&
        want(GoalKind::TravelElsewhere) == Want::Other &&
        want(GoalKind::Quest, ROUTE_FAR_REASON, TargetType::Route) == Want::Other &&
        want(GoalKind::Quest, ROUTE_REASON, TargetType::Route) == Want::None && want(GoalKind::SickWait) == Want::None;
    Add(checks, "company wishes: an outside option by what it is (WantOf)", table, "");

    // GC23 (GC.16): a class quest on another map is the member's wish, and passes the gate once that wish is going
    constexpr std::uint32_t FAR_CLASS_QUEST = 630;
    constexpr std::uint32_t FAR_CLASS_CAMP = 77;
    ClassTrip farTrip;
    farTrip.quest = FAR_CLASS_QUEST;
    farTrip.camp = FAR_CLASS_CAMP;
    farTrip.place = {sound.position.map + 1, 0.0f, 0.0f, 0.0f};
    farTrip.travelMinutes = 15.0f;
    farTrip.count = 1.0f;
    farTrip.bonus = ClassQuests::CLASS_BONUS_QUESTS;
    Situation farClass = Base();
    farClass.classBonus = {{FAR_CLASS_QUEST, ClassQuests::CLASS_BONUS_QUESTS}};
    farClass.classTrips = {farTrip};
    auto const farClassIn = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(),
                           [](Option const& option) { return option.reason == "class_quest_other_map"; });
    };
    Ranked const farAlone = Rank(sound, farClass);
    Ranked const farMember = Rank(company(sound), farClass);
    Situation farGoing = farClass;
    farGoing.wishGoing.kind = GoalKind::Quest;
    farGoing.wishGoing.reason = "class_quest_other_map";
    Ranked const farGoes = Rank(company(sound), farGoing);
    Add(checks, "company wishes: a class quest on another map is the wish; it passes the gate once going, not before",
        farClassIn(farAlone) && !farClassIn(farMember) && farMember.wish &&
            farMember.wish->reason == "class_quest_other_map" && WantOf(*farMember.wish) == Want::ClassQuest &&
            farClassIn(farGoes),
        Summary(farAlone) + " | " + Summary(farMember) + " | " + Summary(farGoes));

    // GC5 (GR.23): a sick member's stone home is its wish (hearth) before it goes; a lone sick bot keeps it
    Snapshot sick = worn;
    sick.sickMs = 60000;
    sick.sickErrandOpen = true;
    auto const stone = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(),
                           [](Option const& option) { return option.reason == "sick_hearth"; });
    };
    // No errand in reach: the sick bot's one way to one is its stone
    Situation const nowhere = Base();
    Ranked const sickAlone = Rank(sick, nowhere);
    Ranked const sickMember = Rank(company(sick), nowhere);
    Situation stoneGoing = nowhere;
    stoneGoing.wishGoing.kind = GoalKind::Errand;
    stoneGoing.wishGoing.reason = "sick_hearth";
    Ranked const sickGoes = Rank(company(sick), stoneGoing);
    Add(checks, "company wishes: a sick member ranks no stone before its wish goes (the wish is hearth)",
        stone(sickAlone) && !stone(sickMember) && sickMember.wish && sickMember.wish->reason == "sick_hearth" &&
            WantOf(*sickMember.wish) == CompanyRules::Want::Hearth && stone(sickGoes),
        Summary(sickAlone) + " | " + Summary(sickMember) + " | " + Summary(sickGoes));
}

// Groups-2 GR16d: a test's noquest holds the quest goals a company member would choose, never its share (the way to
// its person: wish-errand's return after its errand); a questing member's share stays held
inline void CompanyShareHeld(std::vector<Check>& checks)
{
    Snapshot const sound = Bot(10, FLUSH);
    Situation held = Base();
    RoutePlan const nearRoute = NearRoute(sound, held, 1500.0f, 200.0f, 20.0f);
    held.route = &nearRoute;
    held.questsHeld = true;
    Snapshot company = sound;
    company.purpose = true;
    company.purposeKind = PURPOSE_KIND_COMPANY;
    company.purposeState = PURPOSE_READY;
    Snapshot questing = company;
    questing.purposeKind = PURPOSE_KIND_QUESTING;
    Ranked const member = Rank(company, held);
    Ranked const grouped = Rank(questing, held);
    bool const kept = std::any_of(member.options.begin(), member.options.end(), [](Option const& option)
                                  { return CompanyRules::CompanySet(CompanyOptionOf(option)); });
    bool const groupHeld = std::none_of(grouped.options.begin(), grouped.options.end(),
                                        [](Option const& option) { return option.kind == GoalKind::Quest; });
    Add(checks, "company member: noquest keeps its share (its way to its person); a questing member's is held",
        kept && groupHeld, Summary(member) + " | " + Summary(grouped));
}

// NR14 (NR.14): riding, class training or a hunter's pet that upkeep's need rules make due and the gold pays is an
// errand goal of its own, through NeedBridge as the planner's job fills it. The rule is upkeep's (R1): the goal model
// offers what the needs list says and ranks it as the due repair
inline void OwnStops(std::vector<Check>& checks)
{
    constexpr std::uint32_t CLASS_TRAINER = 911;
    constexpr std::uint32_t RIDING_TRAINER = 4732;
    constexpr std::uint32_t MOUNT_VENDOR = 384;
    constexpr std::uint32_t BEAST = 2956;
    constexpr std::uint32_t GUILD_KEEPER = 4974;
    constexpr std::uint32_t TAME_BEAST = 1515;
    constexpr std::uint32_t RIDING_PRICE = 40000;
    constexpr std::uint32_t SPELL_PRICE = 100;
    constexpr float WALK = 6.0f;
    constexpr float FAR_WALK = 45.0f;
    using UpkeepNeeds::Need;
    using UpkeepNeeds::NeedOrder;
    auto const riding = [](std::uint64_t funded, std::uint32_t trainer)
    {
        Need need;
        need.order = NeedOrder::Riding;
        need.kind = UpkeepKind::Riding;
        need.copper = RIDING_PRICE;
        need.funded = funded;
        need.due = true;
        need.trainer = trainer;
        need.vendor = MOUNT_VENDOR;
        return need;
    };
    // NQ7: pressing with TRAIN_PRESSING abilities waiting, else one waiting (wanted)
    auto const training = [](std::uint64_t funded, bool pressing)
    {
        Need need;
        need.order = NeedOrder::Training;
        need.kind = UpkeepKind::TrainerSpell;
        need.copper = SPELL_PRICE * 3;
        need.cheapest = SPELL_PRICE;
        need.funded = funded;
        need.units = pressing ? UpkeepNeeds::TRAIN_PRESSING : 1;
        need.due = pressing;
        need.trainer = CLASS_TRAINER;
        return need;
    };
    Place const spawn{EASTERN, -9300.0f, 150.0f, 50.0f};
    auto const pet = [&spawn]()
    {
        Need need;
        need.order = NeedOrder::Pet;
        need.kind = UpkeepKind::Pet;
        need.item = TAME_BEAST;
        need.due = true;
        need.beast = BEAST;
        need.beastAt = spawn;
        return need;
    };
    // The situation the job fills: the needs through the bridge, the stops' walks as the map thread gives them
    auto const filled = [](Situation situation, std::vector<Need> const& list, bool safe = false)
    {
        UpkeepNeeds::NeedList needs;
        needs.needs = list;
        NeedBridge::Fill(situation, NeedBridge::InputsOf(needs));
        for (OwnStop* stop : {&situation.training, &situation.riding, &situation.pet})
        {
            stop->walkMinutes = WALK;
            stop->safe = safe;
        }
        return situation;
    };
    auto const errands = [](Ranked const& ranked)
    {
        return std::count_if(ranked.options.begin(), ranked.options.end(),
                             [](Option const& option) { return option.kind == GoalKind::Errand; });
    };
    auto const dropped = [](Ranked const& ranked, char const* reason)
    {
        return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [reason](Dropped const& drop)
                           { return drop.kind == GoalKind::Errand && drop.target == BEAST && drop.reason == reason; });
    };

    // Riding at 20 and at 40, the gold paying the rank and its mount, beside a good near route: the
    // trip is offered, due, and ranks over the quests (the reading NR14 asks for: once it is affordable, always)
    bool ridingWins = true;
    std::string ridingDetail;
    for (std::uint8_t const level : {20, 40})
    {
        Snapshot const bot = Bot(level, RIDING_PRICE * 2);
        Situation base = Base(level);
        RoutePlan const nearRoute = NearRoute(bot, base, 400.0f * level, 2000.0f, 20.0f);
        base.route = &nearRoute;
        Ranked const ranked = Rank(bot, filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)}));
        Option const* top = Top(ranked);
        ridingWins = ridingWins && TopIs(ranked, GoalKind::Errand, RIDING_TRAINER, "riding") &&
                     top->level >= NeedLevel::Pressing && top->peaceful && Has(ranked, GoalKind::Quest);
        ridingDetail += std::to_string(level) + ": " + Summary(ranked) + "; ";
    }
    Add(checks,
        "own stop (NR14): riding due and affordable at 20 and 40 is offered the trip to its trainer, due, over the "
        "quests",
        ridingWins, ridingDetail);

    Snapshot const bot = Bot(20, RIDING_PRICE * 2);
    Situation base = Base(20);
    RoutePlan const nearRoute = NearRoute(bot, base, 8000.0f, 2000.0f, 20.0f);
    base.route = &nearRoute;
    Ranked const shortRide = Rank(bot, filled(base, {riding(RIDING_PRICE - 1, RIDING_TRAINER)}));
    Ranked const mountOnly = Rank(bot, filled(base, {riding(RIDING_PRICE, 0)}));
    Add(checks,
        "own stop: riding whose funded share does not pay it whole (RidingErrandDue) is offered no trip; a known "
        "rank's trip goes to its mount vendor",
        !Has(shortRide, GoalKind::Errand) && TopIs(mountOnly, GoalKind::Errand, MOUNT_VENDOR, "riding"),
        Summary(shortRide) + " / " + Summary(mountOnly));

    Ranked const train = Rank(bot, filled(base, {training(SPELL_PRICE, true)}));
    Situation const unpaid = filled(base, {training(SPELL_PRICE - 1, true)});
    Ranked const trainShort = Rank(bot, unpaid);
    Ranked const notDue = Rank(bot, filled(base, {training(SPELL_PRICE * 3, false)}));
    Add(checks,
        "own stop: class training pressing and paid (TrainingLevel) is offered the trip to the trainer; short of the "
        "cheapest spell or only wanted (one ability waiting), none",
        TopIs(train, GoalKind::Errand, CLASS_TRAINER, "training") && Top(train)->level >= NeedLevel::Pressing &&
            !Has(trainShort, GoalKind::Errand) && !Has(notDue, GoalKind::Errand),
        Summary(train) + " / " + Summary(trainShort) + " / " + Summary(notDue));

    // The trip's worth is upkeep's verdict, not a threshold of the goal model: a far trainer is offered as a near one,
    // a stop the map thread knows no walk to is not
    Situation distant = filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)});
    distant.riding.walkMinutes = FAR_WALK;
    Situation unknown = distant;
    unknown.riding.walkMinutes = -1.0f;
    Ranked const farRanked = Rank(bot, distant);
    Ranked const unknownRanked = Rank(bot, unknown);
    Add(checks,
        "own stop: the worth is upkeep's (R1): a trainer 45 minutes away is still the due trip, one without a known "
        "walk is none",
        TopIs(farRanked, GoalKind::Errand, RIDING_TRAINER, "riding") && Top(farRanked)->level >= NeedLevel::Pressing &&
            !Has(unknownRanked, GoalKind::Errand),
        Summary(farRanked) + " / " + Summary(unknownRanked));

    // Training and riding both due: one errand option, named by training (the needs' fixed order), both in its worth
    Ranked const both = Rank(bot, filled(base, {training(SPELL_PRICE, true), riding(RIDING_PRICE, RIDING_TRAINER)}));
    Ranked const one = Rank(bot, filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)}));
    bool const twoWorth = Top(both) && Top(one) && std::abs(Top(both)->expected - 2.0f * Top(one)->expected) < 0.01f;
    Add(checks, "own stop: training and riding due make one errand named by training, both in its worth",
        TopIs(both, GoalKind::Errand, CLASS_TRAINER, "training") && errands(both) == 1 && twoWorth, Summary(both));

    // Full bags with riding due: still one errand, the sale names it; the trip takes the trainer if it passes, the next
    // plan names riding. One due option, so a due current is it (ReplanDecision)
    Snapshot full = bot;
    full.bagFree = 0;
    Situation bags = filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)});
    bags.bags.sellableSlots = 10;
    bags.bags.vendor = {77, 1.0f, true};
    Ranked const sale = Rank(full, bags);
    Add(checks, "own stop: full bags with riding due make one due errand, named by the sale",
        errands(sale) == 1 && Top(sale) && Top(sale)->kind == GoalKind::Errand && Top(sale)->target == 77 &&
            Top(sale)->level >= NeedLevel::Pressing,
        Summary(sale));

    // A hunter without a pet: the tame trip to the beast's spawn, which fights (not peaceful). A sick bot handed over
    // in its safe area is not offered it, nor one under a test's nofight; both drops name the beast
    Snapshot const hunter = Bot(10, 5000);
    Situation const tame = filled(Base(10), {pet()}, true);
    Ranked const tamed = Rank(hunter, tame);
    Option const* tameTop = Top(tamed);
    Snapshot sickHunter = hunter;
    sickHunter.sickMs = 60000;
    sickHunter.sickErrandOpen = true;
    Situation sickTame = tame;
    Ranked const sickRanked = Rank(sickHunter, sickTame);
    Situation held = tame;
    held.fightsHeld = true;
    Ranked const heldRanked = Rank(hunter, held);
    Add(checks,
        "own stop: a hunter without a pet is offered the tame trip (not peaceful), not while sick and not under "
        "nofight",
        TopIs(tamed, GoalKind::Errand, BEAST, "pet") && tameTop->level >= NeedLevel::Pressing && !tameTop->peaceful &&
            tameTop->place.x == spawn.x && !Has(sickRanked, GoalKind::Errand) && dropped(sickRanked, SICK_REASON) &&
            !Has(heldRanked, GoalKind::Errand) && dropped(heldRanked, NOFIGHT_REASON),
        Summary(tamed) + " / " + Summary(sickRanked) + " / " + Summary(heldRanked));

    // Guilds WGU1c: a founder's charter at the guild master is a trip of its own while the gold above what the needs
    // keep pays it; a full charter is turned in whatever the gold
    Situation charter = base;
    charter.guildMaster = {true, GUILD_KEEPER, {0, 100.0f, 0.0f, 0.0f}, 0, WALK, false};
    charter.guildMasterCopper = 1000;
    charter.bagKept = bot.money - 1000;
    Situation shortCharter = charter;
    shortCharter.bagKept = bot.money - 999;
    Situation turnIn = shortCharter;
    turnIn.guildMasterCopper = 0;
    Ranked const buys = Rank(bot, charter);
    Ranked const waits = Rank(bot, shortCharter);
    Ranked const brings = Rank(bot, turnIn);
    Add(checks, "own stop: the guild master's trip, bought only with the gold above what the needs keep",
        TopIs(buys, GoalKind::Errand, GUILD_KEEPER, "charter") && !Has(waits, GoalKind::Errand) &&
            TopIs(brings, GoalKind::Errand, GUILD_KEEPER, "charter"),
        Summary(buys) + " / " + Summary(waits) + " / " + Summary(brings));

    // Guilds WGU4e: a guildmate waits for a mail, or the guild's bank for the bot: a trip of its own to a near mailbox
    // or vault at an order's end, never pressing
    {
        constexpr float NEAR_WALK = 1.0f;
        constexpr float PAST_WALK = 4.0f;
        auto const favour = [&base](float mail, float bank)
        {
            Situation situation = base;
            situation.favours = {mail, bank};
            return situation;
        };
        auto const wanted = [](Ranked const& ranked, char const* reason)
        {
            return TopIs(ranked, GoalKind::Errand, 0, reason) && Top(ranked)->level == NeedLevel::Wanted &&
                   Top(ranked)->peaceful;
        };
        Ranked const mail = Rank(bot, favour(NEAR_WALK, -1.0f));
        Ranked const bank = Rank(bot, favour(-1.0f, NEAR_WALK));
        Ranked const owesBoth = Rank(bot, favour(NEAR_WALK, NEAR_WALK));
        Ranked const idle = Rank(bot, favour(-1.0f, -1.0f));
        Ranked const past = Rank(bot, favour(PAST_WALK, PAST_WALK));
        Snapshot ill = bot;
        ill.sickMs = 60000;
        ill.sickErrandOpen = true;
        Ranked const resting = Rank(ill, favour(NEAR_WALK, NEAR_WALK));
        Add(checks,
            "favour: an order's mail or the guild's bank near makes a wanted errand, both one named by the mail",
            wanted(mail, "order_mail") && wanted(bank, "guild_bank") && wanted(owesBoth, "order_mail") &&
                errands(owesBoth) == 1 && Top(owesBoth)->expected > Top(mail)->expected,
            Summary(mail) + " / " + Summary(bank) + " / " + Summary(owesBoth));
        Add(checks, "favour: none owed, one too far to pay the round trip, or a sick bot: no errand",
            !Has(idle, GoalKind::Errand) && !Has(past, GoalKind::Errand) && !Has(resting, GoalKind::Errand),
            Summary(idle) + " / " + Summary(past) + " / " + Summary(resting));
    }

    // Riding and training pass the sick gate like any errand: peaceful, and offered when the stop is in the safe area
    Snapshot sickBot = bot;
    sickBot.sickMs = 60000;
    sickBot.sickErrandOpen = true;
    Situation safe = filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)}, true);
    Situation unsafe = filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)}, false);
    Ranked const sickSafe = Rank(sickBot, safe);
    Ranked const sickUnsafe = Rank(sickBot, unsafe);
    Add(checks, "own stop: a sick bot handed over gets the due riding trip to a trainer in its safe area, none outside",
        TopIs(sickSafe, GoalKind::Errand, RIDING_TRAINER, "riding") && !Has(sickUnsafe, GoalKind::Errand),
        Summary(sickSafe) + " / " + Summary(sickUnsafe));

    Situation only = filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)});
    only.questingOnly = true;
    Ranked const kept = Rank(bot, only);
    Add(checks, "own stop: the questing test keeps the trip of its own (it serves levelling)",
        TopIs(kept, GoalKind::Errand, RIDING_TRAINER, "riding"), Summary(kept));

    ReplanInput running;
    running.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
    Ranked const fresh = Rank(bot, filled(base, {riding(RIDING_PRICE, RIDING_TRAINER)}));
    running.fresh = &fresh;
    running.delta.situation = true;
    Replan const switched = ReplanDecision(running);
    running.current = {GoalKind::Errand, RIDING_TRAINER, 0.0f, false, false};
    Replan const staying = ReplanDecision(running);
    Add(checks, "own stop: a quest in progress is replaced by the due riding trip, the running trip stays",
        switched.verdict == ReplanVerdict::Switch && switched.reason == "riding" &&
            staying.verdict == ReplanVerdict::Stay,
        std::string(ReplanWord(switched.verdict)) + " " + switched.reason + " / " + ReplanWord(staying.verdict));

    // The walks the job gives the due stops (NeedBridge::PlaceOwnStops) from the map thread's stops seen: a trainer of
    // the bot's class with the need's key, never one of another class; a sick bot's safe spawn before a nearer unsafe
    // one; the beast's spawn by its distance, none past the errand walk
    constexpr std::uint32_t OWN_SPAWN = 5113;
    constexpr std::uint32_t FAR_SPAWN = 5114;
    constexpr std::uint32_t OTHER_SPAWN = 6000;
    constexpr std::uint32_t NO_LIST = 99;
    UpkeepIndex index;
    Planner::UpkeepTrainer own;
    own.key = CLASS_TRAINER;
    own.kind = Planner::TrainerKind::Class;
    own.requirement = WARRIOR;
    own.list = NO_LIST;
    own.entries = {OWN_SPAWN, FAR_SPAWN};
    Planner::UpkeepTrainer other = own;
    other.key = CLASS_TRAINER + 1;
    other.requirement = WARRIOR + 1;
    other.entries = {OTHER_SPAWN};
    index.trainers = {own, other};
    UpkeepNeeds::NeedList placed;
    placed.needs = {training(SPELL_PRICE, true), pet()};
    auto const placedBy = [&](std::vector<StopSeen> const& seen, Place const& beastAt)
    {
        UpkeepNeeds::NeedList needs = placed;
        needs.needs.back().beastAt = beastAt;
        Situation situation = base;
        NeedBridge::Fill(situation, NeedBridge::InputsOf(needs));
        situation.classTrainersSeen = seen;
        NeedBridge::PlaceOwnStops(situation, needs, index, bot.race, bot.cls, bot.position, bot.runSpeed);
        return situation;
    };
    Situation const plain = placedBy({{OTHER_SPAWN, 1.0f, false, {}}, {OWN_SPAWN, 3.0f, false, {}}}, spawn);
    Situation const sickPlaced =
        placedBy({{OTHER_SPAWN, 1.0f, true, {}}, {OWN_SPAWN, 3.0f, false, {}}, {FAR_SPAWN, 5.0f, true, {}}}, spawn);
    Place farBeast = spawn;
    farBeast.x += WorldTravel::ERRAND_MAX_WALK_MINUTES * 60.0f * bot.runSpeed + 100.0f;
    Situation const noneSeen = placedBy({{OTHER_SPAWN, 1.0f, false, {}}}, farBeast);
    float const beastMinutes = WorldTravel::WalkMinutes(
        std::hypot(spawn.x - bot.position.x, spawn.y - bot.position.y, spawn.z - bot.position.z), bot.runSpeed);
    Add(checks,
        "own stop: the job's walk is the nearest trainer of the bot's class that serves the need (a sick bot's safe "
        "one first) and the beast's distance; none seen or past the errand walk leaves no trip",
        plain.training.walkMinutes == 3.0f && sickPlaced.training.walkMinutes == 5.0f && sickPlaced.training.safe &&
            std::abs(plain.pet.walkMinutes - beastMinutes) < 0.01f && noneSeen.training.walkMinutes < 0.0f &&
            noneSeen.pet.walkMinutes < 0.0f,
        std::to_string(plain.training.walkMinutes) + " " + std::to_string(sickPlaced.training.walkMinutes) + " " +
            std::to_string(plain.pet.walkMinutes) + " " + std::to_string(noneSeen.training.walkMinutes) + " " +
            std::to_string(noneSeen.pet.walkMinutes));

    // NQ7 (NQ.20): a far class trainer by the journey. The job prices each map's first serving trainer (one of
    // another class near by serves not) by the travel cost, at most TRAINER_SEARCHES of them; no route leaves one out,
    // and a map past the allowance is not asked even when it would be nearer (mutant: no cap)
    constexpr std::uint32_t KALIMDOR_MAP = 1;
    constexpr std::uint32_t OUTLAND_MAP = 530;
    constexpr std::uint32_t QUICK_MAP = 4;
    constexpr float FAR_JOURNEY_SECONDS = FAR_WALK * 60.0f;
    std::uint32_t journeys = 0;
    TravelCost const journey = [&journeys](Place const&, Place const& to)
    {
        ++journeys;
        return to.map == KALIMDOR_MAP  ? FAR_JOURNEY_SECONDS
               : to.map == OUTLAND_MAP ? TRAVEL_NO_ROUTE
               : to.map == QUICK_MAP   ? 60.0f
                                       : 3600.0f;
    };
    std::vector<StopSeen> const farSeen = {
        {OTHER_SPAWN, 1.0f, false, {EASTERN, 0.0f, 0.0f, 0.0f}},
        {OWN_SPAWN, -1.0f, false, {KALIMDOR_MAP, 0.0f, 0.0f, 0.0f}},
        {FAR_SPAWN, -1.0f, false, {KALIMDOR_MAP, 9.0f, 0.0f, 0.0f}},
        {OWN_SPAWN, -1.0f, false, {OUTLAND_MAP, 0.0f, 0.0f, 0.0f}},
        {OWN_SPAWN, -1.0f, false, {2, 0.0f, 0.0f, 0.0f}},
        {OWN_SPAWN, -1.0f, false, {3, 0.0f, 0.0f, 0.0f}},
        {OWN_SPAWN, -1.0f, false, {QUICK_MAP, 0.0f, 0.0f, 0.0f}},
    };
    Situation farPlaced = base;
    {
        UpkeepNeeds::NeedList needs;
        needs.needs = {training(SPELL_PRICE, true)};
        NeedBridge::Fill(farPlaced, NeedBridge::InputsOf(needs));
        farPlaced.classTrainersSeen = farSeen;
        NeedBridge::PlaceOwnStops(farPlaced, needs, index, bot.race, bot.cls, bot.position, bot.runSpeed, journey);
    }
    Add(checks,
        "far trainer (NQ7): each map's first serving trainer priced by the journey, at most 4 asked; another class's "
        "near trainer and a map without a route are left out, a nearer map past the allowance is not asked",
        farPlaced.training.walkMinutes == FAR_WALK && journeys == NeedBridge::TRAINER_SEARCHES,
        std::to_string(farPlaced.training.walkMinutes) + " min, " + std::to_string(journeys) + " journeys");

    // Class combat 2 KD4b: a weapon without its rune (the map thread's due) is a trip of its own to the runeforge the
    // journey reaches, named by the rune; training due with it names the one errand; no due rune, or no route to any
    // forge, makes none
    {
        constexpr std::uint32_t RUNE = 53344;
        constexpr std::uint32_t FORGE = 190557;
        auto const runed = [&](Situation situation, bool due, std::uint32_t map)
        {
            situation.rune.due = due;
            situation.rune.target = RUNE;
            situation.forgesSeen = {{FORGE, -1.0f, false, {map, 5.0f, 0.0f, 0.0f}}};
            NeedBridge::PlaceRuneStop(situation, bot.position, journey);
            return situation;
        };
        Ranked const rune = Rank(bot, runed(base, true, KALIMDOR_MAP));
        Ranked const right = Rank(bot, runed(base, false, KALIMDOR_MAP));
        Ranked const noRoute = Rank(bot, runed(base, true, OUTLAND_MAP));
        Ranked const withTraining = Rank(bot, runed(filled(base, {training(SPELL_PRICE, true)}), true, KALIMDOR_MAP));
        Option const* const top = Top(rune);
        Add(checks,
            "own stop (KD4b): a weapon that lacks its rune is the trip to the forge the journey reaches; the right "
            "rune or no route makes none; due training names the trip both share",
            TopIs(rune, GoalKind::Errand, RUNE, "rune") && top->trainerEntry == FORGE &&
                top->place.map == KALIMDOR_MAP && top->level >= NeedLevel::Pressing && top->peaceful &&
                !Has(right, GoalKind::Errand) && !Has(noRoute, GoalKind::Errand) &&
                TopIs(withTraining, GoalKind::Errand, CLASS_TRAINER, "training") && errands(withTraining) == 1,
            Summary(rune) + " / " + Summary(right) + " / " + Summary(noRoute) + " / " + Summary(withTraining));
    }

    // The trip of its own: pressing training is offered the trainer 45 minutes and a continent away (no price in
    // experience); a running order with little of its quest left keeps it waiting, the checkpoint takes it; one
    // ability waiting (wanted) makes no option however the trainer lies
    Situation pressingFar = filled(base, {training(SPELL_PRICE, true)});
    pressingFar.training.walkMinutes = farPlaced.training.walkMinutes;
    Situation wantedFar = filled(base, {training(SPELL_PRICE, false)});
    wantedFar.training.walkMinutes = farPlaced.training.walkMinutes;
    Ranked const farTrain = Rank(bot, pressingFar);
    Ranked const farWanted = Rank(bot, wantedFar);
    ReplanInput order;
    order.current = {GoalKind::Quest, 0, 0.0f, false, false, TargetType::Route};
    order.fresh = &farTrain;
    order.orderRuns = true;
    order.finishFirst = true;
    order.delta.situation = true;
    Replan const during = ReplanDecision(order);
    order.delta = Delta{};
    order.delta.checkpoint = true;
    Replan const atCheckpoint = ReplanDecision(order);
    Option const* const farTop = Top(farTrain);
    Add(checks,
        "far trainer (NQ7): pressing training 45 minutes away is the trip of its own (journey plus visit), kept "
        "waiting during an order with little left and taken at the checkpoint; wanted training makes no option",
        TopIs(farTrain, GoalKind::Errand, CLASS_TRAINER, "training") && farTop->level == NeedLevel::Pressing &&
            std::abs(farTop->minutes - (FAR_WALK + VISIT_MINUTES)) < 0.01f && during.verdict == ReplanVerdict::Stay &&
            during.deferred && atCheckpoint.verdict == ReplanVerdict::Switch && atCheckpoint.reason == "training" &&
            !Has(farWanted, GoalKind::Errand),
        Summary(farTrain) + " / " + ReplanWord(during.verdict) + " " + during.reason + " / " +
            ReplanWord(atCheckpoint.verdict) + " " + atCheckpoint.reason + " / " + Summary(farWanted));

    // NR14c: the plan names the lists the next snapshot seeks (the map thread's FillOwnStopsSeen does no search for a
    // bot with none of the three due): due riding wants the trainers and the mount vendors, due training the
    // trainers, a due pet (its walk is the beast's spawn) and nothing due neither; a wanted list the snapshot skipped
    // (the last plan wanted none) makes the plan ask for the next one at once, an unwanted skipped list does not
    auto const wanted = [&](std::vector<Need> const& list, bool trainersSkipped = false, bool vendorsSkipped = false)
    {
        Situation situation = filled(base, list);
        situation.trainersSkipped = trainersSkipped;
        situation.mountVendorsSkipped = vendorsSkipped;
        GoalPlan const plan = Goals::PlanGoals(bot, RouteContext{}, situation);
        return std::to_string(plan.trainersWanted) + std::to_string(plan.mountVendorsWanted) +
               std::to_string(plan.ownStopsSkipped);
    };
    std::string const ridingWants = wanted({riding(RIDING_PRICE, RIDING_TRAINER)});
    std::string const trainingWants = wanted({training(SPELL_PRICE, true)});
    std::string const petWants = wanted({pet()}, true, true);
    std::string const noneWants = wanted({training(SPELL_PRICE * 3, false)}, true, true);
    std::string const ridingSkipped = wanted({riding(RIDING_PRICE, RIDING_TRAINER)}, false, true);
    std::string const trainingSkipped = wanted({training(SPELL_PRICE, true)}, true, false);
    std::string const trainingOtherSkipped = wanted({training(SPELL_PRICE, true)}, false, true);
    Add(checks,
        "own stop: the plan wants the trainers and mount vendors for due riding, the trainers for due training, no "
        "list for the pet or with nothing due; a wanted list its snapshot skipped asks for the next plan (mutant: the "
        "due stop waits for a plan that comes when the running goal ends)",
        ridingWants == "110" && trainingWants == "100" && petWants == "000" && noneWants == "000" &&
            ridingSkipped == "111" && trainingSkipped == "101" && trainingOtherSkipped == "100",
        ridingWants + " " + trainingWants + " " + petWants + " " + noneWants + " " + ridingSkipped + " " +
            trainingSkipped + " " + trainingOtherSkipped);
}

// Questing-4 QU37 (QU.21, 3.6 rule 4): the order of kinds. One planted pair per adjacent pair of the table, the lower
// one at ten times the higher one's figure: the higher still ranks first. Options of one kind keep their own figure;
// the replan takes a higher kind (a need as a pick-up), keeps the margin inside a kind and stays with a lower one
inline void KindOrder(std::vector<Check>& checks)
{
    auto const made = [](GoalKind kind, std::uint32_t target, TargetType type, char const* reason)
    {
        Option option = Made(kind, target, 1.0f, 10.0f);
        option.targetType = type;
        option.reason = reason;
        return option;
    };
    auto const times = [](Option option, float factor)
    {
        option.valuePerMinute *= factor;
        option.value *= factor;
        option.bonus *= factor;
        return option;
    };
    auto const said = [](Replan const& replan)
    {
        return std::string(ReplanWord(replan.verdict)) + " " + replan.reason + (replan.deferred ? " deferred" : "") +
               (replan.chosen ? " " + ChoiceWord(*replan.chosen) : "");
    };
    Option forced = made(GoalKind::SickWait, 1, TargetType::Default, SICK_REASON);
    forced.forced = true;
    Option due = made(GoalKind::Errand, 2, TargetType::Default, "repair");
    due.level = NeedLevel::Pressing;
    Option classTrip = made(GoalKind::Quest, 7, TargetType::Camp, ClassQuests::REASON_WORD);
    classTrip.bonus = classTrip.valuePerMinute;
    Option const route = made(GoalKind::Quest, 0, TargetType::Route, ROUTE_REASON);
    Option const errand = made(GoalKind::Errand, 4, TargetType::Default, "bags_full");
    Option const grind = made(GoalKind::Grind, 11, TargetType::Default, "xp");
    std::vector<std::pair<char const*, Option>> const table = {
        {"forced", forced},
        {"due", due},
        {"offer", made(GoalKind::Join, 3, TargetType::Default, "offer")},
        {"errand", errand},
        {"bag", made(GoalKind::BuyBag, 5, TargetType::Default, "bag_worth_price")},
        {"hearth", made(GoalKind::Hearth, 6, TargetType::Default, "bind_far")},
        {"class trip", classTrip},
        {"quest route", route},
        {"gather", made(GoalKind::Gather, 8, TargetType::Default, "node")},
        {"fish", made(GoalKind::Fish, 9, TargetType::Default, "income")},
        {"grind", grind}};
    for (std::size_t i = 0; i + 1 < table.size(); ++i)
    {
        Ranked const ranked = Fresh({times(table[i + 1].second, 10.0f), table[i].second});
        Add(checks,
            std::string("kinds: ") + table[i].first + " ranks before " + table[i + 1].first +
                " at ten times its figure",
            Top(ranked) && SameTarget(*Top(ranked), table[i].second), Summary(ranked));
    }
    Option const farRoute = made(GoalKind::Quest, 12, TargetType::Route, ROUTE_FAR_REASON);
    Ranked const nearFirst = Fresh({farRoute, times(route, 2.0f)});
    Ranked const farFirst = Fresh({route, times(farRoute, 2.0f)});
    Add(checks, "kinds: the near and the far route keep their own figure between them",
        Top(nearFirst) && Top(nearFirst)->target == 0 && Top(farFirst) && Top(farFirst)->target == 12,
        Summary(nearFirst) + " / " + Summary(farFirst));

    // The builder's own options: a grind spot at ten times the quest route's figure still loses
    Snapshot const bot = Bot(20, FLUSH);
    Situation situation = Base(20);
    RoutePlan const nearRoute = NearRoute(bot, situation, 600.0f, 0.0f, 6.0f);
    situation.route = &nearRoute;
    situation.spots = {Spot(41, 1100.0f, 0.0f, 19, 21)};
    Ranked const ranked = Rank(bot, situation);
    Option const* const spot = Find(ranked, GoalKind::Grind, 41);
    Add(checks, "kinds: a grind spot at ten times the quest route's figure still loses",
        Top(ranked) && IsRoute(*Top(ranked)) && spot && spot->valuePerMinute > 9.0f * Top(ranked)->valuePerMinute,
        Summary(ranked));

    // The replan: a lower kind stays at ten times the figure, a higher one switches at a tenth of it
    Option const onRoute = times(route, 100.0f);
    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta.checkpoint = true;
    Ranked const grindAbove = Fresh({times(grind, 1000.0f), onRoute});
    in.fresh = &grindAbove;
    Replan const stays = ReplanDecision(in);
    in.current = {GoalKind::Grind, 11, 1000.0f, false, false};
    Ranked const routeBelow = Fresh({times(grind, 1000.0f), times(route, 10.0f)});
    in.fresh = &routeBelow;
    Replan const back = ReplanDecision(in);
    Add(checks, "replan: a lower kind stays at ten times the figure, a higher kind switches at a tenth of it",
        stays.verdict == ReplanVerdict::Stay && stays.reason == "current_best" &&
            back.verdict == ReplanVerdict::Switch && back.chosen && IsRoute(*back.chosen),
        said(stays) + ", " + said(back));

    // The class trip (QT.36; J1 dropped): never breaks an order under way, starts at its end
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta = {};
    in.delta.situation = true;
    in.orderRuns = true;
    Ranked const classAbove = Fresh({times(classTrip, 10.0f), onRoute});
    in.fresh = &classAbove;
    Replan const classWaits = ReplanDecision(in);
    in.delta.situation = false;
    in.delta.orderEnd = true;
    Replan const classAtEnd = ReplanDecision(in);
    Add(checks, "replan: a class trip at a tenth of the route's figure waits for the order and starts at its end",
        classWaits.verdict == ReplanVerdict::Stay && classWaits.deferred && classWaits.reason == "order_first" &&
            classAtEnd.verdict == ReplanVerdict::Switch && classAtEnd.chosen && classAtEnd.chosen->target == 7,
        said(classWaits) + ", " + said(classAtEnd));

    // A need its own rule offers (Top 2): picked up at a moment, never breaking an order under way, but a rest at its
    // situation moment
    in.delta = {};
    in.delta.situation = true;
    Ranked const errandAbove = Fresh({errand, onRoute});
    in.fresh = &errandAbove;
    Replan const errandWaits = ReplanDecision(in);
    in.orderRuns = false;
    Replan const errandTaken = ReplanDecision(in);
    Add(checks, "replan: a need at a hundredth of the route's figure is picked up, never breaking an order under way",
        errandWaits.verdict == ReplanVerdict::Stay && errandWaits.deferred && errandWaits.reason == "order_first" &&
            errandTaken.verdict == ReplanVerdict::PickUp && errandTaken.chosen && errandTaken.chosen->target == 4,
        said(errandWaits) + ", " + said(errandTaken));
    // A forced goal stays until it ends: a need at a thousand times its figure does not break in
    in.orderRuns = false;
    in.delta = {};
    in.delta.situation = true;
    in.current = {GoalKind::SickWait, 1, 1.0f, false, false};
    Ranked const sick = Fresh({forced, times(errand, 1000.0f)});
    in.fresh = &sick;
    Replan const sickStays = ReplanDecision(in);
    Add(checks, "replan: a forced goal stays until it ends, a need at a thousand times its figure waits",
        sickStays.verdict == ReplanVerdict::Stay, said(sickStays));

    // Inside a kind the margin stands (round 3's near and far route)
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta = {};
    in.delta.checkpoint = true;
    Ranked const slightly = Fresh({times(farRoute, 110.0f), onRoute});
    in.fresh = &slightly;
    Replan const keeps = ReplanDecision(in);
    Ranked const clearly = Fresh({times(farRoute, 200.0f), onRoute});
    in.fresh = &clearly;
    Replan const moves = ReplanDecision(in);
    Add(checks, "replan: near against far route keeps the figure and the margin",
        keeps.verdict == ReplanVerdict::Stay && moves.verdict == ReplanVerdict::Switch && moves.chosen &&
            moves.chosen->target == 12,
        said(keeps) + ", " + said(moves));
}

// Questing-4 QU37c (3.6 rule 4): a trip of the bot's profession is variation at a checkpoint of its quest goal. The
// same seed gives the same draw, never two without a quest order done between (the flag; goal-apply checks that an
// order done clears it), never without the profession, and the share over generated bots follows their taste
inline void Variation(std::vector<Check>& checks)
{
    auto const said = [](Replan const& replan)
    {
        return std::string(ReplanWord(replan.verdict)) + " " + replan.reason +
               (replan.chosen ? " " + ChoiceWord(*replan.chosen) : "");
    };

    // The ranking keeps the trip of the bot's profession, not a kill circuit's (no skill) nor a fishing interest's
    Snapshot herbalist = Bot(20, FLUSH);
    herbalist.skills = {{HERBALISM, 100, 150}};
    Snapshot const unskilled = Bot(20, FLUSH);
    Situation nodes = Base(20);
    RoutePlan const nearRoute = NearRoute(herbalist, nodes, 600.0f, 0.0f, 6.0f);
    nodes.route = &nearRoute;
    GatherNode herb;
    herb.id = 81;
    herb.skill = HERBALISM;
    herb.required = 50;
    herb.walkMinutes = 0.5f;
    herb.copperWorth = 60.0f;
    GatherNode kills;
    kills.id = 82;
    kills.walkMinutes = 0.5f;
    kills.copperWorth = 60.0f;
    kills.stops = {1, 2};
    nodes.nodes = {herb, kills};
    Ranked const herbs = Rank(herbalist, nodes);
    Ranked const noHerbs = Rank(unskilled, nodes);
    GatherNode water;
    water.id = 40;
    water.walkMinutes = 1.0f;
    water.gatherMinutes = 10.0f;
    water.copperWorth = 300.0f;
    water.pleasureMinutes = 5.0f;
    Situation waters = Base(20);
    waters.route = &nearRoute;
    waters.waters = {water};
    Snapshot fisher = Bot(20, FLUSH);
    fisher.skills = {{FISHING_SKILL, 100, 150}};
    TraitRules::BotTraits fond;
    fond.Interests[0] = static_cast<std::uint8_t>(TraitRules::Interest::Fishing) + 1;
    Snapshot dreamer = Bot(20, FLUSH);
    dreamer.traits = fond;
    Snapshot keen = fisher;
    keen.traits = fond;
    Ranked const fished = Rank(fisher, waters);
    Ranked const dreamed = Rank(dreamer, waters);
    Ranked const keenly = Rank(keen, waters);
    bool const kept = herbs.variation && herbs.variation->kind == GoalKind::Gather && herbs.variation->target == 81 &&
                      fished.variation && fished.variation->kind == GoalKind::Fish;
    bool const notWithout = !noHerbs.variation && Has(dreamed, GoalKind::Fish) && !dreamed.variation;
    Add(checks,
        "variation: the plan keeps the trip of the bot's gathering or fishing profession, never one without it (a kill "
        "circuit, a fishing interest alone; mutant: ownInterest for the profession)",
        kept && notWithout && fished.variationChance > 0.0f &&
            std::fabs(keenly.variationChance - std::min(1.0f, fished.variationChance * VARIATION_INTEREST_FACTOR)) <
                1e-6f,
        Summary(herbs) + " / " + Summary(noHerbs) + " / " + Summary(dreamed));

    // The decision: taken at a checkpoint of the quest goal; not again before an order done, not at another moment,
    // not on the trip itself, not below a need, not without a trip of the profession
    Option route = Made(GoalKind::Quest, 0, 100.0f, 10.0f);
    route.targetType = TargetType::Route;
    route.reason = ROUTE_REASON;
    Option gather = Made(GoalKind::Gather, 81, 1000.0f, 10.0f);
    gather.profession = true;
    Option errand = Made(GoalKind::Errand, 4, 1.0f, 10.0f);
    errand.reason = "bags_full";
    Ranked sure = Fresh({route, gather});
    sure.variation = gather;
    sure.variationChance = 1.0f;
    Ranked needFirst = Fresh({errand, route, gather});
    needFirst.variation = gather;
    needFirst.variationChance = 1.0f;
    Ranked const noTrip = Fresh({route, gather});
    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta.checkpoint = true;
    in.botKey = 7;
    in.ordersDone = 3;
    in.fresh = &sure;
    Replan const taken = ReplanDecision(in);
    in.variationTaken = true;
    Replan const twice = ReplanDecision(in);
    in.variationTaken = false;
    in.delta = {};
    in.delta.orderEnd = true;
    Replan const atOrderEnd = ReplanDecision(in);
    in.delta = {};
    in.delta.stall = true;
    Replan const atStall = ReplanDecision(in);
    in.delta = {};
    in.delta.checkpoint = true;
    in.current = {GoalKind::Gather, 81, 1000.0f, false, false};
    Replan const onTrip = ReplanDecision(in);
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.fresh = &needFirst;
    Replan const need = ReplanDecision(in);
    in.fresh = &noTrip;
    Replan const without = ReplanDecision(in);
    Add(checks,
        "variation: a checkpoint of the quest goal takes the trip by its draw; not again before an order done, not at "
        "an order's end or a stall without a checkpoint, not on the trip, not below a need, not without the trip",
        taken.verdict == ReplanVerdict::Switch && taken.reason == VARIATION_REASON && taken.chosen &&
            taken.chosen->target == 81 && taken.variationSeed == VariationSeed(7, 3) &&
            twice.verdict == ReplanVerdict::Stay && !twice.variationSeed && !atOrderEnd.variationSeed &&
            !atStall.variationSeed && !onTrip.variationSeed && need.verdict == ReplanVerdict::PickUp && need.chosen &&
            need.chosen->kind == GoalKind::Errand && without.verdict == ReplanVerdict::Stay,
        said(taken) + ", " + said(twice) + ", " + said(atOrderEnd) + ", " + said(atStall) + ", " + said(onTrip) + ", " +
            said(need) + ", " + said(without));

    // Planner PN24 (PN.32): a checkpoint no job was asked for draws from the held plan as the fresh plan would,
    // whatever moments it holds; only the variation is taken (a need waits for the next plan), and not twice
    in.fresh = &sure;
    in.delta = {};
    in.delta.stall = true;
    std::optional<Replan> const held = HeldVariation(in);
    in.fresh = &needFirst;
    std::optional<Replan> const heldNeed = HeldVariation(in);
    in.fresh = &noTrip;
    std::optional<Replan> const heldNone = HeldVariation(in);
    in.fresh = &sure;
    in.variationTaken = true;
    std::optional<Replan> const heldTwice = HeldVariation(in);
    in.variationTaken = false;
    in.delta = {};
    in.delta.checkpoint = true;
    Add(checks,
        "variation: the held plan's draw at a checkpoint without a job is the fresh plan's (same seed, same trip); "
        "nothing below a need, without the trip, or a second time (mutant: the draw without the checkpoint)",
        held && held->reason == VARIATION_REASON && held->chosen && held->chosen->target == 81 &&
            held->variationSeed == taken.variationSeed && !heldNeed && !heldNone && !heldTwice,
        held ? said(*held) : std::string("none"));

    // The same seed gives the same draw, and the goal row's ref replays it
    in.fresh = &sure;
    sure.variationChance = 0.5f;
    std::size_t same = 0;
    std::size_t replayed = 0;
    std::size_t drawn = 0;
    std::vector<std::uint32_t> seeds;
    constexpr std::uint32_t COUNTS = 400;
    for (std::uint32_t count = 0; count < COUNTS; ++count)
    {
        in.ordersDone = count;
        Replan const first = ReplanDecision(in);
        Replan const second = ReplanDecision(in);
        std::uint32_t const seed = VariationSeed(in.botKey, count);
        seeds.push_back(seed);
        same += first.verdict == second.verdict && first.variationSeed == second.variationSeed &&
                seed == VariationSeed(in.botKey, count);
        if (!first.variationSeed)
        {
            replayed += !VariationDrawn(seed, sure.variationChance);
            continue;
        }
        ++drawn;
        std::vector<GoalLog::Row> const rows = GoalLog::VariationRows(sure, *first.chosen, *first.variationSeed);
        replayed += rows.size() == 1 && rows[0].ref == seed && rows[0].reason == VARIATION_REASON &&
                    rows[0].choice == ChoiceWord(gather) && !rows[0].alternatives.empty() &&
                    rows[0].alternatives[0].choice == ChoiceWord(route) && VariationDrawn(rows[0].ref, 0.5f);
    }
    std::sort(seeds.begin(), seeds.end());
    std::size_t const distinct = static_cast<std::size_t>(std::unique(seeds.begin(), seeds.end()) - seeds.begin());
    Add(checks,
        "variation: the same seed gives the same draw, the goal row carries the seed as ref and replays the draw, "
        "and each order count draws anew",
        same == COUNTS && replayed == COUNTS && distinct == COUNTS && drawn > COUNTS / 4 && drawn < COUNTS * 3 / 4,
        std::to_string(same) + " same, " + std::to_string(replayed) + " replayed, " + std::to_string(distinct) +
            " seeds, " + std::to_string(drawn) + " drawn of " + std::to_string(COUNTS));

    // The share over generated bots follows the taste: all within 3 %, each quarter of the tastes within 6 % of its
    // chance, the quarters' shares rising; the taste's mean near VARIATION_TASTE_MEAN, the interest raising each chance
    constexpr std::uint32_t BOTS = 4000;
    constexpr std::uint32_t DRAWS = 50;
    std::array<double, 4> expected{};
    std::array<double, 4> got{};
    std::array<double, 4> draws{};
    double tasteSum = 0.0;
    bool interestRaises = true;
    for (std::uint32_t key = 1; key <= BOTS; ++key)
    {
        float const taste = VariationTaste(key);
        float const chance = VariationChance(key, false);
        tasteSum += taste;
        interestRaises = interestRaises && std::fabs(VariationChance(key, true) -
                                                     std::min(1.0f, chance * VARIATION_INTEREST_FACTOR)) < 1e-6f;
        std::size_t const quarter = taste < 0.35f ? 0 : taste < 0.5f ? 1 : taste < 0.65f ? 2 : 3;
        for (std::uint32_t count = 0; count < DRAWS; ++count)
            got[quarter] += VariationDrawn(VariationSeed(key, count), chance) ? 1.0 : 0.0;
        expected[quarter] += static_cast<double>(chance) * DRAWS;
        draws[quarter] += DRAWS;
    }
    double const allGot = got[0] + got[1] + got[2] + got[3];
    double const allExpected = expected[0] + expected[1] + expected[2] + expected[3];
    bool quarters = true;
    std::string text = "taken " + std::to_string(static_cast<long>(allGot)) + " of expected " +
                       std::to_string(static_cast<long>(allExpected)) + "; shares";
    for (std::size_t i = 0; i < got.size(); ++i)
    {
        quarters = quarters && expected[i] > 0.0 && std::fabs(got[i] / expected[i] - 1.0) < 0.06 &&
                   (i == 0 || got[i] / draws[i] > got[i - 1] / draws[i - 1]);
        text += " " + std::to_string(draws[i] > 0.0 ? got[i] / draws[i] : 0.0);
    }
    double const meanTaste = tasteSum / BOTS;
    Add(checks,
        "variation: over 4000 generated bots the share taken follows the taste (all within 3 %, each quarter of "
        "tastes within 6 % and rising; mutant: a chance without the taste)",
        std::fabs(allGot / allExpected - 1.0) < 0.03 && quarters &&
            std::fabs(meanTaste - VARIATION_TASTE_MEAN) < 0.02 && interestRaises,
        text + "; mean taste " + std::to_string(meanTaste));
}

// Profession coverage WPC29 (WPC.22): the session. (a) its tier lies between strength and the quest goal; (b) a
// checkpoint with a session due switches to it, reason session; (c) an order running defers it as any higher tier,
// never a break-off; (d) a due or pressing need goes first and ends a session under way; (e) the session ends at its
// time, its closed lag or its last stop, and the next quest order follows; (f) below the orders between there is no
// session and the variation draw stays. Every invariant beside a control the change it guards would flip
inline SessionRules::SkillState LaggingHerbs(std::uint32_t value, std::uint32_t reference)
{
    SessionRules::SkillState state;
    state.skill = HERBALISM;
    state.value = value;
    state.max = 75;
    state.reference = reference;
    state.nodesAboveShare = 0.8f;
    return state;
}

inline Ranked SessionRanked(std::uint32_t value, std::uint32_t reference, std::uint32_t ordersSince, bool asked)
{
    Snapshot bot = Bot(15, FLUSH);
    bot.skills = {{HERBALISM, static_cast<std::uint16_t>(value), 75}};
    Situation situation = Base(15);
    GatherNode node;
    node.id = 81;
    node.skill = HERBALISM;
    node.required = 1;
    node.walkMinutes = 0.5f;
    node.copperWorth = 60.0f;
    node.skillPoints = 5.0f;
    situation.nodes = {node};
    situation.sessionAsked = asked;
    situation.session.ordersSinceSession = ordersSince;
    situation.session.skills = {LaggingHerbs(value, reference)};
    return Rank(bot, situation);
}

inline void Session(std::vector<Check>& checks)
{
    auto const said = [](Replan const& replan)
    {
        return std::string(ReplanWord(replan.verdict)) + " " + replan.reason +
               (replan.chosen ? " " + std::to_string(replan.chosen->target) : std::string());
    };
    auto const sessionOf = [](Ranked const& ranked) -> Option const*
    {
        for (Option const& option : ranked.options)
            if (option.session)
                return &option;
        return nullptr;
    };

    auto const sessionWord = [&sessionOf](Ranked const& ranked)
    {
        return std::string(ranked.session ? SessionRules::ReasonWord(ranked.session->verdict.reason) : "none") +
               (sessionOf(ranked) ? "+marked" : "");
    };

    // (a) The order of kinds: class quest, strength, session, quest goal, interest; the same gather unmarked ranks
    // among the kinds without quest work (control)
    Option classTrip = Made(GoalKind::Quest, 7, 1.0f);
    classTrip.targetType = TargetType::Camp;
    Option earning = Made(GoalKind::Money, 8, 0.5f);
    earning.strength = true;
    Option quest = Made(GoalKind::Quest, 0, 100.0f);
    quest.targetType = TargetType::Route;
    quest.reason = ROUTE_REASON;
    Option lap = Made(GoalKind::Gather, 82, 0.1f);
    lap.profession = true;
    lap.session = true;
    Option plain = lap;
    plain.session = false;
    Option grind = Made(GoalKind::Grind, 9, 200.0f);
    Ranked const ordered = Fresh({grind, quest, lap, earning, classTrip});
    std::vector<Tier> tiers;
    for (Option const& option : ordered.options)
        tiers.push_back(TierOf(option));
    Option pressing = Made(GoalKind::Errand, 4, 0.1f);
    pressing.level = NeedLevel::Pressing;
    pressing.session = true;  // a session never lowers an option above its tier
    Add(checks,
        "session (a): a session option ranks after strength and before the quest goal; unmarked the same lap ranks "
        "after the quest goal (control); a marked option above the tier keeps its place",
        tiers == std::vector<Tier>{Tier::ClassQuest, Tier::Strength, Tier::Session, Tier::Quest, Tier::Interest} &&
            std::string(TierWord(Tier::Session)) == "session" && TierOf(plain) == Tier::Interest &&
            TierOf(pressing) == Tier::Due,
        Summary(ordered));

    // The builder: at a checkpoint a lagging herbalist's lap is the session; at its reference, before the orders
    // between or away from a checkpoint, none (controls)
    Ranked const due = SessionRanked(1, 65, 5, true);
    Ranked const level = SessionRanked(65, 65, 5, true);
    Ranked const early = SessionRanked(1, 65, 0, true);
    Ranked const away = SessionRanked(1, 65, 5, false);
    Option const* const marked = sessionOf(due);
    Add(checks,
        "session: the checkpoint's plan marks the lagging profession's lap (reason due, its skill, reference and the "
        "working time bounded); no session at the reference, before the orders between, or away from a checkpoint",
        marked && marked->kind == GoalKind::Gather && marked->target == 81 && TierOf(*marked) == Tier::Session &&
            due.session && due.session->verdict.chosen && due.session->verdict.reason == SessionRules::Reason::Due &&
            due.session->reference == 65 && due.session->value == 1 &&
            due.session->verdict.minutes <= SessionRules::SESSION_MINUTES && !sessionOf(level) && level.session &&
            level.session->verdict.reason == SessionRules::Reason::AtReference && !sessionOf(early) && early.session &&
            early.session->verdict.reason == SessionRules::Reason::OrdersBetween && !sessionOf(away) && !away.session,
        Summary(due) + " / " + Summary(level) + " / " + Summary(early) + " / " + Summary(away) + " | " +
            sessionWord(due) + " " + sessionWord(level) + " " + sessionWord(early));

    // (b) A checkpoint of the quest goal switches to the session, reason session; the same lap unmarked stays below
    // the quest goal (control)
    Ranked sessionPlan = Fresh({quest, lap});
    Ranked plainPlan = Fresh({quest, plain});
    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.delta.checkpoint = true;
    in.botKey = 7;
    in.ordersDone = 3;
    in.fresh = &sessionPlan;
    Replan const taken = ReplanDecision(in);
    in.fresh = &plainPlan;
    Replan const unmarked = ReplanDecision(in);
    Add(checks,
        "session (b): a checkpoint switches to the session with reason session; unmarked the lap stays below (control)",
        taken.verdict == ReplanVerdict::Switch && taken.reason == SESSION_REASON && taken.chosen &&
            taken.chosen->target == 82 && unmarked.verdict == ReplanVerdict::Stay,
        said(taken) + ", " + said(unmarked));

    // (c) An order under way: the session waits for its end (deferred, order_first), exactly as a class quest of a
    // higher tier does (control); without the order the same moment switches (control)
    in.fresh = &sessionPlan;
    in.delta = {};
    in.delta.situation = true;
    in.orderRuns = true;
    Replan const running = ReplanDecision(in);
    Ranked classPlan = Fresh({quest, classTrip});
    in.fresh = &classPlan;
    Replan const classRunning = ReplanDecision(in);
    in.fresh = &sessionPlan;
    in.orderRuns = false;
    Replan const free = ReplanDecision(in);
    Add(checks,
        "session (c): an order under way is never broken off by a session: deferred to its end as a class quest is; "
        "with no order under way the same moment switches (control)",
        running.verdict == ReplanVerdict::Stay && running.deferred && running.reason == "order_first" &&
            classRunning.verdict == ReplanVerdict::Stay && classRunning.deferred &&
            free.verdict == ReplanVerdict::Switch && free.chosen && free.chosen->target == 82,
        said(running) + ", " + said(classRunning) + ", " + said(free));

    // (d) A pressing need goes first at the checkpoint (the session waits for the next plan); without it the session
    // is taken (control). Over a session under way a pressing need ends it as `need`, a wanted errand keeps it
    Option need = Made(GoalKind::Errand, 4, 1.0f, 10.0f);
    need.level = NeedLevel::Pressing;
    need.reason = "repair";
    Ranked needPlan = Fresh({need, quest, lap});
    in.delta = {};
    in.delta.checkpoint = true;
    in.fresh = &needPlan;
    Replan const needFirst = ReplanDecision(in);
    in.fresh = &sessionPlan;
    Replan const noNeed = ReplanDecision(in);

    auto plan = std::make_shared<GoalPlan>();
    plan->sessionAsked = true;
    SessionPlan chosen;
    chosen.verdict.chosen = true;
    chosen.verdict.candidate = 0;
    chosen.verdict.minutes = SessionRules::SESSION_MINUTES;
    chosen.chosen = {SessionRules::SessionKind::Lap, HERBALISM, 15.0, 2.0, 5.0, true};
    chosen.reference = 65;
    chosen.value = 1;
    plan->ranked.session = chosen;
    auto const runner = [&plan]()
    {
        GoalApply::BotGoals goals;
        goals.plan = plan;
        goals.ordersDone = 3;
        return goals;
    };
    GoalApply::BotGoals byNeed = runner();
    GoalApply::SessionStart const begun = GoalApply::StartSession(byNeed, lap, 1000);
    Option wanted = Made(GoalKind::Errand, 5, 1.0f, 5.0f);
    wanted.level = NeedLevel::Wanted;
    GoalApply::SessionStart const kept = GoalApply::StartSession(byNeed, wanted, 2000);
    bool const keptRun = byNeed.sessionRun.has_value();
    GoalApply::SessionStart const ended = GoalApply::StartSession(byNeed, need, 3000);
    Add(checks,
        "session (d): a pressing need goes first at the checkpoint, without it the session (control); over a session "
        "under way a wanted errand keeps it, a pressing need ends it as need",
        needFirst.chosen && needFirst.chosen->kind == GoalKind::Errand && noNeed.chosen && noNeed.chosen->session &&
            begun.began && !kept.ended && keptRun && ended.ended && ended.end == GoalApply::SessionEnd::Need &&
            !byNeed.sessionRun && byNeed.sessionOrders == 3u,
        said(needFirst) + ", " + said(noNeed) + ", end " + GoalApply::SessionEndWord(ended.end));

    // (e) The bounds: running before its time, ended at its time (the working time and the walk) or when the lag
    // closed; its goal's last stop ends it, the orders between count from there, and the next plan without the mark
    // takes the quest goal, while with the mark (a session under way) the lap stays first (control)
    GoalApply::BotGoals timed = runner();
    GoalApply::StartSession(timed, lap, 1000);
    GoalApply::SessionRun const run = *timed.sessionRun;
    bool const bounds = GoalApply::SessionEndOf(run, 16.9, 1) == GoalApply::SessionEnd::Running &&
                        GoalApply::SessionEndOf(run, 17.0, 1) == GoalApply::SessionEnd::Time &&
                        GoalApply::SessionEndOf(run, 3.0, 65) == GoalApply::SessionEnd::Closed;
    timed.slot.Set(GoalApply::FromOption(lap, GoalApply::Source::Planner, 1000));
    std::optional<GoalApply::SessionRun> const lastStop = GoalApply::NoteSessionEnd(timed, true);
    std::uint32_t const since = GoalApply::OrdersSinceSession(timed);
    Ranked afterPlan = Fresh({quest, plain});
    in.current = {GoalKind::Gather, 82, 0.1f, true, false};
    in.fresh = &afterPlan;
    Replan const after = ReplanDecision(in);
    in.fresh = &sessionPlan;
    Replan const stillOn = ReplanDecision(in);
    Add(checks,
        "session (e): it runs to its time or its closed lag, its last stop ends it, the orders between count from "
        "there and the next quest order follows; with the session still marked the lap stays first (control)",
        bounds && lastStop && !timed.sessionRun && since == 0 && after.verdict == ReplanVerdict::Switch &&
            after.chosen && after.chosen->kind == GoalKind::Quest && stillOn.chosen && stillOn.chosen->session &&
            GoalApply::OrdersSinceSession(runner()) == SessionRules::ORDERS_BETWEEN_MAX,
        said(after) + ", " + said(stillOn) + ", since " + std::to_string(since));
    // No session at once after one: the plan that chose the ended session is stale (no quest order done since), and
    // its marked lap begins none; one quest order later the same mark begins one (control)
    GoalApply::SessionStart const stale = GoalApply::StartSession(timed, lap, 2000);
    bool const staleRun = timed.sessionRun.has_value();
    ++timed.ordersDone;
    GoalApply::SessionStart const later = GoalApply::StartSession(timed, lap, 3000);
    Add(checks,
        "session (e): a session that ended does not begin again from the stale plan's mark; after a quest order it "
        "does (control)",
        !stale.began && !staleRun && later.began && timed.sessionRun.has_value(),
        std::string(stale.began ? "stale began" : "stale none") + ", " + (later.began ? "later began" : "later none"));

    // (f) Below the orders between: no session, and the variation draw stays for that bot; with a session chosen the
    // draw is not made (control: the same sure draw)
    Ranked earlyPlan = Fresh({quest, plain});
    earlyPlan.variation = plain;
    earlyPlan.variationChance = 1.0f;
    Ranked drawnPlan = Fresh({quest, lap});
    drawnPlan.variation = lap;
    drawnPlan.variationChance = 1.0f;
    in.current = {GoalKind::Quest, 0, 100.0f, false, false, TargetType::Route};
    in.fresh = &earlyPlan;
    Replan const draw = ReplanDecision(in);
    in.fresh = &drawnPlan;
    Replan const noDraw = ReplanDecision(in);
    Add(checks,
        "session (f): below the orders between the plan holds no session and the checkpoint's variation draw stays; a "
        "session chosen takes the checkpoint without the draw (control)",
        !sessionOf(early) && draw.verdict == ReplanVerdict::Switch && draw.reason == VARIATION_REASON &&
            draw.variationSeed && noDraw.reason == SESSION_REASON && !noDraw.variationSeed,
        said(draw) + ", " + said(noDraw));
}

// Economy EC42 (EC.12): no session crafts. A lagging tailor and a lagging smith at a checkpoint get no session: the
// verdict is nothing_possible, no kind names a cause and no option is marked (a lagging crafter's catch-up is its town
// run, the errand trip's). The smith's station queue still opens the errand trip's craft stop, unmarked (the queue, not
// a session, opens it); the tailor's queue without a station opens none. Negative control: a lagging herbalist without
// a lap names the lap kind not_offered (the causes still run for the gatherers)
inline Ranked CrafterRanked(std::uint16_t skill, CraftQueue const& queue, bool crafter = true)
{
    Snapshot bot = Bot(15, FLUSH);
    bot.skills = {{skill, 1, 75}};
    Situation situation = Base(15);
    situation.stationCraft = queue;
    situation.sessionAsked = true;
    situation.session.ordersSinceSession = 5;
    SessionRules::SkillState state;
    state.skill = skill;
    state.value = 1;
    state.max = 75;
    state.reference = 65;
    state.crafter = crafter;
    situation.session.skills = {state};
    return Rank(bot, situation);
}

inline void SessionCraft(std::vector<Check>& checks)
{
    using SessionRules::Cause;
    using SessionRules::SessionKind;
    auto const craftOption = [](Ranked const& ranked) -> Option const*
    {
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Errand && option.reason == "craft")
                return &option;
        return nullptr;
    };
    auto const marked = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(),
                           [](Option const& option) { return option.session; });
    };
    auto const cause = [](Ranked const& ranked, SessionKind kind)
    { return ranked.session ? ranked.session->verdict.cause[static_cast<std::size_t>(kind)] : Cause::Count; };
    auto const word = [&cause](Ranked const& ranked)
    {
        return std::string(ranked.session ? SessionRules::ReasonWord(ranked.session->verdict.reason) : "none") +
               " lap " + SessionRules::CauseWord(cause(ranked, SessionKind::Lap)) + " fish " +
               SessionRules::CauseWord(cause(ranked, SessionKind::Fish));
    };
    auto const crafterSaid = [&](Ranked const& ranked)
    {
        return ranked.session && !ranked.session->verdict.chosen &&
               ranked.session->verdict.reason == SessionRules::Reason::NothingPossible &&
               cause(ranked, SessionKind::Lap) == Cause::None && cause(ranked, SessionKind::Fish) == Cause::None &&
               !marked(ranked);
    };
    constexpr std::uint16_t TAILORING = 197;
    constexpr std::uint16_t BLACKSMITHING = 164;
    CraftQueue station;
    station.worth = 1000000.0f;
    station.walkMinutes = 3.0f;
    station.minutes = 2.0f;
    station.safe = true;
    Ranked const tailor = CrafterRanked(TAILORING, CraftQueue{});
    Ranked const smith = CrafterRanked(BLACKSMITHING, station);
    Ranked const herbalist = CrafterRanked(HERBALISM, CraftQueue{}, false);
    Add(checks,
        "session craft (EC42): a lagging tailor and smith get no session (nothing_possible, no kind's cause, nothing "
        "marked); the smith's station queue still opens the errand trip's craft stop unmarked, the tailor none; a "
        "lagging herbalist without a lap names it not_offered (negative control)",
        crafterSaid(tailor) && !craftOption(tailor) && crafterSaid(smith) && craftOption(smith) &&
            !craftOption(smith)->session && herbalist.session &&
            cause(herbalist, SessionKind::Lap) == Cause::NotOffered,
        "tailor " + word(tailor) + ", smith " + word(smith) + (craftOption(smith) ? " +craft" : "") + ", herbalist " +
            word(herbalist));
}

// Economy EC42 (EC.12): a lagging line opens its town run itself. The map thread's snapshot of the run (a town 60 yd
// away, a tailor 30 points behind, one cloth a cast) through Goals::CraftRunOf (EC15a's CraftTownOf) into the
// situation: cloth listed within the ceiling gets the planner's craft errand; nothing listed and nothing held gets
// none (nothing_buyable), and so does no lag; the cloth in the bags without a listing still makes the run (the town
// is the craft's stop); a 1-point lag does not pay the round trip to a town 600 yd off. The run's walk is to its
// farthest stop (a supply vendor beyond the town for a vendor-sold reagent)
inline void TownRunErrand(std::vector<Check>& checks)
{
    Snapshot const bot = Bot(15, FLUSH);
    Situation const base = Base(15);
    WorldTravel::ErrandPlace const here{bot.position.map, bot.position.x, bot.position.y, bot.position.z};
    auto const at = [&here](float yards)
    {
        WorldTravel::ErrandPlace place = here;
        place.X += yards;
        return place;
    };
    WorldTravel::ErrandSnapshot lag;
    lag.Rates = BagRates(base.bags, WorldTravel::LevelBand(bot.level));
    lag.Governed = true;
    lag.FreeSlots = 10;
    lag.Stops = {{1, at(60.0f), WorldTravel::SERVICE_TOWN}};
    WorldTravel::CraftLine& line = lag.Craft.Line;
    line.Recipe = 3914;
    line.Known = true;
    line.LagPoints = 30;
    line.PointsPerCast = 1.0f;
    line.PointMinutes = SKILLUP_MINUTES;
    line.SpendCopper = 1000000;
    WorldTravel::CraftReagent cloth;
    cloth.Item = 2996;
    cloth.PerCast = 1;
    cloth.HouseUnits = 40;
    cloth.HouseCopper = 50;
    line.Reagents = {cloth};

    auto const runOf = [&](WorldTravel::ErrandSnapshot const& snapshot)
    { return CraftRunOf(snapshot, here, bot.runSpeed); };
    auto const ranked = [&](WorldTravel::ErrandSnapshot const& snapshot)
    {
        Situation situation = base;
        situation.craftRun = runOf(snapshot);
        return Rank(bot, situation);
    };
    auto const crafts = [](Ranked const& rank)
    {
        return std::any_of(
            rank.options.begin(), rank.options.end(), [](Option const& option)
            { return option.kind == GoalKind::Errand && option.target == 0 && option.reason == "craft"; });
    };
    WorldTravel::ErrandSnapshot none = lag;
    none.Craft.Line.Reagents[0].HouseUnits = 0;
    WorldTravel::ErrandSnapshot noLag = lag;
    noLag.Craft.Line.LagPoints = 0;
    WorldTravel::ErrandSnapshot held = none;
    held.Craft.Line.Reagents[0].Bags = 30;
    WorldTravel::ErrandSnapshot distant = lag;
    distant.Craft.Line.LagPoints = 1;
    distant.Stops = {{1, at(600.0f), WorldTravel::SERVICE_TOWN}};
    WorldTravel::ErrandSnapshot vendor = lag;
    vendor.Craft.Line.Reagents[0].VendorCopper = 10;
    vendor.Stops.push_back({2, at(90.0f), WorldTravel::SERVICE_VENDOR | WorldTravel::SERVICE_SUPPLY_VENDOR});

    Ranked const lagRanked = ranked(lag);
    Ranked const noneRanked = ranked(none);
    Ranked const noLagRanked = ranked(noLag);
    Ranked const heldRanked = ranked(held);
    Ranked const farRanked = ranked(distant);
    CraftRun const vendorRun = runOf(vendor);
    float const vendorWalk = WorldTravel::WalkMinutes(90.0f, bot.runSpeed);
    auto const said = [&](char const* name, Ranked const& rank, WorldTravel::ErrandSnapshot const& snapshot)
    {
        CraftRun const run = runOf(snapshot);
        return std::string(name) + " " + WorldTravel::CraftCauseWord(WorldTravel::CraftTownOf(snapshot).Cause) +
               " worth " + std::to_string(static_cast<int>(run.worthCopper)) + (crafts(rank) ? " +craft" : " -");
    };
    Add(checks,
        "town run (EC42): a lagging line with cloth listed within its ceiling gets the planner's craft errand; nothing "
        "listed and nothing held gets none (nothing_buyable), nor does no lag; the cloth held makes the run without a "
        "listing; a 1-point lag does not pay the round trip to a town 600 yd off",
        crafts(lagRanked) && !crafts(noneRanked) &&
            WorldTravel::CraftTownOf(none).Cause == WorldTravel::CraftCause::NothingBuyable && !crafts(noLagRanked) &&
            crafts(heldRanked) && !crafts(farRanked),
        said("lag", lagRanked, lag) + ", " + said("none", noneRanked, none) + ", " + said("nolag", noLagRanked, noLag) +
            ", " + said("held", heldRanked, held) + ", " + said("far", farRanked, distant) + "; " + Summary(lagRanked));
    WorldTravel::ErrandSnapshot tried = lag;
    tried.Tried = WorldTravel::CraftTriedOf(lag);
    Ranked const triedRanked = ranked(tried);
    Add(checks, "town run (EC61): the line of the last run that made nothing gets no craft errand",
        crafts(lagRanked) && !crafts(triedRanked), said("tried", triedRanked, tried));
    Add(checks, "town run (EC42): the run's walk is to its farthest stop (the supply vendor beyond the town)",
        vendorRun.worthCopper > 0.0f && std::abs(vendorRun.walkMinutes - vendorWalk) < 0.01f,
        "walk " + std::to_string(vendorRun.walkMinutes) + " of " + std::to_string(vendorWalk));
    // EC18: a product that finds no room (full bags, nothing to sell) gets no run; a sellable slot or a product that
    // takes none gets it
    WorldTravel::ErrandSnapshot full = lag;
    full.FreeSlots = 0;
    full.Craft.Line.Slots = 1;
    WorldTravel::ErrandSnapshot sellable = full;
    sellable.SellableSlots = 1;
    WorldTravel::ErrandSnapshot slotless = full;
    slotless.Craft.Line.Slots = 0;
    Add(checks,
        "town run (EC18): a product with no room gets no craft run; a sellable slot, or a product that takes no slot, "
        "gets it",
        runOf(full).worthCopper == 0.0f && !crafts(ranked(full)) && runOf(sellable).worthCopper > 0.0f &&
            crafts(ranked(sellable)) && runOf(slotless).worthCopper > 0.0f,
        "full " + std::to_string(runOf(full).worthCopper) + ", sellable " +
            std::to_string(runOf(sellable).worthCopper));
}

// Economy EC2: the no-session row names per kind why it gave no session. Decide's causes by the furthest check a
// lagging profession's candidate passed: none offered, not possible, beyond the walk limit, no point, at its cap; each
// with its control (a lap in reach is weighed and chosen); a lagging crafter names no kind (economy EC42).
// Consistency over every input: nothing_possible has no kind past the walk check, no_point has one, a chosen
// verdict's kind is weighed; the choice itself is Decide's unchanged pass (Causes runs beside it on the same input)
inline void SessionCause(std::vector<Check>& checks)
{
    using SessionRules::Cause;
    using SessionRules::SessionKind;
    auto const at = [](SessionRules::SessionVerdict const& verdict, SessionKind kind)
    { return verdict.cause[static_cast<std::size_t>(kind)]; };
    auto const said = [&at](SessionRules::SessionVerdict const& verdict)
    {
        return std::string(SessionRules::ReasonWord(verdict.reason)) + " lap " +
               SessionRules::CauseWord(at(verdict, SessionKind::Lap)) + " fish " +
               SessionRules::CauseWord(at(verdict, SessionKind::Fish));
    };
    SessionRules::SkillState fishing;
    fishing.skill = SessionRules::FISHING_LINE;
    fishing.value = 1;
    fishing.max = 75;
    fishing.reference = 65;
    auto const input = [&fishing](std::vector<SessionRules::Candidate> candidates, std::uint32_t herbs = 1)
    {
        SessionRules::SessionInput in;
        in.ordersSinceSession = 5;
        in.skills = {LaggingHerbs(herbs, herbs + 64), fishing};
        in.candidates = std::move(candidates);
        return in;
    };
    auto const lapAt = [](double walk, double points, bool possible = true)
    { return SessionRules::Candidate{SessionKind::Lap, HERBALISM, 10.0, walk, points, possible}; };
    std::vector<SessionRules::SessionInput> const inputs = {
        input({}),                                                    // 0: nothing offered
        input({lapAt(1.0, 5.0, false)}),                              // 1: not possible
        input({lapAt(SessionRules::WALK_LIMIT_MINUTES + 1.0, 5.0)}),  // 2: too far
        input({lapAt(1.0, 0.0)}),                                     // 3: no point (nodes above the skill)
        input({lapAt(1.0, 5.0)}),                                     // 4: control, in reach
        input({lapAt(1.0, 5.0, false), lapAt(1.0, 0.0)}),             // 5: the furthest of a kind's candidates
    };
    std::vector<SessionRules::SessionVerdict> verdicts;
    std::string text;
    for (SessionRules::SessionInput const& in : inputs)
    {
        verdicts.push_back(SessionRules::Decide(in));
        text += said(verdicts.back()) + "; ";
    }
    SessionRules::SessionInput capped = input({lapAt(1.0, 5.0)}, 75);
    capped.skills.front().max = 75;
    SessionRules::SessionVerdict const cap = SessionRules::Decide(capped);
    text += said(cap);
    SessionRules::SessionInput crafting;
    crafting.ordersSinceSession = 5;
    crafting.skills = {LaggingHerbs(1, 65)};
    crafting.skills.front().crafter = true;
    SessionRules::SessionVerdict const crafter = SessionRules::Decide(crafting);
    text += "; crafter " + said(crafter);
    bool const ordered =
        at(verdicts[0], SessionKind::Lap) == Cause::NotOffered &&
        at(verdicts[1], SessionKind::Lap) == Cause::NotPossible && at(verdicts[2], SessionKind::Lap) == Cause::TooFar &&
        at(verdicts[3], SessionKind::Lap) == Cause::NoPoints && at(verdicts[4], SessionKind::Lap) == Cause::Weighed &&
        verdicts[4].chosen && at(verdicts[5], SessionKind::Lap) == Cause::NoPoints &&
        at(cap, SessionKind::Lap) == Cause::AtCap;
    bool const kinds = std::all_of(verdicts.begin(), verdicts.end(), [&at](SessionRules::SessionVerdict const& verdict)
                                   { return at(verdict, SessionKind::Fish) == Cause::NotOffered; });
    bool consistent = true;
    verdicts.push_back(cap);
    for (SessionRules::SessionVerdict const& verdict : verdicts)
    {
        Cause const furthest = std::max(at(verdict, SessionKind::Lap), at(verdict, SessionKind::Fish));
        consistent =
            consistent && (verdict.chosen                                            ? furthest == Cause::Weighed
                           : verdict.reason == SessionRules::Reason::NothingPossible ? furthest < Cause::NoPoints
                           : verdict.reason == SessionRules::Reason::NoPoint
                               ? furthest >= Cause::NoPoints && furthest < Cause::Weighed
                               : true);
    }
    Add(checks,
        "session cause (EC2): a lagging herbalist's lap names none offered, not possible, too far, no point, at cap "
        "(the furthest of its candidates); in reach it is weighed and chosen (control); the lagging fisher without a "
        "trip is not_offered; a lagging crafter alone is nothing_possible and names no kind (EC42); the causes agree "
        "with every verdict",
        ordered && kinds && consistent && verdicts[0].reason == SessionRules::Reason::NothingPossible &&
            verdicts[3].reason == SessionRules::Reason::NoPoint &&
            crafter.reason == SessionRules::Reason::NothingPossible && at(crafter, SessionKind::Lap) == Cause::None &&
            at(crafter, SessionKind::Fish) == Cause::None,
        text);
}

// Economy EC6a (EC.11): a catch-up trip (the fill's GatherNode with a zone, CatchUpRules.h) reaches the session past
// the lap's walk limit: its travel is the candidate's walk, its working time the trip's own; the same node without a
// zone is a lap where the bot stands and too far (control)
inline void SessionTrip(std::vector<Check>& checks)
{
    using SessionRules::Cause;
    using SessionRules::SessionKind;
    auto const rankedAt = [](std::uint32_t zone)
    {
        Snapshot bot = Bot(15, FLUSH);
        bot.skills = {{HERBALISM, 1, 75}};
        Situation situation = Base(15);
        GatherNode node;
        node.id = 83;
        node.skill = HERBALISM;
        node.required = 1;
        node.walkMinutes = 10.0f;
        node.zone = zone;
        node.gatherMinutes = static_cast<float>(SessionRules::TRIP_STAY_MINUTES);
        node.copperWorth = 60.0f;
        node.skillPoints = 30.0f;
        situation.nodes = {node};
        situation.sessionAsked = true;
        situation.session.ordersSinceSession = 5;
        situation.session.skills = {LaggingHerbs(1, 65)};
        return Rank(bot, situation);
    };
    auto const lapCause = [](Ranked const& ranked)
    {
        return ranked.session ? ranked.session->verdict.cause[static_cast<std::size_t>(SessionKind::Lap)] : Cause::None;
    };
    auto const said = [&lapCause](Ranked const& ranked)
    {
        return ranked.session ? std::string(SessionRules::ReasonWord(ranked.session->verdict.reason)) + " lap " +
                                    SessionRules::CauseWord(lapCause(ranked)) + " zone " +
                                    std::to_string(ranked.session->chosen.zone) + " walk " +
                                    std::to_string(ranked.session->chosen.walkMinutes) + " minutes " +
                                    std::to_string(ranked.session->verdict.minutes)
                              : std::string("none");
    };
    Ranked const trip = rankedAt(40);
    Ranked const lap = rankedAt(0);
    bool const chosen = trip.session && trip.session->verdict.chosen && trip.session->chosen.zone == 40 &&
                        trip.session->chosen.walkMinutes == 10.0 &&
                        trip.session->verdict.minutes == SessionRules::TRIP_STAY_MINUTES &&
                        lapCause(trip) == Cause::Weighed;
    bool const control = lap.session && !lap.session->verdict.chosen && lapCause(lap) == Cause::TooFar;
    Add(checks,
        "session trip (EC6a): a lagging herbalist's catch-up trip 10 min away is chosen with its zone, its travel as "
        "the walk and the trip's working time; the same node as a lap where the bot stands is too far (control)",
        chosen && control, said(trip) + "; " + said(lap));
}

// Economy EC6b: the plan's circuit is the chosen gather goal's. A checkpoint offers the lap where the bot stands first
// and a catch-up trip after it; the session chooses the trip, so the plan carries the trip's stops (the executor runs
// a circuit only when its first stop is the goal's target). Mutant: the first node with stops (the lap's). Control:
// the lap alone, no session asked, carries its own stops
inline void SessionTripStops(std::vector<Check>& checks)
{
    auto const herbs = [](std::uint32_t id, std::uint32_t zone, float walk, float points)
    {
        GatherNode node;
        node.id = id;
        node.stops = {id, id + 1};
        node.skill = HERBALISM;
        node.required = 1;
        node.walkMinutes = walk;
        node.zone = zone;
        node.gatherMinutes = static_cast<float>(zone ? SessionRules::TRIP_STAY_MINUTES : SessionRules::SESSION_MINUTES);
        node.copperWorth = 60.0f;
        node.skillPoints = points;
        return node;
    };
    Snapshot bot = Bot(15, FLUSH);
    bot.skills = {{HERBALISM, 1, 75}};
    Situation situation = Base(15);
    situation.nodes = {herbs(71, 0, 0.0f, 0.0f), herbs(83, 40, 10.0f, 30.0f)};
    situation.sessionAsked = true;
    situation.session.ordersSinceSession = 5;
    situation.session.skills = {LaggingHerbs(1, 65)};
    GoalPlan const trip = Goals::PlanGoals(bot, RouteContext{}, situation);
    Situation alone = Base(15);
    alone.nodes = {herbs(71, 0, 0.0f, 0.0f)};
    GoalPlan const lap = Goals::PlanGoals(bot, RouteContext{}, alone);
    std::uint32_t const tripFirst = trip.CircuitOf(83) ? 83 : 0;
    std::uint32_t const lapFirst = lap.CircuitOf(71) ? 71 : 0;
    bool const chosenTrip =
        trip.ranked.session && trip.ranked.session->verdict.chosen && trip.ranked.session->chosen.zone == 40;
    Add(checks,
        "session trip stops (EC6b): the session's trip behind a lap carries the trip's circuit (83), not the first "
        "node's (71, the mutant); the lap alone carries its own (control)",
        chosenTrip && tripFirst == 83 && situation.nodes.front().stops.front() == 71 && lapFirst == 71,
        "trip chosen " + std::to_string(chosenTrip) + ", trip plan first stop " + std::to_string(tripFirst) +
            ", lap plan first stop " + std::to_string(lapFirst));
}

// Economy EC6b (EC6b review A): a session under way is its line in its zone, not its first stop. A trip's session
// begins at stop 83 (herbalism, zone 40); after a level-up the re-plan finds 83 spent and offers the line's circuit
// there from 91: 91 is marked as the session and carries its stops, its start keeps the run and moves its goal to 91.
// Mutant: the first stop alone (the old rule) holds 91 not. Controls: the same line in another zone and another line in
// the zone are not marked, and the start of one ends the session `replaced`; a fishing session keeps its target rule
inline void SessionLineZone(std::vector<Check>& checks)
{
    auto const circuit = [](std::uint32_t id, std::uint16_t skill, std::uint32_t zone)
    {
        GatherNode node;
        node.id = id;
        node.stops = {id, id + 1};
        node.skill = skill;
        node.required = 1;
        node.walkMinutes = 1.0f;
        node.zone = zone;
        node.gatherMinutes = static_cast<float>(SessionRules::TRIP_STAY_MINUTES);
        node.copperWorth = 60.0f;
        node.skillPoints = 30.0f;
        return node;
    };
    auto plan = std::make_shared<GoalPlan>();
    plan->sessionAsked = true;
    SessionPlan chosen;
    chosen.verdict.chosen = true;
    chosen.verdict.minutes = SessionRules::TRIP_STAY_MINUTES;
    chosen.chosen = {SessionRules::SessionKind::Lap, HERBALISM, 45.0, 10.0, 30.0, true, 40};
    chosen.reference = 65;
    chosen.value = 1;
    plan->ranked.session = chosen;
    auto const runner = [&plan]()
    {
        GoalApply::BotGoals goals;
        goals.plan = plan;
        goals.ordersDone = 3;
        return goals;
    };
    Option trip = Made(GoalKind::Gather, 83, 0.1f);
    trip.session = true;
    trip.gatherLine = HERBALISM;
    trip.gatherZone = 40;
    GoalApply::BotGoals goals = runner();
    bool const began = GoalApply::StartSession(goals, trip, 1000).began;
    Goals::SessionGoal const goal = goals.sessionRun ? goals.sessionRun->goal : Goals::SessionGoal{};

    // the re-plan after a level-up: 83 spent, the fill offers the line's circuit in zone 40 from 91
    Snapshot bot = Bot(16, FLUSH);
    bot.skills = {{HERBALISM, 1, 75}, {MINING, 1, 75}};
    auto const replan = [&bot, &goal](GatherNode const& node)
    {
        Situation situation = Base(16);
        situation.sessionGoal = goal;
        situation.nodes = {node};
        return Goals::PlanGoals(bot, RouteContext{}, situation);
    };
    auto const marked = [](GoalPlan const& planned) -> Option const*
    {
        for (Option const& option : planned.ranked.options)
            if (option.session)
                return &option;
        return nullptr;
    };
    GoalPlan const kept = replan(circuit(91, HERBALISM, 40));
    GoalPlan const elsewhere = replan(circuit(93, HERBALISM, 41));
    GoalPlan const otherLine = replan(circuit(95, MINING, 40));
    Option const* keptOption = marked(kept);
    bool const keptMarked = keptOption && keptOption->target == 91 && kept.CircuitOf(91);
    // the old rule compared the first stop alone: a goal without its line and zone holds 91 not
    bool const mutant =
        !Goals::SessionHolds(Goals::SessionGoal{goal.kind, goal.target}, GoalKind::Gather, 91, HERBALISM, 40);
    bool const controls = !marked(elsewhere) && !marked(otherLine);

    GoalApply::BotGoals going = goals;
    Option next = keptOption ? *keptOption : Option{};
    GoalApply::SessionStart const on = GoalApply::StartSession(going, next, 2000);
    bool const goesOn = !on.ended && going.sessionRun && going.sessionRun->goal.target == 91;
    // the switch then ends the old goal's status (interrupted, not idle) with 91 in the slot: no end (run 3's Hittlic
    // ended `last_stop` there); the new goal's own end (idle) ends it (control)
    going.slot.Set(GoalApply::FromOption(next, GoalApply::Source::Planner, 2000));
    bool const switchKept = !GoalApply::NoteSessionEnd(going, false) && going.sessionRun.has_value();
    bool const ownEnd = GoalApply::NoteSessionEnd(going, true).has_value() && !going.sessionRun;
    GoalApply::BotGoals moved = goals;
    Option away = Made(GoalKind::Gather, 93, 0.1f);
    away.gatherLine = HERBALISM;
    away.gatherZone = 41;
    GoalApply::SessionStart const ended = GoalApply::StartSession(moved, away, 2000);
    Goals::SessionGoal const fishing{GoalKind::Fish, 7, 0, 0};
    bool const fish =
        Goals::SessionHolds(fishing, GoalKind::Fish, 7, 0, 0) && !Goals::SessionHolds(fishing, GoalKind::Fish, 8, 0, 0);
    Add(checks,
        "session line and zone (EC6b review A): after a level-up the re-plan's circuit of the trip's line in its zone "
        "from another first stop (91, 83 spent) is the session's, carries its stops and goes on with the run, its goal "
        "now 91, and the switch's end of the old status (not idle) ends it not; the old first-stop rule holds it not "
        "(mutant); the line in another zone or another line in the zone is not marked and its start ends the session "
        "replaced, the new goal's own end ends it, a fishing session keeps its target (controls)",
        began && goal.skill == HERBALISM && goal.zone == 40 && keptMarked && mutant && controls && goesOn &&
            switchKept && ownEnd && ended.ended && ended.end == GoalApply::SessionEnd::Replaced && fish,
        "began " + std::to_string(began) + ", goal " + std::to_string(goal.target) + "/" + std::to_string(goal.skill) +
            "/" + std::to_string(goal.zone) + ", kept marked " + std::to_string(keptMarked) + ", controls " +
            std::to_string(controls) + ", goes on " + std::to_string(goesOn) + ", switch kept " +
            std::to_string(switchKept) + ", own end " + std::to_string(ownEnd) + ", other zone end " +
            GoalApply::SessionEndWord(ended.end));
}

inline std::vector<Check> SyntheticChecks()
{
    std::vector<Check> checks;
    KindOrder(checks);
    Variation(checks);
    Session(checks);
    SessionCraft(checks);
    TownRunErrand(checks);
    SessionCause(checks);
    SessionTrip(checks);
    SessionTripStops(checks);
    SessionLineZone(checks);
    Broke(checks);
    FirstZone(checks);
    Errands(checks);
    Careful(checks);
    MidTrip(checks);
    StallNetRules(checks);
    NoFlapping(checks);
    OrderToItsEnd(checks);
    NeedLevelsCrossings(checks);
    WantedAtStop(checks);
    RestAndHearth(checks);
    LoneElite(checks);
    HearthInvariant(checks);
    Gathering(checks);
    Fishing(checks);
    Robust(checks);
    LogRows(checks);
    DungeonEnders(checks);
    ClassBreadcrumb(checks);
    OutsideGoal(checks);
    HiddenStops(checks);
    TargetsAndRepairs(checks);
    RepairDuringQuest(checks);
    RepairFirst(checks);
    SickSafeAreas(checks);
    SickGatherFish(checks);
    OwnStops(checks);
    Targets(checks);
    Routes(checks);
    HeldFromQuests(checks);
    QuestingOnly(checks);
    QuestingMember(checks);
    CompanyMember(checks);
    CompanyWishes(checks);
    CompanyShareHeld(checks);
    return checks;
}

// Information only: the microseconds of Rank over a busy situation (C2: a job stays well under a millisecond)
inline double RankMicroseconds()
{
    Snapshot bot = Bot(30, FLUSH);
    Situation situation = Base(30);
    for (std::uint32_t i = 0; i < 40; ++i)
    {
        situation.spots.push_back(Spot(100 + i, 300.0f + static_cast<float>(i), 80.0f, 28, 32));
    }
    auto const start = std::chrono::steady_clock::now();
    std::size_t kept = 0;
    for (std::uint32_t run = 0; run < TIMING_RUNS; ++run)
        kept += Goals::Rank(bot, situation).options.size();
    auto const elapsed = std::chrono::steady_clock::now() - start;
    double const total = std::chrono::duration<double, std::micro>(elapsed).count();
    return kept ? total / TIMING_RUNS : total;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
