/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALINTERFACE_H
#define _PLAYERBOT_GOALINTERFACE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "BridgeGoals.h"
#include "EarnRules.h"
#include "EliteQuestRules.h"
#include "FailureBook.h"
#include "GatherRules.h"
#include "GoalModel.h"
#include "InterludeInputs.h"
#include "OrderState.h"
#include "QuestAside.h"
#include "QuestFailRows.h"
#include "QuestLogRules.h"
#include "QuestOrderTypes.h"
#include "SkillPathTypes.h"
#include "StallNet.h"
#include "StatusEndRules.h"
#include "UpkeepRules.h"

// WT16: the goals interface (3.12) and the rules for applying the planner's answers. Player-free, so the offline
// selftest (tests/goal-apply-selftest.cpp) checks them; PlannerService.cpp applies them on the bot's map thread.
// A goal has a source: the planner's own, or an external one (the bridge, WT18). An external goal outranks
// the planner's until it is done or cancelled. The planner leads every bot that keeps its possessions and whose
// planner no test holds (Owns; questing WQ.39); any other bot keeps upstream's pick, accept and drop.
namespace Gather
{
struct WayKills;  // WayKillRules.h
}

namespace Planner::GoalApply
{
constexpr std::uint32_t PLAN_WAIT_MS = 10000;    // an idle planner bot waits this long for a late plan, then falls back
constexpr std::uint32_t MIN_SNAPSHOT_MS = 5000;  // a planner bot's jobs are at least this far apart
// A planner bot's fallback status (3.19 (5)) lasts this long unless a usable plan ends it first (WT.40: tuning)
constexpr std::uint32_t FALLBACK_STATUS_MS = 120000;
// Planner-3 PV3 (PV.1): a bot in a fallback status asks for a plan this often (FallbackAskDue), so the status ends at
// the first plan with an option that can start; a tuning value
constexpr std::uint32_t FALLBACK_ASK_MS = 30000;
// A planner bot's no-option answers in a row, with no goal started between them, from which on its fallback leaves
// out rest (BoundNoOption, planning WN4: a tuning value; about three to ten minutes of rests at one spot)
constexpr std::uint8_t NO_OPTION_BOUND = 5;
// A planned status (PlannedEnd) ends timed out once its order ran this many times its minutes (WT.40: a tuning value)
constexpr float ORDER_OVERRUN_FACTOR = 2.0f;
// The interludes of one order move its clock on by at most this much in all (Slot::End, 3.19 (6)); their time beyond
// counts against the order, so interludes chosen again and again cannot keep it from ending (WT63e-d: the general
// bound, one errand trip's deadline; WT.40: a tuning value)
constexpr std::uint32_t INTERLUDE_SHIFT_MAX_MS = WorldTravel::ERRAND_DEADLINE_MS;
constexpr float GIVER_YARDS = 40.0f;  // nearer than this to a goal's place the bot is there (Reach::there)
// Questing-3 QT3b (NextFar): a far trip has arrived within this of the order's point, whose own walk does the
// rest; a trip the bot was taken from is given again, at most this many trips in all; the remembered node's row word
constexpr float FAR_ARRIVED_YARDS = 100.0f;
constexpr std::uint8_t FAR_TRIPS = 3;
constexpr char const* WAY_BLOCKED_WORD = "way_blocked";  // an order whose walk was given up at a creature (PQ14b)
constexpr char const* FAR_TRIP_WORD = "far_trip";

// A planner bot (3.19): it keeps its possessions (the master term is the caller's, PlayerbotAI::KeepsPossessions)
// and its planner is not held by a test (TestConstraints' planner row). Only the planner starts what such a bot does;
// a bot that keeps no possessions (not persistent, a master at a client) or whose planner a test holds keeps
// upstream's behaviour. A bot that keeps its possessions is governed (upkeep 3.11): its class quests get the unlock
// bonus (ClassQuestRules.h)
inline bool Owns(bool keepsPossessions, bool plannerFree) { return keepsPossessions && plannerFree; }

enum class Source : std::uint8_t
{
    Planner,
    Bridge,
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(Source::Count)> SOURCE_WORDS = {"planner", "bridge"};

inline char const* SourceWord(Source source)
{
    return source < Source::Count ? SOURCE_WORDS[static_cast<std::size_t>(source)] : "planner";
}

inline bool IsExternal(Source source) { return source != Source::Planner; }

// Why a planner bot took the fallback pick: the reason of its rpg_status row (None: "weights", upstream's pick of a
// bot the planner does not lead)
enum class Fallback : std::uint8_t
{
    None,
    NotReady,       // the indexes or the quest index are not built yet
    Failed,         // the planner answered without a ranking, or its job failed or was lost
    Late,           // the bot waited PLAN_WAIT_MS for its job's answer
    Rejected,       // the answer failed its recheck (state, age, place or scope)
    NoOption,       // the plan ranked nothing, or no plan is there and none is coming (WT63e)
    CannotStart,    // options were ranked, none could start (WT63e)
    Stalled,        // every option that could start has a stalled key (WT63e)
    NoOptionStuck,  // an unstarted answer at or past NO_OPTION_BOUND in a row without a start (WN4, PW1, BoundNoOption)
    Count
};
// One word per line (clang-format would pack them). Stored words: appended, none renamed; fallback_no_plan (until
// WT63e, between failed and late) is split into no_option, cannot_start and stalled and written no more
// clang-format off
constexpr std::array<char const*, static_cast<std::size_t>(Fallback::Count)> FALLBACK_WORDS = {
    "weights",
    "fallback_not_ready",
    "fallback_failed",
    "fallback_late",
    "fallback_rejected",
    "fallback_no_option",
    "fallback_cannot_start",
    "fallback_stalled",
    "fallback_no_option_stuck"};
// clang-format on

inline char const* FallbackWord(Fallback reason)
{
    return reason < Fallback::Count ? FALLBACK_WORDS[static_cast<std::size_t>(reason)] : "weights";
}

// A goal in a bot's slot: the goal, who set it and when
struct Active : Goals::Goal
{
    Source source{Source::Planner};
    std::uint32_t startedMs{0};
    // CN.74: a route goal of this quest alone ("do this quest", OnlyQuestGoal); 0: no such goal. It is the goal's own,
    // so whatever ends or replaces the goal ends it too (OnlyQuestOf)
    std::uint32_t onlyQuest{0};
    // CN.79: a test's order (`route quest`) tries its quest although it is listed as impossible
    bool onlyQuestTried{false};

    bool Is() const { return kind != Goals::GoalKind::None; }
};

inline Active FromOption(Goals::Option const& option, Source source, std::uint32_t nowMs)
{
    Active goal;
    static_cast<Goals::Goal&>(goal) = option;
    goal.source = source;
    goal.startedMs = nowMs;
    return goal;
}

// Precedence: a bridge goal is replaced only by another bridge goal; the planner's by anyone
inline bool MayReplace(Active const& current, Source incoming)
{
    return !current.Is() || IsExternal(incoming) || !IsExternal(current.source);
}

// One bot's goal: set, query, progress, cancel (3.12). An interlude (errand, bag, rest, hearth) keeps the goal it
// interrupts; when the interlude ends that goal goes on, its clock moved on by the interlude's length (3.19 (6): an
// interlude never counts against the order it interrupts, PlannedEnd), up to INTERLUDE_SHIFT_MAX_MS per goal
class Slot
{
public:
    // False when a goal of a higher source holds the slot
    bool Set(Active goal)
    {
        if (!MayReplace(_current, goal.source))
            return false;
        if (Goals::IsInterlude(goal.kind) && _current.Is() && !Goals::IsInterlude(_current.kind))
        {
            _previous = _current;
            _interruptedMs = goal.startedMs;
        }
        else if (!Goals::IsInterlude(goal.kind))
        {
            _previous.reset();
            _shiftedMs = 0;
        }
        _current = std::move(goal);
        _endNoted = false;
        ++_changes;
        return true;
    }

    Active const& Query() const { return _current; }

    // A goal of this kind holds the slot or waits behind the interlude that holds it
    bool Holds(Goals::GoalKind kind) const
    {
        return (_current.Is() && _current.kind == kind) || (_previous && _previous->kind == kind);
    }

    // That goal; null: none of the kind
    Active const* Holding(Goals::GoalKind kind) const
    {
        if (_current.Is() && _current.kind == kind)
            return &_current;
        return _previous && _previous->kind == kind ? &*_previous : nullptr;
    }

    // Minutes since the goal started, 0 without one
    float MinutesSince(std::uint32_t nowMs) const
    {
        constexpr float MS_PER_MINUTE = 60000.0f;
        return _current.Is() ? static_cast<float>(nowMs - _current.startedMs) / MS_PER_MINUTE : 0.0f;
    }

    // The goal of this source ends; the planner never cancels an external goal. True when one ended
    bool Cancel(Source source)
    {
        if (!_current.Is() || (IsExternal(_current.source) && !IsExternal(source)))
            return false;
        _current = {};
        _previous.reset();
        _shiftedMs = 0;
        _endNoted = false;
        ++_changes;
        return true;
    }

    // The goal's executor ended. True when an interlude ended and the goal it interrupted goes on: its start moves on
    // by the time since the first interlude began (interludes in a row count as one), so the order counts its own time;
    // all its interludes together move it at most INTERLUDE_SHIFT_MAX_MS, the rest counts as the order's (Bounded)
    bool End(std::uint32_t nowMs)
    {
        if (_current.Is() || _previous)
            ++_changes;
        _bounded = false;
        _endNoted = false;
        if (_previous)  // set only while an interlude holds the slot
        {
            _current = std::move(*_previous);
            std::uint32_t const length = nowMs - _interruptedMs;
            std::uint32_t const shift = std::min(length, INTERLUDE_SHIFT_MAX_MS - _shiftedMs);
            _bounded = shift < length;
            _shiftedMs += shift;
            _current.startedMs += shift;
            _previous.reset();
            return true;
        }
        _current = {};
        _previous.reset();
        _shiftedMs = 0;
        return false;
    }

    // NQ20: true once per goal set: the first status end after Set is the one of the status the goal started (the
    // start ends the old status before it sets the goal); every later one is another status's
    bool TakeEnd() { return !std::exchange(_endNoted, true); }

    // Questing-3 QT5a: the current goal goes on under another target and reason (a far route's goal that arrived is
    // the near route's from then on, ArrivedAsNear); its clock, value and source stay
    void Rekey(std::uint32_t target, std::string reason)
    {
        if (!_current.Is())
            return;
        _current.target = target;
        _current.reason = std::move(reason);
        ++_changes;
    }

    // The last End resumed a goal whose interludes passed INTERLUDE_SHIFT_MAX_MS: part of this one counted against it
    bool Bounded() const { return _bounded; }

    // The start of the goal an interlude interrupted (it waits behind the interlude that holds the slot), else 0
    std::uint32_t PreviousStartedMs() const { return _previous ? _previous->startedMs : 0; }

    bool HasExternal() const { return _current.Is() && IsExternal(_current.source); }

