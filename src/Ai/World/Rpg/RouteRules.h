/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROUTERULES_H
#define _PLAYERBOT_ROUTERULES_H

// Route search for one bot over the travel graph (TravelGraph.h), costed in seconds. Player-free on purpose: the bot is
// a plain-data Snapshot filled on its map thread, the graph is immutable once ready and the stuck edges are an
// immutable StuckEdges snapshot, so Search() is a pure function any thread may run. tests/route-rules-selftest.cpp
// runs its Selftest().
//
// Costs (seconds):
// - the ends: an end within NODE_REACH_YARDS of its nearest node that it may use joins the graph through that node
//   alone, at 0 s (a target's node, the node the bot stands at); any other end walks to its END_NODES nearest nodes
//   the mesh joins it to. Which those are is the mesh's word where the request holds it (EndChoice, pathing PA115b:
//   one search run outward from the end on the bot's map thread, so nearest means walked yards, a node a floor away
//   is not taken, and the walk is priced as walked). Else, of its JOIN_SCAN nearest by straight distance, those whose
//   walk the bot's record has not refused (NodeEnds::Pick; the follower's probe is the mesh's word, pathing PA55),
//   the END_NODES nearest only when every one is refused.
//   When an end's node leads nowhere (no route: a one-way or cut-off node), the search runs once more with every end
//   at its END_NODES nearest
//   Start and goal within DIRECT_YARDS on one map may also be walked directly, unless both ends are at a node. Where
//   the request holds the mesh's word of that walk (DirectChoice, pathing PA.26 item 2) it is walked only where the
//   mesh found it within its bound, priced by its walked yards; a request without it (an estimate) prices it straight
// - walk: run part / run speed + swum part / swim speed, times the legacy annoyance of mobs (+10% per level they are
//   more than 10 above the bot) and of the other faction's guards and NPCs (+30% per level); never removed. Only a
//   flooded way's links (TravelGraphLink::dive) are refused, to a bot whose full breath does not cover them.
//   The choice between two walks counts a swum yard as WATER_PRICE yards run (WaterSurcharge) and a road's dry yards
//   as ROAD_PRICE of theirs (RoadDiscount); the seconds a route reports have neither. Whether a route rides is
//   decided by its seconds alone, without the water's price (TripSearch)
// - portal (area trigger): its stored 3 s
// - flight: path length / flight speed + 5 s boarding + the fare weighed by the purse (FareSeconds). Only when the
//   bot's team has a flight master at both ends, the fare is affordable and the destination node is known. The origin
//   node need not be known: a bot reaching a flight master learns its node there (NewRpgTravelFlightAction does), and
//   a flight chain's later origins are earlier destinations, known already
// - transport (only with allowTransport; WT19): elevators their stored seconds, ships and zeppelins the expected wait
//   (half the vessel's period, read from the core when the graph loads) plus its ride
//   (TravelGraphLink::VesselSeconds); a wait point's link to its stop (no object)
//   its walk. A stop with a wait point is reached and left only through the wait point and its rides
//   (TravelGraph::OffWaitStop), so a crossing runs wait point, stop, ride, stop, wait point. The wait point's link is
//   part of the ride (WT.56): a stop entered from a wait point is left by a ride alone (no second wait-point link, no
//   fly edge), so no route walks through a stop; a wait-point link that joins no stop (its ride is not in the graph)
//   is taken by no route. A transport leg always has its ride
// - static portal (a portal object a player clicks, WT55d): its stored 3 s, as an area trigger
// - hearthstone: 10 s cast plus the remaining cooldown plus HEARTH_WORTH_SECONDS, from the bot's position to its bind
//   point. The worth is what the stone could save later while it cools down again (a long way home, a way out of a
//   dangerous place), not what it saves now (the user, 2026-11-28; questing WQ55): a route takes the stone only when
//   it is that much shorter than the best route without it, as a flight's fare is weighed (FareSeconds). Only from
//   the start: using it later arrives no earlier (max(cooldown, t) + 10 s is never less than cooldown + 10 s)
//   A cooldown above HEARTH_WAIT_CAP_MS (3 min) is no edge: the follower never waits that long
// - class teleport (PA117g): a spell of the bot's class that carries it to one place, by itself or by the gate it opens
//   (CLASS_TELEPORTS; the place is the core's spell_target_position), its cast plus the remaining cooldown, from the
//   bot's position to that place, which joins its END_NODES nearest nodes as the bind point does. Only from the start,
//   as the hearthstone; no worth: a spell without the stone's long cooldown keeps nothing for later. A cooldown above
//   HEARTH_WAIT_CAP_MS is no edge
// - talk flight (pathing-4 PF9): the flight a creature's talk offers the bot (TALK_FLIGHTS), from the creature's place,
//   which the END_NODES nodes nearest it lead to, to the flight's end, joined as a teleport's landing; its path's
//   length at the flight speed plus FLIGHT_BOARDING_SECONDS, no fare. A flight leg with its talker
// - an edge flagged by Stuck events costs Params::stuckPenalty times more, and is skipped after STUCK_SKIP_FLAGS
// - the request's refused entries (Refusals: the live entries of the bot's record of failed attempts and the
//   search's own closures) leave out what failed: a graph link (either way), a walk off the graph (both ends within
//   SAME_WALK_YARDS), a graph node within PLACE_YARDS of a refused place as a start or goal node, the hearthstone,
//   the class teleports, the talk flight
// - fly (own flying mount, WU10, WT61b): for a bot that may fly on the goal's map, not refused flying, edges from
//   every vertex there that may take off to the goal and to the nodes nearest it that may land (FLY_EDGES_PER_NODE at
//   most), their straight yards at the bot's air speed plus FLY_OVERHEAD_SECONDS. With flight maps a takeoff or a
//   landing is a fly end (FlyEnd) or a platform's takeoff spot a straight walk off (PlatformSpot); the bot's own spot
//   takes off only with Snapshot::takeoffHere, and no spot refused for a takeoff does (Refusals::takeoffs); a hop
//   under the ground hop is no edge
// - air (graph link type 7, WT61): only for a bot that may fly on its map, not refused flying, its straight yards at
//   the bot's air speed plus FLY_OVERHEAD_SECONDS; never from a spot that takes off no fly edge
// The fly legs the search chose are then flown (Search, one FlightRules::Search each); a failed flight closes its air
// link or its fly edge's ends and the search runs again, at most FLY_TRIES times, then once with flying closed
//
// Without a goal (CostsFrom; questing QS20, QS.17) the same search gives the bot's seconds to every graph node within
// a bound: the start's join with its retry, the hearthstone, the class teleports, the links, the fare budget and the
// refusals as a trip
// has them. What a goal brings is not in it: the fly edges, the direct walk, the estimate and the goal's side of the
// retry. A bot that may fly is priced over the ground and the graph's air links

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../Awareness/DangerRules.h"
#include "BlockedWayRules.h"
#include "FailedAttemptRules.h"
#include "FlightRules.h"
#include "RouteTypes.h"
#include "TravelGraph.h"

namespace TravelRoute
{
constexpr std::size_t TAXI_MASK_SIZE = 14;      // TaxiMaskSize (DBCStructure.h): 448 taxi nodes, PlayerTaxi's layout
constexpr std::size_t END_NODES = 5;            // graph nodes the bot, the goal and the bind point connect to
constexpr float DIRECT_YARDS = 100.0f;          // start and goal this close on one map: the direct walk is asked
constexpr float SAME_WALK_YARDS = 10.0f;        // a walk off the graph with both ends this close to a refused one's
constexpr float HEARTH_CAST_SECONDS = 10.0f;    // the hearthstone's cast
constexpr float HEARTH_WORTH_SECONDS = 300.0f;  // a ready hearthstone's worth: the route time its use must save
constexpr std::uint32_t HEARTH_WAIT_CAP_MS = 3 * 60 * 1000;  // a longer cooldown: no hearth or class teleport edge
constexpr float FLIGHT_BOARDING_SECONDS = 5.0f;              // talking to the flight master, mounting and landing
constexpr float FULL_PURSE_SECONDS = 3600.0f;  // at thrift 100, a fare of all one's money weighs an hour of travel
// A route answer's life from its request: the service keeps it, the follower waits for it and applies it this long
constexpr std::uint32_t ANSWER_KEEP_MS = 60 * 1000;
constexpr std::uint16_t STUCK_SKIP_FLAGS = 3;  // an edge flagged this often within the avoid window is skipped
constexpr float NODE_REACH_YARDS = 10.0f;      // an end this close to a node is that node (a trip's, a stuck walk's)
constexpr std::size_t STUCK_QUEUE_MAX = 4096;  // reports waiting for the world thread; more are dropped
constexpr std::uint32_t NO_LINK = std::numeric_limits<std::uint32_t>::max();
constexpr float UNREACHED = std::numeric_limits<float>::infinity();
constexpr float ANY_DIVE = std::numeric_limits<float>::infinity();  // Snapshot::diveYards of one that needs no breath
// Logic cost LG18: a node's seconds that a search ended before settling (NodeCosts::wanted); no price, and not
// UNREACHED either: a read of one is a logic error (Searched)
constexpr float NOT_SEARCHED = -1.0f;
constexpr std::uint32_t FLY_MAP_OUTLAND = 530;  // the two maps 3.3.5 lets players fly on
constexpr std::uint32_t FLY_MAP_NORTHREND = 571;
// The maps of the open world a route may cross: the continents, the Deeprun Tram and the Ebon Hold. A map that is not
// one of them is an instance: a way into it or on in it is fine, but no way through it (Stratholme's two entrances
// would save a road and cost a dungeon)
constexpr bool OpenWorld(std::uint32_t mapId)
{
    return mapId == 0 || mapId == 1 || mapId == 369 || mapId == FLY_MAP_OUTLAND || mapId == FLY_MAP_NORTHREND ||
           mapId == 609;
}
// Whether a link leaves an instance for the open world on a route that began outside: the way through
constexpr bool ThroughInstance(std::uint32_t startMap, std::uint32_t fromMap, std::uint32_t toMap)
{
    return OpenWorld(startMap) && !OpenWorld(fromMap) && OpenWorld(toMap);
}
constexpr float FLY_OVERHEAD_SECONDS = 10.0f;  // a fly leg's mount cast, steep climb and descent, and dismount
// A walk between two road nodes counts this share of its walk seconds in the route's choice (PA117j, PA.26 item 4:
// bots prefer roads on longer trips); the seconds a route reports stay the walk's
constexpr float ROAD_PRICE = 0.8f;
// A yard swum counts as this many yards run where the choice is between two walks (pathing-supervised PS.13): bots
// go round water, but not a long way round. The seconds a route reports stay the swim's
constexpr float WATER_PRICE = 5.0f;
constexpr std::size_t FLY_EDGES_PER_NODE = END_NODES + 1;  // a vertex's fly edges: to the goal and its landing nodes
constexpr std::size_t FLY_LANDING_SCAN = 4 * END_NODES;    // nodes nearest the goal looked at for landing nodes
constexpr std::size_t JOIN_SCAN = 4 * END_NODES;           // nodes nearest an end looked at for those it is joined to
// An end's nodes by walked yards (EndChoice) lie within this walk of it; with none so near, its nearest alone
constexpr float END_REACH_YARDS = 100.0f;
constexpr std::uint32_t FLY_TRIES = 3;  // searches per route that may fly while flights fail (Search); then one walks
constexpr float FLY_OWN_SPOT_YARDS = 10.0f;  // route points this close to the bot are its own spot (a walk ends
                                             // within 5 yd of its node)
constexpr float FLY_PLATFORM_YARDS = FlightRules::PLATFORM_YARDS;  // this far above its cell's ground: no fly end
constexpr float FLY_TAKEOFF_WALK_YARDS = 500.0f;  // a platform point walks at most this far to a takeoff spot

inline float Distance(Point const& a, Point const& b)
{
    float const dx = a.x - b.x;
    float const dy = a.y - b.y;
    float const dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A class's teleport a route may take (PA117g): the class (the core's Classes) and its spell. The core gives where it
// lands and its cast (RouteService.cpp, ClassTeleports)
struct ClassTeleportSpell
{
    std::uint8_t classId;
    std::uint32_t spell;
};
// The mage's (CLASS_MAGE 8: Stormwind, Ironforge, Undercity, Orgrimmar, Exodar, Silvermoon, Theramore and Stonard at
// level 20, Darnassus and Thunder Bluff at 30, Shattrath's two at 60, Dalaran at 71; the faction follows the spells the
// bot knows), the druid's (CLASS_DRUID 11) and the death knight's Death Gate (CLASS_DEATH_KNIGHT 6, KD4a), which opens
// a gate to click
constexpr std::array<ClassTeleportSpell, 15> CLASS_TELEPORTS{{{8, 3561},
                                                              {8, 3562},
                                                              {8, 3563},
                                                              {8, 3567},
                                                              {8, 32271},
                                                              {8, 32272},
                                                              {8, 49359},
                                                              {8, 49358},
                                                              {8, 3565},
                                                              {8, 3566},
                                                              {8, 33690},
                                                              {8, 35715},
                                                              {8, 53140},
                                                              {11, 18960},
                                                              {6, 50977}}};

// A class teleport the bot knows, filled from the core: where it lands, its cast and its cooldown left
struct Teleport
{
    std::uint32_t spell{0};
    Point to;
    float castSeconds{0.0f};
    std::uint32_t cooldownMs{0};  // 0 = ready
};

// A flight that a creature offers by its talk to one class of one side, free and without a known taxi node (pathing-4
// PF9): no travel node and no flight link knows it. One row per side; the core's script starts the taxi
// (NewRpgInternal::TakeTalkFlight)
struct TalkFlight
{
    std::uint8_t classId;
    std::uint8_t team;       // TeamId
    std::uint32_t talker;    // the creature
    std::uint32_t path;      // the TaxiPath it starts
    std::uint32_t fromTaxi;  // and its two taxi nodes
    std::uint32_t toTaxi;
    Point at;     // where the bot stands to talk, beside the creature
    Point to;     // where the flight ends
    float yards;  // the path's length
};
// Moonglade's two flight masters for druids: to Rut'theran Village and to Thunder Bluff
constexpr std::array<TalkFlight, 2> TALK_FLIGHTS{
    {{11, 0, 11800, 315, 62, 27, {1, 7793.5f, -2402.0f, 489.6f}, {1, 8645.9f, 844.6f, 25.8f}, 4559.0f},
     {11, 1, 11798, 316, 63, 22, {1, 7787.0f, -2405.0f, 489.6f}, {1, -1197.3f, 29.2f, 178.8f}, 11982.0f}}};

constexpr std::optional<TalkFlight> TalkFlightOf(std::uint8_t classId, std::uint8_t team)
{
    for (TalkFlight const& flight : TALK_FLIGHTS)
        if (flight.classId == classId && flight.team == team)
            return flight;
    return std::nullopt;
}

// The teleports the bot can cast: those it knows whose reagents (a mage's rune) are in its bags; has(spell) says so
template <class Has>
std::vector<Teleport> WithReagents(std::vector<Teleport> teleports, Has const& has)
{
    std::erase_if(teleports, [&](Teleport const& teleport) { return !has(teleport.spell); });
    return teleports;
}

// A walk off the graph (start to goal, to or from an end's nearest nodes, bind point to goal) is proposed by distance
// alone and priced as a run over it: the search has no navmesh. The bot's map thread probes such a walk on the navmesh
// when it starts it (TravelWalk::ProbePiece, WT56); a refused one fails its leg at once, and the replan leaves it out
inline float WalkSeconds(Point const& a, Point const& b, float runSpeed) { return Distance(a, b) / runSpeed; }

// What the search knows of the bot: plain data, filled on the bot's map thread (WT7b's FillSnapshot)
struct Snapshot
{
    std::uint32_t requestId{0};
    std::uint32_t takenMs{0};  // getMSTime() when filled: a result is applied only while young
    Point position;
    std::uint8_t team{0};  // TeamId: 0 Alliance, 1 Horde
    std::uint8_t level{1};
    bool raidGroup{false};   // in a raid group: the core lets it through a raid's entrance
    std::uint32_t money{0};  // copper
    // PlayerTaxi's mask: taxi node n is bit (n - 1) % 32 of word (n - 1) / 32
    std::array<std::uint32_t, TAXI_MASK_SIZE> knownTaxi{};
    bool hasHearthstone{false};            // no hearthstone item, no hearth edge
    Point hearth;                          // the bind point
    std::uint32_t hearthCooldownMs{0};     // 0 = ready
    std::vector<Teleport> teleports;       // the class teleports the bot knows (CLASS_TELEPORTS): an edge each
    std::optional<TalkFlight> talkFlight;  // the flight a creature's talk offers the bot (TALK_FLIGHTS)
    float runSpeed{7.0f};                  // yd/s, the mount's speed folded in when mounted
    float swimSpeed{4.72f};
    // The yards the bot may swim under water in one full breath (BotMotion::DiveYardsOf): it fills up before a dive
    float diveYards{ANY_DIVE};
    bool mounted{false};
    std::uint32_t thrift{50};    // 0-100: how much a coin weighs against time
    bool allowTransport{false};  // ships, zeppelins and elevators (WT19)
    bool ghost{false};  // a dead bot's trip (AsGhost): of the transports only a lift or the tram, no portal object
    // Own flying (WU10): may the bot fly on Outland, on Northrend now (riding, a flying mount, Cold Weather Flying, no
    // battle in Wintergrasp), its speed in the air (0: no flying) and its style (FlightRules::BotFlightStyle)
    bool flyOutland{false};
    bool flyNorthrend{false};
    float flySpeed{0.0f};  // yd/s
    FlightRules::FlightStyle flightStyle;
    // The bot may mount a flyer and lift off where it stands: outdoors, not in water, in a flying area by the bot's
    // real area (WMO areas count: Dalaran's no-fly areas lie over flyable terrain, which the flight map holds open).
    // When not, no fly edge or air link starts at the bot's own spot
    bool takeoffHere{true};

