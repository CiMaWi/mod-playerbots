/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALSTRENGTHHARNESS_H
#define _PLAYERBOT_GOALSTRENGTHHARNESS_H

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "GoalInterface.h"
#include "GoalModelHarness.h"
#include "StrengthRead.h"

// Strength SG6 (PLAN 3.3, 3.7): the choice in the planner, run by goal-model-selftest beside SyntheticChecks: the
// strength option's place in the order of kinds, no choice away from a checkpoint, the bot's memory across checkpoints
// through the planner state's own steps (GoalApply TakePlan, StartStrength, NoteStrengthEnd), and a table of
// synthetic bot states with the goal each takes with and without the choice. A header of its own, as
// GoalOfferHarness.h: the server's planner commands compile GoalModelHarness.h
namespace Planner
{
namespace GoalHarness
{
namespace StrengthBench
{
constexpr std::uint32_t TRAINER = 911;
constexpr std::uint32_t RIDING_TRAINER = 4732;
constexpr std::uint64_t SPELLS = 300;   // three waiting spells
constexpr std::uint64_t SPELL = 100;    // the cheapest of them
constexpr std::uint64_t RANK = 40000;   // the open riding rank
constexpr std::uint64_t MOUNT = 10000;  // its mount
constexpr std::uint32_t LEVEL = 20;
constexpr float WALK = 6.0f;
constexpr std::uint32_t RICH = 60000;  // pays the spells, the rank and its mount
constexpr std::uint32_t POOR = 50;     // below the cheapest spell

// One synthetic bot state: its parts as the map thread reads them (level, gear), what its needs list holds (the
// training need's spells, the open riding rank), its gold and earn rate, its memory and the choice it should get
struct State
{
    std::string name;
    Strength::Parts parts;
    bool training{false};
    bool riding{false};
    std::uint32_t money{RICH};
    float earn{10.0f};  // copper per minute
    Strength::Memory memory{};
    Strength::Remedy remedy{Strength::Remedy::None};
    Strength::Reason reason{Strength::Reason::Fine};
};

inline Strength::Parts PartsAt(float gearLag = 0.0f, std::uint32_t waiting = 0, std::uint32_t trainLag = 0,
                               std::uint32_t rideRank = 0)
{
    Strength::Parts parts;
    parts.level = LEVEL;
    parts.gearLag = gearLag;
    parts.trainWaiting = waiting;
    parts.trainLag = trainLag;
    parts.rideRankLevel = rideRank;
    return parts;
}

// The needs list the job computes for the state: the training need (due, funded by the gold), the open riding rank
// and, when the gold pays it whole, the riding need upkeep buys now
inline UpkeepNeeds::NeedList NeedsOf(State const& state)
{
    UpkeepNeeds::NeedList list;
    if (state.training)
    {
        UpkeepNeeds::Need need;
        need.order = UpkeepNeeds::NeedOrder::Training;
        need.kind = UpkeepKind::TrainerSpell;
        need.copper = SPELLS;
        need.cheapest = SPELL;
        need.funded = std::min<std::uint64_t>(state.money, SPELLS);
        need.due = true;
        need.trainer = TRAINER;
        need.units = state.parts.trainWaiting;
        need.levelsBehind = state.parts.trainLag;
        list.needs.push_back(need);
    }
    if (state.riding)
    {
        UpkeepNeeds::RankValue rank;
        rank.training = RANK;
        rank.mount = MOUNT;
        rank.reqLevel = static_cast<std::uint8_t>(state.parts.rideRankLevel);
        rank.eligible = true;
        list.ranks.push_back(rank);
        if (state.money >= RANK + MOUNT)
        {
            UpkeepNeeds::Need need;
            need.order = UpkeepNeeds::NeedOrder::Riding;
            need.kind = UpkeepKind::Riding;
            need.copper = RANK + MOUNT;
            need.funded = state.money;
            need.due = true;
            need.trainer = RIDING_TRAINER;
            list.needs.push_back(need);
        }
    }
    return list;
}

// The situation as the map thread and the job fill it (PlannerService.cpp GoalsInputsOf, PlannerQuests.cpp): the
// needs through the bridge with the own stops' walks, at a checkpoint the parts completed from the needs list and the
// prices from it
inline Situation SituationOf(Snapshot const& bot, State const& state, bool checkpoint, RoutePlan const& route)
{
    Situation situation = Base(LEVEL);
    situation.route = &route;
    UpkeepNeeds::NeedList const list = NeedsOf(state);
    NeedBridge::Fill(situation, NeedBridge::InputsOf(list));
    for (OwnStop* stop : {&situation.training, &situation.riding})
        if (stop->due)
            stop->walkMinutes = WALK;
    situation.strengthAsked = checkpoint;
    situation.strength.memory = state.memory;
    if (checkpoint)
    {
        situation.strength.parts = state.parts;
        Strength::CompleteParts(situation.strength.parts, list);
        situation.strength.money = Strength::MoneyOf(list, bot.money, situation.reserveCopper, state.earn);
        situation.strength.read = true;
    }
    return situation;
}

inline std::string TopWord(Ranked const& ranked)
{
    Option const* top = Top(ranked);
    return top ? ChoiceWord(*top) + " " + top->reason + (top->strength ? " (strength)" : "") : std::string("none");
}

inline std::string ChoiceText(Ranked const& ranked)
{
    if (!ranked.strength)
        return "no choice";
    Strength::Choice const& choice = ranked.strength->choice;
    std::string text =
        std::string(Strength::RemedyWord(choice.remedy)) + " " + std::string(Strength::ReasonWord(choice.reason));
    if (choice.part)
        text += " " + std::string(Strength::PartWord(*choice.part)) + " lag " +
                std::to_string(static_cast<int>(choice.lag)) + " sum " + std::to_string(choice.sum);
    return text;
}

inline bool Marked(Ranked const& ranked)
{
    return std::any_of(ranked.options.begin(), ranked.options.end(),
                       [](Option const& option) { return option.strength; });
}
}  // namespace StrengthBench

inline std::vector<Check> StrengthChecks()
{
    using namespace StrengthBench;
    using Strength::Reason;
    using Strength::Remedy;
    std::vector<Check> checks;

    // The order of kinds with a strength option (QU37 with SG.5): the class quest, then strength, then the quest goal;
    // the needs' due trip keeps its due place when it is the strength visit
    Option classTrip = Made(GoalKind::Quest, 7, 1.0f);
    classTrip.targetType = TargetType::Camp;
    Option earning = Made(GoalKind::Money, 8, 0.5f);
    earning.strength = true;
    Option quest = Made(GoalKind::Quest, 0, 100.0f);
    quest.targetType = TargetType::Route;
    Option grind = Made(GoalKind::Grind, 9, 200.0f);
    Option visit = Made(GoalKind::Errand, TRAINER, 0.1f);
    visit.due = true;
    visit.strength = true;
    Ranked const ordered = Fresh({grind, quest, earning, classTrip, visit});
    std::vector<Tier> tiers;
    for (Option const& option : ordered.options)
        tiers.push_back(TierOf(option));
    Add(checks,
        "strength (SG6): a strength option ranks after the class quest and before the quest goal; the needs' due trip "
        "marked as strength stays due",
        tiers == std::vector<Tier>{Tier::Due, Tier::ClassQuest, Tier::Strength, Tier::Quest, Tier::Interest} &&
            std::string(TierWord(Tier::Strength)) == "strength",
        Summary(ordered));

    // Training far behind, the gold pays and the needs offer the trainer trip: away from a checkpoint no choice and
    // the trip is the needs' own; at a checkpoint Choose names it and the same trip is marked, still due. An earning
    // (SG8) builds no option yet
    State far{"training far, paid", PartsAt(0.0f, 4, 2), true};
    Snapshot const rich = Bot(LEVEL, RICH);
    RoutePlan const route = NearRoute(rich, Base(LEVEL), 8000.0f, 2000.0f, 20.0f);
    Ranked const away = Rank(rich, SituationOf(rich, far, false, route));
    Ranked const at = Rank(rich, SituationOf(rich, far, true, route));
    State shortOf = far;
    shortOf.money = POOR;
    Snapshot const poor = Bot(LEVEL, POOR);
    Ranked const earn = Rank(poor, SituationOf(poor, shortOf, true, route));
    Option const* top = Top(at);
    Add(checks,
        "strength (SG6): no choice away from a checkpoint; at one Choose names the trainer and marks the needs' trip, "
        "still due; an earning chosen builds no option before SG8",
        !away.strength && !Marked(away) && TopIs(away, GoalKind::Errand, TRAINER, TRAINING_REASON) && at.strength &&
            at.strength->choice.remedy == Remedy::Train && at.strength->choice.reason == Reason::Holds && top &&
            top->strength && top->due && TierOf(*top) == Tier::Due && earn.strength &&
            earn.strength->choice.remedy == Remedy::Earn && !Marked(earn),
        TopWord(away) + " / " + ChoiceText(at) + ": " + TopWord(at) + " / " + ChoiceText(earn) + ": " + TopWord(earn));

    // The memory across checkpoints, through the planner state's steps: the first takes the trip and its end remembers
    // it; the next does not choose it again; a fine reading forgets it; far again, a lag grown by one, a purse that
    // covers what an earning lacked: chosen again
    GoalApply::BotGoals goals;
    std::uint32_t nowMs = 100;
    auto const plan = [&goals, &route](State state)
    {
        state.memory = goals.strength;
        Snapshot const bot = Bot(LEVEL, state.money);
        GoalPlan made;
        made.ranked = Rank(bot, SituationOf(bot, state, true, route));
        GoalApply::TakePlan(goals, std::make_shared<GoalPlan const>(std::move(made)), 0);
        return goals.plan->ranked.strength ? goals.plan->ranked.strength->choice : Strength::Choice{};
    };
    // The plan's first option starts and its status ends: whether it ran as the strength goal
    auto const run = [&goals, &nowMs]()
    {
        if (goals.plan->ranked.options.empty())
            return false;
        Option const& taken = goals.plan->ranked.options.front();
        nowMs += 100;
        goals.slot.Set(GoalApply::FromOption(taken, GoalApply::Source::Planner, nowMs));
        GoalApply::StartStrength(goals, taken, nowMs);
        bool const ran = goals.strengthRun.has_value();
        GoalApply::NoteStrengthEnd(goals);
        return ran;
    };
    std::size_t const training = static_cast<std::size_t>(Strength::Part::Training);
    std::string detail;
    auto const note = [&detail](char const* step, Strength::Choice const& choice)
    {
        detail += std::string(detail.empty() ? "" : "; ") + step + " " +
                  std::string(Strength::RemedyWord(choice.remedy)) + " " +
                  std::string(Strength::ReasonWord(choice.reason));
    };
    Strength::Choice const first = plan(far);
    bool const firstRan = run();
    note("first", first);
    bool const kept = goals.strength[training].kept && goals.strength[training].lag == 2.0f;
    Strength::Choice const again = plan(far);
    bool const againRan = run();
    note("again", again);
    State fine = far;
    fine.training = false;
    fine.parts = PartsAt();
    Strength::Choice const calm = plan(fine);
    note("fine", calm);
    bool const forgotten = !goals.strength[training].kept;
    Strength::Choice const anew = plan(far);
    bool const anewRan = run();
    note("far again", anew);
    State grown = far;
    grown.parts = PartsAt(0.0f, 4, 3);
    Strength::Choice const grew = plan(grown);
    run();
    note("lag grown", grew);
    Strength::Choice lacked;
    lacked.part = Strength::Part::Training;
    lacked.remedy = Remedy::Earn;
    lacked.cost = static_cast<std::uint32_t>(SPELLS);
    goals.strength = Strength::Remember(goals.strength, lacked, grown.parts);
    State poorGrown = grown;
    poorGrown.money = POOR;
    Strength::Choice const held = plan(poorGrown);
    note("earning ended, purse short", held);
    Strength::Choice const covered = plan(grown);
    note("purse covers", covered);
    Add(checks,
        "strength (SG6): the memory across checkpoints: a trip's end remembers it, the next checkpoint does not choose "
        "it again, a fine reading forgets it, far again, a lag grown by one or a purse that covers are chosen again",
        first.remedy == Remedy::Train && firstRan && kept && again.reason == Reason::NotAgain &&
            again.remedy == Remedy::None && !againRan && calm.reason == Reason::Fine && forgotten &&
            anew.remedy == Remedy::Train && anewRan && grew.remedy == Remedy::Train &&
            held.reason == Reason::NotAgain && held.sum == SPELLS && covered.remedy == Remedy::Train,
        detail);

    // A strength goal another goal replaces before its status ends is remembered at that start (StartStrength)
    GoalApply::BotGoals swapped;
    GoalPlan chosen;
    chosen.ranked = Rank(rich, SituationOf(rich, far, true, route));
    GoalApply::TakePlan(swapped, std::make_shared<GoalPlan const>(std::move(chosen)), 0);
    bool started = false;
    if (!swapped.plan->ranked.options.empty())
    {
        Option const& trip = swapped.plan->ranked.options.front();
        swapped.slot.Set(GoalApply::FromOption(trip, GoalApply::Source::Planner, 100));
        GoalApply::StartStrength(swapped, trip, 100);
        started = swapped.strengthRun.has_value() && !swapped.strength[training].kept;
    }
    swapped.slot.Set(GoalApply::FromOption(quest, GoalApply::Source::Planner, 200));
    GoalApply::StartStrength(swapped, quest, 200);
    Add(checks, "strength (SG6): a strength goal another goal replaces is remembered at that goal's start",
        started && !swapped.strengthRun && swapped.strength[training].kept && swapped.strength[training].lag == 2.0f,
        std::string(started ? "run started" : "no run") + (swapped.strength[training].kept ? ", remembered" : ""));

    // The bench's synthetic states (the recorded goal rows hold no strength state): per state the choice, and the goal
    // taken away from a checkpoint and at one. SG6 changes no goal: the trainer and riding visits it names are the
    // needs' due trips already first, the buy trip and the earning build nothing until SG7 and SG8
    Strength::Memory remembered{};
    Strength::Choice visited;
    visited.part = Strength::Part::Training;
    visited.remedy = Remedy::Train;
    remembered = Strength::Remember(remembered, visited, PartsAt(0.0f, 4, 2));
    std::vector<State> states;
    states.push_back({"all fine", PartsAt(), false, false, RICH, 10.0f, {}, Remedy::None, Reason::Fine});
    states.push_back(
        {"training far, paid", PartsAt(0.0f, 4, 2), true, false, RICH, 10.0f, {}, Remedy::Train, Reason::Holds});
    states.push_back({"training far, short, 25 min to earn",
                      PartsAt(0.0f, 4, 2),
                      true,
                      false,
                      POOR,
                      10.0f,
                      {},
                      Remedy::Earn,
                      Reason::Holds});
    states.push_back({"training far, short, 125 min to earn",
                      PartsAt(0.0f, 4, 2),
                      true,
                      false,
                      POOR,
                      2.0f,
                      {},
                      Remedy::None,
                      Reason::Bound});
    states.push_back(
        {"riding far, paid", PartsAt(0.0f, 0, 0, 17), false, true, RICH, 10.0f, {}, Remedy::Ride, Reason::Holds});
    states.push_back(
        {"gear far, no price known", PartsAt(9.0f), false, false, RICH, 10.0f, {}, Remedy::None, Reason::NoRemedy});
    states.push_back({"training far, visited before", PartsAt(0.0f, 4, 2), true, false, RICH, 10.0f, remembered,
                      Remedy::None, Reason::NotAgain});
    for (State const& state : states)
    {
        Snapshot const bot = Bot(LEVEL, state.money);
        Ranked const off = Rank(bot, SituationOf(bot, state, false, route));
        Ranked const on = Rank(bot, SituationOf(bot, state, true, route));
        std::string const before = TopWord(off);
        std::string const after = TopWord(on);
        bool const same = before == after.substr(0, after.find(" (strength)"));
        Add(checks, "strength state: " + state.name,
            on.strength && on.strength->choice.remedy == state.remedy && on.strength->choice.reason == state.reason &&
                same,
            ChoiceText(on) + "; goal " + before + " -> " + after + (same ? ", unchanged" : ", CHANGED"));
    }
    // The buy trip (SG7): gear far behind, a typical price the purse covers and an auctioneer within the bound make one
    // strength errand of its own (no stop the needs made due), ranked by the strength tier; a way beyond the bound, a
    // sick bot or no checkpoint makes none
    State gearFar{"gear far", PartsAt(10.0f), false};
    auto const buyAt = [&](Snapshot const& bot, bool asked, float way)
    {
        Situation situation = SituationOf(bot, gearFar, asked, route);
        situation.strength.money.gearPrice = 5000;
        situation.strength.gearWayMinutes = way;
        return Rank(bot, situation);
    };
    auto const buyOption = [](Ranked const& ranked) -> Option const*
    {
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Errand && option.reason == STRENGTH_GEAR_REASON)
                return &option;
        return nullptr;
    };
    Ranked const buy = buyAt(rich, true, 4.0f);
    Ranked const bound = buyAt(rich, true, 45.0f);
    Ranked const notAsked = buyAt(rich, false, 4.0f);
    Snapshot sickBot = rich;
    sickBot.sickMs = 60000;
    Ranked const sick = buyAt(sickBot, true, 4.0f);
    Option const* trip = buyOption(buy);
    Add(checks,
        "strength (SG7): a price the purse covers and an auctioneer 4 minutes away make the buy errand, marked "
        "strength "
        "in the strength tier; 45 minutes away it is bound, away from a checkpoint or sick there is none",
        buy.strength && buy.strength->choice.remedy == Remedy::Buy && trip && trip->strength && !trip->due &&
            TierOf(*trip) == Tier::Strength && trip->target == 0 && bound.strength &&
            bound.strength->choice.reason == Reason::Bound && !buyOption(bound) && !notAsked.strength &&
            !buyOption(notAsked) && !buyOption(sick),
        ChoiceText(buy) + " / " + ChoiceText(bound) + " / " + TopWord(buy));

