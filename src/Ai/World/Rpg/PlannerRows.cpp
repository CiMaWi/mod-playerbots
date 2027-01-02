/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AiObjectContext.h"
#include "BankMailState.h"
#include "BlockedWayRules.h"
#include "BotTravel.h"
#include "ClassQuestRules.h"
#include "CompanyWishes.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FailedAttemptRules.h"
#include "FriendMgr.h"
#include "GameTime.h"
#include "GoalInterface.h"
#include "GoalModelLog.h"
#include "GroupPurposeMgr.h"
#include "InventorySlots.h"
#include "ItemAnswerLive.h"
#include "ItemUsageValue.h"
#include "Log.h"
#include "NewRpgInternal.h"
#include "NodeOffers.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerRouteCost.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestGroupRules.h"
#include "QuestIndex.h"
#include "QuestLogWalk.h"
#include "SessionRules.h"
#include "SkillPathLive.h"
#include "StrengthBuy.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "WorldLog.h"
#include "WorldTravelConfig.h"

namespace Planner
{
// Planner-4 PW1b: a test's shortbound (TestConstraints) puts the no-option bound's count and its fallback's clocks at
// seconds, so a case sees the stone home within a minute; every other bot keeps GoalApply's tuning values
std::uint8_t NoOptionBoundOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_ANSWERS : GoalApply::NO_OPTION_BOUND;
}

std::uint32_t FallbackAskMsOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_ASK_MS : GoalApply::FALLBACK_ASK_MS;
}

std::uint32_t FallbackStatusMsOf(TestConstraints::Set tests)
{
    return TestConstraints::BoundShortened(tests) ? TestConstraints::SHORT_BOUND_FALLBACK_MS
                                                  : GoalApply::FALLBACK_STATUS_MS;
}

std::atomic<uint64> snapshotsBuilt{0};
std::atomic<uint64> pendingLost{0};  // jobs out longer than RESULT_KEEP_MS that left no result: failed
RouteCostTotals routeCosts;          // every goals job's route cost (JobTravel)
// A job this long is counted, and nothing ends it: the nights show first what a time limit would cut
constexpr std::uint64_t SLOW_JOB_US = 1000000;
std::atomic<uint64> slowJobs{0};
std::array<std::atomic<uint64>, static_cast<std::size_t>(AskClass::Count)> asks{};
std::atomic<uint64> asksSpare{0};
std::atomic<uint64> asksHeld{0};  // planner PN24: status ends whose ask the route held (GoalApply::StatusEndAsks)

// A count's PerfMonitor row (its calls are the count), for the nights
void CountRow(char const* name)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, name))
        row->Record(0);
}

// On a worker: PerfMonitor rows record from any thread (one shard per thread)
void RecordPerf(std::uint64_t computeUs, std::uint64_t waitUs)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner job"))
        row->Record(computeUs);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner queue wait"))
        row->Record(waitUs);
    if (computeUs < SLOW_JOB_US)
        return;
    slowJobs.fetch_add(1, std::memory_order_relaxed);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner job over 1 s"))
        row->Record(computeUs);
}

// Groups-guilds WS16d-1 (WS.40): a danger entry's row, `quest_field danger_mark` (written; reason the order's word) or
// `danger_clear` (reason FailureBook::Ended::why; WS20e: `evicted`, pushed out of the book); value the node,
// alternatives the fight's strength in ordinary creatures and the level it was judged at (WS20e2: the mark's own row,
// NoteDangerJudged, adds `own`)
void LogDanger(Player* bot, std::string_view choice, std::string_view reason, DangerNode const& entry)
{
    constexpr float PER_CREATURE = 1000.0f;
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::QuestField, choice, reason, static_cast<float>(entry.node),
        {{"strength", static_cast<float>(entry.strength) / PER_CREATURE}, {"level", static_cast<float>(entry.level)}});
}

// The book of failures' clock
std::uint64_t GameMs() { return GameTime::GetGameTime().count() * 1000ULL; }

namespace
{
constexpr float MS_PER_MINUTE = 60000.0f;

// Awareness-7 AZ13 (AZ.6): the row of a creature's mark, `quest_field creature_mark` (written; reason killed or shut)
// or `creature_clear` (reason FailureBook::Ended::why); value the creature's entry, alternatives the level, the
// minutes of the pause as written and how many nodes it names, ref a quest of the order that wrote it
void LogCreature(Player* bot, std::string_view choice, std::string_view reason, FailureBook::Entry const& entry)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, choice, reason,
                       static_cast<float>(FailureBook::CreatureOf(entry.subject)),
                       {{"level", static_cast<float>(entry.level)},
                        {"pause_min", static_cast<float>(entry.pauseMs) / MS_PER_MINUTE},
                        {"nodes", static_cast<float>(entry.nodes.size())}},
                       entry.quests.empty() ? 0 : entry.quests.front());
}

// Awareness-8 BA12: a node the creature's mark closes from now on, `quest_field creature_node`; value the node,
// alternatives the minutes the mark still holds and whether the node joined a mark that held already, ref the creature
void LogCreatureNode(Player* bot, std::string_view reason, FailureBook::Entry const& entry, uint32 node, bool joined)
{
    std::uint64_t const now = GameMs();
    std::uint64_t const leftMs = entry.untilMs > now ? entry.untilMs - now : 0;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "creature_node", reason, static_cast<float>(node),
                       {{"left_min", static_cast<float>(leftMs) / MS_PER_MINUTE}, {"joined", joined ? 1.0f : 0.0f}},
                       FailureBook::CreatureOf(entry.subject));
}
}  // namespace

