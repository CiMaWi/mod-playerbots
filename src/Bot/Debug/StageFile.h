/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STAGEFILE_H
#define _PLAYERBOT_STAGEFILE_H

#include <cstdint>
#include <istream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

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
}  // namespace StageFile

#endif
