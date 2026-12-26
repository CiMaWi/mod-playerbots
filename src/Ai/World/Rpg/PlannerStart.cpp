/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AssemblyConfig.h"
#include "AssemblyMgr.h"
#include "Awareness.h"
#include "Bag.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "ClassQuestCompletion.h"
#include "ClassQuestRules.h"
#include "CompanyWishes.h"
#include "DungeonAsk.h"
#include "DungeonWishRules.h"
#include "EliteQuestRules.h"
#include "EventLog.h"
#include "FriendMgr.h"
#include "GatherLive.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "NewRpgDoJoin.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgTriggers.h"
#include "NodeOffers.h"
#include "ObjectMgr.h"
#include "ObjectiveCatalog.h"
#include "ObjectiveMemory.h"
#include "ObjectiveWishRules.h"
#include "PlaceFeed.h"
#include "PlannerBotState.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerInternal.h"
#include "PlannerPool.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "QuestFailRecord.h"
#include "QuestFields.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestGroupRules.h"
#include "RouteService.h"
#include "SessionRules.h"
#include "StarterMgr.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelMgr.h"
#include "TravelPlaces.h"
#include "UpkeepNeedRules.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldPvpConfig.h"

namespace Planner
{
namespace
{
// WS20b2 (WS.80): where an elite ask is made, once at the goal's start. Awareness refuses any trip whose goal lies in
// deadly ground (DangerRules::Refuses), and a weak bot's elite usually stands in such ground, so the place is the
// offer's node when its ground is not deadly, else the nearest point toward the bot within earshot of the node (the
// core's yell range, the one AssemblyRules' earshot step uses) whose ground is not deadly: the straight line from the
// node to the bot, at most ASK_PLACE_STEPS steps of a danger cell, each point's height the ground's. None within
// earshot: no ask (a request made where no bot that works at the elite hears it helps nobody). Groups-2 GR6 (GR.15):
// the ground is judged at the band's floor, the weakest member the ask would call (EliteQuest::AskLine), not at the
// bot's own level; a bot below the floor is judged at the floor too
std::optional<WorldPosition> AskPlace(Player* bot, Place const& node, uint8 level, uint8 gap)
{
    Map* const map = bot->GetMap();
    TeamId const team = bot->GetTeamId();
    std::optional<Planner::EliteQuest::AskPoint> const point = Planner::EliteQuest::AskLine(
        {node.x, node.y, node.z}, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
        sWorld->getFloatConfig(CONFIG_LISTEN_RANGE_YELL), static_cast<float>(DangerRules::CELL_YARDS), level, gap,
        [&node, team](float x, float y, float z, uint8 judged)
        { return Awareness::GroundAt(node.map, x, y, z, judged, team) == DangerRules::Ground::Deadly; },
        [bot, map](float x, float y, float z) -> std::optional<float>
        {
            float const ground = map->GetHeight(bot->GetPhaseMask(), x, y, z + 5.0f);
            return ground > INVALID_HEIGHT ? std::optional<float>(ground) : std::nullopt;
        });
    if (!point)
        return std::nullopt;
    return WorldPosition(node.map, point->x, point->y, point->z);
}
}  // namespace

QuestTests TestsOf(Player* bot, std::function<bool(uint32)> const& workable)
{
    return {[bot, &workable](uint32 quest)
            { return bot->GetQuestStatus(quest) == QUEST_STATUS_COMPLETE && workable(quest); }};
}

// Planner-3 PV3 (PV.1): whether a live entry of the failed attempts refuses a start where the bot stands (GoTo's step
// 2 and a trip's first ask read the same); a bounded scan of the bot's record
bool StartRefusedHere(PlayerbotAI* botAI, Player* bot)
{
    return ::FailedAttempts::RefusesStartAt(
        botAI->GetTravel().Failures(), {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
        getMSTime());
}

// Planner-8 PQ14b: the last trip of the running goal (a far stop's) was given up at a creature
bool TripWayBlocked(GoalApply::BotGoals const& goals)
{
    return goals.run.judged && goals.run.lastOutcome == StatusEnd::Outcome::Danger &&
           GoalApply::SaysWayBlocked(goals.run.lastNote);
}

// Planner-8 PQ14: that entry is a spot whose ways out are all refused (FailedAttempts::NoteShutIn)
bool ShutInHere(PlayerbotAI* botAI, Player* bot)
{
    return ::FailedAttempts::StartRefusedBy(
               botAI->GetTravel().Failures(),
               {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
               getMSTime()) == ::FailedAttempts::SHUT_IN_WORD;
}

// The level and XP as one number that grows with every XP gained (GoalApply::EndRun's grind and gather progress)
uint64 XpNow(Player* bot) { return (static_cast<uint64>(bot->GetLevel()) << 32) | bot->GetUInt32Value(PLAYER_XP); }

// What a gather or money goal takes (professions WR20c, GoalApply::GainIsProgress): the bot's copper plus the count of
// the items in its bags; an objective's: the bot's count of its visits' results (WOP14). Read at a goal's start and
// end only
uint64 GainNow(Player* bot, Goals::GoalKind kind)
{
    if (kind == Goals::GoalKind::Objective)
    {
        PlayerbotAI const* const botAI = GET_PLAYERBOT_AI(bot);
        return botAI ? botAI->objectiveMemory.results : 0;
    }
    uint64 items = 0;
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            items += item->GetCount();
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item const* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                    items += item->GetCount();
    return static_cast<uint64>(bot->GetMoney()) + items;
}

// Where the goal's place and quest are for the bot (GoalApply::ExecutorFor). A delivery on the bot's map passes the
// turn-in test: no reward POI here or a turn-in that failed there (low priority) does not start
GoalApply::Reach ReachOf(Player* bot, GoalApply::BotGoals const& goals, GoalApply::Active const& goal,
                         QuestTests const& tests)
{
    GoalApply::Reach reach;
    reach.sameMap = goal.place.map == bot->GetMapId();
    if (goal.targetType == Goals::TargetType::Quest)
        reach.deliverable =
            reach.sameMap ? tests.turnIn(goal.target) : bot->GetQuestStatus(goal.target) == QUEST_STATUS_COMPLETE;
    reach.there =
        Placed(bot, goal.place, true) && bot->GetDistance2d(goal.place.x, goal.place.y) <= GoalApply::GIVER_YARDS;
    reach.unplaced = !GoalApply::UnplacedNeeds(goals.plan.get(), goal).empty();
    return reach;
}

namespace
{
// The route goal's next order (questing WQ18b; GoalApply::NextOrder over the newest plan's route) to DO_QUEST in
// order mode. An order its executor did not end (an interlude, a status ended from outside) is given again; an order
// of another map than the bot's is passed over. False when the route has no order left (the goal ends and the plan
// starts nothing more: GoalApply::AdvanceRoute) or the executor refuses (the quest index is building), which gives
// the order again at the next start. A far goal (target: its far node; questing-3 QT3b) is StartFar's
bool StartFar(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 node, NodeMemory const& memory,
              uint64 log, char const* word);

// Groups-guilds WS18g (WS.65): the member's share of its group's service stop began: `QuestGroup service` (id the
// vendor or trainer, amount the member's errand bits there, 0: it waits). The `stop` row keeps its node id
void WriteServiceRow(Player* bot, QuestOrder const& order)
{
    EventLog::Emit(bot, EventLog::EventType::QuestGroup, "service", order.serviceEntry,
                   static_cast<int64>(order.services));
}
}  // namespace

// WS18g: the member's service order with errands of its own ended: done (the trip did an errand) or not (refused,
// failed, or nothing done). Either way the route goes on to its next order and is not given again; a failed one
// leaves its place out of the group's next plans (QuestGroupBoard::NoteServiceFailed), so the group does not send it
// back at once. As an errand's end (GoalApply::EndChangesPlans), the plans taken before it are old
void EndService(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order, bool done)
{
    if (!GoalApply::IsRouteOrder(goals, order))
        return;
    GoalApply::EndRouteOrder(goals, order, done ? QuestOrderEnd::Done : QuestOrderEnd::Arrived, FailedNow(bot));
    ++botAI->planner.stateVersion;
    if (!done && bot->GetGroup())
        QuestGroupBoard::Instance().NoteServiceFailed(bot->GetGUID().GetRawValue(), order.serviceEntry);
}

namespace
{
// WS18g: a member's share of its group's service stop with errands of its own there is its errand trip at that place
// (a trainer for training and riding, else the vendor), started as the planner's errand order. A blocked start
// (ErrandBlocked: combat, death, a visit) is no failure: the order is given again. A refused one ends it (EndService)
bool StartService(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& order,
                  std::optional<QuestOrder> const& before, bool moved, char const* word, uint64 log)
{
    if (NewRpgInternal::ErrandBlocked(botAI))
    {
        GoalApply::OrderNotStarted(goals);
        return false;
    }
    QuestOrder const service = order;  // `order` is the held plan's, the trip's start may take another
    NewRpgInternal::ErrandOrder errand{.order = true, .word = word};
    if (service.services &
        (Goals::ErrandBit(WorldTravel::ErrandKind::Train) | Goals::ErrandBit(WorldTravel::ErrandKind::Ride)))
    {
        errand.trainer = service.serviceEntry;
        errand.trainerPlace = WorldPosition(service.mapId, service.x, service.y, service.z);
    }
    else
        errand.vendor = service.serviceEntry;
    if (NewRpgInternal::StartErrand(botAI, errand))
    {
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, service),
                                  state.snapshotDue || state.pending, moved);
        WriteServiceRow(bot, service);
        return true;
    }
    EndService(botAI, bot, goals, service, false);
    return false;
}

// Groups and guilds WS18h (WS.66): a questing member's share at its group's far stop (GoalApply::NextFarStop): the
// trip there (TripTo, refused as a lone bot's far trip is), on arrival the order itself with the `quest_field move
// arrived` row (value the trips, ref the node) and a plan asked, as a lone bot's arrival. A trip that failed ends the
// order unreached (its node remembered, as a lone bot's) and the group's stop `failed`
// (QuestGroupBoard::NoteOrderFailed), so the idle step does not give the trip again until the hold's bound
bool StartFarStop(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, QuestOrder const& held,
                  std::optional<QuestOrder> const& before, bool moved, char const* word, uint64 log)
{
    QuestOrder const order = held;  // `held` is the held plan's, an end or a start may take another
    bool const arrived =
        order.mapId == bot->GetMapId() && bot->GetDistance2d(order.x, order.y) <= GoalApply::FAR_ARRIVED_YARDS;
    GoalApply::FarStopNext const next = GoalApply::NextFarStop(goals, order, arrived);
    if (next.step == GoalApply::FarStopStep::Failed)
    {
        GoalApply::FailedAt at = FailedNow(bot);
        at.wayBlocked = TripWayBlocked(goals);
        TravelsEnd(botAI, order, at);
        SettleFailures(bot, goals);
        if (GoalApply::EndRouteOrder(goals, order, QuestOrderEnd::Time, at, false))
            NoteStalled(bot, goals);  // the remembered node's row
        SettleFailures(bot, goals);
        if (bot->GetGroup())
            QuestGroupBoard::Instance().NoteOrderFailed(bot->GetGUID().GetRawValue(), order.node);
        return false;
    }
    if (next.step == GoalApply::FarStopStep::Trip)
    {
        Place const place{order.mapId, order.x, order.y, order.z};
        if (!Placed(bot, place, false) || !bot->IsAlive() || bot->IsInFlight() || bot->GetMap()->Instanceable())
        {
            GoalApply::FarStopTripNotStarted(goals);
            GoalApply::OrderNotStarted(goals);
            return false;
        }
        NewRpgInfo::Travel trip = RpgStatus::TripTo(PositionOf(place));
        trip.groupStop = order.node;
        RpgStatus::Start(botAI, std::move(trip), word);
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, order), state.snapshotDue || state.pending,
                                  moved);
        return true;
    }
    if (!NewRpgInternal::StartRouteOrder(botAI, bot, order, word))
    {
        GoalApply::OrderNotStarted(goals);
        return false;
    }
    GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
    WriteRouteRow(bot, goals);
    Planner::BotState const& state = botAI->planner;
    GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, order), state.snapshotDue || state.pending,
                              moved);
    if (next.arrivedNow)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "arrived",
                           static_cast<float>(next.trips), {}, order.node);
        botAI->planner.AskPlan(ASK_OTHER);
    }
    return true;
}
}  // namespace