    bool MayFlyOn(std::uint32_t mapId) const
    {
        return flySpeed > 0.0f &&
               ((mapId == FLY_MAP_OUTLAND && flyOutland) || (mapId == FLY_MAP_NORTHREND && flyNorthrend));
    }

    // A ghost's trip (pathing-instances PI8): walks, lifts and area triggers only. A dead bot uses no object, casts no
    // spell and takes no taxi or mount, and a ship's schedule is not worth its wait. It needs no breath
    void AsGhost()
    {
        ghost = true;
        diveYards = ANY_DIVE;
        allowTransport = true;
        hasHearthstone = false;
        teleports.clear();
        NoTaxi();
        flyOutland = flyNorthrend = false;
    }

    // The bot takes no taxi: it knows no flight master, and no creature's talk starts a flight for it
    void NoTaxi()
    {
        knownTaxi.fill(0);
        talkFlight.reset();
    }

    bool KnowsTaxiNode(std::uint32_t node) const
    {
        if (!node || node > TAXI_MASK_SIZE * 32)
            return false;
        return (knownTaxi[(node - 1) / 32] >> ((node - 1) % 32)) & 1u;
    }

    void LearnTaxiNode(std::uint32_t node)
    {
        if (node && node <= TAXI_MASK_SIZE * 32)
            knownTaxi[(node - 1) / 32] |= 1u << ((node - 1) % 32);
    }
};

// An end's nodes as the mesh tells them (pathing PA115b; PA.23 item 4: a route's end node is picked by walked
// distance): of the end's scanned nodes (EndCandidates) those one corner search over the bots' floor reaches first
// (outward from the start; at the goal those that lead to it), the nearest first, each with the yards walked on the
// map. Filled on the bot's map thread before the request is submitted (NewRpgRouteRequest.cpp, EndsByWalk); plain
// data, read by the search on any thread. Not known: the mesh said nothing of this end (no mesh tables, an end off the
// floor, another map's instance) and the search scans by straight distance (NodeEnds::Pick). Known and empty: no
// scanned node can be walked to
struct EndNode
{
    std::uint32_t node{0};  // the graph's index
    float yards{0.0f};
};

struct EndChoice
{
    bool known{false};
    std::vector<EndNode> nodes;
};

// The direct walk's word from the mesh (pathing PA.26 item 2; the user, 2026-12-07): known where one corner search from
// the start, bounded at GoTo::ApproachBound of the straight line, was asked on the bot's map thread
// (NewRpgRouteRequest.cpp, DirectWalkOf); yards: its walked yards where it reached the goal, none: no direct walk, the
// graph decides (a lift, a cliff's way round, priced straight, would look as short as the line). Not known (a planner's
// or a tool's estimate): the straight line prices it
struct DirectChoice
{
    bool known{false};
    std::optional<float> yards;
};

struct Request
{
    Request() = default;
    Request(Snapshot const& bot, Point const& to) : snapshot(bot), goal(to) {}

    Snapshot snapshot;
    Point goal;
    EndChoice startEnd;   // the bot's nodes by walked yards
    EndChoice goalEnd;    // the goal's
    DirectChoice direct;  // the direct walk's
    // Creatures that shut a way lately (BlockedWay): no walk passes within one
    std::vector<BlockedWay::Spot> blocked;
    // What the route does not use: the live entries of the bot's record of failed attempts (FailedAttempts::
    // LiveEntries, a plain copy taken on the map thread: CONTRACT C3; TravelLegs::NextRequest) and the search's own
    // closures (RefuseLink, RefuseFlying). The search reads them once (Refusals)
    std::vector<FailedAttempts::Entry> refused;
    // A test's freeride (TestConstraints::RidesFree): every transport link costs no time, the crossing's wait-point
    // links with its ride, so a crossing is the cheapest way between its two ends, also where the direct walk is
    // shorter (WT70g: a lift's wait point stands up to 85 yd from its stop). Its leg keeps the links' own seconds
    bool freeRides{false};
    // A test's straight (TestConstraints::WalksStraight): the direct walk the mesh found is the route, at any distance;
    // neither the graph's nodes nor own flying lead from the start
    bool straight{false};
    // Where the notes of blocked ways leave no route, the route without them (SearchPastNotes)
    bool pastNotes{false};
};

// The search's own closures of a request: a failed air link and flying after FLY_TRIES failed flights (Search),
// flying without flight maps (RouteService). Entries of the request, not of the record
inline void RefuseLink(Request& request, std::uint32_t from, std::uint32_t to)
{
    FailedAttempts::Entry entry;
    entry.key.kind = FailedAttempts::Kind::Link;
    entry.key.fromNode = from;
    entry.key.toNode = to;
    request.refused.push_back(entry);
}

// A walk off the graph refused from one point to the other (a record's walk entry: the selftests give it so)
inline void RefuseWalk(Request& request, Point const& from, Point const& to)
{
    FailedAttempts::Entry entry;
    entry.key.kind = FailedAttempts::Kind::Walk;
    entry.key.from = {from.mapId, from.x, from.y, from.z};
    entry.key.to = {to.mapId, to.x, to.y, to.z};
    request.refused.push_back(entry);
}

inline void RefuseWay(Request& request, FailedAttempts::Way way)
{
    FailedAttempts::Entry entry;
    entry.key.kind = FailedAttempts::Kind::Way;
    entry.key.way = way;
    request.refused.push_back(entry);
}

inline void RefuseFlying(Request& request) { RefuseWay(request, FailedAttempts::Way::Flying); }

inline Point RefusedPoint(WorldTravel::SightPoint const& at) { return {at.MapId, at.X, at.Y, at.Z}; }

// A request's refused entries as the search reads them, built once per search (GraphSearch)
struct Refusals
{
    struct Link
    {
        std::uint32_t from{0};
        std::uint32_t to{0};
        std::optional<std::uint32_t> opensMs;  // when the record's entry ends; none: the search's own closure
    };
    std::vector<Link> links;  // graph links, either way
    // Walks off the graph: no walk with both ends within SAME_WALK_YARDS of a pair's, in its direction
    std::vector<std::pair<Point, Point>> walks;
    // Spots where the bot could not take off (cause takeoff): no fly edge and no air link starts within
    // FLY_OWN_SPOT_YARDS of one. The snapshot closes only the spot the bot stands on now: without these the replan
    // after the next refusal took off at the spot before again (lab10: a cave's two nodes in turn, WT61b)
    std::vector<Point> takeoffs;
    // Other places (a goal without a route, a local piece's place, an inn that did not bind): no start or goal node
    // within PLACE_YARDS. A spot the bot stood at off the mesh is GoTo's (no trip starts there)
    std::vector<Point> places;
    std::vector<BlockedWay::Spot> blocked;  // Request::blocked

    // The noted creature that shuts the straight walk, null: none
    BlockedWay::Spot const* Shuts(Point const& from, Point const& to) const
    {
        for (BlockedWay::Spot const& spot : blocked)
            if (from.mapId == to.mapId &&
                BlockedWay::Passes(spot, from.mapId, from.x, from.y, from.z, to.x, to.y, to.z))
                return &spot;
        return nullptr;
    }
    // A graph walk link along its stored points
    BlockedWay::Spot const* ShutsLink(TravelGraph const& graph, TravelGraphLink const& link) const
    {
        if (blocked.empty() || link.type != TravelLinkType::Walk)
            return nullptr;
        auto const path = graph.PathOf(link);
        if (path.size() < 2)
        {
            TravelGraphNode const& a = graph.GetNode(link.from);
            TravelGraphNode const& b = graph.GetNode(link.to);
            return Shuts({a.mapId, a.x, a.y, a.z}, {b.mapId, b.x, b.y, b.z});
        }
        for (std::size_t i = 1; i < path.size(); ++i)
            if (BlockedWay::Spot const* const spot =
                    Shuts({path[i - 1].mapId, path[i - 1].x, path[i - 1].y, path[i - 1].z},
                          {path[i].mapId, path[i].x, path[i].y, path[i].z}))
                return spot;
        return nullptr;
    }
    bool flying{false};      // a fly leg failed: no fly edges and no air links
    bool hearth{false};      // a hearth leg failed: no hearthstone edge
    bool teleport{false};    // a class teleport leg failed: no class teleport edge
    bool talkFlight{false};  // a flight leg started by a creature's talk failed: no such edge

