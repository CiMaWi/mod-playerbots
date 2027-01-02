/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlannerService.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "Awareness.h"
#include "BotTraitMgr.h"
#include "Chat.h"
#include "ClassQuestCompletion.h"
#include "ClassQuestRules.h"
#include "CompanyRules.h"
#include "CompanyWishes.h"
#include "DisableMgr.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "DungeonVisits.h"
#include "DungeonWishRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "GoalRoute.h"
#include "GoalsJobInputs.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "GuildRules.h"
#include "Log.h"
#include "LoneKeys.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "NodeOffers.h"
#include "NodeZones.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PersonInvites.h"
#include "PlannerBotState.h"
#include "PlannerCommands.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerQuestInternal.h"
#include "PlannerRouteCost.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"
#include "QuestGroupRules.h"
#include "QuestLogWalk.h"
#include "RandomPlayerbotMgr.h"
#include "RouteService.h"
#include "SessionRules.h"
#include "SkillPathLive.h"
#include "SpellAuras.h"
#include "StarterMgr.h"
#include "StartingHistoryRules.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelPlaces.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"
#include "WorldPvpConfig.h"
#include "WorldTravelConfig.h"

namespace Planner
{
namespace
{
constexpr uint32 STATE_SCOPE_BIT = 1u << 31;  // in Planner::BotState::stateKey: the bot keeps its possessions
constexpr double NANOS_PER_MICRO = 1000.0;

static_assert(TAXI_WORDS == TaxiMaskSize, "the snapshot's taxi mask has PlayerTaxi's layout");
static_assert(QUEST_COUNTERS == QUEST_OBJECTIVES_COUNT, "one counter per quest objective");
static_assert(QUEST_ITEMS == QUEST_ITEM_OBJECTIVES_COUNT, "one held count per item objective");
static_assert(QUEST_FETCHES == QUEST_SOURCE_ITEM_IDS_COUNT, "and one per ItemDrop item");
static_assert(Goals::PURPOSE_KIND_QUESTING == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Questing),
              "the goal model's questing kind is GroupPurposeRules' (WS13a)");
static_assert(Goals::PURPOSE_KIND_COMPANY == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Company),
              "the goal model's company kind is GroupPurposeRules' (groups-2 GR12a)");
static_assert(Goals::PURPOSE_KIND_OBJECTIVE == static_cast<std::uint8_t>(GroupPurposeRules::Kind::Objective),
              "GoalModel.h names the objective purpose kind by its number");
static_assert(Goals::PURPOSE_KIND_ELITE == static_cast<std::uint8_t>(GroupPurposeRules::Kind::EliteQuest) &&
                  Goals::PURPOSE_KIND_ELITE < Goals::OFFER_KINDS,
              "the goal model's elite kind is GroupPurposeRules' and has a provider slot (WS3b)");
static_assert(Goals::PURPOSE_READY == static_cast<std::uint8_t>(GroupPurposeRules::State::Ready),
              "the goal model's Ready is GroupPurposeRules' (WS3b)");

// What the plan's best option met when nothing started (NoteNotStarted); kind None: the plan had no option
struct FirstRefusal
{
    GoalApply::StartResult result{GoalApply::StartResult::Refused};
    Goals::GoalKind kind{Goals::GoalKind::None};
    std::size_t options{0};     // the plan's ranked options (WT63e: GoalApply::NotStartedReason)
    bool stalled{false};        // an option met its stalled key
    bool asked{false};          // its errand trip fell through and asked a new plan (GoalApply::TripAsksPlan)
    GoalApply::NotStarted why;  // planner-4 PW1: the path that refused the best option
};

// A take now would find no bot to seat, or one that does not come: Goals::DeclineWord's busy. Its own request counts
// from the walk to the ask's place until its purpose lives; from then on the plan's answer is `purpose`. A member at
// its guild's meeting waits for such an offer
bool BusyForOffers(PlayerbotAI* botAI, GoalApply::BotGoals const& goals)
{
    NewRpgInfo::DoJoin const* join = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    return TakeOpen(botAI->planner) || (join && !join->joined && !join->meet) || goals.slot.HasExternal() ||
           goals.paused;
}

// The plan's answers to assembly's offers (groups and guilds WS12c), sent as the plan is taken: a take is a message and
// starts nothing (planner-7 PX2b, Goals::SettleOffers). The way a take names is the yards to the meeting place (the
// shorter is seated first); another map is farthest
void AnswerOffers(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals, Goals::Ranked const& ranked)
{
    for (Goals::OfferAnswer const& offer : ranked.offerAnswers)
    {
        if (Answered(botAI->planner, offer.asker, offer.serial))
            continue;
        std::string const declined(Goals::DeclineWord(offer, BusyForOffers(botAI, goals)));
        if (!declined.empty())
        {
            SendAnswer(botAI, bot, offer.asker, offer.serial, false, 0.0f, declined.c_str(), offer.worth, &offer);
            continue;
        }
        std::shared_ptr<AssemblyMgr::Inbox const> const inbox = AssemblyMgr::Instance().CurrentInbox();
        std::vector<AssemblyMgr::OfferNote> const* const notes = OffersIn(*inbox, bot);
        if (!notes)
            continue;
        auto const note = std::find_if(notes->begin(), notes->end(), [&offer](AssemblyMgr::OfferNote const& open)
                                       { return open.asker == offer.asker && open.serial == offer.serial; });
        if (note == notes->end())
            continue;  // its step ended meanwhile
        float const way = note->map == bot->GetMapId() ? bot->GetExactDist(note->x, note->y, note->z)
                                                       : std::numeric_limits<float>::max();
        SendAnswer(botAI, bot, offer.asker, offer.serial, true, way, ranked.take->reason.c_str(),
                   ranked.take->valuePerMinute * ranked.take->minutes, &offer);
    }
}

// The bot is on its way to its guild's meeting or waits there (guilds WGU3b)
bool AtGuildMeeting(PlayerbotAI* botAI)
{
    NewRpgInfo::DoJoin const* join = std::get_if<NewRpgInfo::DoJoin>(&botAI->rpgInfo.data);
    return join && join->meet;
}

// The plan's best option that can start; a plan starts at most one new goal, and none past an errand trip that asked a
// new plan
bool ApplyPlan(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now,
               char const* word = WorldLog::STATUS_REASON_OTHER, FirstRefusal* first = nullptr)
{
    if (!goals.plan)
        return false;
    goals.planUsed = true;
    Goals::Ranked const& ranked = goals.plan->ranked;
    if (!ranked.ok)
        return false;
    uint64 const log = LogNow(bot);
    if (first)
        first->options = ranked.options.size();
    for (std::size_t i = 0; i < ranked.options.size(); ++i)
    {
        GoalApply::StartResult const result = StartOption(botAI, bot, goals, ranked.options[i], i, now, log, word);
        if (result == GoalApply::StartResult::Started)
        {
            return true;
        }
        bool const asked = GoalApply::TripAsksPlan(goals, result);
        if (!first)
        {
            if (asked)
                return false;
            continue;
        }
        if (!i)
        {
            first->result = result;
            first->kind = ranked.options[i].kind;
            first->why = goals.notStarted;
        }
        first->stalled = first->stalled || result == GoalApply::StartResult::Stalled;
        first->asked = asked;
        if (asked)
            return false;
    }
    return false;
}

// The executor holds a target of the running order: a creature it fights, loot, an object it uses
bool TargetInHand(PlayerbotAI* botAI, GoalApply::BotGoals const& goals)
{
    NewRpgInfo::DoQuest const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    return goals.route.running && doing && !doing->held.targetGuid.IsEmpty() &&
           SameOrder(doing->order.order, *goals.route.running);
}

// Planner-7 PX2c: the node of the group's far stop the bot's status travels to; 0: no such trip
uint32 GroupTripOf(PlayerbotAI* botAI)
{
    NewRpgInfo::Travel const* travel = std::get_if<NewRpgInfo::Travel>(&botAI->rpgInfo.data);
    return travel ? travel->groupStop : 0;
}

// The zone of a travel node (NodeZones, as the far picks read it); 0: not known
uint32 ZoneOfNode(uint32 node)
{
    std::shared_ptr<NodeZones const> const zones = Zones();
    return zones ? zones->ZoneOf(TravelGraph::Instance().IndexOfId(node)) : 0;
}

// Planner-7 PX2c: a trip to a far stop the group has left ends as replaced (GoalApply::EndsLeftTrip), as an order's
// executor ends a replaced order: no failure and no memory, and the idle step gives the new route's first order. O(1)
void EndLeftTrip(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals)
{
    bool const carried = bot->GetTransport() || bot->IsInFlight() || bot->IsBeingTeleported();
    if (!GoalApply::EndsLeftTrip(goals, GroupTripOf(botAI), carried))
        return;
    goals.route.trip.left = 0;
    if (std::optional<QuestOrder> const order = goals.route.running)
        GoalApply::EndRouteOrder(goals, *order, QuestOrderEnd::Replaced, FailedNow(bot), false);
    RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, {.word = STOP_LEFT_WORD});
}

// Consolidation-4 CN25c: an event that did not fit where the route order stood (GoalApply::TellOrder) is a fault here
void LogUnfitEvents(Player* bot, GoalApply::BotGoals& goals)
{
    for (GoalApply::UnfitEvent const& unfit : goals.unfitEvents)
        LOG_WARN("playerbots", "[Order] Bot {}: the event '{}' does not fit an order that is '{}'", bot->GetName(),
                 OrderEventName(unfit.event), OrderPhaseName(unfit.phase));
    goals.unfitEvents.clear();
}