bool StartRoute(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 target, char const* word)
{
    uint64 const log = LogNow(bot);
    // WS16d-1: a danger entry newer than the held plan shuts its node for that plan (GoalApply::HeldPlanMemory)
    NodeMemory const memory = GoalApply::HeldPlanMemory(goals, NodesNow(bot, goals), !bot->GetGroup());
    if (target)
        return StartFar(botAI, bot, goals, target, memory, log, word);
    std::function<bool(QuestOrderNeed const&)> const open = NewRpgInternal::OrderNeedOpen(botAI, bot);
    std::optional<QuestOrder> const before = goals.route.replaced ? std::nullopt : goals.route.running;
    GoalApply::RouteNext const next =
        GoalApply::NextOrderOnMap(goals, open, memory, bot->GetMapId(), !bot->GetMap()->Instanceable());
    // Planner-4 PW1: a refusal names the step that refused (NoteNotStarted)
    goals.notStarted.path = GoalApply::Refusal::RouteDone;
    if (next.step == GoalApply::RouteStep::Done)
        return false;
    bool const moved = GoalApply::MovedFrom(goals.route.left, SpotOf(bot));  // questing-4 QU35, review note 1
    goals.notStarted.path = GoalApply::Refusal::Service;
    if (next.order->stop == QuestStopKind::Service && next.order->services)
        return StartService(botAI, bot, goals, *next.order, before, moved, word, log);
    goals.notStarted.path = GoalApply::Refusal::FarStop;
    if (next.order->stop == QuestStopKind::Far)
        return StartFarStop(botAI, bot, goals, *next.order, before, moved, word, log);
    goals.notStarted.path = GoalApply::Refusal::RouteOrder;
    if (NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
    {
        GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
        WriteRouteRow(bot, goals);
        Planner::BotState const& state = botAI->planner;
        GoalApply::NoteOrderBegun(goals.route, before && SameOrder(*before, *next.order),
                                  state.snapshotDue || state.pending, moved);
        if (next.order->stop == QuestStopKind::Service)  // WS18g: a member that waits at the stop
            WriteServiceRow(bot, *next.order);
        return true;
    }
    GoalApply::OrderNotStarted(goals);
    return false;
}

namespace
{
// Questing-3 QT3b (PLAN 4 point 2): the far goal's step (GoalApply::NextFar): the trip to its order's place (TripTo,
// over ships and zeppelins as any trip; refused as ApplyTravelOrder refuses), else on arrival its order, and the
// arrival asks for a plan, which decides on the new zone's own route; from then on the goal is the near route's
// (questing-3 QT5a, GoalApply::ArrivedAsNear). A failed trip's remembered node writes its row.
// Planner-2 PT4 (PT.1): first the hand-ins that pay, each a stop (GoalApply::NextFar); one its executor refuses, or of
// another map, is passed over for the next stop or the trip. The move's rows are written at its first start
// (LogFarMove), and a stop is no arrival: it writes no `move arrived` row and asks no plan here
bool StartFar(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, uint32 node, NodeMemory const& memory,
              uint64 log, char const* word)
{
    auto const arrived = [bot](QuestOrder const& order)
    { return order.mapId == bot->GetMapId() && bot->GetDistance2d(order.x, order.y) <= GoalApply::FAR_ARRIVED_YARDS; };
    bool const fresh = !goals.route.farOrder;
    uint8 const trips = goals.route.farTrips;  // NextFar clears the count at the arrival
    GoalApply::FailedAt at = FailedNow(bot);
    if (goals.route.farOrder)
    {
        at.wayBlocked = TripWayBlocked(goals);
        TravelsEnd(botAI, *goals.route.farOrder, at);
    }
    GoalApply::RouteNext next = GoalApply::NextFar(goals, node, memory, arrived, at);
    if (fresh && goals.route.farOrder)
        LogFarMove(bot, GoalApply::FarRouteOf(goals.plan.get(), node), node);
    NoteStalled(bot, goals);
    SettleFailures(bot, goals);
    while (next.step == GoalApply::RouteStep::Stop)
    {
        if (next.order->mapId == bot->GetMapId() && NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
        {
            GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
            WriteRouteRow(bot, goals);
            return true;
        }
        goals.route.running.reset();
        next = GoalApply::NextFar(goals, node, memory, arrived, at);
    }
    if (next.step == GoalApply::RouteStep::Trip)
    {
        Place const place{next.order->mapId, next.order->x, next.order->y, next.order->z};
        if (!Placed(bot, place, false) || !bot->IsAlive() || bot->IsInFlight() || bot->GetMap()->Instanceable())
        {
            GoalApply::FarTripNotStarted(goals);
            goals.notStarted.path = GoalApply::Refusal::Trip;  // planner-4 PW1
            return false;
        }
        RpgStatus::Start(botAI, RpgStatus::TripTo(PositionOf(place)), word);
        WriteRouteRow(bot, goals);
        return true;
    }
    if (next.step != GoalApply::RouteStep::Order)
    {
        goals.notStarted.path = GoalApply::Refusal::RouteDone;
        return false;
    }
    if (!NewRpgInternal::StartRouteOrder(botAI, bot, *next.order, word))
    {
        goals.route.running.reset();
        goals.notStarted.path = GoalApply::Refusal::RouteOrder;
        return false;
    }
    GoalApply::NoteRouteStart(goals, SpotOf(bot), log);
    WriteRouteRow(bot, goals);
    // Questing-3 QT3c: a move that reached its place (the night checks count the moves that did not)
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestField, "move", "arrived", static_cast<float>(trips), {},
                       node);
    botAI->planner.AskPlan(ASK_OTHER);
    return true;
}
}  // namespace

// Outdoor-pvp-objectives WOP22: the request for a party for an area, as an elite quest's (Executor::Ask): the bot walks
// to its side's camp, asks there for members of any role from LEVELS_BELOW its own level up, and waits for them
bool AskObjectiveParty(PlayerbotAI* botAI, Player* bot, Objectives::AreaRow const& row, GoalApply::Active const& goal,
                       char const* word)
{
    constexpr uint8 LEVELS_BELOW = 5;
    if (!bot->IsAlive() || bot->GetMap()->Instanceable() || !Placed(bot, goal.place, true) || bot->GetGroup() ||
        GroupPurposeMgr::Instance().PurposeOf(bot))
        return false;
    uint8 const level = static_cast<uint8>(bot->GetLevel());
    uint8 const low = std::max<uint8>(row.minLevel, level > LEVELS_BELOW ? level - LEVELS_BELOW : 1);
    uint8 const top = static_cast<uint8>(std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), UINT8_MAX));
    AssemblyRules::WantOrder order =
        AssemblyRules::ObjectiveWant(row.zone, goal.slots, low, std::max(top, level), bot->GetMapId(),
                                     bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    order.worth = goal.valuePerMinute * goal.minutes;
    order.workMinutes = goal.workMinutes;
    NewRpgInfo::DoJoin join;
    join.asker = bot->GetGUID().GetCounter();
    join.walk = PositionOf(goal.place);
    join.want = std::make_shared<AssemblyRules::WantOrder const>(std::move(order));
    join.deadline = static_cast<uint32>(GameTime::GetGameTime().count()) + sPlayerbotAIConfig.Assembly.DeadlineSeconds +
                    NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
    RpgStatus::Start(botAI, std::move(join), word);
    return true;
}