    // The checkpoint gap (SG6 review): a plan asked before the checkpoint is taken after it. It made no choice, so the
    // strength flag stays and the next plan is asked; that plan carries the choice and taking it spends the flag
    GoalApply::BotGoals flagged;
    GoalPlan early;
    early.ranked = Rank(rich, SituationOf(rich, gearFar, false, route));
    early.strengthAsked = false;
    flagged.strengthDue = true;  // EndRouteOrder of a done order, after the early plan was asked
    GoalApply::TakePlan(flagged, std::make_shared<GoalPlan const>(std::move(early)), 0);
    bool const askAgain = GoalApply::SpendStrength(flagged);
    bool const stays = flagged.strengthDue && !flagged.plan->ranked.strength;
    Situation lateSituation = SituationOf(rich, gearFar, flagged.strengthDue, route);
    GoalPlan late;
    late.ranked = Rank(rich, lateSituation);
    late.strengthAsked = lateSituation.strengthAsked;
    GoalApply::TakePlan(flagged, std::make_shared<GoalPlan const>(std::move(late)), 0);
    bool const chose = flagged.plan->ranked.strength.has_value();
    bool const askedOnce = !GoalApply::SpendStrength(flagged);
    Add(checks,
        "strength (SG7): a plan asked before the checkpoint leaves the strength flag and asks the next plan; that plan "
        "makes the choice and spends the flag",
        askAgain && stays && chose && askedOnce && !flagged.strengthDue && !GoalApply::SpendStrength(flagged),
        std::string(askAgain ? "asks again" : "no ask") + (stays ? ", flag stays" : "") + (chose ? ", chose" : "") +
            (flagged.strengthDue ? ", flag left" : ", spent"));

    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
