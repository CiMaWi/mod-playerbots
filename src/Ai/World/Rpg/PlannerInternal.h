/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PLANNERINTERNAL_H
#define PLAYERBOTS_PLANNERINTERNAL_H

// What the planner's service files share; only they include this header

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "AssemblyMgr.h"
#include "Awareness.h"
#include "DungeonAsk.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "GoalInterface.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "PerfMonitor.h"
#include "PersonInvites.h"
#include "PlannerBotState.h"
#include "PlannerIndexes.h"
#include "PlannerRouteCost.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "SessionRules.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"

namespace Planner
{
// Assembly's offers (groups and guilds WS12c, plan section 3.6). The roles the bot's spec fills, as a take names them
// (AssemblyRules::RoleBit): one, by spec; an asker's own slot the same (dungeons WD5e-ii)
using DungeonAsk::SpecRoles;

constexpr uint32 SPELL_HEARTHSTONE = 8690;
constexpr uint32 STATE_LEVEL_MASK = 0xff;  // Planner::BotState::stateKey: bits 0-7
constexpr uint32 STATE_ZONE_SHIFT = 8;
constexpr uint32 STATE_SICK_BIT = 1u << 23;  // resurrection sickness; above the zone id (bits 8-22)
constexpr uint32 STATE_ALIVE_BIT = 1u << 24;
constexpr uint32 STATE_GROUP_BIT = 1u << 25;
constexpr uint32 STATE_PURPOSE_BIT = 1u << 26;       // the bot serves a live group purpose (WS1a)
constexpr uint32 STATE_PURPOSE_KIND_BIT = 1u << 30;  // its kind's members play free (Questing, WS3b)

// Jobs by what asked for them (Planner::AskClass), and the status-end asks whose bot went on with its goal meanwhile
constexpr std::array<char const*, static_cast<std::size_t>(AskClass::Count)> ASK_ROWS = {
    "planner ask first", "planner ask situation", "planner ask other", "planner ask status end", "planner ask stall"};

// The plan_moment row's word of a job's class (questing-4 QU35)
constexpr std::array<char const*, static_cast<std::size_t>(AskClass::Count)> ASK_WORDS = {"first", "situation", "other",
                                                                                          "status_end", "stall"};

// What `planner goal <bot>` shows, published by the bot's map thread when it changes (a goal, a plan, a fallback)
struct OptionLine
{
    std::string choice;
    float valuePerMinute{0.0f};
    float minutes{0.0f};
    std::string reason;
};

struct GoalView
{
    GoalApply::Active goal;
    std::shared_ptr<Goals::GoalPlan const> plan;  // shared with the bot's BotGoals, immutable
    std::vector<OptionLine> options;
    std::string failure;
    uint32 planMs{0};
    bool jobOut{false};
    GoalApply::Fallback lastFallback{GoalApply::Fallback::None};
    uint32 lastFallbackMs{0};
    bool paused{false};
};

// A PerfMonitor row's time for one scope (the hook, a bridge order's route search): two clock reads, only while the
// monitor is on
class RowTimer
{
public:
    explicit RowTimer(char const* name) : _row(sPerfMonitor.acquire(PERF_MON_TOTAL, name))
    {
        if (_row)
            _started = std::chrono::steady_clock::now();
    }
    ~RowTimer()
    {
        if (_row)
            _row->Record(static_cast<uint64>(std::max<long long>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - _started)
                    .count(),
                0)));
    }
    RowTimer(RowTimer const&) = delete;
    RowTimer& operator=(RowTimer const&) = delete;

private:
    PerformanceData* _row;
    std::chrono::steady_clock::time_point _started;
};

constexpr char const* SWITCH_WORD = "switch";  // the Status row of a planner start over a running status
// Groups-guilds WS20a2 (WS.78): the Status row of the way to its party's meeting place that ends a trip or an errand's
// walk
constexpr char const* JOIN_REPLACES_WORD = "replaced";
// Planner-7 PX2c: the Status row of a trip whose far stop the group has left
constexpr char const* STOP_LEFT_WORD = "replaced";
constexpr char const* RESUME_WORD = "resume";  // the Status row of the goal an interlude interrupted, going on
// The same once its interludes passed the bound (GoalApply::INTERLUDE_SHIFT_MAX_MS): the excess counted against it
constexpr char const* RESUME_BOUND_WORD = "resume_bound";

// Groups and guilds WS13b: a questing group's online members by guid (the board's roster order) and who of them is
// away as the bot can judge it on its map thread: dead or a ghost, on an errand trip, or with an interlude goal
// (QuestGroupRules::Classify). A member on another map or beyond the reach (ReachRule::InReach) is not judged here:
// its own view judges it, and its death is written at its edge (QuestGroupBoard::NoteDeath)
struct AwayView
{
    std::array<uint64, 8> roster{};
    uint32 count = 0;
    uint8 known = 0;
    uint8 away = 0;
};

