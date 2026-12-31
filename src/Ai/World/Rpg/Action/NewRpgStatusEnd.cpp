/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgStatusEnd.h"

#include <optional>
#include <string_view>
#include <utility>
#include <variant>

#include "Awareness.h"
#include "BankMailState.h"
#include "BotTravel.h"
#include "ErrandRules.h"
#include "ErrandTypes.h"
#include "EventLog.h"
#include "GatherLive.h"
#include "GatherPassBy.h"
#include "GoToRules.h"
#include "GroundRules.h"
#include "ItemWorthRules.h"
#include "LoadoutSwap.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "NewRpgAction.h"
#include "NewRpgDoFish.h"
#include "NewRpgInfo.h"
#include "NewRpgOutdoorPvP.h"
#include "PlaceFeed.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PursuitRules.h"
#include "QuestGiveUp.h"
#include "RpgMemos.h"
#include "Steering.h"
#include "TestConstraintStates.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "TravelTransportGeometry.h"
#include "VisitLifecycle.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldLogStatus.h"
#include "WorldPvp.h"
#include "WorldTravelConfig.h"

static_assert(uint32(RPG_IDLE) == StatusEnd::STATUS_IDLE && uint32(RPG_GO_GRIND) == StatusEnd::STATUS_GO_GRIND &&
                  uint32(RPG_GO_CAMP) == StatusEnd::STATUS_GO_CAMP &&
                  uint32(RPG_WANDER_RANDOM) == StatusEnd::STATUS_WANDER_RANDOM &&
                  uint32(RPG_WANDER_NPC) == StatusEnd::STATUS_WANDER_NPC &&
                  uint32(RPG_DO_QUEST) == StatusEnd::STATUS_DO_QUEST &&
                  uint32(RPG_TRAVEL_FLIGHT) == StatusEnd::STATUS_TRAVEL_FLIGHT &&
                  uint32(RPG_REST) == StatusEnd::STATUS_REST &&
                  uint32(RPG_OUTDOOR_PVP) == StatusEnd::STATUS_OUTDOOR_PVP &&
                  uint32(RPG_DO_GATHER) == StatusEnd::STATUS_DO_GATHER &&
                  uint32(RPG_TRAVEL) == StatusEnd::STATUS_TRAVEL && uint32(RPG_ERRANDS) == StatusEnd::STATUS_ERRANDS &&
                  uint32(RPG_DO_FISH) == StatusEnd::STATUS_DO_FISH &&
                  uint32(RPG_DO_JOIN) == StatusEnd::STATUS_DO_JOIN && uint32(RPG_STATUS_END) == StatusEnd::STATUS_COUNT,
              "StatusEndRules.h's status numbers follow NewRpgStatus");

// The status core's way into NewRpgInfo and BotTravel (their friend): only the core replaces a status and begins or
// ends the held trip
struct RpgStatusCore
{
    static StatusEnd::TripHold<HeldTrip>& Hold(BotTravel& travel) { return travel.hold; }

    // A trip that ends lets go of the walk the steering layer holds for it: the next trip's route request waits for
    // the bot's move to stop, which the layer refuses while it holds the old walk
    static void LeaveTripWalk(PlayerbotAI* botAI, HeldTrip const& trip)
    {
        if (trip.walkPlace != WorldPosition())
            Steering::LeaveWalk(botAI, trip.walkPlace);
    }

