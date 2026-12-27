/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TESTS_CRAFTQUESTHARNESS_H
#define PLAYERBOTS_TESTS_CRAFTQUESTHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "GoalModelHarness.h"
#include "QuestFailBook.h"

// Profession coverage WPC45b: the trip to the skill path's quest, through the planner job's own PlanGoals over a built
// quest index: its place in the order of kinds, its minutes, and when there is none
namespace Planner
{
namespace GoalHarness
{
constexpr std::uint32_t CRAFT_QUEST = 5283;
constexpr std::uint32_t CRAFT_NEAR_GIVER = 95001;
constexpr std::uint32_t CRAFT_FAR_GIVER = 95002;
constexpr std::uint32_t CRAFT_ENDER = 95003;

// A grey quest without an objective of its own, given 1,600 and 3,000 yards away and ended 2,400 yards the other way
inline QuestIndex CraftIndex(Place const& at)
{
    QuestGather gather;
    QuestRecord quest;
    quest.id = CRAFT_QUEST;
    quest.level = 20;
    quest.minLevel = 10;
    quest.xpBase = 1000;
    gather.quests = {quest};
    auto const stand = [&](std::uint32_t entry, float yards, bool ender)
    {
        gather.places.push_back({at.map, at.x + yards, at.y, at.z, entry, false, ELWYNN, GOLDSHIRE_AREA, NO_CAMP});
        gather.relations.push_back({CRAFT_QUEST, entry, false, ender});
    };
    stand(CRAFT_FAR_GIVER, 3000.0f, false);
    stand(CRAFT_NEAR_GIVER, 1600.0f, false);
    stand(CRAFT_ENDER, -2400.0f, true);
    return QuestIndex::Build(std::move(gather));
}

inline Option const* CraftOption(Ranked const& ranked)
{
    for (Option const& option : ranked.options)
        if (option.craftQuest)
            return &option;
    return nullptr;
}

inline bool CraftDropped(Ranked const& ranked, std::string const& reason)
{
    return std::any_of(ranked.dropped.begin(), ranked.dropped.end(), [&reason](Dropped const& dropped)
                       { return dropped.kind == GoalKind::Quest && dropped.reason == reason; });
}

inline std::vector<Check> CraftQuestChecks()
{
    std::vector<Check> checks;
    Snapshot plain = Bot(60, FLUSH);
    Snapshot bot = plain;
    bot.craftQuest = CRAFT_QUEST;
    bot.craftMinutes = 30.0f;
    QuestIndex const index = CraftIndex(bot.position);
    RouteContext context;
    context.quests = &index;
    Situation const base = Base(60);
    RoutePlan const near = NearRoute(bot, base, 600.0f, 0.0f, 6.0f);
    Situation routed = base;
    routed.route = &near;
    auto const at = [&bot](Option const* option, float yards)
    { return option && std::abs(option->place.x - bot.position.x - yards) < 1.0f; };

    // The trip, and the order of kinds around it
    GoalPlan const plan = PlanGoals(bot, context, routed);
    Option const* const trip = CraftOption(plan.ranked);
    Add(checks, "craft quest: a trip to the nearest giver, a camp, before the next quest order",
        trip && trip == Top(plan.ranked) && trip->targetType == TargetType::Camp && at(trip, 1600.0f) &&
            trip->reason == CRAFT_QUEST_REASON && TierOf(*trip) == Tier::Session && plan.ranked.options.size() == 2 &&
            IsRoute(plan.ranked.options[1]) && !plan.craftNoWay && !plan.ranked.craftTooFar,
        Summary(plan.ranked));
    if (!trip)
        return checks;
    Option classTrip = Made(GoalKind::Quest, 7, 0.01f);
    classTrip.targetType = TargetType::Camp;
    Option strength = Made(GoalKind::Money, 8, 0.01f);
    strength.strength = true;
    Option session = Made(GoalKind::Gather, 82, 0.01f);
    session.session = true;
    Option need = Made(GoalKind::Errand, 4, 0.01f);
    Option route = Made(GoalKind::Quest, 0, 1000.0f);
    route.targetType = TargetType::Route;
    Option far = route;
    far.target = 12;
    far.reason = ROUTE_FAR_REASON;
    Option lap = Made(GoalKind::Gather, 83, 1000.0f);
    lap.ownInterest = true;
    Option const grind = Made(GoalKind::Grind, 9, 1000.0f);
    Ranked const ordered = Fresh({grind, lap, route, *trip, session, strength, classTrip, need});
    std::vector<std::uint32_t> targets;
    for (Option const& option : ordered.options)
        targets.push_back(option.target);
    Add(checks,
        "craft quest: a need, a class quest, a strength goal and a due session come first at a hundredth of a figure, "
        "a quest order, a lap and a grind after it at a thousand (mutant: the flag tested after the class quests' "
        "rule)",
        targets == std::vector<std::uint32_t>{4, 7, 8, 82, trip->target, 0, 83, 9}, Summary(ordered));
    Add(checks, "craft quest: the far route comes after it too", Top(Fresh({far, *trip}))->craftQuest, "");

    // Its minutes
    Snapshot dear = bot;
    dear.craftMinutes = trip->minutes;
    Ranked const just = PlanGoals(dear, context, routed).ranked;
    dear.craftMinutes = trip->minutes - 0.01f;
    Ranked const above = PlanGoals(dear, context, routed).ranked;
    Add(checks, "craft quest: a trip as long as the quest is worth is offered, a longer one is not and says too_far",
        CraftOption(just) && !just.craftTooFar && !CraftOption(above) && above.craftTooFar == CRAFT_QUEST &&
            std::abs(above.craftFarMinutes - trip->minutes) < 0.001f && CraftDropped(above, "too_far"),
        Summary(above));

    // The near route that takes the quest, and one that works it for another bot's place in it
    RoutePlan taking = near;
    taking.orders.front().expected.push_back({CRAFT_QUEST, ORDER_TAKE, 0});
    RoutePlan handing = near;
    handing.orders.front().expected.push_back({CRAFT_QUEST, ORDER_HAND_IN, 0});
    Situation carried = base;
    carried.route = &taking;
    Ranked const byRoute = PlanGoals(bot, context, carried).ranked;
    dear.craftMinutes = 1.0f;
    Ranked const farByRoute = PlanGoals(dear, context, carried).ranked;
    carried.route = &handing;
    Ranked const notByRoute = PlanGoals(bot, context, carried).ranked;
    Add(checks, "craft quest: none where the near route takes it, nor a word that it is too far",
        !CraftOption(byRoute) && Top(byRoute) && IsRoute(*Top(byRoute)) && TierOf(*Top(byRoute)) == Tier::Quest &&
            !farByRoute.craftTooFar && CraftOption(notByRoute),
        Summary(byRoute) + " / " + Summary(notByRoute));

    // In the log and complete: the trip goes to its hand-in
    Snapshot held = bot;
    held.quests = {{CRAFT_QUEST, QuestPlan::SLOT_COMPLETE, {}}};
    Ranked const handIn = PlanGoals(held, context, routed).ranked;
    Option const* const step = CraftOption(handIn);
    Situation away = routed;
    away.awayQuests = {CRAFT_QUEST};
    Add(checks, "craft quest: complete in the log, the trip goes to its hand-in; none while its ender is away",
        step && step->targetType == TargetType::Step && step->target == CRAFT_QUEST && at(step, -2400.0f) &&
            TierOf(*step) == Tier::Session && !CraftOption(PlanGoals(held, context, away).ranked),
        Summary(handIn));

    Ranked const goneGiver = PlanGoals(bot, context, away).ranked;
    Add(checks, "craft quest: no trip to its giver while that is gone, nor a word that there is no way",
        !CraftOption(goneGiver) && !PlanGoals(bot, context, away).craftNoWay, Summary(goneGiver));

    // Given up: once it is offered, twice it is not, taken or not (the record's own reading, PlannerFill.cpp)
    QuestFail::Book record;
    std::string offered;
    for (std::uint32_t round = 1; round <= 2; ++round)
    {
        record.Note(plain.bot, CRAFT_QUEST, "timeout", 10, round);
        Situation fed = routed;
        fed.givenUpQuests = QuestFail::GivenUp(record.RowsOf(plain.bot), ClassQuests::GIVE_UP_LIMIT);
        for (Snapshot const* who : {&bot, &held})
            offered += CraftOption(PlanGoals(*who, context, fed).ranked) ? '1' : '0';
    }
    Add(checks, "craft quest: given up once it is offered, given up twice it is not", offered == "1100", offered);

    // What the bot may not take has no trip: it would stand before the giver without an order
    Snapshot refused = TakeFixture::Answered(bot, context);
    refused.takeable.clear();
    Snapshot rewarded = bot;
    rewarded.rewardedQuests = {CRAFT_QUEST};
    Add(checks, "craft quest: none for a quest the game refuses or the bot has done",
        !CraftOption(Goals::PlanGoals(refused, context, routed).ranked) &&
            !CraftOption(PlanGoals(rewarded, context, routed).ranked),
        "");

    // No way, a search cut short, and a sick bot
    RouteContext none = context;
    none.travel = [](Place const&, Place const&) { return TRAVEL_NO_ROUTE; };
    RouteContext capped = context;
    capped.travel = [](Place const&, Place const&) { return TRAVEL_CAPPED; };
    RouteContext oneWay = context;
    oneWay.travel = [&bot](Place const&, Place const& to)
    { return to.x > bot.position.x + 2000.0f ? 600.0f : TRAVEL_NO_ROUTE; };
    GoalPlan const stranded = PlanGoals(bot, none, routed);
    GoalPlan const cut = PlanGoals(bot, capped, routed);
    GoalPlan const second = PlanGoals(bot, oneWay, routed);
    std::size_t const caller = static_cast<std::size_t>(RouteCaller::CraftQuest);
    Add(checks,
        "craft quest: without a way the plan names it for the next bills; a search cut short says nothing of it; the "
        "farther giver serves where the nearer has no way",
        !CraftOption(stranded.ranked) && stranded.craftNoWay == CRAFT_QUEST &&
            stranded.routeGaps.noRoute[caller] == 2 && !CraftOption(cut.ranked) && !cut.craftNoWay &&
            cut.routeGaps.capped[caller] == 2 && !second.craftNoWay && at(CraftOption(second.ranked), 3000.0f) &&
            CraftOption(second.ranked)->minutes == 10.0f,
        Summary(second.ranked));
    Snapshot sick = bot;
    sick.sickMs = 60000;
    Ranked const rests = PlanGoals(sick, context, routed).ranked;
    Add(checks, "craft quest: a sick bot drops it, as a class quest's trip",
        !CraftOption(rests) && CraftDropped(rests, SICK_REASON), Summary(rests));

    // Without the path's quest the plan is as before: no trip, and the same options in the same order
    GoalPlan const without = PlanGoals(plain, context, routed);
    Ranked rest = plan.ranked;
    rest.options.erase(rest.options.begin());
    Add(checks, "craft quest: without one every other option and their order are the same (control)",
        !CraftOption(without.ranked) && SameOptions(without.ranked, rest) && !without.craftNoWay &&
            without.routeGaps.noRoute[caller] == 0,
        Summary(without.ranked));

    // The replan: it waits for the order under way, and keeps its place while the fresh plan does not offer it
    ReplanInput in;
    in.current = {GoalKind::Quest, 0, 1000.0f, false, false, TargetType::Route};
    in.delta.situation = true;
    in.orderRuns = true;
    Ranked const both = Fresh({route, *trip});
    in.fresh = &both;
    Replan const waits = ReplanDecision(in);
    in.delta = {};
    in.delta.orderEnd = true;
    Replan const starts = ReplanDecision(in);
    in.current = {GoalKind::Quest, trip->target, 0.1f, false, false, TargetType::Camp, true};
    in.orderRuns = false;
    in.delta = {};
    in.delta.situation = true;
    Ranked const ordinary = Fresh({route});
    in.fresh = &ordinary;
    Replan const goesOn = ReplanDecision(in);
    Ranked const lagging = Fresh({route, strength});
    in.fresh = &lagging;
    Replan const yields = ReplanDecision(in);
    Add(checks,
        "craft quest: the trip starts at the running order's end; under way no quest order replaces it, a strength "
        "goal "
        "does (mutant: the current goal without its flag, a class quest's)",
        waits.verdict == ReplanVerdict::Stay && waits.deferred && starts.verdict == ReplanVerdict::Switch &&
            starts.chosen && starts.chosen->craftQuest && goesOn.verdict == ReplanVerdict::Stay &&
            yields.verdict == ReplanVerdict::Switch && yields.chosen && yields.chosen->strength,
        std::string(ReplanWord(waits.verdict)) + " " + ReplanWord(starts.verdict) + " " + ReplanWord(goesOn.verdict) +
            " " + ReplanWord(yields.verdict));
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