    // Counts the slot's changes (set, cancel, end): a published view older than the count is stale (ViewStale)
    std::uint32_t Changes() const { return _changes; }

private:
    Active _current;
    std::optional<Active> _previous;
    std::uint32_t _interruptedMs{0};  // when the interlude that set _previous began
    std::uint32_t _shiftedMs{0};      // how far the interludes moved the goal's clock so far (at most the bound)
    bool _bounded{false};
    bool _endNoted{false};  // TakeEnd
    std::uint32_t _changes{0};
};

// What starts a goal of this kind: today's statuses are the executors. None: nothing to do from here
enum class Executor : std::uint8_t
{
    None,
    Grind,
    Gather,
    Travel,
    Wait,       // the sick bot's wait (GoalKind::SickWait): the RPG_REST status until the sickness ends
    Errand,     // the errand entry (an errand or a bag): the trip around the vendor, an interlude
    Bind,       // the bind entry (a hearth: bind at this inn): the trip to the inn, bound on arrival, an interlude
    Fish,       // a fishing trip (professions WR16b): DO_FISH at the goal's water
    Route,      // the quest route (questing WQ18a): DO_QUEST with the route's next order (AdvanceRoute)
    Join,       // its own purpose (groups and guilds WS12c): the way to the party's meeting place, then the wait
    Ask,        // an elite quest's request (groups and guilds WS3b): the want queued to the world thread, then the wait
    Dungeon,    // the asker's dungeon (dungeons WD5e): its request queued to the world thread (WD5e-ii), then the wait
    Objective,  // an outdoor PvP area (outdoor-pvp-objectives WOP14): OUTDOOR_PVP there
    Meet,       // the guild's meeting (guilds WGU3b): the way to its place, then the wait
    Step        // a held class quest's step at its place (planner-7 PX8c): DO_QUEST in order mode there
};

// Planner-4 PW1 (PW.1): which call refused a planner start (StartResult::Refused): the SwitchNotStarted row's word
// (NotStartedWord), so the owner of a refusal reads from the rows. Stored words: appended, none renamed
enum class Refusal : std::uint8_t
{
    Start,       // the executor's start returned false (the row's amount names the executor)
    Replace,     // a goal of another source holds the slot (MayReplace)
    RouteDone,   // the route has no order left to start here (NextOrderOnMap, NextFar)
    RouteOrder,  // the route order's start (NewRpgInternal::StartRouteOrder)
    Service,     // the route's service stop (StartService)
    FarStop,     // the route's far stop (StartFarStop)
    Trip,        // the far goal's trip (ApplyTravelOrder's refusals)
    Stone,       // the hearthstone's cast (StartSickHearth: sick_hearth, bound_hearth)
    Count
};
// clang-format off
constexpr std::array<char const*, static_cast<std::size_t>(Refusal::Count)> REFUSAL_WORDS = {
    "refused_start",
    "refused_replace",
    "refused_route_done",
    "refused_route_order",
    "refused_service",
    "refused_far_stop",
    "refused_trip",
    "refused_stone"};
// clang-format on

// How a goal's start went (3.5); anything but Started changed nothing but a refused goal's stall (StartActive)
enum class StartResult : std::uint8_t
{
    Started,
    NoExecutor,  // nothing starts it from here (Executor::None)
    Stalled,     // its key stalled (MayStart)
    Refused,     // its executor cannot start it now (no place, the errand entry's refusal)
    Retry,       // the same interlude failed a while ago (ErrandWaits)
    NotYet,      // it cannot be tried this second (StartFacts::notYet): no failure, the next plan tries again
    NotHere,     // an errand trip where errands are held (a group, an instance): no failure, a new plan (TripAsksPlan)
    Changed      // an errand trip that no longer holds: likewise
};

// The path of a planner start that did not happen (StartOption sets it, the route's and the stone's steps narrow it)
struct NotStarted
{
    Refusal path{Refusal::Start};
    Executor executor{Executor::None};
    std::optional<StartResult> trip;  // an errand trip's own answer: NotYet, NotHere or Changed; none: refused
};

// What a quest goal names: a move to another place (a class quest's lone trip to its next place), or the quest route
// (questing WQ18a)
enum class QuestRole : std::uint8_t
{
    Move,
    Route
};

inline QuestRole RoleOf(Goals::TargetType targetType)
{
    return targetType == Goals::TargetType::Route ? QuestRole::Route : QuestRole::Move;
}

// Where a goal's place is for the bot, read on its map thread
struct Reach
{
    bool there{false};     // its place is on the bot's map within GIVER_YARDS
    bool unplaced{false};  // no route can order its held step (UnplacedNeeds)
};

// Planner-7 PX8c: the needs of a held step's quest (Goals::TargetType::Step) that the plan's route names unreached: no
// node holds their place, so no plan offers an order for them, and the step's own goal works them (Executor::Step).
// Empty: another goal, or a step the route can order
inline std::vector<QuestOrderNeed> UnplacedNeeds(Goals::GoalPlan const* plan, Active const& goal)
{
    std::vector<QuestOrderNeed> needs;
    if (plan && goal.kind == Goals::GoalKind::Quest && goal.targetType == Goals::TargetType::Step)
        std::copy_if(plan->route.unreached.begin(), plan->route.unreached.end(), std::back_inserter(needs),
                     [&goal](QuestOrderNeed const& need) { return need.quest == goal.target; });
    return needs;
}

inline Executor ExecutorFor(Active const& goal, Reach const& reach)
{
    switch (goal.kind)
    {
        case Goals::GoalKind::Quest:
            if (RoleOf(goal.targetType) == QuestRole::Route)
                return Executor::Route;
            // The next plan there offers its route, but for a held step no node holds
            if (!reach.there)
                return Executor::Travel;
            return reach.unplaced ? Executor::Step : Executor::None;
        case Goals::GoalKind::Grind:
            return Executor::Grind;
        case Goals::GoalKind::Money:
            return goal.targetType == Goals::TargetType::Node ? Executor::Gather : Executor::Grind;
        case Goals::GoalKind::Gather:
            return Executor::Gather;
        case Goals::GoalKind::MoveZone:
        case Goals::GoalKind::TravelElsewhere:
            return Executor::Travel;
        case Goals::GoalKind::SickWait:
            return Executor::Wait;
        case Goals::GoalKind::Errand:
        case Goals::GoalKind::BuyBag:
            return Executor::Errand;
        case Goals::GoalKind::Hearth:
            return Executor::Bind;
        case Goals::GoalKind::Fish:
            return Executor::Fish;
        case Goals::GoalKind::Join:
            return Executor::Join;
        case Goals::GoalKind::EliteQuest:
            return Executor::Ask;
        case Goals::GoalKind::Dungeon:
            return Executor::Dungeon;
        case Goals::GoalKind::Objective:
            return Executor::Objective;
        case Goals::GoalKind::GuildMeet:
            return Executor::Meet;
        default:
            return Executor::None;
    }
}

// Planner-8 PQ14 (PQ.10): whether the goal waits while the bot's spot is shut in: its executor goes somewhere. A rest,
// a request to the world thread and the stone's own cast need no way out
inline bool WaitsForWayOut(Executor executor, Goals::ErrandPurpose purpose)
{
    switch (executor)
    {
        case Executor::None:
        case Executor::Wait:
        case Executor::Ask:
        case Executor::Dungeon:
            return false;
        default:
            return !Goals::HearthErrand(purpose);
    }
}

// The goal runs the quest route (Executor::Route wherever the bot is)
inline bool RunsRoute(Active const& goal)
{
    return goal.kind == Goals::GoalKind::Quest && RoleOf(goal.targetType) == QuestRole::Route;
}

// Questing-3 QT3b: a far route's goal (its target the far node; the near route's is 0), walked by NextFar
inline bool IsFarRoute(Active const& goal) { return RunsRoute(goal) && goal.target != 0; }

// The bot's goal is a chosen grind (questing WQ39, WQ.45): a grind goal, a money goal at a spot, from the planner or a
// bridge order. Any other goal, an interlude in front of one and no goal at all are none (the reach is not read)
inline bool GrindChosen(Active const& goal) { return goal.Is() && ExecutorFor(goal, Reach{}) == Executor::Grind; }

// What decides upstream's grind pick ("attack anything") for this tick
enum class GrindPick : std::uint8_t
{
    Drop,     // no pick this tick
    Allow,    // the pick may run
    Upstream  // a bot the planner does not lead, or one in an instance: the giver visit and quest target terms decide
};

// WQ.45: a bot the planner leads in the open world grinds only while its goal is a chosen grind; it fights what
// attacks it and what its executor seeks (other actions). Every bot picks no mob under the test's nofight or nogrind
// (testAllows false: TestConstraints::GrindPicks), with resurrection sickness or on a trip (it fights its attackers,
// then its walk goes on: WT44)
inline GrindPick GrindPickOf(bool led, bool openWorld, Active const& goal, bool testAllows, bool sick, bool travelling)
{
    if (!testAllows || sick || travelling)
        return GrindPick::Drop;
    if (!led || !openWorld)
        return GrindPick::Upstream;
    return GrindChosen(goal) ? GrindPick::Allow : GrindPick::Drop;
}

// Economy EC9b (DECISIONS EC.18, WQ.45 point 4): the one named pick beside a chosen grind. The gate above stays shut
// for "attack anything"; the action "kill on the way" attacks the one creature the pass-by's look offered. Allowed for
// a bot whose own plan brought gather rates (`led`; no follower), in the open world, not under nofight (testAllows:
// TestConstraints::StartsFights) and not sick. On a trip too, as a node on the way is
constexpr bool WayPickAllowed(bool led, bool openWorld, bool testAllows, bool sick)
{
    return led && openWorld && testAllows && !sick;
}

// What an idle bot does
enum class IdleAction : std::uint8_t
{
    Apply,     // a fresh plan is in hand
    Wait,      // its plan is coming
    Fallback,  // today's pick, with the reason
};

struct IdleInput
{
    bool ready{false};           // the indexes and the quest index are built, the node targets final
    bool freshPlan{false};       // an unused plan of the bot's situation, whatever its age
    bool jobComing{false};       // a job is out or due
    std::uint32_t idleForMs{0};  // since the bot went idle without a plan
    bool lastRejected{false};
    bool lastFailed{false};  // the last job failed or was lost
};

struct IdleDecision
{
    IdleAction action{IdleAction::Fallback};
    Fallback reason{Fallback::NotReady};
};

// Planner-10 PK2 (PK.2): a company's member starts nothing of its own before it holds its share of the group's plan:
// one wait a join and one a call that ends its "wait here". A share of a plan older than the call does not end it
struct ShareWait
{
    std::uint64_t from{0};     // the group's inputs (the board's inputSeq) the share has to answer; 0: no wait
    std::uint64_t jobFrom{0};  // the inputs the newest job's share answers; 0: the job had no share
    std::uint32_t sinceMs{0};  // the bound counts from here; 0: from the bot's first idle look
};

// A call's wait counts from the call (`sinceMs`), a join's from the first idle look (0): a member's running order goes
// on
inline void OpenShareWait(ShareWait& wait, std::uint64_t from, std::uint32_t sinceMs)
{
    wait.from = from;
    wait.sinceMs = sinceMs;
}

// The newest job's plan is the bot's
inline void AnswerShareWait(ShareWait& wait)
{
    if (wait.jobFrom >= wait.from)
        OpenShareWait(wait, 0, 0);
}

// The bound runs: the share is fetched as soon as it is published, without the pause between two jobs (MIN_SNAPSHOT_MS)
inline bool ShareWaitRuns(ShareWait const& wait, std::uint32_t nowMs)
{
    return wait.from && wait.sinceMs && nowMs - wait.sinceMs < PLAN_WAIT_MS;
}

// Whether the bot without an order waits for its share. PLAN_WAIT_MS at most, then it plans alone; `member`: of a group
// that shares its plan
inline bool WaitsForShare(ShareWait& wait, bool member, std::uint32_t nowMs)
{
    if (wait.from && !wait.sinceMs)
        wait.sinceMs = std::max<std::uint32_t>(nowMs, 1);
    if (member && ShareWaitRuns(wait, nowMs))
        return true;
    OpenShareWait(wait, 0, 0);
    return false;
}

inline IdleDecision DecideIdle(IdleInput const& in)
{
    if (!in.ready)
        return {IdleAction::Fallback, Fallback::NotReady};
    if (in.freshPlan)
        return {IdleAction::Apply, Fallback::None};
    if (in.jobComing)
        return in.idleForMs < PLAN_WAIT_MS ? IdleDecision{IdleAction::Wait, Fallback::None}
                                           : IdleDecision{IdleAction::Fallback, Fallback::Late};
    if (in.lastFailed)
        return {IdleAction::Fallback, Fallback::Failed};
    return {IdleAction::Fallback, in.lastRejected ? Fallback::Rejected : Fallback::NoOption};
}

// A fresh plan that started nothing (3.19 (5)): it ranked no option; an option met its stalled key and none started,
// so every one that could start stalled; else none could start (no executor, refused, waiting for its retry)
inline Fallback NotStartedReason(std::size_t options, bool anyStalled)
{
    return !options ? Fallback::NoOption : anyStalled ? Fallback::Stalled : Fallback::CannotStart;
}

// The idle pick's statuses (3.19 (5); (2) rows 8, 18, 19): a planner bot's fallback takes a short local status, never
// a flight, outdoor PvP, a grind or camp walk, a quest or a gather; the weighted pick (a bot that keeps no
// possessions, a bot whose planner a test holds) keeps upstream's list but outdoor PvP, which no chance starts
// (outdoor-pvp-objectives WOP13), and quests, which only the planner orders (CN.78). With none of them available the
// pick rests (RandomChangeStatus)
constexpr std::array<std::uint32_t, 3> FALLBACK_STATUSES = {StatusEnd::STATUS_WANDER_RANDOM,
                                                            StatusEnd::STATUS_WANDER_NPC, StatusEnd::STATUS_REST};
constexpr std::array<std::uint32_t, 7> WEIGHTED_STATUSES = {
    StatusEnd::STATUS_GO_CAMP,    StatusEnd::STATUS_GO_GRIND,      StatusEnd::STATUS_WANDER_RANDOM,
    StatusEnd::STATUS_WANDER_NPC, StatusEnd::STATUS_TRAVEL_FLIGHT, StatusEnd::STATUS_REST,
    StatusEnd::STATUS_DO_GATHER};

// The fallback list; past the no-option bound (moving, WN4) without rest, so the bot walks on instead of resting at
// the same spot again. With the questing test's setting (questing WQ37) a planner bot's fallback is a rest, past the
// bound too: a wander serves no levelling, and the time it rests counts as the plan's fault. A bot with a live group
// purpose (groups and guilds WS12d, plan section 3.6) waits for its party: rest alone, in either list
inline std::vector<std::uint32_t> IdleList(bool fallback, bool moving, bool questingOnly = false, bool purpose = false)
{
    if (purpose || (fallback && questingOnly))
        return {StatusEnd::STATUS_REST};
    std::vector<std::uint32_t> list =
        fallback ? std::vector<std::uint32_t>(FALLBACK_STATUSES.begin(), FALLBACK_STATUSES.end())
                 : std::vector<std::uint32_t>(WEIGHTED_STATUSES.begin(), WEIGHTED_STATUSES.end());
    if (fallback && moving)
        list.erase(std::remove(list.begin(), list.end(), StatusEnd::STATUS_REST), list.end());
    return list;
}

inline bool FallbackStatus(std::uint32_t status)
{
    for (std::uint32_t const listed : FALLBACK_STATUSES)
        if (listed == status)
            return true;
    return false;
}

// Where a bot stands: its map and the ground's x and y
struct BotSpot
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
};

// The trip to a distant order (NextFar): of a bot alone, which took it as its goal (TakeFarOrder), or of a group's
// member, whose running order is the group's far stop (TakeFarStop)
struct FarTrip
{
    // The bot's own far goal: no order runs during the trip, only its hand-ins. False: the group's stop, or no trip
    bool alone{false};
    std::optional<QuestOrder> order;
    std::uint8_t trips{0};  // given to it
    bool arrived{false};    // the group's stop: its arrival is written. A bot alone keeps no trip after the arrival
    // Planner-2 PT4 (PT.1): the hand-ins that pay, done before a bot alone leaves; `nextHandIn`: the next to give;
    // `handInGiven`: how often the running one was given (at most FAR_TRIPS times)
    std::vector<QuestOrder> handIns;
    std::size_t nextHandIn{0};
    std::uint8_t handInGiven{0};
    // Planner-7 PX2c: the node of the group's trip under way that the newest plan's stop has left (RefreshRoute); 0:
    // none. It can be a trip that no order holds, so it outlives the rest of the record (ForgetFarStop)
    std::uint32_t left{0};
};

// A route goal's own progress (questing WQ18a), kept across plans: the order its executor runs
// and how far the held route (the newest plan's) is walked. A new goal starts it anew (StartActive)
struct RouteGoal
{
    std::optional<QuestOrder> running;  // the order the executor runs
    OrderState state;                   // where that order and the goal stand (consolidation-4 CN25c); only TellOrder
    std::size_t next{0};  // into the held route's orders: those before it lie behind the bot; 0: before the first
    QuestOrderWhy why{};  // CN25b: why the order leaves, or will at the target's end; only the row reads it
    FarTrip trip;
    // CN.70: the group's stop the running order was given for (QuestGroupBoard::ReadShare); 0: the bot's own. A share
    // with another number ends the order (RefreshRoute)
    std::uint64_t stopNumber{0};
    // Questing-4 QU34: the place in the held route (1-based; 0: none) of a running order that goes on though that route
    // begins elsewhere (RefreshRoute): it is passed over after the order's end
    std::size_t heldAt{0};
    // CN.73: where the bot was taken from the running order (NoteOrderLeft); none: not known, or an order began since.
    // Back within IN_PLACE_YD of it the order goes on (MovedFrom, NextOrder)
    std::optional<BotSpot> left;
    // The Status word of the goal's start after an interlude, while that start waits for a plan (WaitsForPlan)
    char const* resumeWord{nullptr};
};

enum class RouteStep : std::uint8_t
{
    Done,   // no order left: the goal ends
    Order,  // DO_QUEST with this order
    Trip,   // questing-3 QT3b: a far order's trip to its place (TripTo)
    Stop,   // planner-2 PT4: a far goal's hand-in before its trip (DO_QUEST with this order; not the arrival)
    Failed  // the group's far stop was not reached: its order ends, the route goes on
};

struct RouteNext
{
    RouteStep step{RouteStep::Done};
    QuestOrder const* order{nullptr};  // into the held route
    // NextFar
    bool arrivedNow{false};  // the arrival at a far order, told once
    std::uint8_t trips{0};   // the trips given to it
};

// The group's far stop is done with (a failed trip, an order replaced): the next one counts anew. A bot's own far goal
// keeps its trip, also when one of its hand-ins ends as replaced
inline void ForgetFarStop(RouteGoal& goal)
{
    if (goal.trip.alone)
        return;
    std::uint32_t const left = goal.trip.left;
    goal.trip = {};
    goal.trip.left = left;
}

// What a route goal leaves to others: its goal row and the choice of a goal. A goal's start drops both
struct RouteDues
{
    // Planner-2 PT9: the plan that replaced the running order left the route goal in the slot, so its goal row is due;
    // it waits for the new route's first order (TakeRouteRow). A newer plan drops it (RefreshRoute)
    bool rowDue{false};
    bool switchWaits{false};  // a switch waits for the running order's end (NoteReplan)
};

// An event that did not fit where the route order stood (MoveOrder)
struct UnfitEvent
{
    OrderEvent event{OrderEvent::Count};
    OrderPhase phase{OrderPhase::None};
};

// The quest log and the level as one number (FNV-1a), a goal's progress: a quest taken, completed, turned in or
// abandoned, an objective counted, a quest item collected (items: the log quests' item counts) or a level gained
// changes it. XP is not in it: a kill on the way would lift every stall
inline std::uint64_t LogSignature(std::vector<QuestSlot> const& quests, std::uint32_t level,
                                  std::vector<std::uint16_t> const& items)
{
    constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
    constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;
    std::uint64_t hash = FNV_OFFSET;
    auto const mix = [&hash](std::uint64_t value) { hash = (hash ^ value) * FNV_PRIME; };
    mix(level);
    for (QuestSlot const& slot : quests)
    {
        mix(slot.quest);
        mix(slot.state);
        for (std::uint16_t const counter : slot.counters)
            mix(counter);
    }
    for (std::uint16_t const count : items)
        mix(count);
    return hash;
}

// The stall rule, one for every goal the planner starts (a route, a delivery, a move, a grind, any later kind) but
// the interludes, which hand the slot back to the goal they interrupted: a goal has a key; when its executor ends
// without progress (EndRun) or refuses its start, that key goes to the book of failures (Cause::GoalStalled: 10, 20,
// 40, 80 min; only its own progress or a level forgets it); options with a stalled key do not start, so the plan's
// next option or the counted fallback runs. It ends every "start, fail, start again" loop: takes the givers refuse, a
// delivery without a reward POI or one that failed at the ender, a trip without a route, a move between two dry hubs.
// A run whose status was ended from outside (a planner switch, an order, a hold, a pause, sickness: StatusEnd::Judged
// false) is not judged (NoteStatusEnd, consolidation CS14e).

// A goal's key: its executor, kind, target type and target, so a delivery's trip to the ender's map and its turn-in
// there stall apart. CN.74: a route of one quest has a key of its own, so its stall leaves the bot's own route free
inline std::uint64_t GoalKey(Active const& goal, Executor executor)
{
    if (goal.onlyQuest)
        return (static_cast<std::uint64_t>(executor) << 56) | (static_cast<std::uint64_t>(goal.kind) << 48) |
               (static_cast<std::uint64_t>(Goals::TargetType::Quest) << 40) | goal.onlyQuest;
    return (static_cast<std::uint64_t>(executor) << 56) | (static_cast<std::uint64_t>(goal.kind) << 48) |
           (static_cast<std::uint64_t>(goal.targetType) << 40) | goal.target;
}

// What a route remembers is the order that failed, by its node or its place (RememberOrder). Its own key stalls only
// when orders the book does not hold, or holds as a dry node, end in place (EndInPlace; WQ18a, WQ.43 point 6)
inline bool IsRouteKey(std::uint64_t key) { return (key >> 56) == static_cast<std::uint64_t>(Executor::Route); }

// The book's subject of an order without a node (CN.40): its service's creature, else its square, tagged since the key
// of map 0's square (0, 0) is 0. The two ids never meet
constexpr std::uint64_t ORDER_STOP = 1ULL << 63;

inline FailureBook::Subject PlaceSubject(QuestOrder const& order)
{
    return FailureBook::OrderSubject(order.serviceEntry, ORDER_STOP | order.cell);
}

// Why a route's order failed (questing-3 QT25): the place gave nothing (dry), its targets were all ones awareness
// leaves (danger), or it was not reached (unreached). None: no failure
enum class OrderFail : std::uint8_t
{
    None,
    Dry,
    Danger,
    Unreached
};

// Route orders the book of failures does not hold, most of them ended without a cause (arrived, the bags, a stay that
// passed; CN.69): they could start again at once. At the third that ends where the first of them began, without a
// credit, an accept or a hand-in (questing WQ42, 3.11 part 5), the route's goal fails, and its key stalls as any
// goal's without progress (EndInPlace). Any progress or a move counts anew
constexpr float IN_PLACE_YD = 10.0f;
constexpr std::uint8_t IN_PLACE_ENDS = 3;
constexpr char const* IN_PLACE_WORD = "in_place";  // the GoalStalled row's note: abandoned/in_place

// The ends in place counted so far, and the spot and log at the start of the first of them (NoteRouteStart)
struct InPlaceEnds
{
    BotSpot anchor;
    std::uint64_t log{0};
    std::uint8_t count{0};
    bool anchored{false};
};

// Planner-3 PV3 (PV.1): where the route's running order began (NoteRouteStart) and where its last danger end was, at
// which log, of an order at which node (SpotEndOf)
struct SpotEnds
{
    std::optional<BotSpot> begun;
    std::optional<BotSpot> danger;
    std::uint64_t dangerLog{0};
    std::uint32_t dangerNode{0};  // the travel graph node of that end's order; 0: it had none
    std::uint64_t dangerMs{
        0};  // Planner-4 PW2: game time of that end; one older than QuestAside::DANGER_LAPSE_MS is no memory
};

// Questing-3 QT30 (QT.12, QT.19): a node the bot saw empty and when (NoteEmpty), in getMSTime()
struct EmptySeen
{
    std::uint32_t node{0};
    std::uint32_t sinceMs{0};
};

// Planner-10 PK1: above the nodes of the largest place, 37 of one quest within 200 yards (the next has 25), so one
// place does not push out its own first nodes. 8 bytes a node: at most 512 a bot, and as much in each of its snapshots
constexpr std::size_t MAX_EMPTIED = 64;

// The goals whose product is experience or money: a grind or a gather gains XP without a log change
inline bool XpIsProgress(Goals::GoalKind kind)
{
    return kind == Goals::GoalKind::Grind || kind == Goals::GoalKind::Gather || kind == Goals::GoalKind::Money;
}

// The goals judged by what they took (professions WR20c): a gather or a money goal that gained items or copper made
// progress, whether or not its kills gave XP; an objective by the points taken and the loads delivered (WOP14)
inline bool GainIsProgress(Goals::GoalKind kind)
{
    return kind == Goals::GoalKind::Gather || kind == Goals::GoalKind::Money || kind == Goals::GoalKind::Objective;
}

// Questing-4 QU35: the stall net watches the kinds without a hard end of their own while the status that carries the
// goal out runs (`status`: StatusEnd::STATUS_*); an interlude, a trip, a fallback or flight is none of them
inline bool StallWatched(Goals::GoalKind kind, std::uint32_t status)
{
    switch (kind)
    {
        case Goals::GoalKind::Quest:
            return status == StatusEnd::STATUS_DO_QUEST;
        case Goals::GoalKind::Grind:
            return status == StatusEnd::STATUS_GO_GRIND || status == StatusEnd::STATUS_WANDER_RANDOM;
        case Goals::GoalKind::Money:
            return status == StatusEnd::STATUS_GO_GRIND || status == StatusEnd::STATUS_WANDER_RANDOM ||
                   status == StatusEnd::STATUS_DO_GATHER;
        case Goals::GoalKind::Gather:
            return status == StatusEnd::STATUS_DO_GATHER;
        default:
            return false;
    }
}

// Questing-4 QU35a: a watched run the stall net holds (StallNet.h), as the bot does not work the goal there: in flight
// or on a transport (`travelling`), on the way to a quest order's place (`onWay`, before its arrival), in an arrived
// order's respawn wait (`waits`, sat out; its dry end bounds it) or on the walk to a grind's place (GO_GRIND)
inline bool StallHeld(std::uint32_t status, bool travelling, bool onWay, bool waits)
{
    return travelling || onWay || waits || status == StatusEnd::STATUS_GO_GRIND;
}

// The goal in the slot (no interlude) while its executor runs: its key, the log signature and the experience (level
// and XP, XpNow) when it started
struct Run
{
    std::uint64_t key{0};
    std::uint64_t startLog{0};
    std::uint64_t startXp{0};
    bool xpCounts{false};  // XpIsProgress(kind): XP gained is progress
    bool running{false};
    bool outside{false};  // its status was ended from outside since the executor last started (NoteStatusEnd)
    Goals::GoalKind kind{Goals::GoalKind::None};
    bool judged{false};  // a judged end of its executor came (NoteStatusEnd): the last one's outcome and note
    StatusEnd::Outcome lastOutcome{StatusEnd::Outcome::Finished};
    char const* lastNote{""};    // a literal (StatusEnd::Note)
    std::uint64_t startGain{0};  // the bot's copper plus its bag items' count at the start (Planner GainNow)
    bool gainCounts{false};      // GainIsProgress(kind): a gain of them is progress
    bool danger{false};          // its judged last outcome is Danger (NoteStatusEnd, AW38b): kept until the run ends
    bool caught{false};          // a fishing trip of it caught something (NoteCatch): EndRun
};

// A stall EndRun recorded, until the planner writes its event row (GoalStalled): the goal's kind and what last
// ended its executor (3.19 (6): the nights rank stalls by it), or a refused start (StartActive, WQ6b)
struct StallRow
{
    Goals::GoalKind kind{Goals::GoalKind::None};
    bool judged{false};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* note{""};
    bool refused{false};    // its executor refused the start: the row's word is "refused"
    std::uint32_t node{0};  // a failed order's node (RememberOrder): the row's amount
};

constexpr std::uint32_t PAUSE_MS = 10 * 60 * 1000;  // a paused plan goes on by itself after this long

// The ranking with the started option first: the goal row's choice is what the bot does, the others its alternatives
inline Goals::Ranked ChosenFirst(Goals::Ranked ranked, std::size_t index)
{
    if (index > 0 && index < ranked.options.size())
        std::rotate(ranked.options.begin(), ranked.options.begin() + static_cast<std::ptrdiff_t>(index),
                    ranked.options.begin() + static_cast<std::ptrdiff_t>(index) + 1);
    return ranked;
}

// Strength SG8 (PLAN 3.6): an earning under way: its scope (the part, the purse to reach, the bound; its start 0, the
// clock the minutes since StrengthRun::startedMs, so a test's age moves the start back), the needs' reserve the plan
// read (the gear's purse is what lies above it), its circuit (the plan's at its start: resumed after an interlude it
// walks it again, a later plan holds none), the progress at its start and the end the executor found
struct EarnRun
{
    Strength::EarnScope scope;
    std::uint64_t reserve{0};
    std::vector<std::uint32_t> stops;
    double startProgress{0.0};
    Strength::EarnEnd end{Strength::EarnEnd::Running};
};

// Strength (SG6): the strength goal that holds the slot: the choice the plan made it for, the parts that choice read,
// and its start (Active::startedMs); an earning's run (SG8)
struct StrengthRun
{
    Strength::Choice choice;
    Strength::Parts parts;
    std::uint32_t startedMs{0};
    std::optional<EarnRun> earn;
};

// Profession coverage WPC29 (WPC.22): how a session ended. Its time (the verdict's working time and its walk), the
// lag closed (the skill reached the reference), its goal's last stop (the executor ended it), a due or pressing need
// that took over, or another goal that replaced it
enum class SessionEnd : std::uint8_t
{
    Running,
    Time,
    Closed,
    LastStop,
    Need,
    Replaced
};

constexpr char const* SessionEndWord(SessionEnd end)
{
    switch (end)
    {
        case SessionEnd::Time:
            return "time";
        case SessionEnd::Closed:
            return "closed";
        case SessionEnd::LastStop:
            return "last_stop";
        case SessionEnd::Need:
            return "need";
        case SessionEnd::Replaced:
            return "replaced";
        default:
            return "running";
    }
}

// The session under way: its goal (every plan marks it as the session option, Situation::sessionGoal), the kind and
// skill the checkpoint chose, its start, its bound in minutes and the reference and skill at its start
struct SessionRun
{
    Goals::SessionGoal goal;
    SessionRules::SessionKind kind{SessionRules::SessionKind::Lap};
    std::uint16_t skill{0};
    std::uint32_t startedMs{0};
    double minutes{0.0};
    std::uint32_t reference{0};
    std::uint32_t startValue{0};
};

// The session's end by its own bounds while it runs: the lag closed first, then its time
inline SessionEnd SessionEndOf(SessionRun const& run, double minutes, std::uint32_t value)
{
    if (run.reference && value >= run.reference)
        return SessionEnd::Closed;
    return minutes >= run.minutes ? SessionEnd::Time : SessionEnd::Running;
}

// Planner-5 PY25: a stone refused at its cast, by the kind that sent the bot: a sick bot's ends with the sickness, a
// bind's (the no-option bound) when the plan offers it no more
enum class StoneRefused : std::uint8_t
{
    None,
    Sick,
    Bound
};

// Profession coverage WPC45b: what a bot's plans found of the trips to its skill path's quests. Memory only
struct CraftTrips
{
    std::vector<std::pair<std::uint32_t, std::uint32_t>> noWay;  // (quest, when a plan found no way to its next place)
    std::uint32_t toldFar{0};                                    // the quest last told as too far
};

// So long a quest without a way stays out of the path's bills; then a plan may choose it and ask again [E]
constexpr std::uint32_t CRAFT_NO_WAY_MS = 60 * 60 * 1000;

// The quests out of the path's bills now, ascending
inline std::vector<std::uint32_t> CraftNoWay(CraftTrips const& trips, std::uint32_t now)
{
    std::vector<std::uint32_t> quests;
    for (auto const& [quest, since] : trips.noWay)
        if (now - since < CRAFT_NO_WAY_MS)
            quests.push_back(quest);
    std::sort(quests.begin(), quests.end());
    return quests;
}

// A plan taken found no way to the quest's next place; the ones whose time is over are forgotten
inline void NoteCraftNoWay(CraftTrips& trips, std::uint32_t quest, std::uint32_t now)
{
    std::erase_if(trips.noWay, [quest, now](auto const& seen)
                  { return seen.first == quest || now - seen.second >= CRAFT_NO_WAY_MS; });
    trips.noWay.emplace_back(quest, now);
}

// Whether a plan's too far quest is to be told: once, until another one is
inline bool TellCraftFar(CraftTrips& trips, std::uint32_t quest)
{
    return quest && std::exchange(trips.toldFar, quest) != quest;
}

// Planner-9 PR3: what an errand's stops gave so far (`got`: bits by purpose, Planner::NoteErrandGot) and what its end
// reads (Planner::OnStatusEnd, EndService). Emptied where an errand starts: a goal's start, a group's service stop
struct ErrandFacts
{
    std::uint32_t got{0};
    std::uint64_t lessonGold{0};  // the purse that pays the lesson or riding rank the bot was short for; 0: none
    WorldTravel::NeedLevel repair{WorldTravel::NeedLevel::None};  // the gear at the end
    bool favourStays{false};                                      // the guild favour is still owed at the end