    Link const* RefusedLink(std::uint32_t from, std::uint32_t to) const
    {
        for (Link const& link : links)
            if ((link.from == from && link.to == to) || (link.from == to && link.to == from))
                return &link;
        return nullptr;
    }
    bool AvoidsEdge(std::uint32_t from, std::uint32_t to) const { return RefusedLink(from, to) != nullptr; }
    bool AvoidsWalk(Point const& from, Point const& to) const
    {
        for (auto const& [a, b] : walks)
            if (a.mapId == from.mapId && Distance(a, from) <= SAME_WALK_YARDS && Distance(b, to) <= SAME_WALK_YARDS)
                return true;
        return Shuts(from, to) != nullptr;
    }
    bool NoTakeoffAt(Point const& point) const
    {
        for (Point const& spot : takeoffs)
            if (spot.mapId == point.mapId && Distance(spot, point) <= FLY_OWN_SPOT_YARDS)
                return true;
        return false;
    }
    bool NearPlace(Point const& point) const
    {
        for (Point const& place : places)
            if (place.mapId == point.mapId && Distance(place, point) <= FailedAttempts::PLACE_YARDS)
                return true;
        return false;
    }
};

inline Refusals RefusalsOf(Request const& request)
{
    Refusals refusals;
    refusals.blocked = request.blocked;
    for (FailedAttempts::Entry const& entry : request.refused)
    {
        FailedAttempts::Key const& key = entry.key;
        switch (key.kind)
        {
            case FailedAttempts::Kind::Link:
                refusals.links.push_back(
                    {key.fromNode, key.toNode,
                     entry.cause.empty() ? std::nullopt : std::optional(entry.lastMs + entry.liveMs)});
                break;
            case FailedAttempts::Kind::Walk:
                refusals.walks.emplace_back(RefusedPoint(key.from), RefusedPoint(key.to));
                break;
            case FailedAttempts::Kind::Place:
                if (entry.cause == "takeoff")
                    refusals.takeoffs.push_back(RefusedPoint(key.from));
                else if (!key.spot)
                    refusals.places.push_back(RefusedPoint(key.from));
                break;
            case FailedAttempts::Kind::Start:
                // No route starts at the bot's spot (no_start): the start search's own answer, nothing to refuse
                break;
            case FailedAttempts::Kind::Area:
                // World PvP WP68: a pick's matter; a route may cross the ground, and the way out of it begins there
                break;
            case FailedAttempts::Kind::Way:
                switch (key.way)
                {
                    case FailedAttempts::Way::Flying:
                        refusals.flying = true;
                        break;
                    case FailedAttempts::Way::Hearthstone:
                        refusals.hearth = true;
                        break;
                    case FailedAttempts::Way::ClassTeleport:
                        refusals.teleport = true;
                        break;
                    case FailedAttempts::Way::TalkFlight:
                        refusals.talkFlight = true;
                        break;
                }
                break;
        }
    }
    return refusals;
}

// Tuning values (WorldTravelConfig) and the selftest's switch
struct Params
{
    float stuckPenalty{5.0f};  // Playerbots.WorldTravel.StuckPenalty
    float flightSpeed{TravelGraph::FLIGHT_SPEED};
    bool heuristic{true};           // false: plain Dijkstra over the same costs (the selftest's reference)
    float waterPrice{WATER_PRICE};  // 0: a swim counts its seconds alone (TripSearch's first search, the selftests)
    // The published height maps (FlightMap.h's Planner::FlightMaps()); null: no fly legs
    std::shared_ptr<FlightRules::FlightMapSet const> flightMaps;
};

// What a search had to work with (pathing PA56; PA30's section 4), filled by every search at its ends and read where
// the answer is no route (its `route none` decision row and debug line, NewRpgRouteRequest.cpp): which side decided
// it, the start's, the goal's (no node left at an end) or the bot's record of failed attempts (refusals the search
// read)
struct SearchCounts
{
    std::uint32_t startNodes{0};    // the start's nodes left (the JOIN_SCAN nearest less avoided ones, NodeEnds::Pick)
    std::uint32_t goalNodes{0};     // the goal's
    std::uint32_t refusedWalks{0};  // the record's entries the search read, by kind (Refusals)
    std::uint32_t refusedPlaces{0};
    std::uint32_t refusedLinks{0};
    std::uint32_t refusedTakeoffs{0};
    bool flyingRefused{false};  // the record's ways
    bool hearthRefused{false};
    bool teleportRefused{false};
    bool talkFlightRefused{false};
    bool noTakeoffHere{false};  // the bot may fly on the goal's map but not take off where it stands
};

inline SearchCounts CountsOf(Refusals const& refusals, std::size_t startNodes, std::size_t goalNodes,
                             bool noTakeoffHere)
{
    SearchCounts counts;
    counts.startNodes = static_cast<std::uint32_t>(startNodes);
    counts.goalNodes = static_cast<std::uint32_t>(goalNodes);
    counts.refusedWalks = static_cast<std::uint32_t>(refusals.walks.size());
    counts.refusedPlaces = static_cast<std::uint32_t>(refusals.places.size());
    counts.refusedLinks = static_cast<std::uint32_t>(refusals.links.size());
    counts.refusedTakeoffs = static_cast<std::uint32_t>(refusals.takeoffs.size());
    counts.flyingRefused = refusals.flying;
    counts.hearthRefused = refusals.hearth;
    counts.teleportRefused = refusals.teleport;
    counts.talkFlightRefused = refusals.talkFlight;
    counts.noTakeoffHere = noTakeoffHere;
    return counts;
}

// The refusals in one count (the row's `refused`): the record's entries of every kind, a refused way and the bot's
// own spot without a takeoff one each. 0: nothing the bot refused shaped the search
inline std::uint32_t RefusedCount(SearchCounts const& counts)
{
    return counts.refusedWalks + counts.refusedPlaces + counts.refusedLinks + counts.refusedTakeoffs +
           (counts.flyingRefused ? 1 : 0) + (counts.hearthRefused ? 1 : 0) + (counts.teleportRefused ? 1 : 0) +
           (counts.talkFlightRefused ? 1 : 0) + (counts.noTakeoffHere ? 1 : 0);
}

struct Result
{
    bool ok{false};
    Failure failure{Failure::None};
    // Consecutive walk links merge into one leg, consecutive flights into one, a crossing with its wait points' links
    // into one transport leg; a fly edge or an air link is a fly leg of its own
    std::vector<Leg> legs;
    float totalSeconds{0.0f};
    SearchCounts counts;  // the last search's ends and refusals (PA56)
    std::uint32_t expandedNodes{0};
    // The getMSTime() at which the first of the refused links the searches met opens again; none: they met none
    std::optional<std::uint32_t> linkOpensMs;
    std::uint32_t flightSearches{0};  // the fly legs' FlightRules::Search calls and their time (Search)
    float flightMicros{0.0f};
    float roundabout{0.0f};      // SearchWithoutRoundabout: the dropped stone way's seconds; 0 = Search's own answer
    std::uint32_t pastNotes{0};  // SearchPastNotes: the notes left out for this route; 0: it keeps clear of all
};

// The earlier of two times of getMSTime(), wrap-safe; none counts for nothing
constexpr std::optional<std::uint32_t> Earlier(std::optional<std::uint32_t> const& a,
                                               std::optional<std::uint32_t> const& b)
{
    if (!a || !b)
        return a ? a : b;
    return static_cast<std::int32_t>(*a - *b) <= 0 ? a : b;
}

// Planner-8 PQ14: a search without a route that ended within this many nodes, all its tries together, never left the
// bot's surroundings; one whose goal is the trouble visits thousands
constexpr std::uint32_t SHUT_IN_NODES = 20;

// Planner-8 PQ14 (PQ.10): no way leads out of where the bot stands, because the record refuses links there: the spot's
// failure (FailedAttempts::NoteShutIn), not the goal's. The stone home is an edge of the same search
inline bool ShutIn(Result const& route, std::uint32_t nodes = SHUT_IN_NODES)
{
    return !route.ok && route.failure == Failure::NoRoute && route.expandedNodes <= nodes && route.linkOpensMs;
}

// The search without a goal (CostsFrom): its bound and what it found
struct NodeCosts
{
    float boundSeconds{UNREACHED};   // in: the search ends there, no node beyond it is priced
    Failure failure{Failure::None};  // GraphNotReady or NoStartNode, else None
    // Logic cost LG18, in: the nodes the caller reads; the search ends once each is settled, unless the start's retry
    // still reads the labels. Empty: every node. Not kept after the search (CostsFrom)
    std::span<std::uint32_t const> wanted;
    // By node index: the bot's seconds to the node as the search counts them (a test's free rides at no time);
    // UNREACHED without a way and beyond the bound; NOT_SEARCHED where the search ended at its wanted nodes first
    std::vector<float> seconds;
    SearchCounts counts;
    std::uint32_t expandedNodes{0};
    bool retried{false};  // the start's node led to no other: priced once more from the END_NODES nearest
    bool cut{false};      // logic cost LG18: ended at the wanted nodes; the nodes not settled read NOT_SEARCHED
};

// Logic cost LG18: the seconds are a price or UNREACHED, not a node the search ended before (NOT_SEARCHED)
inline bool Searched(float seconds) { return seconds >= 0.0f; }

// Copper the route's flights cost together: the search keeps it within the snapshot's money
inline std::uint32_t RouteFare(Result const& route)
{
    std::uint32_t total = 0;
    for (Leg const& leg : route.legs)
        total += leg.fareCopper;
    return total;
}

inline char const* LegTypeWord(LegType type)
{
    switch (type)
    {
        case LegType::Walk:
            return "walk";
        case LegType::Portal:
            return "portal";
        case LegType::Flight:
            return "flight";
        case LegType::Transport:
            return "transport";
        case LegType::Hearth:
            return "hearth";
        case LegType::Fly:
            return "fly";
        case LegType::StaticPortal:
            return "static_portal";
        case LegType::Teleport:
            return "teleport";
    }
    return "?";
}

inline char const* FailureWord(Failure failure)
{
    switch (failure)
    {
        case Failure::None:
            return "none";
        case Failure::GraphNotReady:
            return "graph not ready";
        case Failure::NoStartNode:
            return "no travel node on the start map";
        case Failure::NoGoalNode:
            return "no travel node on the goal map";
        case Failure::NoRoute:
            return "no route";
    }
    return "?";
}

inline std::uint64_t EdgeKey(std::uint32_t fromNode, std::uint32_t toNode)
{
    return (static_cast<std::uint64_t>(fromNode) << 32) | toNode;
}

// The edges flagged by Stuck events within the avoid window (node indices, EdgeKey) and how often; immutable once
// published by StuckBook
struct StuckEdges
{
    std::unordered_map<std::uint64_t, std::uint16_t> flags;
};

// Seconds a fare weighs: the share of the purse it takes, times an hour at thrift 100. Negative: unaffordable
inline float FareSeconds(std::uint32_t fare, std::uint32_t money, std::uint32_t thrift)
{
    if (!fare)
        return 0.0f;
    if (fare > money)
        return -1.0f;
    return static_cast<float>(fare) / static_cast<float>(money) * FULL_PURSE_SECONDS *
           static_cast<float>(std::min<std::uint32_t>(thrift, 100)) / 100.0f;
}

// Walk or fly (the time value): a flight is worth it when it saves more seconds than its fare weighs. The search weighs
// every flight link by the same FareSeconds, so this rule and the route's own choice agree (route-rules-selftest b)
inline bool FlightWorthIt(float walkSeconds, float flightSeconds, std::uint32_t fare, std::uint32_t money,
                          std::uint32_t thrift)
{
    float const weight = FareSeconds(fare, money, thrift);
    return weight >= 0.0f && walkSeconds - flightSeconds > weight;
}

// The swum part of a walk link's yards
inline float SwumYards(TravelGraphLink const& link) { return std::clamp(link.swim, 0.0f, link.distance); }

// The seconds a walk link's yards take, its swum yards at the swim speed
inline float WalkSeconds(TravelGraphLink const& link, float runSpeed, float swimSpeed)
{
    float const swim = SwumYards(link);
    return (link.distance - swim) / runSpeed + swim / swimSpeed;
}

// The seconds of one graph link for this bot, before stuck flags; negative when the bot cannot use it. fare gets the
// copper a flight costs; a fare above the whole purse is refused here, Search also counts the fares paid before it.
// What the route's choice counts less is RoadDiscount's, what it counts more WaterSurcharge's
inline float LinkSeconds(TravelGraph const& graph, TravelGraphLink const& link, Snapshot const& bot,
                         Params const& params, float runSpeed, float swimSpeed, std::uint32_t& fare)
{
    fare = 0;
    switch (link.type)
    {
        case TravelLinkType::Walk:
            if (link.dive > bot.diveYards)
                return -1.0f;
            // Nothing attacks a ghost: deadly ground costs it nothing (pathing-instances PI9)
            if (bot.ghost)
                return WalkSeconds(link, runSpeed, swimSpeed);
            return WalkSeconds(link, runSpeed, swimSpeed) +
                   DangerRules::LinkTerm(graph.LinkCount(), graph.IndexOfLink(link), bot.team, bot.level);
        case TravelLinkType::Portal:
        case TravelLinkType::StaticPortal:
        {
            if (bot.ghost && link.type == TravelLinkType::StaticPortal)
                return -1.0f;
            // The link's gate (PA38c, G148): the core refuses a bot of another side or below the level, and a raid's
            // entrance to a bot in no raid group (PvE development WPE34)
            std::uint8_t const team = bot.team == 0 ? TravelGraph::TAXI_ALLIANCE : TravelGraph::TAXI_HORDE;
            if (!(link.useTeams & team) || bot.level < link.useLevel || (link.useRaid && !bot.raidGroup))
                return -1.0f;
            return link.extraCost;
        }
        case TravelLinkType::Transport:
            if (!bot.allowTransport)
                return -1.0f;
            if (TravelGraph::IsWaitPointLink(link))
                return link.distance / runSpeed;
            // A ship or zeppelin has a period from the core, a lift and the tram their stored seconds alone
            if (bot.ghost && link.periodMs)
                return -1.0f;
            return link.extraCost >= 1.0f ? link.extraCost : link.VesselSeconds();
        case TravelLinkType::Flight:
        {
            TravelTaxiPath const* path = graph.TaxiPathOf(link);
            std::uint8_t const team = bot.team == 0 ? TravelGraph::TAXI_ALLIANCE : TravelGraph::TAXI_HORDE;
            if (!path || !(path->teams & team) || !bot.KnowsTaxiNode(path->to))
                return -1.0f;
            float const fareSeconds = FareSeconds(path->price, bot.money, bot.thrift);
            if (fareSeconds < 0.0f)
                return -1.0f;
            fare = path->price;
            return link.pathLength / params.flightSpeed + FLIGHT_BOARDING_SECONDS + fareSeconds;
        }
        case TravelLinkType::Air:
            // The straight yards are the flight's lower bound; Search prices the flight it plans
            if (!bot.MayFlyOn(graph.GetNode(link.from).mapId))
                return -1.0f;
            return link.distance / bot.flySpeed + FLY_OVERHEAD_SECONDS;
    }
    return -1.0f;
}

// The seconds the route's choice takes off a link's LinkSeconds: a walk between two road nodes counts ROAD_PRICE of
// its dry walk, its swum yards and its danger term in full; every other link (a road node's link to another kind
// too) 0
inline float RoadDiscount(TravelGraph const& graph, TravelGraphLink const& link, float runSpeed)
{
    if (link.type != TravelLinkType::Walk || graph.GetNode(link.from).kind != TravelNodeKind::Road ||
        graph.GetNode(link.to).kind != TravelNodeKind::Road)
        return 0.0f;
    return (1.0f - ROAD_PRICE) * (link.distance - SwumYards(link)) / runSpeed;
}

// The seconds the route's choice adds to a link's LinkSeconds: its swum yards count as waterPrice times as many run,
// never less than their swim takes
inline float WaterSurcharge(TravelGraphLink const& link, float runSpeed, float swimSpeed, float waterPrice)
{
    if (link.type != TravelLinkType::Walk)
        return 0.0f;
    return SwumYards(link) * std::max(waterPrice / runSpeed - 1.0f / swimSpeed, 0.0f);
}

// A fly leg may start or end at the point: an open cell, and no more than FLY_PLATFORM_YARDS above the cell's ground
// (WU11b). The flight map knows the terrain's area per cell, blind to a WMO no-fly area over flyable ground: Dalaran
// floats some 450 yd above Crystalsong Forest's open cells, and a fly leg from its nodes failed its takeoff node by
// node
inline bool FlyEnd(FlightRules::HeightMap const& map, Point const& point)
{
    if (!map.IsOpen(point.x, point.y))
        return false;
    return point.z - static_cast<float>(map.Ground(map.CellX(point.x), map.CellY(point.y))) <= FLY_PLATFORM_YARDS;
}

// The nearest takeoff spot (HeightMap::takeoffs, Krasus' Landing) within FLY_TAKEOFF_WALK_YARDS of a point on a
// platform (an open cell, no FlyEnd); none for a point off the platforms or with no spot near
inline std::optional<Point> PlatformSpot(FlightRules::HeightMap const& map, Point const& point)
{
    if (!map.IsOpen(point.x, point.y) || FlyEnd(map, point))
        return std::nullopt;
    std::optional<Point> nearest;
    float nearestYards = FLY_TAKEOFF_WALK_YARDS;
    for (FlightRules::TakeoffSpot const& spot : map.takeoffs)
    {
        Point const at{point.mapId, spot.x, spot.y, spot.z};
        float const yards = Distance(point, at);
        if (yards <= nearestYards)
        {
            nearest = at;
            nearestYards = yards;
        }
    }
    return nearest;
}

// Fly edges closed after their flight failed (Search): no takeoff and no landing at these points
struct FlyClosures
{
    std::vector<Point> takeoffs;
    std::vector<Point> landings;
};

// A stop with a wait point is no end node: the bot walks to its wait point; nor is a node at a refused place
inline bool AvoidedEnd(TravelGraph const& graph, Refusals const& refusals, std::uint32_t node)
{
    TravelGraphNode const& at = graph.GetNode(node);
    return at.waitStop || refusals.NearPlace({at.mapId, at.x, at.y, at.z});
}

// An end's scanned nodes: its JOIN_SCAN nearest by straight distance left (AvoidedEnd), nearest first, and for each
// whether the bot's record refuses the walk between it and the end
inline std::vector<std::uint32_t> ScannedEnds(TravelGraph const& graph, Refusals const& refusals, Point const& end,
                                              bool isStart, std::vector<bool>& refused)
{
    std::vector<std::uint32_t> scan = graph.NearestNodes(end.mapId, end.x, end.y, end.z, JOIN_SCAN);
    std::erase_if(scan, [&](std::uint32_t node) { return AvoidedEnd(graph, refusals, node); });
    refused.assign(scan.size(), false);
    for (std::size_t i = 0; i < scan.size(); ++i)
    {
        TravelGraphNode const& at = graph.GetNode(scan[i]);
        Point const node{at.mapId, at.x, at.y, at.z};
        refused[i] = refusals.AvoidsWalk(isStart ? end : node, isStart ? node : end);
    }
    return scan;
}

// The nodes the search run outward from an end is asked for (EndChoice): its scanned nodes whose walk the bot's record
// does not refuse, nearest first by straight distance. Empty: nothing to ask, the search offers the nearest as before
inline std::vector<std::uint32_t> EndCandidates(TravelGraph const& graph, Request const& request, bool isStart)
{
    Refusals const refusals = RefusalsOf(request);
    std::vector<bool> refused;
    std::vector<std::uint32_t> const scan =
        ScannedEnds(graph, refusals, isStart ? request.snapshot.position : request.goal, isStart, refused);
    std::vector<std::uint32_t> left;
    for (std::size_t i = 0; i < scan.size(); ++i)
        if (!refused[i])
            left.push_back(scan[i]);
    return left;
}

// How an end joins the graph: at its node alone at no cost, else by priced walks (route-rules selftest z's mutants each
// break one of these)
struct NodeEnds
{
    // Where the request holds the mesh's word of an end's nodes (EndChoice) they are the end's nodes (route-rules
    // selftest j's mutants break these three)
    static bool TakesChoice() { return true; }
    // A choice that told no node: the start's has none (no start node); a goal's floor joined to none of its scanned
    // nodes (pathing PA129: a place off the bots' floor, as a vendor's spawn behind its counter) keeps the straight
    // scan, and the trip's goal walk ends in the region round the goal (NewRpgRoute.cpp, WalkPieceTarget)
    static bool TakesEmptyChoice(bool isStart) { return isStart; }
    // A start whose floor the mesh joined to none of its scanned nodes joins nothing (pathing PA160: its spot's second
    // refusal gets the off-mesh recovery); a start the mesh said nothing of (no node on its map, aboard) does not
    static bool JoinsNone(EndChoice const& choice) { return choice.known && choice.nodes.empty(); }
    // A walk between an end and its node is priced by the yards the mesh told, never below the straight distance (the
    // search's estimate rests on it; walked yards are measured on the map, the straight distance in 3D)
    static float WalkYards(float straightYards, float walkedYards) { return std::max(straightYards, walkedYards); }
    // An end is at its node only when the walk between them is within the reach too: a node 5 yd under the end's
    // floor is no node the end stands at
    static bool WalkWithinReach(float walkedYards) { return walkedYards <= NODE_REACH_YARDS; }
    static bool AtNode(Point const& end, Point const& node, bool /*start*/)
    {
        return Distance(end, node) <= NODE_REACH_YARDS;
    }
    static float Seconds(bool atNode, float walkSeconds) { return atNode ? 0.0f : walkSeconds; }
    static bool Retries() { return true; }  // no route from an end's node: once more by the END_NODES nearest
    // The nodes an end walks to (pathing PA55, PA.14): of its scanned nodes (nearest first), the END_NODES nearest the
    // mesh joins to it as the bot's record tells (a walk the follower's probe refused is not joined); a node the end is
    // not joined to is offered only when there is none: then the END_NODES nearest, as before
    static std::vector<std::uint32_t> Pick(std::vector<std::uint32_t> const& scan, std::vector<bool> const& refused)
    {
        std::vector<std::uint32_t> joined;
        for (std::size_t i = 0; i < scan.size() && joined.size() < END_NODES; ++i)
            if (!refused[i])
                joined.push_back(scan[i]);
        if (!joined.empty())
            return joined;
        return {scan.begin(), scan.begin() + static_cast<std::ptrdiff_t>(std::min(scan.size(), END_NODES))};
    }
};

// A start asked in water whose floor joins none of its scanned nodes (a closed piece of pool floor has none) is asked
// once more from the surface above the bot (pathing PF19): the yards of the swim up, part of the way, which each node's
// walked yards then gain. None: not asked again
inline std::optional<float> SwimUpYards(bool isStart, bool noneReached, bool inWater, float z, float surfaceZ)
{
    if (!isStart || !noneReached || !inWater || surfaceZ <= z)
        return std::nullopt;
    return surfaceZ - z;
}

// Logic cost LG19: a search's working memory (GraphSearch), kept per thread (each planner pool worker, map thread and
// test thread has its own) and reused by the thread's next search. A vertex's entries count only where its stamp is
// the search's generation: a new search advances the generation and so begins with every vertex unlabelled in constant
// time, and touches only the vertices it labels. A search inside a search (the retries, the walk without paid flights)
// takes the next level's memory, so the outer one's labels stay as they were
namespace SearchMemory
{
enum class Step : std::uint8_t
{
    None,
    Link,
    Walk,
    Hearth,
    Fly,
    Teleport,
    TalkFlight
};

struct Via
{
    std::uint32_t vertex{NO_LINK};
    std::uint32_t link{NO_LINK};
    Step step{Step::None};
};

struct Open
{
    float f;
    float g;
    std::uint32_t vertex;
    bool operator>(Open const& other) const
    {
        return f != other.f ? f > other.f : vertex > other.vertex;  // ties by vertex: deterministic
    }
};

struct Space
{
    std::uint32_t generation{0};
    std::vector<std::uint32_t> stamp;  // the generation of the search that labelled the vertex
    std::vector<float> best;           // the route's choice: road walks at ROAD_PRICE, swims at the water's price
    std::vector<float> actual;         // the seconds of each best way, the two prices left out
    std::vector<Via> via;
    std::vector<std::uint32_t> spent;     // copper the best way to each vertex paid for flights
    std::vector<std::uint32_t> labelled;  // the vertices this search labelled, each once
    std::vector<Open> open;               // the heap (std::push_heap, std::pop_heap: priority_queue's own steps)
    std::vector<std::uint32_t> wanted;    // a node the search still waits for holds the generation (LG18)
    std::vector<std::uint32_t> settled;   // the nodes settled, kept only when the search has wanted nodes

