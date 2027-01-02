/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERSERVICE_H
#define _PLAYERBOT_PLANNERSERVICE_H

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Define.h"
#include "PlannerPoolTypes.h"
#include "QuestOrderTypes.h"
#include "QuestStatEvents.h"
#include "SkillPathTypes.h"
#include "StatusEndRules.h"
#include "WorldTravelRules.h"

enum NewRpgStatus : int;

class ChatHandler;
class ObjectGuid;
class Player;
struct CreatureTemplate;
struct ItemTemplate;
class PlayerbotAI;
class Quest;
struct QuestStatusData;
class SpellInfo;

namespace UpkeepNeeds
{
struct NeedRates;
struct NeedList;
}  // namespace UpkeepNeeds

namespace AuctionRules
{
struct BuyLine;
struct CopperWeight;
}  // namespace AuctionRules

namespace Upkeep
{
struct SafeAreas;
}  // namespace Upkeep

// The server side of the planner pool (travel plan WT12a): the instance, the snapshot and the per-bot hook
namespace Planner
{
enum class Asker : uint8;  // PlannerBotState.h
namespace Goals
{
enum class ErrandPurpose : std::uint8_t;  // GoalTypes.h
}
namespace QuestFailRows
{
struct Sums;  // QuestFailRows.h
}
namespace EliteQuest
{
struct Party;  // EliteQuestRules.h
}

class PlannerIndexes;
class PlannerPool;
class QuestStatsView;
class UpkeepIndex;

PlannerPool& Pool();
// World thread: starts the pool with WorldTravel.PlannerThreads workers and its PerfMonitor rows
void StartPlanner();
// Joins the workers; waiting jobs are dropped
void StopPlanner();
// Map thread only: the bot as the planner sees it (WT.11)
Snapshot FillSnapshot(Player* bot, std::uint32_t stateVersion);
// Map thread only: the game's answer about takes into snapshot.takeable (questing WQ41a): the core's CanTakeQuest for
// each quest of the index for the bot's side whose minimum level it has and that is not grey for it
// (Take::IsGrey with snapshot.craftQuest, which is set before), less the ones whose standing, skill or items are out of
// the bot's reach; PerfMonitor row `planner take set`. The goals job's
// snapshot carries it
void FillTakeable(Player* bot, Snapshot& snapshot);
struct QuestIndex;
struct QuestRecord;
// Map thread only: whether the bot can meet the quest's goal of standing (Take::StandingInReach), and whether it has
// the skills of the places its items lie at, or the items (SkillBars). One answer for the plan (FillTakeable) and the
// accept (LogAccept)
bool StandingInReach(Player* bot, QuestRecord const& record, Quest const& quest);
bool SkillsInReach(Player* bot, QuestRecord const& record);
// Map thread only: the quest the bot's skill path does next, ready to be done (SkillPath::ReadyQuest over the last
// plan's path), if the bot has the skill the quest asks (Player::SatisfyQuestSkill: the path may have chosen it for a
// later climb); 0: none. One answer for the plan (Snapshot::craftQuest), the accept and the log's drop (WPC45a). O(1)
std::uint32_t CraftQuestOf(Player* bot);
// CN.79, the bot's map thread: the listed quest a test's order makes it work (GoalApply::TriedQuestOf); 0: none
std::uint32_t TriedQuestOf(Player* bot);
// Map thread only: of `takeable` (ascending), the quests that ask only for items and whose items the bags hold in full,
// less the units `path` uses (null: no path), and whose price and standing the bot has (Take::Supplied). One answer for
// the plan (FillSupplied) and the accept (LogAccept, WPC44b)
std::vector<std::uint32_t> SuppliedOf(Player* bot, QuestIndex const& quests, std::span<std::uint32_t const> takeable,
                                      SkillPath::Path const* path);
// Map thread only: of snapshot.takeable, the quests that ask only for items and whose items the bags hold in full, less
// the units `path` uses (null: no path), into snapshot.supplied (WPC44a, Take::Supplied); after FillTakeable. Read anew
// for each snapshot, so a craft or a purchase counts at the next plan. PerfMonitor row `planner supplied`
void FillSupplied(Player* bot, Snapshot& snapshot, SkillPath::Path const* path);
// Map thread only (the bot's): the reward items of the log's and the takeable quests that are upgrades, with their
// copper (questing-2 QS5 (d)), into snapshot.upgrades, and those further down their chains into snapshot.chainUpgrades
// (questing-4 QU12); after FillTakeable. PerfMonitor row `planner upgrades`. The
// goals job's snapshot carries it, read again when the level, the worn gear or the quests change
void FillUpgrades(Player* bot, Snapshot& snapshot);
// Map thread (the bot's): the next goals snapshot asks the game again about takes (questing WQ41b): an order ended at a
// giver with a planned take still open, so the answer it was planned from may be old
void AskTakesAgain(PlayerbotAI* botAI);

// The wear of the bot's equipped items, as the snapshot and the repair errand read it (items that never wear skipped)
struct GearWear
{
    std::uint8_t durabilityPercent{100};  // equipped durability over its maximum
    std::uint8_t lowestPercent{100};      // the most worn equipped item
    std::uint8_t broken{0};               // equipped items at durability 0
};
// Map thread only: one pass over the equipment slots
GearWear ReadGearWear(Player* bot);

// What DurabilityRepairAll(true, 1.0f, false) charges, the core's formula without a reputation discount: the whole
// repair and its cheapest worn item (0 when nothing is worn)
struct RepairPrice
{
    std::uint32_t total{0};
    std::uint32_t cheapest{0};
};
// Map thread only: one pass over the items DurabilityRepairAll repairs
RepairPrice PriceRepair(Player* bot);
// Whether no test holds the bot's planner, or the held bot does the quest it was told to do (CN.78). O(1)
bool PlannerFree(PlayerbotAI* botAI);
// A planner bot (GoalApply::Owns): it keeps its possessions and no test holds its planner. Only the planner starts
// what such a bot does; a bot that keeps none or whose planner a test holds keeps upstream's paths. O(1)
bool Owns(PlayerbotAI* botAI);
// World PvP WP68: whether the plan the bot holds has anything outside the ground around a place that it would give up
// (FailedAttempts::AREA_YARDS): an option or an order still to come. False without a plan. O(options and orders)
bool HasElsewhere(PlayerbotAI* botAI, WorldTravel::SightPoint const& place);
// The options and coming orders of the plan the bot holds, and how many of them lie within grounds it gave up (a
// test's look, `playerbots fight place`)
struct PlanPlaces
{
    std::size_t places = 0;
    std::size_t within = 0;
};
PlanPlaces PlacesWithin(PlayerbotAI* botAI, std::vector<WorldTravel::SightPoint> const& areas);
// The errand trigger's edge for a planner bot (full bags, gear due for repair): a snapshot is due, and the fresh plan
// is weighed against the running goal as a changed situation (Goals::ReplanDecision); a job out from before the change
// is not used (the state version moves on). O(1)
void SituationChanged(PlayerbotAI* botAI, Asker who);
// Planner-10 PK2: a call ended the "wait here" of a company's member: a plan is due now, and the idle bot starts
// nothing before its share answers the group's inputs `from` (QuestGroupBoard::NewPlan; GoalApply::WaitsForShare).
// World thread or the bot's map thread
void AwaitShare(PlayerbotAI* botAI, std::uint64_t from);
namespace Goals
{
struct Favours;
}
// Guilds WGU4e: what the bot owes its guild with a mailbox or a vault near that serves it. The bot's map thread, at a
// plan's fill and at the trigger's look (WorldTravel::LookDue)
Goals::Favours FavoursNear(PlayerbotAI* botAI);
// Whether an errand for that favour alone ended with the favour still owed (GoalApply::NoteInterludeEnd's miss)
bool FavourStays(PlayerbotAI* botAI, Goals::ErrandPurpose purpose);
// Strength SG7, a test's `playerbots strength <bot> checkpoint`: a checkpoint's strength choice is due, as after a
// route order done (GoalApply::BotGoals::strengthDue), and the next plan is asked
void StrengthCheckpoint(PlayerbotAI* botAI);
// Strength SG8 (PLAN 3.6), the gather executor on the bot's map thread: whether the earning that holds the slot ended
// (Strength::EndOf), its status word then (earn_reached, earn_short), else nullptr. `lap` at a lap's end: the purse and
// the goods are read. Between laps only the bound's clock, O(1); the goods are read once it has passed. Any other
// goal: nullptr
char const* EarnEnded(PlayerbotAI* botAI, bool lap);
// Profession coverage WPC29, a test's `playerbots strength <bot> session`: a checkpoint's session choice is due, as
// after a route order done (GoalApply::BotGoals::sessionDue), and the next plan is asked
void SessionCheckpoint(PlayerbotAI* botAI);
// Profession coverage WPC29, the gather and fishing executors on the bot's map thread: whether the session that holds
// the slot passed its time or closed its lag (GoalApply::SessionEndOf); then it ends (its end row, a plan asked) and
// the status word (session_time, session_closed) is returned, else nullptr. O(1): any other goal returns at once
char const* SessionEnded(PlayerbotAI* botAI);
// Strength SG8: an earning holds the slot and has no end yet (the gather executor waits where it would end a plain
// circuit: full bags, no stop back). O(1)
bool EarnRuns(PlayerbotAI* botAI);
// Strength SG8, a test's `playerbots strength <bot> age <minutes>`: the earning under way started that much earlier
// (its scope's start moves back), so its bound passes without the wait; false when no earning holds the slot
bool StrengthAge(PlayerbotAI* botAI, float minutes);
// Questing-3 QT29 (QT.15): a quest of the bot's log turned complete on an order (NoteOrderCredits). A snapshot is
// due, and a job out from before the completion is not used. The running order goes on to its own end (questing-4
// QU34: a completion is no breaking moment, GoalApply::RefreshRoute). O(1)
void QuestTurnedReady(PlayerbotAI* botAI);
// Questing-3 QT30 (QT.12, QT.19): the executor's look saw the node of its field order empty
// (QuestFieldExec::SeesEmpty). The bot's node memory keeps the time (GoalApply::NoteEmpty), a snapshot is due as
// after a completion, and the first plan taken after it decides at once (GoalApply::RefreshRoute): one that begins
// with this order keeps it as a wait paid for (GoalApply::KeptMinutes), any other ends it replaced. Only for the
// route's running order: false for any other (a test's order), which the look time bounds as before. O(1)
bool NodeSeenEmpty(PlayerbotAI* botAI, QuestOrderRun& run);
// Questing WQ31 (WQ.40): a bot on an order accepted a quest at a giver (accepted) or searched the givers in reach
// (giverStillOffers: one still offers something). Once its round of pickups is due (QuestLog::PlanDue: no giver offers
// more, or 30 s after the round's first accept) the situation changed. Nothing for a bot the planner does not own. O(1)
void NotePickup(PlayerbotAI* botAI, bool accepted, bool giverStillOffers);
// Questing WQ38: the bot's stall sums (QuestFailRows.h), kept with its goals so that they outlive an order (the goals
// are made on first use, as for every reader of them). Map thread only. O(1)
QuestFailRows::Sums& QuestStallsOf(PlayerbotAI* botAI, Player* bot);
// The bot's thread, at a reset (RpgStatus::Reset): the planner's view as the reset list's planner entry says. Into a
// fresh view go the book of failures and the skill path, so its materials stay kept until the next plan, which the
// fresh view's due snapshot asks for, replaces it. O(1)
void ResetPlanner(PlayerbotAI* botAI, StatusEnd::ResetList const& list);
// The errand trigger's bag edge for a planner bot: a change of the bag capacity (a bag lost, sold, bought or put on)
// changes what the bag offers are worth, so it is a changed situation (GoalApply::BagSlotsChanged). O(bag slots)
void NoteBagSlots(PlayerbotAI* botAI);
// The errand trigger's edge for a sick planner bot (NR3): recover's hand-over that turned open
// (GoalApply::SickOpenChanged) is a changed situation, the plan that rested until then goes; its upkeep row sick_area
// names the safe area the bot stands in (Upkeep::SafeAreaWord). O(1) but at the edge
void NoteSickOpen(PlayerbotAI* botAI, bool open);
// Questing-3 QT8: the bot's goal is the quest route and its newest plan built that route for a sick bot, of hand-ins
// and takes in its safe area only (Goals::RoutePlan::safeVisits): a DO_QUEST then runs one of those orders. O(1)
bool SafeRouteRuns(PlayerbotAI* botAI);
// Economy EC11 (NR.4): the bot's goal is a gathering lap or a fishing trip and its newest plan is a sick bot's whose
// best option passed the sick gate (Goals::Ranked::sickGoal, Goals::GatherNode::safe): a DO_GATHER or DO_FISH then
// runs that goal. O(1)
bool SafeGatherRuns(PlayerbotAI* botAI);
// NR3 (NR.4), map thread: the safe areas a sick bot stands in, and whether its walk to a place stays in one of them
// (Upkeep::SafeLeg on foot; the place's zone and area from the map). For a sick bot's trip, a few stops per start.
// The bot's own areas carry its roads (awareness AW38c): at most Upkeep::SICK_ROAD_HUBS route searches a call
// (Awareness::QuietWalk), so only a sick bot's code calls it: the fill, the errand start and the sick_area row
Upkeep::SafeAreas SafeAreasHere(Player* bot, PlannerIndexes const& indexes);
bool SafeWalkTo(Player* bot, PlannerIndexes const& indexes, Upkeep::SafeAreas const& here, std::uint32_t mapId, float x,
                float y, float z);
// The bag the planner's running bag purchase (GoalKind::BuyBag in the slot) is for, 0 = none: the errand's vendor
// visit buys that bag, whose worth and price the plan weighed (an order skips the worth rules, 3.19 (7)); once bought
// (NoteErrandGot) 0, so the trip's later stops buy no second one (WT63e). O(1)
std::uint32_t OrderedBag(PlayerbotAI* botAI);
// Planner-9 PR3: an errand's stop gave something of that purpose: the ordered bag, class spells learned, a riding rank
// or its mount, the tame, the runes, the guild master's task, a stack sold, goods bought, a repair paid. The end of the
// trip judges its needs by it (GoalApply::StopGave). O(1)
void NoteErrandGot(PlayerbotAI* botAI, Goals::ErrandPurpose purpose);
// PR3: a trainer had a due lesson or riding rank the bot could not pay by `missing` copper: the errand gave nothing,
// and a purse grown by that much ends its pause. O(1)
void NoteLessonShort(PlayerbotAI* botAI, std::uint64_t missing);
// PQ15: a trainer taught the class spells (`riding`: the riding rank): the last plan's due lesson is done. O(1)
void NoteLessonTaken(PlayerbotAI* botAI, bool riding);
// Needs-and-errands-4 NQ1 (plan 3.2): the bot did something where it stands (a hand-in, a take, an errand's stop): the
// town it stands in keeps the mark (Goals::BusinessBegins) until the bot leaves it, and its inns are weighed for a bind
// (FillInnSeen). The first business of a visit to a town with an inn, under a far bind, is a changed situation (once
// per visit). Map thread; a hub lookup near the bot
void NoteBusiness(PlayerbotAI* botAI);
// The status core's end check of a status a planner goal may run (GO_GRIND, WANDER_RANDOM, DO_GATHER, REST), on the
// bot's map thread every update: a planned status ends by its order (GoalApply::PlannedEnd, its outcome and word),
// any other one when `timerOver` (upstream's timer; a sick bot's Upkeep::RestEnds). True when it ended. O(1)
bool StatusOver(PlayerbotAI* botAI, std::uint32_t status, bool timerOver, bool sick = false);
// The bot's map thread, first in its new rpg status update, for persistent bots without a real master: takes and
// rechecks its result, tracks its state version and submits a job when one is due; a taken plan may start its goal
// at once (a switch, ConsiderSwitch). O(1) unless a snapshot is built or a plan is taken
void PlannerHook(PlayerbotAI* botAI, Player* bot, bool sick);
// Groups-2 GR14 (GR.8, plan 3.4): a person (a player without a bot AI) in a company writes its inputs to the board
// (QuestGroupBoard::Write as a person): level, class, place and quest log, a snapshot of its own character on its own
// map thread (C3), on a change and at most every few seconds. One pointer check while the person is in no group
void PersonWrite(Player* person);
// The status core (RpgStatus::End) on the bot's map thread, for every status that ends: an end to idle makes a
// snapshot due and ends a wait for a plan; the goal's run learns the outcome and its note (a literal: the trip's
// source or the Status row's word; GoalApply::NoteStatusEnd). O(1)
void OnStatusEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome, bool toIdle, char const* note = nullptr);
// The status core, right before OnStatusEnd, when the executor ended an order by its own end (questing WQ18b,
// QuestFieldExec::OwnEnd): the route's running order ends (GoalApply::EndRouteOrder), so its next start gives the
// next order. The run says whether the bot had arrived at the order's place (arrivedAt). An end that says the order
// failed (dry, danger; time before the arrival: GoalApply::FailOfEnd) puts the order's node into the book of failures
// with that cause, with one GoalStalled row. The third end within 10 yd of where the first began, without progress and
// of orders the book does not hold or holds as a dry node (WQ42, CN.69, GoalApply::EndInPlace), fails the route's goal
// and stalls its key, with the row abandoned/in_place. Nothing for a bot the planner does not own or for an order that
// is not its route's. O(1). Groups-guilds WS20e (WS.83): a danger end after a judgement at the order's place writes
// nothing here (QuestOrderRun::judged: GoalApply::RemembersNode); the judgement wrote its own entry (NoteDangerJudged).
// Planner-8 PQ14b (PQ.10): a danger end whose walk was given up at a creature (QuestOrderRun::wayBlocked) is a place
// not reached until travel's entry for that way ends, the same wait each time
void OnOrderEnd(PlayerbotAI* botAI, QuestOrderRun const& run, QuestOrderEnd end);
// The same door, when an order's status ended by anything else (part 3). A failure of its walk or work
// (GoalApply::FailsOrder: stuck, abandoned, timed out, danger; `note`: the end's word, a literal) ends the route's
// running order and remembers its node (danger, or unreached), so the route does not give it again, and counts as an
// end in place does above; any other end (a take-over) leaves the order to be given again and counts nothing but
// where the bot left it (questing-4 QU35, GoalApply::NoteOrderLeft). O(1). A status danger is as OnOrderEnd's
void OnOrderFailed(PlayerbotAI* botAI, QuestOrderRun const& run, StatusEnd::Outcome outcome, char const* note);
// Awareness-7 AZ13, awareness-8 BA12 (BA.3): a creature of this entry killed the bot. While its route's running order
// is field work, the death counts, whatever the quest; the second to the same creature writes its mark (FailureBook,
// `quest_field creature_mark killed`), which closes the nodes of those orders and the nodes beside the creature for
// every quest, and asks a new plan. So does the third order in a row whose ways the same creature shut (`creature_mark
// shut`, OnOrderEnd and OnOrderFailed). While the mark holds, one more death or shut order closes its node at once. The
// bot's map thread; O(the book)
void NoteKilledBy(PlayerbotAI* botAI, std::uint32_t creature);
// Questing classic QC8 (QC.4): the open quests of the bot that want company (FailureBook::CompanyQuests), sorted,
// whether or not it has a group now. A thread of the bot's map; O(the book)
std::vector<std::uint32_t> CompanyQuests(PlayerbotAI* botAI);
// Groups-guilds WS18g (WS.65): an errand trip's status ended. While the route's running order is the member's share of
// its group's service stop, a finished trip that gave something of its needs (GoalApply::ServiceGave) ends it done, a
// finished one that gave none or a failure (FailsOrder) ends it failed, and the route goes on either way; any other end
// took the bot over and the trip is given again. O(1)
void OnServiceEnd(PlayerbotAI* botAI, StatusEnd::Outcome outcome);
// Groups-guilds WS16d-3 (WS.40, PLAN 3.10 point 1): awareness left a fight while `order` worked its node, and the
// order's lowest fight left changed to `left` (QuestOrderRun::left, QuestFieldExec::NoteLeft): it is the node's danger
// entry from this judgement on (GoalApply::NoteDanger; `quest_field danger_mark`, the order's word), so a camp ask
// made at the same judgement reads it. The bot's map thread; O(1), a row and a state version only on a change
// WS20e2: `own` is the strength of the side the entry was judged against (the bot unhurt, EliteQuest::Party::Ours,
// thousandths), the row's alternative `own`
void NoteDangerJudged(PlayerbotAI* botAI, QuestOrder const& order, DangerNode const& left, std::uint32_t own);
// A credit at an order's node, the strongest fight begun alone there `taken` (QuestOrderRun::taken; in a group none):
// what failed at the node is forgotten, a creature's mark that closes the node too (`creature_clear credit`), a judged
// danger only by a fight as strong (GoalApply::NoteNodeSuccess, WS.40;
// `quest_field danger_clear held`) or as the credit of a quest it is about (`credit`). The bot's map thread. True: no
// judged danger holds there now, also when a read of the book found the credit first
bool NoteCreditAt(PlayerbotAI* botAI, std::uint32_t node, DangerNode const& taken);
namespace QuestFieldExec
{
struct Candidate;
}
// The judged danger that holds at the node for the bot, none: no such entry
std::optional<DangerNode> DangerNow(PlayerbotAI* botAI, std::uint32_t node);
// CN.24: living targets a look of `run` saw end the dry entries of the nodes they stand at and the holds of their
// quests, whose rounds start anew (QuestAside::NoteAlive). The bot's map thread
void NoteLiving(PlayerbotAI* botAI, QuestOrderRun const& run, std::vector<QuestFieldExec::Candidate> const& seen);
// Planner PT5: the end of a look at `quest`'s ender (QuestAway::Judge, holdMs its argument). True: away, the quest is
// held; `strikes`: away in a row
bool NoteEnderLook(PlayerbotAI* botAI, std::uint32_t quest, std::optional<std::uint64_t> holdMs,
                   std::uint32_t& strikes);