void LogCreatureMarks(Player* bot, GoalApply::BotGoals const& goals, std::string_view reason,
                      std::vector<GoalApply::Marked> const& marked)
{
    for (GoalApply::Marked const& one : marked)
    {
        FailureBook::Entry const* const entry =
            FailureBook::LiveOf(goals.failures, FailureBook::CreatureSubject(one.creature),
                                FailureBook::Cause::CreatureThere, bot->GetLevel(), GameMs());
        if (!entry)
            continue;
        if (one.joined)  // the newest node (FailureBook::JoinMark)
        {
            LogCreatureNode(bot, reason, *entry, entry->nodes.back(), true);
            continue;
        }
        LogCreature(bot, "creature_mark", reason, *entry);
        for (uint32 const node : entry->nodes)
            LogCreatureNode(bot, reason, *entry, node, false);
    }
}

// The credits since the last call, the quests that left the log and the entries that ended, a judged danger's and a
// creature's mark's with a row:
// before the book is read, and around each write to it (FailureBook::ReadProgress)
void SettleFailures(Player* bot, GoalApply::BotGoals& goals)
{
    if (FailureBook::Empty(goals.failures) && goals.cleared.empty())
        return;
    std::uint64_t const now = GameMs();
    FailureBook::ReadProgress(
        goals.failures, [bot](uint32 quest)
        { return InLog(bot, quest) ? std::optional(NewRpgInternal::QuestProgress(bot, quest)) : std::nullopt; }, now);
    GoalApply::NoteEnded(goals, bot->GetLevel(), now);
    for (FailureBook::Ended const& cleared : std::exchange(goals.cleared, {}))
        if (cleared.entry.cause == FailureBook::Cause::CreatureThere)
            LogCreature(bot, "creature_clear", cleared.why, cleared.entry);
        else
            LogDanger(bot, "danger_clear", cleared.why, GoalApply::DangerOf(cleared.entry));
}

NodeMemory NodesNow(Player* bot, GoalApply::BotGoals& goals)
{
    SettleFailures(bot, goals);
    return GoalApply::RememberedNodes(goals, bot->GetLevel(), GameMs(), getMSTime());
}

FailureBook::RefusedQuests QuestsNow(Player* bot, GoalApply::BotGoals& goals)
{
    SettleFailures(bot, goals);
    FailureBook::RefusedQuests refused = FailureBook::QuestsRefused(
        goals.failures, bot->GetLevel(),
        [bot](uint32 quest) { return bot->GetQuestStatus(quest) == QUEST_STATUS_COMPLETE; },
        [bot](uint32 quest) { return InLog(bot, quest); }, GameMs());
    // Nor is a quest handed in at a dead ender while the bot has no item to revive it: its partner quest goes first
    if (std::shared_ptr<QuestIndex const> const index = Quests())
        for (QuestCall const& call : index->calls)
            if (call.revives && bot->GetQuestStatus(call.quest) == QUEST_STATUS_COMPLETE &&
                index->LacksReviver(call.quest, [bot](std::uint32_t item) { return bot->HasItemCount(item); }))
            {
                auto const at = std::lower_bound(refused.held.begin(), refused.held.end(), call.quest);
                if (at == refused.held.end() || *at != call.quest)
                    refused.held.insert(at, call.quest);
            }
    return refused;
}

std::vector<uint32> CompanyQuests(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!botAI->planner.goals || !bot)
        return {};
    return FailureBook::CompanyQuests(
        botAI->planner.goals->failures, bot->GetLevel(),
        [bot](uint32 quest) { return bot->GetQuestStatus(quest) != QUEST_STATUS_INCOMPLETE; }, GameMs());
}

GoalApply::FailedAt FailedNow(Player* bot) { return {LogNow(bot), getMSTime(), GameMs(), bot->GetLevel()}; }

GoalApply::ErrandAt ErrandNow(Player* bot) { return {GameMs(), bot->GetLevel(), bot->GetMoney()}; }

// CN.40: a place not reached is left as long as travel refuses it, when travel has an entry for it. Planner-8 PQ14b
// (PQ.10): one whose walk was given up at a creature (at.wayBlocked) also until travel's entry for that way ends, one
// written within the last `ranMs` (the order's time); a walk without a trip wrote none, only the creature's note
void TravelsEnd(PlayerbotAI* botAI, QuestOrder const& order, GoalApply::FailedAt& at, uint32 ranMs)
{
    ::FailedAttempts::Record const& record = botAI->GetTravel().Failures();
    std::optional<uint32> leftMs =
        ::FailedAttempts::PlaceRefusedMs(record, {order.mapId, order.x, order.y, order.z}, at.nowMs);
    if (at.wayBlocked)
        leftMs = std::max(leftMs.value_or(0),
                          ::FailedAttempts::WayBlockedMs(record, at.nowMs, ranMs).value_or(BlockedWay::NOTE_MS));
    if (leftMs)
        at.endsMs = at.gameMs + *leftMs;
}

