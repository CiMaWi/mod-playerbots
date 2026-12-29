/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WalkCompare.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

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

namespace WalkCompare
{
namespace
{
using BotMotionRules::End;
using BotMotionRules::Place;
using WalkRules::Result;
using WalkRules::Who;

constexpr float UNKNOWN = std::numeric_limits<float>::max();
constexpr float NOT_MEASURED = -1.0f;
// The two clocks look at different ticks: give-ups this near to each other agree
constexpr std::uint32_t AGREE_MS = 2000;
constexpr float GREW_YARDS = 140.0f;  // 30 s of a run
constexpr float ROUND_RATIO = 1.5f;   // a longer way than this over the straight line leads round
constexpr std::string_view LOOT_ACTION = "move to loot";
constexpr char const* GOING = "going";
constexpr char const* STALLED = "stalled";

constexpr std::array<char const*, 5> SITE_WORDS = {"trip", "goto", "quest", "gather", "loot"};

float Yards(Place const& a, Place const& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

float Shown(float yards) { return yards == UNKNOWN ? NOT_MEASURED : yards; }

WalkRules::Kind KindOf(Site site)
{
    return site == Site::Trip   ? WalkRules::Kind::Trip
           : site == Site::Loot ? WalkRules::Kind::Loot
                                : WalkRules::Kind::Walk;
}

char const* WordOf(Twin const& twin)
{
    switch (twin.record.result)
    {
        case Result::Arrived:
            return "arrived";
        case Result::Stalled:
            return STALLED;
        case Result::Blocked:
            return "blocked";
        case Result::NoWay:
            return "no_way";
        default:
            return twin.who == Who::Walk ? GOING : "held";
    }
}

Who WhoOfTrip(TravelProgress::Owner owner)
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

Who WhoHas(PlayerbotAI* botAI, Player const& bot, Site site, std::uint32_t nowMs)
{
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    Who who = Who::Walk;
    // A quest's or a gathering's walk is the trip's while one is held
    if (trip && site != Site::GoTo && site != Site::Loot)
        who = WhoOfTrip(trip->progress.CurrentOwner());
    else if (bot.IsInCombat())
        who = Who::Combat;
    else if (!bot.IsAlive() || bot.IsInFlight() || bot.GetTransport() || bot.GetVehicle())
        who = Who::Other;
    else if (!botAI->CanMove())
        who = Who::Control;
    else if (Awareness::RestPauses(botAI, nowMs))
        who = Who::Rest;
    else if (travel.HasLootInteraction())
        who = Who::Loot;
    else if (Steering::Walks(botAI))
        who = Who::Layer;
    // BotMotion::FillsBreath would write the flag
    if (who == Who::Walk && botAI->motion && botAI->motion->dive.filling)
        who = Who::Breath;
    return who;
}

// Whether the door's last order is one of this walk: an action's move, and the loot action's for the loot walk alone
bool IsOwn(BotMotionRules::MoveRecord const& order, Site site)
{
    return order.asked.owner == BotMotionRules::Owner::Action && BotMotionRules::HasPlace(order.asked.word) &&
           (std::string_view(order.name.data()) == LOOT_ACTION) == (site == Site::Loot);
}

bool OnWaypoints(TravelLegs::Trip const& trip)
{
    return trip.legIdx < trip.legs.size() && trip.next > 0 && trip.next < trip.waypoints.size() &&
           trip.legs[trip.legIdx].type == TravelRoute::LegType::Walk;
}

// The walked yards from `from` to the far node of the link between two waypoints; below 0: none is known
float LinkYards(TravelLegs::Waypoint const& start, TravelLegs::Waypoint const& stop, TravelRoute::Point const* from)
{
    if (start.node == TravelLegs::NO_NODE || stop.node == TravelLegs::NO_NODE)
        return NOT_MEASURED;
    TravelGraph const& graph = TravelGraph::Instance();
    TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
        [&graph](std::uint32_t node) { return graph.LinksOf(node); }, start.node, stop.node,
        [](TravelGraphLink const& link) { return link.type == TravelLinkType::Walk; });
    if (!rows.link)
        return NOT_MEASURED;
    if (!from)
        return rows.link->pathLength;
    std::span<TravelGraphPoint const> const points = graph.PathOf(*rows.link);
    return points.empty() ? NOT_MEASURED
                          : TravelLegs::StoredYardsLeft(points, rows.reversed, *from, graph.GetNode(stop.node));
}

// The yards from the end of the order's way to the walk's goal: along the held trip's route where there is one, else
// the straight line
float RestYards(PlayerbotAI* botAI, Player const& bot, Site site, Place const& end, Place const& goal)
{
    float const straight = Yards(end, goal);
    HeldTrip const* const held = botAI->GetTravel().Trip();
    if (!held || site == Site::GoTo || site == Site::Loot || !OnWaypoints(held->trip))
        return straight;
    TravelLegs::Trip const& trip = held->trip;
    // An order through the waypoint ahead ends beyond it: the way goes on from there, less what the order already runs
    TravelRoute::Point const& ahead = trip.waypoints[trip.next].at;
    bool const through = trip.walk.through;
    float const beyond = through ? Yards({ahead.x, ahead.y, ahead.z}, end) : 0.0f;
    TravelRoute::Point const from = through ? ahead : TravelRoute::Point{bot.GetMapId(), end.x, end.y, end.z};
    auto const piece = [](TravelLegs::Waypoint const& start, TravelLegs::Waypoint const& stop,
                          TravelRoute::Point const& at) { return LinkYards(start, stop, &at); };
    if (site == Site::Trip)
        return through ? -beyond
                       : std::max(straight, piece(trip.waypoints[trip.next - 1], trip.waypoints[trip.next], from));
    TravelRoute::Point const last = trip.legs.back().to;
    if (last.mapId != bot.GetMapId())
        return straight;
    return TravelLegs::RouteRestYards(
               trip, from, NewRpgInternal::GraphNodeAt,
               [](TravelLegs::Waypoint const& start, TravelLegs::Waypoint const& stop)
               { return LinkYards(start, stop, nullptr); }, piece) +
           Yards({last.x, last.y, last.z}, goal) - beyond;
}

void Row(Twin& twin, Player* bot, char const* oldWord)
{
    twin.rowed = true;
    std::string const words = std::string(oldWord) + ">" + WordOf(twin);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, SITE_WORDS[static_cast<std::size_t>(twin.site)],
                       words, Shown(twin.left),
                       {{"straight", twin.straight},
                        {"way", twin.way},
                        {"clock_s", twin.record.clockMs / 1000.0f},
                        {"held_s", twin.heldMs / 1000.0f},
                        {"range", twin.range}},
                       twin.ref);
}

void Begin(Twin& twin, Walk const& walk, BotMotionRules::MoveRecord const& order, Place const& at, std::uint32_t nowMs)
{
    twin = Twin{};
    twin.record = WalkRules::Begin(walk.goal, KindOf(walk.site), nowMs);
    twin.site = walk.site;
    twin.ref = walk.ref;
    twin.begun = true;
    twin.lookMs = nowMs;
    twin.at = twin.countAt = at;
    twin.seenLaunch = order.launch;
    // A trip's order that runs through a waypoint is the next waypoint's too. Any other order was the last walk's
    twin.staleLaunch = walk.site == Site::Trip && order.end == End::Runs ? 0 : order.launch;
}

// Takes a new order of the walk in, and reads the yards left. True at the first reading of an order
bool Measure(Twin& twin, PlayerbotAI* botAI, Player const& bot, Walk const& walk, BotMotionRules::Moves const& now)
{
    BotMotionRules::MoveRecord const& order = now.record;
    if (order.launch != twin.launch && order.launch != twin.staleLaunch)
    {
        if (twin.who == Who::Walk && IsOwn(order, walk.site))
        {
            twin.launch = order.launch;
            twin.orderedAt = twin.at;  // the order came right after the last look
            twin.ordered = Yards(twin.orderedAt, order.asked.place);
            twin.rest = RestYards(botAI, bot, walk.site, order.wayEnd, walk.goal.place);
            twin.measured = false;
            twin.pushed = twin.others;
            twin.others = false;
        }
        else
            twin.others = true;
    }
    if (!twin.launch || order.launch != twin.launch)
        return false;

    // An order that does not run leaves the yards as they were last read
    if (now.runs && now.own && now.walks)
        twin.left = std::max(
            0.0f, std::max(0, bot.movespline->timeElapsed()) / 1000.0f * bot.movespline->Velocity() + twin.rest);
    else if (order.end == End::Arrived || order.wayDone)
        twin.left = std::max(0.0f, twin.rest);
    else
        return false;
    if (twin.measured)
        return false;
    twin.measured = true;
    twin.way = twin.left;
    return true;
}

// The two counts: a loot walk's way against its straight line, and a walk whose own way grew
void Count(Twin& twin, Player* bot, bool pushed)
{
    if (twin.site == Site::Loot && !twin.wayRowed)
    {
        twin.wayRowed = true;
        float const ratio = twin.straight > 0.0f ? twin.way / twin.straight : 1.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, "loot_way",
                           ratio > ROUND_RATIO ? "round" : "direct", twin.way,
                           {{"straight", twin.straight}, {"ratio", ratio}}, twin.ref);
    }
    float const least = twin.record.least;
    if (!pushed && !twin.grewRowed && least != UNKNOWN && twin.left - least > GREW_YARDS)
    {
        twin.grewRowed = true;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::WalkCompare, "grew",
                           SITE_WORDS[static_cast<std::size_t>(twin.site)], twin.left - least,
                           {{"straight", twin.straight}, {"way", twin.way}, {"least", least}}, twin.ref);
    }
}
}  // namespace