    // The replacing step of a change: the held trip ends with the status's outcome (a step at a vessel is finished),
    // the status data is replaced and its start time set; a travel status begins its trip with that start and a world
    // log id (WT64f: status and trip start in this one call), idle clears the quest giver and the ignored ones
    static void Replace(PlayerbotAI* botAI, NewRpgInfo& info, NewRpgInfo::RpgData next, StatusEnd::TripEnd end)
    {
        StatusEnd::TripHold<HeldTrip>& hold = Hold(botAI->GetTravel());
        if (HeldTrip const* const trip = hold.Held(); trip && botAI->GetBot())
        {
            botAI->GetTravel().LeaveStep(TravelLegs::CrossFor::Trip);
            LeaveTripWalk(botAI, *trip);
        }
        hold.End(end.outcome, end.word);
        info.ReplaceStatus(std::move(next));
        info.startT = getMSTime();
        if (auto const* travel = std::get_if<NewRpgInfo::Travel>(&info.data))
        {
            HeldTrip trip;
            trip.dest = travel->dest;
            trip.place = travel->place;
            trip.tripStartMs = info.startT;
            trip.tripId = WorldLog::NextTripId();
            hold.Begin(RPG_TRAVEL, std::move(trip));
        }
        else if (std::holds_alternative<NewRpgInfo::Idle>(info.data))
        {
            botAI->rpgMemos.questGiver.Clear();
        }
    }
};

namespace
{
using StatusEnd::Outcome;

// The Travel event sources of an abort ("abort:<reason>"); the trip's abort decision takes the reason
constexpr std::string_view TRAVEL_ABORT_PREFIX = "abort:";

// The errand trip's clean-up: the errand check is stamped; a trip with a visited stop records errand_run and, when it
// opened a trip, adds its minutes to the slot measure; a sick end records errand_sick, one cut from outside errand_cut,
// any other errand_abort (WorldTravel::ErrandEnd)
void EndErrands(PlayerbotAI* botAI, NewRpgInfo::Errands const& data, Outcome outcome)
{
    Player* bot = botAI->GetBot();
    // A stop's creature visit is the trip's own: it ends with the trip, before the trip's tasks are judged
    if (BankMail::VisitRuns(botAI->bankMail) && BankMail::TripBound(botAI->bankMail.visit.kind))
        BankMail::EndVisits(botAI, BankMail::VisitEnd::Reset);
    WorldTravel::SlotMeasure& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    uint32 const now = getMSTime();
    float const minutes = static_cast<float>(getMSTimeDiff(botAI->rpgInfo.startT, now)) / (MINUTE * IN_MILLISECONDS);
    WorldTravel::ErrandEndRow const row = WorldTravel::ErrandEnd(measure, minutes, data.visited, data.opened,
                                                                 outcome == Outcome::Sick, StatusEnd::Cut(outcome));
    if (row == WorldTravel::ErrandEndRow::Run)
        EventLog::Emit(bot, EventLog::EventType::Inventory, WorldTravel::ErrandEndWord(row), data.vendorEntry,
                       int64(bot->GetMoney()) - int64(data.moneyAtStart));
    else
        EventLog::Emit(bot, EventLog::EventType::Inventory, WorldTravel::ErrandEndWord(row), data.vendorEntry,
                       int64(minutes));
}

// A trip that ends before its first route answer still has its goal: its start decision, 0 s and no legs (pathing
// PA56, pathing-2 PB10). Both writers of a trip's end rows ask it, before the holder's end is taken (TripGoal reads it)
void NoteUnanswered(PlayerbotAI* botAI, HeldTrip& data)
{
    if (TravelLegs::TakeStartRows(data.trip, false).goal)
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Trip, "start",
                           RpgStatus::TripGoal(botAI, data.bindInn), 0.0f, RpgStatus::StartStop(botAI, data.dest, 0),
                           data.tripId);
}

// The trip's arrive arm: the log line and the arrived Travel event (the inn bind stays the trip's own work)
void ArriveTrip(PlayerbotAI* botAI, HeldTrip& data)
{
    NoteUnanswered(botAI, data);
    Player* const bot = botAI->GetBot();
    uint32 const seconds = GetMSTimeDiffToNow(data.tripStartMs) / IN_MILLISECONDS;
    if (data.place.empty())
        LOG_DEBUG("playerbots", "[Route] {} arrived after {} s (estimate {:.0f} s, {} replans)", bot->GetName(),
                  seconds, data.estimateSeconds, data.trip.replans);
    else
        LOG_INFO("playerbots", "[Route] {} arrived at {} after {} s (estimate {:.0f} s, {} replans)", bot->GetName(),
                 data.place, seconds, data.estimateSeconds, data.trip.replans);
    EventLog::Emit(bot, EventLog::EventType::Travel, "arrived", data.tripId, seconds);
}