// Consolidation-4 CN24e2: the end of a look at the giver of the planned takes `quests` (QuestAway::JudgeGiver, giver
// its GiverId). True: away, the quests are held; `strikes`: away in a row, 0 when the book cannot name the giver
bool NoteGiverLook(PlayerbotAI* botAI, std::uint64_t giver, std::vector<std::uint32_t> const& quests,
                   std::optional<std::uint64_t> holdMs, std::uint32_t& strikes);
// A quest giver given up on, or one whose stand point is not carried, joins the book of failures
void NoteGiverSkipped(PlayerbotAI* botAI, ObjectGuid const& giver);
// Whether the book keeps the bot from the giver
bool GiverRefused(PlayerbotAI* botAI, ObjectGuid const& giver);
// Logic cost LH18: the ms until the book lets the bot to one of its givers again (QuestFieldExec::GiverLeftMs, the
// least). O(FailureBook::MAX_ENTRIES)
std::uint32_t GiverDueMs(PlayerbotAI* botAI);
// A talk with the giver took or handed in a quest: what failed there is forgotten (CN.25)
void NoteGiverDone(PlayerbotAI* botAI, ObjectGuid const& giver);
// An order sends the bot to the givers `match` names: their skips end. True: one still held
bool EndGiverSkips(PlayerbotAI* botAI, std::function<bool(ObjectGuid const&)> const& match);
// A gather status given up for danger: the zone joins the book of failures
void NoteGatherDanger(PlayerbotAI* botAI, std::uint32_t zone);
// The zones whose gathering the book refuses the bot, sorted
std::vector<std::uint32_t> DangerZones(PlayerbotAI* botAI);
// The quests held for an ender that is away or for dead targets, sorted
std::vector<std::uint32_t> HeldQuests(PlayerbotAI* botAI);
// A test's `playerbots route forget`: the book of failures and travel's record start empty
void ForgetFailures(PlayerbotAI* botAI);
// Questing-4 QU35: progress the bot's log does not show (an order's arrival) starts the stall net's window anew
void NoteProgress(PlayerbotAI* botAI);
// A test's memory (`playerbots route remember`, questing-3 QT25b): the bot remembers the travel-graph node as a
// failed order's, with the cause `dry`, `danger` or `unreached`, as that order's own end would (GoalApply::FailOfEnd,
// RememberOrder: the same GoalStalled row), or as seen empty now (`empty`, QT30: GoalApply::NoteEmpty, no row), and a
// plan out from before it is not used. The bot's map thread, after a release in the same order (a release forgets
// every memory: GoalApply::Release). False: no such cause, or node 0
bool IsRememberCause(std::string_view cause);
bool RememberNode(PlayerbotAI* botAI, std::uint32_t node, std::string_view cause);