// Groups-guilds WS20a2 (WS.78): the running status against the fresh plan (GoalApply::YieldAtPlan) with its inputs: the
// way to its party's meeting place or its guild's meeting that leads, a transport under the bot, an errand at its stop
// (its vendor or trainer in hand), the running quest order's target
GoalApply::StatusYield YieldOf(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals)
{
    GoalApply::StatusAtPlan at;
    at.status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    at.waits = at.status == StatusEnd::STATUS_IDLE && GoalApply::RouteWaits(goals);
    at.meets = AtGuildMeeting(botAI);
    at.joinLeads = goals.plan && goals.plan->ranked.ok && Goals::AwaitedLeads(goals.plan->ranked, at.meets);
    at.aboard = bot->GetTransport() != nullptr;
    NewRpgInfo::Errands const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    at.targetInHand = (errands && errands->arrived) || TargetInHand(botAI, goals);
    // Groups-2 GR16 (GR.9): a company member's own need whose wish went leads the fresh plan and is not running yet;
    // the board is read for a company member only (U2: a bot whose company ended keeps an inert entry)
    Group const* group = bot->GetGroup();
    if (group && CompanyWishes::Board::Instance().Any() && goals.plan && goals.plan->ranked.ok &&
        !goals.plan->ranked.options.empty())
        if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
            purpose && purpose->kind == GroupPurposeRules::Kind::Company)
        {
            CompanyWishes::Errand const going =
                CompanyWishes::Board::Instance().Going(bot->GetGUID().GetRawValue(), group->GetGUID().GetCounter());
            Goals::Option const& first = goals.plan->ranked.options.front();
            GoalApply::Active const& running = goals.slot.Query();
            at.wishGoes = going.kind && static_cast<uint8>(first.kind) == going.kind && first.reason == going.reason &&
                          !(running.kind == first.kind && running.reason == first.reason);
        }
    return GoalApply::YieldAtPlan(at);
}

// Planner-7 PX2b: the bot has its seat or its guild meets, but the way there waits until it is off the transport, done
// at the errand's stop or done with the order's target; the hook then decides on the held plan again
bool JoinWaits(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals)
{
    return goals.plan && goals.plan->ranked.ok && Goals::AwaitedLeads(goals.plan->ranked, AtGuildMeeting(botAI)) &&
           YieldOf(botAI, bot, goals) == GoalApply::StatusYield::KeepsTarget;
}

// What the plan's switch weighs (Goals::ReplanDecision): the current goal, the held plan, the moments, the bot's
// weights, the order under way and the variation's draw
Goals::ReplanInput ReplanInputOf(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals const& goals,
                                 Goals::Delta const& moments)
{
    GoalApply::Active const& current = goals.slot.Query();
    Goals::ReplanInput in;
    in.current = {current.kind, current.target,     current.valuePerMinute, false,
                  false,        current.targetType, current.craftQuest};
    in.fresh = &goals.plan->ranked;
    in.delta = moments;
    // NQ8, NQ32: the plan's errand for a need at hand is the opportunity the replan picks up (a plan holds one errand)
    for (Goals::Option const& option : goals.plan->ranked.options)
        if (option.kind == Goals::GoalKind::Errand)
        {
            in.delta.needAtHand = Goals::NeedAtHand(option, bot->GetSpeed(MOVE_RUN));
            break;
        }
    Snapshot traits;
    traits.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    in.weights = Goals::FromTraits(traits);
    // Questing-4 QU34: the order under way and the work its quests have left, from the bot's log and the shared index;
    // a quest the bot does not hold, or an index still building, counts as all its work left
    in.orderRuns = GoalApply::OrderUnderWay(goals);
    if (in.orderRuns)
    {
        in.finishFirst = GoalApply::FinishesFirst(*goals.route.running, WorkLeftOf(bot));
        in.targetInHand = TargetInHand(botAI, goals);
    }
    // Questing-4 QU37c: the variation's draw
    in.botKey = bot->GetGUID().GetCounter();
    in.ordersDone = goals.ordersDone;
    in.variationTaken = goals.variationTaken;
    return in;
}

// A switch's chosen option starts (ConsiderSwitch, StartHeldVariation): a plan starts at most one new goal
GoalApply::StartResult StartReplan(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals,
                                   Goals::Replan const& replan, uint32 now)
{
    Goals::Ranked const& ranked = goals.plan->ranked;
    std::size_t index = 0;
    while (index < ranked.options.size() && !Goals::SameTarget(ranked.options[index], *replan.chosen))
        ++index;
    GoalApply::StartResult const result =
        StartOption(botAI, bot, goals, *replan.chosen, index, now, LogNow(bot), SWITCH_WORD, replan.variationSeed);
    GoalApply::NoteReplan(goals, replan);
    if (result != GoalApply::StartResult::Started)
    {
        NoteNotStarted(bot, result, replan.chosen->kind, goals.notStarted);
        return result;
    }
    goals.variationTaken = goals.variationTaken || replan.variationSeed.has_value();
    goals.planUsed = true;
    goalSwitches.fetch_add(1, std::memory_order_relaxed);
    return result;
}

// Planner PN24 (PN.32): a checkpoint whose ask the route held reads the held plan: its variation draw (Goals::
// HeldVariation), before the route's next order. True: the variation started. The moments stay for the next plan,
// which draws the same at the same checkpoint
bool StartHeldVariation(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now)
{
    if (!goals.plan)
        return false;
    std::optional<Goals::Replan> const replan =
        Goals::HeldVariation(ReplanInputOf(botAI, bot, goals, GoalApply::MomentsOf(goals)));
    return replan && replan->chosen && StartReplan(botAI, bot, goals, *replan, now) == GoalApply::StartResult::Started;
}

// Planner-4 PW4: a sickness rest's fresh plan, one row per plan while the bot's own status rests it out (upkeep
// sick_answer): the answer word, the sickness seconds left; alternatives the plan's first option's kind (value: the
// options), the slot's goal kind before the plan (value 1: held), why (the replan's reason or the start's word; value
// its number) and the slot's goal kind after the plan (value 1: the plan adopted the rest, GoalApply::AdoptsSickRest)
void WriteSickAnswer(Player* bot, GoalApply::BotGoals const& goals, std::string_view answer, char const* before,
                     std::string_view why, int whyValue, bool adopted)
{
    if (!WorldLog::Active())
        return;
    Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    float const seconds =
        sickness ? static_cast<float>(std::max<int32>(sickness->GetDuration(), 0)) / IN_MILLISECONDS : 0.0f;
    std::vector<Goals::Option> const* options = goals.plan ? &goals.plan->ranked.options : nullptr;
    bool const any = options && !options->empty();
    GoalApply::Active const& after = goals.slot.Query();
    bool const held = std::string_view(before) != "none";
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Upkeep, "sick_answer", answer, seconds,
        {{any ? Goals::KindWord(options->front().kind) : "none", options ? static_cast<float>(options->size()) : 0.0f},
         {before, held ? 1.0f : 0.0f},
         {why.empty() ? std::string_view("none") : why, static_cast<float>(whyValue)},
         {after.Is() ? Goals::KindWord(after.kind) : "none", adopted ? 1.0f : 0.0f}});
}

// Planner-10 PK2: a company's member without its share starts nothing (GoalApply::WaitsForShare). An external goal goes
// on, and a planner a test holds has no plan to wait for
bool HoldsForShare(PlayerbotAI* botAI, GoalApply::BotGoals& goals, uint32 now)
{
    return goals.shareWait.from && !goals.slot.HasExternal() && GoalsDataReady() && PlannerFree(botAI) &&
           GoalApply::WaitsForShare(goals.shareWait, botAI->planner.purposeBits & STATE_PURPOSE_KIND_BIT, now);
}