    void Begin(std::uint32_t vertexCount)
    {
        if (++generation == 0)
        {
            std::fill(stamp.begin(), stamp.end(), 0u);
            std::fill(wanted.begin(), wanted.end(), 0u);
            generation = 1;
        }
        if (stamp.size() < vertexCount)
        {
            stamp.resize(vertexCount, 0u);
            wanted.resize(vertexCount, 0u);
            best.resize(vertexCount);
            actual.resize(vertexCount);
            via.resize(vertexCount);
            spent.resize(vertexCount);
        }
        labelled.clear();
        open.clear();
        settled.clear();
    }
    bool Labelled(std::uint32_t vertex) const { return stamp[vertex] == generation; }
    float Best(std::uint32_t vertex) const { return Labelled(vertex) ? best[vertex] : UNREACHED; }
    void Label(std::uint32_t vertex, float choice, float seconds, Via const& from, std::uint32_t copper)
    {
        if (!Labelled(vertex))
        {
            stamp[vertex] = generation;
            labelled.push_back(vertex);
        }
        best[vertex] = choice;
        actual[vertex] = seconds;
        via[vertex] = from;
        spent[vertex] = copper;
    }
};

// One Space per nesting level of the thread's searches; a level's Space stays at its address while deeper ones are
// added
struct Levels
{
    std::vector<std::unique_ptr<Space>> spaces;
    std::size_t depth{0};
};

inline Levels& ThreadLevels()
{
    thread_local Levels levels;
    return levels;
}

// The calling search's Space for as long as it runs
class Lease
{
public:
    Lease() : _levels(ThreadLevels())
    {
        if (_levels.depth == _levels.spaces.size())
            _levels.spaces.push_back(std::make_unique<Space>());
        _space = _levels.spaces[_levels.depth++].get();
    }
    ~Lease() { --_levels.depth; }
    Lease(Lease const&) = delete;
    Lease& operator=(Lease const&) = delete;
    Space& operator*() const { return *_space; }

private:
    Levels& _levels;
    Space* _space;
};
}  // namespace SearchMemory

// A step of a route that is no walk: the vertices it leaves and reaches and its link (NO_LINK: the hearthstone, a class
// teleport, a fly edge). An area trigger is walked through and is none
struct Ride
{
    std::uint32_t from{NO_LINK};
    std::uint32_t to{NO_LINK};
    std::uint32_t link{NO_LINK};
    bool operator==(Ride const&) const = default;
};

// What a found route took of the graph
struct WayTaken
{
    float swumYards{0.0f};
    std::vector<Ride> rides;
};

// A* over the graph plus virtual vertices: the bot's position (linked to its END_NODES nearest nodes, the bind point,
// the class teleports' landings and, when close, the goal), the goal (linked from its END_NODES nearest nodes), the
// bind point and each landing (linked to their END_NODES nearest nodes); an end at a node (NodeEnds) is linked to that
// node alone. Straight virtual walks cost distance / run speed. The heuristic is a
// lower bound: on the goal's map the straight distance at the fastest speed (less the goal's slack off its node), else
// (and capped by) the cheapest jump onto the goal's map (a portal, flight or transport link arriving there, plus the
// rest at the fastest speed). Reopening keeps the result optimal; the selftest compares it
// with Dijkstra (Params::heuristic false) on random pairs. The fare budget: every vertex carries the copper its best
// way paid for flights, and a flight link that would take that total above the purse is not relaxed, because the core
// charges a taxi chain's whole fare up front (Player::ActivateTaxiPathTo: money < totalcost fails) and every flight
// of a route draws on the same purse. The returned route's RouteFare is within the money; with one label per vertex a
// way that is slower but cheaper in copper can be missed when the purse is tight (then the route walks more).
// A bot that may fly has fly edges on the goal's map (the header's costs); their legs are not flown here (Search)
// With costs (CostsFrom) the search has no goal: request.goal is not read, there is no goal end, no fly edge and no
// estimate; it ends at the bound and fills the seconds per node instead of a route
// With rides (TripSearch) no other ride than those is taken; taken gets what the found route took
template <class Ends = NodeEnds>
Result GraphSearch(TravelGraph const& graph, Request const& request, StuckEdges const& stuck, Params const& params,
                   FlyClosures const& closed, bool nodeEnds = true, NodeCosts* costs = nullptr,
                   std::vector<Ride> const* rides = nullptr, WayTaken* taken = nullptr)
{
    Result result;
    if (!graph.IsReady())
    {
        result.failure = Failure::GraphNotReady;
        return result;
    }

    Snapshot const& bot = request.snapshot;
    Point const& start = bot.position;
    Point const& goal = request.goal;
    Refusals const refusals = RefusalsOf(request);
    // A stop with a wait point is no end node: the bot walks to its wait point; nor is a node at a refused place
    auto const avoided = [&](std::uint32_t node) { return AvoidedEnd(graph, refusals, node); };
    // An end's nodes: the mesh's word where the request holds it (EndChoice: nearest first by walked yards, and those
    // yards beside them); else its JOIN_SCAN nearest left, picked by the walks the bot's record refused
    // (NodeEnds::Pick)
    auto const endNodes = [&](Point const& end, bool isStart, std::vector<float>& yards)
    {
        EndChoice const& choice = isStart ? request.startEnd : request.goalEnd;
        std::vector<std::uint32_t> nodes;
        if (Ends::TakesChoice() && choice.known && (!choice.nodes.empty() || Ends::TakesEmptyChoice(isStart)))
        {
            for (EndNode const& at : choice.nodes)
                if (at.node < graph.NodeCount())
                {
                    nodes.push_back(at.node);
                    yards.push_back(at.yards);
                }
            return nodes;
        }
        std::vector<bool> refused;
        std::vector<std::uint32_t> const scan = ScannedEnds(graph, refusals, end, isStart, refused);
        nodes = Ends::Pick(scan, refused);
        return nodes;
    };
    std::vector<float> startYards;  // beside startNodes where the mesh told them, else empty
    std::vector<float> goalYards;
    std::vector<std::uint32_t> startNodes = endNodes(start, true, startYards);
    std::vector<std::uint32_t> goalNodes = costs ? std::vector<std::uint32_t>{} : endNodes(goal, false, goalYards);
    // Planner-9 PR4: a walk from the start that a noted creature shuts tells when it opens, as a refused link does
    auto const noteShut = [&](Point const& from, Point const& to)
    {
        if (BlockedWay::Spot const* const spot = refusals.Shuts(from, to))
            result.linkOpensMs = Earlier(result.linkOpensMs, BlockedWay::EndsMs(*spot));
    };
    // An end at its nearest node left, with the walk between them not refused, joins the graph there alone. The goal's
    // slack: how far the goal lies off its node, which the heuristic takes off so that it stays a lower bound
    float goalSlack = 0.0f;
    auto const atNode =
        [&](std::vector<std::uint32_t>& nodes, std::vector<float>& yards, Point const& end, bool isStart)
    {
        if (!nodeEnds || nodes.empty())
            return false;
        TravelGraphNode const& nearest = graph.GetNode(nodes.front());
        Point const node{nearest.mapId, nearest.x, nearest.y, nearest.z};
        if (!Ends::AtNode(end, node, isStart))
            return false;
        if (isStart)
            noteShut(end, node);
        if (refusals.AvoidsWalk(isStart ? end : node, isStart ? node : end))
            return false;
        if (!yards.empty() && !Ends::WalkWithinReach(yards.front()))
            return false;
        nodes.resize(1);
        yards.clear();  // at no cost
        if (!isStart)
            goalSlack = Distance(end, node);
        return true;
    };
    bool const startAtNode = atNode(startNodes, startYards, start, true);
    bool const goalAtNode = atNode(goalNodes, goalYards, goal, false);
    bool const straight = request.straight && request.direct.yards;
    bool const directAsked = !costs && (straight || !(startAtNode && goalAtNode)) && start.mapId == goal.mapId &&
                             (straight || Distance(start, goal) <= DIRECT_YARDS);
    if (directAsked)
        noteShut(start, goal);
    bool const direct =
        directAsked && !refusals.AvoidsWalk(start, goal) && (!request.direct.known || request.direct.yards);
    if (straight && direct)
        startNodes.clear();
    result.counts = CountsOf(
        refusals, startNodes.size(), goalNodes.size(),
        !costs && !refusals.flying && bot.MayFlyOn(goal.mapId) && (!bot.takeoffHere || refusals.NoTakeoffAt(start)));
    if (startNodes.empty() && !direct)
    {
        result.failure = Failure::NoStartNode;
        return result;
    }
    if (!costs && goalNodes.empty() && !direct)
    {
        result.failure = Failure::NoGoalNode;
        return result;
    }

    std::vector<std::uint32_t> bindNodes;
    if (bot.hasHearthstone)
        bindNodes = graph.NearestNodes(bot.hearth.mapId, bot.hearth.x, bot.hearth.y, bot.hearth.z, END_NODES);
    std::erase_if(bindNodes, [&graph](std::uint32_t node) { return graph.GetNode(node).waitStop; });
    bool const hearth = !refusals.hearth && bot.hasHearthstone && bot.hearthCooldownMs <= HEARTH_WAIT_CAP_MS &&
                        (!bindNodes.empty() || (!costs && bot.hearth.mapId == goal.mapId));
    // The class teleports with an edge and their landings' nodes, as the bind point's
    std::vector<Teleport> teleports;
    std::vector<std::vector<std::uint32_t>> landNodes;
    for (Teleport const& teleport : bot.teleports)
    {
        if (refusals.teleport || teleport.cooldownMs > HEARTH_WAIT_CAP_MS)
            continue;
        std::vector<std::uint32_t> nodes =
            graph.NearestNodes(teleport.to.mapId, teleport.to.x, teleport.to.y, teleport.to.z, END_NODES);
        std::erase_if(nodes, [&graph](std::uint32_t node) { return graph.GetNode(node).waitStop; });
        if (nodes.empty() && (costs || teleport.to.mapId != goal.mapId))
            continue;
        teleports.push_back(teleport);
        landNodes.push_back(std::move(nodes));
    }

    // The talk flight: the nodes that lead to its creature and those its end joins
    std::vector<std::uint32_t> talkNodes;
    std::vector<std::uint32_t> talkEndNodes;
    bool const talks = bot.talkFlight && !refusals.talkFlight;
    if (talks)
    {
        auto const nearest = [&](Point const& at)
        {
            std::vector<std::uint32_t> nodes = graph.NearestNodes(at.mapId, at.x, at.y, at.z, END_NODES);
            std::erase_if(nodes, [&graph](std::uint32_t node) { return graph.GetNode(node).waitStop; });
            return nodes;
        };
        talkNodes = nearest(bot.talkFlight->at);
        talkEndNodes = nearest(bot.talkFlight->to);
    }

    float const runSpeed = std::max(bot.runSpeed, 1.0f);
    float const swimSpeed = std::max(bot.swimSpeed, 1.0f);
    // Fly edges and air links fly at the bot's air speed, a road's walk counts as if run at speed / ROAD_PRICE: the
    // bound must not be slower. The water's price only adds to a link
    bool const mayFly = !refusals.flying && (bot.flyOutland || bot.flyNorthrend);
    float const fastest =
        std::max({runSpeed / ROAD_PRICE, swimSpeed, params.flightSpeed, mayFly ? bot.flySpeed : 0.0f});
    // Fly edges on the goal's map; without flight maps every point may take off and land (the offline harnesses and
    // the map threads' checks: priced, never flown). Without a goal no fly edges, and indoors reads the start's map's
    FlightRules::FlightMapSet const* maps = params.flightMaps.get();
    FlightRules::HeightMap const* flyMap = maps ? maps->Find(costs ? start.mapId : goal.mapId) : nullptr;
    bool const flying =
        !costs && !refusals.flying && !(straight && direct) && bot.MayFlyOn(goal.mapId) && (!maps || flyMap);
    FlightRules::FlightParams const hop = maps ? maps->params : FlightRules::FlightParams{};
    // No takeoff at the point: the bot's own spot when it may not take off there, or a spot refused for a takeoff
    auto const noTakeoffAt = [&](Point const& point)
    {
        return (!bot.takeoffHere && point.mapId == start.mapId && Distance(point, start) <= FLY_OWN_SPOT_YARDS) ||
               refusals.NoTakeoffAt(point);
    };

    std::uint32_t const nodeCount = static_cast<std::uint32_t>(graph.NodeCount());
    std::uint32_t const source = nodeCount;
    std::uint32_t const target = nodeCount + 1;
    std::uint32_t const bind = nodeCount + 2;
    std::uint32_t const firstLanding = nodeCount + 3;  // a class teleport's landing: firstLanding + its index
    std::uint32_t const talkFrom = firstLanding + static_cast<std::uint32_t>(teleports.size());
    std::uint32_t const talkTo = talkFrom + 1;
    std::uint32_t const vertexCount = talkFrom + (talks ? 2 : 0);
    auto const pointOf = [&](std::uint32_t vertex) -> Point
    {
        if (vertex == source)
            return start;
        if (vertex == target)
            return goal;
        if (vertex == bind)
            return bot.hearth;
        if (vertex >= talkFrom)
            return vertex == talkFrom ? bot.talkFlight->at : bot.talkFlight->to;
        if (vertex >= firstLanding)
            return teleports[vertex - firstLanding].to;
        TravelGraphNode const& node = graph.GetNode(vertex);
        return {node.mapId, node.x, node.y, node.z};
    };

    // The cheapest arrival by a jump onto the goal's map, a lower bound for any vertex off that map (the graph keeps
    // one arrival per node, so this reads a few dozen entries, not every link)
    float jump = UNREACHED;
    if (params.heuristic && !costs)
    {
        for (TravelGraphArrival const& arrival : graph.ArrivalsOnto(goal.mapId))
        {
            TravelGraphNode const& to = graph.GetNode(arrival.node);
            float const lowest =
                std::min(arrival.fixedSeconds, arrival.flightYards / params.flightSpeed + FLIGHT_BOARDING_SECONDS);
            jump = std::min(
                jump, lowest + std::max(Distance({to.mapId, to.x, to.y, to.z}, goal) - goalSlack, 0.0f) / fastest);
        }
    }
    auto const estimate = [&](std::uint32_t vertex) -> float
    {
        if (costs)  // no goal to estimate to
            return 0.0f;
        if (!params.heuristic || request.freeRides)  // a free ride may cross a map at no time: no lower bound but 0
            return 0.0f;
        Point const at = pointOf(vertex);
        if (at.mapId != goal.mapId)
            return jump;
        return std::min(jump, std::max(Distance(at, goal) - goalSlack, 0.0f) / fastest);
    };

    using Step = SearchMemory::Step;
    using Via = SearchMemory::Via;
    using Open = SearchMemory::Open;

    // Logic cost LG19: the labels (best, actual, via, spent) and the heap in the thread's working memory. A vertex
    // without a label of this search reads UNREACHED (Space::Best); a vertex popped or a label's `from` has one
    SearchMemory::Lease const lease;
    SearchMemory::Space& space = *lease;
    space.Begin(vertexCount);
    std::vector<Open>& open = space.open;
    auto const push = [&open](Open const& entry)
    {
        open.push_back(entry);
        std::push_heap(open.begin(), open.end(), std::greater<Open>{});
    };
    auto const isRide = [&graph](Step step, std::uint32_t link)
    {
        if (step != Step::Link)
            return step != Step::Walk;
        TravelLinkType const type = graph.GetLink(link).type;
        return type != TravelLinkType::Walk && type != TravelLinkType::Portal;
    };
    // discount: the seconds the choice takes off this step's (RoadDiscount less WaterSurcharge)
    auto const relax = [&](std::uint32_t from, std::uint32_t to, float seconds, std::uint32_t link, Step step,
                           std::uint32_t fare, float discount = 0.0f)
    {
        float const next = space.best[from] + seconds - discount;
        if (next >= space.Best(to))
            return;
        if (rides && isRide(step, link) &&
            std::find(rides->begin(), rides->end(), Ride{from, to, link}) == rides->end())
            return;
        float const rest = estimate(to);
        if (rest == UNREACHED)
            return;  // off the goal's map with no portal, flight or transport onto it: the goal is out of reach
        space.Label(to, next, space.actual[from] + seconds, Via{from, link, step}, space.spent[from] + fare);
        push({next + rest, next, to});
    };
    // An end at its node: the walk between them costs nothing (a short walk leg remains where no walk link follows)
    // Where the mesh told the walk's yards (EndChoice) they price it (NodeEnds::WalkYards)
    auto const walkTo = [&](std::uint32_t from, std::uint32_t to, bool endAtNode, float walkedYards = 0.0f)
    {
        Point const a = pointOf(from);
        Point const b = pointOf(to);
        if (from == source)
            noteShut(a, b);
        if (refusals.AvoidsWalk(a, b))
            return;
        float const yards = Ends::WalkYards(Distance(a, b), walkedYards);
        relax(from, to, Ends::Seconds(endAtNode, yards / runSpeed), NO_LINK, Step::Walk, 0);
    };

    // A fly edge's end at a vertex: where the bot takes off or lands (the vertex's point, or a platform's takeoff spot)
    // and the walk between it and the vertex
    struct FlyPoint
    {
        std::uint32_t vertex;
        Point at;
        float walkSeconds;
    };
    // A graph node the build marked as indoors (outdoor 0, WT72) is a cave or a building under open ground: the engine
    // refuses a takeoff there and no platform spot helps. NULL (-1) and 1 are as before; source, target and bind have
    // no node. Only with flight maps, as FlyEnd
    auto const indoors = [&](std::uint32_t vertex)
    { return flyMap && vertex < nodeCount && graph.GetNode(vertex).outdoor == 0; };
    auto const flyPointOf = [&](std::uint32_t vertex, bool takeoff) -> std::optional<FlyPoint>
    {
        if (indoors(vertex))
            return std::nullopt;
        Point const point = pointOf(vertex);
        FlyPoint end{vertex, point, 0.0f};
        if (flyMap && !FlyEnd(*flyMap, point))
        {
            std::optional<Point> const spot = PlatformSpot(*flyMap, point);
            if (!spot || refusals.AvoidsWalk(takeoff ? point : *spot, takeoff ? *spot : point))
                return std::nullopt;
            end.at = *spot;
            end.walkSeconds = WalkSeconds(point, *spot, runSpeed);
        }
        std::vector<Point> const& shut = takeoff ? closed.takeoffs : closed.landings;
        if (std::any_of(shut.begin(), shut.end(), [&end](Point const& at) { return Distance(at, end.at) < 0.5f; }))
            return std::nullopt;
        if (takeoff && noTakeoffAt(end.at))
            return std::nullopt;
        return end;
    };
    // The landings (FLY_EDGES_PER_NODE at most): the goal, and the nodes nearest it that are fly ends. A goal's own
    // node is no second landing where the goal itself is one
    std::vector<FlyPoint> landings;
    if (flying)
    {
        if (std::optional<FlyPoint> const there = flyPointOf(target, false))
            landings.push_back(*there);
        std::optional<std::uint32_t> const goalNode =
            goalAtNode && !landings.empty() ? std::optional<std::uint32_t>(goalNodes.front()) : std::nullopt;
        std::vector<std::uint32_t> const nearest =
            flyMap ? graph.NearestNodes(goal.mapId, goal.x, goal.y, goal.z, FLY_LANDING_SCAN) : goalNodes;
        for (std::uint32_t const node : nearest)
        {
            if (landings.size() >= FLY_EDGES_PER_NODE)
                break;
            if (node == goalNode || avoided(node) || (flyMap && !FlyEnd(*flyMap, pointOf(node))))
                continue;
            if (std::optional<FlyPoint> const landing = flyPointOf(node, false))
                landings.push_back(*landing);
        }
    }
    auto const landingOf = [&landings](std::uint32_t vertex)
    {
        return std::find_if(landings.begin(), landings.end(),
                            [vertex](FlyPoint const& landing) { return landing.vertex == vertex; });
    };
    auto const flyFrom = [&](std::uint32_t vertex)
    {
        if (landings.empty() || pointOf(vertex).mapId != goal.mapId)
            return;
        std::optional<FlyPoint> const takeoff = flyPointOf(vertex, true);
        if (!takeoff)
            return;
        for (FlyPoint const& landing : landings)
        {
            if (landing.vertex == vertex ||
                FlightRules::IsGroundHop(std::hypot(landing.at.x - takeoff->at.x, landing.at.y - takeoff->at.y), hop))
                continue;
            float const seconds = takeoff->walkSeconds + Distance(takeoff->at, landing.at) / bot.flySpeed +
                                  FLY_OVERHEAD_SECONDS + landing.walkSeconds;
            relax(vertex, landing.vertex, seconds, NO_LINK, Step::Fly, 0);
        }
    };

    // The start's side of the retry (below): the start's node led to no other node, by its links, by the hearthstone or
    // by a class teleport. Read from the labels and the bind point's walks, not from what the bound let the search open
    auto const led = [&]()
    {
        std::uint32_t const own = startNodes.front();
        bool ledOn = hearth && std::any_of(bindNodes.begin(), bindNodes.end(), [&](std::uint32_t node)
                                           { return node != own && !refusals.AvoidsWalk(bot.hearth, pointOf(node)); });
        for (std::size_t i = 0; i < teleports.size() && !ledOn; ++i)
            ledOn = std::any_of(landNodes[i].begin(), landNodes[i].end(), [&](std::uint32_t node)
                                { return node != own && !refusals.AvoidsWalk(teleports[i].to, pointOf(node)); });
        // A node with a label of this search is one whose best is not UNREACHED: labels only fall from it
        for (std::size_t i = 0; i < space.labelled.size() && !ledOn; ++i)
            ledOn = space.labelled[i] < nodeCount && space.labelled[i] != own;
        return ledOn;
    };
    // Logic cost LG18: the wanted nodes not settled yet. The search's steps up to its end are the whole search's
    // first steps, and no later step lowers a settled label (no step costs less than nothing: RoadDiscount takes at
    // most a fifth of a walk's seconds), so a settled node's seconds are the whole search's. It ends once the last is
    // settled, unless the retry would read labels the whole search sets later: a start that has led nowhere yet runs
    // on as before. The nodes it settled: their seconds; every other node reads NOT_SEARCHED
    std::vector<std::uint32_t>& wanted = space.wanted;  // logic cost LG19: a wanted node holds the generation
    std::uint32_t wantedLeft = 0;
    std::vector<std::uint32_t>& settled = space.settled;
    if (costs && !costs->wanted.empty())
        for (std::uint32_t const node : costs->wanted)
            if (node < nodeCount && wanted[node] != space.generation)
            {
                wanted[node] = space.generation;
                ++wantedLeft;
            }
    bool const ending = wantedLeft > 0;
    bool cut = false;

    space.Label(source, 0.0f, 0.0f, Via{}, 0);
    push({estimate(source), 0.0f, source});
    while (!open.empty())
    {
        std::pop_heap(open.begin(), open.end(), std::greater<Open>{});
        Open const top = open.back();
        open.pop_back();
        if (top.g > space.best[top.vertex])
            continue;  // a stale entry: the vertex was reached cheaper since
        if (costs && top.g > costs->boundSeconds)
            break;  // without a goal the end: the cheapest open vertex lies beyond the bound
        ++result.expandedNodes;
        std::uint32_t const vertex = top.vertex;
        if (vertex == target)
            break;
        if (ending && vertex < nodeCount)
        {
            settled.push_back(vertex);
            if (wanted[vertex] == space.generation)
            {
                wanted[vertex] = 0;
                if (--wantedLeft == 0 && (!(Ends::Retries() && startAtNode) || led()))
                {
                    cut = true;
                    break;
                }
            }
        }

        if (vertex == talkFrom)
        {
            relax(talkFrom, talkTo, bot.talkFlight->yards / params.flightSpeed + FLIGHT_BOARDING_SECONDS, NO_LINK,
                  Step::TalkFlight, 0);
            continue;
        }
        if (vertex == source || vertex == bind || vertex >= firstLanding)
        {
            std::vector<std::uint32_t> const& ends = vertex == source   ? startNodes
                                                     : vertex == bind   ? bindNodes
                                                     : vertex == talkTo ? talkEndNodes
                                                                        : landNodes[vertex - firstLanding];
            for (std::size_t i = 0; i < ends.size(); ++i)
                walkTo(vertex, ends[i], vertex == source && startAtNode,
                       vertex == source && i < startYards.size() ? startYards[i] : 0.0f);
            Point const at = pointOf(vertex);
            if (!costs && (vertex == source ? direct : at.mapId == goal.mapId && Distance(at, goal) <= DIRECT_YARDS))
                walkTo(vertex, target, false, vertex == source ? request.direct.yards.value_or(0.0f) : 0.0f);
            if (talks && !(straight && direct) && vertex != talkTo && at.mapId == bot.talkFlight->at.mapId &&
                Distance(at, bot.talkFlight->at) <= DIRECT_YARDS)
                walkTo(vertex, talkFrom, false);
            if (vertex == source && hearth)
                relax(source, bind,
                      HEARTH_CAST_SECONDS + HEARTH_WORTH_SECONDS + static_cast<float>(bot.hearthCooldownMs) / 1000.0f,
                      NO_LINK, Step::Hearth, 0);
            if (vertex == source)
                for (std::size_t i = 0; i < teleports.size(); ++i)
                    relax(source, firstLanding + static_cast<std::uint32_t>(i),
                          teleports[i].castSeconds + static_cast<float>(teleports[i].cooldownMs) / 1000.0f, NO_LINK,
                          Step::Teleport, 0);
            flyFrom(vertex);
            continue;
        }

        // A wait point's link is its ride's: taken at a stop only, into it to ride on and out of it after a ride. A
        // stop entered over it is left by a ride alone, no second wait-point link and no fly edge; a wait-point link
        // that joins no stop belongs to no ride. One label per vertex: a stop has one wait point (route-rules
        // selftest y), so the link left out at a stop the wait point labelled leads back to that wait point
        bool const stop = graph.GetNode(vertex).waitStop;
        bool const waitEntered = stop && space.via[vertex].link != NO_LINK &&
                                 TravelGraph::IsWaitPointLink(graph.GetLink(space.via[vertex].link));
        for (TravelGraphLink const& link : graph.LinksOf(vertex))
        {
            std::uint32_t fare = 0;
            float seconds = LinkSeconds(graph, link, bot, params, runSpeed, swimSpeed, fare);
            if (seconds < 0.0f || graph.OffWaitStop(link))
                continue;
            if (ThroughInstance(start.mapId, graph.GetNode(vertex).mapId, graph.GetNode(link.to).mapId))
                continue;
            float discount =
                RoadDiscount(graph, link, runSpeed) - WaterSurcharge(link, runSpeed, swimSpeed, params.waterPrice);
            if (TravelGraph::IsWaitPointLink(link) && (waitEntered || (!stop && !graph.GetNode(link.to).waitStop)))
                continue;
            if (request.freeRides && link.type == TravelLinkType::Transport)
                seconds = 0.0f;
            if (link.type == TravelLinkType::Air &&
                (refusals.flying || noTakeoffAt(pointOf(vertex)) || indoors(vertex) || indoors(link.to)))
                continue;
            if (Refusals::Link const* const refused = refusals.RefusedLink(link.from, link.to))
            {
                result.linkOpensMs = Earlier(result.linkOpensMs, refused->opensMs);
                continue;
            }
            if (BlockedWay::Spot const* const spot = refusals.ShutsLink(graph, link))
            {
                result.linkOpensMs = Earlier(result.linkOpensMs, BlockedWay::EndsMs(*spot));
                continue;
            }
            if (fare && static_cast<std::uint64_t>(space.spent[vertex]) + fare > bot.money)
                continue;  // the fares paid before this one leave too little for it
            if (!stuck.flags.empty())
            {
                auto const flagged = stuck.flags.find(EdgeKey(link.from, link.to));
                if (flagged != stuck.flags.end())
                {
                    if (flagged->second >= STUCK_SKIP_FLAGS)
                        continue;
                    seconds *= std::max(params.stuckPenalty, 1.0f);
                    discount *= std::max(params.stuckPenalty, 1.0f);
                }
            }
            relax(vertex, link.to, seconds, graph.IndexOfLink(link), Step::Link, fare, discount);
        }
        if (std::find(talkNodes.begin(), talkNodes.end(), vertex) != talkNodes.end())
            walkTo(vertex, talkFrom, false);
        if (auto const node = std::find(goalNodes.begin(), goalNodes.end(), vertex); node != goalNodes.end())
        {
            std::size_t const i = static_cast<std::size_t>(node - goalNodes.begin());
            walkTo(vertex, target, goalAtNode, i < goalYards.size() ? goalYards[i] : 0.0f);
        }
        if (!waitEntered)
            flyFrom(vertex);
    }

    if (costs)
    {
        // The start's side of the retry (led): a trip from there fails its first try too, whatever its goal beyond
        // the direct walks, and joins its start this way. A search cut at its wanted nodes has led on
        if (Ends::Retries() && startAtNode && !cut && !led())
        {
            Result retried = GraphSearch<Ends>(graph, request, stuck, params, closed, false, costs, rides, taken);
            retried.expandedNodes += result.expandedNodes;
            costs->retried = true;
            return retried;
        }
        costs->cut = cut;
        if (cut)
        {
            costs->seconds.assign(nodeCount, NOT_SEARCHED);
            for (std::uint32_t const node : settled)
                costs->seconds[node] = space.actual[node] <= costs->boundSeconds ? space.actual[node] : UNREACHED;
            return result;
        }
        // A label beyond the bound is no price: the search ended before it was final. So a node whose way swims far
        // may have none although its seconds are within the bound. A node without a label keeps UNREACHED (logic
        // cost LG19: before, its UNREACHED was written over with UNREACHED)
        costs->seconds.assign(nodeCount, UNREACHED);
        for (std::uint32_t const node : space.labelled)
            if (node < nodeCount && space.best[node] <= costs->boundSeconds &&
                space.actual[node] <= costs->boundSeconds)
                costs->seconds[node] = space.actual[node];
        return result;
    }
    if (space.Best(target) == UNREACHED)
    {
        if (Ends::Retries() && (startAtNode || goalAtNode))
        {
            Result retried = GraphSearch<Ends>(graph, request, stuck, params, closed, false, nullptr, rides, taken);
            retried.expandedNodes += result.expandedNodes;
            retried.linkOpensMs = Earlier(retried.linkOpensMs, result.linkOpensMs);
            return retried;
        }
        result.failure = Failure::NoRoute;
        return result;
    }

    // The route's vertices, each with a label of this search (logic cost LG19)
    std::vector<Via> const& via = space.via;
    std::vector<float> const& actual = space.actual;
    std::vector<std::uint32_t> chain;
    for (std::uint32_t vertex = target; vertex != source; vertex = via[vertex].vertex)
        chain.push_back(vertex);
    std::reverse(chain.begin(), chain.end());

    // The open transport leg: has it a ride, did its last link reach a wait point after the ride
    bool legRides = false;
    bool legLanded = false;
    float freeRideSeconds = 0.0f;  // what freeride's rides cost in time, left out of best[] and actual[]
    auto const walkLeg = [](Point const& from, Point const& to, float seconds)
    {
        Leg walk;
        walk.from = from;
        walk.to = to;
        walk.seconds = seconds;
        return walk;
    };
    for (std::uint32_t const vertex : chain)
    {
        Via const& step = via[vertex];
        if (step.step == Step::Fly)
        {
            // A fly edge: its takeoff and landing as the search priced them, walks to and from a takeoff spot apart
            std::optional<FlyPoint> const takeoff = flyPointOf(step.vertex, true);
            auto const landing = landingOf(vertex);
            if (takeoff->walkSeconds > 0.0f)
                result.legs.push_back(walkLeg(pointOf(step.vertex), takeoff->at, takeoff->walkSeconds));
            Leg fly;
            fly.type = LegType::Fly;
            fly.from = takeoff->at;
            fly.to = landing->at;
            if (step.vertex < nodeCount && takeoff->walkSeconds <= 0.0f)
                fly.nodes.push_back(step.vertex);
            if (vertex < nodeCount && landing->walkSeconds <= 0.0f)
                fly.nodes.push_back(vertex);
            fly.seconds = actual[vertex] - actual[step.vertex] - takeoff->walkSeconds - landing->walkSeconds;
            result.legs.push_back(std::move(fly));
            if (landing->walkSeconds > 0.0f)
                result.legs.push_back(walkLeg(landing->at, pointOf(vertex), landing->walkSeconds));
            continue;
        }
        TravelGraphLink const* link = step.link != NO_LINK ? &graph.GetLink(step.link) : nullptr;
        LegType type = LegType::Walk;
        if (step.step == Step::Hearth)
            type = LegType::Hearth;
        else if (step.step == Step::Teleport)
            type = LegType::Teleport;
        else if (step.step == Step::TalkFlight)
            type = LegType::Flight;
        else if (link && link->type == TravelLinkType::Portal)
            type = LegType::Portal;
        else if (link && link->type == TravelLinkType::StaticPortal)
            type = LegType::StaticPortal;
        else if (link && link->type == TravelLinkType::Flight)
            type = LegType::Flight;
        else if (link && link->type == TravelLinkType::Transport)
            type = LegType::Transport;
        else if (link && link->type == TravelLinkType::Air)
            type = LegType::Fly;

        TravelTaxiPath const* path = link ? graph.TaxiPathOf(*link) : nullptr;
        // A crossing is one transport leg: the near wait point's link, one ride, the far wait point's link
        bool const waitLink = link && TravelGraph::IsWaitPointLink(*link);
        bool const air = link && link->type == TravelLinkType::Air;
        bool merge = !result.legs.empty() && result.legs.back().type == type &&
                     (type == LegType::Walk || type == LegType::Flight);
        if (!result.legs.empty() && result.legs.back().type == LegType::Transport && type == LegType::Transport)
            merge = waitLink ? !legLanded : !legRides;
        if (merge && type == LegType::Transport && !waitLink)
        {
            result.legs.back().object = link->object;
            result.legs.back().periodMs = link->periodMs;
        }
        if (type == LegType::Transport)
        {
            legLanded = merge && waitLink && legRides;
            legRides = (merge && legRides) || !waitLink;
        }
        if (!merge)
        {
            Leg leg;
            leg.type = type;
            leg.air = air;
            leg.from = pointOf(step.vertex);
            leg.object = link ? link->object : step.step == Step::Teleport ? teleports[vertex - firstLanding].spell : 0;
            leg.periodMs = link ? link->periodMs : 0;
            if (step.vertex < nodeCount)
                leg.nodes.push_back(step.vertex);
            if (path)
                leg.taxiNodes.push_back(path->from);
            if (step.step == Step::TalkFlight)
            {
                leg.object = bot.talkFlight->path;
                leg.talker = bot.talkFlight->talker;
                leg.taxiNodes = {bot.talkFlight->fromTaxi, bot.talkFlight->toTaxi};
            }
            result.legs.push_back(std::move(leg));
        }

        Leg& leg = result.legs.back();
        if (type == LegType::Transport && !waitLink)
        {
            // The ride: its first stop is the node passed last, a node before it the near wait point
            leg.rideAt = leg.nodes.empty() ? 0 : static_cast<std::uint32_t>(leg.nodes.size() - 1);
            leg.waitFrom = leg.nodes.size() > 1;
            leg.stopFrom = pointOf(step.vertex);
            leg.stopTo = pointOf(vertex);
            leg.crossFrom = link->crossFrom;
            leg.crossTo = link->crossTo;
        }
        else if (type == LegType::Transport && legRides)
            leg.waitTo = true;
        leg.to = pointOf(vertex);
        float stepSeconds = actual[vertex] - actual[step.vertex];
        if (request.freeRides && link && link->type == TravelLinkType::Transport)
        {
            std::uint32_t fare = 0;
            stepSeconds = LinkSeconds(graph, *link, bot, params, runSpeed, swimSpeed, fare);
            freeRideSeconds += stepSeconds;
        }
        leg.seconds += stepSeconds;
        if (vertex < nodeCount)
            leg.nodes.push_back(vertex);
        if (path)
        {
            leg.taxiNodes.push_back(path->to);
            leg.fareCopper += path->price;
        }
    }

    // Walks in a row (a fly leg's walk to its takeoff after a walk leg) are one walk leg
    std::vector<Leg> legs;
    legs.reserve(result.legs.size());
    for (Leg& leg : result.legs)
    {
        if (leg.type != LegType::Walk || legs.empty() || legs.back().type != LegType::Walk)
        {
            legs.push_back(std::move(leg));
            continue;
        }
        Leg& walk = legs.back();
        auto first = leg.nodes.begin();
        if (first != leg.nodes.end() && !walk.nodes.empty() && walk.nodes.back() == *first)
            ++first;
        walk.nodes.insert(walk.nodes.end(), first, leg.nodes.end());
        walk.to = leg.to;
        walk.seconds += leg.seconds;
    }
    result.legs = std::move(legs);

    result.ok = true;
    result.totalSeconds = actual[target] + freeRideSeconds;
    // One label per vertex: a vertex reopened with a new fare total can leave a successor's way through it on the old
    // total, so the rebuilt route may cost more than the purse. Then the route goes without paid flights (no loop: with
    // no money every paid flight link is pruned)
    if (RouteFare(result) > bot.money)
    {
        Request walking = request;
        walking.snapshot.money = 0;
        return GraphSearch<Ends>(graph, walking, stuck, params, closed, nodeEnds, nullptr, rides, taken);
    }
    if (taken)
        for (std::uint32_t const vertex : chain)
        {
            Via const& step = via[vertex];
            if (isRide(step.step, step.link))
                taken->rides.push_back({step.vertex, vertex, step.link});
            else if (step.link != NO_LINK && graph.GetLink(step.link).type == TravelLinkType::Walk)
                taken->swumYards += SwumYards(graph.GetLink(step.link));
        }
    return result;
}

// The search of a trip with the water's price (pathing-supervised PS.13). First the quickest route, its swims at their
// seconds; one that swims nowhere is the answer, no price makes it dearer. Else the priced search between the same
// rides, any of them left out: the price chooses which way the bot walks, and no flight or other ride wins by it alone
inline Result TripSearch(TravelGraph const& graph, Request const& request, StuckEdges const& stuck,
                         Params const& params, FlyClosures const& closed)
{
    Params timed = params;
    timed.waterPrice = 0.0f;
    WayTaken taken;
    Result quickest = GraphSearch(graph, request, stuck, timed, closed, true, nullptr, nullptr, &taken);
    if (!quickest.ok || taken.swumYards <= 0.0f || params.waterPrice <= 0.0f)
        return quickest;
    Result priced = GraphSearch(graph, request, stuck, params, closed, true, nullptr, &taken.rides);
    Result& answer = priced.ok ? priced : quickest;
    answer.expandedNodes = quickest.expandedNodes + priced.expandedNodes;
    answer.linkOpensMs = Earlier(quickest.linkOpensMs, priced.linkOpensMs);
    return answer;
}

// The yards a route goes on foot and those of them it swims
struct FootYards
{
    float yards{0.0f};
    float swum{0.0f};
};

// Read from the found legs, no search: each walk leg's graph links at their stored yards, the ends' walks to and from
// their nodes straight (their swims are not known). A ride and the walks at a crossing's stops count nothing
inline FootYards FootYardsOf(TravelGraph const& graph, std::vector<Leg> const& legs)
{
    FootYards foot;
    for (Leg const& leg : legs)
    {
        if (leg.type != LegType::Walk)
            continue;
        Point at = leg.from;
        std::uint32_t from = NO_LINK;
        for (std::uint32_t const node : leg.nodes)
        {
            TravelGraphNode const& to = graph.GetNode(node);
            Point const next{to.mapId, to.x, to.y, to.z};
            TravelGraphLink const* walked = nullptr;
            if (from != NO_LINK)
                for (TravelGraphLink const& link : graph.LinksOf(from))
                    if (link.to == node && link.type == TravelLinkType::Walk &&
                        (!walked || link.distance < walked->distance))
                        walked = &link;
            foot.yards += walked ? walked->distance : Distance(at, next);
            foot.swum += walked ? SwumYards(*walked) : 0.0f;
            at = next;
            from = node;
        }
        foot.yards += Distance(at, leg.to);
    }
    return foot;
}

// A fly leg's flight from its takeoff to its landing, both in open cells (an air link's end may be a platform: the
// navigation plan put it there, the engine's takeoff and landing decide). False when it fails (a closed end, a
// void-ringed island, no path)
inline bool FlyLeg(FlightRules::FlightMapSet const& maps, Snapshot const& bot, Leg& leg, Result& route)
{
    FlightRules::HeightMap const* map = maps.Find(leg.from.mapId);
    if (!map || !map->IsOpen(leg.from.x, leg.from.y) || !map->IsOpen(leg.to.x, leg.to.y))
        return false;
    FlightRules::FlightRequest flight;
    flight.mapId = leg.from.mapId;
    flight.startX = leg.from.x;
    flight.startY = leg.from.y;
    flight.startZ = leg.from.z;
    flight.goalX = leg.to.x;
    flight.goalY = leg.to.y;
    flight.goalZ = leg.to.z;
    flight.speed = bot.flySpeed;
    flight.clearanceYards = bot.flightStyle.clearanceYards;
    flight.offsetYards = bot.flightStyle.offsetYards;
    using Clock = std::chrono::steady_clock;
    Clock::time_point const started = Clock::now();
    FlightRules::FlightRoute const flown = FlightRules::Search(*map, flight, maps.params);
    route.flightMicros += std::chrono::duration<float, std::micro>(Clock::now() - started).count();
    ++route.flightSearches;
    if (!flown.ok || flown.waypoints.size() < 2)
        return false;
    float const seconds = flown.seconds + FLY_OVERHEAD_SECONDS;
    route.totalSeconds += seconds - leg.seconds;
    leg.seconds = seconds;
    leg.flightPoints.clear();
    leg.flightPoints.reserve(flown.waypoints.size());
    for (FlightRules::FlightPoint const& point : flown.waypoints)
        leg.flightPoints.push_back({leg.from.mapId, point.x, point.y, point.z});
    leg.flightYards = flown.distance;
    leg.flightLevels = static_cast<std::uint32_t>(flown.levels.size());
    leg.flightClearance = bot.flightStyle.clearanceYards;
    return true;
}

// The route: the search with its fly edges and air links (TripSearch), then each fly leg flown (FlyLeg). A failed
// flight closes its air link (an avoided edge) or its fly edge's takeoff and landing, and the search runs again; after
// FLY_TRIES searches with a failed flight the last one runs with flying closed, so a failed flight never hides a ground
// route. The searches' expanded nodes and flight searches add up in the result
inline Result Search(TravelGraph const& graph, Request const& request, StuckEdges const& stuck, Params const& params)
{
    std::optional<Request> changed;  // the request with the failed air links avoided, at the end with flying closed
    FlyClosures closed;
    Result spent;  // the counts of the searches before
    spent.failure = Failure::NoRoute;
    for (std::uint32_t attempt = 0; attempt <= FLY_TRIES; ++attempt)
    {
        if (attempt == FLY_TRIES)
        {
            if (!changed)
                changed = request;
            RefuseFlying(*changed);
        }
        Request const& current = changed ? *changed : request;
        Result route = TripSearch(graph, current, stuck, params, closed);
        route.expandedNodes += spent.expandedNodes;
        route.linkOpensMs = Earlier(route.linkOpensMs, spent.linkOpensMs);
        route.flightSearches += spent.flightSearches;
        route.flightMicros += spent.flightMicros;
        if (!route.ok || !params.flightMaps)
            return route;  // a later search has fewer edges: no route now is none then
        std::optional<std::size_t> failed;
        for (std::size_t i = 0; i < route.legs.size() && !failed; ++i)
            if (route.legs[i].type == LegType::Fly &&
                !FlyLeg(*params.flightMaps, current.snapshot, route.legs[i], route))
                failed = i;
        if (!failed)
            return route;
        spent.expandedNodes = route.expandedNodes;
        spent.linkOpensMs = route.linkOpensMs;
        spent.flightSearches = route.flightSearches;
        spent.flightMicros = route.flightMicros;
        Leg const& leg = route.legs[*failed];
        if (leg.air && leg.nodes.size() == 2)
        {
            if (!changed)
                changed = request;
            RefuseLink(*changed, leg.nodes.front(), leg.nodes.back());
        }
        else
        {
            closed.takeoffs.push_back(leg.from);
            closed.landings.push_back(leg.to);
        }
    }
    return spent;  // not reached: the last search flies no edge
}

// The route of a bot's trip (pathing PB54, PB.16): Search, but the stone or a class teleport is no way round deadly
// ground to a goal on the bot's own map. A deadly link costs an hour, so a goal close by is else reached over the bind
// point and a ship or a portal. Where the same search without the danger term needs neither stone nor teleport, the
// roundabout was taken for the danger alone: the answer is then the priced search without them, a safe way by land
// where there is one, else the deadly way, which the trip's caller judges (Awareness::JudgeTripWay)
inline Result SearchWithoutRoundabout(TravelGraph const& graph, Request const& request, StuckEdges const& stuck,
                                      Params const& params)
{
    Result answer = Search(graph, request, stuck, params);
    auto const casts = [](Leg const& leg) { return leg.type == LegType::Hearth || leg.type == LegType::Teleport; };
    auto const carries = [](Leg const& leg)
    { return leg.type == LegType::Transport || leg.type == LegType::Portal || leg.type == LegType::StaticPortal; };
    if (!answer.ok || answer.legs.empty() || !casts(answer.legs.front()) ||
        request.goal.mapId != request.snapshot.position.mapId ||
        std::none_of(answer.legs.begin() + 1, answer.legs.end(), carries))
        return answer;

    auto const counted = [](Result& into, Result const& from)
    {
        into.expandedNodes += from.expandedNodes;
        into.flightSearches += from.flightSearches;
        into.flightMicros += from.flightMicros;
    };
    Result plain;
    {
        DangerRules::Unpriced const unpriced;  // this thread's searches alone
        plain = Search(graph, request, stuck, params);
    }
    counted(answer, plain);
    if (!plain.ok || std::any_of(plain.legs.begin(), plain.legs.end(), casts))
        return answer;

    Request stayed = request;
    stayed.snapshot.hasHearthstone = false;
    stayed.snapshot.teleports.clear();
    Result way = Search(graph, stayed, stuck, params);
    counted(way, answer);
    if (!way.ok)
    {
        counted(answer, way);
        return answer;
    }
    way.roundabout = answer.totalSeconds;
    return way;
}

// The request without its notes of blocked ways: the creatures' places and the record's way_blocked links and walks.
// `left`: how many there were. What else the record refuses stays
inline Request WithoutNotes(Request const& request, std::uint32_t& left)
{
    Request open = request;
    left = static_cast<std::uint32_t>(open.blocked.size() +
                                      std::erase_if(open.refused, [](FailedAttempts::Entry const& entry)
                                                    { return entry.cause == FailedAttempts::WAY_BLOCKED_WORD; }));
    open.blocked.clear();
    return open;
}

// The scanned nodes of an end whose walk only a note refuses, for a request that may go past the notes: the mesh is
// asked for them too (EndChoice), since the search without the notes reads the same choice. The search with them leaves
// their walks out
inline std::vector<std::uint32_t> NotedEnds(TravelGraph const& graph, Request const& request, bool isStart)
{
    std::uint32_t left = 0;
    if (!request.pastNotes)
        return {};
    Request const open = WithoutNotes(request, left);
    if (!left)
        return {};
    std::vector<std::uint32_t> const clear = EndCandidates(graph, request, isStart);
    std::vector<std::uint32_t> noted = EndCandidates(graph, open, isStart);
    std::erase_if(noted, [&clear](std::uint32_t node) { return std::ranges::find(clear, node) != clear.end(); });
    return noted;
}

// Awareness-9 BE5 (BE.3): a note of a blocked way leads a later trip round the place while there is another way. Where
// it leaves none, the trip takes the noted way (Request::pastNotes), and its walk decides by what it sees. The whole
// search is asked again, not Search alone, so a way past a note never replaces one that avoids it. No route past the
// notes either: the first answer, whose counts and opening time the caller reads
inline Result SearchPastNotes(TravelGraph const& graph, Request const& request, StuckEdges const& stuck,
                              Params const& params)
{
    Result answer = SearchWithoutRoundabout(graph, request, stuck, params);
    if (answer.ok || !request.pastNotes)
        return answer;
    std::uint32_t left = 0;
    Request const open = WithoutNotes(request, left);
    if (!left)
        return answer;
    Result past = SearchWithoutRoundabout(graph, open, stuck, params);
    if (!past.ok)
        return answer;
    past.pastNotes = left;
    past.expandedNodes += answer.expandedNodes;
    past.flightSearches += answer.flightSearches;
    past.flightMicros += answer.flightMicros;
    return past;
}

// The search without a goal (questing QS20, QS.17): GraphSearch from the bot's position, the seconds to every graph
// node it reaches within boundSeconds. For a bot that does not fly a node's seconds are Search's to that node's point
// (Params::heuristic off), with these differences, which route-rules selftest q) counts:
// - a stop with a wait point and a node at a refused place are priced through their links, as a trip passes them;
//   no trip ends at one (its goal joins the nodes beside it)
// - a goal within DIRECT_YARDS of the bot (where the mesh found that walk: DirectChoice), its bind point or a class
//   teleport's landing may be walked straight by a trip, cheaper than here
// - of two nodes at one point each has its own seconds; a trip to that point ends at the first of them (NearestNodes'
//   order) and has that node's seconds, which the way between the two sets apart (q1 prints the largest gap)
// - a node whose way passes the bound once its swims count at the water's price has no price, though its seconds are
//   within the bound: the search ends by its choice, not by the seconds
// - a node to which a flight or other ride is quicker than going round the water, but not quicker than the swim, has
//   that ride's seconds here: one search cannot tell per node what TripSearch asks per trip
// - from a start the retry served (NodeCosts::retried), a trip's goal joins its END_NODES nearest too: Search may be
//   below, never above. A node this search does not reach may still be a trip's goal by that retry
// - the start's nodes are the request's start choice where it holds one (Request::startEnd), else the straight scan
//   (NodeEnds::Pick). The planner's search (PlannerRouteCost.h, NodeSearch) asks without one, while the bot's trip
//   picks its start nodes by walked yards (NewRpgRouteRequest.cpp, EndsByWalk): there a node's seconds may lie above
//   or below the trip's (pathing register G507)
// A bot that may fly is priced over the ground and the graph's air links, the fly edges left out: never below its
// trip, but from a start the retry served, where the trip's first try flies off the start's node and is kept though
// the walk to a node beside it would be cheaper, or where the water's price chose the trip a slower way. Pure, as
// Search is
// Logic cost LG18: `wanted`, the nodes the caller reads (NodeCosts::wanted); empty: every node
inline NodeCosts CostsFrom(TravelGraph const& graph, Request const& request, StuckEdges const& stuck,
                           Params const& params, float boundSeconds, std::span<std::uint32_t const> wanted = {})
{
    NodeCosts costs;
    costs.boundSeconds = boundSeconds;
    costs.wanted = wanted;
    Result const run = GraphSearch(graph, request, stuck, params, FlyClosures{}, true, &costs);
    costs.wanted = {};
    costs.failure = run.failure;
    costs.counts = run.counts;
    costs.expandedNodes = run.expandedNodes;
    costs.seconds.resize(graph.IsReady() ? graph.NodeCount() : 0, UNREACHED);  // a failure prices no node
    return costs;
}

// The walk link a Stuck event was on: a link into the node at the given-up destination (within NODE_REACH_YARDS)
// from one of the nodes nearest the bot. NO_LINK when the destination was no graph node (a grind spot, an NPC)
inline std::uint32_t StuckLink(TravelGraph const& graph, Point const& bot, Point const& destination)
{
    std::vector<std::uint32_t> const at =
        graph.NearestNodes(destination.mapId, destination.x, destination.y, destination.z, 1);
    if (at.empty())
        return NO_LINK;
    TravelGraphNode const& to = graph.GetNode(at.front());
    if (Distance({to.mapId, to.x, to.y, to.z}, destination) > NODE_REACH_YARDS)
        return NO_LINK;

    for (std::uint32_t const from : graph.NearestNodes(bot.mapId, bot.x, bot.y, bot.z, END_NODES))
        for (TravelGraphLink const& link : graph.LinksOf(from))
            if (link.to == at.front() && link.type == TravelLinkType::Walk)
                return graph.IndexOfLink(link);
    return NO_LINK;
}

// The stuck edges, double buffered: map threads Push() reports (map and two positions, or the edge's two nodes when
// the bot followed a route), the world thread maps them to edges in Update() and publishes a new immutable StuckEdges;
// a search copies the shared_ptr once (Current()) and keeps its edges however often the book changes meanwhile
class StuckBook
{
public:
    struct Report
    {
        Point bot;
        Point destination;
        // A route follower knows the graph edge it walked (TravelLegs::StuckEdge): flagged as given, no position match
        std::uint32_t fromNode{TravelGraph::NO_NODE};
        std::uint32_t toNode{TravelGraph::NO_NODE};
    };