    void Note(Goals::ErrandPurpose purpose) { got |= 1u << static_cast<unsigned>(purpose); }
    bool Got(Goals::ErrandPurpose purpose) const { return (got & 1u << static_cast<unsigned>(purpose)) != 0; }
};

// Whether the errand gave something of what it was for, asked per need when it ends; no is a failed errand
// (FailureBook::Cause::ErrandFailed), or the same need would start the same trip again at once. A lesson counts when
// one was learned, a sale or goods when one stack changed hands, a repair when nothing presses any more and the wear is
// gone or a part of it was paid. A purpose without a fact of its own (a craft, the stone, the strength's buy trip:
// their own memories) is not judged here
inline bool StopGave(Goals::ErrandPurpose purpose, ErrandFacts const& facts)
{
    using Goals::ErrandPurpose;
    using WorldTravel::NeedLevel;
    switch (purpose)
    {
        case ErrandPurpose::Repair:
            return facts.repair < NeedLevel::Wanted ||
                   (facts.repair < NeedLevel::Pressing && facts.Got(ErrandPurpose::Repair));
        case ErrandPurpose::OrderMail:
        case ErrandPurpose::GuildBank:
            return !facts.favourStays;
        case ErrandPurpose::BagsFull:
        case ErrandPurpose::Stock:
        case ErrandPurpose::Bag:
            return facts.Got(purpose);
        default:
            return !Goals::OwnStopErrand(purpose) || facts.Got(purpose);
    }
}

// The needs a trip's tasks stand for, each with the errand a bot alone makes for it; the first five are those of a
// group's service stop (QuestOrder::services). A rune is told by its step. Mail, bank and auction are extras; a weapon
// skill, a profession lesson, PvP gear, a hand-in and a craft have no errand of their own (CN.99): no needs here
constexpr std::array<std::pair<WorldTravel::ErrandKind, Goals::ErrandPurpose>, 9> TRIP_NEEDS = {
    {{WorldTravel::ErrandKind::Sell, Goals::ErrandPurpose::BagsFull},
     {WorldTravel::ErrandKind::Repair, Goals::ErrandPurpose::Repair},
     {WorldTravel::ErrandKind::Train, Goals::ErrandPurpose::Training},
     {WorldTravel::ErrandKind::Ride, Goals::ErrandPurpose::Riding},
     {WorldTravel::ErrandKind::Shop, Goals::ErrandPurpose::Stock},
     {WorldTravel::ErrandKind::BuyBag, Goals::ErrandPurpose::Bag},
     {WorldTravel::ErrandKind::Tame, Goals::ErrandPurpose::Pet},
     {WorldTravel::ErrandKind::Stable, Goals::ErrandPurpose::Pet},
     {WorldTravel::ErrandKind::Charter, Goals::ErrandPurpose::Charter}}};
constexpr auto SERVICE_NEEDS = std::span(TRIP_NEEDS).first<5>();

// The member's share of a service stop gave something of one of its needs: the order is done
inline bool ServiceGave(std::uint16_t services, ErrandFacts const& facts)
{
    return std::any_of(SERVICE_NEEDS.begin(), SERVICE_NEEDS.end(), [&](auto const& need)
                       { return (services & Goals::ErrandBit(need.first)) && StopGave(need.second, facts); });
}

// A bot's planner side on its map thread (Planner::BotState::goals). A reset that ends the status starts it anew
// (Planner::ResetPlanner)
struct BotGoals
{
    Slot slot;
    std::shared_ptr<Goals::GoalPlan const> plan;  // the newest plan taken
    std::uint32_t planMs{0};                      // its snapshot's time; 0 = none
    bool planUsed{false};                         // a plan starts at most one new goal
    RouteGoal route;                              // the current route goal's progress, across plans
    RouteDues routeDues;                          // what it still owes to the log and to a switch
    std::vector<UnfitEvent> unfitEvents;          // for the service's log line, which empties it (TellOrder)
    InPlaceEnds inPlace;                          // route orders ended in place, across goals (EndInPlace)
    SpotEnds spotEnds;                            // planner-3 PV3: a refused start's and a danger end's spots
    Run run;                                      // the current goal's run (the stall rule)
    std::vector<EmptySeen> emptied;               // nodes seen empty, oldest first (NoteEmpty)
    FailureBook::Book failures;                   // CN24: what failed; every reset keeps it (ResetPlanner)
    std::vector<FailureBook::Ended> cleared;      // rows still to write (SettleFailures)
    std::uint32_t dangerLoggedMs{0};              // the last quest_field danger rows (QS16b, once a minute)
    std::uint64_t goalRowMs{0};                   // planner-4 PW8: the log ms of the last goal row (TakeGoalRow)
    bool inFallback{false};                       // the status is the idle step's fallback (NoteFallback)
    bool jobOut{false};                           // a job is out; Submit drops an older one, so its result is the one
    std::uint32_t idleSinceMs{0};                 // waiting for a plan since; 0 = not waiting
    bool waitCounted{false};
    ShareWait shareWait;  // planner-10 PK2: a company member without its share
    bool lastRejected{false};
    bool lastFailed{false};
    std::uint8_t noOptionRun{0};  // unstarted answers in a row since the last started goal (BoundNoOption)
    std::uint8_t tripAnswers{0};  // errand trips in a row that were not here or had changed (TripAsksPlan)
    NotStarted notStarted;        // planner-4 PW1: the path of the last start that did not happen (StartOption)
    Fallback lastFallback{Fallback::None};
    std::uint32_t lastFallbackMs{0};
    std::uint32_t planVersion{0};  // the bot's state version its plan answers (Planner::BotState::stateVersion)
    bool joinWaits{false};         // PX2b: an awaited way (Goals::AwaitedLeads) waits: PlannerService's JoinWaits
    bool situationChanged{false};  // level, zone, life or group changed since the last plan decided (MomentsOf)
    StoneRefused stoneRefused{StoneRefused::None};  // PY25: waits for its next try (NoteStoneStart, StoneWaits)
    bool orderEnded{false};                         // questing-4 QU34: the order a switch waited for ended since then
    bool checkpoint{false};       // questing-4 QU35: a route order ended done since then (its field or its hand-ins)
    bool stall{false};            // questing-4 QU35: the stall net asked since then (Planner::BotState::stalled)
    std::uint64_t stopNumber{0};  // CN.70: the newest plan's, for the orders it gives; 0: the plan is no group's share
    bool group{false};            // groups and guilds WS13c (WS.34): the bot joined a questing group since then
    // Questing-4 QU37c: the route orders done (the variation draw's seed) and whether a variation was taken since the
    // last one; memory only, a logout starts both anew
    std::uint32_t ordersDone{0};
    bool variationTaken{false};
    // Strength (SG6, PLAN 3.3 rule 5): per part, what its last strength activity ended with, until the part reads fine
    // (TakePlan) or Choose finds its lag or the purse changed; memory only, a logout costs one extra try. The strength
    // goal under way, until its end remembers it (EndStrength)
    Strength::Memory strength{};
    std::optional<StrengthRun> strengthRun;
    // Strength SG7 (the SG6 review's checkpoint gap): a checkpoint whose strength choice no decided plan has made yet.
    // Set beside checkpoint (EndRouteOrder) and by a test's `playerbots strength <bot> checkpoint`; a plan asked while
    // it is set carries the choice (GoalPlan::strengthAsked) and deciding that plan spends it (SpendStrength). The
    // moments cannot carry it: SpendMoments clears checkpoint also for a plan asked before it, which made no choice
    bool strengthDue{false};
    // Profession coverage WPC29 (WPC.22): a checkpoint whose session no decided plan has chosen yet (set beside
    // strengthDue, spent by SpendSession), the quest orders done when the last session ended (none: never had one,
    // OrdersSinceSession), and the session under way (StartSession, EndSession). Memory only: a logout or a restart
    // starts them anew
    bool sessionDue{false};
    std::optional<std::uint32_t> sessionOrders;
    std::optional<SessionRun> sessionRun;
    // Planner PN24 (PN.32): the route order's own end that the status end after it reads (EndRouteOrder, spent by
    // StatusEndAsks), the own end whose ask that status end held for the idle step (OwesAsk, PlannerService OnIdle),
    // and whether the last status end that asked was an own end the route could go on from (the spare count's guard)
    std::optional<QuestOrderEnd> ownEnd;
    bool ownEndReached{false};
    std::optional<QuestOrderEnd> heldAsk;
    bool ownEndAsked{false};
    // Planner PN7: the last status end to idle held its ask, so the route walks on from the moments before it
    // (Goals::Delta::passed); spent with them
    bool stopPassed{false};
    QuestLog::Round pickups;  // a bot on an order: the accepts since its last plan (NotePickup)
    bool paused{false};       // the bridge paused the bot's plan (BridgePause)
    std::uint32_t pausedMs{0};
    bool stayPause{false};              // the pause belongs to a "wait here" and lasts as long as it (GC25)
    std::uint32_t publishedChanges{0};  // the slot's change count and the pause as last published (MarkPublished)
    bool publishedPaused{false};
    bool shortOpen{false};          // a NeedShort window is open: the plans taken since its begin had a shortfall
    std::string shortKind;          // its kind word, as at the begin (the end row repeats it)
    std::uint16_t bagSlotsSeen{0};  // the bag capacity as the errand trigger last saw it (BagSlotsChanged); 0 = not yet
    bool sickOpenSeen{false};  // recover's hand-over of a sick bot as the errand trigger last saw it (SickOpenChanged)
    ErrandFacts facts;         // what the running errand got (StopGave)
    // PQ15: the times of the last class lesson and riding skill taken (Goals::CarryDues; 0: none)
    std::uint32_t trainedMs{0};
    std::uint32_t riddenMs{0};
    // NQ1: the town the bot did something in during its visit (Planner::NoteBusiness, Goals::BusinessHere): its inns
    // are weighed for a bind then; NO_HUB: none
    std::uint32_t businessHub{NO_HUB};
    std::optional<StallRow> stallRow;  // EndRun's newest stall, until its row is written
    QuestFailRows::Sums questStalls;   // questing WQ38: per quest worked on orders, the time without a credit
    QuestAside::Rounds questRounds;    // questing-4 QU36: what the bot saw of its quests' fields since a credit
    // The game's answer about takes as last asked (questing WQ41a, Snapshot::takeable), the key of what it depends
    // on (PlannerFill.cpp TakeKey) and when it was asked: the goals job's snapshot asks the game again when the key
    // changed or the answer is TAKE_ANSWER_MS old (WQ41b); key 0 asks at the next snapshot (AskTakesAgain)
    std::uint64_t takeKey{0};
    std::uint32_t takeMs{0};
    std::vector<std::uint32_t> takeable;
    // questing-2 QS5 (d): the reward upgrades as last read (Snapshot::upgrades), the key of what they depend on
    // (PlannerFill.cpp UpgradeKey) and when they were read: read again when the key changed or after TAKE_ANSWER_MS
    std::uint64_t upgradeKey{0};
    std::uint32_t upgradeMs{0};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> upgrades;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> chainUpgrades;  // Snapshot::chainUpgrades, read with them
    // The skill path the newest plan brought (professions WR11), rebuilt with every plan; null: none yet
    std::shared_ptr<SkillPath::Path const> path;
    std::uint32_t pathMs{0};     // its snapshot's time
    std::uint32_t missedDay{0};  // WPC3: the day its missed recipes were last written
    CraftTrips craftTrips;       // WPC45b
    // The newest plan's gather rates (professions WR13c), null: none yet, so nothing is gated; and the nodes and
    // hides the pass-by gate judged in the running status (GatherPassBy.h)
    std::shared_ptr<Materials::Rates const> gatherRates;
    Gather::Passes passes;
    // Economy EC9b: the kill on the way it holds (WayKillRules.h), made at its first look for one
    std::shared_ptr<Gather::WayKills> wayKills;
};

// CN.74: the quest the bot was told to do, its goal in the slot or behind the interlude that holds it; 0: none
inline std::uint32_t OnlyQuestOf(BotGoals const& goals)
{
    Active const* const quest = goals.slot.Holding(Goals::GoalKind::Quest);
    return quest ? quest->onlyQuest : 0;
}

// CN.79: OnlyQuestOf for a test's order, whose quest is worked although listed as impossible; 0: none
inline std::uint32_t TriedQuestOf(BotGoals const& goals)
{
    Active const* const quest = goals.slot.Holding(Goals::GoalKind::Quest);
    return quest && quest->onlyQuestTried ? quest->onlyQuest : 0;
}

// Whether the held plan is one for the goals as they are: its route holds the quest the bot was told to do and no
// other, or the bot was told none and the route is its own. No order comes from a plan that does not fit (AdvanceRoute)
inline bool PlanFits(BotGoals const& goals) { return (goals.plan ? goals.plan->onlyQuest : 0) == OnlyQuestOf(goals); }

// CN.78: whether the planner leads the bot now: no test holds it, or the held bot was told to do a quest, which its
// hold lets through until the goal ends
inline bool PlannerFree(bool held, BotGoals const* goals) { return !held || (goals && OnlyQuestOf(*goals)); }

// The one way the route's state changes: what happened to the order. An event that does not fit changes nothing and is
// kept for the log
inline void TellOrder(BotGoals& goals, OrderEvent event)
{
    OrderPhase const phase = goals.route.state.Phase();
    if (!MoveOrder(goals.route.state, event))
        goals.unfitEvents.push_back({event, phase});
}

// The running order is given up without an end of its own (a refused start, danger at its node, another map)
inline void DropOrder(BotGoals& goals)
{
    if (!goals.route.running)
        return;
    goals.route.running.reset();
    TellOrder(goals, OrderEvent::Dropped);
}

// Nothing is left of the route goal: a new state too, which every start may assume
inline void ClearRoute(BotGoals& goals)
{
    goals.route = {};
    goals.routeDues = {};
}

// Groups-3 GC22 (GC.14, WS.84): under way on its own far trip: the far goal is held, also behind an interlude, and its
// order is taken (NextFar) and not reached. Not `running`: the trip itself runs no order, only its hand-in stops do.
// NextFar ends the trip at the arrival and at a failure; another goal starts with a fresh route (StartActive)
inline bool OnFarTrip(BotGoals const& goals)
{
    Active const* const quest = goals.slot.Holding(Goals::GoalKind::Quest);
    return quest && IsFarRoute(*quest) && goals.route.trip.alone;
}

// The bag capacity now (Planner::NoteBagSlots): true when it changed since the last look; the first look records it
inline bool BagSlotsChanged(BotGoals& goals, std::uint16_t slots)
{
    std::uint16_t const seen = std::exchange(goals.bagSlotsSeen, slots);
    return seen && seen != slots;
}

// Recover's hand-over of a sick bot now (Planner::NoteSickOpen, NR3): true only where it turned open, so the planner
// plans from the hand-over once and not at every check; a healthy bot or one not handed over is seen closed
inline bool SickOpenChanged(BotGoals& goals, bool open) { return !std::exchange(goals.sickOpenSeen, open) && open; }

// A bot's goal and newest plan as its map thread last published them (PlannerService's view), copied for a reader on
// another thread; the plan is immutable and the copy keeps it alive
struct PlanView
{
    Active goal;
    std::shared_ptr<Goals::GoalPlan const> plan;
    std::uint32_t planMs{0};
    bool jobOut{false};
    Fallback lastFallback{Fallback::None};
    bool paused{false};  // the bridge paused the bot's plan
};

// An order the memory keeps the bot from: any at a shut node or a failed place, a field order at a dry node. A held
// plan may predate the memory: its field order at a dry node is passed over whole, also one that hands in there, and
// the next plan offers that visit alone. CN.67: a group's stop at a shop is never one, whatever the bot's own pause for
// that shop says (that counts for a trip of its own, ErrandWaits). `dry` false: a dry node keeps the bot from nothing
inline bool Remembered(NodeMemory const& memory, QuestOrder const& order, bool dry = true)
{
    if (!order.node)
        return !order.serviceEntry &&
               std::binary_search(memory.places.begin(), memory.places.end(), PlaceSubject(order).id);
    auto const holds = [&order](std::vector<std::uint32_t> const& nodes)
    { return std::binary_search(nodes.begin(), nodes.end(), order.node); };
    return holds(memory.shut) || (dry && order.word == QuestOrderWord::Field && holds(memory.dry));
}

inline bool HasDanger(NodeMemory const& memory, std::uint32_t node)
{
    return node && std::any_of(memory.danger.begin(), memory.danger.end(),
                               [node](DangerNode const& entry) { return entry.node == node; });
}

// Awareness-7 AZ13: whether one of the memory's creatures got its mark after the held plan's snapshot
inline bool MarkedSince(BotGoals const& goals, NodeMemory const& memory)
{
    return std::any_of(goals.failures.entries.begin(), goals.failures.entries.end(),
                       [&](FailureBook::Entry const& entry)
                       {
                           return entry.cause == FailureBook::Cause::CreatureThere &&
                                  std::binary_search(memory.creatures.begin(), memory.creatures.end(),
                                                     FailureBook::CreatureOf(entry.subject)) &&
                                  (!goals.planMs || static_cast<std::int32_t>(entry.writtenMs - goals.planMs) > 0);
                       });
}

// Groups-guilds WS16d-1 (WS.40): the memory a held plan's next order is read against (AdvanceRoute, NextFar): a danger
// entry written after the plan's snapshot (planMs) is one that plan did not weigh, so its node is shut for it until a
// plan that knows the entry comes (which lists the node only for a side that holds). `alone`: the bot is in no party.
// AZ13: a creature's mark the plan did not know keeps the bot from every field order in the plan, because only a new
// plan reads which nodes hold the creature; a node that joined a mark the plan knew is just dry (RememberedNodes)
inline NodeMemory HeldPlanMemory(BotGoals const& goals, NodeMemory memory, bool alone = true)
{
    if (alone)
        memory.dry = DryAlone(memory);
    bool added = false;
    for (FailureBook::Entry const& entry : goals.failures.entries)
        if (std::uint32_t const node = static_cast<std::uint32_t>(entry.subject.id);
            entry.cause == FailureBook::Cause::Danger && HasDanger(memory, node) &&
            (!goals.planMs || static_cast<std::int32_t>(entry.writtenMs - goals.planMs) > 0))
        {
            memory.shut.push_back(node);
            added = true;
        }
    auto const inOrder = [](std::vector<std::uint32_t>& nodes)
    {
        std::sort(nodes.begin(), nodes.end());
        nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    };
    if (added)
        inOrder(memory.shut);
    if (!goals.plan || !MarkedSince(goals, memory))
        return memory;
    auto const leaveOut = [&memory](std::vector<QuestOrder> const& orders)
    {
        for (QuestOrder const& order : orders)
            if (order.node && std::any_of(order.expected.begin(), order.expected.end(), [](QuestOrderNeed const& need)
                                          { return need.objective != ORDER_HAND_IN && need.objective != ORDER_TAKE; }))
                memory.dry.push_back(order.node);
    };
    leaveOut(goals.plan->route.orders);
    for (Goals::RoutePlan const& route : goals.plan->route.farRoutes)
        leaveOut(route.orders);
    inOrder(memory.dry);
    return memory;
}

// Planner-5 PY17a: whether a held route gives this order: the memory does not keep the bot from it (Remembered) and one
// of its needs is still open (`open`, read from the bot's log on its map thread; none: every need is). The one test of
// the walk (AdvanceRoute) and of the plan that judges the running order (RefreshRoute)
inline bool GivesOrder(QuestOrder const& order, std::function<bool(QuestOrderNeed const&)> const& open,
                       NodeMemory const& memory)
{
    if (Remembered(memory, order))
        return false;
    // Groups-guilds WS18g (WS.65): the group's service stop expects no need and is still the member's order; WS20f2
    // (WS.84): so is an off-map member's trip to its group's stop (a far order with no need)
    if (order.stop == QuestStopKind::Service || (order.stop == QuestStopKind::Far && order.expected.empty()))
        return true;
    return std::any_of(order.expected.begin(), order.expected.end(),
                       [&open](QuestOrderNeed const& need) { return !open || open(need); });
}

// Whether the route starts this order for a bot on this map before any other (NextOrderOnMap). Groups and guilds WS18h:
// a group's far stop is given wherever it lies
inline bool StartsOnMap(QuestOrder const& order, std::uint32_t mapId)
{
    return order.mapId == mapId || order.stop == QuestStopKind::Far;
}

// The breaking moments the service finds when a plan is taken (questing-4 QU34, rule 1): each ends the running order
// early when the new route begins elsewhere. Danger ends an order in its executor; a forced option or a pressing or
// blocking need only takes the bot from it (NoteOrderLeft)
struct OrderAtPlan
{
    bool died{false};  // the bot died since the last plan taken
    // The order reported its node as seen empty since (questing-3 QT30): the order's own end, so that plan decides
    // between waiting there (KeptMinutes) and another stop
    bool emptied{false};
    bool stalled{false};  // the stall net (QU35)
    // The plan is a questing group's share, and which stop of which group it was made for (RouteGoal::stopNumber)
    bool share{false};
    std::uint64_t stopNumber{0};
    // The executor holds a target of the running order (a creature it fights, an object it opens): a plan that ends the
    // order ends it when that target is finished (TargetEnded)
    bool targetInHand{false};
    // Planner-5 PY17a: what the new route's orders are tested against, as at an order's start (GivesOrder,
    // StartsOnMap): the open needs, the memory (TakePlan adds the danger entries newer than the plan) and the bot's
    // map, and whether it may leave that by itself (pathing-2 PB16a: a route with no order here then gives its first
    // one elsewhere); `inLog`: whether a quest is in the bot's log. Left out: all open, nothing shut, any map, every
    // quest in the log
    std::function<bool(QuestOrderNeed const&)> open{};
    NodeMemory memory{};
    std::optional<std::uint32_t> mapId{};
    bool leaves{false};
    std::function<bool(std::uint32_t)> inLog{};
    bool alone{true};  // in no party (HeldPlanMemory)
    // Planner-7 PX2c: the node of the group's far stop that the bot's status travels to (NewRpgInfo::Travel::groupStop;
    // 0: no such trip, or a member's plan without a share), and the zone of a node (0 or left out: not known, so no
    // other node is in it)
    std::uint32_t trip{0};
    std::function<std::uint32_t(std::uint32_t)> zone{};