// The planner's goals applied (WT16, GoalInterface.h's rules). The bot's map thread, when its status is idle: the
// current goal goes on, a fresh plan starts its best goal that can start, the bot waits briefly for a coming plan, or
// it falls back to the narrow pick with the reason word for its rpg_status row
struct IdleStep
{
    bool started{false};
    bool wait{false};
    char const* reason{"weights"};
    bool fallback{false};   // a planner bot's fallback: the narrow list (GoalApply::IdleList)
    std::uint32_t note{0};  // the rpg_status row's ref: cannot_start, stalled: the plan's first option's goal kind
    bool moving{false};     // past the no-option bound (WN4): the narrow list without rest
    bool purpose{false};    // a live group purpose (groups and guilds WS12d): rest alone (GoalApply::IdleList)
};
IdleStep OnIdle(PlayerbotAI* botAI, Player* bot);
// The idle pick's candidates (3.19 (5)): a planner bot's fallback the narrow list, the weighted pick the full one
std::vector<NewRpgStatus> IdleStatuses(IdleStep const& step, PlayerbotAI const* botAI);
// Any thread: the bot (raw guid) pursues an external goal (bridge or group) or its plan is paused: the manager leaves
// it alone
bool HasExternalGoal(std::uint64_t bot);
namespace GoalApply
{
struct PlanView;
}
// Any thread: a copy of the bot's (raw guid) published goal and plan (the bridge's plan topics); false when the planner
// never saw the bot
bool PublishedPlan(std::uint64_t bot, GoalApply::PlanView& view);