Place PlaceOf(Player* bot) { return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}; }

std::atomic<uint64> goalsApplied{0};      // a new goal started from a plan
std::atomic<uint64> goalsContinued{0};    // the route's next order started from the same plan
std::atomic<uint64> goalsResumed{0};      // an interlude ended and the goal it interrupted went on
std::atomic<uint64> goalSwitches{0};      // a replan left the current goal
std::atomic<uint64> planWaits{0};         // idle stretches that waited for a coming plan
std::atomic<uint64> scopeRefused{0};      // a bot found out of scope right before its job
std::atomic<uint64> stalledSkips{0};      // an option not started: its key stalled (GoalApply::MayStart)
std::atomic<uint64> switchNotStarted{0};  // a switch or a fallback's plan started nothing: no executor, stall, refusal
std::atomic<uint64> retrySkips{0};        // an interlude passed over: it failed a while ago (GoalApply::ErrandWaits)
std::array<std::atomic<uint64>, static_cast<std::size_t>(GoalApply::Fallback::Count)> fallbacks{};

std::mutex viewsMutex;
std::unordered_map<uint64, GoalView> views;  // by raw guid; a bot's entry is replaced, never erased (bounded)

// The scope right now: the bot keeps its possessions (no master at a game client)
bool InScopeNow(PlayerbotAI* botAI) { return botAI->KeepsPossessions(); }

// The stall EndRun or a refused start (StartActive) just recorded, if any: its one event row
void NoteStalled(Player* bot, GoalApply::BotGoals& goals)
{
    std::optional<GoalApply::StallRow> const row = std::exchange(goals.stallRow, std::nullopt);
    if (!row)
        return;
    std::string const src = row->refused  ? "refused"
                            : row->judged ? std::string(StatusEnd::Word(row->outcome)) + "/" + row->note
                                          : "none";
    EventLog::Emit(bot, EventLog::EventType::GoalStalled, src.c_str(), static_cast<uint32>(row->kind), row->node);
    // A case bot's trace (WT63e)
    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot); botAI && TestProbe::On(botAI->testConstraints))
        LOG_INFO("playerbots", "[Probe] {} stalled kind {} last {}", bot->GetName(), static_cast<int>(row->kind), src);
}

// A switch that started nothing ended nothing: counted, and one event row. A refused start names its path (planner-4
// PW1: refused_<path>, the amount its executor)
void NoteNotStarted(Player* bot, GoalApply::StartResult result, Goals::GoalKind kind, GoalApply::NotStarted const& why)
{
    switchNotStarted.fetch_add(1, std::memory_order_relaxed);
    bool const refused = kind != Goals::GoalKind::None && result == GoalApply::StartResult::Refused;
    EventLog::Emit(bot, EventLog::EventType::SwitchNotStarted, GoalApply::NotStartedWord(result, kind, why.path),
                   static_cast<uint32>(kind), refused ? static_cast<int64>(why.executor) : 0);
}

// An interlude ended and the goal it interrupted could not go on: why (no executor, refused) and its kind; the amount
// is 0 (it was 1 for a goal of another circuit than the newest plan's, before questing-3 QT6b)
void NoteResumeNotStarted(Player* bot, GoalApply::Active const& goal, GoalApply::Executor executor)
{
    char const* const word = executor == GoalApply::Executor::None ? "no_executor" : "refused";
    EventLog::Emit(bot, EventLog::EventType::ResumeNotStarted, word, static_cast<uint32>(goal.kind), 0);
}

std::string ChoiceOf(GoalApply::Active const& goal)
{
    Goals::Option option;
    option.kind = goal.kind;
    option.target = goal.target;
    option.targetType = goal.targetType;
    return Goals::ChoiceWord(option);
}

void Publish(Player* bot, GoalApply::BotGoals& goals)
{
    GoalApply::MarkPublished(goals);
    GoalView view;
    view.goal = goals.slot.Query();
    view.plan = goals.plan;
    if (goals.plan)
    {
        Goals::Ranked const& ranked = goals.plan->ranked;
        for (Goals::Option const& option : ranked.options)
            view.options.push_back({Goals::ChoiceWord(option), option.valuePerMinute, option.minutes, option.reason});
        view.failure = ranked.ok ? std::string() : ranked.failure;
    }
    view.planMs = goals.planMs;
    view.jobOut = goals.jobOut;
    view.lastFallback = goals.lastFallback;
    view.lastFallbackMs = goals.lastFallbackMs;
    view.paused = goals.paused;
    std::lock_guard<std::mutex> lock(viewsMutex);
    views[bot->GetGUID().GetRawValue()] = std::move(view);
}

GoalApply::BotGoals& GoalsOf(PlayerbotAI* botAI, Player* bot)
{
    std::shared_ptr<GoalApply::BotGoals>& goals = botAI->planner.goals;
    if (!goals)
    {
        goals = std::make_shared<GoalApply::BotGoals>();
        // The bag edge's first look is the goals' birth: a capacity first seen by the errand trigger (every 30 s)
        // after a change would be taken as the start and the change never reach the planner (WT63c, lab14 seed
        // 75779019: the bags lost 22 s after a test's release went unseen for five minutes)
        goals->bagSlotsSeen = static_cast<uint16>(BagSlots(bot));
        Publish(bot, *goals);
    }
    return *goals;
}