    bool Breaks() const { return died || emptied || stalled; }
};

// Whether the order still works a quest of the bot: one in its log, or a take or help need still open
inline bool WorksQuest(OrderAtPlan const& at, QuestOrder const& order)
{
    return std::any_of(order.expected.begin(), order.expected.end(), [&at](QuestOrderNeed const& need)
                       { return !at.inLog || at.inLog(need.quest) || !at.open || at.open(need); });
}

// Planner-5 PY17a: whether the running order goes on as this one of a new route: the same order (SameOrder), or a
// hand-in stop with a visit of the running hand-in order still open. That order walks to the ender or giver of its open
// needs, not to its node, and one ender stands near several nodes, so plans name the same visit at another node
inline bool GoesOnAs(QuestOrder const& running, QuestOrder const& order,
                     std::function<bool(QuestOrderNeed const&)> const& open)
{
    if (SameOrder(order, running))
        return true;
    if (order.word != QuestOrderWord::HandIn || running.word != QuestOrderWord::HandIn || order.stop != running.stop)
        return false;
    return std::any_of(order.expected.begin(), order.expected.end(),
                       [&running, &open](QuestOrderNeed const& need)
                       {
                           return (!open || open(need)) &&
                                  std::any_of(running.expected.begin(), running.expected.end(),
                                              [&need](QuestOrderNeed const& held)
                                              { return held.quest == need.quest && held.objective == need.objective; });
                       });
}

// What a new plan's route says of the running order, for the readers right after its take
struct PlanLook
{
    // Planner-5 PY17a: the place in the route of the first order it gives now (1-based; 0: none)
    std::size_t given{0};
    bool goesOn{false};  // that order is the running one (GoesOnAs)
};

// The reasons that broke an order: each is told to one plan only (OrderAtPlan)
constexpr bool IsBroken(QuestOrderWhy why)
{
    return why == QuestOrderWhy::SeenEmpty || why == QuestOrderWhy::Died || why == QuestOrderWhy::Stalled;
}

// A new plan's route replaces the held one (questing WQ18a). Its first order is the first it gives now (planner-5
// PY17a: GivesOrder, StartsOnMap), not its front: the order a replaced one would be followed by, so no plan ends an
// order and gives it again. The order that is running goes on when the new route's first order is it (GoesOnAs), and
// the walk goes on behind it: a refreshed route never starts the running order again, which would begin its stay anew
// with every plan. It does take that first order's needs (QT46: what has opened at its node since it started, so it
// does not end done before it; the executor's copy follows, NewRpgInternal::MarkOrderNeeds) and, from a share, its stop
// number. A route that begins elsewhere waits for the running order's own end, and then its first order follows
// (NextOrder; QU.20). It ends the running order only for a reason of CN.70:
// - something broke it (OrderAtPlan::Breaks). It then leaves also at the plans after that one, which do not hear of the
//   moment again, until one begins with it;
// - nothing of it is left to do (WorksQuest). A quest the route merely leaves out is worked to the order's own end;
// - its questing group's stop is over: the share's stop number is not the order's, and the share gives an order now;
// - its group's stop gives way to an urgent visit, the share's first order now (CN.71; QuestOrder::urgent). A lesson
//   visit is no reason by itself: the group makes it when its stop is over.
// The bot finishes the target in hand first (TargetEnded), unless it died.
// Planner-7 PX2c: a trip to the group's far stop goes on when the share's stop is the same one, and while it is under
// way (at.trip) also when the stop lies in the zone of its node. PX11 (PX.6): the bot's death does not break a trip
// that is kept, else a member would drop out of its group's order each time it dies on the way. A replaced order leaves
// its trip (FarTrip::left, EndsLeftTrip). A share also leaves a trip that no order holds, when it gives an order
// elsewhere
inline PlanLook RefreshRoute(BotGoals& goals, Goals::RoutePlan const* fresh, OrderAtPlan const& at = {})
{
    RouteGoal& goal = goals.route;
    PlanLook look;
    // planner-2 PT9: the earlier plan's row; TakeGoals sets it again after this plan's switch
    goals.routeDues.rowDue = false;
    goal.trip.left = 0;
    if (goal.trip.alone)  // questing-3 QT3b: a far goal's order is no near route's; the plan's switch decides on it
    {
        TellOrder(goals, OrderEvent::PlanKeeps);
        goal.why = QuestOrderWhy::None;
        return look;
    }
    QuestOrder const* first = nullptr;
    // The first order past a service stop, on any map: a trip crosses to its stop's map (WS20f2)
    QuestOrder const* stop = nullptr;
    std::size_t away = 0;  // the first order it gives on another map (its place + 1), given when none lies here
    for (std::size_t index = 0; fresh && index < fresh->orders.size() && !(first && stop); ++index)
    {
        QuestOrder const& order = fresh->orders[index];
        if (!GivesOrder(order, at.open, at.memory))
            continue;
        if (!stop && order.stop != QuestStopKind::Service)
            stop = &order;
        if (first)
            continue;
        if (!at.mapId || StartsOnMap(order, *at.mapId))
        {
            first = &order;
            look.given = index + 1;
        }
        else if (!away)
            away = index + 1;
    }
    if (!first && away && at.leaves)
    {
        first = &fresh->orders[away - 1];
        look.given = away;
    }
    bool const same = goal.running && first && GoesOnAs(*goal.running, *first, at.open);
    look.goesOn = same;
    if (same)
    {
        goal.running->expected = first->expected;
        goal.running->party = first->party;  // groups-guilds WS16d-3: the executor's copy follows too
        if (at.share)
            goal.stopNumber = at.stopNumber;
    }
    goal.next = same ? look.given : 0;
    // Groups and guilds WS20f2 (WS.84): a running trip to the group's stop (a far stop's order) goes on when the newer
    // share names the same stop (its first stop past a service stop in front); the share's order there comes after
    // the arrival (next 0)
    bool const farRuns = goal.running && goal.running->stop == QuestStopKind::Far && goal.running->node;
    bool const ownTrip = farRuns && goal.running->node == at.trip;
    auto const sameZone = [&at, stop]()
    {
        std::uint32_t const zone = at.zone && stop->node ? at.zone(at.trip) : 0;
        return zone && zone == at.zone(stop->node);
    };
    bool const tripKept = farRuns && !same && stop && (stop->node == goal.running->node || (ownTrip && sameZone()));
    bool const brokenBefore = goal.state.leave != OrderLeave::Stays && IsBroken(goal.why);
    // CN25b: the row names the first reason that holds
    auto const reason = [&]()
    {
        if (!goal.running || same)
            return QuestOrderWhy::None;
        if (at.emptied)
            return QuestOrderWhy::SeenEmpty;
        if (at.stalled)
            return QuestOrderWhy::Stalled;
        if (at.died && !tripKept)
            return QuestOrderWhy::Died;
        if (brokenBefore)
            return goal.why;
        if (tripKept)
            return QuestOrderWhy::None;
        if (at.share && first && goal.stopNumber != at.stopNumber)
            return QuestOrderWhy::StopMoved;
        if (first && first->urgent)
            return QuestOrderWhy::Visit;
        return WorksQuest(at, *goal.running) ? QuestOrderWhy::None : QuestOrderWhy::NothingLeft;
    };
    goal.why = reason();
    bool const replaced = goal.why != QuestOrderWhy::None;
    // Only an order at work holds a target
    bool const toTargetEnd = replaced && !at.died && at.targetInHand && goal.state.order == OrderPhase::UnderWay &&
                             !goal.state.aside && !goal.state.LeavesNow();
    // Questing-3 QT5a: any of the three ends the wait for the plan a far arrival asked for
    TellOrder(goals, toTargetEnd ? OrderEvent::PlanLeavesAtTargetEnd
                     : replaced  ? OrderEvent::PlanLeaves
                                 : OrderEvent::PlanKeeps);
    bool const left =
        ownTrip ? replaced
                : at.trip && !goal.running && at.share && first && stop && stop->node != at.trip && !sameZone();
    goal.trip.left = left ? at.trip : 0;
    goal.heldAt = 0;
    if (fresh && goal.running && !same && (!replaced || toTargetEnd))
        for (std::size_t index = 0; index < fresh->orders.size() && !goal.heldAt; ++index)
            if (SameOrder(fresh->orders[index], *goal.running))
                goal.heldAt = index + 1;
    return look;
}

// The executor's target of an order held to that target's end (RefreshRoute) has ended: the order is replaced now, as a
// take without a target in hand would have done. True: it was
inline bool TargetEnded(BotGoals& goals)
{
    if (goals.route.state.leave != OrderLeave::AtTargetEnd)
        return false;
    TellOrder(goals, OrderEvent::TargetFinished);
    goals.route.heldAt = 0;
    return true;
}

// A checked plan replaces the old one. Its route replaces the held one
// (RefreshRoute; `at`: the running order as the service finds it)
inline PlanLook TakePlan(BotGoals& goals, std::shared_ptr<Goals::GoalPlan const> plan, std::uint32_t planMs,
                         OrderAtPlan at = {})
{
    goals.lastRejected = false;
    goals.lastFailed = false;
    goals.plan = std::move(plan);
    // PY25: a bind's stone the plan offers no more is waited for no longer
    if (goals.stoneRefused == StoneRefused::Bound && goals.plan && goals.plan->ranked.ok &&
        std::none_of(goals.plan->ranked.options.begin(), goals.plan->ranked.options.end(),
                     [](Goals::Option const& option) { return option.errand == Goals::ErrandPurpose::BoundHearth; }))
        goals.stoneRefused = StoneRefused::None;
    goals.planMs = planMs;
    goals.stopNumber = at.share ? at.stopNumber : 0;
    at.memory = HeldPlanMemory(goals, std::move(at.memory),
                               at.alone);  // against this plan's time, as its orders' starts read it
    PlanLook const look = RefreshRoute(goals, goals.plan ? &goals.plan->route : nullptr, at);
    goals.planUsed = false;
    // Strength (SG6): a checkpoint's plan read the parts; one that reads fine loses its memory here too, as Forget did
    // in the job before Choose (only the parts read fine: a strength goal that ended since keeps what it remembered)
    if (goals.plan && goals.plan->ranked.strength)
        goals.strength = Strength::Forget(goals.strength, goals.plan->ranked.strength->parts);
    return look;
}

// Strength (SG6, PLAN 3.3 rule 5): the strength goal's end, however it ends, remembers its part with the lag it was
// chosen at and the sum an earning was for (Strength::Remember). The lag at the choice stands for the lag at the end:
// training and riding read complete only in the planner's job (from its needs list), and a visit that closed the lag
// reads fine at the next checkpoint, which forgets it
inline void EndStrength(BotGoals& goals)
{
    if (!goals.strengthRun)
        return;
    goals.strength = Strength::Remember(goals.strength, goals.strengthRun->choice, goals.strengthRun->parts);
    goals.strengthRun.reset();
}

// A status ended (Planner::OnStatusEnd): the strength goal's end when it holds the slot
inline void NoteStrengthEnd(BotGoals& goals)
{
    if (goals.strengthRun && goals.slot.Query().startedMs == goals.strengthRun->startedMs)
        EndStrength(goals);
}

// Strength SG8 (PLAN 3.6): an interlude that starts over the strength goal holding the slot (the slot keeps that goal
// behind it, Slot::Set) keeps its run too: the needs' trip at full bags does not end an earning. The run is set aside
// before the goal's status hands over (Planner::OnStatusEnd ends the strength goal that holds the slot) and given
// back by StartStrength; none for any other start
inline std::optional<StrengthRun> SetStrengthAside(BotGoals& goals, Goals::GoalKind starting)
{
    Active const& current = goals.slot.Query();
    if (!goals.strengthRun || !Goals::IsInterlude(starting) || !current.Is() || Goals::IsInterlude(current.kind) ||
        current.startedMs != goals.strengthRun->startedMs)
        return std::nullopt;
    return std::exchange(goals.strengthRun, std::nullopt);
}

// A plan's option started as the goal at startedMs: a strength goal still under way ends now (it was replaced), and
// the option the plan's strength choice marked begins one; an earning's with its scope: the purse to reach is the
// part's price (Choice::cost), its bound the part's, the reserve and the circuit the plan's (SG8). An interlude keeps
// the strength goal behind it (the run SetStrengthAside took, `aside`, or one kept by an earlier interlude): that goal
// goes on after it. True when an earning began
inline bool StartStrength(BotGoals& goals, Goals::Option const& option, std::uint32_t startedMs,
                          std::optional<StrengthRun> aside = std::nullopt)
{
    if (aside)
        goals.strengthRun = std::move(aside);
    if (!option.strength && goals.strengthRun && goals.slot.PreviousStartedMs() == goals.strengthRun->startedMs)
        return false;
    EndStrength(goals);
    if (!option.strength || !goals.plan || !goals.plan->ranked.strength)
        return false;

    Strength::Choice const& choice = goals.plan->ranked.strength->choice;
    goals.strengthRun = StrengthRun{choice, goals.plan->ranked.strength->parts, startedMs, std::nullopt};
    if (choice.remedy != Strength::Remedy::Earn || !choice.part)
        return false;
    goals.strengthRun->earn = EarnRun{
        {*choice.part, choice.cost, 0.0, choice.bound}, goals.plan->ranked.need.baseReserve, goals.plan->earnStops};
    return true;
}

// Strength SG8 (PLAN 3.6): the interlude ended and the goal behind it goes on (Slot::End moved its start on by the
// interlude's length; `behindMs` its start before): the strength run follows its goal. An earning's clock does not
// stop for the needs' trip: its start moves back by the same, so its bound passes at the same time
inline void FollowStrength(BotGoals& goals, std::uint32_t behindMs)
{
    Active const& resumed = goals.slot.Query();
    if (!goals.strengthRun || !behindMs || goals.strengthRun->startedMs != behindMs || !resumed.Is())
        return;
    constexpr double MS_PER_MINUTE = 60000.0;
    std::uint32_t const shift = resumed.startedMs - behindMs;
    goals.strengthRun->startedMs = resumed.startedMs;
    if (goals.strengthRun->earn)
        goals.strengthRun->earn->scope.startMinutes -= static_cast<double>(shift) / MS_PER_MINUTE;
}

// The running order's executor started: it is at work. The start itself may have ended a status of this order
// (NoteOrderLeft), which set it aside
inline void NoteOrderBegun(BotGoals& goals)
{
    goals.route.left.reset();
    if (goals.route.state.aside)
        TellOrder(goals, OrderEvent::ComeBack);
}

// Questing-4 QU35: the bot stands elsewhere than where it left its order (NoteOrderLeft): another map, or farther than
// IN_PLACE_YD. An unknown place counts as not moved
inline bool MovedFrom(std::optional<BotSpot> const& left, BotSpot const& at)
{
    if (!left)
        return false;
    float const dx = at.x - left->x;
    float const dy = at.y - left->y;
    return at.mapId != left->mapId || dx * dx + dy * dy > IN_PLACE_YD * IN_PLACE_YD;
}

// Questing-4 QU34: a route order is under way and runs to its own end (not replaced, no far goal's)
inline bool OrderUnderWay(BotGoals const& goals)
{
    return goals.route.running && !goals.route.state.LeavesNow() && !goals.route.trip.alone;
}

// The share of a quest's work left at or below which an order finishes before a due option (a tuning value)
constexpr float FINISH_FIRST_SHARE = 0.25f;

// Whether a due option waits for the running order's end: each quest it works has at most FINISH_FIRST_SHARE of its
// work left (`workLeft`: QuestFields::WorkLeft by quest); a hand-in or a take has none
inline bool FinishesFirst(QuestOrder const& order, std::function<float(std::uint32_t)> const& workLeft)
{
    return std::all_of(order.expected.begin(), order.expected.end(),
                       [&workLeft](QuestOrderNeed const& need)
                       {
                           return need.objective == ORDER_HAND_IN || need.objective == ORDER_TAKE ||
                                  workLeft(need.quest) <= FINISH_FIRST_SHARE;
                       });
}

// The most work any quest of the order has left (the share FinishesFirst compares; a hand-in or a take has none): the
// figure of the need row that took the bot from an order (NQ29)
inline float MostWorkLeft(QuestOrder const& order, std::function<float(std::uint32_t)> const& workLeft)
{
    float most = 0.0f;
    for (QuestOrderNeed const& need : order.expected)
        if (need.objective != ORDER_HAND_IN && need.objective != ORDER_TAKE)
            most = std::max(most, workLeft(need.quest));
    return most;
}

// The plan's switch (Goals::ReplanDecision) was deferred: it waits for the running order's end (EndRouteOrder sets
// BotGoals::orderEnded). A switch that starts at once ends no order: an interlude takes the bot from it, and the place
// decides at the return (NextOrder); another goal starts with a route of its own (StartActive)
inline void NoteReplan(BotGoals& goals, Goals::Replan const& replan)
{
    if (replan.deferred)
        goals.routeDues.switchWaits = true;
}

// Planner-5 PY25: while a refused stone waits, the plan is asked at the fallback's clock (FallbackAskDue) and every
// plan finds the situation changed, so that a replan may switch to it
inline bool StoneWaits(BotGoals const& goals) { return goals.stoneRefused != StoneRefused::None; }

inline void EndSickStone(BotGoals& goals, bool sick)
{
    if (!sick && goals.stoneRefused == StoneRefused::Sick)
        goals.stoneRefused = StoneRefused::None;
}

// Questing-4 QU35 (review note 2): the moments a fresh plan is put up against (Goals::Delta). They are spent only where
// a plan decides (a Take, a Replan, the idle step's full choice): a Keep leaves them for the next plan, since no clock
// ranks the goal again
inline Goals::Delta MomentsOf(BotGoals const& goals)
{
    Goals::Delta moments;
    moments.situation = goals.situationChanged || StoneWaits(goals);
    moments.orderEnd = goals.orderEnded;
    moments.checkpoint = goals.checkpoint;
    moments.stall = goals.stall;
    moments.group = goals.group;
    moments.passed = goals.stopPassed;
    return moments;
}

inline void SpendMoments(BotGoals& goals)
{
    goals.situationChanged = false;
    goals.orderEnded = false;
    goals.checkpoint = false;
    goals.stall = false;
    goals.group = false;
    goals.stopPassed = false;
}

// Strength SG7: a plan decides (beside SpendMoments). One asked with the strength flag set made the checkpoint's choice
// and spends the flag; one asked before it leaves the flag, and true says the next plan must be asked, which carries
// the choice (one extra plan at most per checkpoint)
inline bool SpendStrength(BotGoals& goals)
{
    if (!goals.strengthDue)
        return false;

    if (goals.plan && goals.plan->strengthAsked)
    {
        goals.strengthDue = false;
        return false;
    }

    return true;
}

// Profession coverage WPC29: a plan decides (beside SpendStrength). One asked with the session flag set made the
// checkpoint's choice and spends the flag; one asked before it leaves the flag, and true says the next plan must be
// asked, which makes the choice
inline bool SpendSession(BotGoals& goals)
{
    if (!goals.sessionDue)
        return false;
    if (goals.plan && goals.plan->sessionAsked)
    {
        goals.sessionDue = false;
        return false;
    }
    return true;
}

// The moments and the choices due that a plan's decision spends (SpendMoments, SpendStrength, SpendSession)
struct DueMoments
{
    bool situationChanged{false};
    bool orderEnded{false};
    bool checkpoint{false};
    bool stall{false};
    bool group{false};
    bool stopPassed{false};
    bool strength{false};
    bool session{false};
};

inline DueMoments MomentsDue(BotGoals const& goals)
{
    return {goals.situationChanged, goals.orderEnded,  goals.checkpoint, goals.stall, goals.group,
            goals.stopPassed,       goals.strengthDue, goals.sessionDue};
}

// The plan decided nothing after all (TripAsksPlan): the next one decides with the same moments
inline void GiveBackMoments(BotGoals& goals, DueMoments const& due)
{
    goals.situationChanged = goals.situationChanged || due.situationChanged;
    goals.orderEnded = goals.orderEnded || due.orderEnded;
    goals.checkpoint = goals.checkpoint || due.checkpoint;
    goals.stall = goals.stall || due.stall;
    goals.group = goals.group || due.group;
    goals.stopPassed = goals.stopPassed || due.stopPassed;
    goals.strengthDue = goals.strengthDue || due.strength;
    goals.sessionDue = goals.sessionDue || due.session;
}

// The quest orders done since the last session ended; a bot that never had one counts as many (the bound's most)
inline std::uint32_t OrdersSinceSession(BotGoals const& goals)
{
    if (!goals.sessionOrders)
        return SessionRules::ORDERS_BETWEEN_MAX;
    return goals.ordersDone >= *goals.sessionOrders ? goals.ordersDone - *goals.sessionOrders : 0;
}

// The session's goal for the next plan (Situation::sessionGoal); none without one under way
inline std::optional<Goals::SessionGoal> SessionGoalOf(BotGoals const& goals)
{
    if (!goals.sessionRun)
        return std::nullopt;
    return goals.sessionRun->goal;
}

// The session ends, however it ends: the orders between count from here. The run, for its end row
inline std::optional<SessionRun> EndSession(BotGoals& goals)
{
    if (!goals.sessionRun)
        return std::nullopt;
    goals.sessionOrders = goals.ordersDone;
    return std::exchange(goals.sessionRun, std::nullopt);
}

// A plan's option starts as the goal at startedMs. The session's own goal again (after an interlude) keeps it, and
// so does an interlude below pressing: the session goes on after it. Any other start ends it, a due or pressing need
// as `need`. The option the checkpoint's session marked begins one. The run that ended, for its end row
struct SessionStart
{
    std::optional<SessionRun> ended;
    SessionEnd end{SessionEnd::Running};
    bool began{false};
};

inline SessionStart StartSession(BotGoals& goals, Goals::Option const& option, std::uint32_t startedMs)
{
    SessionStart start;
    if (goals.sessionRun)
    {
        // economy EC6b: the session's line in its zone from another first stop goes on, its goal now that stop
        Goals::SessionGoal& goal = goals.sessionRun->goal;
        if (Goals::SessionHolds(goal, option.kind, option.target, option.gatherLine, option.gatherZone))
        {
            goal.target = option.target;
            return start;
        }
        if (Goals::IsInterlude(option.kind) && option.level < Goals::NeedLevel::Pressing)
            return start;
        start.end = option.level >= Goals::NeedLevel::Pressing ? SessionEnd::Need : SessionEnd::Replaced;
        start.ended = EndSession(goals);
    }
    // A plan asked before the last session ended (no quest order done since) begins none: its mark is stale
    if (!option.session || !goals.plan || !goals.plan->ranked.session || !goals.plan->ranked.session->verdict.chosen ||
        !OrdersSinceSession(goals))
        return start;
    Goals::SessionPlan const& plan = *goals.plan->ranked.session;
    goals.sessionRun = SessionRun{{option.kind, option.target, option.gatherLine, option.gatherZone},
                                  plan.chosen.kind,
                                  plan.chosen.skill,
                                  startedMs,
                                  plan.verdict.minutes + plan.chosen.walkMinutes,
                                  plan.reference,
                                  plan.value};
    start.began = true;
    return start;
}

// A status ended (Planner::OnStatusEnd): the session's goal ended by its executor (its last stop) when it holds the
// slot. Economy EC6b: a status replaced by the next one (toIdle false) is no end: the goal that took the slot first
// kept the session (its line in its zone from another first stop, StartSession) or ended it. The run, for its end row
inline std::optional<SessionRun> NoteSessionEnd(BotGoals& goals, bool toIdle)
{
    Active const& current = goals.slot.Query();
    if (!toIdle || !goals.sessionRun || !current.Is() || current.kind != goals.sessionRun->goal.kind ||
        current.target != goals.sessionRun->goal.target)
        return std::nullopt;
    return EndSession(goals);
}

// NeedShort (upkeep §3.14): a taken plan's shortfall opens a window when there was none and closes it when it is back
// at 0. A change of the unpaid kind inside a window is no new window
enum class ShortChange : std::uint8_t
{
    None,
    Begin,
    End
};

inline ShortChange NoteShort(BotGoals& goals, std::uint64_t shortfallCopper, std::string const& kind)
{
    if (shortfallCopper > 0 && !goals.shortOpen)
    {
        goals.shortOpen = true;
        goals.shortKind = kind;
        return ShortChange::Begin;
    }
    if (shortfallCopper == 0 && goals.shortOpen)
    {
        goals.shortOpen = false;
        return ShortChange::End;
    }
    return ShortChange::None;
}

// A goal with this key may start: the book holds no stall of it now
inline bool MayStart(BotGoals const& goals, std::uint64_t key, std::uint64_t gameMs, std::uint8_t level)
{
    return !FailureBook::RefusedBy(goals.failures, {FailureBook::SubjectKind::Goal, key},
                                   {level, FailureBook::Question::Work, false, {}}, gameMs);
}

// Questing-3 QT30 (QT.12, QT.19): the bot saw a node empty at nowMs (the executor's look at the node's point found no
// target it may take, QuestFieldExec::SeesEmpty). The memory keeps the time and nothing else: it only ages, so the
// route prices the node by what has respawned since (RememberedNodes), and it keeps the bot from nothing. A node seen
// empty again counts from the newer look; of more than MAX_EMPTIED nodes the oldest goes. No change of the log lifts
// it: the place is as empty for any log
inline void NoteEmpty(BotGoals& goals, std::uint32_t node, std::uint32_t nowMs)
{
    if (!node)
        return;
    std::erase_if(goals.emptied, [node](EmptySeen const& seen) { return seen.node == node; });
    if (goals.emptied.size() >= MAX_EMPTIED)
        goals.emptied.erase(goals.emptied.begin());
    goals.emptied.push_back({node, nowMs});
}

// Planner PN34 (PN.50): a look that sees its node empty sees the ground around it too: the order's other need nodes in
// sight (nearest first) are seen empty at the same moment, so the held node is not priced older than its neighbours.
// Of more than the cap the farthest are left out; the held node goes in last, so it is the newest
inline void NoteSeenEmpty(BotGoals& goals, std::uint32_t held, std::span<std::uint32_t const> inSight,
                          std::uint32_t nowMs)
{
    std::vector<std::uint32_t> others;
    for (std::uint32_t const node : inSight)
        if (node != held && others.size() + 1 < MAX_EMPTIED)
            others.push_back(node);
    for (auto node = others.rbegin(); node != others.rend(); ++node)
        NoteEmpty(goals, *node, nowMs);
    NoteEmpty(goals, held, nowMs);
}

inline DangerNode DangerOf(FailureBook::Entry const& entry)
{
    return {static_cast<std::uint32_t>(entry.subject.id), entry.fight.strength, entry.fight.level};
}

// The judged dangers and the quests' creatures whose entries ended wait for their rows
inline void NoteEnded(BotGoals& goals, std::uint8_t level, std::uint64_t gameMs)
{
    for (FailureBook::Ended& ended : FailureBook::TakeEnded(goals.failures, level, gameMs))
        goals.cleared.push_back(std::move(ended));
}

// The one write to the book: the rows it owes are kept (cleared), that of an entry pushed out of it too (WS.83)
inline FailureBook::Added NoteFailure(BotGoals& goals, FailureBook::Failure const& failure, std::uint64_t gameMs)
{
    NoteEnded(goals, failure.level, gameMs);
    FailureBook::Added const added = FailureBook::Add(goals.failures, failure, gameMs);
    if (added.evicted && FailureBook::TellsEnd(added.evicted->cause))
        goals.cleared.push_back({*added.evicted, "evicted"});
    return added;
}

// A goal's key stalls. True: it did not yet, a new stall, which gets its GoalStalled row
inline bool StallGoal(BotGoals& goals, std::uint64_t key, std::uint64_t gameMs, std::uint8_t level)
{
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Goal, key};
    failure.cause = FailureBook::Cause::GoalStalled;
    failure.level = level;
    FailureBook::Added const added = NoteFailure(goals, failure, gameMs);
    return added.written && !added.renewed;
}

// A quest failed; `endsMs`: the respawn it waits for
inline FailureBook::Added NoteQuestFailure(BotGoals& goals, std::uint32_t quest, FailureBook::Cause cause,
                                           std::uint8_t level, std::uint64_t gameMs,
                                           std::optional<std::uint64_t> endsMs = std::nullopt)
{
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Quest, quest};
    failure.cause = cause;
    failure.level = level;
    failure.endsMs = endsMs;
    return NoteFailure(goals, failure, gameMs);
}

// Questing classic QC8 (QC.4): the ends that say the targets an order passed over were shut: danger by a way given up
// at a creature (`wayBlocked`), and a dry one, which found no other target. A flight's danger says nothing of them
constexpr bool EndsShut(QuestOrderEnd end, bool wayBlocked)
{
    return end == QuestOrderEnd::Dry || (end == QuestOrderEnd::Danger && wayBlocked);
}

// These quests want company now. Returns those that did not yet
inline std::vector<std::uint32_t> NoteWantsCompany(BotGoals& goals, std::span<std::uint32_t const> quests,
                                                   std::uint8_t level, std::uint64_t gameMs)
{
    std::vector<std::uint32_t> marked;
    for (std::uint32_t const quest : quests)
        if (FailureBook::Added const added =
                NoteQuestFailure(goals, quest, FailureBook::Cause::WantsCompany, level, gameMs);
            added.written && !added.renewed)
            marked.push_back(quest);
    return marked;
}

// The quests an order is about, each once
inline std::vector<std::uint32_t> QuestsOf(QuestOrder const& order)
{
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& need : order.expected)
        if (std::find(quests.begin(), quests.end(), need.quest) == quests.end())
            quests.push_back(need.quest);
    return quests;
}

// When an order failed, and for whom: the log and the planner's clock, game time and level for the book
struct FailedAt
{
    std::uint64_t log{0};
    std::uint32_t nowMs{0};
    std::uint64_t gameMs{0};
    std::uint8_t level{0};
    std::optional<std::uint64_t> endsMs{};  // FailureBook::Failure::endsMs
    // Planner-8 PQ14b (PQ.10): the walk was given up at a creature: endsMs is the end of travel's entry for that way
    bool wayBlocked{false};
};

// A status's or a trip's end word that says its walk was given up at a creature (planner-8 PQ14b): way_blocked, a
// trip's source or a refusal with it
constexpr bool SaysWayBlocked(char const* word) { return word && std::string_view(word).ends_with(WAY_BLOCKED_WORD); }

// Planner-8 PQ14: a status's walk was given up where every way out is refused (`shutIn`): the spot failed, neither the
// goal nor the errand
constexpr bool SpotFailed(StatusEnd::Outcome outcome, char const* note, bool shutIn)
{
    return shutIn && (outcome == StatusEnd::Outcome::Abandoned ||
                      (outcome == StatusEnd::Outcome::Danger && SaysWayBlocked(note)));
}