// The planner's indexes and crowding (WT12b, PlannerIndexes.cpp)
// World thread, once after the pool started: gathers the spawns and zones, builds the indexes on a worker
void StartPlannerIndexes();
// World thread, every world tick: a timer add; every Crowding.RefreshSeconds one pass over the online players
void UpdateCrowding(std::uint32_t diff);

// The quest index (WT13a, PlannerQuests.cpp; records, camps and the hub rule in QuestIndex.h)
// World thread, once after StartPlannerIndexes: gathers the quests and their spawns, builds the index on a worker
void StartQuestIndex();
// World thread, at startup before the quest index's gather (questing-2 QS23): reads playerbots_quest_node_build and
// playerbots_quest_node_target once and holds the rows for the build from the gathered spawns. Never refuses the
// start
void LoadNodeTargets();
// The travel graph's loader thread, once the graph is ready: the node targets publish when their build is done too
void NodeTargetsGraphReady();
// The travel graph's loader thread, when the load fails: the node targets wait for the graph no longer
void NodeTargetsGraphFailed();
// Map thread: the bot's quest log as the planner reads it, one entry per slot (its quest, state, counters and items
// held); the executor's order counts the log's needs from it (questing WQ19a)
void FillSlots(Player* bot, std::vector<QuestSlot>& quests);
// Map thread: a lone bot's fight strength unhurt (EliteQuest::LoneParty), for the needs of its own log; the caller
// includes EliteQuestRules.h
EliteQuest::Party LoneParty(Player* bot);
// Whether the slot of the quest in the bot's log still needs progress: a kill, object or item count, the event
// (POI_NONE), or a fetch (POI_FIRST_FETCH: the bot holds no such item and a use waits for it, QuestFetchRules.h)
bool LogSlotOpen(Player const* bot, Quest const* quest, QuestStatusData const& progress, std::int32_t slot);
// The slot's fetches: 1 where there is nothing to fetch (QuestSlot::items)
void FillFetches(Player const* bot, QuestStatusData const& progress, QuestSlot& slot);
// A mark of the open needs' quests' fetches: another one says that an item came or went, 0 without a fetch
std::uint32_t FetchMark(Player* bot, std::vector<QuestOrderOpen> const& open);