WalkRules::Goal GoalAt(ObjectGuid guid, Position const& place)
{
    return {guid.GetRawValue(), {place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()}};
}

void Look(Twin& twin, PlayerbotAI* botAI, Walk const& walk)
{
    if (!WorldLog::Active())
        return;
    Player* const bot = botAI->GetBot();
    std::uint32_t const nowMs = getMSTime();
    BotMotionRules::Moves const now = BotMotion::Read(botAI);
    BotMotionRules::MoveRecord const& order = now.record;
    Place const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (walk.fresh || !twin.begun || !WalkRules::SameGoal(twin.record.goal, walk.goal))
        Begin(twin, walk, order, at, nowMs);

    std::uint32_t const span = nowMs - twin.lookMs;
    twin.who = WhoHas(botAI, *bot, walk.site, nowMs);
    // GoTo and the loot walk are not looked at in a fight: a long gap, or orders in between, were somebody else's
    bool const apart = span >= WalkRules::GAP_MS ||
                       ((walk.site == Site::GoTo || walk.site == Site::Loot) && order.launch - twin.seenLaunch > 1);
    if (apart)
    {
        twin.others = true;
        twin.record.ran = false;
    }
    twin.straight = Yards(at, walk.goal.place);
    bool const first = Measure(twin, botAI, *bot, walk, now);
    bool const pushed = first && twin.pushed;
    if (first)
        Count(twin, bot, pushed);

    WalkRules::Seen seen;
    seen.goal = walk.goal;
    seen.left = twin.left;
    seen.launch = twin.launch;
    seen.end = !twin.launch ? End::None : order.launch == twin.launch ? order.end : End::Replaced;
    seen.moved = Yards(twin.orderedAt, at);
    seen.ordered = twin.ordered;
    seen.who = twin.who;
    seen.jumping = bot->GetMotionMaster()->IsArcInFlight();
    seen.pushed = pushed;
    float const least = twin.record.least;
    WalkRules::Look(twin.record, seen, nowMs);

    if (twin.record.least < least)
    {
        twin.countAt = at;
        twin.range = 0.0f;
        twin.heldMs = 0;
    }
    twin.range = std::max(twin.range, Yards(twin.countAt, at));
    if (apart || twin.who != Who::Walk)
        twin.heldMs += span;
    twin.lookMs = nowMs;
    twin.seenLaunch = order.launch;
    twin.at = at;

    if (twin.record.result == Result::UnderWay || twin.rowed)
        return;
    if (!twin.gaveMs)
        twin.gaveMs = std::max<std::uint32_t>(nowMs, 1);
    else if (nowMs - twin.gaveMs >= AGREE_MS)
        Row(twin, bot, GOING);
}