// Groups-guilds WS16d-1 (WS.40): awareness left a fight while `order` worked its node; its lowest fight left is `left`
// (QuestOrderRun::left), written at the judgement (WS16d-3, Planner::NoteDangerJudged). True: written
inline bool NoteDanger(BotGoals& goals, QuestOrder const& order, DangerNode const& left, FailedAt const& at)
{
    if (!left.strength)
        return false;
    FailureBook::Failure failure;
    failure.subject = {FailureBook::SubjectKind::Node, left.node};
    failure.cause = FailureBook::Cause::Danger;
    failure.quests = QuestsOf(order);
    failure.level = at.level;
    failure.fight = {left.strength, left.level};
    failure.writtenMs = at.nowMs;
    return NoteFailure(goals, failure, at.gameMs).written;
}

// A credit at the node, `taken` the strongest fight the bot began there alone: a success (CN.25), so the node's
// entries go; a judged danger only by a fight as strong at its level (WS.40). The marks that close the node end too
// (FailureBook::CreditAt; `holds(creature)`: the node holds it, none: unknown). True: that danger held and is gone
inline bool NoteNodeSuccess(BotGoals& goals, std::uint32_t node, DangerNode const& taken, std::uint8_t level,
                            std::uint64_t gameMs, std::function<bool(std::uint32_t)> const& holds = {})
{
    NoteEnded(goals, level, gameMs);
    FailureBook::CreditAt(
        goals.failures, node, [&holds](std::uint32_t creature) { return holds && holds(creature); }, gameMs);
    FailureBook::Entry const* const judged = FailureBook::JudgedAt(goals.failures, node, level, gameMs);
    std::optional<FailureBook::Entry> const before = judged ? std::optional(*judged) : std::nullopt;
    FailureBook::Success(goals.failures, {FailureBook::SubjectKind::Node, node}, FailureBook::Question::Work,
                         {taken.strength, taken.level});
    if (!before || FailureBook::JudgedAt(goals.failures, node, level, gameMs))
        return false;
    goals.cleared.push_back({*before, "held"});
    return true;
}

// What a creature did to an order: it got its mark, or the order's node joined the mark that held
struct Marked
{
    std::uint32_t creature{0};
    bool joined{false};

    bool operator==(Marked const& other) const = default;
};

// Awareness-7 AZ13, awareness-8 BA12 (BA.3): the creature's mark, which closes the nodes that led to it and those that
// hold the creature. `quests`: of the order that wrote it, for its rows. True: written
inline bool NoteCreatureThere(BotGoals& goals, FailureBook::ToMark const& mark, std::span<std::uint32_t const> quests,
                              FailedAt const& at)
{
    FailureBook::Failure failure;
    failure.subject = FailureBook::CreatureSubject(mark.creature);
    failure.cause = FailureBook::Cause::CreatureThere;
    failure.quests.assign(quests.begin(), quests.end());
    failure.nodes = mark.nodes;
    failure.level = at.level;
    failure.writtenMs = at.nowMs;
    return NoteFailure(goals, failure, at.gameMs).written;
}

// The creature killed the bot while an order with field work of these quests at `node` ran (FailureBook::CountDeath);
// while its mark holds, the node joins it at once. No quest: it counts for nothing
inline std::vector<Marked> NoteKilledBy(BotGoals& goals, std::span<std::uint32_t const> quests, std::uint32_t node,
                                        std::uint32_t creature, FailedAt const& at)
{
    if (quests.empty())
        return {};
    if (FailureBook::Entry* const mark = FailureBook::MarkOf(goals.failures, creature, at.level, at.gameMs))
        return FailureBook::JoinMark(*mark, node) ? std::vector<Marked>{{creature, true}} : std::vector<Marked>{};
    std::optional<FailureBook::ToMark> const mark = FailureBook::CountDeath(goals.failures, creature, node);
    return mark && NoteCreatureThere(goals, *mark, quests, at) ? std::vector<Marked>{{creature, false}}
                                                               : std::vector<Marked>{};
}

// An order with field work of these quests at `node` ended because `creatures` shut its ways (QuestOrderRun::shutBy),
// or otherwise (none), which ends the rows of refused orders (FailureBook::CountEnd). A creature whose mark holds
// counts nothing: the node joins the mark at once. No quest (a hand-in, a service trip): it counts for nothing
inline std::vector<Marked> NoteShutBy(BotGoals& goals, std::span<std::uint32_t const> quests, std::uint32_t node,
                                      std::span<std::uint32_t const> creatures, FailedAt const& at)
{
    std::vector<Marked> marked;
    if (quests.empty())
        return marked;
    std::vector<std::uint32_t> counted;
    for (std::uint32_t const creature : creatures)
        if (FailureBook::Entry* const mark = FailureBook::MarkOf(goals.failures, creature, at.level, at.gameMs))
        {
            if (FailureBook::JoinMark(*mark, node))
                marked.push_back({creature, true});
        }
        else
            counted.push_back(creature);
    for (FailureBook::ToMark const& mark : FailureBook::CountEnd(goals.failures, counted, node))
        if (NoteCreatureThere(goals, mark, quests, at))
            marked.push_back({mark.creature, false});
    return marked;
}

// What an order's end says of the creatures around it
enum class CreatureSays : std::uint8_t
{
    Nothing,   // it was taken away, or danger ended it and no creature is known: the rows stand as they are
    OtherEnd,  // it ended by its own work, its clocks or its walk: the rows are over
    ShutBy     // creatures shut its ways
};

// `wayBlocked`: a danger end whose walk was given up at a creature; `known`: of which a creature is known
constexpr CreatureSays CreatureSaysOf(QuestOrderEnd end, bool wayBlocked, bool known)
{
    switch (end)
    {
        case QuestOrderEnd::Danger:
            return wayBlocked && known ? CreatureSays::ShutBy : CreatureSays::Nothing;
        case QuestOrderEnd::Done:
        case QuestOrderEnd::Dry:
        case QuestOrderEnd::Time:
        case QuestOrderEnd::Stall:
            return CreatureSays::OtherEnd;
        default:
            return CreatureSays::Nothing;
    }
}

// The same for a status end that is not the order's own (FailsOrder)
constexpr CreatureSays CreatureSaysOf(StatusEnd::Outcome outcome, bool wayBlocked, bool known)
{
    return CreatureSaysOf(outcome == StatusEnd::Outcome::Danger ? QuestOrderEnd::Danger : QuestOrderEnd::Time,
                          wayBlocked, known);
}

// The nodes the book keeps the bot from now (Situation::remembered, AdvanceRoute), by the cause table's answers: shut
// for a hand-in, dry for field work alone (a creature's mark with the nodes it names), `lone` for a lone bot's field
// work alone. A judged danger goes to `danger`,
// where the route weighs it against the side (NodeRoute::Unheld). With them the nodes seen empty and the seconds since
// (QT30)
inline NodeMemory RememberedNodes(BotGoals const& goals, std::uint8_t level, std::uint64_t gameMs, std::uint32_t nowMs)
{
    namespace FB = FailureBook;
    constexpr float MS_PER_SECOND = 1000.0f;
    NodeMemory memory;
    for (FB::Entry const& entry : goals.failures.entries)
    {
        if (FB::PhaseOf(entry, level, gameMs) != FB::Phase::Live)
            continue;
        if (entry.cause == FB::Cause::OrderInPlace)
            memory.places.push_back(entry.subject.id);
        if (entry.cause == FB::Cause::CreatureThere)
        {
            memory.creatures.push_back(FB::CreatureOf(entry.subject));
            memory.dry.insert(memory.dry.end(), entry.nodes.begin(), entry.nodes.end());
        }
        if (entry.subject.kind != FB::SubjectKind::Node)
            continue;
        if (entry.cause == FB::Cause::Danger)
        {
            memory.danger.push_back(DangerOf(entry));
            continue;
        }
        std::uint32_t const node = static_cast<std::uint32_t>(entry.subject.id);
        if (FB::Refuses(entry, {level, FB::Question::HandIn, false, {}}, gameMs))
            memory.shut.push_back(node);
        else if (FB::Refuses(entry, {level, FB::Question::Work, true, {}}, gameMs))
            memory.dry.push_back(node);
        else
            memory.lone.push_back(node);
    }
    for (EmptySeen const& seen : goals.emptied)
        memory.emptied.push_back({seen.node, static_cast<float>(nowMs - seen.sinceMs) / MS_PER_SECOND});
    auto const byNode = [](auto const& a, auto const& b) { return a.node < b.node; };
    std::sort(memory.danger.begin(), memory.danger.end(), byNode);
    std::sort(memory.emptied.begin(), memory.emptied.end(), byNode);
    for (std::vector<std::uint32_t>* nodes : {&memory.dry, &memory.shut, &memory.lone})
        std::sort(nodes->begin(), nodes->end());
    memory.dry.erase(std::unique(memory.dry.begin(), memory.dry.end()), memory.dry.end());
    std::sort(memory.places.begin(), memory.places.end());
    std::sort(memory.creatures.begin(), memory.creatures.end());
    return memory;
}

// Questing-3 QT37: what the service knows of the running order when it asks a plan: whether its executor runs it,
// has arrived at its aim (QuestOrderRun::arrivedAt; an order that walks on to its next NPC aims anew and has not,
// QuestFieldExec::NewAim) and is working there (QuestFieldExec::Working)
struct OrderWalk
{
    bool runs{false};
    bool arrived{false};
    bool working{false};
};

// Questing-3 QT37 (QT.25: a bot under way keeps its mind): the stop the bot is walking to (Situation::underWay), which
// the route's tie puts after work at hand (NodeRoute::TieKey): the running order's word and node while its executor
// runs it, has not arrived and is not working. None without a running order, while an interlude holds the bot (no
// executor runs the order), at the place or working there. A kept order still ends: a stop the bot's memory closed is
// offered by no route (RememberedNodes), so it holds no key, and the walk's own bound ends an order that never arrives
inline UnderWay UnderWayOf(BotGoals const& goals, OrderWalk const& walk)
{
    if (!goals.route.running || !walk.runs || walk.arrived || walk.working)
        return {};
    return {goals.route.running->word, goals.route.running->node};
}

// Questing-4 QU23b (QU.37): the node of the bot's running field order, which the world thread's crowding pass counts
// (CrowdingSnapshot::fieldBots) and the bot's own route leaves out of its crowd (GoalRoute::CrowdOf); 0: none. The
// order counts from its start, the walk to the node included: the bot is ordered there
inline std::uint32_t FieldOrderNode(BotGoals const& goals)
{
    if (!goals.route.running || goals.route.running->word != QuestOrderWord::Field)
        return 0;
    return goals.route.running->node;
}

// What an order's own end says of its place (questing WQ18b part 3, which revises WQ.43 point 6 narrowly; questing-3
// QT25): dry, the place gave nothing; danger (questing-2 QS16a), its targets were all ones awareness leaves, so the
// same order would only return; unreached, `time` before the arrival (the walk's bound passed). A stay that passed at
// the place, a done, a replaced, a no_ender and a bags end are no failure. A danger end whose walk was given up at a
// creature (`wayBlocked`, planner-8 PQ14b) says nothing of the place: it was not reached
constexpr OrderFail FailOfEnd(QuestOrderEnd end, bool reached, bool wayBlocked = false)
{
    if (end == QuestOrderEnd::Dry)
        return OrderFail::Dry;
    if (end == QuestOrderEnd::Danger)
        return wayBlocked ? OrderFail::Unreached : OrderFail::Danger;
    if (end == QuestOrderEnd::Stall)  // questing-4 QU35: the stall net
        return reached ? OrderFail::Dry : OrderFail::Unreached;
    return end == QuestOrderEnd::Time && !reached ? OrderFail::Unreached : OrderFail::None;
}

// The same for a status end that is not the order's own: a judged failure of the order's walk or work (stuck,
// abandoned by the walk's word, timed out by a walk or by the order's backstop, after the arrival too) is a place not
// reached, and one given up for danger (AW38b: a risen bot left it) is danger. Any other end took the bot over (an
// interlude, a switch, a hold, sickness), and the order is given again (NextOrder). `wayBlocked`: as FailOfEnd
constexpr OrderFail FailOfOutcome(StatusEnd::Outcome outcome, bool wayBlocked = false)
{
    if (outcome == StatusEnd::Outcome::Danger)
        return wayBlocked ? OrderFail::Unreached : OrderFail::Danger;
    bool const unreached = outcome == StatusEnd::Outcome::Stuck || outcome == StatusEnd::Outcome::Abandoned ||
                           outcome == StatusEnd::Outcome::TimedOut;
    return unreached ? OrderFail::Unreached : OrderFail::None;
}

constexpr bool FailsOrder(StatusEnd::Outcome outcome) { return FailOfOutcome(outcome) != OrderFail::None; }

// Planner-7 PX1 (PX.5): the vendor a failed waiting share of the group's service stop reports (0: none). Its order has
// no node, so the group takes the place by that id, as for a member with errands there (EndService). A stay that passed
// at the place is no failure (FailOfEnd)
inline std::uint32_t WaitingShareFailed(QuestOrder const& order, OrderFail cause)
{
    bool const waits = order.stop == QuestStopKind::Service && !order.services;
    return waits && cause != OrderFail::None ? order.serviceEntry : 0;
}

// A failed order's node goes to the book with its cause, and nothing around it (QT.11). A danger here is one nobody
// judged; a judged one was written at the judgement (NoteDanger). An order without a node is known by its place
// (PlaceSubject), whatever ended it. True: a new memory, which gets its one GoalStalled row (a quest goal's order, with
// the outcome and the word of what ended it: timeout/dry, timeout/time, abandoned/no_walk; its node as the amount)
inline bool RememberOrder(BotGoals& goals, QuestOrder const& order, OrderFail cause, StatusEnd::Outcome outcome,
                          char const* note, FailedAt const& at)
{
    FailureBook::Failure failure;
    failure.subject =
        order.node ? FailureBook::Subject{FailureBook::SubjectKind::Node, order.node} : PlaceSubject(order);
    failure.cause = !order.node                  ? FailureBook::Cause::OrderInPlace
                    : cause == OrderFail::Dry    ? FailureBook::Cause::Dry
                    : cause == OrderFail::Danger ? FailureBook::Cause::Danger
                                                 : FailureBook::Cause::NotReached;
    failure.quests = QuestsOf(order);
    failure.level = at.level;
    failure.endsMs = at.endsMs;
    failure.given = at.wayBlocked;
    failure.writtenMs = at.nowMs;
    FailureBook::Added const added = NoteFailure(goals, failure, at.gameMs);
    if (!added.written || added.renewed)
        return false;
    goals.stallRow = StallRow{Goals::GoalKind::Quest, true, outcome, note, false, order.node};
    return true;
}

// The running order ended, by the executor's word for its end; `reached`: the bot had arrived at its place. An end
// that says the order failed (FailOfEnd) remembers its node or place; no other end blocks anything, and the route
// itself stalls only by its orders' ends in place (EndInPlace; not by EndRun or StartActive). `remember` false: the
// node is left alone (planner-3 PV3, RemembersNode). True: a new memory
inline bool EndOrder(BotGoals& goals, QuestOrderEnd end, FailedAt const& at, bool reached = true, bool remember = true)
{
    std::optional<QuestOrder> const order = std::exchange(goals.route.running, std::nullopt);
    if (order)
        TellOrder(goals, OrderEvent::Ended);
    if (end == QuestOrderEnd::Replaced)
        ForgetFarStop(goals.route);
    OrderFail const cause = FailOfEnd(end, reached, at.wayBlocked);
    if (!order || cause == OrderFail::None || !remember)
        return false;
    return RememberOrder(goals, *order, cause, StatusEnd::Outcome::TimedOut,
                         at.wayBlocked ? WAY_BLOCKED_WORD : QuestOrderEndName(end), at);
}

// The running order's status ended by a failure that is not the order's own end (FailOfOutcome; `note`: a literal,
// null: the outcome's word): the order is over, not given again, and its node is remembered unless `remember` is
// false (planner-3 PV3, RemembersNode). True: a new memory
inline bool FailOrder(BotGoals& goals, StatusEnd::Outcome outcome, char const* note, FailedAt const& at,
                      bool remember = true)
{
    std::optional<QuestOrder> const order = std::exchange(goals.route.running, std::nullopt);
    if (order)
        TellOrder(goals, OrderEvent::Ended);
    OrderFail const cause = FailOfOutcome(outcome, at.wayBlocked);
    if (!order || cause == OrderFail::None || !remember)
        return false;
    return RememberOrder(goals, *order, cause, outcome, note ? note : StatusEnd::Word(outcome), at);
}

// The route goal's next order (questing WQ18a): the held route's next that the memory does not keep the bot from
// (Remembered) and one of whose expected needs is still open (`open`, read from the bot's log on its map thread). An
// order with nothing open is never started, so a way, which expects nothing, is no route's order until a batch plans
// one. CN.74: a plan that does not fit the goal (PlanFits) gives none. None left: done; the goal ends and the held plan
// starts nothing more (planUsed), so the idle step asks for a new one
inline RouteNext AdvanceRoute(BotGoals& goals, std::function<bool(QuestOrderNeed const&)> const& open,
                              NodeMemory const& memory)
{
    RouteGoal& goal = goals.route;
    DropOrder(goals);
    if (goals.plan && PlanFits(goals))
    {
        std::vector<QuestOrder> const& orders = goals.plan->route.orders;
        while (goal.next < orders.size())
        {
            QuestOrder const& order = orders[goal.next++];
            if (goal.next == goal.heldAt)  // questing-4 QU34: the kept order ran there already
                continue;
            if (!GivesOrder(order, open, memory))
                continue;
            goal.running = order;
            goal.stopNumber = goals.stopNumber;
            TellOrder(goals, OrderEvent::Given);
            return {RouteStep::Order, &order};
        }
    }
    goals.planUsed = true;
    return {};
}

// Whether an order is the route's running one: another order (a test's `route field` elsewhere) is not the route's
inline bool IsRouteOrder(BotGoals const& goals, QuestOrder const& order)
{
    return goals.route.running && SameOrder(*goals.route.running, order);
}

inline void NoteServiceErrand(BotGoals& goals, QuestOrder const& order, FailedAt const& at);

// The executor ended an order by its own end (Planner::OnOrderEnd, questing WQ18b). Only the route's running order
// ends by it (IsRouteOrder). True: a new memory (EndOrder)
inline bool EndRouteOrder(BotGoals& goals, QuestOrder const& ended, QuestOrderEnd end, FailedAt const& at,
                          bool reached = true, bool remember = true)
{
    if (!IsRouteOrder(goals, ended))
        return false;
    // Planner PN7: a replaced walk's end is no stop; a switch that waits waits for the next order's end
    if (end != QuestOrderEnd::Replaced)
        goals.orderEnded = goals.orderEnded || std::exchange(goals.routeDues.switchWaits, false);
    goals.checkpoint = goals.checkpoint || end == QuestOrderEnd::Done;    // questing-4 QU35: the activity's checkpoint
    goals.strengthDue = goals.strengthDue || end == QuestOrderEnd::Done;  // strength SG7: its choice is due
    goals.sessionDue = goals.sessionDue || end == QuestOrderEnd::Done;    // WPC29: the session's choice is due
    if (end == QuestOrderEnd::Done)  // questing-4 QU37c: a quest order between two variations
    {
        ++goals.ordersDone;
        goals.variationTaken = false;
    }
    goals.ownEnd = end;  // planner PN24: the status end that follows reads it (AsksAtStatusEnd)
    goals.ownEndReached = reached;
    // The member's share of a shop stop with errands of its own ends done or arrived alone (Planner::EndService)
    if (ended.stop == QuestStopKind::Service && ended.services &&
        (end == QuestOrderEnd::Done || end == QuestOrderEnd::Arrived))
        NoteServiceErrand(goals, ended, at);
    if (end == QuestOrderEnd::Done && reached && !ended.node)  // CN.25: a success of its kind
        FailureBook::Success(goals.failures, PlaceSubject(ended));
    else if (end == QuestOrderEnd::Done && reached && ended.word != QuestOrderWord::Field)
        FailureBook::Success(goals.failures, {FailureBook::SubjectKind::Node, ended.node},
                             FailureBook::Question::HandIn);
    return EndOrder(goals, end, at, reached, remember);
}

// An order's status ended by a failure that is not its own end (Planner::OnOrderFailed, FailsOrder): the route's
// running order only, as EndRouteOrder. True: a new memory (FailOrder)
inline bool FailRouteOrder(BotGoals& goals, QuestOrder const& ended, StatusEnd::Outcome outcome, char const* note,
                           FailedAt const& at, bool remember = true)
{
    if (!IsRouteOrder(goals, ended))
        return false;
    goals.orderEnded = goals.orderEnded || std::exchange(goals.routeDues.switchWaits, false);
    return FailOrder(goals, outcome, note, at, remember);
}

// Questing-4 QU35 (review note 1): the route's running order ended by a take-over (an interlude, a switch, a hold: no
// failure, FailsOrder) where the bot stood then; NextOrder reads the place when the bot comes back
inline void NoteOrderLeft(BotGoals& goals, QuestOrder const& ended, StatusEnd::Outcome outcome, BotSpot const& at)
{
    if (FailsOrder(outcome) || !IsRouteOrder(goals, ended))
        return;
    goals.route.left = at;
    if (ended.stop != QuestStopKind::Service)
        goals.facts = {};  // BeginServiceFacts
    TellOrder(goals, OrderEvent::TakenAway);
}

// Planner-9 PR3: a member's service trip starts. One given again after a take-over keeps what it, or the errand that
// took it over, got: the need is served, and the second visit finds nothing left to do
inline void BeginServiceFacts(BotGoals& goals)
{
    if (!goals.route.left)
        goals.facts = {};
}

// A route order started where the bot stands (StartRoute), at this log: the first of a count sets where it began;
// every one sets where the running order began (planner-3 PV3, SpotEndOf)
inline void NoteRouteStart(BotGoals& goals, BotSpot const& at, std::uint64_t log)
{
    goals.spotEnds.begun = at;
    if (goals.inPlace.count == 0)
        goals.inPlace = {at, log, 0, true};
}

// The route's running order ended by an end that may count (planner-3 PV3: CountsInPlace, no refused start and no
// danger end; after EndRouteOrder or FailRouteOrder and their memory's row), the bot at `at` with this log. Another
// map, more than IN_PLACE_YD from where the first counted order began or another log counts anew. An order
// the book holds now (`memory`, Remembered) is not given again, so its end is not counted (CN.69); a dry node is held
// only until its first respawn, never longer, so an order at one counts. The IN_PLACE_ENDS-th end in place
// ends the route's run, so the idle step ends its goal (no order more), and stalls the route's key as EndRun stalls a
// goal's (WQ6b). True: a new stall, with its GoalStalled row (abandoned/in_place)
inline bool EndInPlace(BotGoals& goals, QuestOrder const& ended, NodeMemory const& memory, BotSpot const& at,
                       std::uint64_t log, std::uint64_t gameMs, std::uint8_t level)
{
    InPlaceEnds& ends = goals.inPlace;
    float const dx = at.x - ends.anchor.x;
    float const dy = at.y - ends.anchor.y;
    bool const inPlace = ends.anchored && at.mapId == ends.anchor.mapId && log == ends.log &&
                         dx * dx + dy * dy <= IN_PLACE_YD * IN_PLACE_YD;
    if (!inPlace || !goals.run.running || !IsRouteKey(goals.run.key))
    {
        ends = {};
        return false;
    }
    if (Remembered(memory, ended, false) || ++ends.count < IN_PLACE_ENDS)
        return false;
    ends = {};
    goals.run.running = false;
    if (!StallGoal(goals, goals.run.key, gameMs, level))
        return false;
    goals.stallRow = StallRow{Goals::GoalKind::Quest, true, StatusEnd::Outcome::Abandoned, IN_PLACE_WORD};
    return true;
}

// Planner-3 PV3 (PV.1): what a route order's end at the bot's spot does besides its node. Only the end of an order
// that ran may count in place (EndInPlace); a refused start and a danger end have their own answer, and none of them
// blocks the route's key: the bot gives that place up and takes its next quest, or waits for the refusal to lapse
enum class SpotEnd : std::uint8_t
{
    Counted,    // the end of an order that ran: its node by its cause; ends in place count (EndInPlace)
    Refused,    // its start was refused where it began, or every way out of where it ended is refused (planner-8
                // PQ14): a live entry of the failed attempts. No node and no count;
                // the run ends with its key free (EndRunHere), and the route starts once the refusal lapsed
    Danger,     // awareness gave the order up (its targets, or a way it judged too dangerous): its node, no count
    SameDanger  // a danger end within IN_PLACE_YD of the last one at this log: the same danger. Its node as a first
                // one's (CN.26: the place, not the quest), and the run ends with its key free, so a new plan decides
};