// A fresh plan (GoalApply::OnFreshPlan): for a planner goal ReplanDecision says stay, switch or pick up, and a switch
// starts the chosen option at once; during a fallback status the plan's best option starts the same way. The start
// ends the running status as interrupted; an option that cannot start ends nothing (counted). A sickness rest the
// bot's own status started is adopted: the SickWait goal and its row, the status runs on; also after a plan that
// started nothing else (planner-4 PW4: a first option that cannot start, a replan that stays over the goal the sickness
// interrupted). `orderReplacedNow`: this plan replaced the running order (planner PN7: the walk goes on, no stop for an
// errand)
void ConsiderSwitch(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 now, bool orderReplacedNow)
{
    // A plan the bridge paused starts nothing, a sick bot's neither (OnIdle holds the idle bot the same way)
    if (!goals.slot.Query().Is() &&
        GoalApply::StillPaused(goals, now, botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT)))
        return;
    // A fallback's plan is taken as an idle bot's (OnFreshPlan): a company member's waits for its share there too
    if (goals.inFallback && HoldsForShare(botAI, goals, now))
        return;
    // Questing-4 QU35 (review note 2): the moments since the last plan that decided; a Keep leaves them to the next
    Goals::Delta const moments = GoalApply::MomentsOf(goals);
    NewRpgStatus const status = botAI->rpgInfo.GetStatus();
    bool const sickRest = status == RPG_REST && bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    // Groups-guilds WS20a: the status rule (YieldAtPlan)
    bool const breaks = YieldOf(botAI, bot, goals) == GoalApply::StatusYield::Breaks;
    // WS20a2 (WS.78): a trip or an errand's walk breaks only for the way to its party's meeting place or its guild's
    // meeting (Goals::AwaitedLeads), the meeting's own status only for the party's. It starts now whoever started the
    // trip (the planner, a fallback, an order); the status ends `replaced`. A route goal that waits idle for this plan
    // (CN.72) weighs every switch
    bool const waits = status == RPG_IDLE && GoalApply::RouteWaits(goals);
    bool const joinEnds = breaks && !waits && GoalApply::STATUS_BREAKS[status] != GoalApply::StatusBreak::Any;
    GoalApply::FreshPlan const fresh = GoalApply::OnFreshPlan(goals, breaks, sickRest);
    char const* const before = goals.slot.Query().Is() ? Goals::KindWord(goals.slot.Query().kind) : "none";
    // Planner-4 PW4: the sickness rest becomes the plan's SickWait goal (GoalApply::AdoptSickRest) with its goal row
    auto const adoptRest = [&](bool started) -> bool
    {
        if (!GoalApply::AdoptSickRest(goals, breaks, sickRest, started, now))
            return false;
        Goals::Ranked const& ranked = goals.plan->ranked;
        LogGoal(bot, GoalApply::ChosenFirst(ranked, GoalApply::SickWaitIndex(ranked)), goals.plan->route);
        goalsApplied.fetch_add(1, std::memory_order_relaxed);
        return true;
    };
    // A test bot's trace (WT63c): what the fresh plan did; verdict -1 = no replan, result -1 = no start tried
    auto const probe = [&](int verdict, std::string const& reason, Goals::Option const* chosen, int result)
    {
        if (TestProbe::On(botAI->testConstraints))
            LOG_INFO("playerbots",
                     "[Probe] {} switch fresh {} status {} situation {} verdict {} reason {} chosen {}:{} "
                     "result {}",
                     bot->GetName(), static_cast<int>(fresh), static_cast<int>(status), moments.situation, verdict,
                     reason, chosen ? static_cast<int>(chosen->kind) : -1, chosen ? chosen->target : 0, result);
    };
    if (joinEnds)
    {
        // Only the leading Join or meeting: a refused start keeps the trip, it never starts another option in its place
        Goals::Option const& join = goals.plan->ranked.options.front();
        LogStrength(bot, goals);
        goals.planUsed = true;
        GoalApply::StartResult const result =
            StartOption(botAI, bot, goals, join, 0, now, LogNow(bot), JOIN_REPLACES_WORD);
        SpendPlanMoments(botAI, goals);
        if (result == GoalApply::StartResult::Started)
            goalSwitches.fetch_add(1, std::memory_order_relaxed);
        else
            NoteNotStarted(bot, result, join.kind);
        probe(-1, JOIN_REPLACES_WORD, &join, static_cast<int>(result));
        return;
    }
    if (fresh == GoalApply::FreshPlan::Take)
    {
        FirstRefusal first;
        LogStrength(bot, goals);
        bool const started = ApplyPlan(botAI, bot, goals, now, SWITCH_WORD, &first);
        if (!first.asked)
            SpendPlanMoments(botAI, goals);
        if (started)
            goalsApplied.fetch_add(1, std::memory_order_relaxed);
        else
        {
            // Planner-4 PW1 (PW.1): a fallback's plan that started nothing counts toward the no-option bound, as the
            // idle step's does (each plan is applied once: ApplyPlan marks it used); its row names the refusal
            if (!first.asked)
                GoalApply::BoundNoOption(goals, GoalApply::NotStartedReason(first.options, first.stalled),
                                         NoOptionBoundOf(botAI->testConstraints));
            NoteNotStarted(bot, first.result, first.kind, first.why);
        }
        bool const adopted = adoptRest(started);
        if (sickRest)
            WriteSickAnswer(bot, goals, "take", before,
                            started ? "started" : GoalApply::NotStartedWord(first.result, first.kind, first.why.path),
                            started ? 0 : static_cast<int>(first.kind), adopted);
        probe(-1, "take", nullptr, started ? 0 : static_cast<int>(first.result));
        return;
    }
    if (fresh == GoalApply::FreshPlan::Adopt)
    {
        // What a started SickWait records, without a start: the rest is already under way
        LogStrength(bot, goals);
        adoptRest(false);
        SpendPlanMoments(botAI, goals);
        WriteSickAnswer(bot, goals, "adopt", before, "", 0, true);
        probe(-1, "adopt", &goals.plan->ranked.options[GoalApply::SickWaitIndex(goals.plan->ranked)], 0);
        return;
    }
    if (fresh != GoalApply::FreshPlan::Replan)
    {
        if (sickRest)
            WriteSickAnswer(bot, goals, "keep", before,
                            !breaks                                 ? "not_preemptible"
                            : goals.slot.HasExternal()              ? "external"
                            : !goals.plan || !goals.plan->ranked.ok ? "plan_not_ok"
                                                                    : "",
                            0, false);
        probe(-1, "keep", nullptr, -1);
        return;
    }
    Goals::ReplanInput in = ReplanInputOf(botAI, bot, goals, moments);
    in.orderReplacedNow = orderReplacedNow;
    Goals::Replan const replan = Goals::ReplanDecision(in);
    LogStrength(bot, goals);
    GoalApply::DueMoments const due = GoalApply::MomentsDue(goals);
    SpendPlanMoments(botAI, goals);
    if (replan.verdict == Goals::ReplanVerdict::Stay || !replan.chosen)
    {
        GoalApply::NoteReplan(goals, replan);
        bool const adopted = adoptRest(false);
        if (sickRest)
            WriteSickAnswer(bot, goals, "replan", before, replan.reason, static_cast<int>(replan.verdict), adopted);
        probe(static_cast<int>(replan.verdict), replan.reason, replan.chosen ? &*replan.chosen : nullptr, -1);
        return;
    }
    GoalApply::StartResult const result = StartReplan(botAI, bot, goals, replan, now);
    if (GoalApply::TripAsksPlan(goals, result))
        GoalApply::GiveBackMoments(goals, due);
    bool const adopted = adoptRest(result == GoalApply::StartResult::Started);
    if (sickRest)
        WriteSickAnswer(bot, goals, "replan", before, replan.reason, static_cast<int>(replan.verdict), adopted);
    probe(static_cast<int>(replan.verdict), replan.reason, &*replan.chosen, static_cast<int>(result));
}

// A checked answer of the job the bot waited for: kept as its plan (in scope only)
void TakeGoals(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, Result const& result, uint32 now)
{
    GoalsAnswer const* answer = std::get_if<GoalsAnswer>(&result.payload);
    // A test's noplan row (WT63e) drops the answer as failed: the bot falls back
    if (!answer || !answer->plan || !TestConstraints::PlansTaken(botAI->testConstraints))
    {
        goals.lastFailed = true;  // a failed job answers without a plan (GoalsCompute)
        goals.lastRejected = false;
        Publish(bot, goals);
        return;
    }
    if (!InScopeNow(botAI))
    {
        scopeRefused.fetch_add(1, std::memory_order_relaxed);
        goals.lastRejected = true;
        goals.lastFailed = false;
        return;
    }
    // CN.74: the bot was told to do a quest, or that goal ended, since the job was asked: its route is not this bot's
    if (answer->plan->onlyQuest != GoalApply::OnlyQuestOf(goals))
    {
        goals.lastRejected = true;
        goals.lastFailed = false;
        botAI->planner.AskPlan(ASK_OTHER, Asker::Taken);
        return;
    }
    bool const wasReplaced = GoalApply::OrderReplaced(goals);
    std::shared_ptr<Goals::GoalPlan const> const lastPlan = goals.plan;
    // Questing-4 QU34: the breaking moments since the last plan taken. A plan taken answers the bot's state version, so
    // the first one after a node seen empty, a death or a stall was asked after it (NodeSeenEmpty,
    // PlayerbotAI::DoNextAction and the stall net move the version on). A stall is a moment of the plan's switch too
    // (QU35)
    GoalApply::OrderAtPlan at;
    at.emptied = std::exchange(botAI->planner.emptied, false);
    at.died = std::exchange(botAI->planner.died, false);
    at.stalled = std::exchange(botAI->planner.stalled, false);
    goals.stall = goals.stall || at.stalled;
    // CN.70: a questing group's share ends an order given for another stop. An order this plan ends waits for the
    // target the executor holds (RefreshRoute; TargetEnded in the planner's tick)
    bool const questing = botAI->planner.purposeBits & STATE_PURPOSE_KIND_BIT;
    at.stopNumber = questing ? QuestGroupBoard::Instance().ReadShare(bot->GetGUID().GetRawValue()) : 0;
    at.share = at.stopNumber != 0;
    at.targetInHand = TargetInHand(botAI, goals);
    // A member's plan without a share (a new roster's plan is still being made) says nothing about the group's stop
    at.trip = questing && !at.share ? 0 : GroupTripOf(botAI);
    at.zone = ZoneOfNode;
    // Planner-5 PY17a: the new route's orders are tested as StartRoute tests them. The log is read once a take, and
    // only for a running order or the row that names the first order (LogFirstStop)
    at.mapId = bot->GetMapId();
    at.leaves = !bot->GetMap()->Instanceable();
    if ((goals.route.running && !goals.route.trip.alone) || WorldLog::Active())
    {
        at.memory = NodesNow(bot, goals);
        at.alone = !bot->GetGroup();
        at.open = NewRpgInternal::OrderNeedOpen(botAI, bot);
        at.inLog = [bot](uint32 quest) { return InLog(bot, quest); };
    }
    GoalApply::PlanLook const look = GoalApply::TakePlan(goals, answer->plan, result.takenMs, std::move(at));
    goals.planVersion = result.stateVersion;
    GoalApply::AnswerShareWait(goals.shareWait);
    // NQ32: the repair's level, the needs list's wanted stock and training rise at the plan that first finds them: the
    // rise row, as the pressure trigger writes it for the bags (WorldTravel::LogLevelRose). The repair's here too: a
    // repair picked up at hand was done before the trigger's next look
    if (answer->plan->repairLevel > (lastPlan ? lastPlan->repairLevel : WorldTravel::NeedLevel::None))
        WorldTravel::LogLevelRose(bot, "repair", answer->plan->repairLevel);
    if (answer->plan->stockWanted & ~(lastPlan ? lastPlan->stockWanted : 0))
        WorldTravel::LogLevelRose(bot, "stock", WorldTravel::NeedLevel::Wanted);
    if (answer->plan->trainingWanted && !(lastPlan && lastPlan->trainingWanted))
        WorldTravel::LogLevelRose(bot, "training", WorldTravel::NeedLevel::Wanted);
    // A plan with no option starts no goal, so no start writes its row: written here, so every plan taken that ranked
    // nothing shows in the log (none:0)
    if (answer->plan->ranked.options.empty())
        LogGoal(bot, answer->plan->ranked, answer->plan->route);
    // A route goal's running order (questing WQ18b): its executor learns whether the new route replaces it
    // (RefreshRoute). If so, its next tick ends the order as replaced and the new route's first order follows; the
    // goal's row is written again for the new route, once, after the switch (part 3; questing-3 QT13)
    bool const replaced = GoalApply::OrderReplaced(goals);
    std::uint32_t const changesAtPlan = goals.slot.Changes();
    if (goals.route.running)
    {
        NewRpgInternal::MarkOrderReplaced(botAI, *goals.route.running, replaced, goals.route.why);
        NewRpgInternal::MarkOrderNeeds(botAI, *goals.route.running);  // questing-3 QT46
        // Questing-3 QT13: a plan that keeps it says how, once per order and way
        if (GoalApply::OrderKept const kept = GoalApply::KeptBy(goals, look); kept != GoalApply::OrderKept::None)
            NewRpgInternal::MarkOrderKept(botAI, *goals.route.running, kept == GoalApply::OrderKept::Working);
        // Questing-3 QT30: a route that begins with the running order keeps it; where that order had reported its
        // node as seen empty, it waits there for the time this plan prices the stay at
        if (std::optional<float> const minutes = GoalApply::KeptMinutes(goals, look))
            NewRpgInternal::MarkOrderWaits(botAI, *goals.route.running, *minutes);
    }
    // A wanted material only creatures too far above the bot give (professions WR20c): one skip row per change
    Goals::GoalPlan const& taken = *answer->plan;
    // A due stop of its own whose list this plan's snapshot left out (NR14c): the next snapshot seeks it
    if (taken.ownStopsSkipped)
        botAI->planner.AskPlan(ASK_OTHER, Asker::Taken);
    if (taken.gatherRefusedItem && WorldLog::Active() &&
        (!lastPlan || lastPlan->gatherRefusedItem != taken.gatherRefusedItem))
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                           Professions::ChoiceWord(Professions::Choice::Skip),
                           Professions::ReasonWord(Professions::Reason::TooDangerous), taken.gatherRefusedLevels, {},
                           taken.gatherRefusedItem);
    // Bags above the gather status's limit refused the circuit (professions WPC9): one skip row per change
    if (taken.gatherBagsFull && WorldLog::Active() && (!lastPlan || !lastPlan->gatherBagsFull))
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Skip),
            Professions::ReasonWord(Professions::Reason::BagsFull), static_cast<float>(taken.gatherBagsFull));
    // A bot without a weapon was refused creature stops (professions WPC10): one skip row per change
    if (taken.gatherUnarmed && WorldLog::Active() && (!lastPlan || !lastPlan->gatherUnarmed))
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Skip),
            Professions::ReasonWord(Professions::Reason::Unarmed), static_cast<float>(taken.gatherUnarmed));
    // A doable class quest the plan found failed (no way to its giver): completed here, on the bot's map thread (WU21a)
    if (!answer->plan->classFailed.empty())
        ClassQuestCompletion::CompleteFailed(bot, answer->plan->classFailed);
    // WPC45b: the skill path's quest whose next place no way leads to is left out of the next bills (its route_gap row
    // names it as craft_quest); one farther than it is worth is told once
    if (taken.craftNoWay)
        GoalApply::NoteCraftNoWay(goals.craftTrips, taken.craftNoWay, now);
    if (GoalApply::TellCraftFar(goals.craftTrips, taken.ranked.craftTooFar) && WorldLog::Active())
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                           Professions::ChoiceWord(Professions::Choice::Skip),
                           Professions::ReasonWord(Professions::Reason::TooFar), taken.ranked.craftFarMinutes, {},
                           taken.ranked.craftTooFar);
    std::shared_ptr<SkillPath::Path const> const before = std::exchange(goals.path, answer->path);  // WR11
    goals.pathMs = answer->path ? result.takenMs : 0;
    goals.gatherRates = answer->gatherRates;  // WR13c: the pass-by gate's rates
    if (goals.path)
    {
        TakeSecondChoice(botAI, bot, before.get(), *goals.path);
        NoteWantedRecipes(bot, before.get(), *goals.path);
        NoteMissedRecipes(bot, *goals.path, goals.missedDay);
        NoteChosenQuest(bot, before.get(), *goals.path);
    }
    // A recipe item the bot can use is learned at once (professions WR14c, PLAN 3.9): each plan taken looks at the
    // bags, out of a fight, so a looted, bought or mailed recipe enters the next plan's path
    if (botAI->KeepsPossessions() && bot->IsAlive() && !bot->IsInCombat())
        botAI->DoSpecificAction("use random recipe", Event(), true);
    if (WorldLog::Active())
    {
        for (GapRow const& row : RouteGapRows(answer->plan->routeGaps))
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::RouteGap, row.choice, row.reason, row.value);
        LogDangerLeft(bot, goals, *answer->plan);
        LogRoute(bot, look, *answer->plan, Goals::IsInterlude(goals.slot.Query().kind));
    }
    Goals::Ranked const& ranked = answer->plan->ranked;
    switch (GoalApply::NoteShort(goals, ranked.shortfallCopper, ranked.shortKind))
    {
        case GoalApply::ShortChange::Begin:
            EventLog::Emit(bot, EventLog::EventType::NeedShort, goals.shortKind.c_str(), 1,
                           static_cast<int64>(ranked.shortfallCopper));
            break;
        case GoalApply::ShortChange::End:
            EventLog::Emit(bot, EventLog::EventType::NeedShort, goals.shortKind.c_str(), 0, 0);
            break;
        default:
            break;
    }
    AnswerOffers(botAI, bot, goals, ranked);
    ConsiderSwitch(botAI, bot, goals, now, replaced && !wasReplaced);
    goals.joinWaits = JoinWaits(botAI, bot, goals);
    if (GoalApply::RouteRowDue(replaced, wasReplaced, changesAtPlan, goals.slot))
        goals.routeDues.rowDue = true;  // planner-2 PT9: written when the new route's first order starts
    // Guilds WGU3b: why the bot does not go to its guild's meeting; that it goes is written at the start (StartGoal),
    // and what ends its way or its wait by the status
    if (std::optional<Goals::MeetingAnswer> const& answered = ranked.meetingAnswer;
        answered && answered->word != GuildRules::AttendanceWord(GuildRules::Attendance::Comes) &&
        !AtGuildMeeting(botAI))
        NoteAttendance(botAI, bot, answered->word, answered->guild, answered->start, answered->walkMinutes);
    // Groups-2 GR18: a person's invitation is answered by the plan taken after it came (one atomic load while none)
    if (PersonInvites::Instance().Any())
        if (std::optional<PersonInvites::Note> const note = PersonInvites::Instance().Take(bot->GetGUID().GetCounter()))
            AnswerPersonInvite(bot, *note, &ranked, &goals);
    Publish(bot, goals);
}
}  // namespace