extern std::atomic<uint64> snapshotsBuilt;
extern std::atomic<uint64> pendingLost;
extern RouteCostTotals routeCosts;
extern std::atomic<uint64> slowJobs;
extern std::array<std::atomic<uint64>, static_cast<std::size_t>(AskClass::Count)> asks;
extern std::atomic<uint64> asksSpare;
extern std::atomic<uint64> asksHeld;
extern std::atomic<uint64> goalsApplied;
extern std::atomic<uint64> goalsContinued;
extern std::atomic<uint64> goalsResumed;
extern std::atomic<uint64> goalSwitches;
extern std::atomic<uint64> planWaits;
extern std::atomic<uint64> scopeRefused;
extern std::atomic<uint64> stalledSkips;
extern std::atomic<uint64> switchNotStarted;
extern std::atomic<uint64> retrySkips;
extern std::array<std::atomic<uint64>, static_cast<std::size_t>(GoalApply::Fallback::Count)> fallbacks;
extern std::mutex viewsMutex;
extern std::unordered_map<uint64, GoalView> views;

std::uint8_t NoOptionBoundOf(TestConstraints::Set tests);
std::uint32_t FallbackAskMsOf(TestConstraints::Set tests);
std::uint32_t FallbackStatusMsOf(TestConstraints::Set tests);
void CountRow(char const* name);
void RecordPerf(std::uint64_t computeUs, std::uint64_t waitUs);
uint32 StateKey(Player* bot, bool const sick);
uint32 PurposeKey(Planner::BotState& state, Player* bot);
bool Answered(Planner::BotState const& state, uint32 asker, uint32 serial);
bool TakeOpen(Planner::BotState const& state);
std::vector<AssemblyMgr::OfferNote> const* OffersIn(AssemblyMgr::Inbox const& inbox, Player* bot);
bool OffersChanged(Planner::BotState& state, Player* bot, TestConstraints::Set constraints, uint32 crew);
Goals::GuildMeeting GuildMeetingOf(PlayerbotAI* botAI, Player* bot);
bool MeetingDue(Planner::BotState& state, Player* bot, uint32 nowMs);
std::vector<Goals::JoinOffer> OffersOf(Planner::BotState const& state, Player* bot, TestConstraints::Set constraints,
                                       uint32 crew);
void SendAnswer(PlayerbotAI* botAI, Player* bot, uint32 asker, uint32 serial, bool take, float way, char const* reason,
                float worth, Goals::OfferAnswer const* plan);
void AnswerPersonInvite(Player* bot, PersonInvites::Note const& note, Goals::Ranked const* ranked,
                        GoalApply::BotGoals const* goals);
void LogDanger(Player* bot, std::string_view choice, std::string_view reason, DangerNode const& entry);
// Awareness-7 AZ13 (AZ.6): `quest_field creature_mark` for each mark written, awareness-8 BA12: `creature_node` for
// each node it closes, at once or later (GoalApply::NoteKilledBy, NoteShutBy)
void LogCreatureMarks(Player* bot, GoalApply::BotGoals const& goals, std::string_view reason,
                      std::vector<GoalApply::Marked> const& marked);
std::uint64_t GameMs();
void SettleFailures(Player* bot, GoalApply::BotGoals& goals);
NodeMemory NodesNow(Player* bot, GoalApply::BotGoals& goals);
FailureBook::RefusedQuests QuestsNow(Player* bot, GoalApply::BotGoals& goals);
GoalApply::FailedAt FailedNow(Player* bot);
GoalApply::ErrandAt ErrandNow(Player* bot);
void TravelsEnd(PlayerbotAI* botAI, QuestOrder const& order, GoalApply::FailedAt& at,
                uint32 ranMs = std::numeric_limits<uint32>::max());
bool TripWayBlocked(GoalApply::BotGoals const& goals);
Place PlaceOf(Player* bot);
uint32 BagSlots(Player* bot);
bool InScopeNow(PlayerbotAI* botAI);
void NoteStalled(Player* bot, GoalApply::BotGoals& goals);
void NoteNotStarted(Player* bot, GoalApply::StartResult result, Goals::GoalKind kind,
                    GoalApply::NotStarted const& why = {});