// The trip's abort arm: the log line, the Travel event (source "abort:<reason>", a literal) and the trip's abort
// decision; a note without source writes the outcome's (StatusEnd::TripAbortSource), one without text logs the reason.
// A sick end after TRIP_DEATHS deaths writes the goal's place to the record, as the third death's end would have
// (pathing PA56, TravelLegs::SickEndFailure): on the bot's own status update, not in the death hook
void AbortTrip(PlayerbotAI* botAI, HeldTrip& data, Outcome outcome, StatusEnd::Note const& note)
{
    NoteUnanswered(botAI, data);
    Player* const bot = botAI->GetBot();
    if (outcome == Outcome::Sick)
        if (auto const failure = TravelLegs::SickEndFailure(
                data.trip,
                {data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ()},
                {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}))
            botAI->GetTravel().NoteFailure(TravelLegs::TRIP_DEATHS_WORD, *failure, data.tripId);
    char const* const source = note.source ? note.source : StatusEnd::TripAbortSource(outcome);
    // An interrupted trip's row names who dropped it, the end's word (pathing PA101: awareness's leave_died)
    std::string_view const reason = !note.source && note.word && outcome == Outcome::Interrupted
                                        ? std::string_view(note.word)
                                        : WorldLogFormat::AfterPrefix(source, TRAVEL_ABORT_PREFIX);
    std::string_view const why = note.text ? std::string_view(note.text) : reason;
    if (!StatusEnd::TripAbortLogsInfo(!data.place.empty(), outcome))
        LOG_DEBUG("playerbots", "[Route] {} gives the trip up: {}", bot->GetName(), why);
    else if (data.place.empty())
        LOG_INFO("playerbots", "[Route] {} gives the trip up: {}", bot->GetName(), why);
    else
        LOG_INFO("playerbots", "[Route] {} gives the trip to {} up: {}", bot->GetName(), data.place, why);
    uint32 const seconds = GetMSTimeDiffToNow(data.tripStartMs) / IN_MILLISECONDS;
    EventLog::Emit(bot, EventLog::EventType::Travel, source, data.tripId, seconds);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "abort", reason, static_cast<float>(seconds),
                       {{"replans", static_cast<float>(data.trip.replans)}}, data.tripId);
}

// A holder as a word: a status's own, `follow` or `ghost` for the two that are none
char const* HolderWord(uint32 holder)
{
    if (holder == RpgStatus::FOLLOW_HOLDER)
        return "follow";
    if (holder == RpgStatus::GHOST_HOLDER)
        return "ghost";
    return WorldLog::NewRpgStatusWord(static_cast<int32>(holder));
}

// PT2 (the check givers_passed_per_100_trips): the givers in reach the follower skipped on this trip, one row at its
// end, only where there were some; the reason is the holder's word, the value the count
void NoteGiversPassed(PlayerbotAI* botAI, HeldTrip const& data)
{
    if (!data.giversSkipped)
        return;
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Trip, "givers",
                       HolderWord(botAI->GetTravel().TripHolder()), static_cast<float>(data.giversSkipped), {},
                       data.tripId);
}

// A trip that ends with its bot in the air lands it, whatever ended it (pathing PA31, the cause of PA30's group A: a
// trip given up during its fly leg by a status cut, a hold or a switch left the bot hovering, and every route it asked
// for from there was refused). The trip ends as before; the bot comes down as a player would (Ground::Origin::TripEnd)
void LandsItsBot(PlayerbotAI* botAI, HeldTrip const& trip)
{
    if (Player* const bot = botAI->GetBot(); bot && bot->IsInWorld())
        NewRpgTravelAction(botAI).GetToGround(Ground::Origin::TripEnd, trip.tripId);
}