// The upkeep index (upkeep plan WU2, PlannerUpkeep.cpp; records and rules in UpkeepIndex.h)
// World thread, once after StartQuestIndex: gathers the trainers, the vendor stock and the class reagents, builds the
// index on a worker
void StartUpkeepIndex();
// Map thread, from FillSnapshot: the upkeep fields (stock, pet diet, known and learnable trainer spells); no DB, one
// pass over the bags and one HasSpell per trainer spell of the class and riding lists (the class-and-race fit and the
// off-list abilities are precomputed in the index)
void FillUpkeep(Player* bot, Snapshot& snapshot);
// The bot's thread or the world thread: the spells of its profession skill lines it knows, sorted, without the rank
// spells; one pass over its spell map
std::vector<std::uint32_t> KnownRecipes(Player* bot);
// The bot's thread: a weapon of a skill line the bot lacks and would learn at a weapon master (upkeep §3.7, WU15a): its
// class may wield it, and the index's weapon skill fits its class, race and level. Item usage keeps such a weapon
// instead of selling it; one binary search in the index
bool WeaponToLearn(Player* bot, ItemTemplate const* proto);
// The stock rule (WU28, UpkeepNeeds::KeepOf) on a persistent bot's bags, for an item of ammo, a reagent or pet food it
// is not granted (no real master; demand keeps food, water and poison, WU37b): buy below the target, else how many of
// it to keep; the rest is surplus and sold. One bag walk
struct StockDecision
{
    bool decided{false};    // false: no stock kind of the bot's decides the item, the generic rules do
    bool buy{false};        // below the target: keep all, buy more
    bool kept{false};       // every one the bot carries is kept
    std::uint32_t keep{0};  // how many of it the bot keeps; the rest is surplus
    std::uint32_t lack{0};  // units missing to the target (buy)
};
StockDecision StockFor(Player* bot, PlayerbotAI* botAI, ItemTemplate const* proto);
// The bot's thread: the rates its needs list reads (UpkeepNeedRules.h NeedRates): its earning rate and travel shares,
// the training reserve and its measured consumable use (the slot measure, WU6); the caller includes UpkeepNeedRules.h
UpkeepNeeds::NeedRates BotNeedRates(PlayerbotAI* botAI, Snapshot const& snapshot);
// The bot's thread: its buy list (auction house WA4b, AuctionBuyList.h): item use's lines, of what a vendor sells or a
// player can make (economy EC59b, ItemUse::MarketWantsOf: its worth to the bot, at most a vendor's price) and, for a
// bag slot empty or holding a smaller bag, the generic bags the auction index knows, each by the slots it adds
// (ItemWorthRules.h BagWorth), all at the bot's CopperWeightOf (AH.5). Empty for a bot that keeps no possessions
// (WA.12). houseCopper: an item's cheapest unit in the house, given at the auctioneer alone (WA.4); without it the
// index's typical price stands in, 0 where none is known. runUnits (economy ED5c): the units a town run needs of an
// item, which the path's lines cover too (AuctionRules::PathLines); only the run's own plan and visit give it. The
// caller includes AuctionBuyList.h
std::vector<AuctionRules::BuyLine> BuyListOf(PlayerbotAI* botAI, std::function<uint32(uint32)> const& houseCopper = {},
                                             std::function<uint32(uint32)> const& runUnits = {});