// The upkeep row sick_area at recover's hand-over of a sick bot (NR3): the safe area it stands in, the sickness left,
// and the stone's word as its alternative (Goals::SickStoneWord), from the facts the plan reads
void WriteSickArea(PlayerbotAI* botAI, Snapshot const& snapshot)
{
    if (!WorldLog::Active())
        return;
    Player* bot = botAI->GetBot();
    std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr;
    Aura const* sickness = bot->GetAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    float const seconds =
        sickness ? static_cast<float>(std::max<int32>(sickness->GetDuration(), 0)) / IN_MILLISECONDS : 0.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "sick_area",
                       indexes ? Upkeep::SafeAreaWord(SafeAreasHere(bot, *indexes)) : "unknown", seconds,
                       {{Goals::SickStoneWord(snapshot, Goals::FromTraits(snapshot)), 0.0f}});
}

namespace
{
// Logic cost LI19: the askers of the changed parts of the state key
void AskKeyChange(Planner::BotState& state, uint32 changed)
{
    constexpr uint32 ZONE_BITS = (STATE_SICK_BIT - 1) & ~STATE_LEVEL_MASK;
    constexpr uint32 PURPOSE_BITS = ~(STATE_PURPOSE_BIT - 1) & ~STATE_SCOPE_BIT;
    constexpr std::array<std::pair<uint32, Asker>, 7> PARTS = {{{STATE_LEVEL_MASK, Asker::Level},
                                                                {ZONE_BITS, Asker::Zone},
                                                                {STATE_SICK_BIT, Asker::Sick},
                                                                {STATE_ALIVE_BIT, Asker::Life},
                                                                {STATE_GROUP_BIT, Asker::Group},
                                                                {PURPOSE_BITS, Asker::Purpose},
                                                                {STATE_SCOPE_BIT, Asker::Scope}}};
    for (auto const& [bits, who] : PARTS)
        if (changed & bits)
            state.AskPlan(ASK_SITUATION, who);
}

// Logic cost LI19: one `planner asker:` row a job, so they add up to `planner submit`; a job with several askers
// counts as `several`, and each of them in `planner asked with:`
void CountAskers(Planner::BotState const& state)
{
    if (!PerfMonitor::IsEnabled())
        return;
    if (!state.lastSnapshotMs)
    {
        CountRow("planner asker: first");
        return;
    }
    if (!state.askers)
    {
        CountRow("planner asker: none");
        return;
    }
    bool const several = !std::has_single_bit(state.askers);
    if (several)
        CountRow("planner asker: several");
    std::string const prefix = several ? "planner asked with: " : "planner asker: ";
    for (std::size_t i = 0; i < ASKER_WORDS.size(); ++i)
        if (state.askers & (uint64(1) << i))
            CountRow((prefix + ASKER_WORDS[i]).c_str());
}

// The goals job: the snapshot with the current goal, the plan's kept quests and the log quests' ages
void SubmitGoals(PlayerbotAI* botAI, Player* bot, Planner::BotState& state, uint32 now)
{
    GoalsInputs inputs = GoalsInputsOf(botAI, bot, state.stateVersion, now);
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    // Groups and guilds WS13a (WS.26, WS.34): a questing member's inputs go to its group's board, which asks the
    // group's job when its plan is older; the job plans with the member's share of the group's plan as its route,
    // which the compute holds (Situation::route is not owned)
    // (a test's `noleave` row: its breaks ask no review, so it never leaves by the one rule)
    std::shared_ptr<Goals::RoutePlan const> const share =
        QuestShare(bot, goals, inputs, goals.checkpoint, !TestConstraints::KeepsQuestGroup(botAI->testConstraints));
    // Groups and guilds WS13c, trigger 2 (WS.34): at the bot's moment, a friend online in its zone within the level gap
    // is asked about
    QuestGroupBoard::Instance().AtMoment(bot, inputs);
    // NR3c: the job plans from the snapshot's hand-over (the sick gate), so the edge is the snapshot's as much as the
    // errand trigger's (NoteSickOpen): an edge seen here writes its row only, the job is the plan; a hand-over this
    // snapshot found closed is the trigger's edge again (run 1: a plan that rested on a closed snapshot after the
    // trigger had seen it open waited 290 s for another change; an errand begun on the snapshot's hand-over wrote its
    // row only at its end)
    if (inputs.snapshot.sickMs && GoalApply::SickOpenChanged(goals, inputs.snapshot.sickErrandOpen))
        WriteSickArea(botAI, inputs.snapshot);
    Compute compute = GoalsCompute(inputs.situation, inputs.rates, std::move(inputs.pathInputs));
    if (share)
        compute = [inner = std::move(compute), share](Snapshot const& taken) { return inner(taken); };
    // A test's slowplan row: the worker waits before the job, so the plan comes late (a worker a bot; tests only)
    if (TestConstraints::PlansSlowed(botAI->testConstraints))
        compute = [inner = std::move(compute)](Snapshot const& taken)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(TestConstraints::SLOW_PLAN_MS));
            return inner(taken);
        };
    Job job{JobKind::Goals, std::move(inputs.snapshot), std::move(compute)};
    state.jobClass = AskClassOf(!state.lastSnapshotMs, state.dueWhy);
    asks[static_cast<std::size_t>(state.jobClass)].fetch_add(1, std::memory_order_relaxed);
    CountRow(ASK_ROWS[static_cast<std::size_t>(state.jobClass)]);
    // Questing-4 QU35: one row a job, its moment and the seconds since the bot's previous job, so the nights count
    // plans by moment
    if (WorldLog::Active())
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::PlanMoment, ASK_WORDS[static_cast<std::size_t>(state.jobClass)],
            Goals::KindWord(goals.slot.Query().kind),
            state.lastSnapshotMs ? static_cast<float>(getMSTimeDiff(state.lastSnapshotMs, now)) / IN_MILLISECONDS
                                 : 0.0f);
    CountAskers(state);
    if (state.pending)  // LI19: the job still out is overtaken, its result never taken
        CountRow("planner refused: replaced");
    // A count noted while this job was only due (OnIdle) is this job's; one noted for a job that was out is not
    state.spareNoted = state.spareNoted && !state.pending;
    state.lastSnapshotMs = std::max<uint32>(now, 1);
    state.snapshotDue = false;
    state.dueWhy = 0;
    state.askers = 0;
    state.jobVersion = state.stateVersion;
    goals.jobOut = Pool().Submit(bot->GetGUID().GetRawValue(), std::move(job));
    state.pending = goals.jobOut;
}
}  // namespace