// Every status change of the core, in this order: the held trip's end rows where its holder's row cleans up, its
// bot's landing (LandsItsBot), the ending status's clean-up (it reads the status data), the planner's note (the
// goal's run learns the outcome), the held trip's end and the next status (Replace), the one Status row
void Change(PlayerbotAI* botAI, NewRpgInfo::RpgData next, Outcome outcome, StatusEnd::Note const& note,
            char const* word)
{
    // A ghost's trip is no status's: its caller reads that a status took the bot
    if (botAI->GetTravel().HoldsGhostTrip())
        RpgStatus::TripEnded(botAI, Outcome::Interrupted,
                             {.word = "abort", .source = "abort:status", .text = "a status took the ghost"});
    NewRpgInfo& info = botAI->rpgInfo;
    NewRpgStatus const oldStatus = info.GetStatus();
    bool const toIdle = std::holds_alternative<NewRpgInfo::Idle>(next);
    BotTravel const& travel = botAI->GetTravel();
    // The held trip's end rows. Travel's own trip ends by its status's clean-up, at every end (PA101);
    // another holder's trip never outlives it (WT64b) and ends with the holder's outcome and note, at every end
    bool const tripRows =
        !StatusEnd::TripEndsHolder(travel.TripHolder()) || StatusEnd::CleansUp(travel.TripHolder(), outcome);
    if (HeldTrip* const trip = botAI->GetTravel().Trip(); trip && tripRows)
    {
        NoteGiversPassed(botAI, *trip);
        if (outcome == Outcome::Arrived)
            ArriveTrip(botAI, *trip);
        else
            AbortTrip(botAI, *trip, outcome, note);
    }
    if (HeldTrip const* const trip = travel.Trip())
        LandsItsBot(botAI, *trip);
    if (auto const* const errands = std::get_if<NewRpgInfo::Errands>(&info.data);
        errands && StatusEnd::CleansUp(oldStatus, outcome))
        EndErrands(botAI, *errands, outcome);
    if (auto const* const fish = std::get_if<NewRpgInfo::DoFish>(&info.data);
        fish && StatusEnd::CleansUp(oldStatus, outcome))
        NewRpgDoFishAction::EndTrip(botAI, *fish, outcome,
                                    note.source ? note.source : (note.word ? note.word : StatusEnd::Word(outcome)));
    if (auto const* const visit = std::get_if<NewRpgInfo::OutdoorPvP>(&info.data);
        visit && StatusEnd::CleansUp(oldStatus, outcome))
        NewRpgOutdoorPvpAction::EndVisit(botAI, *visit, outcome, word);
    // An order's give-ups: its failed hand-ins (questing WQ19b) and a use that failed (Pursuit::WritesFailure); at its
    // own end below, the planned takes it leaves open at their giver (WQ18c, QuestGiveUp::OrderEnded)
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&info.data);
        quest && Pursuit::WritesFailure(outcome, ::GoTo::WithoutRefusal(word)))
        QuestGiveUp::Noted(botAI, *quest, word);
    // An order's one QuestOrder row, whatever ended it (questing WQ19a); its own end goes on to the route it belongs
    // to (WQ18b: the route's next order follows; an end that says the place gave nothing or was not reached remembers
    // its node, QT25). Any other end goes there too (part 3): a failed walk remembers the node, a take-over gives the
    // order again
    if (auto const* quest = std::get_if<NewRpgInfo::DoQuest>(&info.data))
    {
        if (std::optional<Planner::QuestOrderEnd> const own =
                QuestGiveUp::OrderEnded(botAI, *quest, outcome, note.word))
            Planner::OnOrderEnd(botAI, quest->order, *own);
        else
            Planner::OnOrderFailed(botAI, quest->order, outcome, note.source ? note.source : note.word);
    }
    // Groups-guilds WS18g: an errand trip that was a member's share of its group's service stop ends that route order
    if (std::holds_alternative<NewRpgInfo::Errands>(info.data))
        Planner::OnServiceEnd(botAI, outcome);
    if (oldStatus != RPG_IDLE)
        Planner::OnStatusEnd(botAI, outcome, toIdle, note.source ? note.source : note.word);
    char const* const endWord = note.source ? note.source : (note.word ? note.word : StatusEnd::Word(outcome));
    GatherPassBy::NoteStatusEnd(botAI, oldStatus);  // the ended status's passes by cause (professions WR13c)
    // A gather walk that ended no_walk: the current stop's place enters the record of failed attempts, so no circuit
    // plans it while the entry lives (professions WPC9, DECISIONS WPC.12). A local piece's own no_walk entry there
    // stays as it is
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&info.data);
        gather && gather->nodeSpawnId && ::GoTo::CauseOf(endWord) == "no_walk")
    {
        Player* const bot = botAI->GetBot();
        WorldPosition const& stop = gather->nodePos;
        FailedAttempts::Failure failure;
        failure.goal = {stop.GetMapId(), stop.GetPositionX(), stop.GetPositionY(), stop.GetPositionZ()};
        failure.spot = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
        botAI->GetTravel().NoteFailure("gather_no_walk", failure, 0);
    }
    // A gather status given up for danger (a refused way, a way blocked at its third stop, the leaving after a rise):
    // the book of failures refuses its zone, the planned circuit's (professions WPC27c), so the next plan does not
    // build it again from another of its stops. A trip to a greedy bot's place refuses that place's zone (economy
    // EC36b): the span has the zone the trip began in. Not for a place given up because of a player: the record keeps
    // the bot from its ground alone
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&info.data);
        gather && outcome == StatusEnd::Outcome::Danger && !note.here)
    {
        uint32 const planned = gather->visit.key.zone ? gather->visit.key.zone : gather->span.zone;
        Planner::NoteGatherDanger(botAI, planned ? planned : botAI->GetBot()->GetZoneId());
    }
    // A planned circuit's span enters the observed rate's tally (professions WPC13b)
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&info.data))
    {
        Planner::NoteGatherSpan(gather->span, gather->spanStartMs);
        PlaceFeed::End(botAI->GetBot(), gather->visit);  // economy EC36b
    }
    RpgStatusCore::Replace(botAI, info, std::move(next), {outcome, endWord});
    if (StatusEnd::SetsOut(oldStatus))
        info.lastEnd = outcome;
    info.picked = word && std::string_view(word) == "pick";
    WorldLog::NoteStatus(botAI->GetBot(), oldStatus, info.GetStatus(), word);
    // A status ended or began: what follows runs in the same check (questing WQ55)
    botAI->ChainOn();
}
}  // namespace