// Within IN_PLACE_YD of `from`, on its map
inline bool NearSpot(BotSpot const& from, BotSpot const& at)
{
    float const dx = at.x - from.x;
    float const dy = at.y - from.y;
    return at.mapId == from.mapId && dx * dx + dy * dy <= IN_PLACE_YD * IN_PLACE_YD;
}

// CN.65: an order at `node` (0: none) that ends now ends at the camp of the last danger end. The camp is the order's
// node, wherever in it the bot broke off, since its creatures move; an order without one has only the spot. Read before
// SpotEndOf, which makes this end the last one
inline bool SameCamp(SpotEnds const& ends, std::uint32_t node, BotSpot const& at, std::uint64_t log,
                     std::uint64_t nowMs)
{
    if (!ends.danger || ends.dangerLog != log || !QuestAside::Fresh(ends.dangerMs, nowMs))
        return false;
    return node ? node == ends.dangerNode : NearSpot(*ends.danger, at);
}

// The route's running order at `node` (0: none) ended with this cause (FailOfEnd, FailOfOutcome), the bot at `at` with
// this log; `refusedHere`: a live entry of the failed attempts refuses a start where the bot stands; `shutIn`: that
// entry is a spot shut in (planner-8 PQ14), which fails no place, wherever the order began. A danger end is the next
// one's reference
inline SpotEnd SpotEndOf(BotGoals& goals, OrderFail cause, bool refusedHere, std::uint32_t node, BotSpot const& at,
                         std::uint64_t log, std::uint64_t nowMs, bool shutIn = false)
{
    SpotEnds& ends = goals.spotEnds;
    if (cause == OrderFail::Danger)
    {
        bool const same = ends.danger && ends.dangerLog == log && QuestAside::Fresh(ends.dangerMs, nowMs) &&
                          NearSpot(*ends.danger, at);
        ends.danger = at;
        ends.dangerLog = log;
        ends.dangerNode = node;
        ends.dangerMs = nowMs;
        return same ? SpotEnd::SameDanger : SpotEnd::Danger;
    }
    bool const begunHere = refusedHere && ends.begun && NearSpot(*ends.begun, at);
    return cause == OrderFail::Unreached && (shutIn || begunHere) ? SpotEnd::Refused : SpotEnd::Counted;
}

constexpr bool CountsInPlace(SpotEnd end) { return end == SpotEnd::Counted; }

// Whether the end remembers its order's node (EndRouteOrder, FailRouteOrder): a counted end and a danger end, the
// first at its spot or the same danger again (planner-5 PY17b), so no other quest there is the best next stop.
// Groups-guilds WS20e (WS.83): `judged`, awareness left a fight at the order's place
// (QuestOrderRun::judged): a danger end leaves the node to the danger memory, whose entry keeps a side too weak away;
// a fight the bot holds unhurt wrote none and shuts nothing. Only a danger end with no judgement shuts the node
constexpr bool RemembersNode(SpotEnd end, bool judged)
{
    if (judged && (end == SpotEnd::Danger || end == SpotEnd::SameDanger))
        return false;
    return end == SpotEnd::Counted || end == SpotEnd::Danger || end == SpotEnd::SameDanger;
}

constexpr bool EndsRunHere(SpotEnd end) { return end == SpotEnd::Refused || end == SpotEnd::SameDanger; }

// CN24h (CN.65): a hurt bot whose order ends by danger at the last danger's camp (SameCamp) heals to full health before
// it goes back; the camp and the quest stay open and the book gets no entry
constexpr bool HealsFirst(OrderFail cause, bool sameCamp, float healthPct)
{
    return cause == OrderFail::Danger && sameCamp && healthPct < Upkeep::REST_FULL_PERCENT;
}

// A Refused or SameDanger end (EndsRunHere): the route's run ends with its key free, so the idle step ends its goal
// and a plan decides what comes next (the planner asks one); the count of ends in place starts anew
inline void EndRunHere(BotGoals& goals)
{
    goals.inPlace = {};
    if (goals.run.running && IsRouteKey(goals.run.key))
        goals.run.running = false;
}

// An interlude ended and the route goal it interrupted goes on: its executor did not end the order it ran, so the
// route gives that order again (unless a newer route replaced it meanwhile, or waited behind it: RefreshRoute). An
// order the route gives again is given up here and comes back as its next one (AdvanceRoute)
inline void ResumeRoute(BotGoals& goals)
{
    RouteGoal& goal = goals.route;
    // Questing-3 QT5a: the arrival's order lies in no held route and is given again itself
    if (goal.state.AwaitsPlan())
    {
        goal.why = QuestOrderWhy::None;
        return;
    }
    if (goal.state.LeavesNow())
    {
        ForgetFarStop(goal);
        goal.running.reset();
        TellOrder(goals, OrderEvent::ComeBack);
    }
    else if (goal.running)
    {
        if (goal.next == 0)  // questing-4 QU34: the kept order lies before the held route
            return;
        --goal.next;
        DropOrder(goals);
    }
    goal.why = QuestOrderWhy::None;
}

// The route goal's executor starts (questing WQ18b): a new goal, the continuation after its order's end, the goal
// resumed after an interlude. An order its executor did not end (the bot was taken from it: an interlude, a status
// ended from outside) is given again (ResumeRoute), unless a newer route replaced it; then the route's next order
// (AdvanceRoute). CN.73: `moved` (MovedFrom), the bot is back elsewhere than it left the order: an order from before
// the held route (next 0) is given up for that route's first. A route that gives none leaves the bot its order. An
// order of the held route itself is that route's first one left: those before it lie behind the bot, and an ended one
// (its time passed, a service stop made) is not given again. An arrival's order goes on either way: no held route has
// another for the new area
inline RouteNext NextOrder(BotGoals& goals, std::function<bool(QuestOrderNeed const&)> const& open,
                           NodeMemory const& memory, bool moved = false)
{
    if (goals.route.state.AwaitsPlan())  // questing-3 QT5a: the arrival's order, else nothing until the asked plan
    {
        // Groups-guilds WS20e (WS.83): nor is the arrival's order given again at a danger entry's node (as below)
        if (goals.route.running && !goals.route.running->party && HasDanger(memory, goals.route.running->node))
            DropOrder(goals);
        if (goals.route.running)
        {
            TellOrder(goals, OrderEvent::ComeBack);
            return {RouteStep::Order, &*goals.route.running};
        }
        goals.planUsed = true;
        return {};
    }
    if (goals.route.running && moved && !goals.route.next && !goals.route.state.LeavesNow())
    {
        RouteGoal kept = goals.route;
        bool const planUsed = goals.planUsed;
        goals.route.heldAt = 0;
        goals.route.why = QuestOrderWhy::None;
        if (RouteNext const next = AdvanceRoute(goals, open, memory); next.step == RouteStep::Order)
            return next;
        goals.route = std::move(kept);
        goals.planUsed = planUsed;
    }
    if (goals.route.running)
    {
        ResumeRoute(goals);
        // Groups-guilds WS16d-3 (WS.40): a kept order at a node where the bot's danger memory holds an entry, not
        // marked for the party, is not given again: the interlude ended its stay where it left a fight, as the order's
        // danger end would, and the held route's next order follows (a route lists the node only for a side that holds)
        if (goals.route.running && !goals.route.running->party && HasDanger(memory, goals.route.running->node))
            DropOrder(goals);
        if (goals.route.running)  // questing-4 QU34: a kept order an interlude took the bot from
        {
            TellOrder(goals, OrderEvent::ComeBack);
            return {RouteStep::Order, &*goals.route.running};
        }
    }
    return AdvanceRoute(goals, open, memory);
}

// Questing-3 QT5a: the route goal ran its far arrival's order, which ended before the plan the arrival asked for was
// taken: the goal waits for that plan while one is coming (the service's idle step) instead of ending, so the plan's
// switch weighs a move against the new zone's own route by the bot's margin
inline bool AwaitsPlan(BotGoals const& goals) { return goals.route.state.AwaitsPlan() && !goals.route.running; }

// CN.72: whether the route goal's next start waits for the plan that is being made (`jobComing`: a job out or due): the
// next order, or the order given again after an interlude. At most PLAN_WAIT_MS from the first wait on; then the held
// plan's order starts. A bot's own far trip waits for no plan (none changes it), and a goal that arrived without an
// order has a wait of its own (AwaitsPlan). CN.74: a goal whose held plan does not fit (PlanFits) has nothing to start
// from it and waits as long as a plan is coming
inline bool WaitsForPlan(BotGoals& goals, bool jobComing, std::uint32_t nowMs)
{
    Active const& goal = goals.slot.Query();
    if (!jobComing || !goals.run.running || !RunsRoute(goal) || IsFarRoute(goal) || AwaitsPlan(goals))
        return false;
    if (!goals.idleSinceMs)
        goals.idleSinceMs = std::max<std::uint32_t>(nowMs, 1);
    return !PlanFits(goals) || nowMs - goals.idleSinceMs < PLAN_WAIT_MS;
}

// An idle bot's route goal waits for a plan now (WaitsForPlan, counted by the service)
inline bool RouteWaits(BotGoals const& goals) { return goals.waitCounted && RunsRoute(goals.slot.Query()); }

// The wait for a plan is over: something starts
inline void EndPlanWait(BotGoals& goals)
{
    goals.idleSinceMs = 0;
    goals.waitCounted = false;
    goals.route.resumeWord = nullptr;
}

// Planner PN24 (PN.32): an order's own end the route goes on from: done, arrived, replaced, or its time passed at the
// place. A failure (FailOfEnd: dry, danger, the stall net, the time passed before the place) and a hand-in the bags
// or the ender refused are not; nor is one whose ender is away (PT5): the next plan leaves that hand-in out (the book)
constexpr bool OwnEndGoesOn(QuestOrderEnd end, bool reached)
{
    return FailOfEnd(end, reached) == OrderFail::None && end != QuestOrderEnd::Bags && end != QuestOrderEnd::NoEnder &&
           end != QuestOrderEnd::EnderAway;
}

// Planner PN7 (PN.32): whether the held plan's switch changes the goal at this status end: ReplanDecision's own, with
// the moments since the last plan and the next order walking, as the plan asked here meets them (a pick-up, a deferred
// pressing need, a better goal; an end with no moment changes nothing). Its variation is the idle step's
// (Goals::HeldVariation), so none is drawn here. Only the fresh plan switches: the held plan prices from its snapshot.
// No plan switches an external goal (OnFreshPlan)
inline bool StopSwitches(BotGoals const& goals)
{
    Active const& goal = goals.slot.Query();
    if (IsExternal(goal.source))
        return false;
    Goals::ReplanInput in;
    in.current = {goal.kind, goal.target, goal.valuePerMinute, false, false, goal.targetType};
    in.fresh = &goals.plan->ranked;
    in.delta = MomentsOf(goals);
    in.delta.passed = false;
    in.orderRuns = true;
    in.variationTaken = true;
    return Goals::ReplanDecision(in).verdict != Goals::ReplanVerdict::Stay;
}

// Planner PN24 (PN.32): whether a status end that leaves the bot idle asks a plan. It asks none when it is the near
// route's own end of its running order that goes on (OwnEndGoesOn) and the held route has an order after it: the
// route gives that order, and the checkpoint reads the held plan (Goals::HeldVariation). A failure or danger end, the
// last order, a far goal, a goal that waits for an asked plan, a run its ends in place ended and any other goal ask
inline bool AsksAtStatusEnd(BotGoals const& goals, StatusEnd::Outcome outcome)
{
    if (!goals.ownEnd || !OwnEndGoesOn(*goals.ownEnd, goals.ownEndReached) || outcome == StatusEnd::Outcome::Danger)
        return true;
    Active const& goal = goals.slot.Query();
    bool const ordersLeft = goals.plan && goals.route.next < goals.plan->route.orders.size();
    return !(goals.run.running && RunsRoute(goal) && goal.target == 0 && !goals.route.state.AwaitsPlan() &&
             !goals.route.running && ordersLeft);
}

// The status end's part of it (Planner::OnStatusEnd): true asks a plan; an ask the rule holds is the idle step's
// (OwesAsk), and its moments are passed (BotGoals::stopPassed). A held end at which the held plan switches asks too
// (planner PN7: StopSwitches), and no spare one. Every status end spends the own end it read, so a later end reads none
inline bool StatusEndAsks(BotGoals& goals, StatusEnd::Outcome outcome, bool toIdle)
{
    bool const routeAsks = toIdle && AsksAtStatusEnd(goals, outcome);
    bool const asks = routeAsks || (toIdle && StopSwitches(goals));
    if (toIdle)
        goals.stopPassed = !asks;
    if (toIdle && !asks)
        goals.heldAsk = goals.ownEnd;
    if (asks)
        goals.ownEndAsked = routeAsks && goals.ownEnd && OwnEndGoesOn(*goals.ownEnd, goals.ownEndReached);
    goals.ownEnd.reset();
    return asks;
}

// Planner PN24: the idle step after a held ask whose route gave no order (a remembered or refused order, none on the
// map, the goal ended): the ask is made now unless a job is out or due. No bot is left without an order and without
// a plan coming
constexpr bool OwesAsk(bool askHeld, bool jobComing) { return askHeld && !jobComing; }

// Questing-classic QC9: whether the goal of a told quest goes on at an idle step whose route gave no order. The held
// plan may end in a hand-in that the credits so far do not open (q10723: each use gives one of three), so the quest's
// own next plan decides: one that is coming, or the one the last order's end held back (OwesAsk). Ending here would
// leave the quest half done, as the plan asked for after it is no longer that quest's. A plan that gives no order
// either holds no ask, so the goal ends then
inline bool ToldQuestGoesOn(BotGoals const& goals, bool askHeld, bool jobComing)
{
    Active const& goal = goals.slot.Query();
    return goals.run.running && goal.onlyQuest && RunsRoute(goal) && (askHeld || jobComing);
}

// The order NextOrder gave could not start (its executor refused): the route gives it again at its next start
inline void OrderNotStarted(BotGoals& goals)
{
    ResumeRoute(goals);
    if (goals.route.running && goals.route.left)  // a kept order stands as before it was given again
        TellOrder(goals, OrderEvent::TakenAway);
}

// The near route's next order (StartRoute): one on the bot's map first, so an order of another map is passed over while
// a later one lies here. Pathing-2 PB16a: with none here the first open order is given wherever it lies, and its own
// walk is a trip there (a bot on the tram's map was given nothing and stayed); not where the bot may not leave its map
// by itself (`leaves` false: an instance). Each order is given at most once, so the walk ends. Groups and guilds WS18h:
// a group's far stop is given wherever it lies (its trip crosses on ships and zeppelins: NextFar). `moved`: NextOrder
inline RouteNext NextOrderOnMap(BotGoals& goals, std::function<bool(QuestOrderNeed const&)> const& open,
                                NodeMemory const& memory, std::uint32_t mapId, bool leaves, bool moved = false)
{
    bool const planUsed = goals.planUsed;
    std::optional<RouteGoal> elsewhere;  // the route as its first order on another map left it
    RouteNext next = NextOrder(goals, open, memory, moved);
    while (next.step == RouteStep::Order && !StartsOnMap(*next.order, mapId))
    {
        if (goals.route.state.AwaitsPlan())  // questing-3 QT5a: the held route is the zone left's
        {
            DropOrder(goals);
            goals.planUsed = true;
            return {};
        }
        if (leaves && !elsewhere)
            elsewhere = goals.route;
        next = AdvanceRoute(goals, open, memory);
    }
    if (next.step == RouteStep::Order || !elsewhere)
        return next;
    goals.route = std::move(*elsewhere);
    goals.planUsed = planUsed;
    return {RouteStep::Order, &*goals.route.running};
}

// Questing-3 QT5a (QT.31 point 5): a far route's goal that arrived (OrderState::AwaitsPlan) is the near route's goal
// from then on: the slot's goal and its run take the near route's key (target 0), so the next ranking's route_0 is the
// current goal, a move must beat it by the bot's margin (ReplanDecision) and an interlude resumes it as any route
// goal. Called where the arrival's order starts (NextFar) and after a far goal's slot is set (the bot already there
// at its start); nothing else is kept of the arrival
inline void ArrivedAsNear(BotGoals& goals, std::uint32_t node)
{
    Active const& current = goals.slot.Query();
    if (!goals.route.state.AwaitsPlan() || !IsFarRoute(current) || current.target != node)
        return;
    goals.slot.Rekey(0, Goals::ROUTE_REASON);
    goals.run.key = GoalKey(goals.slot.Query(), Executor::Route);
}

// The plan's far route whose far stop (its first order) is at this node. None: no such route
inline Goals::RoutePlan const* FarRouteOf(Goals::GoalPlan const* plan, std::uint32_t node)
{
    if (!plan || !node)
        return nullptr;
    for (Goals::RoutePlan const& route : plan->route.farRoutes)
        if (!route.orders.empty() && route.orders.front().node == node)
            return &route;
    return nullptr;
}

// A far goal takes its order at its first start (questing-3 QT3b): the first of its far route, with that route's
// hand-ins. A later plan does not change them. False: the plan has no such route, or the memory shuts its node
inline bool TakeFarOrder(BotGoals& goals, std::uint32_t node, NodeMemory const& memory)
{
    Goals::RoutePlan const* const route = FarRouteOf(goals.plan.get(), node);
    if (!route || Remembered(memory, route->orders.front()))
        return false;
    ClearRoute(goals);
    TellOrder(goals, OrderEvent::FarGiven);
    FarTrip& trip = goals.route.trip;
    trip.alone = true;
    trip.order = route->orders.front();
    trip.handIns = route->handInStops;
    return true;
}

// A member's running order is its group's far stop (groups and guilds WS18h, WS.66). The counts belong to one node: a
// new far stop counts anew
inline void TakeFarStop(BotGoals& goals, QuestOrder const& order)
{
    if (goals.route.trip.order && goals.route.trip.order->node != order.node)
        ForgetFarStop(goals.route);
    goals.route.trip.order = order;
}

// The hand-in a bot alone does next before it leaves; it is the running order while the trip waits. The running one is
// given again if the bot was taken from it, at most FAR_TRIPS times. One that ended, failed, could not start (the
// caller drops it) or is remembered is passed over. None: the trip can begin
inline QuestOrder const* NextHandIn(BotGoals& goals, NodeMemory const& memory)
{
    RouteGoal& goal = goals.route;
    FarTrip& trip = goal.trip;
    if (!trip.alone)  // a member's running order is the far stop itself
        return nullptr;
    if (goal.running && trip.handInGiven < FAR_TRIPS)
    {
        ++trip.handInGiven;
        TellOrder(goals, OrderEvent::ComeBack);
        return &*goal.running;
    }
    DropOrder(goals);
    while (trip.nextHandIn < trip.handIns.size())
    {
        QuestOrder const& handIn = trip.handIns[trip.nextHandIn++];
        if (Remembered(memory, handIn))
            continue;
        goal.running = handIn;
        trip.handInGiven = 1;
        TellOrder(goals, OrderEvent::StopGiven);
        return &*goal.running;
    }
    return nullptr;
}

// The next step to a distant order, for a bot alone and for a group's member (FarTrip, taken before).
// There: the last trip's own status ended `arrived` (planner-4 PW6: also past FAR_ARRIVED_YARDS of the place), or
// `arrived`, the yards test read on the bot's map thread. The step is the order itself. The goal of a bot alone is then
// the near route's (ArrivedAsNear), and the plan asked for at the arrival gives its next orders. A member keeps the
// record, so its arrival is told once.
// Not there: first the hand-ins of a bot alone, then the trip. The trip is given again only after the bot was taken
// from it (Run::outside), at most FAR_TRIPS trips. A trip that ended by itself short of the place failed. The node of a
// bot alone is remembered here and its goal ends (Done); a member's caller ends the order unreached (Failed), which
// remembers the node, and tells the group
inline RouteNext NextFar(BotGoals& goals, NodeMemory const& memory, bool arrived, FailedAt const& at)
{
    RouteGoal& goal = goals.route;
    FarTrip& trip = goal.trip;
    std::uint8_t const trips = trip.trips;
    bool const tripArrived =
        trips > 0 && !goals.run.outside && goals.run.judged && goals.run.lastOutcome == StatusEnd::Outcome::Arrived;
    if (tripArrived || arrived)
    {
        if (trip.alone || trips > 0)
            TellOrder(goals, OrderEvent::TripArrived);
        if (!trip.alone)
        {
            trip.trips = 0;
            return {RouteStep::Order, &*trip.order, !std::exchange(trip.arrived, true), trips};
        }
        goal.running = std::move(trip.order);
        trip = {};
        ArrivedAsNear(goals, goal.running->node);
        return {RouteStep::Order, &*goal.running, true, trips};
    }
    if (QuestOrder const* const handIn = NextHandIn(goals, memory))
        return {RouteStep::Stop, handIn};
    if (trips > 0 && (!goals.run.outside || trips >= FAR_TRIPS))
    {
        if (!trip.alone)
        {
            ForgetFarStop(goal);
            return {RouteStep::Failed, nullptr, false, trips};
        }
        StatusEnd::Outcome const outcome = goals.run.judged ? goals.run.lastOutcome : StatusEnd::Outcome::Abandoned;
        RememberOrder(goals, *trip.order, OrderFail::Unreached, outcome, FAR_TRIP_WORD, at);
        TellOrder(goals, OrderEvent::TripFailed);
        ClearRoute(goals);
        return {};
    }
    ++trip.trips;
    goals.run.judged = false;
    goals.run.danger = false;
    return {RouteStep::Trip, &*trip.order, false, trip.trips};
}

// The trip NextFar gave could not start (the bot dead, in flight or in an instance): not counted
inline void FarTripNotStarted(BotGoals& goals)
{
    if (goals.route.trip.trips)
        --goals.route.trip.trips;
}

// Whether the running order ends as replaced: the newest route begins with another order and does not wait behind
// it (RefreshRoute). The service tells the executor at each plan taken (QuestOrderRun::replaced), in both directions:
// a later plan that begins with the running order again lets it go on
inline bool OrderReplaced(BotGoals const& goals) { return goals.route.running && goals.route.state.LeavesNow(); }

// Questing-3 QT30 (QT.12): the stay the newest plan prices the first order it gives at, when that is the running one
// (RefreshRoute lets it go on). Where the order had reported its node as seen empty, the planner chose the wait
// there, and this is the time it pays for (QuestFieldExec::BeginPaidWait): the new plan's price, not the one the
// order started with. None: no running order, or a plan that begins elsewhere
inline std::optional<float> KeptMinutes(BotGoals const& goals, PlanLook const& look)
{
    if (!goals.route.running || !goals.plan || !look.goesOn)
        return std::nullopt;
    return goals.plan->route.orders[look.given - 1].pricedMinutes;
}

// Questing-3 QT13: how the newest plan keeps the running order (RefreshRoute): First, its route begins with it;
// Working, the order goes on and the route's first stop waits behind it (questing-4 QU34; the row word kept_working
// stays). None: no running order, or the plan replaced it
enum class OrderKept : std::uint8_t
{
    None,
    First,
    Working
};

inline OrderKept KeptBy(BotGoals const& goals, PlanLook const& look)
{
    if (!OrderUnderWay(goals))  // a far order is no plan's to keep
        return OrderKept::None;
    return look.goesOn ? OrderKept::First : OrderKept::Working;
}

// Questing-3 QT3b: the ranked option of the route goal the slot holds (its target: 0 the near route, else the far
// node), for its goal row again. None: the options' count
inline std::size_t RouteOptionOf(Goals::Ranked const& ranked, std::uint32_t target)
{
    for (std::size_t index = 0; index < ranked.options.size(); ++index)
        if (ranked.options[index].targetType == Goals::TargetType::Route && ranked.options[index].target == target)
            return index;
    return ranked.options.size();
}

// Planner-7 PX2c: whether the running trip to the group's far stop at node `trip` (0: no such trip) ends now because
// the group has left that stop. Never while something carries the bot (`carried`: a transport, a flight, a teleport):
// the mark stays and is read again after the landing. A trip that no order holds ends only for a plan with a route to
// start
inline bool EndsLeftTrip(BotGoals const& goals, std::uint32_t trip, bool carried)
{
    if (!trip || goals.route.trip.left != trip || carried)
        return false;
    return goals.route.running || (goals.plan && goals.plan->ranked.ok &&
                                   RouteOptionOf(goals.plan->ranked, 0) < goals.plan->ranked.options.size());
}