PlannerPool& Pool()
{
    static PlannerPool pool;
    return pool;
}

void StartPlanner()
{
    // Groups and guilds WS3b: what joining an elite request is worth (before any planner job runs)
    Goals::OfferWorths()[Goals::PURPOSE_KIND_ELITE] = &Goals::EliteJoinOffer;
    Pool().Start(sPlayerbotAIConfig.WorldTravel.PlannerThreads, RecordPerf);
    LOG_INFO("server.loading", "Planner pool started: {} worker thread(s)", Pool().Stats().threads);
}

void StopPlanner() { Pool().Stop(); }

RouteCostInputs RouteCostInputsNow()
{
    RouteCostInputs inputs;
    inputs.stuck = TravelRoute::StuckBook::Instance().Current();
    inputs.params = TravelRoute::ConfiguredParams();
    // A fly leg is priced by its straight bound, not flown: no flight search in a job, so its searches stay short
    inputs.params.flightMaps = nullptr;
    return inputs;
}

TravelCost JobTravel(RouteCostInputs const& inputs, TravelRoute::Snapshot const& bot, uint32 cap)
{
    if (!TravelGraph::Instance().IsReady())
        return {};
    auto const record = [](RouteCostCounts const& counts)
    {
        routeCosts.Add(counts);
        if (counts.searches)
            if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner route cost"))
                row->Record(counts.micros);
    };
    return RouteCost::Hook(std::make_shared<RouteCost>(TravelGraph::Instance(), bot, inputs, cap, record));
}

namespace
{
// Questing-4 QU35 (3.6 rule 3): the stall net's tick (StallNet.h). Watched: a planner goal of a kind without a hard end
// of its own while its run and the status that carries it out run and the bot lives. A full window without progress
// asks once (ASK_STALL, a breaking moment: OrderAtPlan) and ends the status as the order's own ends do, stall_net: a
// route order's end remembers its node (GoalApply::FailOfEnd), any other run ends timed out and EndRun judges it. The
// bot's progress is read at a window's start and end only
void StepStallNet(PlayerbotAI* botAI, Player* bot, Planner::BotState& state, uint32 now)
{
    GoalApply::BotGoals const& goals = *state.goals;
    GoalApply::Active const& goal = goals.slot.Query();
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    // CN.74: a route of one quest is worked by the rules of every quest
    bool const planned = goal.source == GoalApply::Source::Planner || goal.onlyQuest;
    bool const watched = planned && goals.run.running && bot->IsAlive() && GoalApply::StallWatched(goal.kind, status);
    // QU35a: held where the bot does not work the goal: flight, a transport, a quest order's way or its respawn wait
    Planner::QuestOrderRun const* order = nullptr;
    if (NewRpgInfo::DoQuest const* quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data))
        order = &quest->order;
    bool const held = watched && GoalApply::StallHeld(status, bot->IsInFlight() || bot->GetTransport(),
                                                      order && !order->arrivedAt, order && order->wait.sitting);
    StallStep const step = StepStall(state.stallNet, watched, held, bot->IsInCombat(), now);
    if (step == StallStep::None)
        return;
    ProgressMark const mark{LogNow(bot), XpNow(bot), goals.run.gainCounts ? GainNow(bot, goals.run.kind) : 0};
    if (step == StallStep::Begin)
    {
        state.stallNet.mark = mark;
        return;
    }
    if (!JudgeStall(state.stallNet, mark, goals.run.xpCounts, goals.run.gainCounts, now))
        return;
    ++state.stateVersion;  // a job out from before the stall would answer for the order it ends
    state.AskPlan(ASK_STALL, Asker::Stall);
    state.stalled = true;
    RpgStatus::End(botAI, StatusEnd::Outcome::TimedOut, {.word = QuestOrderEndName(QuestOrderEnd::Stall)});
}
}  // namespace

void AwaitShare(PlayerbotAI* botAI, uint64 from)
{
    GoalApply::OpenShareWait(GoalsOf(botAI, botAI->GetBot()).shareWait, from, std::max<uint32>(getMSTime(), 1));
    SituationChanged(botAI, Asker::Share);
}

void PlannerHook(PlayerbotAI* botAI, Player* bot, bool const sick)
{
    RowTimer const timer("planner hook");
    // The scope (KeepsPossessions: two flags and the master) is compared on every update, beside the state key, so a
    // master that changes nothing in the key still takes the bot out of scope. Bit 31 keeps the verdict
    Planner::BotState& state = botAI->planner;
    uint32 const key =
        StateKey(bot, sick) | PurposeKey(botAI->planner, bot) | (botAI->KeepsPossessions() ? STATE_SCOPE_BIT : 0);
    if (key != state.stateKey)
    {
        uint32 const changed = key ^ state.stateKey;
        state.stateKey = key;
        ++state.stateVersion;
        AskKeyChange(state, changed);
        if (state.goals)
        {
            state.goals->situationChanged = true;
            GoalApply::EndSickStone(*state.goals, sick);
        }
        // Planner-10 PK2: a new company member waits for its first share, whichever plan of the group gives it
        if ((changed & key & STATE_PURPOSE_KIND_BIT) && (key & STATE_SCOPE_BIT))
            if (std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
                purpose && purpose->kind == GroupPurposeRules::Kind::Company)
                if (GoalApply::ShareWait& wait = GoalsOf(botAI, bot).shareWait;
                    !GoalApply::ShareWaitRuns(wait, getMSTime()))
                    GoalApply::OpenShareWait(wait, 1, 0);
    }
    // Groups-2 GR18: a person's invitation no plan answered within its bound is declined `busy` (one atomic load while
    // none is held)
    if (PersonInvites::Instance().Any())
        if (std::optional<PersonInvites::Note> const late =
                PersonInvites::Instance().TakeLate(bot->GetGUID().GetCounter(), getMSTime()))
            AnswerPersonInvite(bot, *late, nullptr, nullptr);
    if (!(state.stateKey & STATE_SCOPE_BIT))
        return;
    // A test's hold on the planner (TestConstraints): no jobs, no goals taken but for a quest it is told to do
    if (!PlannerFree(botAI))
        return;
    // A change of the bot's assembly offers plans again (groups and guilds WS12c); looked at only while the planner
    // runs, so a hold's release still sees the change
    if (OffersChanged(state, bot, botAI->testConstraints, botAI->testCrew.load(std::memory_order_relaxed)))
        SituationChanged(botAI, Asker::Offers);
    if (MeetingDue(state, bot, getMSTime()))
        SituationChanged(botAI, Asker::Meeting);
    // Groups and guilds WS13a (WS.34): a questing member's group published a newer plan than its last job read; its
    // share is a moment, taken at the end of its running order as any new route (one atomic load while no questing
    // group has a board entry); WS13b: so is a change of who is away by the bot's view, and the end of a wait
    if (state.purposeBits & STATE_PURPOSE_KIND_BIT)
        if (Group* group = bot->GetGroup())
        {
            AwayView const view = AwayViewOf(bot, group);
            if (QuestGroupBoard::Instance().ShareWaiting(bot->GetGUID().GetRawValue(), view.known, view.away))
                state.AskPlan(ASK_SITUATION, Asker::Share);
            // WS13c (WS.36): the one rule at a break, an activity, an interlude too long: the member leaves; groups-2
            // GR16: a company member's wish steps (a going own need asks its plan)
            bool asks = false;
            if (QuestGroupLeave(botAI, bot, group, state.goals.get(), asks))
                return;
            if (asks)
                SituationChanged(botAI, Asker::Wish);
        }
    // A running order a plan replaces once the executor's target ends
    // (OrderLeave::AtTargetEnd) is replaced when the executor holds no target any more
    if (state.goals && state.goals->route.state.leave == OrderLeave::AtTargetEnd)
    {
        NewRpgInfo::DoQuest const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
        if ((!doing || doing->held.targetGuid.IsEmpty()) && GoalApply::TargetEnded(*state.goals))
            NewRpgInternal::MarkOrderReplaced(botAI, *state.goals->route.running, true, state.goals->route.why);
    }
    if (state.goals && state.goals->route.trip.left)
        EndLeftTrip(botAI, bot, *state.goals);
    if (state.goals && !state.goals->unfitEvents.empty())
        LogUnfitEvents(bot, *state.goals);

    uint32 const now = getMSTime();
    if (state.goals)
    {
        StepStallNet(botAI, bot, state, now);
        // Planner-3 PV6: a hold for a respawn ended: its nodes are no longer known empty, and a plan is asked
        std::vector<uint32> const back =
            QuestAside::HoldsEnded(state.goals->questRounds, GameTime::GetGameTime().count() * 1000ULL);
        if (!back.empty())
        {
            std::erase_if(state.goals->emptied, [&back](auto const& seen)
                          { return std::find(back.begin(), back.end(), seen.node) != back.end(); });
            ++state.stateVersion;
            state.AskPlan(ASK_OTHER, Asker::RespawnHold);
        }
        // Planner-7 PX2b: nothing holds the seated bot any more: the held plan's way to its party starts. A plan from
        // before a change of the situation waits for the one asked at the change
        if (GoalApply::BotGoals& goals = *state.goals;
            goals.joinWaits && goals.planVersion == state.stateVersion && !JoinWaits(botAI, bot, goals))
        {
            goals.joinWaits = false;
            ConsiderSwitch(botAI, bot, goals, now, false);
        }
    }

    if (state.pending)
    {
        GoalApply::BotGoals* const goals = state.goals.get();
        if (std::optional<Result> const result = Pool().TryTake(bot->GetGUID().GetRawValue()))
        {
            // The pool keeps only the newest job's result (Submit), so this is the job the bot waits for; after a
            // reset of the AI (no job out) it is taken and counted but applied to nothing
            state.pending = false;
            state.spareNoted = false;
            Verdict const verdict = Recheck(*result, {bot->IsAlive(), state.stateVersion});
            Pool().CountVerdict(verdict);
            if (verdict == Verdict::Version)  // LI19: the situation moved on since the job was asked
                CountRow("planner refused: version");
            else if (verdict == Verdict::Dead)
                CountRow("planner refused: dead");
            if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63c): a result not used is no plan
                LOG_INFO("playerbots", "[Probe] {} plan result verdict {}", bot->GetName(), static_cast<int>(verdict));
            if (goals && goals->jobOut)
            {
                goals->jobOut = false;
                if (verdict == Verdict::Use)
                {
                    TakeGoals(botAI, bot, *goals, *result, now);
                    NoteShareTaken(bot, *goals);
                    NoteCompanyWish(bot, *goals);
                }
                else
                {
                    goals->lastRejected = true;
                    goals->lastFailed = false;
                }
            }
            // The change that refused it may have asked nothing (a danger entry, a service's end)
            if (verdict == Verdict::Version && !state.snapshotDue)
                state.AskPlan(ASK_OTHER, Asker::Refused);
        }
        // A job that still waits or runs is waited for however long the queue is: only one that left no result
        // (failed, or its result expired untaken) is lost
        else if (getMSTimeDiff(state.lastSnapshotMs, now) > RESULT_KEEP_MS &&
                 !Pool().Outstanding(bot->GetGUID().GetRawValue()))
        {
            state.pending = false;  // the bot keeps today's pick and asks again (questing-4 QU35: no clock would)
            state.spareNoted = false;
            state.AskPlan(ASK_OTHER, Asker::Lost);
            if (goals)
            {
                goals->jobOut = false;
                goals->lastFailed = true;  // a lost job (failed, or waiting at Stop)
                goals->lastRejected = false;
            }
            // An expired result is counted by the pool already: lost counts only jobs that left none
            if (!Pool().ForgetExpired(bot->GetGUID().GetRawValue()))
                pendingLost.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // The job out answers the bot's situation: its result is waited for. One asked before the situation changed would
    // be refused (Recheck), so the next goes out without waiting for it: the pool puts it in the old one's place in
    // the queue and keeps no result of the old one
    if (state.pending && state.jobVersion == state.stateVersion)
        return;

    uint32 const sinceSnapshot = getMSTimeDiff(state.lastSnapshotMs, now);
    bool const first = !state.lastSnapshotMs;
    // Questing-4 QU35: a plan is asked for at moments (AskPlan), with one clock since planner-3 PV3 (PV.1): a bot in a
    // fallback status asks every FALLBACK_ASK_MS, so its idling ends at the first plan with an option that can start;
    // the same clock asks for a refused stone's next try (planner-5 PY25)
    if (!first && state.goals &&
        GoalApply::FallbackAskDue(state.goals->inFallback || GoalApply::StoneWaits(*state.goals), sinceSnapshot,
                                  FallbackAskMsOf(botAI->testConstraints)))
        state.AskPlan(ASK_OTHER, Asker::Fallback);
    bool const due = first || state.snapshotDue;
    if (GoalsDataReady())
    {
        bool const paced = !first && sinceSnapshot < GoalApply::MIN_SNAPSHOT_MS &&
                           !(state.goals && GoalApply::ShareWaitRuns(state.goals->shareWait, now));
        if (!due || paced)
            return;
        if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63c): why a job goes out
            LOG_INFO("playerbots", "[Probe] {} snapshot submitted flag {} since {} key {:x}", bot->GetName(),
                     state.snapshotDue, sinceSnapshot / IN_MILLISECONDS, state.stateKey);
        RowTimer const submitTimer("planner submit");  // logic cost LG4
        SubmitGoals(botAI, bot, state, now);
        return;
    }
}

