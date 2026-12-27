/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_REDIRECTRULES_H
#define PLAYERBOTS_REDIRECTRULES_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

// The scripted mover's course and readings (`playerbots aw redirect`, awareness-2 AS1; AwarenessRedirect.h), free of
// the game: what each reading means is defined here and proven by tests/awareness-redirect-selftest.cpp.
// Each order points LEAD_YD along the course ahead of the bot's place on it (the circle: that arc ahead of its angle
// around the creature), whatever the interval: on a straight course a bot reaches no order's point before the next
// order up to a run speed of LEAD_YD per interval (15 yd/s at 800 ms), so a stop between orders there is the
// replacement's, not the course's end. At a zig-zag's 90 degree corner the point lies as near as LEAD_YD / sqrt 2
// (8.5 yd) in a straight line, so a fast bot can reach it early there.
namespace RedirectRules
{
constexpr float PI = 3.14159265358979f;
constexpr float LEAD_YD = 12.0f;
// A zig-zag's legs turn ZIGZAG_TURN off its axis, by turns (corners of 90 degrees); a leg is longer than twice the
// lead, so an order points along one leg for most of it
constexpr float ZIGZAG_LEG_YD = 25.0f;
constexpr float ZIGZAG_TURN = PI / 4.0f;
// An order turns when its direction lies this far from the bot's travel; only a turning order has a latency
constexpr float TURN_MIN = 2.0f * PI / 180.0f;
// An update in which the bot moved less stands
constexpr float STOP_YD = 0.01f;
// A step longer than the bot runs in its update and the one before it (the clock and the spline's time part by an
// update where the server hitches) by this much is a jump
constexpr float JUMP_YD = 1.0f;
// A step this long shows its direction
constexpr float BEND_STEP_YD = 0.05f;
// The progress on the course is sought this far ahead of the last (never back)
constexpr float PROGRESS_WINDOW_YD = 3.0f * LEAD_YD;

struct Point
{
    float x = 0.0f;
    float y = 0.0f;
};

inline Point operator-(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
inline Point operator+(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
inline Point operator*(Point a, float k) { return {a.x * k, a.y * k}; }
inline float Dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
inline float Length(Point a) { return std::hypot(a.x, a.y); }
inline Point Unit(Point a)
{
    float const length = Length(a);
    return length > 0.0f ? a * (1.0f / length) : Point{};
}
inline Point Towards(float angle) { return {std::cos(angle), std::sin(angle)}; }

// The angle between two directions (0 to PI); PI where either is no direction
inline float AngleBetween(Point a, Point b)
{
    float const lengths = Length(a) * Length(b);
    if (lengths <= 0.0f)
        return PI;
    return std::acos(std::clamp(Dot(a, b) / lengths, -1.0f, 1.0f));
}

// An angle's change from one to the next, wrapped to (-PI, PI]
inline float AngleStep(float from, float to)
{
    float step = std::fmod(to - from, 2.0f * PI);
    if (step > PI)
        step -= 2.0f * PI;
    else if (step <= -PI)
        step += 2.0f * PI;
    return step;
}

// A course of straight legs; at[i] is the way along it to points[i]
struct Course
{
    std::vector<Point> points;
    std::vector<float> at;

    float Length() const { return at.empty() ? 0.0f : at.back(); }
};

inline Course MakeCourse(std::vector<Point> points)
{
    Course course;
    course.points = std::move(points);
    float along = 0.0f;
    for (size_t i = 0; i < course.points.size(); ++i)
    {
        if (i)
            along += RedirectRules::Length(course.points[i] - course.points[i - 1]);
        course.at.push_back(along);
    }
    return course;
}

inline Course Line(Point start, float angle, float yards)
{
    return MakeCourse({start, start + Towards(angle) * yards});
}

// Legs of `leg` yards at ZIGZAG_TURN off the axis, the first to the left, as many as cover `yards` along the axis
inline Course Zigzag(Point start, float angle, float yards, float leg)
{
    float const ahead = leg * std::cos(ZIGZAG_TURN);
    int const legs = std::max(1, static_cast<int>(std::lround(yards / ahead)));
    std::vector<Point> points{start};
    for (int i = 0; i < legs; ++i)
        points.push_back(points.back() + Towards(angle + (i % 2 ? -ZIGZAG_TURN : ZIGZAG_TURN)) * leg);
    return MakeCourse(std::move(points));
}

// The course's point `along` yards from its start; past the end on the last leg's line when beyond, else the end
inline Point PointAt(Course const& course, float along, bool beyond)
{
    if (course.points.empty())
        return {};
    if (course.points.size() == 1 || along <= 0.0f)
        return course.points.front();
    for (size_t i = 1; i < course.points.size(); ++i)
    {
        bool const last = i + 1 == course.points.size();
        if (along > course.at[i] && !(last && beyond))
            continue;
        if (!beyond && along >= course.at[i])
            return course.points[i];
        Point const leg = course.points[i] - course.points[i - 1];
        return course.points[i - 1] + Unit(leg) * (along - course.at[i - 1]);
    }
    return course.points.back();
}

// The bot's place on the course: the way along it (from `from` on, at most `window` further) and its yards off it
struct Fix
{
    float along = 0.0f;
    float off = 0.0f;
};

inline Fix Project(Course const& course, Point bot, float from, float window, bool beyond)
{
    Fix best{from, RedirectRules::Length(bot - PointAt(course, from, beyond))};
    for (size_t i = 1; i < course.points.size(); ++i)
    {
        bool const last = i + 1 == course.points.size();
        float const begin = std::max(course.at[i - 1], from);
        float const end = last && beyond ? from + window : std::min(course.at[i], from + window);
        if (begin > end)
            continue;
        Point const leg = course.points[i] - course.points[i - 1];
        float const along = std::clamp(course.at[i - 1] + Dot(bot - course.points[i - 1], Unit(leg)), begin, end);
        float const off = RedirectRules::Length(bot - PointAt(course, along, beyond));
        if (off < best.off)
            best = {along, off};
    }
    return best;
}

// The circle's order: the point `lead` yards of arc ahead of the bot's angle around the centre, counterclockwise
inline Point CircleTarget(Point centre, Point bot, float radius, float lead)
{
    Point const from = bot - centre;
    float const angle = Length(from) > 0.0f ? std::atan2(from.y, from.x) : 0.0f;
    return centre + Towards(angle + lead / radius) * radius;
}

inline float CircleOff(Point centre, Point bot, float radius) { return std::fabs(Length(bot - centre) - radius); }

// The four readings of one run, fed by the mover at each order and each update (the clock in ms)
struct Readings
{
    std::uint32_t orders = 0, refused = 0;
    // the achieved time between two orders
    std::uint32_t intervals = 0, intervalMax = 0;
    std::uint64_t intervalSum = 0;
    // latency: from a turning order to the first update whose step lies nearer the new direction than the old;
    // a turn the next order overtakes is counted, not seen
    std::uint32_t turns = 0, turnsSeen = 0, latencyMax = 0;
    std::uint64_t latencySum = 0;
    // yards off the course, weighted by the time of each update
    double offSum = 0.0;
    std::uint64_t offMs = 0;
    float offMax = 0.0f;
    // stops: runs of updates in which the bot stood while it should move
    std::uint32_t stops = 0;
    std::uint64_t stoodMs = 0;
    // jumps (JUMP_YD), the most yards beyond the run of an update, and the largest turn from one step to the next
    float speed = 0.0f;  // the bot's; 0: no jump is looked for
    std::uint32_t jumps = 0, lastElapsed = 0;
    float jumpMax = 0.0f;
    float bendMax = 0.0f;
    Point lastStep;

    bool ordered = false, pending = false, standing = false;
    std::uint32_t lastOrderMs = 0, pendingMs = 0;
    Point oldDirection, newDirection;

    // An order at `now` towards `direction`, the bot travelling along `travel` (no direction: standing); refused: the
    // move call said no, the next update tries again
    void Order(std::uint32_t now, Point travel, Point direction, bool accepted)
    {
        if (!accepted)
        {
            ++refused;
            return;
        }
        if (ordered)
        {
            std::uint32_t const interval = now - lastOrderMs;
            ++intervals;
            intervalSum += interval;
            intervalMax = std::max(intervalMax, interval);
        }
        ++orders;
        ordered = true;
        lastOrderMs = now;
        pending = Length(travel) > 0.0f && Length(direction) > 0.0f && AngleBetween(travel, direction) >= TURN_MIN;
        if (!pending)
            return;
        ++turns;
        pendingMs = now;
        oldDirection = travel;
        newDirection = direction;
    }

    // An update at `now`, `elapsed` ms after the last, in which the bot moved by `step` and stands `off` yards off the
    // course; moving: the bot should move (an order under way that is not the course's last)
    void Update(std::uint32_t now, std::uint32_t elapsed, Point step, float off, bool moving)
    {
        if (!ordered || !elapsed)
            return;
        offSum += static_cast<double>(off) * elapsed;
        offMs += elapsed;
        offMax = std::max(offMax, off);

        float const over = Length(step) - speed * static_cast<float>(elapsed) / 1000.0f;
        if (speed > 0.0f && lastElapsed)
        {
            jumpMax = std::max(jumpMax, over);
            jumps += over - speed * static_cast<float>(lastElapsed) / 1000.0f > JUMP_YD ? 1 : 0;
        }
        lastElapsed = elapsed;
        if (Length(step) >= BEND_STEP_YD)
        {
            if (Length(lastStep) > 0.0f)
                bendMax = std::max(bendMax, AngleBetween(lastStep, step));
            lastStep = step;
        }

        bool const stood = Length(step) < STOP_YD;
        if (moving && stood)
        {
            stops += standing ? 0 : 1;
            stoodMs += elapsed;
        }
        standing = moving && stood;

        if (pending && !stood && AngleBetween(step, newDirection) < AngleBetween(step, oldDirection))
        {
            std::uint32_t const latency = now - pendingMs;
            ++turnsSeen;
            latencySum += latency;
            latencyMax = std::max(latencyMax, latency);
            pending = false;
        }
    }

    std::uint32_t MeanInterval() const { return intervals ? static_cast<std::uint32_t>(intervalSum / intervals) : 0; }
    std::uint32_t MeanLatency() const { return turnsSeen ? static_cast<std::uint32_t>(latencySum / turnsSeen) : 0; }
    float MeanOff() const { return offMs ? static_cast<float>(offSum / static_cast<double>(offMs)) : 0.0f; }
};
}  // namespace RedirectRules

#endif