// Questing-3 QT13: whether a plan taken writes the route goal's row again (TakeGoals, after the plan's switch), for
// the route that replaced the running order (WQ18b part 3): the plan replaced it and the one before had not, the slot
// did not change since the plan was taken (a started option wrote its own row, StartOption) and the slot runs the
// route goal (an interlude there is what the bot does). So one plan taken writes at most one goal row, and it names
// the goal the slot holds
inline bool RouteRowDue(bool replaced, bool wasReplaced, std::uint32_t changesAtPlan, Slot const& slot)
{
    return replaced && !wasReplaced && slot.Changes() == changesAtPlan && RunsRoute(slot.Query());
}

// Planner-2 PT9: the route goal's row, due by RouteRowDue at the plan's take, is written when the new route's first
// order (or the far goal's first step) starts, not at the take: the replaced order and often the route goal end in
// the same update and the idle step starts the plan's next option with a row of its own, so a row at the take named
// a goal held for 0 ms. True once, while the route goal still runs; a flag found with another goal running is dropped
inline bool TakeRouteRow(BotGoals& goals)
{
    if (!std::exchange(goals.routeDues.rowDue, false))
        return false;
    return goals.run.running && RunsRoute(goals.slot.Query());
}

// Planner-4 PW8: one goal row per bot and log ms. An order that ends at its spot by danger is given again in the same
// update, and each start wrote the same goal row (lab30 night: 328 of 390 bot-ms with two rows); two writers meeting in
// one update write the first row only. True: the row is written (and the ms is taken)
inline bool TakeGoalRow(BotGoals& goals, std::uint64_t logMs)
{
    if (goals.goalRowMs == logMs)
        return false;
    goals.goalRowMs = logMs;
    return true;
}

// A goal (no interlude) starts: its run and its route progress start anew
inline void BeginRun(BotGoals& goals, std::uint64_t key, std::uint64_t log, std::uint64_t xp = 0, bool xpCounts = false)
{
    ClearRoute(goals);
    goals.run = {key, log, xp, xpCounts, true, false};
}

// The status core tells the planner that the bot's status ended (Planner::OnStatusEnd). An end the running goal did
// not cause (StatusEnd::Judged false: a planner switch, a hold, a pause, an order, sickness) marks its run "ended from
// outside", and EndRun closes it without a stall. The mark is sticky: the interrupter's own end does not clear it;
// the goal's executor starting again does (ContinueRun), and a new goal's run starts without it. An end to idle also
// ends a wait for a plan: a wait that another action ended (an errand, an inn, an order) leaves no stale start behind.
// Any end ends a fallback status. A judged end of the running goal's executor (not an interlude's) is the run's last
// outcome, with its note (`note`: a literal; null: the outcome's word): a stall's row carries it (EndRun). Danger
// (AW38b: the bot gave the goal up and left) marks the run, and no later end replaces that outcome. `shutIn`: a walk
// given up where every way out is refused (planner-8 PQ14) is an end from outside: the spot failed, not the goal; also
// where the search came after a way given up at a creature, which ends the trip as danger
inline void NoteStatusEnd(BotGoals& goals, StatusEnd::Outcome outcome, bool toIdle, char const* note = nullptr,
                          bool shutIn = false)
{
    goals.inFallback = false;
    if (toIdle)
    {
        goals.idleSinceMs = 0;
        goals.waitCounted = false;
    }
    if (goals.run.running && (!StatusEnd::Judged(outcome) || SpotFailed(outcome, note, shutIn)))
        goals.run.outside = true;
    else if (goals.run.running && !goals.run.danger && !Goals::IsInterlude(goals.slot.Query().kind))
    {
        goals.run.judged = true;
        goals.run.lastOutcome = outcome;
        goals.run.lastNote = note ? note : StatusEnd::Word(outcome);
        goals.run.danger = outcome == StatusEnd::Outcome::Danger;
    }
}

// The running goal's executor starts again (the route's next order, the goal resumed after an interlude): the end
// of what it starts now is judged again
inline void ContinueRun(BotGoals& goals) { goals.run.outside = false; }

// The bot when an errand fails or is asked for: game time in ms, copper
struct ErrandAt
{
    std::uint64_t gameMs{0};
    std::uint8_t level{0};
    std::uint64_t gold{0};
};

// The book's subject of an interlude: its kind, target and reason. Full bags have two words by the vendor's distance
// (GoalModel), which changes on the way: one errand, or its other word would start it again at once
inline FailureBook::Subject ErrandSubject(Active const& goal)
{
    constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
    constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;
    std::uint64_t hash = FNV_OFFSET;
    auto const mix = [&hash](std::uint64_t value) { hash = (hash ^ value) * FNV_PRIME; };
    mix(static_cast<std::uint64_t>(goal.kind));
    mix(static_cast<std::uint64_t>(goal.targetType));
    mix(goal.target);
    bool const bags = goal.errand == Goals::ErrandPurpose::BagsFull;
    std::string_view const reason = bags ? Goals::PurposeWord(goal.errand) : std::string_view(goal.reason);
    for (char const letter : reason)
        mix(static_cast<unsigned char>(letter));
    return {FailureBook::SubjectKind::Errand, hash};
}

// The interlude failed. Its price is the cause only when the purse does not reach it (NQ33): then gold ends the pause
// early, else a rich bot would start the same trip again at once
inline void NoteErrandFailed(BotGoals& goals, Active const& goal, ErrandAt const& at)
{
    FailureBook::Failure failure;
    failure.subject = ErrandSubject(goal);
    failure.cause = FailureBook::Cause::ErrandFailed;
    failure.level = at.level;
    failure.price = at.gold < goal.price ? goal.price : 0;
    NoteFailure(goals, failure, at.gameMs);
}

// The errand ended without what it was for. A lesson the purse did not pay names the purse that does (lessonGold)
inline void NoteErrandMissed(BotGoals& goals, Active goal, ErrandAt const& at)
{
    if (!goal.price && (goal.errand == Goals::ErrandPurpose::Training || goal.errand == Goals::ErrandPurpose::Riding))
        goal.price = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(goals.facts.lessonGold, std::numeric_limits<std::uint32_t>::max()));
    NoteErrandFailed(goals, goal, at);
}

// NQL4a (goal-train60-A): a trip's end changes what every plan from before it priced (the gold spent, the bags, the
// spells learned). A plan taken during the trip ranked that trip first and, unused, would start it again at its end
// (the trainer visited twice, the second skipping `train_short`). The service moves the bot's state version on at
// such an end (Planner::OnStatusEnd): the held plan is no longer fresh, a job still out is refused, and the plan the
// end asked for is waited for (DecideIdle)
inline bool EndChangesPlans(Goals::GoalKind kind)
{
    return kind == Goals::GoalKind::Errand || kind == Goals::GoalKind::BuyBag;
}

// The errand a bot alone makes for the need at that vendor or trainer: the book's key for a trip's need too. A
// lesson's or riding rank's errand names the need's trainer (UpkeepNeeds::Need::trainer), not the creature's entry
inline Active ServiceErrand(Goals::GoalPlan const* plan, std::uint32_t entry, Goals::ErrandPurpose purpose)
{
    std::uint32_t trainer = 0;
    if (plan && purpose == Goals::ErrandPurpose::Training)
        trainer = plan->lesson.trainer;
    else if (plan && purpose == Goals::ErrandPurpose::Riding)
        trainer = plan->ridingTrainer;
    Active errand;
    errand.kind = Goals::GoalKind::Errand;
    errand.target = trainer ? trainer : entry;
    errand.SetErrand(purpose);
    return errand;
}

// The errand for the need of one task alone, its key in the book of failures; none: the task is no need (a sale the
// bot only passes by among them). A bag's is the purchase of its item, the pet's names the beast, a rune's the spell
inline std::optional<Active> NeedErrand(Goals::GoalPlan const* plan, WorldTravel::ErrandTask const& task)
{
    using Goals::ErrandPurpose;
    if (task.Passing)
        return std::nullopt;
    auto const need = std::find_if(TRIP_NEEDS.begin(), TRIP_NEEDS.end(),
                                   [&task](auto const& each) { return each.first == task.Kind; });
    bool const rune = task.Step == WorldTravel::ErrandStep::Rune;
    if (!rune && need == TRIP_NEEDS.end())
        return std::nullopt;
    ErrandPurpose const purpose = rune ? ErrandPurpose::Rune : need->second;
    std::uint32_t target = task.Entry;
    if (rune)
        target = plan ? plan->runeSpell : 0;
    else if (purpose == ErrandPurpose::Bag || task.Step == WorldTravel::ErrandStep::Stable)
        target = task.Id;
    Active errand = ServiceErrand(plan, target, purpose);
    if (purpose == ErrandPurpose::Bag)
        errand.kind = Goals::GoalKind::BuyBag;
    return errand;
}

// Each need of a trip is judged for itself by what it got (StopGave), under the key an errand for it alone has: one
// that gave nothing waits, one that gave is forgotten. A need of two stops is judged once
inline void NoteNeeds(BotGoals& goals, std::span<Active const> needs, ErrandAt const& at)
{
    std::vector<std::uint64_t> judged;
    for (Active const& need : needs)
    {
        FailureBook::Subject const subject = ErrandSubject(need);
        if (std::find(judged.begin(), judged.end(), subject.id) != judged.end())
            continue;
        judged.push_back(subject.id);
        if (StopGave(need.errand, goals.facts))
            FailureBook::Success(goals.failures, subject);
        else
            NoteErrandMissed(goals, need, at);
    }
}

// The needs of the trip's tasks that were tried (CN.100: a trip that broke off says nothing of those it never
// reached), but for the purposes judged besides them (`own`: bits as ErrandFacts::got)
inline void NoteTripNeeds(BotGoals& goals, std::span<WorldTravel::ErrandTask const> tasks, std::uint32_t own,
                          ErrandAt const& at)
{
    std::vector<Active> needs;
    for (WorldTravel::ErrandTask const& task : tasks)
        if (task.State != WorldTravel::TaskState::ToDo)
            if (std::optional<Active> need = NeedErrand(goals.plan.get(), task);
                need && !(own & 1u << static_cast<unsigned>(need->errand)))
                needs.push_back(std::move(*need));
    NoteNeeds(goals, needs, at);
}

// The purposes of the errands a service stop lists (QuestOrder::services), as bits for NoteTripNeeds
inline std::uint32_t ListedPurposes(std::uint16_t services)
{
    std::uint32_t listed = 0;
    for (auto const& [kind, purpose] : SERVICE_NEEDS)
        if (services & Goals::ErrandBit(kind))
            listed |= 1u << static_cast<unsigned>(purpose);
    return listed;
}

// CN.66: the member's own errand at its group's shop stop is an errand to that shop, besides what the group remembers
// (QuestGroupBoard::NoteServiceFailed). Every listed need is judged, refused or failed trips too (CN.40's key); the
// trip's other needs by their tasks (NoteTripNeeds)
inline void NoteServiceErrand(BotGoals& goals, QuestOrder const& order, FailedAt const& at)
{
    std::vector<Active> needs;
    for (auto const& [kind, purpose] : SERVICE_NEEDS)
        if (order.services & Goals::ErrandBit(kind))
            needs.push_back(ServiceErrand(goals.plan.get(), order.serviceEntry, purpose));
    NoteNeeds(goals, needs, {at.gameMs, at.level});
}

// An interlude's status ended (3.19 (6)): one that timed out, got stuck or was abandoned goes to the book of failures,
// for that errand alone (D5: another stop may start at once); one that arrived or finished is a success and forgets
// its failures. An end from outside (interrupted, ordered, sick) says nothing about the interlude. A rest has no
// result to miss: its overrun is no failure (PlannedEnd). An errand or a bag trip that finished without giving
// anything of what it was for (StopGave over goals.facts) missed it, as a failure: the need still ranks first and would
// start the same trip again at once. Only the end of the status the goal started is judged (NQ20, TakeEnd): the walk
// away from the danger that ended an errand arrives while the errand still holds the slot, and says nothing about it.
// `spotFailed` (SpotFailed): the way out of the bot's spot was refused, which says nothing about the interlude either.
// `tasks`: the ended trip's; whenever its purpose is judged, so is each other need it tried (NoteTripNeeds)
inline void NoteInterludeEnd(BotGoals& goals, Goals::GoalKind kind, StatusEnd::Outcome outcome, ErrandAt const& at,
                             bool spotFailed = false, std::span<WorldTravel::ErrandTask const> tasks = {})
{
    if (!Goals::IsInterlude(kind) || kind == Goals::GoalKind::SickWait || !goals.slot.TakeEnd())
        return;
    Active const& goal = goals.slot.Query();
    bool const finished = outcome == StatusEnd::Outcome::Finished;
    bool const missed =
        finished && ((kind == Goals::GoalKind::BuyBag && !StopGave(Goals::ErrandPurpose::Bag, goals.facts)) ||
                     (kind == Goals::GoalKind::Errand && !StopGave(goal.errand, goals.facts)));
    bool const succeeded = !missed && (outcome == StatusEnd::Outcome::Arrived || finished);
    if (!succeeded && (!StatusEnd::Judged(outcome) || spotFailed))
        return;
    std::uint32_t const own = 1u << static_cast<unsigned>(goal.errand);
    if (succeeded)
        FailureBook::Success(goals.failures, ErrandSubject(goal));
    else
        NoteErrandMissed(goals, goal, at);
    NoteTripNeeds(goals, tasks, own, at);
}

// An interlude whose start was refused (StartActive's Refused; a rest's refusal is none to wait on) failed too: the
// errand start, which computes the needs, is not tried again at every plan. Not the stone's (sick_hearth NQ5,
// bound_hearth PW1): what refuses its cast passes, and the goal model offers it only while the stone is ready
inline void NoteRefused(BotGoals& goals, Active const& goal, ErrandAt const& at)
{
    if (Goals::IsInterlude(goal.kind) && goal.kind != Goals::GoalKind::SickWait && !Goals::HearthErrand(goal.errand))
        NoteErrandFailed(goals, goal, at);
}

// What a planned status's end reads besides the goal (3.19 (4)), on the bot's map thread
struct PlannedFacts
{
    std::uint32_t status{0};  // StatusEnd::STATUS_*
    std::uint32_t nowMs{0};
    bool owns{false};           // Planner::Owns: it keeps its possessions and no test holds its planner
    bool inFallback{false};     // the idle step's fallback status (NoteFallback)
    bool sick{false};           // a sick bot rests until the sickness ends (Upkeep::RestEnds)
    std::uint32_t statusMs{0};  // how long the status runs (a fallback's length)
    std::uint32_t fallbackMs{FALLBACK_STATUS_MS};  // a fallback's bound (a test's shortbound: seconds, planner-4 PW1b)
    bool atBind{false};  // the bot stands at its hearthstone's bind (NR3: the sick bot's stone took it there)
};

struct PlannedAnswer
{
    bool planned{false};  // false: upstream's timer decides
    bool ends{false};
    StatusEnd::Outcome outcome{StatusEnd::Outcome::Finished};
    char const* word{nullptr};  // the Status row's word
};

// A status the planner started for its goal ends by the goal's condition, not by upstream's timer (3.19 (4)): a grind
// or money spot when the order's minutes since its start are over (finished, order_time; on the way to the spot only
// the overrun); a gather by its executor's own ends (circuit_done, its stops' ends; professions WR13d-2: a circuit's
// minutes are a straight-line estimate, and a one-stop lap of under a minute ended before its walk arrived), so only
// the overrun bounds it; any of them once the order ran
// ORDER_OVERRUN_FACTOR times its minutes (timed out, order_overrun). Planned: a planner goal of those kinds in the
// status that carries it out, for a bot the planner owns, no fallback, no sick rest. The other kinds keep their
// executors' ends and timers (quests: WT35a); a bridge goal keeps upstream's timer. The idle step's fallback (3.19
// (5)): a goal-less status of its list ends when its length is over (timed out, fallback_time); a usable plan ends it
// before (OnFreshPlan). Pure, O(1)
inline PlannedAnswer PlannedEnd(Active const& goal, PlannedFacts const& in)
{
    using Goals::GoalKind;
    if (in.inFallback)
        return in.owns && !in.sick && !goal.Is() && FallbackStatus(in.status)
                   ? PlannedAnswer{true, in.statusMs >= in.fallbackMs, StatusEnd::Outcome::TimedOut, "fallback_time"}
                   : PlannedAnswer{};
    // NR3 (NR.4): a sick bot's stone in (the errand option sick_hearth, its cast in a rest) has arrived once the bot
    // stands at its bind: the errand there is planned from the new place. A cast the bot never finished (a fight broke
    // it) is overrun. Planner-4 PW1: the stone home at the no-option bound (bound_hearth) ends the same way
    constexpr float MS_PER_MINUTE = 60000.0f;
    if (in.owns && goal.source == Source::Planner && goal.kind == GoalKind::Errand &&
        Goals::HearthErrand(goal.errand) && in.status == StatusEnd::STATUS_REST)
    {
        if (in.atBind)
            return {true, true, StatusEnd::Outcome::Arrived, "hearth_bind"};
        float const minutes = static_cast<float>(in.nowMs - goal.startedMs) / MS_PER_MINUTE;
        if (minutes >= ORDER_OVERRUN_FACTOR * goal.minutes)
            return {true, true, StatusEnd::Outcome::TimedOut, "order_overrun"};
        return {true, false};
    }
    if (!in.owns || in.sick || goal.source != Source::Planner || goal.minutes <= 0.0f)
        return {};
    bool const spot = in.status == StatusEnd::STATUS_WANDER_RANDOM;
    bool const way = in.status == StatusEnd::STATUS_GO_GRIND;
    bool const node = in.status == StatusEnd::STATUS_DO_GATHER;
    bool const planned = ((goal.kind == GoalKind::Grind || goal.kind == GoalKind::Money) && (spot || way)) ||
                         ((goal.kind == GoalKind::Gather || goal.kind == GoalKind::Money) && node);
    if (!planned)
        return {};
    float const minutes = static_cast<float>(in.nowMs - goal.startedMs) / MS_PER_MINUTE;
    if (!way && !node && minutes >= goal.minutes)
        return {true, true, StatusEnd::Outcome::Finished, "order_time"};
    if (minutes >= ORDER_OVERRUN_FACTOR * goal.minutes)
        return {true, true, StatusEnd::Outcome::TimedOut, "order_overrun"};
    return {true, false};
}

// The bag the planner's running bag purchase is for, until it bought it: 0 = none (Planner::OrderedBag)
inline std::uint32_t OrderedBagOf(BotGoals const& goals)
{
    Active const& current = goals.slot.Query();
    bool const ordered = current.kind == Goals::GoalKind::BuyBag && current.source == Source::Planner;
    return ordered && !goals.facts.Got(Goals::ErrandPurpose::Bag) ? current.target : 0;
}

// The interlude failed a while ago and is not tried again yet (Cause::ErrandFailed: 10, 20, 40, 80 min); a purse that
// now reaches the price it lacked ends the pause
inline bool ErrandWaits(BotGoals& goals, Active const& goal, ErrandAt const& at)
{
    FailureBook::Gold(goals.failures, at.gold, at.gameMs);
    return FailureBook::RefusedBy(goals.failures, ErrandSubject(goal),
                                  {at.level, FailureBook::Question::Work, false, {}}, at.gameMs) != nullptr;
}

// CN.101: the needs whose errand waits, as the plan of a trip asks them (WorldTravel::TripFigures::Waiting): a copy
// of what the book refuses now, which any thread may hold. Empty: none waits
inline std::function<bool(WorldTravel::ErrandTask const&)> WaitingNeeds(BotGoals const& goals, ErrandAt const& at)
{
    FailureBook::Book book = goals.failures;
    FailureBook::Gold(book, at.gold, at.gameMs);
    std::vector<std::uint64_t> waiting;
    for (FailureBook::Entry const& entry : book.entries)
        if (entry.subject.kind == FailureBook::SubjectKind::Errand &&
            FailureBook::Refuses(entry, {at.level, FailureBook::Question::Work, false, {}}, at.gameMs))
            waiting.push_back(entry.subject.id);
    if (waiting.empty())
        return {};
    return [waiting = std::move(waiting), plan = goals.plan](WorldTravel::ErrandTask const& task)
    {
        std::optional<Active> const need = NeedErrand(plan.get(), task);
        return need && std::find(waiting.begin(), waiting.end(), ErrandSubject(*need).id) != waiting.end();
    };
}

// Planner-9 PR3: a member's places at its group's service stops without the needs whose errand there waits, so the
// group does not go back for them before the pause ends
inline void DropWaitingServices(BotGoals& goals, ErrandAt const& at, std::vector<WorldTravel::WantedService>& places)
{
    if (goals.failures.entries.empty())
        return;
    std::erase_if(places,
                  [&](WorldTravel::WantedService const& place)
                  {
                      auto const need = std::find_if(SERVICE_NEEDS.begin(), SERVICE_NEEDS.end(),
                                                     [&](auto const& each) { return each.first == place.Kind; });
                      return need != SERVICE_NEEDS.end() &&
                             ErrandWaits(goals, ServiceErrand(goals.plan.get(), place.Entry, need->second), at);
                  });
}

// A fishing trip with a catch is no stall (PX.11): the pause at that water stays the first one, and no row is written
inline void NoteCatch(BotGoals& goals)
{
    if (goals.run.running && goals.run.kind == Goals::GoalKind::Fish)
        goals.run.caught = true;
}

// The running goal's executor ended without progress: its key stalls (StallGoal). A changed log is progress, and so are
// the XP a grind, gather or money goal gained and the items or copper a gather or money goal gained (gain: GainNow,
// WR20c): such a run does not stall and forgets the key's failures; other goals stay stalled. A run ended from outside
// (NoteStatusEnd) closes without a stall. A run marked by Danger (AW38b) stalls whatever it gained and whatever ended
// its later statuses. A route's run never stalls here: its failed orders are remembered by their nodes and places
// (EndOrder, FailOrder), and its orders' ends in place fail it (EndInPlace). A fishing trip's catch (NoteCatch)
// forgets the key's failures and still pauses that water: the pause never doubles
inline void EndRun(BotGoals& goals, std::uint64_t log, std::uint64_t xp, std::uint64_t gameMs, std::uint8_t level,
                   std::uint64_t gain = 0)
{
    if (!goals.run.running)
        return;
    goals.run.running = false;
    bool const outside = std::exchange(goals.run.outside, false);
    bool const danger = std::exchange(goals.run.danger, false);
    ProgressMark const start{goals.run.startLog, goals.run.startXp, goals.run.startGain};
    bool const progressed = !danger && MarkProgressed(start, {log, xp, gain}, goals.run.xpCounts, goals.run.gainCounts);
    if (progressed || goals.run.caught)
        FailureBook::Success(goals.failures, {FailureBook::SubjectKind::Goal, goals.run.key});
    if (progressed || IsRouteKey(goals.run.key) || (outside && !danger))
        return;
    if (StallGoal(goals, goals.run.key, gameMs, level) && !goals.run.caught)
        goals.stallRow = StallRow{goals.run.kind, goals.run.judged, goals.run.lastOutcome, goals.run.lastNote};
}

// A test's release (TestConstraints::Releases, TravelOrders::ApplyConstraints): every planner goal the bot holds ends,
// of any kind and also one behind an interlude, with its run and without a stall, and the plan taken before the
// release starts no goal, so the first goal after it comes from the release's own snapshot, chosen under the
// constraints the release keeps (professions WR30: a zone move taken at the pool spot before the hold walked the
// released bot away from its fixture). A quest goal under a kept noquest is one such goal; the plans offer it none
// (Goals::Situation::questsHeld). The bridge's goal stays. The book of failures and the count of route
// orders ended in place (EndInPlace) go too, also when no goal ended: a start refused before the hold (a bot logged in
// flying) left nothing in the slot but its stall. The nodes seen empty are forgotten with them. True when a goal ended
inline bool Release(BotGoals& goals)
{
    goals.planUsed = true;
    goals.emptied.clear();
    goals.failures = {};
    goals.inPlace = {};
    goals.spotEnds = {};
    if (!goals.slot.Cancel(Source::Planner))
        return false;
    goals.run = {};
    return true;
}

// A test's hold turning on ends the quest the bot was told to do with its status (CN.78): the hold keeps only an order
// given under it. True when a goal ended
inline bool HoldOnlyQuest(BotGoals& goals)
{
    if (!OnlyQuestOf(goals) || !goals.slot.Cancel(Source::Bridge))
        return false;
    goals.run = {};
    return true;
}