void Look(std::shared_ptr<Twin>& twin, PlayerbotAI* botAI, Walk const& walk)
{
    if (!WorldLog::Active())
        return;
    if (!twin)
        twin = std::make_shared<Twin>();
    Look(*twin, botAI, walk);
}

void LookAtTrip(PlayerbotAI* botAI)
{
    HeldTrip* const travel = botAI->GetTravel().Trip();
    if (!travel || !WorldLog::Active())
        return;
    WorldPosition const& place = travel->walkTo == WorldPosition() ? travel->dest : travel->walkTo;
    WalkRules::Goal goal = GoalAt(ObjectGuid::Empty, place);
    if (OnWaypoints(travel->trip))
    {
        TravelRoute::Point const& ahead = travel->trip.waypoints[travel->trip.next].at;
        goal.place = {ahead.x, ahead.y, ahead.z};
    }
    Look(travel->walkTwin, botAI, {Site::Trip, goal, travel->tripId, false});
}

void GaveUp(Twin& twin, PlayerbotAI* botAI, char const* word)
{
    if (WorldLog::Active() && twin.begun && !twin.rowed && std::string_view(word) != WordOf(twin))
    {
        bool const agrees = twin.record.result == Result::UnderWay && std::string_view(word) == STALLED &&
                            twin.record.clockMs + AGREE_MS >= WalkRules::LimitMs(twin.record.kind);
        if (!agrees)
            Row(twin, botAI->GetBot(), word);
    }
    twin = Twin{};
}

void GaveUp(std::shared_ptr<Twin> const& twin, PlayerbotAI* botAI, char const* word)
{
    if (twin)
        GaveUp(*twin, botAI, word);
}
}  // namespace WalkCompare