// The bot's thread: what a bag is worth to the bot now (ItemWorthRules.h BagWorth over its smallest worn bag, at its
// measured rates), copper; 0 for one no larger or one waiting in its mail (read before: BankMail::ReadMailUnits). Valid
// while its bags stay as they are
std::function<uint32(ItemTemplate const*)> BagWorthOf(PlayerbotAI* botAI);
// The bot's thread: the copper weight its purchases are paid at (auction house AH9): its newest plan's need at the
// money it holds now (Goals::NeedAt); {} without a plan (the reserve's share). The caller includes AuctionBuyList.h
AuctionRules::CopperWeight CopperWeightOf(PlayerbotAI* botAI);
// The bot's thread: demand's food, water and poison (upkeep WU37a, ItemUse::StockWantOf) into the rates, from its
// cached answer or, fresh, a new one (the use measure after a purchase); a kind the bot is granted is not answered
void FillStockWants(UpkeepNeeds::NeedRates& rates, PlayerbotAI* botAI, bool fresh = false);
// The bot's thread (NE8a): the upkeep kinds (StockMask bits) an item counts in for the use measure, as the visit's
// stock levels count them; 0 before the first sample. Read while the item is in the bags; NoteNonUse then takes the
// units that left without use (destroyed for loot room, deposited) off those kinds' noted stock
std::uint16_t NonUseKindsOf(PlayerbotAI* botAI, ItemTemplate const* proto);
void NoteNonUse(PlayerbotAI* botAI, std::uint16_t kinds, std::uint32_t units);
// The bot's thread: ComputeNeeds with the bot's rates, timed into the PerfMonitor row "errand needs computed" (calls =
// computations, WU27). The errand files' sites call it; the planner's own paths do not. The caller includes
// UpkeepNeedRules.h. Without `planned` the list is not held to a running errand trip's plan.
UpkeepNeeds::NeedList ComputeErrandNeeds(PlayerbotAI* botAI, Snapshot const& snapshot, UpkeepIndex const& index,
                                         bool planned = true);