// Planner-5 PY25: what a start of a stone's errand leaves: refused at the cast it waits, started it is over; a try
// that could not start yet leaves the wait as it was
inline void NoteStoneStart(BotGoals& goals, Goals::ErrandPurpose purpose, StartResult result, Refusal path)
{
    if (!Goals::HearthErrand(purpose))
        return;
    if (result == StartResult::Started)
        goals.stoneRefused = StoneRefused::None;
    else if (result == StartResult::Refused && path == Refusal::Stone)
        goals.stoneRefused = purpose == Goals::ErrandPurpose::BoundHearth ? StoneRefused::Bound : StoneRefused::Sick;
}

// The SwitchNotStarted row's word (PlannerService NoteNotStarted): no_option for a plan without one, else the result's,
// and for a refused start the path that refused (planner-4 PW1). Pure
inline char const* NotStartedWord(StartResult result, Goals::GoalKind kind, Refusal path)
{
    if (kind == Goals::GoalKind::None)
        return "no_option";
    switch (result)
    {
        case StartResult::NoExecutor:
            return "no_executor";
        case StartResult::Stalled:
            return "stalled";
        case StartResult::Retry:
            return "retry";
        case StartResult::NotYet:
            return "not_yet";
        case StartResult::NotHere:
            return "not_here";
        case StartResult::Changed:
            return "changed";
        default:
            return path < Refusal::Count ? REFUSAL_WORDS[static_cast<std::size_t>(path)] : "refused";
    }
}

// What a goal's start reads besides the goal: its stall key, the log and XP now, game time and the level
struct StartFacts
{
    std::uint64_t key{0};
    std::uint64_t log{0};
    std::uint64_t xp{0};
    bool stallRule{true};  // false: the bridge's order, the partner's wish
    std::uint64_t gameMs{0};
    std::uint8_t level{0};
    std::uint64_t gain{0};  // the bot's copper plus its bag items' count (GainNow)
    bool notYet{false};     // an errand or bind order that cannot start this second (ErrandBlocked)
};

// An errand trip that did not start though it was planned: the bot is where errands are held, or has changed since
inline bool TripFellThrough(StartResult result)
{
    return result == StartResult::NotHere || result == StartResult::Changed;
}

// Whether a trip that fell through asks one new plan and the bot waits for it, as for an order (CN.72). The second in a
// row, before anything started, asks none: the plan's next option starts, or the fallback, which has its own clock
constexpr std::uint8_t TRIP_PLANS_IN_A_ROW = 1;
inline bool TripAsksPlan(BotGoals const& goals, StartResult result)
{
    return TripFellThrough(result) && goals.tripAnswers <= TRIP_PLANS_IN_A_ROW;
}

// The result of an interlude whose executor started nothing
inline StartResult RefusedAs(BotGoals& goals)
{
    StartResult const result = goals.notStarted.trip.value_or(StartResult::Refused);
    if (TripFellThrough(result) && goals.tripAnswers <= TRIP_PLANS_IN_A_ROW)
        ++goals.tripAnswers;
    return result;
}

// One goal started by its executor (3.5): `start` (StartGoal) returns false having ended nothing, and then the goals
// are as before, but a goal's key (no interlude, no bridge order) stalls as a goal without progress does (WQ6b):
// the next idles try the plan's other options. A start ends the running status as interrupted, which marks the
// running run outside (NoteStatusEnd), so that run closes without a stall and the new goal's run begins unmarked. An
// interlude begins no run: the goal it interrupts keeps its run and progress. The caller sets the slot (Slot::Set
// keeps that goal)
inline StartResult StartActive(BotGoals& goals, Goals::GoalKind kind, Executor executor, StartFacts const& facts,
                               std::function<bool()> const& start)
{
    if (executor == Executor::None)
        return StartResult::NoExecutor;
    if (facts.notYet)
        return StartResult::NotYet;
    if (Goals::IsInterlude(kind))
    {
        if (!start())
            return RefusedAs(goals);
        goals.noOptionRun = 0;  // the bot got work: the no-option bound counts anew
        goals.tripAnswers = 0;
        return StartResult::Started;
    }
    if (facts.stallRule && !MayStart(goals, facts.key, facts.gameMs, facts.level))
        return StartResult::Stalled;
    RouteGoal route = std::exchange(goals.route, {});  // a goal's route progress starts anew
    RouteDues const dues = std::exchange(goals.routeDues, {});
    if (!start())
    {
        goals.route = std::move(route);
        goals.routeDues = dues;
        if (facts.stallRule && !IsRouteKey(facts.key) && StallGoal(goals, facts.key, facts.gameMs, facts.level))
            goals.stallRow = StallRow{kind, false, StatusEnd::Outcome::Finished, "", true};
        return StartResult::Refused;
    }
    EndRun(goals, facts.log, facts.xp, facts.gameMs, facts.level, facts.gain);
    goals.run = {facts.key, facts.log, facts.xp, XpIsProgress(kind), true, false, kind};
    goals.run.startGain = facts.gain;
    goals.run.gainCounts = GainIsProgress(kind);
    goals.noOptionRun = 0;
    goals.tripAnswers = 0;
    return StartResult::Started;
}

// The bound on the no-option loop (planning WN4): a planner bot whose plan ranks nothing rests, asks again and ranks
// nothing again (WN3's G3: all night at one spot). Planner-4 PW1 (PW.1): a plan whose best option was refused at its
// start or stalled counts the same (w7: bots that answered fallback_cannot_start all night were never counted), once
// per plan, on whichever path applied it (the idle step, a fallback's Take). The NO_OPTION_BOUND-th unstarted answer
// in a row and every one after it, until a goal or an interlude starts (StartActive), is fallback_no_option_stuck:
// from then on the goal model offers the stone home (AtBound, Goals::Situation::bound), and the fallback list leaves
// out rest unless the stone cools (BoundMoves). Late, failed, rejected, not ready neither count nor reset. Pure, O(1)
inline bool Unstarted(Fallback reason)
{
    return reason == Fallback::NoOption || reason == Fallback::CannotStart || reason == Fallback::Stalled;
}

inline Fallback BoundNoOption(BotGoals& goals, Fallback reason, std::uint8_t bound = NO_OPTION_BOUND)
{
    if (!Unstarted(reason))
        return reason;
    if (goals.noOptionRun < bound)
        ++goals.noOptionRun;
    return goals.noOptionRun >= bound ? Fallback::NoOptionStuck : reason;
}

// Planner-4 PW1: the bot is at or past the no-option bound; its next plan offers the stone home (on the map thread,
// copied into the job's situation). A test's shortbound passes a lower bound (planner-4 PW1b)
inline bool AtBound(BotGoals const& goals, std::uint8_t bound = NO_OPTION_BOUND) { return goals.noOptionRun >= bound; }

// Planner-4 PW1 (PW.1): past the bound the fallback leaves out rest (WN4: the bot walks on), but while the stone it
// goes home by cools the bot rests at its spot and takes the stone when ready (the fallback's asks, FallbackAskDue)
constexpr bool BoundMoves(Fallback reason, bool stoneCooling)
{
    return reason == Fallback::NoOptionStuck && !stoneCooling;
}

// The idle step fell back to the narrow pick: its status is a fallback until it ends (NoteStatusEnd)
inline void NoteFallback(BotGoals& goals, Fallback reason, std::uint32_t nowMs)
{
    goals.lastFallback = reason;
    goals.lastFallbackMs = nowMs;
    goals.inFallback = true;
}

// Planner-3 PV3 (PV.1): a bot in a fallback status asks for a plan once FALLBACK_ASK_MS passed since its last job
// went out (the planner's tick, O(1)), so the status ends at the first plan with an option that can start
// (OnFreshPlan: Take); FALLBACK_STATUS_MS stays the bound for a plan that does not come
constexpr bool FallbackAskDue(bool inFallback, std::uint32_t sinceSnapshotMs, std::uint32_t askMs = FALLBACK_ASK_MS)
{
    return inFallback && sinceSnapshotMs >= askMs;
}

// What a fresh plan does to the running status (3.5): nothing; a replan of the planner's goal (ReplanDecision);
// during a fallback status, the plan's best option that can start; or the adoption of a sickness rest. A goal-less
// status that is no fallback (a sickness rest, a command, a test's order) and an external goal stay; a sickness rest
// yields to a plan whose best option passed the sick gate (NR3, Ranked::sickGoal: an errand in the safe area, the
// bind, the stone in), and one the bot's own status started (sickRest: resting under resurrection sickness) becomes
// the SickWait goal of a plan that ranks a SickWait (AdoptsSickRest): the status runs on
enum class FreshPlan : std::uint8_t
{
    Keep,
    Replan,
    Take,
    Adopt
};

// Planner-4 PW4: where the plan ranks its SickWait (first when nothing is due, the fallback behind an errand the sick
// gate passed: NR.4); the options' count when it ranks none
inline std::size_t SickWaitIndex(Goals::Ranked const& ranked)
{
    auto const wait = std::find_if(ranked.options.begin(), ranked.options.end(), [](Goals::Option const& option)
                                   { return option.kind == Goals::GoalKind::SickWait; });
    return static_cast<std::size_t>(wait - ranked.options.begin());
}

// Planner-4 PW4: a sickness rest the bot's own status started becomes the plan's SickWait goal whenever the fresh plan
// starts nothing else (nothing is due, its first option cannot start, a replan stays): with the slot empty, or over
// the planner goal the sickness interrupted (a SickWait is an interlude: that goal goes on after the rest). Never over
// an external goal or a SickWait the slot holds, nor over the stone's errand, whose cast runs in a rest of its own that
// ends at the bind (PlannedEnd hearth_bind; PW1-PW4 review), never over a goal the plan has just started (`started`),
// never without sickness or in a status a switch may not cut
inline bool AdoptsSickRest(BotGoals const& goals, bool preemptible, bool sickRest, bool started = false)
{
    if (started || !sickRest || !preemptible || !goals.plan || !goals.plan->ranked.ok)
        return false;
    Active const& current = goals.slot.Query();
    if (current.Is() && (IsExternal(current.source) || current.kind == Goals::GoalKind::SickWait ||
                         Goals::HearthErrand(current.errand)))
        return false;
    return SickWaitIndex(goals.plan->ranked) < goals.plan->ranked.options.size();
}

// Planner-4 PW4: the adoption: the plan's SickWait holds the slot without a start (the rest runs already) and the
// no-option run ends; false when AdoptsSickRest says no
inline bool AdoptSickRest(BotGoals& goals, bool preemptible, bool sickRest, bool started, std::uint32_t nowMs)
{
    if (!AdoptsSickRest(goals, preemptible, sickRest, started))
        return false;
    goals.planUsed = true;
    goals.slot.Set(FromOption(goals.plan->ranked.options[SickWaitIndex(goals.plan->ranked)], Source::Planner, nowMs));
    goals.noOptionRun = 0;
    return true;
}

inline FreshPlan OnFreshPlan(BotGoals const& goals, bool preemptible, bool sickRest = false)
{
    Active const& current = goals.slot.Query();
    if (!preemptible || (current.Is() && IsExternal(current.source)))
        return FreshPlan::Keep;
    if (current.Is())
        return FreshPlan::Replan;
    if (!goals.plan || !goals.plan->ranked.ok)
        return FreshPlan::Keep;
    if (goals.inFallback || goals.plan->ranked.sickGoal)
        return FreshPlan::Take;
    return AdoptsSickRest(goals, preemptible, sickRest) ? FreshPlan::Adopt : FreshPlan::Keep;
}

// Groups-guilds WS20a (WS.78, WS.72): what a fresh plan may do to the running status (OnFreshPlan's `preemptible`). A
// quest order, a walk to a grind or a camp, a gather circuit, a rest, a wander and a fishing trip break for any switch;
// a trip, an objective's visit and an errand's walk only for the way to the meeting place of the party that seated the
// bot (planner-7 PX2b: an answer to an offer ends nothing) or to its guild's meeting (Goals::AwaitedLeads). That way
// waits, whatever runs, while the bot is aboard a ship, zeppelin or tram or holds a target: the errand's vendor or
// trainer, the quest order's (WS19b; here and not in ReplanDecision, where a forced option always breaks). Idle (the
// idle step applies the plan; CN.72: but a route goal whose start waits for this plan breaks for any switch, for no
// status runs that could meet the plan later), a flight master's trip and a join under way keep their status; guilds
// WGU3b: a member's way to its guild's meeting and its wait there (meets) are a join that ends for the way to its party
// as a trip does
enum class StatusYield : std::uint8_t
{
    Breaks,
    Keeps,
    KeepsTarget
};

struct StatusAtPlan
{
    std::uint32_t status{StatusEnd::STATUS_IDLE};
    bool joinLeads{false};     // Goals::AwaitedLeads
    bool aboard{false};        // on a transport
    bool targetInHand{false};  // the errand's vendor or trainer, the quest order's target
    bool wishGoes{false};      // groups-2 GR15: a company member's own need just went (CompanyRules::Passes)
    bool meets{false};         // the running join is the guild's meeting
    bool waits{false};         // idle, and the route goal's start waits for the plan (RouteWaits)
};

enum class StatusBreak : std::uint8_t
{
    Never,
    Any,
    Join  // the way to its party's meeting place or its guild's meeting
};

// One row per status, in StatusEnd's numbers
constexpr StatusBreak STATUS_BREAKS[] = {
    StatusBreak::Never,  // idle
    StatusBreak::Any,    // go grind
    StatusBreak::Any,    // go camp
    StatusBreak::Any,    // wander random
    StatusBreak::Any,    // wander npc
    StatusBreak::Any,    // do quest
    StatusBreak::Never,  // travel flight
    StatusBreak::Any,    // rest
    StatusBreak::Join,   // outdoor pvp: its way crosses zones and it dies there, so no change of situation ends it
    StatusBreak::Any,    // do gather
    StatusBreak::Join,   // travel
    StatusBreak::Join,   // errands
    StatusBreak::Any,    // do fish
    StatusBreak::Never   // do join
};
static_assert(sizeof(STATUS_BREAKS) / sizeof(STATUS_BREAKS[0]) == StatusEnd::STATUS_COUNT, "every status has a row");

inline StatusYield YieldAtPlan(StatusAtPlan const& at)
{
    StatusBreak const row = at.meets                              ? StatusBreak::Join
                            : at.waits                            ? StatusBreak::Any
                            : at.status < StatusEnd::STATUS_COUNT ? STATUS_BREAKS[at.status]
                                                                  : StatusBreak::Never;
    if (row == StatusBreak::Any)
        return at.joinLeads && (at.aboard || at.targetInHand) ? StatusYield::KeepsTarget : StatusYield::Breaks;
    // Groups-2 GR15: an own need's wish that just went yields as a leading Join (its errand is the member's interlude)
    if (row == StatusBreak::Never || !(at.joinLeads || at.wishGoes))
        return StatusYield::Keeps;
    return at.aboard || at.targetInHand ? StatusYield::KeepsTarget : StatusYield::Breaks;
}

// Groups-2 GR15 (GR.9, plan 3.5): a company member's leave is its wish to leave once going (CompanyRules::Leaves): the
// GroupLeave cause `wish`; nullptr: it stays
constexpr char const* WISH_LEAVE_CAUSE = "wish";

inline char const* CompanyLeaveCause(CompanyRules::Wish const& wish)
{
    return CompanyRules::Leaves(wish) ? WISH_LEAVE_CAUSE : nullptr;
}

// The bridge's goal orders (WT18a, BridgeGoals.h). The planner's goal and the bridge's own give way
constexpr std::array<char const*, 9> BRIDGE_REASONS = {
    "go_to", "quest", "errands", "set_hearth", "grind_here", "gather_here", "meet_at", "pause_plan", "resume_plan"};

inline char const* BridgeReason(BridgeOrder order)
{
    auto const index = static_cast<std::size_t>(order);
    return index < BRIDGE_REASONS.size() ? BRIDGE_REASONS[index] : "bridge";
}

// What an order meets in the bot, read on the world thread after the map join. The route is searched last, only for
// a trip every other check let through
struct BridgeFacts
{
    bool inScope{false};              // the planner saw the bot in scope, no real master, persistent
    Active current;                   // the goal in the slot
    bool placeKnown{false};           // a trip's place resolved
    bool there{false};                // the place is on the bot's map within GIVER_YARDS
    bool openWorld{true};             // the bot is not in an instance
    bool questInLog{false};           // the quest is in the log and has not failed
    bool canGrind{true};              // the bot is not resting (a town or an inn)
    bool canGather{false};            // herbalism or mining
    std::function<bool()> route;      // a route from the bot to the place exists
    bool groupHolds{false};           // CN.78: the bot plays in a questing group, whose plan is its route
    std::function<bool()> questWork;  // a route of the quest alone has something to go to (GoalRoute::WorksOnlyQuest)
};

// The plausibility gate's order (a quest order has OnlyQuestCheck): scope, the holder, then the order's own rule; Done
// lets the order through
inline BridgeAnswer BridgeCheck(BridgeOrder order, BridgeFacts const& facts)
{
    if (!facts.inScope)
        return BridgeAnswer::NotPlanner;
    switch (order)
    {
        case BridgeOrder::GoTo:
        case BridgeOrder::MeetAt:
            if (!facts.placeKnown)
                return BridgeAnswer::UnknownPlace;
            if (facts.there)
                return BridgeAnswer::AlreadyThere;
            if (!facts.openWorld)
                return BridgeAnswer::CannotNow;
            return facts.route && facts.route() ? BridgeAnswer::Done : BridgeAnswer::NoRoute;
        case BridgeOrder::GrindHere:
            if (!facts.openWorld)
                return BridgeAnswer::CannotNow;
            return facts.canGrind ? BridgeAnswer::Done : BridgeAnswer::NothingHere;
        case BridgeOrder::GatherHere:
            if (!facts.openWorld)
                return BridgeAnswer::CannotNow;
            return facts.canGather ? BridgeAnswer::Done : BridgeAnswer::NothingHere;
        default:
            return BridgeAnswer::Done;
    }
}

// The goal an order sets (none for a pause or a resume; a quest order's is OnlyQuestGoal): here is the bot's position,
// at a trip's resolved place
inline Active BridgeGoalFor(BridgeOrder order, Place const& here, Place const& at, std::uint32_t nowMs)
{
    Active goal;
    goal.source = Source::Bridge;
    goal.reason = BridgeReason(order);
    goal.place = here;
    goal.startedMs = nowMs;
    switch (order)
    {
        case BridgeOrder::GoTo:
        case BridgeOrder::MeetAt:
            goal.kind = Goals::GoalKind::TravelElsewhere;
            goal.place = at;
            break;
        case BridgeOrder::Errands:
            goal.kind = Goals::GoalKind::Errand;
            break;
        case BridgeOrder::SetHearth:
            goal.kind = Goals::GoalKind::Hearth;
            break;
        case BridgeOrder::GrindHere:
            goal.kind = Goals::GoalKind::Grind;
            break;
        case BridgeOrder::GatherHere:
            goal.kind = Goals::GoalKind::Gather;
            break;
        default:
            break;
    }
    return goal;
}

// A bridge order its executor refused: an interlude (errands, set-hearth) finds nothing to do here, any other fails
inline BridgeAnswer BridgeRefused(BridgeOrder order)
{
    return order == BridgeOrder::Errands || order == BridgeOrder::SetHearth ? BridgeAnswer::NothingHere
                                                                            : BridgeAnswer::Failed;
}

// A started bridge goal takes the slot and a pause ends. False (nothing changed) when the slot refuses it
inline bool TakeBridgeGoal(BotGoals& goals, Active goal)
{
    if (!goals.slot.Set(std::move(goal)))
        return false;
    goals.paused = false;
    goals.stayPause = false;
    return true;
}

// CN.74, CN.78: whether the bot may be told to do the quest alone. The rules are every quest's, so what the route would
// refuse (given up, red, elite, on another map) fails here; the listing is read last
inline BridgeAnswer OnlyQuestCheck(BridgeFacts const& facts)
{
    if (!facts.inScope)
        return BridgeAnswer::NotPlanner;
    if (facts.groupHolds)
        return BridgeAnswer::GoalHeld;
    if (!facts.questInLog)
        return BridgeAnswer::NoSuchQuest;
    return facts.questWork && facts.questWork() ? BridgeAnswer::Done : BridgeAnswer::Failed;
}

// CN.74: the goal of "do this quest": a route goal on the bot's own map (target 0) that holds the quest alone
inline Active OnlyQuestGoal(std::uint32_t quest, Place const& here, std::uint32_t nowMs)
{
    Active goal;
    goal.source = Source::Bridge;
    goal.kind = Goals::GoalKind::Quest;
    goal.targetType = Goals::TargetType::Route;
    goal.reason = BridgeReason(BridgeOrder::Quest);
    goal.place = here;
    goal.startedMs = nowMs;
    goal.onlyQuest = quest;
    return goal;
}

// CN.74: the goal takes the slot and its run begins without an order: the held plan was made for other goals, so the
// first order comes from the plan the caller asks for (WaitsForPlan, AdvanceRoute). The goal before it ends as at any
// goal's start (StartActive). `facts.key`: the goal's (GoalKey)
inline void StartOnlyQuest(BotGoals& goals, Active goal, StartFacts const& facts)
{
    EndRun(goals, facts.log, facts.xp, facts.gameMs, facts.level, facts.gain);
    BeginRun(goals, facts.key, facts.log, facts.xp);
    goals.run.kind = goal.kind;
    goals.run.startGain = facts.gain;
    goals.noOptionRun = 0;
    goals.heldAsk.reset();
    EndPlanWait(goals);
    TakeBridgeGoal(goals, std::move(goal));
}

// Pause ends the goal in the slot without a stall and holds the plan; Resume ends a pause and a bridge goal and asks
// for a fresh plan. True when the bot's current executor must stop
inline bool BridgePause(BotGoals& goals, bool pause, std::uint32_t nowMs)
{
    Active const& current = goals.slot.Query();
    bool const bridgeGoal = current.Is() && current.source == Source::Bridge;
    if (pause || bridgeGoal)
    {
        goals.slot.Cancel(Source::Bridge);
        goals.run.running = false;
    }
    // A pause_plan told to a waiting bot keeps the stay's pause: the wait holds until the next order (GC.23)
    goals.stayPause = pause && goals.stayPause;
    goals.paused = pause;
    goals.pausedMs = pause ? nowMs : 0;
    goals.situationChanged = goals.situationChanged || !pause;
    return pause || bridgeGoal;
}

// An idle bot's plan is still paused. A stay's pause lasts while the bot stays (stays: it has the strategy "stay");
// any other pause older than PAUSE_MS ends here
inline bool StillPaused(BotGoals& goals, std::uint32_t nowMs, bool stays)
{
    if (goals.paused && (goals.stayPause ? stays : nowMs - goals.pausedMs < PAUSE_MS))
        return true;
    goals.paused = false;
    goals.stayPause = false;
    return false;
}

// GC25: the stay is over. Only its own pause ends, and no goal is touched: the order that ended the stay may have set
// one
inline void EndStayPause(BotGoals& goals)
{
    if (!goals.stayPause)
        return;
    goals.stayPause = false;
    goals.paused = false;
    goals.situationChanged = true;
}

// GC.24: a wait asked from the bot's group ends when the asker is offline or gone from it; any other lasts PAUSE_MS.
// leaves: the bot's dungeon party is on its way out, which ends every wait (groups-4 GD.2)
inline bool StayOver(bool shared, bool askerWith, std::uint32_t sinceMs, std::uint32_t nowMs, bool leaves = false)
{
    return leaves || (shared ? !askerWith : nowMs - sinceMs >= PAUSE_MS);
}

// Groups-4 GD.1: whether a call ("follow", "come to me") ends the wait at once, wherever it is said and however far the
// caller is: the freed bot walks after its party. Whether it may make a trip is BridgeCheck's matter. callerWith: the
// caller is in the bot's group and on its map
constexpr bool CallEndsStay(bool waits, bool callerWith) { return waits && callerWith; }
static_assert(CallEndsStay(true, true) && !CallEndsStay(false, true) && !CallEndsStay(true, false),
              "a call of the bot's own group and map ends a wait, and nothing else does");

// The published view no longer shows the bot's slot or pause: a goal's end or a pause's end publishes at the next
// idle, also when the bot then waits for its plan (a wait publishes nothing until the job's answer)
inline bool ViewStale(BotGoals const& goals)
{
    return goals.slot.Changes() != goals.publishedChanges || goals.paused != goals.publishedPaused;
}

// The view of this slot and pause is published
inline void MarkPublished(BotGoals& goals)
{
    goals.publishedChanges = goals.slot.Changes();
    goals.publishedPaused = goals.paused;
}
}  // namespace Planner::GoalApply

#endif