WorldPosition PositionOf(Place const& place) { return WorldPosition(place.map, place.x, place.y, place.z); }

bool Placed(Player* bot, Place const& place, bool sameMap)
{
    return Goals::Finite(place) && (place.x != 0.0f || place.y != 0.0f) && (!sameMap || place.map == bot->GetMapId());
}

// The quest log and level now (GoalApply::LogSignature): at most 25 slots and their item counts, read once per plan
// applied and when a goal ends
uint64 LogNow(Player* bot)
{
    std::vector<QuestSlot> quests;
    quests.reserve(bot->GetQuestLogSize());
    FillSlots(bot, quests);
    std::vector<uint16> items;
    items.reserve(quests.size() * (QUEST_ITEMS + QUEST_FETCHES));
    for (QuestSlot const& slot : quests)
        items.insert(items.end(), slot.items.begin(), slot.items.end());
    return GoalApply::LogSignature(quests, bot->GetLevel(), items);
}

GoalApply::BotSpot SpotOf(Player* bot) { return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()}; }

// Planner-2 PT4 (PT.1): a far move's ready hand-ins, once at its goal's first start: `move leaves`, value the move's
// worth per minute, alternatives the hand-ins taken (stops before the trip), left, and left though they would pay
// (worth at least the minutes' worth at the move's rate: 0 by the rule; night check
// far_moves_leaving_paying_hand_ins), ref the far node. Then one `move taken` or `move left` row per hand-in: value
// its worth, alternatives the minutes its stop adds, their worth at the move's rate and 1 when its ender went
// unsearched (the minutes then only the least), ref the quest
void LogFarMove(Player* bot, Goals::RoutePlan const* route, uint32 node)
{
    if (!route)
        return;
    float const rate = route->move.perMinute;
    float taken = 0.0f;
    float left = 0.0f;
    float pays = 0.0f;
    for (FarHandIn const& handIn : route->handIns)
    {
        taken += handIn.taken ? 1.0f : 0.0f;
        left += handIn.taken ? 0.0f : 1.0f;
        pays += !handIn.taken && !handIn.unpriced && handIn.worth >= rate * handIn.minutes ? 1.0f : 0.0f;
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "leaves", rate,
                       {{"taken", taken}, {"left", left}, {"left_pays", pays}}, node);
    for (FarHandIn const& handIn : route->handIns)
    {
        char const* const reason = handIn.taken ? "taken" : "left";
        float const unpriced = handIn.unpriced ? 1.0f : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", reason, handIn.worth,
                           {{"minutes", handIn.minutes}, {"cost", rate * handIn.minutes}, {"unpriced", unpriced}},
                           handIn.quest);
    }
}

// The plan's estimate of a gather circuit or fishing trip, written beside its start row (professions WR25a): value the
// minutes the plan gave it (a circuit: its laps' minutes; a trip: the walk and its time at the water), alternatives the
// takes expected in them (a node harvested, a creature killed, a fish caught), the units those give and the fight
// minutes of the kills; ref the goal's target as the start row's. A session then holds plan and outcome side by side.
// The takes' name says the rate's source (WPC13b): `takes_observed` when the minutes per take were observed, else
// `takes` (the static rule)
void NoteEstimate(Player* bot, Professions::Reason way, GoalApply::Active const& goal)
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Estimate), Professions::ReasonWord(way),
                       goal.minutes,
                       {{goal.observed ? "takes_observed" : "takes", goal.takes},
                        {"units", goal.units},
                        {"fight_minutes", goal.fightMinutes}},
                       goal.target);
}

// The goal row, then one `quest_field option` row per route option of the ranking (questing-3 QT3c). A variation
// (questing-4 QU37c) writes its own goal row, with the draw's seed
void LogGoal(Player* bot, Goals::Ranked const& ranked, Goals::RoutePlan const& route, Goals::Option const* variation,
             uint32 seed)
{
    if (!WorldLog::Active())
        return;
    // Planner-4 PW8: one goal row per bot and update (GoalApply::TakeGoalRow); the doubled start's second row is none
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
        botAI && botAI->planner.goals && !GoalApply::TakeGoalRow(*botAI->planner.goals, WorldLog::NowMs()))
        return;
    for (GoalLog::Row const& row : variation ? GoalLog::VariationRows(ranked, *variation, seed) : GoalLog::Rows(ranked))
    {
        WorldLogFormat::Alternatives alternatives;
        for (GoalLog::Alt const& alt : row.alternatives)
            alternatives.Add({alt.choice, alt.value});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Goal, row.choice, row.reason, row.value, alternatives,
                           row.ref);
    }
    for (GoalLog::OptionRow const& row : GoalLog::RouteOptionRows(ranked, route, bot->getRace(), bot->GetLevel()))
    {
        WorldLogFormat::Alternatives figures;
        for (GoalLog::Alt const& figure : row.figures)
            figures.Add({figure.choice, figure.value});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "option", row.word, row.value, figures,
                           row.zone);
    }
}