// World thread (PLAYERBOT_CHECK_WORLD_THREAD, no map updates): the bot's snapshot, rates and needs list, as `planner
// needs` and the bridge's `needs` topic read them (one source); false while the upkeep index is not ready. The caller
// includes UpkeepNeedRules.h.
bool BotNeedsNow(Player* bot, PlayerbotAI* botAI, Snapshot& snapshot, UpkeepNeeds::NeedRates& rates,
                 UpkeepNeeds::NeedList& list);
// Any thread: the beast's own spells break a tame's channel (UpkeepNeedRules.h BreaksTameChannel over the effects of
// its creature_template_spell spells and its SmartAI's casts); such a beast is no tame target (WU.4): the index
// gathers no spawn of it and the search for a beast at the stop passes it over. Reads the core's loaded stores only
bool BreaksTameChannel(CreatureTemplate const& beast);
// The goals job (PlannerQuests.cpp)
struct RouteWeights;
namespace Goals
{
struct InnSeen;
struct Situation;
}  // namespace Goals
namespace NodeRoute
{
struct Meter;
}  // namespace NodeRoute
// The live Situation a goals job gets (health, mana, vendor, repairer, bag offers, the inns when the bind is far); map
// thread, or the world thread while no map updates (`playerbots planner goals <bot>`)
Goals::Situation LiveSituation(PlayerbotAI* botAI, Player* bot);
// Guilds WGU3b: the row `decision guild attend <word>` of the bot's answer to its guild's meeting (its start in game
// time), written when the word changed since the last row of that meeting. Map thread
void NoteAttendance(PlayerbotAI* botAI, Player* bot, std::string_view word, std::uint32_t guild, std::uint32_t start,
                    std::optional<float> walkMinutes);