// Today's statuses are the executors (GoalApply::ExecutorFor). False when the goal cannot start here, having ended
// nothing. `word` is the Status row's word; a running status ends as interrupted
bool StartGoal(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals, GoalApply::Active const& goal,
               GoalApply::Executor executor, QuestTests const& tests, char const* word)
{
    NewRpgInfo& info = botAI->rpgInfo;
    switch (executor)
    {
        case GoalApply::Executor::Route:
            return StartRoute(botAI, bot, goals, goal.target, word);
        case GoalApply::Executor::Step:
            return Placed(bot, goal.place, true) &&
                   NewRpgInternal::StartStepOrder(botAI, bot, PositionOf(goal.place),
                                                  GoalApply::UnplacedNeeds(goals.plan.get(), goal), word);
        case GoalApply::Executor::Deliver:
            if (Quest const* quest = sObjectMgr->GetQuestTemplate(goal.target))
            {
                RpgStatus::Start(botAI, NewRpgInfo::DoQuest{quest, goal.target}, word);
                return true;
            }
            return false;
        case GoalApply::Executor::Grind:
            if (!Placed(bot, goal.place, true))
                return false;
            RpgStatus::Start(botAI, NewRpgInfo::GoGrind{PositionOf(goal.place)}, word);
            return true;
        case GoalApply::Executor::Gather:
        {
            // The plan's circuit when the goal is its first stop (professions WR13b); else the nearest live node.
            // Strength SG8: an earning walks the plan's earn circuit, resumed after an interlude its own (a later
            // plan holds none), lap after lap: its end is the earning's (EarnEnded), not the laps' or the
            // profession's, so it writes no profession rows and counts in no rate span
            NewRpgInfo::DoGather gather;
            Goals::GoalPlan const* plan = goals.plan.get();
            if (goal.kind == Goals::GoalKind::Money)
            {
                std::vector<uint32_t> const* stops = plan ? &plan->earnStops : nullptr;
                if ((!stops || stops->empty()) && goals.strengthRun && goals.strengthRun->earn)
                    stops = &goals.strengthRun->earn->stops;
                if (!stops || stops->empty() || stops->front() != goal.target)
                    return false;
                gather.circuit.assign(stops->begin(), stops->end());
                RpgStatus::Start(botAI, std::move(gather), word);
                return true;
            }
            Goals::GoalPlan::GatherCircuit const* const circuit = plan ? plan->CircuitOf(goal.target) : nullptr;
            uint32 creatures = 0;
            if (circuit)
            {
                gather.circuit.assign(circuit->stops.begin(), circuit->stops.end());
                gather.laps = std::max<uint32>(circuit->laps, 1);
                creatures = static_cast<uint32>(
                    std::count_if(circuit->stops.begin(), circuit->stops.end(), Gather::IsCreatureStop));
                // The span the observed rate counts (WPC13b): its zone and way as the circuit row names them
                gather.spanStartMs = std::max<uint32>(getMSTime(), 1);
                gather.span.zone = bot->GetZoneId();
                gather.span.way =
                    GatherRate::WayOf(static_cast<uint32>(circuit->stops.size()), circuit->herbStops, creatures);
                gather.visit = PlaceFeed::Begin(bot, PlaceOfLap(circuit->stops, circuit->herbStops));  // EC36b
            }
            RpgStatus::Start(botAI, std::move(gather), word);
            if (circuit)
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Profession, Professions::ChoiceWord(Professions::Choice::Gather),
                    Professions::ReasonWord(Professions::Reason::Circuit), static_cast<float>(circuit->stops.size()),
                    {{"laps", static_cast<float>(std::max<uint32>(circuit->laps, 1))},
                     {"herbs", static_cast<float>(circuit->herbStops)},
                     {"creatures", static_cast<float>(creatures)}},
                    goal.target);
            if (circuit)
                NoteEstimate(bot, Professions::Reason::Circuit, goal);
            return true;
        }
        case GoalApply::Executor::Fish:
        {
            // The trip to the water's place (professions WR16b): the executor probes a pool or open water there
            if (!Placed(bot, goal.place, true))
                return false;
            NewRpgInfo::DoFish fish;
            fish.shore = PositionOf(goal.place);
            RpgStatus::Start(botAI, std::move(fish), word);
            Professions::Reason const reason = goal.reason == "skill_up"   ? Professions::Reason::Access
                                               : goal.reason == "interest" ? Professions::Reason::Interest
                                               : goal.reason == "use_soon" ? Professions::Reason::UseSoon
                                                                           : Professions::Reason::Income;
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                               Professions::ChoiceWord(Professions::Choice::Fish), Professions::ReasonWord(reason),
                               goal.minutes, {}, goal.target);
            NoteEstimate(bot, Professions::Reason::Trip, goal);
            return true;
        }
        case GoalApply::Executor::Objective:
        {
            Objectives::AreaRow const* const row = Objectives::RowOfZone(goal.target);
            if (!row || !sPlayerbotAIConfig.WorldPvp.Enable || !ObjectiveCatalog::Usable(row->area))
                return false;
            if (goal.slots)
                return AskObjectiveParty(botAI, bot, *row, goal, word);
            std::optional<TraitRules::BotTraits> const traits =
                BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
            float const drive = traits ? TraitRules::Unit(*traits, TraitRules::Trait::Drive) : 0.0f;
            NewRpgInfo::OutdoorPvP visit;
            visit.area = row->area;
            visit.quests = goal.reason == Objectives::REASON_QUEST;
            float const stay = Objectives::StayMinutes(drive);
            visit.stayMs = static_cast<uint32>(stay * MINUTE * IN_MILLISECONDS);
            visit.wayMs = Objectives::WayMs(goal.minutes - stay);
            if (goal.reason == Objectives::REASON_PARTY)
            {
                std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
                if (!purpose || !GroupPurposeRules::RunsObjective(purpose->kind, purpose->state) ||
                    purpose->target != goal.target)
                    return false;
                visit.party = purpose->asker;
                // The asker's visit is the party's: the others stay as long
                if (purpose->asker != bot->GetGUID().GetCounter())
                    visit.stayMs = 0;
            }
            RpgStatus::Start(botAI, std::move(visit), word);
            return true;
        }
        case GoalApply::Executor::Dungeon:
        {
            // Dungeons WD5e-ii: the bot's own request, queued to the world thread (DungeonAsk::Request); DO_JOIN as
            // its asker waits for the purpose (a refused one never comes: the grace ends the wait), then walks with
            // it. The figures ride to the decision:dungeon row: the worth in units, the quests in takes. Dungeons-2
            // WE9: the goal's reason is the request's, `quests` or strength's `gear` (AddStrengthDungeon)
            static_assert(std::string_view(Goals::DUNGEON_GEAR_REASON) == std::string_view(DungeonAsk::REASON_GEAR) &&
                          std::string_view(Goals::DUNGEON_QUESTS_REASON) ==
                              std::string_view(DungeonAsk::REASON_QUESTS));
            if (!DungeonAsk::Request(bot, goal.target, goal.reason, {goal.units, goal.takes, goal.minutes}).empty())
                return false;
            NewRpgInfo::DoJoin join;
            join.asker = bot->GetGUID().GetCounter();
            join.deadline =
                static_cast<uint32>(GameTime::GetGameTime().count()) + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Join:
        {
            // Its own purpose's way (groups and guilds WS12d): a bot whose purpose gathers, the asker or a member,
            // walks to the meeting place. An offer's Join never starts: its take is a message (AnswerOffers)
            std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
            if (!purpose || purpose->asker != goal.target)
                return false;
            // The asker's step city (WS12e): the same status walks to the capital the plan picked
            bool const city = purpose->asker == bot->GetGUID().GetCounter() &&
                              purpose->state == GroupPurposeRules::State::Assembling &&
                              purpose->step == static_cast<uint8>(AssemblyRules::Step::City);
            // Dungeons WD6a: a set-out party's member on its way in takes the same status again
            if (!GroupPurposeMgr::Meets(*purpose, bot) && !GroupPurposeMgr::GoesIn(*purpose, bot) &&
                (!city || !Placed(bot, goal.place, false)))
                return false;
            NewRpgInfo::DoJoin join;
            if (city)
                join.city = PositionOf(goal.place);
            join.asker = purpose->asker;
            join.deadline = purpose->deadline + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            join.joined = true;
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Meet:
        {
            // The guild's meeting (guilds WGU3b): the way there and the wait, bounded by the book's meeting, which the
            // status reads again at each step
            uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
            std::optional<Guilds::GuildMeeting> const meeting = Guilds::StandingMeeting(goal.target, now);
            if (!meeting || bot->GetGuildId() != goal.target || !Placed(bot, goal.place, true) ||
                !GuildRules::IsTimeToCome(meeting->time, now, std::nullopt, true))
                return false;
            NewRpgInfo::DoJoin join;
            join.meet = {goal.target, meeting->time.start};
            join.deadline = meeting->time.start + GuildRules::MEETING_WAIT + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            NoteAttendance(botAI, bot, GuildRules::AttendanceWord(GuildRules::Attendance::Comes), goal.target,
                           meeting->time.start,
                           WorldTravel::WalkMinutes(bot->GetExactDist(goal.place.x, goal.place.y, goal.place.z),
                                                    bot->GetSpeed(MOVE_RUN)));
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Ask:
        {
            // An elite quest's request (groups and guilds WS3b): the want goes to the world thread (AssemblyMgr::Want,
            // which refuses what does not hold there), for the members the goal lacks, any role; WS20b (WS.80): the
            // band the quest groups' level gap below and above the party's level, its floor the level the slots were
            // counted at (EliteQuest::BandFloor). WS20b2 (WS.80): the goal walks to the ask's place first (AskPlace:
            // the offer's node, its target's on the bot's map, or the nearest ground within earshot of it that is not
            // deadly for the bot; none: no ask) and queues the want on arrival, the place it then stands at the
            // meeting place (NewRpgDoJoinAction::WalkToAsk); the deadline is the family's.
            // Assembly's memory, which the planner reads (Goals::EliteAskedOf), keeps a failed ask from being made
            // again. The bot waits as its own asker (DO_JOIN) until its purpose assembles, then while it does
            if (!goal.slots || !goal.target || !bot->IsAlive() || bot->GetMap()->Instanceable() ||
                !Placed(bot, goal.place, true))
                return false;
            uint8 const level = goal.bandLevel ? goal.bandLevel : static_cast<uint8>(bot->GetLevel());
            uint8 const gap = static_cast<uint8>(std::min<uint32>(QuestGroupConfigStorage().LevelGap, UINT8_MAX));
            std::optional<WorldPosition> const place = AskPlace(bot, goal.place, level, gap);
            if (!place)
                return false;
            uint32 const now = static_cast<uint32>(GameTime::GetGameTime().count());
            uint8 const top =
                static_cast<uint8>(std::min<uint32>(sWorld->getIntConfig(CONFIG_MAX_PLAYER_LEVEL), UINT8_MAX));
            AssemblyRules::WantOrder order =
                AssemblyRules::EliteWant(goal.target, goal.slots, Planner::EliteQuest::BandFloor(level, gap),
                                         Planner::EliteQuest::BandTop(level, gap, top), bot->GetMapId(),
                                         bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            order.worth = goal.valuePerMinute * goal.minutes;
            order.workMinutes = goal.workMinutes;
            NewRpgInfo::DoJoin join;
            join.asker = bot->GetGUID().GetCounter();
            join.walk = *place;
            join.want = std::make_shared<AssemblyRules::WantOrder const>(std::move(order));
            // The walk is bounded by the offer's reach (the ask's bound), well within the family's deadline
            join.deadline = now + sPlayerbotAIConfig.Assembly.DeadlineSeconds + NewRpgDoJoinAction::JOIN_GRACE_SECONDS;
            RpgStatus::Start(botAI, std::move(join), word);
            return true;
        }
        case GoalApply::Executor::Travel:
            // ApplyTravelOrder's refusals: the route follower starts alive, on the ground and in the open world
            if (!Placed(bot, goal.place, false) || !bot->IsAlive() || bot->IsInFlight() ||
                bot->GetMap()->Instanceable())
                return false;
            RpgStatus::Start(botAI, RpgStatus::TripTo(PositionOf(goal.place)), word);
            return true;
        case GoalApply::Executor::Wait:
            RpgStatus::Start(botAI, NewRpgInfo::Rest{}, word);
            bot->SetStandState(UNIT_STAND_STATE_SIT);
            return true;
        case GoalApply::Executor::Bind:
        {
            // The planner's order names its innkeeper (the hearth goal's target); the bridge's set-hearth names none:
            // the entry picks
            NewRpgInternal::BindOrder order{.word = word};
            if (goal.source == GoalApply::Source::Planner)
            {
                order.innkeeper = goal.target;
                order.innRating = goal.innRating;
                order.homeRating = goal.homeRating;
            }
            return NewRpgInternal::StartBind(botAI, order);
        }
        case GoalApply::Executor::Errand:
        {
            // A sick bot with no errand in reach goes by its hearthstone (NR3); its errand at the inn comes next. A bot
            // at the no-option bound goes home the same way (planner-4 PW1)
            if (goal.source == GoalApply::Source::Planner && Goals::HearthErrandReason(goal.reason))
            {
                goals.notStarted.path = GoalApply::Refusal::Stone;
                return NewRpgInternal::StartSickHearth(botAI, word, goal.reason == Goals::BOUND_HEARTH_REASON);
            }
            // The planner's order names its vendor (for a bag the nearest that sells it); the bridge's names none
            NewRpgInternal::ErrandOrder order{.order = true, .word = word};
            if (goal.source == GoalApply::Source::Planner)
            {
                order.reason = goal.reason.c_str();
                // A stop of its own (NR14) names a trainer key, a mount vendor or a beast: the trip plans it as the
                // due need it is, not as an ordered vendor
                if (!Goals::OwnStopReason(goal.reason))
                    order.vendor = goal.target;
                else if (goal.reason == Goals::TRAINING_REASON && goal.trainerEntry)
                {
                    order.trainer = goal.trainerEntry;
                    order.trainerPlace = PositionOf(goal.place);
                }
                else if (goal.reason == Goals::RUNE_REASON && goal.trainerEntry)
                {
                    order.forge = goal.trainerEntry;
                    order.forgePlace = PositionOf(goal.place);
                }
                order.strengthGear = goal.reason == Goals::STRENGTH_GEAR_REASON;  // strength SG7: the buy trip
                if (goal.kind == Goals::GoalKind::BuyBag)
                {
                    std::shared_ptr<PlannerIndexes const> const indexes = IndexesReady() ? Indexes() : nullptr;
                    order.item = goal.target;
                    order.vendor = indexes ? NewRpgInternal::BagVendorOf(botAI, *indexes, goal.target) : 0;
                }
            }
            return NewRpgInternal::StartErrand(botAI, order);
        }
        default:
            return false;
    }
}

// The published data a goals job needs: the indexes, the quest index and the node targets once they are final
// (questing-2 QS24c: the job waits for them as for the indexes; until then the bot takes the fallback's pick)
bool GoalsDataReady() { return IndexesReady() && QuestsReady() && !NodeTargetsPending(); }

// The share of each quest's work the bot has left (QuestFields::WorkLeft), from its log and the shared index; a quest
// the bot does not hold, or an index still building, counts as all its work left
std::function<float(uint32)> WorkLeftOf(Player* bot)
{
    std::shared_ptr<QuestIndex const> quests = QuestsReady() ? Quests() : nullptr;
    std::vector<QuestSlot> slots;
    FillSlots(bot, slots);
    return [quests = std::move(quests), slots = std::move(slots)](uint32 quest)
    {
        QuestRecord const* record = quests ? quests->Find(quest) : nullptr;
        auto const slot =
            std::find_if(slots.begin(), slots.end(), [quest](QuestSlot const& held) { return held.quest == quest; });
        return record && slot != slots.end() ? QuestFields::WorkLeft(*record, *slot) : 1.0f;
    };
}

// One option started as the bot's goal (GoalApply::StartActive); its row shows the ranking with it first. A goal (no
// interlude) starts its run anew, and does not start while its key stalled (log: the
// signature at this plan). An interlude keeps the run and progress of the goal it interrupts
GoalApply::StartResult StartOption(PlayerbotAI* botAI, Player* bot, GoalApply::BotGoals& goals,
                                   Goals::Option const& option, std::size_t index, uint32 now, uint64 log,
                                   QuestTests const& tests, char const* word, std::optional<uint32> variationSeed)
{
    GoalApply::Active goal = GoalApply::FromOption(option, GoalApply::Source::Planner, now);
    if (!GoalApply::MayReplace(goals.slot.Query(), goal.source))
    {
        goals.notStarted = {GoalApply::Refusal::Replace, GoalApply::Executor::None};  // planner-4 PW1
        return GoalApply::StartResult::Refused;
    }
    if (GoalApply::ErrandWaits(goals, goal, ErrandNow(bot)))
    {
        retrySkips.fetch_add(1, std::memory_order_relaxed);
        return GoalApply::StartResult::Retry;
    }
    // NQ29: a pressing or blocking need over an order under way ends it (GoalApply::NoteReplan); the work its quests
    // had left goes on the need row below
    bool const endsOrder = option.level >= Goals::NeedLevel::Pressing && GoalApply::OrderUnderWay(goals);
    float const workLeft = endsOrder ? GoalApply::MostWorkLeft(*goals.route.running, WorkLeftOf(bot)) : 0.0f;
    GoalApply::Executor const executor = GoalApply::ExecutorFor(goal, ReachOf(bot, goals, goal, tests));
    uint64 const key = GoalApply::GoalKey(goal, executor);
    goals.notStarted = {GoalApply::Refusal::Start, executor};  // planner-4 PW1: StartGoal's steps narrow the path
    // NQ5: an errand or bind that cannot start this second is no refusal: nothing is waited for or blocked
    char const* const blocked = executor == GoalApply::Executor::Errand || executor == GoalApply::Executor::Bind
                                    ? NewRpgInternal::ErrandBlocked(botAI)
                                    : nullptr;
    if (blocked)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Upkeep, "not_yet", blocked,
                           static_cast<float>(goal.kind));
    // Planner-3 PV3 (PV.1): the route cannot start while a live entry refuses a start where the bot stands (its
    // order's walk would be refused at once, SpotEnd::Refused): no failure and no block, the next plan tries again.
    // Planner-8 PQ14: at a spot shut in, nor can any other goal that goes somewhere
    bool const startRefused = (executor == GoalApply::Executor::Route && StartRefusedHere(botAI, bot)) ||
                              (GoalApply::WaitsForWayOut(executor, goal.reason) && ShutInHere(botAI, bot));
    // Planner-7 PX2b: while its take of an offer is open the bot asks for no party of its own (its purpose would refuse
    // the seat); the next plan tries again
    bool const asksParty = executor == GoalApply::Executor::Ask || executor == GoalApply::Executor::Dungeon ||
                           (executor == GoalApply::Executor::Objective && goal.slots);
    bool const notYet = blocked || startRefused || (asksParty && TakeOpen(botAI->planner));
    // Strength SG8 (PLAN 3.6): an interlude keeps the strength goal it interrupts (the needs' trip does not end an
    // earning): its run is set aside while the goal's status hands over and given back once the interlude holds
    std::optional<GoalApply::StrengthRun> aside = GoalApply::SetStrengthAside(goals, goal.kind);
    GoalApply::StartResult const result =
        GoalApply::StartActive(goals, goal.kind, executor,
                               {key, log, XpNow(bot), true, GameMs(), bot->GetLevel(), GainNow(bot, goal.kind), notYet},
                               [&] { return StartGoal(botAI, bot, goals, goal, executor, tests, word); });
    GoalApply::NoteStoneStart(goals, goal.reason, result, goals.notStarted.path);
    if (result != GoalApply::StartResult::Started && aside)
        goals.strengthRun = std::move(aside);
    NoteStalled(bot, goals);
    if (result == GoalApply::StartResult::Stalled)
        stalledSkips.fetch_add(1, std::memory_order_relaxed);
    if (result == GoalApply::StartResult::Refused)
        GoalApply::NoteRefused(goals, goal, ErrandNow(bot));
    if (result != GoalApply::StartResult::Started)
        return result;
    // NQ29: the need row (world-log upkeep need_<level>): an option a need made started, the option's reason, the most
    // work a quest of the order it ended had left (ref 1; 0 and ref 0 when it ended none)
    if (option.level != Goals::NeedLevel::None)
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Upkeep, std::string("need_") + WorldTravel::NeedLevelWord(option.level),
            Goals::LogWord(option.reason.empty() ? "none" : option.reason), workLeft, {}, endsOrder ? 1 : 0);
    goals.bagBought = false;  // a new order buys its own bag (OrderedBag)
    goals.ownStopDone = false;
    goals.sold = false;
    if (!aside && !Goals::IsInterlude(goal.kind))  // strength SG8: one that waited behind an interlude, replaced
        LogStrengthEnd(botAI, goals, true);
    goals.slot.Set(std::move(goal));
    // Strength SG6: its end remembers the choice; SG8: the progress an earning starts from
    if (GoalApply::StartStrength(goals, option, now, std::move(aside)))
        goals.strengthRun->earn->startProgress = EarnProgress(botAI, *goals.strengthRun->earn);
    // Profession coverage WPC29: the session under way goes on, ends (its end row) or a checkpoint's begins
    GoalApply::SessionStart const session = GoalApply::StartSession(goals, option, now);
    if (session.ended)
        LogSessionEnd(botAI, *session.ended, session.end);
    if (session.began && goals.sessionRun && goals.plan && goals.plan->ranked.session)
        LogSessionStart(bot, *goals.sessionRun, *goals.plan->ranked.session);
    GoalApply::ArrivedAsNear(goals, option.target);  // questing-3 QT5a: a far goal started at its place
    if (goals.plan && variationSeed)
        LogGoal(bot, goals.plan->ranked, goals.plan->route, &option, *variationSeed);
    else if (goals.plan)
        LogGoal(bot, GoalApply::ChosenFirst(goals.plan->ranked, index), goals.plan->route);
    return result;
}
}  // namespace Planner