void NoteResumeNotStarted(Player* bot, GoalApply::Active const& goal, GoalApply::Executor executor);
std::string ChoiceOf(GoalApply::Active const& goal);
void Publish(Player* bot, GoalApply::BotGoals& goals);
GoalApply::BotGoals& GoalsOf(PlayerbotAI* botAI, Player* bot);
WorldPosition PositionOf(Place const& place);
bool Placed(Player* bot, Place const& place, bool sameMap);
uint64 LogNow(Player* bot);
GoalApply::BotSpot SpotOf(Player* bot);
bool StartRefusedHere(PlayerbotAI* botAI, Player* bot);
bool ShutInHere(PlayerbotAI* botAI, Player* bot);
uint64 XpNow(Player* bot);
uint64 GainNow(Player* bot, Goals::GoalKind kind);
GoalApply::Reach ReachOf(Player* bot, GoalApply::BotGoals const& goals, GoalApply::Active const& goal);
// `tasks`: those of the trip that ended, none for a start refused
void EndService(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order, bool finished,
                std::span<WorldTravel::ErrandTask const> tasks);
bool StartRoute(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 target,
                char const* word = WorldLog::STATUS_REASON_OTHER);
void LogFarMove(Player* bot, Goals::RoutePlan const* route, uint32 node);
void NoteEstimate(Player* bot, Professions::Reason way, GoalApply::Active const& goal);
bool StartGoal(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, GoalApply::Active const& goal,
               GoalApply::Executor executor, char const* word = WorldLog::STATUS_REASON_OTHER);
void LogGoal(Player* bot, Goals::Ranked const& ranked, Goals::RoutePlan const& route,
             Goals::Option const* variation = nullptr, uint32 seed = 0);
void LogStrength(Player* bot, GoalApply::BotGoals const& goals);
double SessionMinutes(GoalApply::SessionRun const& run);
void LogSessionStart(Player* bot, GoalApply::SessionRun const& run, Goals::SessionPlan const& plan);
void LogSessionEnd(PlayerbotAI* botAI, GoalApply::SessionRun const& run, GoalApply::SessionEnd end);
void SpendPlanMoments(PlayerbotAI* botAI, GoalApply::BotGoals& goals);
double EarnMinutes(GoalApply::StrengthRun const& run);
double EarnProgress(PlayerbotAI* botAI, GoalApply::EarnRun const& earn);
GoalApply::StrengthRun* RunningEarn(PlayerbotAI* botAI);
void LogStrengthEnd(PlayerbotAI* botAI, GoalApply::BotGoals const& goals, bool behind = false);
void WriteRouteRow(Player* bot, GoalApply::BotGoals& goals);
void LogDangerLeft(Player* bot, GoalApply::BotGoals& goals, Goals::GoalPlan const& plan);
void LogRoute(Player* bot, GoalApply::PlanLook const& look, Goals::GoalPlan const& plan, bool interlude);
bool GoalsDataReady();
std::function<float(uint32)> WorkLeftOf(Player* bot);
GoalApply::StartResult StartOption(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals,
                                   Goals::Option const& option, std::size_t index, uint32 now, uint64 log,
                                   char const* word, std::optional<uint32> variationSeed = std::nullopt);
// Outdoor-pvp-objectives WOP14: the outdoor PvP areas of the bot's map with what the bot knows of them; none while
// world PvP is off, and none for a bot that raises no flag. Another map is no pastime's trip (a quest's way there is
// the quest route's). O(areas), and O(group) once
std::vector<Goals::ObjectiveCandidate> ObjectivesOf(PlayerbotAI* botAI, Player* bot);
bool HubSafeFor(Player* bot, PlannerIndexes const& indexes, Hub const& hub);
uint32 HubAt(PlannerIndexes const& indexes, Place const& at);
Upkeep::SafeAreas SafeAreasAt(Player* bot, PlannerIndexes const& indexes, uint32 mapId, float x, float y, uint32 zoneId,
                              uint32 areaId, std::vector<uint32_t> const* among);
bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, uint32 mapId, float x, float y,
              uint32 zoneId, uint32 areaId);
bool SafeWalk(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, Service const& stop);
std::vector<uint32> SeenZones(Player* bot);
// The last answer about takes and reward upgrades, asked anew when what it depends on changed (PlannerFillQuests.cpp)
void AnswerTakes(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals);
void AnswerUpgrades(Player* bot, Snapshot& snapshot, GoalApply::BotGoals& goals);
void WriteSickArea(PlayerbotAI* botAI, Snapshot const& snapshot);
AwayView AwayViewOf(Player* bot, Group* group);
std::shared_ptr<Goals::RoutePlan const> QuestShare(Player* bot, GoalApply::BotGoals const& goals, GoalsInputs& inputs,
                                                   bool atBreak, bool reviews);
void NoteShareTaken(Player* bot, GoalApply::BotGoals const& goals);
void NoteCompanyWish(Player* bot, GoalApply::BotGoals const& goals);
bool QuestGroupLeave(PlayerbotAI* botAI, Player* bot, Group* group, GoalApply::BotGoals const* goals, bool& asks);
}  // namespace Planner

#endif