// Questing-3 QT24: a goals job's inputs (GoalsJobInputs.h), the one builder of the job's (SubmitGoals) and of the
// print's (`playerbots planner goals <bot>`): the timed snapshot with the current goal, the situation with what is
// closed, the need rates and the skill path's inputs. Map thread, or the world thread while no map updates. It
// creates the bot's goals on first use and caches the game's answers there, as the job does
struct GoalsInputs;
GoalsInputs GoalsInputsOf(PlayerbotAI* botAI, Player* bot, std::uint32_t stateVersion, std::uint32_t now);
// The innkeepers of the index the bot can use (the core's interact test) on the point's map within maxYards (0: any),
// nearest first, each at his own place and whether its zone fits the bot's level: the planner's inns and the bind
// entry's pick (planning WT63d). Map thread
// NQ1: `onlyHub` (the default is NO_HUB: any) keeps that town's innkeepers only; `capital` says whether its zone is one
// of the bot's own side's capitals
std::vector<Goals::InnSeen> InnsNear(Player* bot, PlannerIndexes const& indexes, Place const& at, float maxYards,
                                     std::uint32_t onlyHub = std::numeric_limits<std::uint32_t>::max());

// The road search's view of the bot as a trip asks it (NewRpgTravelAction::RequestRoute): transports on, the
// hearthstone while it is held, a test's constraints. The trip's freeride is a request field, not priced here (WN1a).
// Map thread
TravelRoute::Snapshot RouteViewOf(Player* bot);

// The goal model (WT14, GoalModel.h): the ranked goals with reasons
// The calling thread: a goals job (PlanGoals) over the published data. Answers a GoalsAnswer, also for a failed
// ranking; none when the quest index was not ready. The rates (BotNeedRates, map thread) let the job compute the needs
// list for the need factor (upkeep WU16) The skill path's inputs (professions WR11, SkillPathLive.h PathInputsOf) are
// copied in on the map thread too. A meter (QT24, the print's) gets the route build's counts and, when it asks, the
// first step's choices; it must outlive the compute
Compute GoalsCompute(Goals::Situation const& situation, UpkeepNeeds::NeedRates const& rates,
                     SkillPath::PathInputs pathInputs, NodeRoute::Meter* meter = nullptr);

// The population's quest statistics (WT13a, PlannerQuestStats.cpp; rules and book in QuestStats.h). StartQuestIndex
// loads the stored totals; events before that are not counted
// The events QuestStatAccepted ... QuestStatDeath are declared in QuestStatEvents.h
// Any thread: the last published view (after the load and each flush); a reader keeps its copy alive
std::shared_ptr<QuestStatsView const> QuestStats();
// World thread: writes the changed cells asynchronously and publishes a new view; returns the rows taken
std::uint32_t QuestStatsFlushNow();
// World thread, every world tick: a timer add; a flush every 300 s
void UpdateQuestStats(std::uint32_t diff);
// World thread, at shutdown before the pools close: the last flush
void QuestStatsShutdown();
}  // namespace Planner

#endif
