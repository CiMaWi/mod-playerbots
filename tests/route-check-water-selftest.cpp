/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of `route check water`'s rules (RouteCheckWaterRules.h, water movement WM5): what the server's water
// is, the draws, the ground under a line, the words of the command and the rows. The server's answers are proven on a
// lab. Usage: route-check-water-selftest
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "RouteCheckWaterRules.h"

using namespace RouteCheckWaterRules;

namespace
{
std::vector<GroundSample> Samples(std::vector<float> const& above, std::vector<std::size_t> const& holes = {})
{
    std::vector<GroundSample> samples;
    for (std::size_t i = 0; i < above.size(); ++i)
        samples.push_back({std::find(holes.begin(), holes.end(), i) != holes.end(), above[i]});
    return samples;
}

std::size_t Columns(std::string const& line)
{
    return static_cast<std::size_t>(std::count(line.begin(), line.end(), '\t')) + 1;
}
}  // namespace

int main()
{
    int passed = 0;
    int failed = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        if (ok)
            ++passed;
        else
        {
            ++failed;
            std::cout << "FAIL: " << what << "\n";
        }
    };

    check(Wet(LIQUID_WATER, 10.0f, 9.0f) && Wet(LIQUID_OCEAN, 10.0f, 9.0f), "water and ocean above are water");
    check(!Wet(LIQUID_WATER, 10.0f, 10.0f), "a point at the level is dry");
    check(!Wet(0x04, 10.0f, 9.0f) && !Wet(0x08, 10.0f, 9.0f), "magma and slime are none");
    check(!Wet(LIQUID_OCEAN | LIQUID_DARK, 10.0f, 9.0f), "fatigue water is none");
    check(!Wet(0, 10.0f, 9.0f), "no liquid is dry");

    // the draws: the same seed the same points, every cell of a box reached, none outside, by volume
    std::vector<CellBox> const boxes = {{{0, 0, 0}, {1, 1, 1}}, {{10, 10, -5}, {13, 13, 4}}};
    auto const sums = Volumes(boxes);
    check(sums.size() == 2 && sums[0] == 1 && sums[1] == 1 + 81, "volumes summed");
    std::mt19937 one(7);
    std::mt19937 two(7);
    bool same = true;
    bool inside = true;
    std::uint32_t small = 0;
    for (int i = 0; i < 8000; ++i)
    {
        std::size_t const box = PickBox(one, sums);
        Cell const cell = PickCell(one, boxes[box]);
        same = same && PickBox(two, sums) == box && PickCell(two, boxes[box]) == cell;
        small += box == 0;
        for (int k = 0; k < 3; ++k)
            inside = inside && cell[k] >= boxes[box].min[k] && cell[k] < boxes[box].max[k];
    }
    check(same, "a seed gives the same draws");
    check(inside, "a drawn cell lies in its box");
    check(small > 40 && small < 180, "boxes drawn by volume (1 of 82): " + std::to_string(small));

    check(Shifts(2.0f, 1.0f)[0][0] == 2.0f && Shifts(2.0f, 1.0f)[5][2] == -1.0f, "shifts of one cell");
    auto const body = BodyOffsets({0.0f, 0.0f, 0.0f}, {10.0f, 0.0f, 5.0f}, 0.5f);
    check(std::fabs(body[0][1] - 0.5f) < 1e-6f && body[0][0] == 0.0f && body[1][1] == -body[0][1] &&
              body[2][2] == 0.5f && body[3][2] == -0.5f,
          "the body's offsets lie across the line");
    check(BodyOffsets({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 5.0f}, 0.5f)[0][0] == 0.5f, "a line straight up has sides");

    check(GroundDepth(Samples({3, 3, 3})) == 0.0f, "over the ground");
    check(GroundDepth(Samples({-3, -30, -3})) == 0.0f, "under the ground all along is legal");
    check(GroundDepth(Samples({3, 3, 3, -2, 3})) == 2.0f, "a dip under the ground");
    check(GroundDepth(Samples({-3, -3, -3, 0.5f})) == 0.5f, "a rise out of the ground");
    check(GroundDepth(Samples({3, 3, 0, -5, -5}, {2})) == 0.0f, "through a hole is no crossing");
    check(GroundDepth(Samples({3, -2, 3, 0, 3}, {3})) == 2.0f, "a crossing before a hole counts");

    Request request = ParseRequest("C:/x/wm5 0011831 0483332 seed=9");
    check(request.kind == Kind::Run && request.path == "C:/x/wm5" && request.tiles.size() == 2 && request.seed == 9,
          "a run");
    check(ParseRequest("status").kind == Kind::Status && ParseRequest(" stop ").kind == Kind::Stop, "status and stop");
    check(ParseRequest("line C:/x/l.txt").kind == Kind::Line, "a file of lines");
    check(ParseRequest("").kind == Kind::Usage && ParseRequest("C:/x").kind == Kind::Usage &&
              ParseRequest("C:/x 11831").kind == Kind::Usage && ParseRequest("line").kind == Kind::Usage,
          "what is no call");

    Leg leg;
    check(ParseLeg("1 7075.8 437.3 -21.3 7080 440 -22\r", leg) && leg.mapId == 1 && leg.to[2] == -22.0f, "a leg");
    check(!ParseLeg("# 1 2 3 4 5 6 7", leg) && !ParseLeg("1 2 3", leg), "what is no leg");

    Answer answer;
    check(Columns(PointRow("0011831", true, {1.0f, 2.0f, 3.0f}, 4, answer)) == 12, "a point's columns");
    check(Columns(LineRow("0011831", {}, {}, 1.0f, true, 0.0f)) == 11, "a line's columns");
    Counts counts;
    counts.inside = 2;
    Counts total;
    total.Add(counts);
    total.Add(counts);
    check(SummaryLine("t", total).rfind("t: inside 4 (dry 0)", 0) == 0, "the summary");

    std::cout << "route-check-water: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
