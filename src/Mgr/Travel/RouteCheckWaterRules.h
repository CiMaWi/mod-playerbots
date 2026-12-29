/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROUTECHECKWATERRULES_H
#define PLAYERBOTS_ROUTECHECKWATERRULES_H

// Pure rules of `playerbots route check water` (water movement, WM5): no core headers, so the selftest
// (tests/route-check-water-selftest.cpp) compiles them alone. What is asked of the server about a map tile's water
// boxes and how its answers are judged; why the builder left a cell out is the hub's to say
// (tools/nav/water-boxes.js why).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace RouteCheckWaterRules
{
constexpr std::uint32_t POINTS = 2000;     // inside and, apart from them, outside, per tile
constexpr std::uint32_t LINES = 500;       // open lines per tile
constexpr std::uint32_t LINE_TRIES = 200;  // attempts per open line before the tile gives up
constexpr int LINE_REACH_CELLS = 40;       // the other end of a line, along x and y
constexpr int LINE_REACH_LEVELS = 10;      // and up or down
constexpr int OUTSIDE_PAD = 4;             // cells above and below the tile's boxes that outside points reach
constexpr float GROUND_STEP = 0.5f;        // yards between two samples of a line's ground
constexpr float GROUND_DEPTH = 1.0f;       // yards the far side of the ground may be reached
constexpr std::uint32_t LIQUID_WATER = 0x01;
constexpr std::uint32_t LIQUID_OCEAN = 0x02;
constexpr std::uint32_t LIQUID_DARK = 0x10;  // fatigue water

using Cell = std::array<std::int32_t, 3>;
using Offset = std::array<float, 3>;

struct CellBox
{
    Cell min{};
    Cell max{};  // not in the box
};

// The server's water: its liquid at a point is water or ocean, no fatigue water, and lies above the point
inline bool Wet(std::uint32_t flags, float level, float z)
{
    return (flags & (LIQUID_WATER | LIQUID_OCEAN)) && !(flags & LIQUID_DARK) && level > z;
}

inline std::uint64_t Volume(CellBox const& box)
{
    return static_cast<std::uint64_t>(box.max[0] - box.min[0]) * static_cast<std::uint64_t>(box.max[1] - box.min[1]) *
           static_cast<std::uint64_t>(box.max[2] - box.min[2]);
}

// The same numbers for the same seed on every build: no std distribution
inline std::int32_t Between(std::mt19937& rng, std::int32_t low, std::int32_t end)
{
    return end <= low ? low : low + static_cast<std::int32_t>(rng() % static_cast<std::uint32_t>(end - low));
}

// Running sums of the boxes' volumes, for a draw that takes every cell alike
inline std::vector<std::uint64_t> Volumes(std::vector<CellBox> const& boxes)
{
    std::vector<std::uint64_t> sums;
    sums.reserve(boxes.size());
    std::uint64_t sum = 0;
    for (CellBox const& box : boxes)
        sums.push_back(sum += Volume(box));
    return sums;
}

inline std::size_t PickBox(std::mt19937& rng, std::vector<std::uint64_t> const& sums)
{
    std::uint64_t const high = rng();
    std::uint64_t const value = ((high << 32) | rng()) % sums.back();
    return static_cast<std::size_t>(std::upper_bound(sums.begin(), sums.end(), value) - sums.begin());
}

inline Cell PickCell(std::mt19937& rng, CellBox const& box)
{
    Cell cell{};
    for (int k = 0; k < 3; ++k)
        cell[k] = Between(rng, box.min[k], box.max[k]);
    return cell;
}

// The six shifts of one cell a blocked line is tried again with: a wall it passes by no more than that does not count
inline std::array<Offset, 6> Shifts(float side, float height)
{
    return {{{side, 0.0f, 0.0f},
             {-side, 0.0f, 0.0f},
             {0.0f, side, 0.0f},
             {0.0f, -side, 0.0f},
             {0.0f, 0.0f, height},
             {0.0f, 0.0f, -height}}};
}

// The four offsets of a swimmer's body around a line a -> b: left, right (level, across it), up, down
inline std::array<Offset, 4> BodyOffsets(Offset const& a, Offset const& b, float radius)
{
    float const dx = b[0] - a[0];
    float const dy = b[1] - a[1];
    float const flat = std::sqrt(dx * dx + dy * dy);
    float const sx = flat > 0.0f ? -dy / flat * radius : radius;
    float const sy = flat > 0.0f ? dx / flat * radius : 0.0f;
    return {{{sx, sy, 0.0f}, {-sx, -sy, 0.0f}, {0.0f, 0.0f, radius}, {0.0f, 0.0f, -radius}}};
}

// A line's height over the terrain at one sample; a hole has none
struct GroundSample
{
    bool hole{false};
    float above{0.0f};
};

// How far a line gets on the other side of the terrain than where most of it runs, between two holes. A line under the
// terrain all along is legal (caves, rooms).
inline float GroundDepth(std::vector<GroundSample> const& samples)
{
    float worst = 0.0f;
    std::size_t over = 0;
    std::size_t under = 0;
    float highest = 0.0f;
    float lowest = 0.0f;
    auto const close = [&]()
    {
        if (over && under)
            worst = std::max(worst, over < under ? highest : under < over ? -lowest : std::min(highest, -lowest));
        over = under = 0;
        highest = lowest = 0.0f;
    };
    for (GroundSample const& sample : samples)
    {
        if (sample.hole)
        {
            close();
            continue;
        }
        if (sample.above > 0.0f)
        {
            ++over;
            highest = std::max(highest, sample.above);
        }
        else if (sample.above < 0.0f)
        {
            ++under;
            lowest = std::min(lowest, sample.above);
        }
    }
    close();
    return worst;
}

enum class Kind : std::uint8_t
{
    Run,
    Line,
    Status,
    Stop,
    Usage
};

struct Request
{
    Kind kind{Kind::Usage};
    std::string path;  // the folder of the box files, or the file of lines
    std::vector<std::string> tiles;
    std::uint32_t seed{1};
};

inline bool IsTile(std::string const& word)
{
    return word.size() == 7 && std::all_of(word.begin(), word.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// `status`, `stop`, `line <file>`, or `<folder> <MMMXXYY>... [seed=N]`
inline Request ParseRequest(std::string const& args)
{
    std::istringstream in(args);
    std::vector<std::string> words;
    for (std::string word; in >> word;)
        words.push_back(word);
    Request request;
    if (words.empty())
        return request;
    if (words.size() == 1 && words[0] == "status")
        request.kind = Kind::Status;
    else if (words.size() == 1 && words[0] == "stop")
        request.kind = Kind::Stop;
    else if (words[0] == "line")
    {
        if (words.size() == 2)
        {
            request.kind = Kind::Line;
            request.path = words[1];
        }
    }
    else
    {
        request.path = words[0];
        for (std::size_t i = 1; i < words.size(); ++i)
        {
            if (words[i].rfind("seed=", 0) == 0)
                request.seed = static_cast<std::uint32_t>(std::strtoul(words[i].c_str() + 5, nullptr, 10));
            else if (IsTile(words[i]))
                request.tiles.push_back(words[i]);
            else
                return Request();
        }
        if (!request.tiles.empty())
            request.kind = Kind::Run;
    }
    return request;
}

struct Leg
{
    std::uint32_t mapId{0};
    Offset from{};
    Offset to{};
};

// `map x1 y1 z1 x2 y2 z2`; a `#` line is none
inline bool ParseLeg(std::string const& line, Leg& out)
{
    std::istringstream in(line);
    Leg leg;
    if (!(in >> leg.mapId >> leg.from[0] >> leg.from[1] >> leg.from[2] >> leg.to[0] >> leg.to[1] >> leg.to[2]))
        return false;
    out = leg;
    return true;
}

struct Counts
{
    std::uint32_t inside{0};
    std::uint32_t insideDry{0};  // a disagreement
    std::uint32_t outside{0};
    std::uint32_t outsideWet{0};  // a disagreement
    std::uint32_t lines{0};
    std::uint32_t wall{0};    // blocked, and with every shift
    std::uint32_t grazed{0};  // blocked, a shift clear
    std::uint32_t ground{0};
    std::uint32_t liquidInsideDry{0};  // the same two asked of Map::GetLiquidData
    std::uint32_t liquidOutsideWet{0};

    void Add(Counts const& other)
    {
        inside += other.inside;
        insideDry += other.insideDry;
        outside += other.outside;
        outsideWet += other.outsideWet;
        lines += other.lines;
        wall += other.wall;
        grazed += other.grazed;
        ground += other.ground;
        liquidInsideDry += other.liquidInsideDry;
        liquidOutsideWet += other.liquidOutsideWet;
    }
};

inline std::string SummaryLine(std::string const& name, Counts const& counts)
{
    return name + ": inside " + std::to_string(counts.inside) + " (dry " + std::to_string(counts.insideDry) +
           "), outside " + std::to_string(counts.outside) + " (wet " + std::to_string(counts.outsideWet) + "), lines " +
           std::to_string(counts.lines) + " (wall " + std::to_string(counts.wall) + ", grazed " +
           std::to_string(counts.grazed) + ", ground " + std::to_string(counts.ground) +
           "); GetLiquidData: inside dry " + std::to_string(counts.liquidInsideDry) + ", outside wet " +
           std::to_string(counts.liquidOutsideWet);
}

inline std::string Yards(float value)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", value);
    return text;
}

// The server's two answers at one point
struct Answer
{
    std::uint32_t flags{0};
    float level{0.0f};
    float floorZ{0.0f};
    std::uint32_t liquidStatus{0};  // Map::GetLiquidData's
    std::uint32_t liquidFlags{0};
    float liquidLevel{0.0f};
};

// tile, `in` or `out`, x y z, box (-1 none), flags, level, floorZ, GetLiquidData's status, flags and level
inline std::string PointRow(std::string const& tile, bool inside, Offset const& at, std::int64_t box,
                            Answer const& answer)
{
    return tile + (inside ? "\tin\t" : "\tout\t") + Yards(at[0]) + "\t" + Yards(at[1]) + "\t" + Yards(at[2]) + "\t" +
           std::to_string(box) + "\t" + std::to_string(answer.flags) + "\t" + Yards(answer.level) + "\t" +
           Yards(answer.floorZ) + "\t" + std::to_string(answer.liquidStatus) + "\t" +
           std::to_string(answer.liquidFlags) + "\t" + Yards(answer.liquidLevel);
}

// tile, `line`, the two ends, yards, `wall` or `ground`, the depth under or over the ground
inline std::string LineRow(std::string const& tile, Offset const& a, Offset const& b, float yards, bool wall,
                           float depth)
{
    return tile + "\tline\t" + Yards(a[0]) + "\t" + Yards(a[1]) + "\t" + Yards(a[2]) + "\t" + Yards(b[0]) + "\t" +
           Yards(b[1]) + "\t" + Yards(b[2]) + "\t" + Yards(yards) + "\t" + (wall ? "wall" : "ground") + "\t" +
           Yards(depth);
}
}  // namespace RouteCheckWaterRules

#endif