void RpgStatus::End(PlayerbotAI* botAI, StatusEnd::Outcome outcome, StatusEnd::Note note)
{
    Change(botAI, NewRpgInfo::Idle{}, outcome, note, note.word ? note.word : StatusEnd::Word(outcome));
}

void RpgStatus::Start(PlayerbotAI* botAI, NewRpgInfo::RpgData next, char const* word, StatusEnd::Outcome why,
                      StatusEnd::Note note)
{
    // Loadouts WLO9: the one place a status begins ends a bot's show of its PvP set (O(1): a bot not shown does
    // nothing)
    Loadout::EndDisplay(botAI->GetBot());
    Change(botAI, std::move(next), why, note, word);
    // World PvP (WP59): the bot chooses whether to raise its PvP flag when it sets out on something
    NewRpgInfo& info = botAI->rpgInfo;
    WorldPvp::NoteSetOut(botAI, StatusEnd::SetsOut(info.GetStatus()), info.lastEnd == Outcome::Danger);
}

void RpgStatus::Reset(PlayerbotAI* botAI, bool farTeleport)
{
    NewRpgInfo& info = botAI->rpgInfo;
    NewRpgStatus const oldStatus = info.GetStatus();
    StatusEnd::TripHold<HeldTrip>& hold = RpgStatusCore::Hold(botAI->GetTravel());
    HeldTrip* const trip = hold.Held();
    if (trip && botAI->GetBot())
    {
        TravelTransportGeometry::SplineControl control{*botAI->GetBot()};
        TravelLegs::VesselStep& step = botAI->GetTravel().StepInHand();
        if (!farTeleport)
            TravelLegs::LeaveStep(step, TravelLegs::CrossFor::Trip);
        else if (step.Of(TravelLegs::CrossFor::Trip))
            TravelLifecycle::ResetMotion(step.motion, true, control);
        trip->progress.Suspend();
        trip->walkTo = WorldPosition();
        // After a far teleport the layer's walk is another map's, gone by itself
        if (!farTeleport)
            RpgStatusCore::LeaveTripWalk(botAI, *trip);
        trip->walkPlace = WorldPosition();
    }
    StatusEnd::ResetList const list = StatusEnd::ResetOf(farTeleport, trip != nullptr);
    // A fishing trip the reset drops gives its weapon back first (professions WR16b)
    std::optional<NewRpgInfo::DoFish> fishing;
    if (auto const* const fish = std::get_if<NewRpgInfo::DoFish>(&info.data))
        fishing = *fish;
    // An objective's visit gives up its PvP flag wish and its load (outdoor-pvp-objectives WOP14)
    std::optional<NewRpgInfo::OutdoorPvP> objective;
    if (auto const* const visit = std::get_if<NewRpgInfo::OutdoorPvP>(&info.data))
        objective = *visit;
    // A planned circuit the reset drops is a span of the observed rate as at a status change (professions WPC13b)
    std::optional<NewRpgInfo::DoGather> gathering;
    if (auto const* const gather = std::get_if<NewRpgInfo::DoGather>(&info.data))
        gathering = *gather;
    // An errand trip the reset drops writes its end row as at every end; its minutes run from the status's start
    if (auto const* const errands = std::get_if<NewRpgInfo::Errands>(&info.data);
        errands && list.status == StatusEnd::ResetEffect::Fresh && botAI->GetBot())
        EndErrands(botAI, *errands, StatusEnd::Outcome::Interrupted);
    // The held trip first: kept with its holder across a far teleport, else ended without a row (as its status)
    hold.Reset(farTeleport);
    StatusEnd::ApplyReset(list.status, info);
    if (fishing && !std::holds_alternative<NewRpgInfo::DoFish>(info.data) && botAI->GetBot())
        NewRpgDoFishAction::EndTrip(botAI, *fishing, StatusEnd::Outcome::Interrupted,
                                    farTeleport ? "teleport" : "reset");
    if (objective && StatusEnd::ResetCleansUp(oldStatus, list) && botAI->GetBot())
        NewRpgOutdoorPvpAction::EndVisit(botAI, *objective, StatusEnd::Outcome::Interrupted,
                                         farTeleport ? "teleport" : "reset");
    if (gathering && !std::holds_alternative<NewRpgInfo::DoGather>(info.data))
    {
        Planner::NoteGatherSpan(gathering->span, gathering->spanStartMs);
        PlaceFeed::End(botAI->GetBot(), gathering->visit);
    }
    Planner::ResetPlanner(botAI, list);
    StatusEnd::ApplyReset(list.rpgMemos, botAI->rpgMemos);
    botAI->GetTravel().ResetFailures(list.failures);
    StatusEnd::ApplyReset(list.testConstraints, botAI->testConstraints);
    WorldLog::NoteStatus(botAI->GetBot(), oldStatus, info.GetStatus(), farTeleport ? "teleport" : "reset");
}

