/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NATURALPATHCHECKS_H
#define PLAYERBOTS_NATURALPATHCHECKS_H

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "NaturalPath.h"

// tests/tactics-selftest, suite path: the numbers by skill, the offset draws, wandering paths (bounded,
// ends kept, refused points dropped, short paths straight, straightness by skill), curves, edges, hops, strafes,
// timing and walking
template <typename Check>
void RunPathChecks(Check&& check)
{
    PathConfig config;
    config.Enable = true;
    auto const attributesAt = [](uint8 ability, uint8 style)
    {
        BotAttributeValues values;
        for (uint32 index = 0; index < BOT_ATTRIBUTE_COUNT; ++index)
            values.Value[index] = index >= BOT_ABILITY_COUNT ? style : ability;

        return values;
    };
    auto const paramsAt = [&](uint8 skill) { return ComputePathParams(skill, attributesAt(skill, 50), 1.0f, config); };
    auto const within = [](float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; };

    // The numbers by skill
    PathParams const p1 = paramsAt(1);
    PathParams const p99 = paramsAt(99);
    PathParams const p0 = ComputePathParams(0, attributesAt(0, 50), 1.0f, config);
    check(within(p1.OffsetYards, 1.5f, 1e-4f) && within(p99.OffsetYards, 0.4f, 1e-4f),
          "the wander runs from OffsetYardsAtSkill1 (1.5) to OffsetYardsAtSkill99 (0.4)");
    check(within(p0.OffsetYards, p99.OffsetYards, 1e-5f) && p0.Strafe && p0.Hops, "skill 0 is full ability");
    check(!p1.Strafe && !paramsAt(49).Strafe && paramsAt(50).Strafe && !paramsAt(59).Hops && paramsAt(60).Hops,
          "strafes from StrafeFromSkill (50), hops from HopsFromSkill (60)");
    check(paramsAt(50).StrafeEveryMs == 4000 && p99.StrafeEveryMs == 1500 && paramsAt(60).HopEveryMs == 12000 &&
              p99.HopEveryMs == 5000,
          "the intervals run from their FromSkill values to their skill-99 values");
    PathParams const keen = ComputePathParams(80, attributesAt(80, 99), 1.0f, config);
    PathParams const calm = ComputePathParams(80, attributesAt(80, 1), 1.0f, config);
    PathParams const p80 = paramsAt(80);
    check(keen.StrafeEveryMs < p80.StrafeEveryMs && calm.StrafeEveryMs > p80.StrafeEveryMs &&
              keen.HopEveryMs < p80.HopEveryMs && calm.HopEveryMs > p80.HopEveryMs,
          "style varies the rates (Caution the strafes, Aggression the hops)");

    // The offset draws
    {
        float smallest = 1e9f;
        float largest = 0.0f;
        double sum = 0.0;
        uint32 left = 0;
        uint32 const draws = 20000;
        for (uint32 index = 0; index < draws; ++index)
        {
            float const offset = PathOffsetDraw(1.5f, config.OffsetSigmaPct, SplitMix64(index + 1));
            smallest = std::min(smallest, std::fabs(offset));
            largest = std::max(largest, std::fabs(offset));
            sum += std::fabs(offset);
            left += offset > 0.0f ? 1 : 0;
        }

        check(largest <= 1.5f * PATH_MAX_OFFSET_SHARE + 1e-4f && smallest >= 1.5f * PATH_MIN_OFFSET_SHARE - 1e-4f,
              "offset draws are bounded (0.25 to 2 amplitudes)");
        check(within(static_cast<float>(sum / draws), 1.5f, 0.15f), "offset draws average the amplitude");
        check(left > draws * 45 / 100 && left < draws * 55 / 100, "offset draws go to both sides");
    }

    // Wandering paths on open ground: a smoothed mmap path (a point every 4 yards) and a bare one (no interior point)
    auto const line = [](float length, float step)
    {
        std::vector<PathVec> points;
        for (float x = 0.0f; x < length - 0.01f; x += step)
            points.push_back(PathVec{x, 0.0f, 0.0f});

        points.push_back(PathVec{length, 0.0f, 0.0f});
        return points;
    };
    auto const always = [](PathVec const&, PathVec&) { return true; };
    auto const never = [](PathVec const&, PathVec&) { return false; };
    auto const open = [](PathVec const&, PathVec const&) { return true; };
    auto const farthest = [](std::vector<PathVec> const& points)
    {
        float worst = 0.0f;
        for (PathVec const& point : points)
            worst = std::max(worst, std::fabs(point.Y));

        return worst;
    };
    auto const sameEnds = [](std::vector<PathVec> const& a, std::vector<PathVec> const& b)
    {
        return !a.empty() && !b.empty() && PathDistance2d(a.front(), b.front()) < 1e-5f &&
               PathDistance2d(a.back(), b.back()) < 1e-5f;
    };
    std::vector<PathVec> const run = line(40.0f, 4.0f);
    std::vector<PathVec> const bare = line(40.0f, 40.0f);
    {
        bool ends = true;
        bool bounded = true;
        bool moved = true;
        for (uint64 seed = 1; seed <= 200; ++seed)
            for (std::vector<PathVec> const* path : {&run, &bare})
            {
                PathShape const shape = ShapeNaturalPath(*path, p1, config, seed, false, always, open);
                ends = ends && sameEnds(shape.Points, *path);
                bounded = bounded && farthest(shape.Points) <= p1.OffsetYards * PATH_MAX_OFFSET_SHARE + 1e-3f;
                moved = moved && shape.Changed && shape.Offsets > 0;
            }

        check(ends, "a wandering path keeps its start and its destination");
        check(bounded, "offsets are bounded (at most 2 amplitudes from the path)");
        check(moved, "interior points (and anchors on a bare open-ground path) are moved sideways");
    }
    {
        PathShape const a = ShapeNaturalPath(run, p1, config, 77, false, always, open);
        PathShape const b = ShapeNaturalPath(run, p1, config, 77, false, always, open);
        PathShape const c = ShapeNaturalPath(run, p1, config, 78, false, always, open);
        bool same = a.Points.size() == b.Points.size();
        for (size_t index = 0; same && index < a.Points.size(); ++index)
            same = PathDistance2d(a.Points[index], b.Points[index]) < 1e-6f;

        bool differs = a.Points.size() != c.Points.size();
        for (size_t index = 0; !differs && index < a.Points.size(); ++index)
            differs = PathDistance2d(a.Points[index], c.Points[index]) > 1e-3f;

        check(same && differs, "the wander is a function of its seed (same seed same path, another seed another)");
    }
    {
        auto const straightness = [&](PathParams const& params)
        {
            double sum = 0.0;
            for (uint64 seed = 1; seed <= 200; ++seed)
            {
                PathShape const shape = ShapeNaturalPath(run, params, config, seed, false, always, open);
                sum += 40.0 / PathLength2d(shape.Points);
            }

            return static_cast<float>(sum / 200.0);
        };
        float const low = straightness(p1);
        float const high = straightness(p99);
        check(low >= 0.90f && low <= 0.99f,
              "straightness at skill 1 in the human band (0.90-0.99): " + std::to_string(low));
        check(high > low && high >= 0.99f,
              "straightness rises with skill (skill 99 at least 0.99): " + std::to_string(high));
    }
    {
        std::vector<PathVec> const shortPath = line(10.0f, 4.0f);
        PathShape const shape = ShapeNaturalPath(shortPath, p1, config, 5, false, always, open);
        check(!shape.Changed && shape.Points.size() == shortPath.size(),
              "a path shorter than MinLegYards stays straight");
        PathConfig off = config;
        off.OffsetsEnable = false;
        check(!ShapeNaturalPath(run, p1, off, 5, false, always, open).Changed, "Offsets.Enable 0 leaves the path");
    }

    // Refused points: a wall right of the path refuses every point moved there; a corner the checks refuse stays
    {
        auto const wall = [](PathVec const&, PathVec& to) { return to.Y <= 0.2f; };
        bool kept = true;
        uint32 dropped = 0;
        bool counted = true;
        for (uint64 seed = 1; seed <= 100; ++seed)
        {
            PathShape const shape = ShapeNaturalPath(bare, p1, config, seed, false, wall, open);
            kept = kept && farthest(shape.Points) <= p1.OffsetYards * PATH_MAX_OFFSET_SHARE + 1e-3f;
            for (PathVec const& point : shape.Points)
                kept = kept && point.Y <= 0.2f + 1e-4f;

            dropped += shape.Dropped;
            counted = counted && (!shape.Changed || shape.Points.size() == 2 + shape.Offsets);
        }

        check(kept && dropped > 0, "refused points are dropped (no point beyond the wall)");
        check(counted, "a refused anchor point is left out of the path");
        std::vector<PathVec> corner = line(20.0f, 4.0f);
        for (float y = 4.0f; y <= 20.0f; y += 4.0f)
            corner.push_back(PathVec{20.0f, y, 0.0f});

        PathShape const shape = ShapeNaturalPath(corner, p1, config, 9, false, never, open);
        check(!shape.Changed && shape.Points.size() == corner.size() && shape.Dropped > 0,
              "refused path points stay where the mmap put them");
    }

    // A pillar between two moved points: the leg is blocked, the later point is dropped (also with curves off)
    {
        float const lateral = PATH_MIN_MOVE_YARDS * 0.5f;
        auto const pillar = [lateral](PathVec const& a, PathVec const& b)
        { return !(std::fabs(a.Y) > lateral && std::fabs(b.Y) > lateral); };
        bool twoMoved = false;
        bool blocked = false;
        bool clean = true;
        bool counted = true;
        for (uint64 seed = 1; seed <= 100; ++seed)
        {
            PathShape const unblocked = ShapeNaturalPath(run, p1, config, seed, false, always, open);
            for (size_t index = 1; index < unblocked.Points.size(); ++index)
                twoMoved = twoMoved || !pillar(unblocked.Points[index - 1], unblocked.Points[index]);

            PathShape const shape = ShapeNaturalPath(run, p1, config, seed, false, always, pillar);
            blocked = blocked || shape.Offsets < unblocked.Offsets;
            counted = counted && shape.Offsets + shape.Dropped == unblocked.Offsets + unblocked.Dropped;
            for (size_t index = 1; index < shape.Points.size(); ++index)
                clean = clean && pillar(shape.Points[index - 1], shape.Points[index]);
        }

        check(twoMoved && blocked, "the pillar test meets two moved points in a row and drops one");
        check(clean && counted, "no kept leg between two moved points crosses the pillar; dropped points are counted");
    }

    // Curves
    {
        PathShape const polyline = ShapeNaturalPath(run, p1, config, 21, false, always, open);
        PathShape const curve = ShapeNaturalPath(run, p1, config, 21, true, always, open);
        bool through = true;
        for (PathVec const& point : polyline.Points)
        {
            bool found = false;
            for (PathVec const& sample : curve.Points)
                found = found || PathDistance2d(point, sample) < 1e-5f;

            through = through && found;
        }

        check(curve.Curved && curve.Points.size() > polyline.Points.size() && curve.Points.size() <= PATH_MAX_POINTS,
              "curves add samples on open ground");
        check(through && sameEnds(curve.Points, run), "a curve passes through the wandering points");
        check(farthest(curve.Points) <= p1.OffsetYards * 2.5f, "a curve stays near the path (2.5 amplitudes)");
        auto const shut = [](PathVec const&, PathVec const&) { return false; };
        PathShape const walled = ShapeNaturalPath(run, p1, config, 21, true, always, shut);
        check(!walled.Curved && walled.Points.size() == polyline.Points.size(), "no curve where a ray is blocked");
        uint32 calls = 0;
        auto const countCalls = [&calls](PathVec const&, PathVec&)
        {
            ++calls;
            return true;
        };
        ShapeNaturalPath(run, p1, config, 21, false, countCalls, open);
        uint32 const offsetCalls = calls;
        calls = 0;
        auto const refuseSample = [&calls, offsetCalls](PathVec const&, PathVec&) { return ++calls <= offsetCalls; };
        PathShape const refused = ShapeNaturalPath(run, p1, config, 21, true, refuseSample, open);
        check(!refused.Curved && refused.Offsets == polyline.Offsets, "a refused curve sample leaves the polyline");
        std::vector<PathVec> corner = line(20.0f, 4.0f);
        for (float y = 4.0f; y <= 20.0f; y += 4.0f)
            corner.push_back(PathVec{20.0f, y, 0.0f});

        check(!ShapeNaturalPath(corner, p1, config, 21, true, always, open).Curved, "no curve round a sharp corner");
    }

    // Edges
    auto const flat = [](float, float, float, float& z)
    {
        z = 0.0f;
        return true;
    };
    auto const cliff = [](float x, float, float, float& z)
    {
        z = x > 5.0f ? -10.0f : 0.0f;
        return true;
    };
    auto const voidGround = [](float, float, float, float&) { return false; };
    check(PathEdgeClear(PathVec{}, 8.0f, PATH_EDGE_DIRECTIONS, 2, PATH_EDGE_DROP, flat) &&
              !PathEdgeClear(PathVec{}, 8.0f, PATH_EDGE_DIRECTIONS, 2, PATH_EDGE_DROP, cliff) &&
              PathEdgeClear(PathVec{-10.0f, 0.0f, 0.0f}, 8.0f, PATH_EDGE_DIRECTIONS, 2, PATH_EDGE_DROP, cliff) &&
              !PathEdgeClear(PathVec{}, 8.0f, PATH_EDGE_DIRECTIONS, 2, PATH_EDGE_DROP, voidGround),
          "edge probes find a drop within the radius and no ground at all");

    // Hops
    {
        auto const clearRay = [](PathVec const&, PathVec const&) { return true; };
        auto const blockedRay = [](PathVec const&, PathVec const&) { return false; };
        std::vector<PathVec> const chase = line(20.0f, 20.0f);
        PathHop const hop = PlanNaturalHop(chase, 7.0f, config, flat, clearRay);
        check(hop.Ok() && within(hop.Yards, 4.9f, 1e-3f) && hop.Yards <= config.HopsMaxLegYards && hop.AirMs == 700 &&
                  within(hop.Land.X, 4.9f, 1e-3f) && within(hop.Land.Y, 0.0f, 1e-4f),
              "a hop on flat ground: run speed x 0.7 s along the leg, at most MaxLegYards");
        float const apex = hop.SpeedZ * hop.SpeedZ / (2.0f * PATH_GRAVITY);
        check(apex > 0.8f && apex < 1.6f, "a hop's apex is a jump's height (0.8-1.6 yd): " + std::to_string(apex));
        check(PlanNaturalHop(line(30.0f, 30.0f), 14.0f, config, flat, clearRay).Yards <= config.HopsMaxLegYards,
              "a fast runner's hop is capped at MaxLegYards");
        auto const slope = [](float x, float, float, float& z)
        {
            z = 0.3f * x;
            return true;
        };
        auto const cliffAhead = [](float x, float, float, float& z)
        {
            z = x > 10.0f ? -10.0f : 0.0f;
            return true;
        };
        auto const cliffBehind = [](float x, float, float, float& z)
        {
            z = x < -3.0f ? -10.0f : 0.0f;
            return true;
        };
        check(PlanNaturalHop(chase, 7.0f, config, slope, clearRay).Why == PathHopWhy::Slope, "no hop on a slope");
        check(PlanNaturalHop(chase, 7.0f, config, cliffAhead, clearRay).Why == PathHopWhy::Edge &&
                  PlanNaturalHop(chase, 7.0f, config, cliffBehind, clearRay).Why == PathHopWhy::Edge,
              "no hop within EdgeYards of an edge (ahead of the landing or behind the take-off)");
        check(PlanNaturalHop(chase, 7.0f, config, voidGround, clearRay).Why == PathHopWhy::Slope,
              "no hop where the ground is missing");
        check(PlanNaturalHop(chase, 7.0f, config, flat, blockedRay).Why == PathHopWhy::Arc, "no hop through a wall");
        std::vector<PathVec> const stub{PathVec{0.0f, 0.0f, 0.0f}, PathVec{3.0f, 0.0f, 0.0f},
                                        PathVec{20.0f, 0.0f, 0.0f}};
        check(PlanNaturalHop(line(8.0f, 8.0f), 7.0f, config, flat, clearRay).Why == PathHopWhy::Short &&
                  PlanNaturalHop(stub, 7.0f, config, flat, clearRay).Why == PathHopWhy::Short,
              "no hop on a short run or a short first leg");
        check(!PathHopCastGapOk(10000, 12999) && PathHopCastGapOk(10000, 13000) && PathHopCastGapOk(0, 500),
              "no hop within 3 s of a cast");
    }

    // Timing: the first check schedules, then about one event per interval
    {
        uint32 due = 0;
        uint32 events = 0;
        bool first = PathDueNow(due, 1000, 5000, 3);
        for (uint32 now = 1100; now <= 121000; now += 100)
            if (PathDueNow(due, now, 5000, SplitMix64(now)))
            {
                ++events;
                due = PathNextDueMs(now, 5000, SplitMix64(now + 7));
            }

        check(!first && events >= 19 && events <= 29,
              "a 5 s interval gives 19-29 events in 120 s (first check schedules): " + std::to_string(events));
    }

    // Strafes
    {
        PathVec const self{0.0f, 0.0f, 0.0f};
        PathVec const target{20.0f, 0.0f, 0.0f};
        bool square = true;
        uint32 switches = 0;
        int32 side = 0;
        for (uint64 index = 1; index <= 1000; ++index)
        {
            PathStrafe const strafe = PlanNaturalStrafe(self, target, config, side, SplitMix64(index));
            square = square && within(strafe.End.X, 0.0f, 1e-3f) && strafe.Yards >= 2.0f && strafe.Yards <= 4.0f &&
                     within(std::fabs(strafe.End.Y), strafe.Yards, 1e-3f) &&
                     std::fabs(PathDistance2d(strafe.End, target) - 20.0f) < 0.5f;
            switches += side != 0 && strafe.Side != side ? 1 : 0;
            side = strafe.Side;
        }

        check(square, "a strafe is 2-4 yd square to the line to the target");
        check(switches >= 520 && switches <= 680,
              "strafes switch sides about 60 % of the time: " + std::to_string(switches));
        check(PathStrafeAllowed(p99, false, false, 20.0f, 30.0f) &&
                  !PathStrafeAllowed(p99, true, false, 20.0f, 30.0f) &&
                  !PathStrafeAllowed(p99, false, true, 20.0f, 30.0f) &&
                  !PathStrafeAllowed(p99, false, false, 5.0f, 30.0f) &&
                  !PathStrafeAllowed(p99, false, false, 45.0f, 30.0f) &&
                  !PathStrafeAllowed(p1, false, false, 20.0f, 30.0f),
              "no strafe while casting, moving, in melee range, out of range or below StrafeFromSkill");
    }

    // Walking
    {
        PathConfig walk = config;
        walk.WalkEnable = true;
        check(PathWalkLeg(walk, false, 4.0f) && !PathWalkLeg(walk, true, 4.0f) && !PathWalkLeg(walk, false, 10.0f) &&
                  !PathWalkLeg(walk, false, 1.0f) && !PathWalkLeg(config, false, 4.0f),
              "walking on short legs out of combat only (Walk.Enable)");
    }
}

#endif