    static StuckBook& Instance()
    {
        static StuckBook book;
        return book;
    }

    // Any thread
    void Push(Report const& report)
    {
        std::lock_guard<std::mutex> lock(_queueMutex);
        if (_queue.size() < STUCK_QUEUE_MAX)
            _queue.push_back(report);
    }

    // World thread only: queued reports become flags (dropped while the graph is not ready), flags older than avoidMs
    // expire. Returns the number of reports that flagged an edge
    std::uint32_t Update(TravelGraph const& graph, std::uint32_t nowMs, std::uint32_t avoidMs)
    {
        std::vector<Report> reports;
        {
            std::lock_guard<std::mutex> lock(_queueMutex);
            reports.swap(_queue);
        }

        std::uint32_t flagged = 0;
        bool changed = false;
        if (graph.IsReady())
        {
            for (Report const& report : reports)
            {
                std::uint32_t index = NO_LINK;
                if (report.fromNode < graph.NodeCount() && report.toNode < graph.NodeCount())
                {
                    for (TravelGraphLink const& link : graph.LinksOf(report.fromNode))
                    {
                        if (link.to == report.toNode)
                        {
                            index = graph.IndexOfLink(link);
                            break;
                        }
                    }
                }
                if (index == NO_LINK)
                    index = StuckLink(graph, report.bot, report.destination);
                if (index == NO_LINK)
                    continue;
                TravelGraphLink const& link = graph.GetLink(index);
                Mark& mark = _marks[EdgeKey(link.from, link.to)];
                mark.flags = static_cast<std::uint16_t>(std::min<std::uint32_t>(mark.flags + 1u, 0xFFFFu));
                mark.lastMs = nowMs;
                ++flagged;
                changed = true;
            }
        }

        if (!_marks.empty() && (changed || nowMs - _sweptMs >= SWEEP_MS))
        {
            _sweptMs = nowMs;
            for (auto it = _marks.begin(); it != _marks.end();)
            {
                if (nowMs - it->second.lastMs > avoidMs)
                {
                    it = _marks.erase(it);
                    changed = true;
                }
                else
                    ++it;
            }
        }

        if (changed)
        {
            auto edges = std::make_shared<StuckEdges>();
            for (auto const& [key, mark] : _marks)
                edges->flags.emplace(key, mark.flags);
            std::shared_ptr<StuckEdges const> published = std::move(edges);
            std::lock_guard<std::mutex> lock(_currentMutex);
            _current.swap(published);
        }
        return flagged;
    }

    // Any thread: the edges as last published
    std::shared_ptr<StuckEdges const> Current() const
    {
        std::lock_guard<std::mutex> lock(_currentMutex);
        return _current;
    }

private:
    static constexpr std::uint32_t SWEEP_MS = 1000;

    struct Mark
    {
        std::uint16_t flags{0};
        std::uint32_t lastMs{0};
    };

    std::mutex _queueMutex;
    std::vector<Report> _queue;
    mutable std::mutex _currentMutex;
    std::shared_ptr<StuckEdges const> _current{std::make_shared<StuckEdges const>()};
    std::unordered_map<std::uint64_t, Mark> _marks;  // world thread only
    std::uint32_t _sweptMs{0};
};
}  // namespace TravelRoute

#endif