namespace
{
// A trip to dest held by holder, with a world log id. False: a trip is held already, or a live entry refuses a start
// where the bot stands (pathing G547; a travel status's own trip is asked at the follower's first step)
bool BeginHeldTrip(PlayerbotAI* botAI, WorldPosition const& dest, uint32 holder)
{
    StatusEnd::TripHold<HeldTrip>& hold = RpgStatusCore::Hold(botAI->GetTravel());
    Player const* const bot = botAI->GetBot();
    if (hold.Held() ||
        FailedAttempts::RefusesStartAt(botAI->GetTravel().Failures(),
                                       {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                       getMSTime()))
        return false;
    HeldTrip trip;
    trip.dest = dest;
    trip.tripStartMs = getMSTime();
    trip.tripId = WorldLog::NextTripId();
    hold.Begin(holder, std::move(trip));
    return true;
}
}  // namespace

bool RpgStatus::BeginTrip(PlayerbotAI* botAI, WorldPosition const& dest)
{
    // A status that runs beside the follow code takes the bot: the follow trip ends first (asked again by the follow
    // code once no status holds a trip)
    if (botAI->GetTravel().Trip() && botAI->GetTravel().TripHolder() == FOLLOW_HOLDER)
        TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                  {.word = "abort", .source = "abort:status", .text = "a status took the bot"});
    return BeginHeldTrip(botAI, dest, static_cast<uint32>(botAI->rpgInfo.GetStatus()));
}

