/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALSTRENGTHHARNESS_H
#define _PLAYERBOT_GOALSTRENGTHHARNESS_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "GoalDungeonHarness.h"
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

// Dungeons-2 WE9 (WE.6, plan 3.6): strength's gear remedy `dungeon` in the planner. The search: a gear option only at
// strength's place (strength, its tier, the choice `dungeon`, a checkpoint with the parts read), never while a
// purpose lives or in a group. The rows: buy, then the dungeon, then earn; a request that ended is not repeated inside
// strength's memory, nor one assembly's memory blocks; a capped candidate leaves the choice to earn
inline void GearDungeonChecks(std::vector<Check>& checks, GatherNode const& circuit)
{
    using Strength::Reason;
    using Strength::Remedy;
    using StrengthBench::ChoiceText;
    using StrengthBench::TopWord;
    Draws draw{GEAR_SEED + 1};
    std::uint32_t made = 0;
    std::uint32_t lives = 0;
    std::string misplaced;
    std::string living;
    for (std::uint32_t index = 0; index < GEAR_CASES; ++index)
    {
        GearCase const gear = GearCaseOf(draw);
        Situation const filled = FilledGear(gear.bot, gear.situation);
        Ranked const ranked = Rank(gear.bot, filled);
        bool const chose = ranked.strength && ranked.strength->choice.remedy == Remedy::Dungeon;
        bool const asked = gear.situation.strengthAsked && gear.situation.strength.read;
        for (Option const& option : ranked.options)
            if (IsGear(option))
            {
                ++made;
                if (!option.strength || TierOf(option) != Tier::Strength || !chose || !asked)
                    NoteCase(misplaced, index);
            }
        if ((!asked && chose) || (!gear.situation.strengthAsked && GearFor(ranked)))
            NoteCase(misplaced, index);
        if (gear.bot.purpose || gear.bot.groupSize)
        {
            if (asked && Strength::LevelOf(Strength::Part::Gear, gear.bot.strength) == Strength::PartLevel::FarBehind)
                ++lives;
            if (GearFor(ranked) || chose || filled.strength.dungeonOk)
                NoteCase(living, index);
        }
    }
    Add(checks,
        "strength WE9 (search): a gear option is strength's, in its tier, only with the choice dungeon at a checkpoint "
        "with the parts read",
        made > 0 && misplaced.empty(),
        std::to_string(GEAR_CASES) + " cases, " + std::to_string(made) + " gear options" +
            (misplaced.empty() ? "" : "; misplaced:" + misplaced));
    Add(checks,
        "strength WE9 (search): never while a purpose lives or in a group: no figure, no choice dungeon, no option",
        lives > 0 && living.empty(),
        std::to_string(lives) + " far behind with a purpose or a group" + (living.empty() ? "" : "; living:" + living));

    // The order (WE.6): a purse that pays and an auctioneer near buy; a short purse with an earn circuit and an
    // eligible dungeon asks for it (so does a full purse with the auctioneer beyond the bound); with the candidate
    // blocked (assembly's memory) or capped (the party limit) the figure stays empty and the bot earns
    Snapshot const poor = GearBot(12, GEAR_POOR, GEAR_FAR);
    Snapshot const rich = GearBot(12, GEAR_RICH, GEAR_FAR);
    DungeonCandidate const near = CandidateOf({}, 2.0f);
    DungeonCandidate blocked = near;
    blocked.blocked = true;
    DungeonCandidate capped = near;
    capped.capped = true;
    auto const situationOf =
        [&circuit](Snapshot const& bot, DungeonCandidate const& candidate, float way, Strength::Memory const& memory)
    {
        Situation situation = DungeonSituation({candidate});
        AskStrength(bot, situation, way);
        situation.strength.memory = memory;
        situation.earn = circuit;
        return FilledGear(bot, situation);
    };
    float const noAuctioneer = std::numeric_limits<float>::infinity();
    auto const remedyOf = [](Ranked const& ranked)
    { return ranked.strength ? ranked.strength->choice.remedy : Remedy::None; };
    auto const buyErrand = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                           { return option.kind == GoalKind::Errand && option.reason == STRENGTH_GEAR_REASON; });
    };
    Ranked const buys = Rank(rich, situationOf(rich, near, NEAR_AUCTIONEER, {}));
    Ranked const farBuy = Rank(rich, situationOf(rich, near, noAuctioneer, {}));
    Situation const askedSituation = situationOf(poor, near, noAuctioneer, {});
    Ranked const asks = Rank(poor, askedSituation);
    Situation const blockedSituation = situationOf(poor, blocked, noAuctioneer, {});
    Ranked const earns = Rank(poor, blockedSituation);
    Situation const cappedSituation = situationOf(poor, capped, noAuctioneer, {});
    Ranked const cappedEarns = Rank(poor, cappedSituation);
    Add(checks,
        "strength WE9: gear far behind buys with the purse and an auctioneer near; asks for an eligible dungeon with a "
        "short purse or the auctioneer far, first, no earning; blocked or capped no figure and it earns",
        remedyOf(buys) == Remedy::Buy && buyErrand(buys) && !GearFor(buys) && remedyOf(farBuy) == Remedy::Dungeon &&
            GearFor(farBuy) && remedyOf(asks) == Remedy::Dungeon && askedSituation.strength.dungeonOk &&
            Top(asks) == GearFor(asks, DUNGEON_ID) && !Has(asks, GoalKind::Money) &&
            asks.strength->choice.reason == Reason::Holds && remedyOf(earns) == Remedy::Earn &&
            !blockedSituation.strength.dungeonOk && Has(earns, GoalKind::Money) && !GearFor(earns) &&
            remedyOf(cappedEarns) == Remedy::Earn && !cappedSituation.strength.dungeonOk &&
            Has(cappedEarns, GoalKind::Money) && !GearFor(cappedEarns),
        TopWord(buys) + " / " + TopWord(farBuy) + " / " + ChoiceText(asks) + ": " + TopWord(asks) + " / " +
            ChoiceText(earns) + ": " + TopWord(earns) + " / " + TopWord(cappedEarns));

    // Strength's memory (SG.5): the dungeon taken and ended, however (refused, the grace passed, the run done), the
    // same checkpoint is not_again, no gear option and no earning for the part; its lag grown by NOT_AGAIN_LAG asks
    // again
    GoalApply::BotGoals goals;
    GoalPlan plan;
    plan.ranked = asks;
    GoalApply::TakePlan(goals, std::make_shared<GoalPlan const>(std::move(plan)), 0);
    bool began = false;
    if (Option const* const gearOption = GearFor(goals.plan->ranked))
    {
        goals.slot.Set(GoalApply::FromOption(*gearOption, GoalApply::Source::Planner, 100));
        GoalApply::StartStrength(goals, *gearOption, 100);
        began = goals.strengthRun && goals.strengthRun->choice.remedy == Remedy::Dungeon;
        GoalApply::NoteStrengthEnd(goals);
    }
    Ranked const repeated = Rank(poor, situationOf(poor, near, noAuctioneer, goals.strength));
    Snapshot const grown = GearBot(12, GEAR_POOR, GEAR_FAR + Strength::NOT_AGAIN_LAG);
    Ranked const again = Rank(grown, situationOf(grown, near, noAuctioneer, goals.strength));
    Add(checks,
        "strength WE9: a dungeon request that ended is not asked again at the same lag (not_again, no gear option, no "
        "earning); its lag grown by NOT_AGAIN_LAG it is",
        began && !goals.strengthRun && repeated.strength && repeated.strength->choice.reason == Reason::NotAgain &&
            !GearFor(repeated) && !Has(repeated, GoalKind::Money) && remedyOf(again) == Remedy::Dungeon &&
            GearFor(again),
        std::string(began ? "began" : "not begun") + " / " + ChoiceText(repeated) + ": " + TopWord(repeated) + " / " +
            ChoiceText(again) + ": " + TopWord(again));
}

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
    visit.level = NeedLevel::Pressing;
    visit.strength = true;
    Option session = Made(GoalKind::Gather, 10, 0.1f);  // profession coverage WPC29: the session's tier
    session.session = true;
    Ranked const ordered = Fresh({grind, quest, session, earning, classTrip, visit});
    std::vector<Tier> tiers;
    for (Option const& option : ordered.options)
        tiers.push_back(TierOf(option));
    Add(checks,
        "strength (SG6): a strength option ranks after the class quest and before the session and the quest goal; the "
        "needs' due trip marked as strength stays due",
        tiers == std::vector<Tier>{Tier::Due, Tier::ClassQuest, Tier::Strength, Tier::Session, Tier::Quest,
                                   Tier::Interest} &&
            std::string(TierWord(Tier::Strength)) == "strength",
        Summary(ordered));

    // Training far behind, the gold pays and the needs offer the trainer trip: away from a checkpoint no choice and
    // the trip is the needs' own; at a checkpoint Choose names it and the same trip is marked, still due
    State far{"training far, paid", PartsAt(0.0f, 4, 2), true};
    Snapshot const rich = Bot(LEVEL, RICH);
    RoutePlan const route = NearRoute(rich, Base(LEVEL), 8000.0f, 2000.0f, 20.0f);
    Ranked const away = Rank(rich, SituationOf(rich, far, false, route));
    Ranked const at = Rank(rich, SituationOf(rich, far, true, route));
    Option const* top = Top(at);
    Add(checks,
        "strength (SG6): no choice away from a checkpoint; at one Choose names the trainer and marks the needs' trip, "
        "still due",
        !away.strength && !Marked(away) && TopIs(away, GoalKind::Errand, TRAINER, TRAINING_REASON) && at.strength &&
            at.strength->choice.remedy == Remedy::Train && at.strength->choice.reason == Reason::Holds && top &&
            top->strength && top->level >= NeedLevel::Pressing && TierOf(*top) == Tier::Due,
        TopWord(away) + " / " + ChoiceText(at) + ": " + TopWord(at));

    // The earning (SG8, PLAN 3.6): the same training too costly for the purse, Choose names Earn. With the circuit
    // the job found (Situation::earn) one Money option on it, marked strength, in the strength tier, reason earn, its
    // target the circuit's first stop, the first goal; without a circuit, or for a sick bot, none
    State shortOf = far;
    shortOf.money = POOR;
    Snapshot const poor = Bot(LEVEL, POOR);
    GatherNode circuit;
    circuit.id = Gather::CREATURE_STOP | 70001u;
    circuit.stops = {circuit.id, circuit.id + 1, 70003u};
    circuit.place = {EASTERN, -9420.0f, 60.0f, 0.0f};
    circuit.laps = 12;
    auto const earnAt = [&](Snapshot const& bot, bool withCircuit)
    {
        Situation situation = SituationOf(bot, shortOf, true, route);
        if (withCircuit)
            situation.earn = circuit;
        return Rank(bot, situation);
    };
    auto const earnOption = [](Ranked const& ranked) -> Option const*
    {
        for (Option const& option : ranked.options)
            if (option.kind == GoalKind::Money)
                return &option;
        return nullptr;
    };
    Ranked const earned = earnAt(poor, true);
    Ranked const noCircuit = earnAt(poor, false);
    Snapshot sickPoor = poor;
    sickPoor.sickMs = 60000;
    Ranked const sickEarn = earnAt(sickPoor, true);
    Option const* const earnTrip = earnOption(earned);
    std::size_t const moneyOptions =
        static_cast<std::size_t>(std::count_if(earned.options.begin(), earned.options.end(),
                                               [](Option const& option) { return option.kind == GoalKind::Money; }));
    Add(checks,
        "strength (SG8): an earning Choose names with a circuit is one Money option on it, strength, reason earn, "
        "first; without a circuit or sick none",
        earned.strength && earned.strength->choice.remedy == Remedy::Earn && earnTrip && moneyOptions == 1 &&
            earnTrip->strength && TierOf(*earnTrip) == Tier::Strength && earnTrip->reason == STRENGTH_EARN_REASON &&
            earnTrip->target == circuit.id && earnTrip->targetType == TargetType::Node && Top(earned) == earnTrip &&
            noCircuit.strength && noCircuit.strength->choice.remedy == Remedy::Earn && !earnOption(noCircuit) &&
            !Marked(noCircuit) && !earnOption(sickEarn),
        ChoiceText(earned) + ": " + TopWord(earned) + " / " + TopWord(noCircuit) + " / " + TopWord(sickEarn));

    // Planner-4 PW7 (LT1a): the earning is no farming for money below level 10: at 1 and 5 the same short purse and
    // circuit leave no Money option and the circuit dropped first_zone; at 12 the earn option stands
    std::string firstText;
    bool firstZone = true;
    for (std::uint32_t const level : {1u, 5u, 12u})
    {
        Snapshot const young = Bot(level, POOR);
        Situation situation = SituationOf(young, shortOf, true, route);
        situation.strength.parts.level = level;
        situation.earn = circuit;
        Ranked const ranked = Rank(young, situation);
        Option const* const trip = earnOption(ranked);
        bool const dropsIt = std::any_of(
            ranked.dropped.begin(), ranked.dropped.end(), [&circuit](Dropped const& drop)
            { return drop.kind == GoalKind::Money && drop.target == circuit.id && drop.reason == FIRST_ZONE_REASON; });
        bool const asked = ranked.strength && ranked.strength->choice.remedy == Remedy::Earn;
        firstZone = firstZone && asked &&
                    (FarTaste::InFirstZone(level) ? !trip && dropsIt
                                                  : trip && trip->reason == STRENGTH_EARN_REASON && !dropsIt);
        firstText += "level " + std::to_string(level) + ": " + ChoiceText(ranked) + " " + TopWord(ranked) + " | ";
    }
    Add(checks,
        "strength (PW7, LT1a): a short purse and an earn circuit give no Money option at levels 1 and 5, the circuit "
        "dropped first_zone, and the earn option at 12",
        firstZone, firstText);

    // The earning's start (GoalApply::StartStrength): its scope is the part, its price (Choice::cost) and its bound,
    // the reserve the plan read; its end is remembered with what it lacked, the price (SG.5), so the part is not
    // chosen again until its lag grows or the purse covers that price
    GoalApply::BotGoals earner;
    GoalPlan earnPlan;
    earnPlan.ranked = earned;
    GoalApply::TakePlan(earner, std::make_shared<GoalPlan const>(std::move(earnPlan)), 0);
    bool scoped = false;
    bool lackedKept = false;
    if (earnTrip)
    {
        Strength::Choice const& choice = earner.plan->ranked.strength->choice;
        earner.slot.Set(GoalApply::FromOption(*Top(earner.plan->ranked), GoalApply::Source::Planner, 100));
        GoalApply::StartStrength(earner, *Top(earner.plan->ranked), 100);
        if (earner.strengthRun && earner.strengthRun->earn)
        {
            GoalApply::EarnRun const& run = *earner.strengthRun->earn;
            scoped = run.scope.part == Strength::Part::Training && run.scope.sum == choice.cost && choice.cost > 0 &&
                     run.scope.boundMinutes == choice.bound && run.scope.startMinutes == 0.0 &&
                     run.reserve == earner.plan->ranked.need.baseReserve && run.end == Strength::EarnEnd::Running;
        }
        GoalApply::NoteStrengthEnd(earner);
        Strength::PartMemory const& kept = earner.strength[static_cast<std::size_t>(Strength::Part::Training)];
        lackedKept = kept.kept && kept.lacked == choice.cost;
    }
    Add(checks,
        "strength (SG8): an earning starts with its part, price, bound and the plan's reserve; its end remembers the "
        "price it lacked",
        scoped && lackedKept, std::string(scoped ? "scoped" : "no scope") + (lackedKept ? ", lacked kept" : ""));

    // Full bags are the needs' matter (PLAN 3.6): the needs' trip, an interlude, keeps the earning it interrupts. Its
    // run is set aside while the earning's status hands over (that end ends nothing), waits behind the trip (the trip's
    // own end neither), and follows the goal when it resumes: its circuit kept, its clock not stopped by the trip. A
    // new goal that replaces it ends it, remembered with the price it lacked
    bool tripKeeps = false;
    bool replacedEnds = false;
    if (earnTrip)
    {
        std::size_t const part = static_cast<std::size_t>(Strength::Part::Training);
        GoalApply::BotGoals trip;
        GoalPlan tripPlan;
        tripPlan.ranked = earned;
        tripPlan.earnStops = circuit.stops;
        GoalApply::TakePlan(trip, std::make_shared<GoalPlan const>(std::move(tripPlan)), 0);
        Option const& earnFirst = *Top(trip.plan->ranked);
        trip.slot.Set(GoalApply::FromOption(earnFirst, GoalApply::Source::Planner, 100));
        bool const began = GoalApply::StartStrength(trip, earnFirst, 100);
        Option errand;
        errand.kind = GoalKind::Errand;
        errand.reason = "bags_full";
        errand.target = 5;
        std::optional<GoalApply::StrengthRun> aside = GoalApply::SetStrengthAside(trip, errand.kind);
        bool const setAside = aside.has_value();
        GoalApply::NoteStrengthEnd(trip);  // the earning's status hands over to the trip's
        trip.slot.Set(GoalApply::FromOption(errand, GoalApply::Source::Planner, 600));
        GoalApply::StartStrength(trip, errand, 600, std::move(aside));
        GoalApply::NoteStrengthEnd(trip);  // the trip's own end
        std::uint32_t const behind = trip.slot.PreviousStartedMs();
        bool const resumed = trip.slot.End(60600);
        GoalApply::FollowStrength(trip, behind);
        GoalApply::Active const& goal = trip.slot.Query();
        double const shifted = static_cast<double>(goal.startedMs - 100) / 60000.0;
        tripKeeps = began && setAside && resumed && goal.kind == GoalKind::Money && goal.startedMs > 100 &&
                    trip.strengthRun && trip.strengthRun->earn && trip.strengthRun->startedMs == goal.startedMs &&
                    std::abs(trip.strengthRun->earn->scope.startMinutes + shifted) < 1e-9 &&
                    trip.strengthRun->earn->stops == circuit.stops && !trip.strength[part].kept;
        Option quest;
        quest.kind = GoalKind::Quest;
        quest.target = 7;
        GoalApply::NoteStrengthEnd(trip);  // the earning's status hands over to the new goal's
        trip.slot.Set(GoalApply::FromOption(quest, GoalApply::Source::Planner, 70000));
        GoalApply::StartStrength(trip, quest, 70000);
        replacedEnds = !trip.strengthRun && trip.strength[part].kept &&
                       trip.strength[part].lacked == trip.plan->ranked.strength->choice.cost;
    }
    Add(checks,
        "strength (SG8): full bags do not end an earning: the needs' trip keeps it behind, it resumes with its run, "
        "circuit and clock; a new goal ends it, remembered",
        tripKeeps && replacedEnds,
        std::string(tripKeeps ? "kept through the trip" : "lost at the trip") +
            (replacedEnds ? ", replaced: remembered" : ", replaced: not remembered"));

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
    // needs' due trips already first; these states give no auctioneer way and no circuit, so the buy trip (SG7) and
    // the earning (SG8) build nothing here (their options are checked above and below)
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
        buy.strength && buy.strength->choice.remedy == Remedy::Buy && trip && trip->strength &&
            trip->level < NeedLevel::Pressing && TierOf(*trip) == Tier::Strength && trip->target == 0 &&
            bound.strength && bound.strength->choice.reason == Reason::Bound && !buyOption(bound) &&
            !notAsked.strength && !buyOption(notAsked) && !buyOption(sick),
        ChoiceText(buy) + " / " + ChoiceText(bound) + " / " + TopWord(buy));

    // The checkpoint gap (SG6 review): a plan asked before the checkpoint is taken after it. It made no choice, so the
    // strength flag stays and the next plan is asked; that plan carries the choice and taking it spends the flag. The
    // same for an earning (SG8): the early plan holds no Money option, the late one its earning
    auto const gap =
        [&route](Snapshot const& bot, State const& state, std::optional<GatherNode> const& earn, Remedy remedy)
    {
        GoalApply::BotGoals flagged;
        GoalPlan early;
        Situation earlySituation = SituationOf(bot, state, false, route);
        earlySituation.earn = earn;
        early.ranked = Rank(bot, earlySituation);
        early.strengthAsked = false;
        bool const earlyMoney = Has(early.ranked, GoalKind::Money);
        flagged.strengthDue = true;  // EndRouteOrder of a done order, after the early plan was asked
        GoalApply::TakePlan(flagged, std::make_shared<GoalPlan const>(std::move(early)), 0);
        bool const askAgain = GoalApply::SpendStrength(flagged);
        bool const stays = flagged.strengthDue && !flagged.plan->ranked.strength;
        Situation lateSituation = SituationOf(bot, state, flagged.strengthDue, route);
        lateSituation.earn = earn;
        GoalPlan late;
        late.ranked = Rank(bot, lateSituation);
        late.strengthAsked = lateSituation.strengthAsked;
        GoalApply::TakePlan(flagged, std::make_shared<GoalPlan const>(std::move(late)), 0);
        bool const chose =
            flagged.plan->ranked.strength.has_value() && flagged.plan->ranked.strength->choice.remedy == remedy;
        bool const earns = remedy != Remedy::Earn || (!earlyMoney && Has(flagged.plan->ranked, GoalKind::Money));
        bool const askedOnce = !GoalApply::SpendStrength(flagged);
        bool const pass = askAgain && stays && chose && earns && askedOnce && !flagged.strengthDue &&
                          !GoalApply::SpendStrength(flagged);
        std::string const text = std::string(askAgain ? "asks again" : "no ask") + (stays ? ", flag stays" : "") +
                                 (chose ? ", chose" : "") + (earns ? "" : ", no earning") +
                                 (flagged.strengthDue ? ", flag left" : ", spent");
        return std::make_pair(pass, text);
    };
    auto const [buyGap, buyText] = gap(rich, gearFar, std::nullopt, Remedy::None);
    auto const [earnGap, earnText] = gap(poor, shortOf, circuit, Remedy::Earn);
    Add(checks,
        "strength (SG7, SG8): a plan asked before the checkpoint leaves the strength flag and asks the next plan; that "
        "plan makes the choice (an earning with its option) and spends the flag",
        buyGap && earnGap, buyText + " / " + earnText);

    GearDungeonChecks(checks, circuit);
    return checks;
}
}  // namespace GoalHarness
}  // namespace Planner

#endif
