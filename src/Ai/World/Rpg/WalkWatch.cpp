/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WalkWatch.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "Awareness.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "HeldTrip.h"
#include "MoveSpline.h"
#include "NewRpgInternal.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Steering.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelProgressState.h"
#include "TravelWalkRules.h"
#include "WorldLog.h"

namespace WalkWatch
{
namespace
{
using BotMotionRules::End;
using BotMotionRules::Place;
using WalkRules::Result;
using WalkRules::Who;

constexpr float NO_ROW = -1.0f;
constexpr std::string_view LOOT_ACTION = "move to loot";

float Yards(Place const& a, Place const& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

Who WhoOf(TravelProgress::Owner owner)
{
    using TravelProgress::Owner;
    switch (owner)
    {
        case Owner::Walk:
            return Who::Walk;
        case Owner::Loot:
            return Who::Loot;
        case Owner::Giver:
            return Who::Giver;
        case Owner::Combat:
            return Who::Combat;
        case Owner::Control:
            return Who::Control;
        case Owner::Steer:
            return Who::Layer;
        case Owner::Rest:
            return Who::Rest;
        default:
            return Who::Other;
    }
}

// The dive's flag alone: BotMotion::FillsBreath would write it
Who OrBreath(PlayerbotAI const* botAI, Who who)
{
    return who == Who::Walk && botAI->motion && botAI->motion->dive.filling ? Who::Breath : who;
}

// Whether the door's last order is one of this walk: an action's move, and the loot action's for the loot walk alone
bool IsOwn(BotMotionRules::MoveRecord const& order, WalkRules::Kind kind)
{
    return order.asked.owner == BotMotionRules::Owner::Action && BotMotionRules::HasPlace(order.asked.word) &&
           (std::string_view(order.name.data()) == LOOT_ACTION) == (kind == WalkRules::Kind::Loot);
}

bool OnWaypoints(TravelLegs::Trip const& trip)
{
    return trip.legIdx < trip.legs.size() && trip.next > 0 && trip.next < trip.waypoints.size() &&
           trip.legs[trip.legIdx].type == TravelRoute::LegType::Walk;
}

// The walked yards from `from` to the far node of the link between two waypoints; below 0: none is known
float LinkYards(TravelLegs::Waypoint const& start, TravelLegs::Waypoint const& stop, TravelRoute::Point const& from)
{
    if (start.node == TravelLegs::NO_NODE || stop.node == TravelLegs::NO_NODE)
        return NO_ROW;
    TravelGraph const& graph = TravelGraph::Instance();
    TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
        [&graph](std::uint32_t node) { return graph.LinksOf(node); }, start.node, stop.node,
        [](TravelGraphLink const& link) { return link.type == TravelLinkType::Walk; });
    if (!rows.link)
        return NO_ROW;
    std::span<TravelGraphPoint const> const points = graph.PathOf(*rows.link);
    return points.empty() ? NO_ROW : TravelLegs::StoredYardsLeft(points, rows.reversed, from, graph.GetNode(stop.node));
}

// The rest to the waypoint ahead of the held trip
float RestToWaypoint(PlayerbotAI* botAI, Player const& bot, Place const& end, Place const& goal)
{
    float const straight = Yards(end, goal);
    HeldTrip const* const held = botAI->GetTravel().Trip();
    if (!held || !OnWaypoints(held->trip))
        return straight;
    TravelLegs::Trip const& trip = held->trip;
    // An order through the waypoint ahead ends beyond it: the way goes on from there, less what the order already runs
    if (trip.walk.through)
    {
        TravelRoute::Point const& ahead = trip.waypoints[trip.next].at;
        return -Yards({ahead.x, ahead.y, ahead.z}, end);
    }
    return std::max(straight, LinkYards(trip.waypoints[trip.next - 1], trip.waypoints[trip.next],
                                        {bot.GetMapId(), end.x, end.y, end.z}));
}

void Begin(Watch& watch, Walk const& walk, BotMotionRules::MoveRecord const& order, Place const& at,
           std::uint32_t stepMs, std::uint32_t nowMs)
{
    std::uint32_t const dropped = watch.droppedLaunch;
    // An order given since the watch was dropped is this walk's
    bool const first = !watch.begun;
    WalkRules::WalkRecord const last = watch.record;
    watch = Watch{};
    watch.record = WalkRules::Renew(last, walk.goal, walk.kind, nowMs);
    if (first)
        watch.record.given = last.given;
    watch.begun = true;
    watch.lookMs = nowMs;
    watch.at = at;
    watch.stepMs = stepMs;
    watch.seenLaunch = order.launch;
    // A trip's order that runs through a waypoint is the next waypoint's too. Any other order was the last walk's
    bool const runsOn = walk.kind == WalkRules::Kind::Trip && order.end == End::Runs && order.launch != dropped;
    watch.staleLaunch = runsOn ? 0 : order.launch;
}

// Takes a new order of the walk in, and reads the yards left. True at the first reading of an order
bool Measure(Watch& watch, PlayerbotAI* botAI, Player const& bot, Walk const& walk, BotMotionRules::Moves const& now)
{
    BotMotionRules::MoveRecord const& order = now.record;
    if (order.launch != watch.launch && order.launch != watch.staleLaunch)
    {
        if (watch.who == Who::Walk && IsOwn(order, walk.kind))
        {
            watch.launch = order.launch;
            watch.orderedAt = watch.at;  // the order came right after the last look
            watch.ordered = Yards(watch.orderedAt, order.asked.place);
            watch.rest = walk.rest ? walk.rest(botAI, bot, order.wayEnd, walk.goal.place) : walk.beyond;
            watch.measured = false;
            watch.pushed = watch.others;
            watch.others = false;
            watch.interrupted = false;
        }
        else
        {
            watch.others = true;
            // An order that ended while somebody else had the bot was theirs or was ended by them (a root): no strike
            if (order.end != End::Runs)
                watch.staleLaunch = order.launch;
        }
    }
    if (!watch.launch || order.launch != watch.launch)
        return false;

    // An order that does not run leaves the yards as they were last read. The whole way counts, as `rest` begins at its
    // end: a way with a jump is walked by pieces
    if (now.runs && now.own && now.walks)
        watch.left = std::max(0.0f, now.leftMs / 1000.0f * bot.movespline->Velocity() + watch.rest);
    else if (order.end == End::Arrived || order.wayDone)
        watch.left = std::max(0.0f, watch.rest);
    else
        return false;
    if (watch.measured)
        return false;
    watch.measured = true;
    return true;
}
}  // namespace

WalkRules::Goal GoalAt(ObjectGuid guid, Position const& place)
{
    return {guid.GetRawValue(), {place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()}};
}

Who WhoHas(PlayerbotAI* botAI, std::uint32_t nowMs)
{
    Player const& bot = *botAI->GetBot();
    if (bot.IsInCombat())
        return Who::Combat;
    if (!bot.IsAlive() || bot.IsInFlight() || bot.GetTransport() || bot.GetVehicle())
        return Who::Other;
    if (!botAI->CanMove())
        return Who::Control;
    if (Awareness::RestPauses(botAI, nowMs))
        return Who::Rest;
    if (botAI->GetTravel().HasLootInteraction())
        return Who::Loot;
    return Steering::Walks(botAI) ? Who::Layer : OrBreath(botAI, Who::Walk);
}

Who WhoOnTrip(PlayerbotAI* botAI, HeldTrip const& trip) { return OrBreath(botAI, WhoOf(trip.progress.CurrentOwner())); }

Result Look(Watch& watch, PlayerbotAI* botAI, Walk const& walk)
{
    Player* const bot = botAI->GetBot();
    std::uint32_t const nowMs = getMSTime();
    BotMotionRules::Moves const now = BotMotion::Read(botAI);
    BotMotionRules::MoveRecord const& order = now.record;
    Place const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    std::uint32_t const stepMs = Steering::LastStepOf(botAI).atMs;
    if (!watch.begun || !WalkRules::SameGoal(watch.record.goal, walk.goal))
        Begin(watch, walk, order, at, stepMs, nowMs);

    watch.who = walk.who;
    watch.apart = walk.gaps && (nowMs - watch.lookMs >= WalkRules::GAP_MS || order.launch - watch.seenLaunch > 1);
    if (watch.apart)
    {
        watch.others = true;
        watch.record.ran = false;
    }
    watch.firstReading = Measure(watch, botAI, *bot, walk, now);
    watch.raised = watch.firstReading && watch.pushed;
    if (watch.who != Who::Walk || watch.others || watch.stepMs != stepMs)
        watch.interrupted = true;

    WalkRules::Seen seen;
    seen.goal = walk.goal;
    seen.left = watch.left;
    seen.launch = watch.launch;
    seen.end = !watch.launch ? End::None : order.launch == watch.launch ? order.end : End::Replaced;
    seen.moved = Yards(watch.orderedAt, at);
    seen.ordered = watch.ordered;
    seen.who = watch.who;
    seen.jumping = bot->GetMotionMaster()->IsArcInFlight();
    seen.pushed = watch.raised;
    WalkRules::Look(watch.record, seen, nowMs);

    watch.lookMs = nowMs;
    watch.stepMs = stepMs;
    watch.seenLaunch = order.launch;
    watch.at = at;
    return watch.record.result;
}

Result LookAtTrip(PlayerbotAI* botAI, HeldTrip& trip)
{
    Walk walk;
    walk.kind = WalkRules::Kind::Trip;
    walk.goal = GoalAt(ObjectGuid::Empty, trip.walkTo == WorldPosition() ? trip.dest : trip.walkTo);
    walk.who = WhoOnTrip(botAI, trip);
    walk.rest = RestToWaypoint;
    if (OnWaypoints(trip.trip))
    {
        TravelRoute::Point const& ahead = trip.trip.waypoints[trip.trip.next].at;
        walk.goal.place = {ahead.x, ahead.y, ahead.z};
    }
    return Look(trip.walkWatch, botAI, walk);
}

void Ordered(Watch& watch, PlayerbotAI* botAI)
{
    watch.record.given = Steering::HearsBlocked(botAI, watch.record.goal.guid);
}

bool ReadBlocked(Watch& watch, PlayerbotAI* botAI, std::vector<BlockedWay::Spot>* shut)
{
    WalkRules::Order const own = WalkRules::OrderOf(watch.record);
    std::vector<BlockedWay::Spot> spots;
    if (!own.launch || !Steering::WalkBlocked(botAI, own.launch, own.goal, &spots))
        return false;
    std::vector<std::uint64_t> creatures;
    for (BlockedWay::Spot const& spot : spots)
        creatures.push_back(spot.id);
    WalkRules::Block(watch.record, creatures.data(), creatures.size());
    if (shut)
        *shut = std::move(spots);
    return true;
}

void GaveUpRow(Watch const& watch, Player* bot, char const* starter, std::uint32_t ref)
{
    if (!WorldLog::Active())
        return;
    auto const shown = [](float yards) { return yards == UNKNOWN_YARDS ? -1.0f : yards; };
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "walk_given_up",
                       std::string(starter) + (watch.record.result == Result::NoWay ? ":no_way" : ":stalled"),
                       shown(watch.left),
                       {{"least", shown(watch.record.least)}, {"clock_s", watch.record.clockMs / 1000.0f}}, ref);
}

void Drop(Watch& watch)
{
    std::uint32_t const last = watch.seenLaunch;
    watch = Watch{};
    watch.droppedLaunch = last;
}
}  // namespace WalkWatch