bool RpgStatus::BeginFollowTrip(PlayerbotAI* botAI, WorldPosition const& dest)
{
    return BeginHeldTrip(botAI, dest, FOLLOW_HOLDER);
}

bool RpgStatus::BeginGhostTrip(PlayerbotAI* botAI, WorldPosition const& dest)
{
    Player const* const bot = botAI->GetBot();
    BotTravel& travel = botAI->GetTravel();
    if (bot->IsAlive() || !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) || travel.HoldsGhostTrip())
        return false;
    // What the living bot left open would hold the follower: its loot is never finished, its trip never stepped
    travel.CancelLootInteraction("ghost");
    TripEnded(botAI, Outcome::Interrupted,
              {.word = "abort", .source = "abort:ghost", .text = "its ghost begins a trip of its own"});
    return BeginHeldTrip(botAI, dest, GHOST_HOLDER);
}

void RpgStatus::GhostRevived(PlayerbotAI* botAI)
{
    if (botAI->GetTravel().HoldsGhostTrip())
        TripEnded(botAI, Outcome::Interrupted,
                  {.word = "abort", .source = "abort:revived", .text = "the ghost lives again"});
}

void RpgStatus::TripEnded(PlayerbotAI* botAI, StatusEnd::Outcome outcome, StatusEnd::Note note)
{
    BotTravel& travel = botAI->GetTravel();
    HeldTrip* const trip = travel.Trip();
    if (!trip)
        return;
    // An errand status's deadline leaves out the time its trips ran (StatusEnd::NoTripMs)
    auto* const errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (errands && travel.TripHolder() == StatusEnd::STATUS_ERRANDS)
        errands->tripMs += GetMSTimeDiffToNow(trip->tripStartMs);
    // walkflush: a test's bot writes the walk's MeshMiss rows here, after the trip's Travel row
    if (StatusEnd::TripEndsHolder(travel.TripHolder()))
    {
        End(botAI, outcome, note);
        TravelOrders::FlushWalk(botAI);
        return;
    }
    // The trip's rows as travel's own status writes them; the end's word is the bare cause the holder reads
    Player* const bot = botAI->GetBot();
    char const* word = StatusEnd::Word(Outcome::Arrived);
    if (outcome == Outcome::Arrived)
        ArriveTrip(botAI, *trip);
    else
    {
        AbortTrip(botAI, *trip, outcome, note);
        word = GoTo::CauseOf(note.source ? note.source : StatusEnd::TripAbortSource(outcome)).data();
    }
    travel.LeaveStep(TravelLegs::CrossFor::Trip);
    RpgStatusCore::LeaveTripWalk(botAI, *trip);
    LandsItsBot(botAI, *trip);
    RpgStatusCore::Hold(travel).Finish(outcome, word, bot->GetExactDist(trip->dest));
    TravelOrders::FlushWalk(botAI);
}