namespace
{
// CN.72: the idle bot's route goal waits for the plan that is being made (GoalApply::WaitsForPlan); a wait counts once
bool HoldsForPlan(Planner::BotState const& state, GoalApply::BotGoals& goals, uint32 now)
{
    if (!GoalApply::WaitsForPlan(goals, state.pending || state.snapshotDue, now))
        return false;
    if (!std::exchange(goals.waitCounted, true))
        planWaits.fetch_add(1, std::memory_order_relaxed);
    return true;
}
}  // namespace

IdleStep OnIdle(PlayerbotAI* botAI, Player* bot)
{
    Planner::BotState& state = botAI->planner;
    if (!(state.stateKey & STATE_SCOPE_BIT))
        return {};
    uint32 const now = getMSTime();
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);

    // A plan the bridge paused: the bot stands idle until resumed, or while it stays (GoalApply::StillPaused)
    if (GoalApply::StillPaused(goals, now, botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT)))
        return {false, true, "paused"};
    if (HoldsForShare(botAI, goals, now))
    {
        if (GoalApply::ViewStale(goals))
            Publish(bot, goals);
        return {false, true, "plan_wait"};
    }
    // Planner PN24: the own end whose ask the status end held (GoalApply::StatusEndAsks), spent at this step: the route
    // goes on, or the ask is made below (OwesAsk)
    std::optional<QuestOrderEnd> const heldAsk = std::exchange(goals.heldAsk, std::nullopt);

    uint32 const onlyQuest = GoalApply::OnlyQuestOf(goals);
    // The current goal goes on: the route's next order (questing WQ18b: StartRoute
    // gives the order again when its executor did not end it), or the goal an interlude interrupted. A goal whose
    // executor ended ends its run (GoalApply::EndRun): its key stalls when it made
    // no progress, unless its status was ended from outside (GoalApply::NoteStatusEnd); its executor starting
    // again clears that mark
    if (goals.slot.Query().Is())
    {
        GoalApply::Active const current = goals.slot.Query();
        bool const routeRuns = goals.run.running && GoalApply::RunsRoute(current);
        // Planner PN24 (PN.32): the checkpoint of a held ask reads the held plan: its variation, before the next order.
        // A job out or due draws it from the fresh plan instead (ConsiderSwitch)
        // No plan's trip replaces an external goal
        if (routeRuns && !goals.slot.HasExternal() && heldAsk == QuestOrderEnd::Done && !state.pending &&
            !state.snapshotDue && StartHeldVariation(botAI, bot, goals, now))
        {
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        if (HoldsForPlan(state, goals, now))
            return {false, true, "plan_wait"};
        char const* const resumeWord = goals.route.resumeWord;  // an interlude's end found the start waiting
        bool const goesOn = routeRuns && StartRoute(botAI, bot, goals, current.target,
                                                    resumeWord ? resumeWord : WorldLog::STATUS_REASON_OTHER);
        if (goesOn)
        {
            GoalApply::EndPlanWait(goals);
            // The bot holds its next order, and an order's own end the route went on from alone asked for a plan
            // (PN24: the guard of AsksAtStatusEnd; a failure end asks, and is not counted): once a job
            AskClass const asked = state.pending       ? state.jobClass
                                   : state.snapshotDue ? AskClassOf(!state.lastSnapshotMs, state.dueWhy)
                                                       : AskClass::Count;
            if (asked == AskClass::StatusEnd && goals.ownEndAsked && !std::exchange(state.spareNoted, true))
            {
                asksSpare.fetch_add(1, std::memory_order_relaxed);
                CountRow("planner ask spare");
            }
            GoalApply::ContinueRun(goals);
            (resumeWord ? goalsResumed : goalsContinued).fetch_add(1, std::memory_order_relaxed);
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        // Questing-3 QT5a: a far goal that arrived is the near route's; its arrival's order ended before the plan it
        // asked for came: the goal waits for that plan while one is coming (a job out or due), so the plan's switch
        // weighs a move against it by the bot's margin. No job coming: it ends as any goal
        if (goals.run.running && GoalApply::RunsRoute(current) && GoalApply::AwaitsPlan(goals) &&
            (state.pending || state.snapshotDue))
            return {false, true, "awaits_plan"};
        // Questing-classic QC9: a told quest's goal waits for that quest's next plan
        if (bool const jobComing = state.pending || state.snapshotDue;
            GoalApply::ToldQuestGoesOn(goals, heldAsk.has_value(), jobComing))
        {
            if (!jobComing)
                state.AskPlan(ASK_STATUS_END, Asker::StatusEnd);
            return {false, true, "plan_wait"};
        }
        if (std::exchange(goals.route.resumeWord, nullptr))
            NoteResumeNotStarted(bot, current, GoalApply::Executor::Route);
        if (goals.run.running && !Goals::IsInterlude(current.kind))
            GoalApply::EndRun(goals, LogNow(bot), XpNow(bot), GameMs(), bot->GetLevel(), GainNow(bot, goals.run.kind));
        NoteStalled(bot, goals);
        std::uint32_t const behindMs = goals.slot.PreviousStartedMs();
        if (goals.slot.End(now))
        {
            GoalApply::FollowStrength(goals, behindMs);  // strength SG8: an earning goes on after the needs' trip
            GoalApply::Active const resumed = goals.slot.Query();
            if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): the clock without the interlude
                LOG_INFO("playerbots", "[Probe] {} resumes kind {}: its order counts {:.1f} of {:.1f} min{}",
                         bot->GetName(), static_cast<int>(resumed.kind), goals.slot.MinutesSince(now), resumed.minutes,
                         goals.slot.Bounded() ? " (interludes over the bound)" : "");
            char const* const word = goals.slot.Bounded() ? RESUME_BOUND_WORD : RESUME_WORD;
            if (HoldsForPlan(state, goals, now))
            {
                goals.route.resumeWord = word;
                Publish(bot, goals);
                return {false, true, "plan_wait"};
            }
            GoalApply::Executor const executor = GoalApply::ExecutorFor(resumed, ReachOf(bot, goals, resumed));
            if (StartGoal(botAI, bot, goals, resumed, executor, word))
            {
                GoalApply::EndPlanWait(goals);
                GoalApply::ContinueRun(goals);
                goalsResumed.fetch_add(1, std::memory_order_relaxed);
                Publish(bot, goals);
                return {true, false, nullptr};
            }
            NoteResumeNotStarted(bot, resumed, executor);
            LogStrengthEnd(botAI, goals);  // strength SG8: a strength goal that cannot go on ends here
            GoalApply::NoteStrengthEnd(goals);
            if (std::optional<GoalApply::SessionRun> const ended = GoalApply::NoteSessionEnd(goals, true))  // WPC29
            {
                LogSessionEnd(botAI, *ended, GoalApply::SessionEnd::LastStop);
                SituationChanged(botAI, Asker::Idle);
            }
            if (goals.run.running)
                GoalApply::EndRun(goals, LogNow(bot), XpNow(bot), GameMs(), bot->GetLevel(),
                                  GainNow(bot, goals.run.kind));
            NoteStalled(bot, goals);
            goals.slot.End(now);
        }
    }

    // CN.74: the quest the bot was told to do is over: the held plan is that quest's (PlanFits), so its own is asked
    if (onlyQuest && !GoalApply::OnlyQuestOf(goals) && !state.pending && !state.snapshotDue)
        state.AskPlan(ASK_OTHER, Asker::Idle);

    // A goal's or a pause's end above shows now: a bot that waits below publishes nothing until its job's answer
    if (GoalApply::ViewStale(goals))
        Publish(bot, goals);
    // The quest a held bot was told to do is over: the hold keeps the bot from goals of its own again
    if (!PlannerFree(botAI))
        return {};
    // Planner PN24: a held ask whose route gave no order (a remembered or refused order, none on the map, the goal
    // ended) is asked now, unless a job is out or due: no bot stays without an order and without a plan coming
    if (GoalApply::OwesAsk(heldAsk.has_value(), state.pending || state.snapshotDue))
        state.AskPlan(ASK_STATUS_END, Asker::StatusEnd);

    GoalApply::IdleInput in;
    in.ready = GoalsDataReady();
    // An unused plan is the bot's next step whatever its age; one from before a change of its situation is not (as
    // Recheck refuses a result), and the plan asked for at the change is waited for
    in.freshPlan =
        goals.plan && !goals.planUsed && goals.planVersion == state.stateVersion && GoalApply::PlanFits(goals);
    in.jobComing = state.pending || state.snapshotDue;
    if (!goals.idleSinceMs)
        goals.idleSinceMs = std::max<uint32>(now, 1);
    in.idleForMs = getMSTimeDiff(goals.idleSinceMs, now);
    in.lastRejected = goals.lastRejected;
    in.lastFailed = goals.lastFailed;
    GoalApply::IdleDecision const decision = GoalApply::DecideIdle(in);
    if (decision.action == GoalApply::IdleAction::Wait)
    {
        if (!goals.waitCounted)
            planWaits.fetch_add(1, std::memory_order_relaxed);
        goals.waitCounted = true;
        return {false, true, "plan_wait"};
    }
    goals.idleSinceMs = 0;
    goals.waitCounted = false;

    GoalApply::Fallback reason = decision.reason;
    FirstRefusal first;
    if (decision.action == GoalApply::IdleAction::Apply)
    {
        LogStrength(bot, goals);
        GoalApply::DueMoments const due = GoalApply::MomentsDue(goals);
        SpendPlanMoments(botAI, goals);  // questing-4 QU35: the idle step's full choice decides
        if (ApplyPlan(botAI, bot, goals, now, WorldLog::STATUS_REASON_OTHER, &first))
        {
            goalsApplied.fetch_add(1, std::memory_order_relaxed);
            Publish(bot, goals);
            return {true, false, nullptr};
        }
        if (first.asked)
        {
            GoalApply::GiveBackMoments(goals, due);
            goals.idleSinceMs = std::max<uint32>(now, 1);
            Publish(bot, goals);
            return {false, true, "plan_wait"};
        }
        reason = goals.plan && !goals.plan->ranked.ok ? GoalApply::Fallback::Failed
                                                      : GoalApply::NotStartedReason(first.options, first.stalled);
        // Groups and guilds WS20f2 (WS.84): a questing member's no-option answer asks its group's plan anew, once per
        // inputs; a plan that gives no member on its map an order ends the group
        if (reason == GoalApply::Fallback::NoOption && goals.plan && bot->GetGroup() &&
            (botAI->planner.purposeBits & STATE_PURPOSE_KIND_BIT) &&
            QuestGroupBoard::Instance().NoteNoOptions(bot->GetGUID().GetRawValue()))
            botAI->planner.AskPlan(ASK_SITUATION, Asker::Idle);
    }
    // The no-option loop's bound (WN4, planner-4 PW1): no option, refused and stalled answers count; from the
    // NO_OPTION_BOUND-th in a row the plan offers the stone home and the fallback leaves out rest unless it cools
    GoalApply::Fallback const unstarted = reason;
    reason = GoalApply::BoundNoOption(goals, reason, NoOptionBoundOf(botAI->testConstraints));
    bool const noted = unstarted == GoalApply::Fallback::CannotStart || unstarted == GoalApply::Fallback::Stalled;
    uint32 const note = noted ? static_cast<uint32>(first.kind) : 0;
    if (TestProbe::On(botAI->testConstraints))  // a test bot's trace (WT63e): why the plan started nothing
        LOG_INFO("playerbots", "[Probe] {} fallback {} options {} stalled {} first {}:{}", bot->GetName(),
                 GoalApply::FallbackWord(reason), first.options, first.stalled, static_cast<int>(first.kind),
                 static_cast<int>(first.result));
    fallbacks[static_cast<std::size_t>(reason)].fetch_add(1, std::memory_order_relaxed);
    GoalApply::NoteFallback(goals, reason, now);
    Publish(bot, goals);
    // Planner-4 PW1: a held stone on cooldown keeps rest in the list past the bound (only read there)
    bool const stoneCooling = reason == GoalApply::Fallback::NoOptionStuck &&
                              TestConstraints::HearthAllowed(botAI->testConstraints) &&
                              bot->GetSpellHistory()->HasCooldown(SPELL_HEARTHSTONE) &&
                              bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1);
    return {false, false, GoalApply::FallbackWord(reason), true, note, GoalApply::BoundMoves(reason, stoneCooling)};
}

