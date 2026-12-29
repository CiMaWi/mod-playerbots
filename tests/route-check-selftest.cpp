/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of `playerbots route check links|pairs` (src/Mgr/Travel/RouteCheckRules.h): the bot's walk on
// engine answers from small made-up worlds, a direction's class by its walk, the verdict of a link from both
// directions, the report keys and lines; `mode=follow` by the follower's own rules (TravelWalkRules.h).
// Usage: route-check-selftest
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "RouteCheckRules.h"

using namespace RouteCheck;

int main()
{
    int failures = 0;
    int checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            std::cout << "FAIL: " << what << "\n";
        }
    };

    Vec const start{0.0f, 0.0f, 10.0f};
    Vec const end{100.0f, 0.0f, 10.0f};

    // The bot's walk: engine answers from small made-up worlds. A smooth path has a point every 4 yd (pointCount);
    // the trace keeps only its ends
    auto const answer = [](std::uint32_t type, Vec const& at, Vec const& last)
    {
        WalkAnswer one;
        one.result = true;
        one.type = type;
        float const reach = Dist2D(at, last);
        float const back = reach > 4.0f ? 1.0f - 4.0f / reach : 0.0f;  // the smooth step before the last point
        one.beforeLast = {at.x + (last.x - at.x) * back, at.y + (last.y - at.y) * back, at.z + (last.z - at.z) * back};
        one.last = last;
        one.actualEnd = last;
        one.length = Dist3D(at, last);
        one.pointCount = 1 + std::max(1u, static_cast<std::uint32_t>(std::ceil(Dist2D(at, last) / 4.0f)));
        one.points = {at, last};
        return one;
    };
    std::vector<Vec> const noPoints;
    // The mesh everywhere: one order along the path to the end
    std::vector<Vec> trace;
    WalkResult walk = WalkFollow(
        start, end, noPoints, false, [&](Vec const& at, Vec const& target) { return answer(PATH_NORMAL, at, target); },
        &trace);
    check(walk.end == WalkEnd::Arrived && walk.moves == 1 && walk.kinds == WALK_MESH && walk.straightYd == 0.0f,
          "walk on the mesh: arrived in 1 move, mesh only");
    check(DirectionOf(walk) == Direction::Ok, "a walk on the mesh is ok");
    check(trace.size() == 2 && trace[0].x == 0.0f && trace[1].x == 100.0f, "the trace: the start, then the path");
    // The areas under the walked path add up and show in the row, only when there are some
    WalkResult const wet = WalkFollow(start, end, noPoints, false,
                                      [&](Vec const& at, Vec const& target)
                                      {
                                          WalkAnswer one = answer(PATH_NORMAL, at, target);
                                          one.areas = AREA_FATIGUE | AREA_LAVA;
                                          return one;
                                      });
    check(wet.areas == (AREA_FATIGUE | AREA_LAVA) && walk.areas == 0 &&
              DirectionValue("fwd", wet).find(" areas=fatigue+lava") != std::string::npos &&
              DirectionValue("fwd", walk).find("areas=") == std::string::npos,
          "walk areas: summed over the moves, named only when present");
    // A straight answer (a line over a hole) as a move: the follower orders none, the model still reads one
    Vec const holeEdge{60.0f, 0.0f, 10.0f};
    WalkResult lined;
    lined.end = WalkEnd::Arrived;
    lined.followMode = TravelWalk::Mode::Nodes;
    lined.moves = 2;
    lined.reached = end;
    WalkStep step;
    std::uint32_t const meshKinds = LandMove(start, end, answer(PATH_INCOMPLETE, start, holeEdge), step, nullptr);
    AddStep(lined, meshKinds, step);
    std::uint32_t const lineKinds =
        LandMove(holeEdge, end, answer(PATH_NORMAL | PATH_NOT_USING_PATH, holeEdge, end), step, nullptr);
    AddStep(lined, lineKinds, step);
    check(lined.kinds == (WALK_MESH | WALK_INCOMPLETE | WALK_STRAIGHT) && std::fabs(lined.straightYd - 40.0f) < 0.01f &&
              std::fabs(lined.meshYd - 60.0f) < 0.01f && lined.straightSeen && lined.firstStraight.x == 60.0f,
          "a straight move after a mesh move: the line from the hole's edge");
    check(DirectionOf(lined) == Direction::Shortcut, "arrived with a straight move: shortcut");
    check(DirectionValue("fwd", lined) ==
              "fwd=shortcut moves=2 kinds=mesh+incomplete+straight mesh=60 straight=40 at=100,0,10 from=60,0,10 "
              "walk=nodes",
          "direction value");
    check(
        LandMove(start, end, answer(PATH_NOPATH, start, start), step, nullptr) == WALK_STRAIGHT && step.land.x == end.x,
        "NOPATH: a straight line to the target");
    // A very long link: every order gains 6 yd, WALK_MAX_MOVES moves end short of it
    Vec const veryFar{3000.0f, 0.0f, 10.0f};
    walk = WalkFollow(start, veryFar, noPoints, false, [&](Vec const& at, Vec const&)
                      { return answer(PATH_INCOMPLETE, at, Vec{at.x + 6.0f, 0.0f, 10.0f}); });
    check(walk.end == WalkEnd::Capped && walk.moves == WALK_MAX_MOVES && DirectionOf(walk) == Direction::Capped,
          "WALK_MAX_MOVES moves without arrival: capped");
    // A mesh that ends at x 40 going towards an end at x 60
    auto const shortMesh = [&](Vec const& at, Vec const& target)
    { return target.x <= 40.0f ? answer(PATH_NORMAL, at, target) : answer(PATH_INCOMPLETE, at, Vec{40, 0, 10}); };

    // Keys and lines
    check(NodeKey(530, -1234.4f, 5678.5f, -0.4f) == "530:node:-1234,5679,0", "node key rounds to a yard");
    check(NodeKey(0, -0.6f, 0.4f, 12.49f) == "0:node:-1,0,12", "node key rounds negative halves away");
    std::string const fromKey = NodeKey(1, 1, 2, 3);
    std::string const toKey = NodeKey(1, 4, 5, 6);
    check(LinkKey(fromKey, toKey) == "1:node:1,2,3>1:node:4,5,6:walk", "link key");

    // A link's verdict from both directions
    auto const made = [](WalkEnd how, std::uint32_t kinds, Vec const& reached, std::uint32_t moves)
    {
        WalkResult one;
        one.end = how;
        one.kinds = kinds;
        one.reached = reached;
        one.moves = moves;
        return one;
    };
    WalkResult const okWalk = made(WalkEnd::Arrived, WALK_MESH, Vec{99, 0, 10}, 1);
    WalkResult const shortcut = made(WalkEnd::Arrived, WALK_MESH | WALK_STRAIGHT, Vec{100, 0, 10}, 2);
    WalkResult const stuckAtA = made(WalkEnd::Stuck, WALK_MESH, Vec{0.5f, 0, 10}, 1);
    WalkResult const stuckAtB = made(WalkEnd::Stuck, WALK_MESH, Vec{100, 0, 10}, 6);
    WalkResult const stuckMid = made(WalkEnd::Stuck, WALK_MESH, Vec{50, 0, 10}, 6);
    WalkResult const capped = made(WalkEnd::Capped, WALK_MESH, Vec{60, 0, 10}, WALK_MAX_MOVES);
    Vec const nodeA{0, 0, 10};
    Vec const nodeB{100, 0, 10};
    check(ClassifyLink(okWalk, nullptr, nodeA, nodeB, false, false).verdict == Verdict::Ok,
          "ok: the forward walk arrives on the mesh");
    check(ClassifyLink(okWalk, nullptr, nodeA, nodeB, true, true).verdict == Verdict::Ok,
          "ok stays ok with off-mesh ends (the walk arrived)");
    check(ClassifyLink(capped, nullptr, nodeA, nodeB, false, false).verdict == Verdict::Capped,
          "capped forward: capped, the reverse is not walked");
    check(ClassifyLink(stuckMid, &okWalk, nodeA, nodeB, false, false).verdict == Verdict::ReverseOnly,
          "reverse-only: forward stuck, reverse arrives");
    check(ClassifyLink(shortcut, &okWalk, nodeA, nodeB, false, false).verdict == Verdict::ReverseOnly,
          "reverse-only: forward only by a shortcut, reverse on the mesh");
    check(ClassifyLink(stuckMid, &okWalk, nodeA, nodeB, true, true).verdict == Verdict::ReverseOnly,
          "reverse-only wins over off-mesh ends");
    check(ClassifyLink(stuckMid, &capped, nodeA, nodeB, false, false).verdict == Verdict::Capped,
          "a capped reverse: capped, not a fault");
    check(ClassifyLink(shortcut, &stuckMid, nodeA, nodeB, false, false).verdict == Verdict::Shortcut,
          "shortcut: forward arrives only by a straight move, reverse stuck");
    check(ClassifyLink(stuckMid, &shortcut, nodeA, nodeB, false, false).verdict == Verdict::Shortcut,
          "shortcut: reverse arrives only by a straight move");
    check(ClassifyLink(shortcut, &shortcut, nodeA, nodeB, false, false).verdict == Verdict::Shortcut,
          "shortcut: both arrive only by straight moves");
    check(ClassifyLink(stuckAtA, &shortcut, nodeA, nodeB, true, false).verdict == Verdict::Shortcut,
          "an arrival by a straight move wins over an off-mesh end");
    LinkVerdict v = ClassifyLink(stuckAtA, &stuckAtB, nodeA, nodeB, true, false);
    check(v.verdict == Verdict::EndOffMesh && v.cause == Cause::From, "end-off-mesh: the from end is the cause");
    v = ClassifyLink(stuckAtA, &stuckAtB, nodeA, nodeB, false, true);
    check(v.verdict == Verdict::EndOffMesh && v.cause == Cause::To, "end-off-mesh: the to end is the cause");
    v = ClassifyLink(stuckAtA, &stuckAtB, nodeA, nodeB, true, true);
    check(v.verdict == Verdict::EndOffMesh && v.cause == Cause::Both, "end-off-mesh: both ends");
    v = ClassifyLink(stuckAtA, &stuckAtB, nodeA, nodeB, false, false);
    check(v.verdict == Verdict::Dead && v.cause == Cause::None, "dead: both stuck, both ends on the mesh");
    v = ClassifyLink(stuckMid, &stuckMid, nodeA, nodeB, true, true);
    check(v.verdict == Verdict::Dead, "an off-mesh end whose walks stopped over 20 yd away: dead");
    v = ClassifyLink(made(WalkEnd::Stuck, WALK_MESH, Vec{20, 0, 10}, 6), &stuckMid, nodeA, nodeB, true, false);
    check(v.verdict == Verdict::EndOffMesh, "forward stopped exactly 20 yd from the off-mesh end: cause");
    v = ClassifyLink(made(WalkEnd::Stuck, WALK_MESH, Vec{21, 0, 10}, 6), &stuckMid, nodeA, nodeB, true, false);
    check(v.verdict == Verdict::Dead, "forward stopped 21 yd from the off-mesh end: not the cause");
    v = ClassifyLink(stuckMid, &stuckAtB, nodeA, nodeB, false, true);
    check(v.verdict == Verdict::EndOffMesh && v.cause == Cause::To,
          "the reverse walk stopping at the to end blames it (the walk starts there)");
    check(!IsOffMesh(0.0f) && !IsOffMesh(4.0f) && IsOffMesh(4.1f) && IsOffMesh(-1.0f),
          "off the mesh: over 4.0 yd, or none");
    check(std::string(VerdictWord(Verdict::ReverseOnly)) == "reverse-only" &&
              std::string(VerdictWord(Verdict::EndOffMesh)) == "end-off-mesh" &&
              std::string(VerdictWord(Verdict::Shortcut)) == "shortcut",
          "class words");
    // Both walks from one made-up world: the mesh ends at x 40 going forward, the way back is on the mesh
    Vec const sixty{60.0f, 0.0f, 10.0f};
    WalkResult const oneWayFwd = WalkFollow(start, sixty, noPoints, false, shortMesh);
    WalkResult const oneWayRev = WalkFollow(sixty, start, noPoints, false, shortMesh);
    check(ClassifyLink(oneWayFwd, &oneWayRev, start, sixty, false, false).verdict == Verdict::ReverseOnly,
          "a one-way mesh, walked both ways: reverse-only");

    // Rows
    WalkResult const broken = made(WalkEnd::Stuck, WALK_MESH | WALK_INCOMPLETE, Vec{12.4f, -3.6f, 7.0f}, 6);
    check(LinkValue(LinkVerdict{Verdict::Dead, Cause::None}, broken, &stuckAtA, true) ==
              "dead fwd=stuck moves=6 kinds=mesh+incomplete mesh=0 straight=0 at=12,-4,7 walk=none "
              "rev=stuck moves=1 kinds=mesh mesh=0 straight=0 at=0,0,10 walk=none notile",
          "dead row value");
    check(LinkValue(LinkVerdict{Verdict::EndOffMesh, Cause::Both}, broken, &stuckAtA, false).find(" cause=both") !=
              std::string::npos,
          "end-off-mesh row names the cause");
    check(LinkValue(LinkVerdict{Verdict::Capped, Cause::None}, capped, nullptr, false).find(" rev=-") !=
              std::string::npos,
          "rev=- where the reverse was not walked");
    check(
        LinkValue(LinkVerdict{Verdict::Shortcut, Cause::None}, shortcut, &stuckMid, false).rfind("shortcut fwd=", 0) ==
            0,
        "shortcut row value begins with the class word");
    check(OffMeshValue(2.04f, true) == "2.0 steep" && OffMeshValue(-1.0f, false) == "none", "off-mesh row value");

    // Per node
    std::string const thirdKey = NodeKey(1, 7, 8, 9);
    NodeLinkCounts perNode;
    CountNodeLink(perNode, Verdict::ReverseOnly, toKey, fromKey);
    CountNodeLink(perNode, Verdict::Dead, fromKey, toKey);
    CountNodeLink(perNode, Verdict::Dead, fromKey, thirdKey);
    CountNodeLink(perNode, Verdict::Shortcut, toKey, thirdKey);
    CountNodeLink(perNode, Verdict::Capped, fromKey, toKey);
    CountNodeLink(perNode, Verdict::Ok, fromKey, toKey);
    std::vector<std::string> nodeLines;
    AddNodeLinkLines(nodeLines, perNode);
    check(nodeLines.size() == 3 &&
              nodeLines[0] == "3\tnodes.links\t1:node:1,2,3\treverse-only=1 end-off-mesh=0 dead=2 shortcut=0" &&
              nodeLines[1] == "3\tnodes.links\t1:node:4,5,6\treverse-only=1 end-off-mesh=0 dead=1 shortcut=1" &&
              nodeLines[2] == "3\tnodes.links\t1:node:7,8,9\treverse-only=0 end-off-mesh=0 dead=1 shortcut=1",
          "nodes.links: both ends counted, capped and ok not counted, sorted by key");

    // Pairs
    PairSpec pair;
    check(ParsePairLine("1 -100.5 200 30   -90 210 31.5 ship dock A\r", pair) && pair.mapId == 1 &&
              pair.from.x == -100.5f && pair.to.z == 31.5f && pair.label == "ship dock A",
          "pair line with a label");
    check(ParsePairLine("0 1 2 3 4 5 6", pair) && pair.label.empty(), "pair line without a label");
    check(!ParsePairLine("# a comment", pair) && !ParsePairLine("   ", pair) && !ParsePairLine("1 2 3", pair) &&
              !ParsePairLine("x 1 2 3 4 5 6", pair),
          "comment, blank and malformed lines are skipped");
    check(PairKey(fromKey, toKey, "") == "1:node:1,2,3>1:node:4,5,6:pair" &&
              PairKey(fromKey, toKey, "a b") == "1:node:1,2,3>1:node:4,5,6:pair#a b",
          "pair key");
    check(PathValue({Vec{1, 2, 3}, Vec{4.5f, 5, 6}}) == "1.0,2.0,3.0;4.5,5.0,6.0" && PathValue({}).empty(),
          "pair path line");

    // The walk itself (NV22a): the follower's own rules (TravelWalkRules.h) drive the walk. Every number below comes
    // from the header, so a change there changes the cases, not a literal here
    float const look = TravelWalk::LOOKAHEAD_YARDS;
    float const spacing = TravelWalk::SPACING_YARDS;
    Vec const linkEnd{look * 4.0f, 0.0f, 10.0f};
    std::vector<Vec> orders;
    auto const meshTo = [&](Vec const& at, Vec const& target)
    {
        orders.push_back(target);
        return answer(PATH_NORMAL, at, target);
    };
    // Stored points every spacing yd: walked in order, ahead by at most LOOKAHEAD_YARDS, and the walk arrives
    std::vector<Vec> along;
    for (float x = spacing; x < linkEnd.x - spacing; x += spacing)
        along.push_back({x, 0.0f, 10.0f});
    walk = WalkFollow(start, linkEnd, along, false, meshTo);
    bool inOrder = orders.size() >= 2 && orders.back().x == linkEnd.x;
    for (std::size_t i = 1; i < orders.size(); ++i)
        inOrder = inOrder && orders[i].x > orders[i - 1].x && orders[i].x - orders[i - 1].x <= look;
    check(walk.end == WalkEnd::Arrived && walk.followMode == TravelWalk::Mode::Stored && inOrder &&
              orders.front().x <= look && DirectionOf(walk) == Direction::Ok && walk.kinds == WALK_MESH,
          "follow: stored points in order within LOOKAHEAD_YARDS, then the far node; arrived on the mesh");
    check(DirectionValue("fwd", walk).find(" walk=stored") != std::string::npos,
          "follow: the row names the follower's walk word");
    // The lookahead: the order is a stored point LOOKAHEAD_YARDS - 1 ahead, past a nearer one; one at
    // LOOKAHEAD_YARDS + 1 is not ordered yet
    auto const firstOrder = [&](float second)
    {
        orders.clear();
        WalkFollow(start, linkEnd, std::vector<Vec>{{spacing, 0.0f, 10.0f}, {second, 0.0f, 10.0f}}, false, meshTo);
        return orders.empty() ? -1.0f : orders.front().x;
    };
    check(firstOrder(look - 1.0f) == look - 1.0f && firstOrder(look + 1.0f) == spacing,
          "follow: a point within LOOKAHEAD_YARDS is ordered, one beyond it waits");
    // Reversed: the opposite link's points walked from the last
    orders.clear();
    std::vector<Vec> const backwardsStored(along.rbegin(), along.rend());
    walk = WalkFollow(start, linkEnd, backwardsStored, true, meshTo);
    check(walk.end == WalkEnd::Arrived && orders.size() >= 2 && orders.front().x < orders[1].x,
          "follow: the opposite link's points, reversed");
    // A stored point off the mesh: the rest of the link goes to the far node, the point is never walked
    Vec const offPoint{spacing * 2.0f, 0.0f, 10.0f};
    orders.clear();
    walk = WalkFollow(start, linkEnd, std::vector<Vec>{offPoint}, false,
                      [&](Vec const& at, Vec const& target)
                      {
                          orders.push_back(target);
                          return answer(target.x == offPoint.x ? PATH_NORMAL | PATH_NOT_USING_PATH : PATH_NORMAL, at,
                                        target);
                      });
    check(walk.end == WalkEnd::Arrived && walk.followMode == TravelWalk::Mode::Fallback && orders.size() == 2 &&
              orders[0].x == offPoint.x && orders[1].x == linkEnd.x && walk.moves == 1 &&
              DirectionOf(walk) == Direction::Ok,
          "follow: a point off the mesh falls back to the far node, unwalked");
    // No path anywhere: the stored point falls back, the far node refuses; nothing is walked, no straight line
    auto const noPath = [&](Vec const& at, Vec const&)
    {
        WalkAnswer one;
        one.result = false;
        one.type = PATH_NOPATH;
        one.beforeLast = at;
        one.last = at;
        one.actualEnd = at;
        return one;
    };
    walk = WalkFollow(start, linkEnd, std::vector<Vec>{offPoint}, false, noPath);
    WalkResult const refusedBack = WalkFollow(linkEnd, start, std::vector<Vec>{offPoint}, true, noPath);
    LinkVerdict const refusedLink = ClassifyLink(walk, &refusedBack, start, linkEnd, false, false);
    check(walk.end == WalkEnd::Refused && walk.followMode == TravelWalk::Mode::Refused && walk.moves == 0 &&
              walk.straightYd == 0.0f && walk.reached.x == start.x && DirectionOf(walk) == Direction::Refused &&
              refusedLink.verdict == Verdict::Dead && DirectionValue("fwd", walk).rfind("fwd=refused ", 0) == 0,
          "follow: no path falls back at a point and refuses at the far node: dead, not a shortcut");
    WalkResult const refusedNodes = WalkFollow(start, linkEnd, std::vector<Vec>{}, false, noPath);
    check(refusedNodes.end == WalkEnd::Refused && refusedNodes.moves == 0, "follow: no path to the far node refuses");
    // A link without stored points walks node to node
    orders.clear();
    walk = WalkFollow(start, linkEnd, std::vector<Vec>{}, false, meshTo);
    check(walk.end == WalkEnd::Arrived && walk.followMode == TravelWalk::Mode::Nodes && orders.size() == 1 &&
              orders[0].x == linkEnd.x,
          "follow: no stored points, node to node");
    // The follower's order rule (G52, GoTo::Carried): a far order whose path gains nothing on it is not carried,
    // so the walk ends refused where it stands (the model before PA7 walked it until stuck)
    walk = WalkFollow(start, linkEnd, std::vector<Vec>{}, false,
                      [&](Vec const& at, Vec const&) { return answer(PATH_INCOMPLETE, at, at); });
    check(walk.end == WalkEnd::Refused && walk.moves == 0 && walk.followMode == TravelWalk::Mode::Refused &&
              DirectionOf(walk) == Direction::Refused,
          "follow (G52): a far order whose path gains nothing is not carried: refused, nothing walked");
    // Within the local range a partial path must end within the follower's reach of the order; a mesh that ends
    // `yards` short of a far node in the local range
    Vec const nearEnd{::GoTo::LOCAL_RANGE_YARDS - 10.0f, 0.0f, 10.0f};
    auto const meshEndsShort = [answer, nearEnd](float yards)
    {
        return [answer, nearEnd, yards](Vec const& at, Vec const&)
        { return answer(PATH_INCOMPLETE, at, Vec{nearEnd.x - yards, 0.0f, 10.0f}); };
    };
    walk = WalkFollow(start, nearEnd, std::vector<Vec>{}, false, meshEndsShort(TravelWalk::REACH_YARDS + 5.0f));
    check(walk.end == WalkEnd::Refused && walk.moves == 0,
          "follow (G52): in the local range a partial path ending beyond REACH_YARDS of the order is refused");
    // The follower's waypoint (G65) and still orders (StillOrder): a mesh ending between WAYPOINT_YARDS and
    // REACH_YARDS short of the far node is carried there, but the bot is not at the waypoint; its orders to the same
    // place move nothing, and the NO_MOTION_STRIKES-th is refused (the first repeat moved the bot from its start)
    float const between = (TravelLegs::WAYPOINT_YARDS + TravelWalk::REACH_YARDS) / 2.0f;
    WalkResult const shortOfNode = WalkFollow(start, nearEnd, std::vector<Vec>{}, false, meshEndsShort(between));
    check(shortOfNode.end == WalkEnd::Refused && Dist3D(shortOfNode.reached, nearEnd) > TravelLegs::WAYPOINT_YARDS &&
              shortOfNode.moves == 1u + TravelWalk::NO_MOTION_STRIKES &&
              shortOfNode.moves < 1u + TravelWalk::NO_PROGRESS_STRIKES,
          "follow (G65, StillOrder): short of the waypoint, the orders that move nothing are refused before stuck");
    check(Dist3D(shortOfNode.reached, nearEnd) <= TravelWalk::REACH_YARDS,
          "mutant killed: arrival at REACH_YARDS would call that walk arrived");
    // The water level (G35): the engine sets the probe on the bed; the walk lands at the surface
    float const surface = 10.0f;
    auto const water = [&](Vec const&) { return surface; };
    auto const swim = [&](Vec const& at, Vec const& target)
    {
        WalkAnswer one = answer(PATH_NORMAL, at, {target.x, target.y, surface - 30.0f});
        LiftToWater(one, water);
        return one;
    };
    WalkResult const swumFollow = WalkFollow(start, linkEnd, std::vector<Vec>{}, false, swim);
    check(swumFollow.end == WalkEnd::Arrived && swumFollow.reached.z == surface,
          "the water level: a move over water lands at the surface, not the bed");
    WalkAnswer high = answer(PATH_NORMAL, start, end);
    LiftToWater(high, [&](Vec const&) { return end.z - 5.0f; });
    check(high.last.z == end.z && high.beforeLast.z == end.z, "the water level never pulls a point down");
    // Water-movement WM8a: a dive's points keep their height, the points on the water are lifted as before, the one
    // where the dive begins too (WM14b: the engine sets it on the bed)
    WalkAnswer dive = answer(PATH_NORMAL, start, {end.x, end.y, surface - 30.0f});
    dive.points = {
        {0.0f, 0.0f, surface - 2.0f}, {4.0f, 0.0f, surface - 3.0f}, {4.0f, 0.0f, surface - 20.0f}, dive.last};
    dive.pointCount = 4;
    dive.beforeLast = dive.points[2];
    WalkAnswer lifted = dive;
    dive.dives = {{1, 3}};
    LiftToWater(dive, water);
    LiftToWater(lifted, water);
    check(dive.last.z == surface - 30.0f && dive.beforeLast.z == surface - 20.0f &&
              dive.points[2].z == surface - 20.0f && dive.points[0].z == surface,
          "the water level leaves a dive's points under water");
    check(dive.points[1].z == surface, "a dive begins at the surface");
    check(lifted.last.z == surface && lifted.points[2].z == surface, "mutant killed: a point of a dive lifted");
    WalkAnswer rise = answer(PATH_NORMAL, start, end);
    rise.points = {{0.0f, 0.0f, surface - 9.0f}, {0.0f, 0.0f, surface - 5.0f}, {0.0f, 0.0f, surface - 3.0f}, end};
    rise.pointCount = 4;
    rise.beforeLast = rise.points[2];
    rise.dives = {{0, 2}};
    LiftToWater(rise, water);
    check(rise.points[0].z == surface - 9.0f && rise.points[1].z == surface - 5.0f && rise.points[2].z == surface &&
              rise.beforeLast.z == surface,
          "a dive from a start under water ends at the surface");

    // Water-movement WM14b: 20 yd of land, 40 yd over a lake, a dive of 7 yd down from it; walked in two orders, the
    // first to the lake's middle, so that the dive's points count on from the first answer's
    Vec const bottom{60.0f, 0.0f, surface - 7.0f};
    auto const onLake = [](Vec const& at) { return at.x > 20.0f && at.x < 60.0f; };
    auto const crossing = [&](Vec const& at, Vec const& target)
    {
        WalkAnswer one = answer(PATH_NORMAL, at, target);
        if (at.x < 30.0f)
            one.points = {at, {18.0f, 0.0f, surface}, {22.0f, 0.0f, surface}, target};
        else
        {
            one.points = {at, {60.0f, 0.0f, surface}, {60.0f, 0.0f, surface - 4.0f}, target};
            one.dives = {{1, 3}};
        }
        one.pointCount = 4;
        CountSwum(one, {}, onLake);
        return one;
    };
    Vec const edge{0.0f, 0.0f, surface};
    Vec const middle{40.0f, 0.0f, surface};
    std::vector<Vec> swumTrace{edge};
    WalkResult swum;
    AddStep(swum, LandMove(edge, middle, crossing(edge, middle), step, &swumTrace), step);
    AddStep(swum, LandMove(middle, bottom, crossing(middle, bottom), step, &swumTrace), step);
    check(std::fabs(swum.swimYd - 40.0f) < 0.01f && std::fabs(swum.diveYd - 7.0f) < 0.01f,
          "swum: 40 yd over the lake and a dive of 7");
    check(swum.dives == PointRanges{{4, 6}} && swumTrace.size() == 7 && swumTrace[4].z == surface &&
              swumTrace[6].z == bottom.z,
          "swum: the dive's points in the trace");
    check(DirectionValue("fwd", swum).find("swim=") == std::string::npos, "swum: not told where it was not counted");
    swum.swumRead = true;
    check(DirectionValue("fwd", swum).find(" swim=40.0 dive=7.0 dives=4-6 walk=") != std::string::npos,
          "swum: the row's words");
    WalkResult dry;
    dry.swumRead = true;
    check(DirectionValue("fwd", dry).find(" swim=0.0 dive=0.0 walk=") != std::string::npos,
          "swum: a dry way says so, an old report says nothing");
    swum.dives.emplace_back(9, 11);
    check(DirectionValue("fwd", swum).find(" dives=4-6+9-11 ") != std::string::npos, "swum: two dives");
    WalkAnswer jump = answer(PATH_NORMAL, start, end);
    jump.points = {{25.0f, 0.0f, surface}, {35.0f, 0.0f, surface}, {45.0f, 0.0f, surface}};
    CountSwum(jump, {{0, 1}}, onLake);
    check(std::fabs(jump.swimYd - 10.0f) < 0.01f, "swum: a jump over water is not swum");
    // The walk model's words
    CheckOptions options;
    check(options.Name() == "v21-follow-40" && !options.SteepExcluded(), "default: steep cost 40");
    auto const named = [](std::vector<std::string> const& words)
    {
        CheckOptions one;
        for (std::string const& word : words)
            if (!IsCheckWord(word) || !TakeCheckWord(word, one))
                return std::string("bad ") + word;
        return one.Name();
    };
    check(named({"mode=follow", "model=v21"}) == "v21-follow-40" && named({"model=v19"}).rfind("bad", 0) == 0 &&
              named({"mode=walk"}).rfind("bad", 0) == 0 && named({"mode=path"}).rfind("bad", 0) == 0,
          "model=v21 and mode=follow are the only values");
    check(named({"steep=excluded"}) == "v21-follow-excluded" && named({"steep=1", "mode=follow"}) == "v21-follow-1" &&
              named({"model=v21", "steep=40"}) == "v21-follow-40" && named({"steep=2.5"}) == "v21-follow-2.5",
          "steep= words");
    check(named({"steep=0"}).rfind("bad", 0) == 0 && named({"steep=-1"}).rfind("bad", 0) == 0 &&
              named({"steep=abc"}).rfind("bad", 0) == 0 && named({"steep="}).rfind("bad", 0) == 0 &&
              named({"steep=4x"}).rfind("bad", 0) == 0 && named({"mode=pathx"}).rfind("bad", 0) == 0 &&
              named({"model=v19"}).rfind("bad", 0) == 0,
          "bad values are refused");
    check(named({"areas=all"}) == "v21-follow-40-areas" && named({"areas=default"}) == "v21-follow-40" &&
              named({"areas=lava"}).rfind("bad", 0) == 0 && named({"areas="}).rfind("bad", 0) == 0 &&
              IsCheckWord("areas=all") && CheckOptions{}.AreasOption() == "default",
          "areas= word");
    check(AreaBit(0x01) == 0 && AreaBit(0x08) == 0 && AreaBit(0x10) == 0 && AreaBit(0x02) == AREA_LAVA &&
              AreaBit(0x04) == AREA_SLIME && AreaBit(0x20) == AREA_FATIGUE && AreaBit(0x40) == AREA_OTHER &&
              AreasWord(AREA_FATIGUE | AREA_LAVA) == "fatigue+lava" && AreasWord(0) == "-",
          "area bits and words");
    check(!IsCheckWord("all") && !IsCheckWord("571") && !IsCheckWord("C:/x/pairs.txt") && IsCheckWord("model=v21") &&
              IsCheckWord("mode=path"),
          "only the three words are taken");

    // The report
    MapCounts a;
    a.mapId = 571;
    a.links = 6;
    a.byClass[static_cast<int>(Verdict::Ok)] = 1;
    a.byClass[static_cast<int>(Verdict::ReverseOnly)] = 1;
    a.byClass[static_cast<int>(Verdict::EndOffMesh)] = 1;
    a.byClass[static_cast<int>(Verdict::Dead)] = 1;
    a.byClass[static_cast<int>(Verdict::Shortcut)] = 1;
    a.byClass[static_cast<int>(Verdict::Capped)] = 1;
    a.nodes = 2;
    a.offMesh = 2;
    a.offMesh4 = 1;
    MapCounts b;
    b.mapId = 0;
    b.links = 2;
    b.byClass[static_cast<int>(Verdict::Ok)] = 2;
    b.chained = 1;
    b.nodes = 2;
    check(a.Broken() == 4 && b.Broken() == 0,
          "broken = reverse-only + end-off-mesh + dead + shortcut; capped is not broken");
    std::vector<std::string> rows = {Line("nodes.offmesh", NodeKey(571, 1, 1, 1), "1.5"),
                                     Line("links.class", LinkKey(fromKey, toKey), "dead fwd=stuck")};
    std::vector<std::string> const lines = ReportLines({a, b}, rows);
    check(std::is_sorted(lines.begin(), lines.end()), "report sorted");
    auto const has = [&](std::string const& line)
    { return std::find(lines.begin(), lines.end(), line) != lines.end(); };
    check(has("3\tlinks.checked\tall\t8") && has("3\tlinks.checked\t0\t2") && has("3\tlinks.checked\t571\t6"),
          "links.checked per map and in total");
    check(has("3\tlinks.class.ok\tall\t3") && has("3\tlinks.class.capped\t571\t1") &&
              has("3\tlinks.class.reverse-only\tall\t1") && has("3\tlinks.class.end-off-mesh\t571\t1") &&
              has("3\tlinks.class.dead\tall\t1") && has("3\tlinks.class.shortcut\t571\t1") &&
              has("3\tlinks.class.shortcut\t0\t0") && has("3\tlinks.chained\tall\t1"),
          "class counts");
    check(has("3\tnodes.class.offmesh\tall\t2") && has("3\tnodes.class.offmesh4\tall\t1") &&
              has("3\tnodes.checked\tall\t4"),
          "node counts");
    check(has("3\tstatus\t-\tfail"), "status fails with a non-ok link or an off-mesh node");
    check(has(rows[0]) && has(rows[1]), "rows kept");
    MapCounts clean = b;
    clean.offMesh = 3;  // nodes between 1 and 4 yd off the mesh do not fail the status
    std::vector<std::string> const passing = ReportLines({clean}, {});
    check(std::find(passing.begin(), passing.end(), "3\tstatus\t-\tpass") != passing.end(),
          "status passes with only ok links and no node over 4 yd");
    MapCounts onlyShortcut = b;
    onlyShortcut.links = 3;
    onlyShortcut.byClass[static_cast<int>(Verdict::Shortcut)] = 1;
    std::vector<std::string> const failing = ReportLines({onlyShortcut}, {});
    check(std::find(failing.begin(), failing.end(), "3\tstatus\t-\tfail") != failing.end(),
          "a shortcut link fails the status");
    MapCounts withNoPath = b;
    withNoPath.links = 3;
    withNoPath.byClass[static_cast<int>(Verdict::NoPath)] = 1;
    std::vector<std::string> const noPathLines = ReportLines({withNoPath}, {});
    check(
        withNoPath.Broken() == 0 &&
            std::find(noPathLines.begin(), noPathLines.end(), "3\tlinks.class.no-path\tall\t1") != noPathLines.end() &&
            std::find(noPathLines.begin(), noPathLines.end(), "3\tstatus\t-\tpass") != noPathLines.end(),
        "no-path: counted apart, not broken");
    check(std::string(VerdictWord(Verdict::NoPath)) == "no-path", "no-path word");
    check(has("3\tlinks.class.no-path\tall\t0"), "every report counts no-path");
    a.Add(b);
    check(a.links == 8 && a.byClass[static_cast<int>(Verdict::Ok)] == 3, "counts add");
    std::string const summary = SummaryLine("map 571", a);
    check(summary.find("8 links: 3 ok (1 chained), 1 reverse-only, 1 end-off-mesh, 1 dead, 1 shortcut, 1 capped, "
                       "0 no-path") != std::string::npos,
          "summary line");
    std::cout << "  " << summary << "\n";

    std::cout << "route-check-selftest: " << (checks - failures) << "/" << checks << " passed\n";
    return failures ? 1 : 0;
}