// What the trip's start row says of its first stop (PW10): its area, and for an errand trip the stop's creature (the
// one that takes a quest, else its vendor, else its trainer) and the quest handed in there. The watch words them
// ("Going to {who} in {place} to hand in {quest}"); old readers ignore the alternatives
WorldLogFormat::Alternatives RpgStatus::StartStop(PlayerbotAI* botAI, WorldPosition const& dest, uint32 legs)
{
    WorldLogFormat::Alternatives fields{{"legs", static_cast<float>(legs)}};
    WorldPosition at = dest;
    if (auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
        errands && errands->stop < errands->stops.size())
    {
        NewRpgInfo::ErrandStop const& stop = errands->stops[errands->stop];
        at = stop.pos;
        uint32 entry = 0;
        if (WorldTravel::ErrandTask const* const turnIn = WorldTravel::NamedTurnIn(stop.tasks);
            turnIn && !turnIn->IsObject)
        {
            entry = turnIn->Entry;
            fields.Add({"quest", static_cast<float>(turnIn->Id)});
        }
        else if (auto const* const vendor = WorldTravel::FindTask(stop.tasks, WorldTravel::ErrandStep::Vendor))
            entry = vendor->Entry;
        else if (auto const* const trainer = WorldTravel::TaskToDo(stop.tasks, WorldTravel::ErrandStep::Trainer))
            entry = trainer->Entry;
        if (entry)
            fields.Add({"entry", static_cast<float>(entry)});
    }
    // By map id: the stop can lie on another map, whose own threads may be running
    if (sMapMgr->FindMap(at.GetMapId(), 0))
        if (uint32 const area = sMapMgr->GetAreaId(PHASEMASK_NORMAL, at.GetMapId(), at))
            fields.Add({"area", static_cast<float>(area)});
    return fields;
}

char const* RpgStatus::TripGoal(PlayerbotAI* botAI, bool inn)
{
    // Awareness AW38b: the walk out of ground the bot cannot survive (INTERFACE.md §3.6)
    uint32 const holder = botAI->GetTravel().TripHolder();
    if (!inn && holder != GHOST_HOLDER && Awareness::LeaveWalks(botAI))
        return "leave";
    if (inn || StatusEnd::TripEndsHolder(holder))
        return inn ? "inn" : "order";
    return HolderWord(holder);
}

std::optional<StatusEnd::TripEnd> RpgStatus::TakeTripEnd(PlayerbotAI* botAI)
{
    return RpgStatusCore::Hold(botAI->GetTravel()).TakeEnd(static_cast<uint32>(botAI->rpgInfo.GetStatus()));
}

bool RpgStatus::TakeTripBlocked(PlayerbotAI* botAI)
{
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    return RpgStatusCore::Hold(botAI->GetTravel()).TakeEnd(status, "way_blocked").has_value();
}

std::optional<StatusEnd::TripEnd> RpgStatus::TakeFollowTripEnd(PlayerbotAI* botAI)
{
    return RpgStatusCore::Hold(botAI->GetTravel()).TakeEnd(FOLLOW_HOLDER);
}

std::optional<StatusEnd::TripEnd> RpgStatus::TakeGhostTripEnd(PlayerbotAI* botAI)
{
    return RpgStatusCore::Hold(botAI->GetTravel()).TakeEnd(GHOST_HOLDER);
}

NewRpgInfo::Travel RpgStatus::TripTo(WorldPosition dest, std::string place)
{
    NewRpgInfo::Travel trip;
    trip.dest = dest;
    trip.place = std::move(place);
    return trip;
}

NewRpgInfo::Errands RpgStatus::ErrandTrip(std::vector<NewRpgInfo::ErrandStop> stops, uint32 money)
{
    NewRpgInfo::Errands errands;
    for (NewRpgInfo::ErrandStop const& stop : stops)
        if (auto const* const vendor = WorldTravel::FindTask(stop.tasks, WorldTravel::ErrandStep::Vendor))
        {
            errands.vendorEntry = vendor->Entry;
            break;
        }
    errands.stops = std::move(stops);
    errands.moneyAtStart = money;
    return errands;
}