// Strength (SG6, PLAN 3.3): the checkpoint's choice, one row by the plan that decides at the checkpoint (a Keep leaves
// the moment and the row to the next plan; SG7: a plan asked before the checkpoint made no choice, writes none and
// leaves the strength flag to the next plan). Choice the remedy or none, reason holds or why none (fine, no_remedy,
// bound, not_again), value the sum; the part with its lag, its level word with its price, and the minutes the earning
// or the way takes (Dungeons-2 WE9: for the choice `dungeon` the party's minutes), or for a trainer or riding visit
// (SG7, the SG6 review's note 2) `offered` 1 when the plan marked a trip for it, 0 when the needs made none due
void LogStrength(Player* bot, GoalApply::BotGoals const& goals)
{
    if (!goals.strengthDue || !goals.plan || !goals.plan->strengthAsked || !goals.plan->ranked.strength ||
        !WorldLog::Active())
        return;
    Goals::StrengthPlan const& plan = *goals.plan->ranked.strength;
    Strength::Choice const& choice = plan.choice;
    WorldLogFormat::Alternatives alternatives;
    if (choice.part)
    {
        alternatives.Add({Strength::PartWord(*choice.part), choice.lag});
        alternatives.Add(
            {Strength::LevelWord(Strength::LevelOf(*choice.part, plan.parts)), static_cast<float>(choice.cost)});
        if (choice.remedy == Strength::Remedy::Train || choice.remedy == Strength::Remedy::Ride)
        {
            std::vector<Goals::Option> const& options = goals.plan->ranked.options;
            bool const offered = std::any_of(options.begin(), options.end(),
                                             [](Goals::Option const& option) { return option.strength; });
            alternatives.Add({"offered", offered ? 1.0f : 0.0f});
        }
        else
            alternatives.Add({"minutes", choice.minutes});
    }
    // SG8 (SG.9): an earning without a circuit is not started; the row says so in place of holds
    std::string_view const reason = choice.remedy == Strength::Remedy::Earn && goals.plan->earnStops.empty()
                                        ? Strength::EarnEndWord(Strength::EarnEnd::NoCircuit)
                                        : Strength::ReasonWord(choice.reason);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Strength, Strength::RemedyWord(choice.remedy), reason,
                       static_cast<float>(choice.sum), alternatives);
}

namespace
{
// Profession coverage WPC29 (WPC.22): the session's rows, `profession` `session`. At a checkpoint's decision without
// a session (a bot holding a profession): reason why none (SessionRules::ReasonWord), value the largest lag,
// alternatives that line's skill and reference, ref its skill line (WPC29f). At its
// start: reason lag or due, value the lag, alternatives the skill, its reference, the minutes it may run (working time
// and walk) and its kind (lap, fish or craft) with the walk's minutes, and for a catch-up trip (economy EC6b) its
// `zone` (the lap's walk is then the trip's travel minutes); ref the skill line. At its end: reason the end
// (GoalApply::SessionEndWord), value the skill points gained, alternatives the minutes it ran and the lag it was for;
// ref the skill line
constexpr char const* SESSION_WORD = "session";
}  // namespace

double SessionMinutes(GoalApply::SessionRun const& run)
{
    return static_cast<double>(getMSTimeDiff(run.startedMs, getMSTime())) /
           static_cast<double>(MINUTE * IN_MILLISECONDS);
}

namespace
{
void LogSession(Player* bot, GoalApply::BotGoals const& goals)
{
    if (!goals.sessionDue || !goals.plan || !goals.plan->sessionAsked || !goals.plan->ranked.session ||
        !WorldLog::Active())
        return;
    Goals::SessionPlan const& plan = *goals.plan->ranked.session;
    if (plan.verdict.chosen || !plan.held)
        return;
    // WPC29f: the row's line is the held profession with the largest lag (the first held at none), with its skill and
    // reference from the plan's path, so a report reads a reference for every holder
    SessionRules::SkillState const* about = nullptr;
    if (goals.path)
        for (SessionRules::SkillState const& state : goals.path->session)
            if (!about ||
                SessionRules::Lag(state.reference, state.value) > SessionRules::Lag(about->reference, about->value))
                about = &state;
    WorldLogFormat::Alternatives alternatives;
    if (about)
    {
        alternatives.Add({"skill", static_cast<float>(about->value)});
        alternatives.Add({"reference", static_cast<float>(about->reference)});
    }
    // EC2: with no session possible or none giving a point, per kind the cause code (SessionRules::Cause)
    if (plan.verdict.reason == SessionRules::Reason::NothingPossible ||
        plan.verdict.reason == SessionRules::Reason::NoPoint)
        for (std::size_t kind = 0; kind < SessionRules::KIND_COUNT; ++kind)
            alternatives.Add({SessionRules::KindWord(static_cast<SessionRules::SessionKind>(kind)),
                              static_cast<float>(plan.verdict.cause[kind])});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD,
                       SessionRules::ReasonWord(plan.verdict.reason), static_cast<float>(plan.verdict.lag),
                       alternatives, about ? about->skill : 0);
}
}  // namespace

void LogSessionStart(Player* bot, GoalApply::SessionRun const& run, Goals::SessionPlan const& plan)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"skill", static_cast<float>(run.startValue)});
    alternatives.Add({"reference", static_cast<float>(run.reference)});
    alternatives.Add({"minutes", static_cast<float>(run.minutes)});
    alternatives.Add({SessionRules::KindWord(run.kind), static_cast<float>(plan.chosen.walkMinutes)});
    if (plan.chosen.zone)
        alternatives.Add({"zone", static_cast<float>(plan.chosen.zone)});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD,
                       SessionRules::ReasonWord(plan.verdict.reason), static_cast<float>(plan.verdict.lag),
                       alternatives, run.skill);
}

