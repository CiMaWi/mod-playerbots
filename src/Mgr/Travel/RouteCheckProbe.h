/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROUTECHECKPROBE_H
#define PLAYERBOTS_ROUTECHECKPROBE_H

#include <cstdint>
#include <string>

#include "TravelWalkTypes.h"

// `playerbots route check pairs <file> ... probe` (pathing PA4, plan item 7): each pair is also walked as a bot's walk
// off the graph is, by the follower's probe (TravelWalk::StartPiece: one search, judged by GoTo::ProbeCarried, done
// within the pair's arrival, ArriveYards; pathing PA115b), under the check's filter. A pair is `ok` for the probe when
// it walks. Fragment ends are not refused here: the bots' fragment rule (NavFragment) is file-local to NewRpgRoute.cpp,
// so such a pair gets the search's own answer. The check's path owner is no bot: its search is every unit's corner
// search, asked under the bots' polygons and by the bots' rules of the start and the end (PathGenerator::SetBotRules).
// A start in lava, which a bot walks out of, stays refused: it is a fault of the pair. An end under water is reached
// through the water, within SwimYards.

class WorldObject;
class dtNavMeshQuery;

namespace RouteCheckProbe
{
// The check's polygons, as its Ask sets them on a PathGenerator (RouteCheck.cpp: the bots' exclusions)
struct Filter
{
    std::uint16_t include{0};
    std::uint16_t exclude{0};
};

// The yards of one dive the check's walks may take, from a start under water and to an end there: what a bot swims down
// with a full breath and no spell, item or talent for it. From a start too, though a bot could swim up twice as far:
// one that comes by a link into the water has spent the first half
float SwimYards();

// Where the bots' walk is done: a label's last `@<yards>` (`a-W9@10`: a route's last waypoint, GOAL_YARDS; pathing
// PA4c), else TravelLegs::WAYPOINT_YARDS (5 yd), as a waypoint on the way
float ArriveYards(std::string const& label);

// The row value of one pair: `<probe>:<why>:<us>:<type>:<end>` (the probe's word, the refusal's reason word, its
// microseconds, its search's PathType and how far the way's end lies from `to`; until PA115b `control=... wide=...`).
// query: the Detour query the searches use (a threaded check's worker's own), null for the map's own
std::string PairValue(WorldObject const* owner, TravelWalk::ProbePoint const& from, TravelWalk::ProbePoint const& to,
                      Filter const& filter, float arriveYards, dtNavMeshQuery const* query = nullptr);
}  // namespace RouteCheckProbe

#endif
