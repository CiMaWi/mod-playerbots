/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STAGEFILE_H
#define _PLAYERBOT_STAGEFILE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <istream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "SceneFormat.h"

// The stage's case file (awareness-4 AU40/AU41): `<store>/stage/<list>.txt`, written by the hub's
// `tools/awareness/scene.js stage <list>`. Player-free, so a selftest reads it (tests/stage-file-selftest.cpp).
//   case <name> <map> <x> <y> <z> <o> <level> <hp%> <mounted 0|1> <goalx|-> <goaly|-> <goalz|-> <t ms> <source> [...]
//   unit <entry> <level> <x> <y> <z> <o> <motion> <wander> <homex> <homey> <homez>   (unit 0: the creature that held)
//   track <unit-index> <dt-ms> <x> <y> <z>                                            (its places after T)
// Words after a line's known fields are left for later versions; an empty line or one starting with # is skipped.
namespace StageFile
{
constexpr std::uint32_t NORTHREND_MAP = 571;
constexpr std::size_t LIST_NAME_MAX = 48;

struct TrackPoint
{
    std::uint32_t dtMs = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Unit
{
    std::uint32_t entry = 0;
    std::uint32_t level = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float o = 0.0f;
    std::string motion;
    float wander = 0.0f;
    float homeX = 0.0f;
    float homeY = 0.0f;
    float homeZ = 0.0f;
    std::vector<TrackPoint> track;
};

struct Case
{
    std::string name;
    std::uint32_t map = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float o = 0.0f;
    std::uint32_t level = 0;
    std::uint32_t healthPct = 100;
    bool mounted = false;
    bool hasGoal = false;
    float goalX = 0.0f;
    float goalY = 0.0f;
    float goalZ = 0.0f;
    std::uint64_t tMs = 0;
    std::string source;
    std::vector<Unit> units;
};

struct Parsed
{
    std::vector<Case> cases;
    // "line N: why"; a list with a fault is not staged
    std::vector<std::string> faults;
};

// A list's name as the hub writes it: lower-case letters, digits and '-', at most LIST_NAME_MAX (no path)
inline bool IsListName(std::string_view name)
{
    if (name.empty() || name.size() > LIST_NAME_MAX)
        return false;
    for (char const c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    return true;
}

namespace Detail
{
template <class T>
inline bool Read(std::istringstream& in, T& out)
{
    return static_cast<bool>(in >> out);
}

// A goal coordinate or "-" (the frame had no goal)
inline bool ReadGoal(std::istringstream& in, float& out, bool& present)
{
    std::string word;
    if (!(in >> word))
        return false;
    if (word == "-")
    {
        present = false;
        return true;
    }
    std::istringstream number(word);
    return static_cast<bool>(number >> out);
}
}  // namespace Detail

inline Parsed Parse(std::istream& file)
{
    Parsed parsed;
    std::string line;
    std::uint32_t number = 0;
    auto fault = [&parsed, &number](std::string const& why)
    { parsed.faults.push_back("line " + std::to_string(number) + ": " + why); };
    while (std::getline(file, line))
    {
        ++number;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;

        std::istringstream in(line);
        std::string kind;
        in >> kind;
        if (kind == "case")
        {
            Case c;
            std::uint32_t mounted = 0;
            bool gx = true;
            bool gy = true;
            bool gz = true;
            if (!(Detail::Read(in, c.name) && Detail::Read(in, c.map) && Detail::Read(in, c.x) &&
                  Detail::Read(in, c.y) && Detail::Read(in, c.z) && Detail::Read(in, c.o) &&
                  Detail::Read(in, c.level) && Detail::Read(in, c.healthPct) && Detail::Read(in, mounted) &&
                  Detail::ReadGoal(in, c.goalX, gx) && Detail::ReadGoal(in, c.goalY, gy) &&
                  Detail::ReadGoal(in, c.goalZ, gz) && Detail::Read(in, c.tMs) && Detail::Read(in, c.source)))
            {
                fault("a case line needs 14 fields");
                continue;
            }
            if (!c.level || c.level > 80 || !c.healthPct || c.healthPct > 100 || mounted > 1)
            {
                fault("a case's level, health or mounted is out of range");
                continue;
            }
            c.mounted = mounted == 1;
            c.hasGoal = gx && gy && gz;
            parsed.cases.push_back(std::move(c));
        }
        else if (kind == "unit")
        {
            Unit u;
            if (!(Detail::Read(in, u.entry) && Detail::Read(in, u.level) && Detail::Read(in, u.x) &&
                  Detail::Read(in, u.y) && Detail::Read(in, u.z) && Detail::Read(in, u.o) &&
                  Detail::Read(in, u.motion) && Detail::Read(in, u.wander) && Detail::Read(in, u.homeX) &&
                  Detail::Read(in, u.homeY) && Detail::Read(in, u.homeZ)))
                fault("a unit line needs 11 fields");
            else if (parsed.cases.empty())
                fault("a unit line before any case");
            else if (!u.entry || !u.level || u.level > 83)
                fault("a unit's entry or level is out of range");
            else
                parsed.cases.back().units.push_back(std::move(u));
        }
        else if (kind == "track")
        {
            std::uint32_t index = 0;
            TrackPoint point;
            if (!(Detail::Read(in, index) && Detail::Read(in, point.dtMs) && Detail::Read(in, point.x) &&
                  Detail::Read(in, point.y) && Detail::Read(in, point.z)))
                fault("a track line needs 5 fields");
            else if (parsed.cases.empty() || index >= parsed.cases.back().units.size())
                fault("a track line names no unit of its case");
            else
            {
                std::vector<TrackPoint>& track = parsed.cases.back().units[index].track;
                if (!track.empty() && point.dtMs < track.back().dtMs)
                    fault("a unit's track goes back in time");
                else
                    track.push_back(point);
            }
        }
        else
            fault("unknown line kind '" + kind + "'");
    }
    return parsed;
}

// The sealed rule (hub AGENTS.md): a case in an instance or in Northrend is staged only when the user said yes
inline bool NeedsYes(std::uint32_t map, bool instanceable) { return instanceable || map == NORTHREND_MAP; }

// The run's rules (awareness-4 AU42): the first step, the goal, the case's map, a try's end, the copies' record, the
// goal's direction and the try's file and result line
constexpr float RELEASE_YARDS = 0.5f;
constexpr float ARRIVE_YARDS = 3.0f;
// The pace of a recorded leg is kept within a walk's and a run's bounds (yards per second)
constexpr float PACE_MIN = 1.0f;
constexpr float PACE_MAX = 14.0f;

inline float Flat(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }

// The player's first step: more than half a yard (flat) from where it stood when the copies were placed
inline bool Released(float fromX, float fromY, float x, float y) { return Flat(fromX, fromY, x, y) > RELEASE_YARDS; }

// At the case's goal: within 3 yd flat (as the hub's trailStats); a case without a goal never arrives
inline bool Arrived(Case const& c, float x, float y)
{
    return c.hasGoal && Flat(c.goalX, c.goalY, x, y) <= ARRIVE_YARDS;
}

// A placed case stays on its map and instance: a player that left them (hearth, teleport, summon, battleground) ends
// the stage, its copies removed on the case's map
inline bool LeftCase(std::uint32_t caseMap, std::uint32_t caseInstance, std::uint32_t map, std::uint32_t instance)
{
    return map != caseMap || instance != caseInstance;
}

enum class End
{
    None,
    Arrived,
    Done,
    Died,
    Logout,
    Skip
};

inline char const* EndWord(End end)
{
    switch (end)
    {
        case End::Arrived:
            return "arrived";
        case End::Done:
            return "done";
        case End::Died:
            return "died";
        case End::Logout:
            return "logout";
        case End::Skip:
            return "skip";
        default:
            return "none";
    }
}

// The world tick's end of a released try: death first (its frame is the point), then the goal
inline End TickEnd(bool alive, bool arrived)
{
    if (!alive)
        return End::Died;
    return arrived ? End::Arrived : End::None;
}

// The index past a copy's track points due `elapsedMs` after the release (T is the release): from `next` on, every
// point whose time has come; the copy moves to the last of them, so a slow tick skips points and does not lag
inline std::size_t DuePast(std::vector<TrackPoint> const& track, std::size_t next, std::uint64_t elapsedMs)
{
    while (next < track.size() && track[next].dtMs <= elapsedMs)
        ++next;
    return next;
}

// The case's record ends at its last track point: a copy stands or follows its places until then
inline std::uint32_t RecordEndMs(Case const& c)
{
    std::uint32_t end = 0;
    for (Unit const& unit : c.units)
        if (!unit.track.empty())
            end = std::max(end, unit.track.back().dtMs);
    return end;
}

// The recorded pace of a leg (yards per second), between a walk's and a run's
inline float Pace(float fromX, float fromY, float fromZ, std::uint32_t fromMs, TrackPoint const& to)
{
    float const yards = std::hypot(std::hypot(to.x - fromX, to.y - fromY), to.z - fromZ);
    float const seconds = to.dtMs > fromMs ? static_cast<float>(to.dtMs - fromMs) / 1000.0f : 0.0f;
    if (seconds <= 0.0f)
        return PACE_MAX;
    return std::clamp(yards / seconds, PACE_MIN, PACE_MAX);
}

// The goal's direction from the player in eight words (the map's x is north, y west)
inline char const* Compass(float fromX, float fromY, float toX, float toY)
{
    static char const* const words[] = {"north", "north-east", "east", "south-east",
                                        "south", "south-west", "west", "north-west"};
    float const north = toX - fromX;
    float const east = fromY - toY;
    if (north == 0.0f && east == 0.0f)
        return "here";
    float degrees = std::atan2(east, north) * 57.29578f;
    if (degrees < 0.0f)
        degrees += 360.0f;
    return words[static_cast<std::size_t>((degrees + 22.5f) / 45.0f) % 8];
}

// A try's file: "<utc>-<ms>-stage-<list>-<case>-<try>.jsonl"; the milliseconds keep two tries of one second (the same
// case after a list was loaded again) apart, since the writer renames over a target of the same name
inline std::string TryFileName(std::uint64_t ms, std::string_view list, std::string_view caseName,
                               std::uint32_t tryNumber)
{
    std::string millis = std::to_string(ms % 1000);
    millis.insert(millis.begin(), 3 - millis.size(), '0');
    return SceneFormat::UtcStamp(ms) + "-" + millis + "-stage-" + SceneFormat::SafeName(list) + "-" +
           SceneFormat::SafeName(caseName) + "-" + std::to_string(tryNumber) + ".jsonl";
}

namespace Detail
{
inline std::string JsonText(std::string_view text)
{
    std::string out = "\"";
    for (char const c : text)
    {
        if (c == '"' || c == '\\')
        {
            out.push_back('\\');
            out.push_back(c);
        }
        else if (static_cast<unsigned char>(c) >= 0x20)
            out.push_back(c);
    }
    return out + "\"";
}
}  // namespace Detail

struct Result
{
    std::string list;
    std::string caseName;
    std::uint32_t tryNumber = 0;
    End end = End::None;
    // From the placement to the first step; negative: no step
    std::int64_t firstMoveMs = -1;
    // From the placement to the end
    std::uint64_t ms = 0;
    // The try's scene file; empty: nothing recorded (no step, or another recording ran)
    std::string file;
    std::string source;
    std::uint64_t tMs = 0;
};

// One line of `<list>-results.jsonl`
inline std::string ResultLine(Result const& r)
{
    return "{\"list\":" + Detail::JsonText(r.list) + ",\"case\":" + Detail::JsonText(r.caseName) +
           ",\"try\":" + std::to_string(r.tryNumber) + ",\"end\":\"" + EndWord(r.end) +
           "\",\"firstMoveMs\":" + (r.firstMoveMs < 0 ? std::string("null") : std::to_string(r.firstMoveMs)) +
           ",\"ms\":" + std::to_string(r.ms) + ",\"file\":" + (r.file.empty() ? "null" : Detail::JsonText(r.file)) +
           ",\"source\":" + Detail::JsonText(r.source) + ",\"t\":" + std::to_string(r.tMs) + "}";
}
}  // namespace StageFile

#endif