void LogSessionEnd(PlayerbotAI* botAI, GoalApply::SessionRun const& run, GoalApply::SessionEnd end)
{
    if (!WorldLog::Active())
        return;
    Player* bot = botAI->GetBot();
    uint32 const value = bot->GetSkillValue(run.skill);
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"minutes", static_cast<float>(SessionMinutes(run))});
    alternatives.Add({"lag", static_cast<float>(SessionRules::Lag(run.reference, run.startValue))});
    // Economy EC57: a replaced gather session: what the plan that replaced it had for it, 1 when its option was ranked
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    if (end == GoalApply::SessionEnd::Replaced && goals && goals->plan && run.goal.kind == Goals::GoalKind::Gather)
    {
        std::vector<Goals::Option> const& ranked = goals->plan->ranked.options;
        bool const holds = std::any_of(ranked.begin(), ranked.end(),
                                       [&run](Goals::Option const& option)
                                       {
                                           return Goals::SessionHolds(run.goal, option.kind, option.target,
                                                                      option.gatherLine, option.gatherZone);
                                       });
        alternatives.Add(
            {Goals::SESSION_OFFER_WORDS[static_cast<std::size_t>(goals->plan->sessionOffer)], holds ? 1.0f : 0.0f});
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, SESSION_WORD, GoalApply::SessionEndWord(end),
                       value > run.startValue ? static_cast<float>(value - run.startValue) : 0.0f, alternatives,
                       run.skill);
}

// A plan decides (a Take, a Replan, the idle step's full choice): its moments are spent, and the strength flag when
// the plan made the checkpoint's choice; a plan asked before the checkpoint asks the next one, which makes it (SG7).
// The session's flag the same way (WPC29), its no-session row written by the plan that decides
void SpendPlanMoments(PlayerbotAI* botAI, GoalApply::BotGoals& goals)
{
    GoalApply::SpendMoments(goals);
    if (GoalApply::SpendStrength(goals))
        botAI->planner.AskPlan(ASK_SITUATION, Asker::PlanMoment);
    LogSession(botAI->GetBot(), goals);
    if (GoalApply::SpendSession(goals))
        botAI->planner.AskPlan(ASK_SITUATION, Asker::PlanMoment);
}

// Strength SG8 (PLAN 3.6): the minutes an earning has run (its scope's clock: the start 0, a test's age before it)
double EarnMinutes(GoalApply::StrengthRun const& run)
{
    return static_cast<double>(getMSTimeDiff(run.startedMs, getMSTime())) /
           static_cast<double>(MINUTE * IN_MILLISECONDS);
}

// The earning's progress now (PLAN 3.6): the purse its part pays from, and what the goods the bot would sell fetch
// (its item usage: an auction good at the better of a vendor's price and a listing's proceeds, a vendor good at the
// vendor's price). Of a bot that keeps its possessions, only the units the item answer lets a seller take
// (KeptInBags). Map thread; a pass over the bags and bank, no query: at a lap's end and the earning's end only
double EarnProgress(PlayerbotAI* botAI, GoalApply::EarnRun const& earn)
{
    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    Market::View const market = MarketView();
    double goods = 0.0;
    std::optional<ItemAnswer::LiveReader> reader;
    if (botAI->KeepsPossessions())
        reader.emplace(botAI);
    // Of each item, the units a seller may still take
    std::map<ItemAnswer::ItemKey, uint32> open;
    for (ItemUsage const usage : {ITEM_USAGE_VENDOR, ITEM_USAGE_AH})
        for (Item* item :
             AI_VALUE2(std::vector<Item*>, "inventory items", "usage " + std::to_string(static_cast<uint32>(usage))))
        {
            ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
            if (!proto || !WorldTravel::InGeneralSlot(bot, item))
                continue;
            double const each = usage == ITEM_USAGE_AH ? market.SaleOf(proto->ItemId, proto->SellPrice)
                                                       : static_cast<double>(proto->SellPrice);
            uint32 units = item->GetCount();
            if (reader)
            {
                auto const [found, first] = open.try_emplace({proto->ItemId, item->GetItemRandomPropertyId()});
                if (first)
                {
                    ItemAnswer::Reading const reading = reader->Read(found->first);
                    ItemAnswer::Answer const answer = ItemAnswer::Decide(reading.AsInput());
                    found->second = reading.held.bags - ItemAnswer::KeptInBags(answer, reading.held.bags);
                }
                units = std::min(units, found->second);
                found->second -= units;
            }
            goods += each * units;
        }
    return Strength::Progress(Strength::EarnPurse(earn.scope, bot->GetMoney(), earn.reserve), goods);
}

// The earning that holds the slot and has no end yet; nullptr for any other goal
GoalApply::StrengthRun* RunningEarn(PlayerbotAI* botAI)
{
    GoalApply::BotGoals* goals = botAI->planner.goals.get();
    if (!goals || !goals->strengthRun || !goals->strengthRun->earn ||
        goals->slot.Query().startedMs != goals->strengthRun->startedMs ||
        goals->strengthRun->earn->end != Strength::EarnEnd::Running)
        return nullptr;
    return &*goals->strengthRun;
}