std::vector<NewRpgStatus> IdleStatuses(IdleStep const& step, PlayerbotAI const* botAI)
{
    bool const questingOnly =
        TestConstraints::QuestingOnly(botAI->testConstraints, sPlayerbotAIConfig.Lone.TestQuestingOnly);
    std::vector<NewRpgStatus> statuses;
    for (uint32 const status : GoalApply::IdleList(step.fallback, step.moving, questingOnly, step.purpose))
        statuses.push_back(static_cast<NewRpgStatus>(status));
    return statuses;
}

bool HasExternalGoal(uint64 bot)
{
    std::lock_guard<std::mutex> lock(viewsMutex);
    auto const view = views.find(bot);
    return view != views.end() &&
           (view->second.paused || (view->second.goal.Is() && GoalApply::IsExternal(view->second.goal.source)));
}

GoalApply::BridgeAnswer BridgeGoal(PlayerbotAI* botAI, Player* bot, GoalApply::BridgeOrder order,
                                   std::string const& place, uint32 quest)
{
    using GoalApply::BridgeAnswer;
    using GoalApply::BridgeOrder;
    if (order == BridgeOrder::Quest)
        return DoOnlyQuest(botAI, bot, quest);
    Planner::BotState& state = botAI->planner;
    GoalApply::BridgeFacts facts;
    // The planner's scope as OnIdle sees it: only there does the goal go on and end
    facts.inScope = (state.stateKey & STATE_SCOPE_BIT) && InScopeNow(botAI);
    if (facts.inScope && state.goals)
        facts.current = state.goals->slot.Query();
    bool const trip = order == BridgeOrder::GoTo || order == BridgeOrder::MeetAt;
    std::optional<TravelRoute::Point> const at = trip ? TravelPlaces::Resolve(place) : std::nullopt;
    facts.placeKnown = at.has_value();
    facts.there = at && at->mapId == bot->GetMapId() && bot->GetDistance2d(at->x, at->y) <= GoalApply::GIVER_YARDS;
    facts.openWorld = !bot->GetMap()->Instanceable();
    facts.canGrind = !bot->HasPlayerFlag(PLAYER_FLAGS_RESTING);
    facts.canGather = botAI->HasSkill(SKILL_HERBALISM) || botAI->HasSkill(SKILL_MINING);
    // One search on this thread, as the route topic runs it
    facts.route = [bot, &at] { return TravelRoute::SearchNow(bot, *at, "bridge route order").ok; };
    BridgeAnswer const answer = GoalApply::BridgeCheck(order, facts);
    if (answer != BridgeAnswer::Done)
        return answer;

    uint32 const now = getMSTime();
    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    if (order == BridgeOrder::Pause || order == BridgeOrder::Resume)
    {
        // An ordered end: a trip writes its abort rows (abort:order, the status core's trip arm)
        if (GoalApply::BridgePause(goals, order == BridgeOrder::Pause, now))
            RpgStatus::End(botAI, StatusEnd::Outcome::Ordered);
        if (order == BridgeOrder::Resume)
            state.AskPlan(ASK_OTHER, Asker::Bridge);
        Publish(bot, goals);
        return BridgeAnswer::Done;
    }

    Place const here = PlaceOf(bot);
    GoalApply::Active goal =
        GoalApply::BridgeGoalFor(order, here, at ? Place{at->mapId, at->x, at->y, at->z} : here, now);
    // The bridge's order is the partner's wish: no stall check (GoalApply::MayStart), but its run is judged at its end.
    // Its errands and its set-hearth go through their entries as an order, an interlude that keeps the interrupted
    // goal's run; one the entry refuses finds nothing to do here
    GoalApply::Executor const executor = GoalApply::ExecutorFor(goal, GoalApply::Reach{});
    char const* const word = order == BridgeOrder::Errands     ? "errand"
                             : order == BridgeOrder::SetHearth ? "inn"
                                                               : WorldLog::STATUS_REASON_OTHER;
    GoalApply::StartResult const result =
        GoalApply::StartActive(goals, goal.kind, executor,
                               {GoalApply::GoalKey(goal, executor), LogNow(bot), XpNow(bot), false, GameMs(),
                                bot->GetLevel(), GainNow(bot, goal.kind)},
                               [&] { return StartGoal(botAI, bot, goals, goal, executor, word); });
    NoteStalled(bot, goals);
    if (result != GoalApply::StartResult::Started)
        return GoalApply::BridgeRefused(order);
    GoalApply::TakeBridgeGoal(goals, std::move(goal));
    Publish(bot, goals);
    return BridgeAnswer::Done;
}

