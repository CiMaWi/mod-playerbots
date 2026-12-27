/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the scripted mover's course and readings (awareness-2 AS1; RedirectRules.h): the line, the zig-zag
// and the circle, the bot's place on a course (never back), the lead rule against the fastest mount, and what each
// reading counts: the achieved interval, the latency of a turning order, the time-weighted yards off the course and
// the stops while the bot should move.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Awareness tests/awareness-redirect-selftest.cpp

#include <cmath>
#include <cstdio>
#include <string>

#include "RedirectRules.h"

namespace
{
using namespace RedirectRules;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

bool Near(float a, float b, float within = 0.01f) { return std::fabs(a - b) <= within; }
bool Near(Point a, Point b, float within = 0.01f) { return Near(a.x, b.x, within) && Near(a.y, b.y, within); }

void Courses()
{
    Course const line = Line({100.0f, 50.0f}, 0.0f, 60.0f);
    Check(Near(line.Length(), 60.0f), "line: its length");
    Check(Near(PointAt(line, 10.0f, false), {110.0f, 50.0f}), "line: a point along it");
    Check(Near(PointAt(line, 70.0f, false), {160.0f, 50.0f}), "line: past the end is the end when it stands");
    Check(Near(PointAt(line, 70.0f, true), {170.0f, 50.0f}), "line: past the end goes on when it keeps moving");
    Check(Near(PointAt(line, -5.0f, false), {100.0f, 50.0f}), "line: before the start is the start");

    Course const zigzag = Zigzag({0.0f, 0.0f}, 0.0f, 70.0f, ZIGZAG_LEG_YD);
    float const side = ZIGZAG_LEG_YD * std::sin(ZIGZAG_TURN);
    Check(zigzag.points.size() == 5 && Near(zigzag.Length(), 4.0f * ZIGZAG_LEG_YD),
          "zigzag: as many legs as cover the yards along the axis (70 yd: 4 legs of 25 yd)");
    Check(Near(zigzag.points[1], {side, side}) && Near(zigzag.points[2], {2.0f * side, 0.0f}) &&
              Near(zigzag.points[3], {3.0f * side, side}),
          "zigzag: the first leg to the left, the next back to the axis, by turns");
    Check(Near(AngleBetween(zigzag.points[1] - zigzag.points[0], zigzag.points[2] - zigzag.points[1]), PI / 2.0f),
          "zigzag: corners of 90 degrees");
    Check(ZIGZAG_LEG_YD > 2.0f * LEAD_YD, "zigzag: a leg is longer than twice the lead");
    Check(Zigzag({0.0f, 0.0f}, 0.0f, 1.0f, ZIGZAG_LEG_YD).points.size() == 2, "zigzag: at least one leg");

    Course const places = MakeCourse({{0.0f, 0.0f}, {10.0f, 0.0f}, {10.0f, 10.0f}});
    Check(Near(places.Length(), 20.0f) && Near(PointAt(places, 15.0f, false), {10.0f, 5.0f}),
          "places: the legs between the places");
    Check(Near(PointAt(places, 25.0f, true), {10.0f, 15.0f}), "places: kept moving on the last leg's line");
}

void Progress()
{
    Course const line = Line({0.0f, 0.0f}, 0.0f, 60.0f);
    Fix fix = Project(line, {5.0f, 2.0f}, 0.0f, PROGRESS_WINDOW_YD, false);
    Check(Near(fix.along, 5.0f) && Near(fix.off, 2.0f), "place: along the line and the yards off it");
    fix = Project(line, {5.0f, 0.0f}, 10.0f, PROGRESS_WINDOW_YD, false);
    Check(Near(fix.along, 10.0f) && Near(fix.off, 5.0f), "place: never back from the last");
    fix = Project(line, {50.0f, 0.0f}, 0.0f, PROGRESS_WINDOW_YD, false);
    Check(Near(fix.along, PROGRESS_WINDOW_YD), "place: at most the window ahead of the last");
    fix = Project(line, {70.0f, 1.0f}, 55.0f, PROGRESS_WINDOW_YD, true);
    Check(Near(fix.along, 70.0f) && Near(fix.off, 1.0f), "place: past the end on the kept line");
    fix = Project(line, {70.0f, 0.0f}, 55.0f, PROGRESS_WINDOW_YD, false);
    Check(Near(fix.along, 60.0f) && Near(fix.off, 10.0f), "place: past the end of a standing course is its end");

    // A bot that cut the zig-zag's first corner is nearer the second leg
    Course const zigzag = Zigzag({0.0f, 0.0f}, 0.0f, 70.0f, ZIGZAG_LEG_YD);
    Point const corner = zigzag.points[1];
    Point const cut = corner + Point{1.5f, -2.5f};
    fix = Project(zigzag, cut, 20.0f, PROGRESS_WINDOW_YD, false);
    Check(fix.along > ZIGZAG_LEG_YD && fix.off < 2.5f, "place: a cut corner counts on the next leg");
    Point const lead = PointAt(zigzag, fix.along + LEAD_YD, false);
    Check(Near(Project(zigzag, lead, fix.along, PROGRESS_WINDOW_YD, false).off, 0.0f),
          "lead: the order's point lies on the course");
}

void Circle()
{
    Point const centre{0.0f, 0.0f};
    Point const target = CircleTarget(centre, {10.0f, 0.0f}, 10.0f, 10.0f * PI / 2.0f);
    Check(Near(target, {0.0f, 10.0f}), "circle: the lead's arc ahead, counterclockwise");
    Check(Near(Length(CircleTarget(centre, {3.0f, 0.0f}, 15.0f, LEAD_YD)), 15.0f),
          "circle: a bot inside the circle is sent back onto it");
    Check(Near(CircleOff(centre, {12.0f, 0.0f}, 10.0f), 2.0f) && Near(CircleOff(centre, {0.0f, 7.0f}, 10.0f), 3.0f),
          "circle: the yards off it, outside or inside");
    Check(Near(AngleStep(3.0f, -3.0f), 2.0f * PI - 6.0f) && Near(AngleStep(-3.0f, 3.0f), 6.0f - 2.0f * PI) &&
              Near(AngleStep(0.5f, 1.0f), 0.5f),
          "circle: the angle walked wraps around");
}

void Lead()
{
    float constexpr EPIC_MOUNT_YD_S = 14.0f;
    float constexpr SLOWEST_INTERVAL_S = 0.8f;
    Check(LEAD_YD >= EPIC_MOUNT_YD_S * SLOWEST_INTERVAL_S,
          "lead: on a straight course an epic mount reaches no order's point within 800 ms");
}

void CountReadings()
{
    Readings r;
    r.Update(5, 5, {0.0f, 0.0f}, 4.0f, true);
    Check(r.stops == 0 && r.offMs == 0, "readings: nothing counts before the first order");

    r.Order(0, {}, {1.0f, 0.0f}, true);
    Check(r.orders == 1 && r.turns == 0 && r.intervals == 0,
          "order: the first has no interval, a standing bot no turn");
    r.Order(100, {1.0f, 0.0f}, {1.0f, 0.0f}, true);
    Check(r.turns == 0 && r.intervals == 1, "order: straight on is no turn");
    r.Order(250, {1.0f, 0.0f}, {0.0f, 1.0f}, true);
    Check(r.turns == 1 && r.pending, "order: a new direction is a turn");
    r.Order(260, {1.0f, 0.0f}, {0.0f, 1.0f}, false);
    Check(r.refused == 1 && r.orders == 3 && r.lastOrderMs == 250 && r.pending, "order: a refused one changes nothing");
    Check(r.MeanInterval() == 125 && r.intervalMax == 150, "interval: mean and longest between accepted orders");

    r.Update(260, 10, {0.07f, 0.0f}, 1.0f, true);
    Check(r.pending && r.turnsSeen == 0, "latency: a step along the old line is no turn yet");
    r.Update(290, 30, {0.02f, 0.06f}, 3.0f, true);
    Check(!r.pending && r.turnsSeen == 1 && r.MeanLatency() == 40 && r.latencyMax == 40,
          "latency: the first step nearer the new direction ends it");
    Check(Near(r.MeanOff(), 2.5f) && Near(r.offMax, 3.0f), "off: weighted by each update's time, and the most");

    r.Order(300, {0.0f, 1.0f}, {1.0f, 0.0f}, true);
    r.Order(400, {0.0f, 1.0f}, {0.0f, 1.0f}, true);
    Check(r.turns == 2 && r.turnsSeen == 1 && !r.pending, "latency: a turn the next order overtakes is not seen");

    r.Update(410, 10, {0.0f, 0.0f}, 0.0f, true);
    r.Update(420, 10, {0.0f, 0.005f}, 0.0f, true);
    r.Update(430, 10, {0.0f, 0.07f}, 0.0f, true);
    r.Update(440, 10, {0.0f, 0.0f}, 0.0f, true);
    Check(r.stops == 2 && r.stoodMs == 30, "stops: runs of standing updates, and their time");
    r.Update(450, 10, {0.0f, 0.0f}, 0.0f, false);
    r.Update(460, 10, {0.0f, 0.0f}, 0.0f, true);
    Check(r.stops == 3 && r.stoodMs == 40, "stops: none while the bot should not move (the course's end)");
    r.Update(460, 0, {0.0f, 0.0f}, 9.0f, true);
    Check(r.stops == 3 && r.offMax < 9.0f, "stops: an update with no time counts nothing");
}

void JumpsAndBends()
{
    Readings r;
    r.speed = 7.0f;
    r.Order(0, {}, {1.0f, 0.0f}, true);
    r.Update(50, 50, {0.35f, 0.0f}, 0.0f, true);
    r.Update(100, 50, {0.35f, 0.0f}, 0.0f, true);
    Check(r.jumps == 0 && Near(r.jumpMax, 0.0f) && Near(r.bendMax, 0.0f), "jump, bend: none on a steady run");
    r.Update(400, 300, {0.35f, 0.0f}, 0.0f, true);
    r.Update(450, 50, {2.1f, 0.0f}, 0.0f, true);
    Check(r.jumps == 0 && Near(r.jumpMax, 1.75f), "jump: the way of a slow update, made in the next one, is none");
    r.Update(500, 50, {0.0f, 0.35f}, 0.0f, true);
    Check(Near(r.bendMax, PI / 2.0f), "bend: a corner turned at once");
    r.Update(550, 50, {-1.8f, 0.0f}, 0.0f, true);
    Check(r.jumps == 1, "jump: back to where an order began");
}
}  // namespace

int main()
{
    Courses();
    Progress();
    Circle();
    Lead();
    CountReadings();
    JumpsAndBends();
    std::printf("awareness-redirect: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