namespace
{
// Dungeons-2 WE9: the reason of a dungeon's end row (LogStrengthEnd), however the request or the party ended
constexpr std::string_view STRENGTH_DUNGEON_END = "ended";
}  // namespace

// Strength SG7 (PLAN 3.4): a buy trip's end, before its memory (GoalApply::NoteStrengthEnd), however it ended: one
// strength row, choice buy, reason bought, no_offer or ended (Strength::BuyEndOf), value the copper its gear purchases
// cost; the slots bought and the lag it was for. The trip's state ends with any strength goal. SG8: an earning's end
// the same way, choice earn, reason reached, short or ended (Strength::EarnEndWord), value the copper gained (purse
// and goods now, less at its start); the minutes it ran and the lag it was for. Dungeons-2 WE9: a dungeon's end (the
// request refused, the join's grace passed, the party done or left), choice dungeon, reason ended, value the minutes
// the goal ran since its start (EarnMinutes reads any strength run's clock); the lag it was for. `behind`: the strength
// goal waited behind an interlude and a new goal replaces it
void LogStrengthEnd(PlayerbotAI* botAI, GoalApply::BotGoals const& goals, bool behind)
{
    if (!goals.strengthRun || (!behind && goals.slot.Query().startedMs != goals.strengthRun->startedMs))
        return;
    BankMail::StrengthTrip& trip = botAI->bankMail.strengthTrip;
    Strength::Choice const& choice = goals.strengthRun->choice;
    if (choice.remedy == Strength::Remedy::Earn && goals.strengthRun->earn && WorldLog::Active())
    {
        GoalApply::EarnRun const& earn = *goals.strengthRun->earn;
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"minutes", static_cast<float>(EarnMinutes(*goals.strengthRun) - earn.scope.startMinutes)});
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Earn), Strength::EarnEndWord(earn.end),
                           static_cast<float>(EarnProgress(botAI, earn) - earn.startProgress), alternatives);
    }
    if (choice.remedy == Strength::Remedy::Buy && WorldLog::Active())
    {
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"slots", static_cast<float>(trip.purchases)});
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Buy),
                           Strength::BuyEndWord(Strength::BuyEndOf(trip.reached, trip.purchases)),
                           static_cast<float>(trip.spent), alternatives);
    }
    if (choice.remedy == Strength::Remedy::Dungeon && WorldLog::Active())
    {
        WorldLogFormat::Alternatives alternatives;
        alternatives.Add({"lag", choice.lag});
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Strength,
                           Strength::RemedyWord(Strength::Remedy::Dungeon), STRENGTH_DUNGEON_END,
                           static_cast<float>(EarnMinutes(*goals.strengthRun)), alternatives);
    }
    trip = BankMail::StrengthTrip{};
}

namespace
{
// The route goal's row again, for the route a new plan gave the running goal (questing WQ18b part 3), so the log shows
// which goal the bot follows after a pickup's plan: due once the plan's switch is done, only where the route goal
// still holds the slot (questing-3 QT13, GoalApply::RouteRowDue), written when the new route's first order starts
// (planner-2 PT9, WriteRouteRow), so it names a goal the bot holds. A plan that keeps the running order writes no goal
// row (its `quest_field kept_*` row says so, MarkOrderKept): the goal's last row still names what the bot does. The
// option is the held goal's, near or far (questing-3 QT3b, GoalApply::RouteOptionOf)
void LogRouteGoal(Player* bot, Goals::GoalPlan const& plan, uint32 target)
{
    Goals::Ranked const& ranked = plan.ranked;
    std::size_t const index = GoalApply::RouteOptionOf(ranked, target);
    if (index < ranked.options.size())
        LogGoal(bot, GoalApply::ChosenFirst(ranked, index), plan.route);
}
}  // namespace

// Planner-2 PT9: the route's goal row, where the new route's first order or step starts (StartRoute, StartFar): once,
// from the plan the bot holds now (a later plan took the flag with its route)
void WriteRouteRow(Player* bot, GoalApply::BotGoals& goals)
{
    if (GoalApply::TakeRouteRow(goals) && goals.plan)
        LogRouteGoal(bot, *goals.plan, goals.slot.Query().target);
}

namespace
{
// The quest places a plan left out because awareness calls their ground deadly for the bot (questing-2 QS16b): one
// row for the fields with their count, at most once a minute per bot (the hubs' and camps' row went with the circuit,
// questing-3 QT6b)
constexpr uint32 DANGER_ROW_MS = 60 * IN_MILLISECONDS;
}  // namespace

void LogDangerLeft(Player* bot, GoalApply::BotGoals& goals, Goals::GoalPlan const& plan)
{
    std::uint32_t const fields = plan.route.deadlyFields;
    if (!fields)
        return;
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    if (goals.dangerLoggedMs && getMSTimeDiff(goals.dangerLoggedMs, now) < DANGER_ROW_MS)
        return;
    goals.dangerLoggedMs = now;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "field", "danger", static_cast<float>(fields));
}