GoalApply::BridgeAnswer DoOnlyQuest(PlayerbotAI* botAI, Player* bot, uint32 quest, bool tryListed)
{
    using GoalApply::BridgeAnswer;
    Planner::BotState& state = botAI->planner;
    GoalApply::BridgeFacts facts;
    // Not the state key's bit: a bot busy since its login (a warlock making its stones) has made no planner step yet,
    // and its first step sets the key before it takes the goal up
    facts.inScope = InScopeNow(botAI);
    QuestStatus const status = quest ? bot->GetQuestStatus(quest) : QUEST_STATUS_NONE;
    facts.questInLog = status == QUEST_STATUS_INCOMPLETE || status == QUEST_STATUS_COMPLETE;
    facts.groupHolds = PurposeKey(state, bot) & STATE_PURPOSE_KIND_BIT;
    uint32 const now = getMSTime();
    // The inputs a job would get now, for this quest's part of the route's listing alone; no search
    facts.questWork = [&]
    {
        QuestJobData const data = QuestJobDataNow();
        if (!data.quests || !data.nodes || !TravelGraph::Instance().IsReady())
            return false;
        GoalsInputs inputs = GoalsInputsOf(botAI, bot, state.stateVersion, now);
        inputs.situation.triedQuest = tryListed ? quest : 0;  // the goal is not in the slot yet
        return GoalRoute::WorksOnlyQuest(TravelGraph::Instance(), *data.nodes, inputs.snapshot, data.Context(),
                                         inputs.situation, quest);
    };
    BridgeAnswer const answer = GoalApply::OnlyQuestCheck(facts);
    if (answer != BridgeAnswer::Done)
        return answer;

    GoalApply::BotGoals& goals = GoalsOf(botAI, bot);
    // As at any goal's start the running status ends first, which marks the run it belongs to (StartActive)
    RpgStatus::End(botAI, StatusEnd::Outcome::Ordered);
    GoalApply::Active goal = GoalApply::OnlyQuestGoal(quest, PlaceOf(bot), now);
    goal.onlyQuestTried = tryListed;
    GoalApply::StartFacts const start{GoalApply::GoalKey(goal, GoalApply::Executor::Route),
                                      LogNow(bot),
                                      XpNow(bot),
                                      false,
                                      GameMs(),
                                      bot->GetLevel(),
                                      GainNow(bot, goal.kind)};
    GoalApply::StartOnlyQuest(goals, std::move(goal), start);
    NoteStalled(bot, goals);
    ++state.stateVersion;  // a job out from before the order plans for other goals
    state.AskPlan(ASK_OTHER, Asker::Bridge);
    Publish(bot, goals);
    return BridgeAnswer::Done;
}

bool PublishedPlan(uint64 bot, GoalApply::PlanView& out)
{
    std::lock_guard<std::mutex> lock(viewsMutex);
    auto const view = views.find(bot);
    if (view == views.end())
        return false;
    out.goal = view->second.goal;
    out.plan = view->second.plan;
    out.planMs = view->second.planMs;
    out.jobOut = view->second.jobOut;
    out.lastFallback = view->second.lastFallback;
    out.paused = view->second.paused;
    return true;
}

bool HandleGoalCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string word;
    in >> word;
    std::string name = word;
    Player* player = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    if (word.empty())
    {
        handler->SendErrorMessage("Usage: playerbots planner goal <bot name>");
        return false;
    }
    if (!player || !player->IsInWorld())
    {
        handler->SendErrorMessage("PLANNER goal: no player {} online", word);
        return false;
    }
    GoalView view;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(viewsMutex);
        auto const it = views.find(player->GetGUID().GetRawValue());
        if (it != views.end())
        {
            view = it->second;
            found = true;
        }
    }
    if (!found)
    {
        handler->PSendSysMessage("GOAL {}: not seen by the planner (no persistent bot in scope yet)",
                                 player->GetName());
        return true;
    }
    uint32 const now = getMSTime();
    auto const seconds = [now](uint32 ms) { return static_cast<float>(getMSTimeDiff(ms, now)) / IN_MILLISECONDS; };
    GoalApply::Active const& goal = view.goal;
    if (goal.Is())
        handler->PSendSysMessage("GOAL {}: goal {} from {} ({}), {:.1f} min in, {:.3f}/min over {:.1f} min",
                                 player->GetName(), ChoiceOf(goal), GoalApply::SourceWord(goal.source), goal.reason,
                                 seconds(goal.startedMs) / MINUTE, goal.valuePerMinute, goal.minutes);
    else
        handler->PSendSysMessage("GOAL {}: no goal", player->GetName());
    if (view.planMs)
        handler->PSendSysMessage("  plan {:.0f} s old, {} options{}{}{}", seconds(view.planMs), view.options.size(),
                                 view.failure.empty() ? "" : ", no ranking: ", view.failure,
                                 view.jobOut ? "; a job is out" : "");
    else
        handler->PSendSysMessage("  no plan yet{}", view.jobOut ? "; a job is out" : "");
    if (view.plan && !view.plan->ranked.shortText.empty())
        handler->PSendSysMessage("  {}", view.plan->ranked.shortText);
    for (OptionLine const& option : view.options)
        handler->PSendSysMessage("  {} {:.3f}/min over {:.1f} min: {}", option.choice, option.valuePerMinute,
                                 option.minutes, option.reason);
    if (view.lastFallbackMs)
        handler->PSendSysMessage("  last fallback {} {:.0f} s ago", GoalApply::FallbackWord(view.lastFallback),
                                 seconds(view.lastFallbackMs));
    return true;
}

std::vector<std::string> PlannerStatus()
{
    PoolStats const stats = Pool().Stats();
    double const busy = stats.threads && stats.uptimeNs ? 100.0 * static_cast<double>(stats.busyNs) /
                                                              (static_cast<double>(stats.threads) * stats.uptimeNs)
                                                        : 0.0;
    auto const us = [](std::uint64_t ns) { return static_cast<double>(ns) / NANOS_PER_MICRO; };
    auto const verdict = [&stats](Verdict v) { return stats.verdicts[static_cast<std::size_t>(v)]; };
    std::vector<std::string> lines = {
        Acore::StringFormat("PLANNER pool: {} worker(s), busy {:.4f}%, jobs {} submitted, {} replaced, {} dropped, {} "
                            "run, {} failed, {} waiting (peak {}), compute p50/p95 {:.2f}/{:.2f} us, mean {:.2f} us, "
                            "queue wait p50/p95 {:.2f}/{:.2f} us, tasks {} posted, {} run",
                            stats.threads, busy, stats.submitted, stats.replaced, stats.dropped, stats.run,
                            stats.failures, stats.waiting, stats.peakWaiting, us(stats.computeP50Ns),
                            us(stats.computeP95Ns), stats.run ? us(stats.computeNs) / stats.run : 0.0,
                            us(stats.waitP50Ns), us(stats.waitP95Ns), stats.posted, stats.tasksRun),
        Acore::StringFormat("PLANNER results: {} made, {} taken ({} used; rejected {} dead, {} version), {} "
                            "expired, {} superseded, {} waiting; {} snapshots built, {} lost (no result: failed)",
                            stats.made, stats.taken, verdict(Verdict::Use), verdict(Verdict::Dead),
                            verdict(Verdict::Version), stats.expired, stats.superseded, stats.results,
                            snapshotsBuilt.load(std::memory_order_relaxed),
                            pendingLost.load(std::memory_order_relaxed)),
    };
    auto const asked = [](AskClass c) { return asks[static_cast<std::size_t>(c)].load(std::memory_order_relaxed); };
    lines.push_back(
        Acore::StringFormat("PLANNER asks: jobs asked for by first {}, situation {}, status end {} ({} while the "
                            "goal went on; {} held for the route's next order), other {}, stall {}; {} jobs over 1 s",
                            asked(AskClass::First), asked(AskClass::Situation), asked(AskClass::StatusEnd),
                            asksSpare.load(std::memory_order_relaxed), asksHeld.load(std::memory_order_relaxed),
                            asked(AskClass::Other), asked(AskClass::Stall), slowJobs.load(std::memory_order_relaxed)));
    std::size_t plannerBots = 0;
    {
        std::lock_guard<std::mutex> lock(viewsMutex);
        plannerBots = views.size();
    }
    auto const fallback = [](GoalApply::Fallback reason)
    { return fallbacks[static_cast<std::size_t>(reason)].load(std::memory_order_relaxed); };
    auto const count = [](std::atomic<uint64> const& counter) { return counter.load(std::memory_order_relaxed); };
    lines.push_back(Acore::StringFormat(
        "PLANNER goals: bots {} planner; goals {} applied, {} continued, {} resumed, {} switched; {} "
        "waits; fallbacks not_ready {}, failed {}, late {}, rejected {}, no_option {}, cannot_start {}, stalled {}, "
        "no_option_stuck {}; {} out of scope, {} stalled goals skipped, {} switches started nothing, {} interludes "
        "passed over for their "
        "retry",
        plannerBots, count(goalsApplied), count(goalsContinued), count(goalsResumed), count(goalSwitches),
        count(planWaits), fallback(GoalApply::Fallback::NotReady), fallback(GoalApply::Fallback::Failed),
        fallback(GoalApply::Fallback::Late), fallback(GoalApply::Fallback::Rejected),
        fallback(GoalApply::Fallback::NoOption), fallback(GoalApply::Fallback::CannotStart),
        fallback(GoalApply::Fallback::Stalled), fallback(GoalApply::Fallback::NoOptionStuck), count(scopeRefused),
        count(stalledSkips), count(switchNotStarted), count(retrySkips)));
    uint64 const routeJobs = count(routeCosts.jobs);
    uint64 const routeSearches = count(routeCosts.searches);
    lines.push_back(
        Acore::StringFormat("PLANNER route cost: {} jobs, {} ways asked, {} searches ({:.1f} a job, cap {}), "
                            "{} without a route, {} capped",
                            routeJobs, count(routeCosts.asked), routeSearches,
                            routeJobs ? static_cast<double>(routeSearches) / routeJobs : 0.0, ROUTE_SEARCHES_PER_JOB,
                            count(routeCosts.noRoute), count(routeCosts.capped)));
    for (std::string& line : IndexStatus())
        lines.push_back(std::move(line));
    return lines;
}

bool HandleStatusCommand(ChatHandler* handler, char const* /*args*/)
{
    for (std::string const& line : PlannerStatus())
        handler->PSendSysMessage("{}", line);
    return true;
}
}  // namespace Planner