namespace
{
// Questing-2 QS24c: the quest route on nodes as an applied plan built it, one `route` row per plan whose build
// searched: reason (Goals::RouteWord, the first that holds) `no_way` (the first search failed), `cut_short` (QS24d: a
// later step's search failed, the route holds the stops before it), `unreached` (open needs no node holds: QS24b's
// gap, also a need whose objective has no known place at all) or `ok`; value the count unreached; alternatives the
// first order's node and up to two unreached quests; ref what the tie decided of the first stop (questing-3 QT34,
// NodeRoute::TieWord: 0 nothing, 1 work at hand, 2 yellow hand-ins, 3 the shorter walk, 4 the stop under way, QT37,
// 5 a begun quest, 6 the draw among equal new starts in the bot's zone, QU48, 8 work in the bot's own area, planner-7
// PX9).
// A tie of 7 (a wanted need) writes a second row, `tie_service`, with the service it counted on: reason its errand
// kind, value its yards from the stop's point, alternatives its creature entry and the first order's node.
// A plan whose first order is a hand-in, take or field stop other than the running one also writes `first_hand_in`,
// `first_take` or `first_field` (planner PN4, PN.11): reason the tie's word, a need tie's `need_<errand kind>`; value
// 0; alternatives the stop's quest and node; ref the tie. The watch says it (WatchWords.h). Not while an interlude
// (an errand) holds the goal slot (PW10)
// Planner-3 PV8: a plan that compared routes for its first stop (NodeRoute::ComparedRoutes, the best first stops'
// whole routes) writes one `compared` row per route after `route`: reason its first stop's word (QuestOrderWordName),
// value its worth at the common time (the shortest route's minutes), alternatives its first node, minutes, worth and
// next two nodes (0: none); ref 1 for the route taken
// With the node targets final but not published (no dataset, refused, failed; the server log holds the cause) every
// plan writes reason `no_nodes`: no route is built and no field order given
constexpr std::size_t ROUTE_ROW_QUESTS = 2;

void LogFirstStop(Player* bot, GoalApply::PlanLook const& look, Goals::RoutePlan const& route, bool interlude)
{
    // An errand holds the slot (PW10): the plan is only the quest goal's candidate and the order is planned again at
    // the errand's end, so its first stop is no route taken
    // Planner-5 PY17a: the first order the route gives (PlanLook::given), which is not its front when the memory or
    // the log passes the front over; none while a far goal goes on
    if (interlude || !look.given)
        return;
    QuestOrder const& first = route.orders[look.given - 1];
    if (first.word == QuestOrderWord::Way || first.expected.empty() || look.goesOn)
        return;
    QuestOrderNeed need = first.expected.front();
    char const* choice = need.objective == ORDER_HAND_IN ? "first_hand_in" : "first_take";
    if (first.word == QuestOrderWord::Field)
    {
        choice = "first_field";
        for (QuestOrderNeed const& work : first.expected)
            if (work.objective != ORDER_HAND_IN && work.objective != ORDER_TAKE)
            {
                need = work;
                break;
            }
    }
    std::uint8_t const tie = look.given == 1 ? route.tie : 0;  // the tie is the front's
    std::string reason = NodeRoute::TIE_WORDS[tie];
    if (tie && route.tieService)
        reason = std::string("need_") + WorldTravel::ErrandKindName(route.tieService->Kind);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, choice, reason, 0.0f,
                       {{"quest", static_cast<float>(need.quest)}, {"node", static_cast<float>(first.node)}}, tie);
}
}  // namespace

void LogRoute(Player* bot, GoalApply::PlanLook const& look, Goals::GoalPlan const& plan, bool interlude)
{
    Goals::RoutePlan const& route = plan.route;
    if (!route.walkCalls)
    {
        if (!Nodes())
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "route", "no_nodes", 0.0f);
        return;
    }
    WorldLogFormat::Alternatives alternatives;
    alternatives.Add({"node", route.orders.empty() ? 0.0f : static_cast<float>(route.orders.front().node)});
    std::vector<std::uint32_t> quests;
    for (QuestOrderNeed const& need : route.unreached)
        if (quests.size() < ROUTE_ROW_QUESTS && std::find(quests.begin(), quests.end(), need.quest) == quests.end())
            quests.push_back(need.quest);
    for (std::uint32_t const quest : quests)
        alternatives.Add({"quest", static_cast<float>(quest)});
    alternatives.Add({"own_area", route.ownArea ? 1.0f : 0.0f});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "route", Goals::RouteWord(route),
                       static_cast<float>(route.unreached.size()), alternatives, route.tie);
    for (Goals::RouteCompared const& compared : route.compared)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "compared", QuestOrderWordName(compared.word),
                           compared.worthAtCommon,
                           {{"node", static_cast<float>(compared.node)},
                            {"minutes", compared.minutes},
                            {"worth", compared.worth},
                            {"next", static_cast<float>(compared.next)},
                            {"next2", static_cast<float>(compared.next2)}},
                           compared.taken ? 1 : 0);
    if (route.tieService)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "tie_service",
                           WorldTravel::ErrandKindName(route.tieService->Kind), route.tieServiceYards,
                           {{"entry", static_cast<float>(route.tieService->Entry)},
                            {"node", route.orders.empty() ? 0.0f : static_cast<float>(route.orders.front().node)}});
    LogFirstStop(bot, look, route, interlude);
}
}  // namespace Planner
