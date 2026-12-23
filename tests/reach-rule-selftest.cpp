/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the one "within reach" rule (map chunks MC24): PlayerbotAI::InReach composes ReachRule::Decide from
// the object's world state, its map, whether the bot updates in a chunk task, and ReachCounter::Far, whose cell rule
// is ChunkGrid::Default::Far. Positions are turned into search cells as GridDefines.h's ComputeCellCoord does.

#include <cmath>
#include <cstdio>
#include <string>

#include "ChunkGrid.h"
#include "ReachRule.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

// GridDefines.h: SIZE_OF_GRIDS 533.3333, MAX_NUMBER_OF_CELLS 8, CENTER_GRID_CELL_ID 256
constexpr double CellYards = 533.3333 / 8.0;
constexpr int CenterCell = 256;

int CellOf(double coordinate)
{
    double const offset = (coordinate - CellYards / 2.0) / CellYards;
    return static_cast<int>(offset + CenterCell + 0.5);
}

struct Where
{
    double x;
    double y;
};

bool Far(Where a, Where b) { return ChunkGrid::Default::Far(CellOf(a.x), CellOf(a.y), CellOf(b.x), CellOf(b.y)); }

// The rule as PlayerbotAI::InReach asks it: Far only inside a task
bool InReach(bool inWorld, bool sameMap, bool inTask, Where bot, Where other)
{
    return ReachRule::Decide(inWorld, sameMap, inTask, inTask && Far(bot, other));
}
}  // namespace

int main()
{
    // A bot at a cell's centre, so whole cells are whole steps
    Where const bot{CellYards * 10.0, CellYards * 20.0};
    auto const along = [&](double yardsX, double yardsY) { return Where{bot.x + yardsX, bot.y + yardsY}; };

    Check(ChunkGrid::Default::Reach == 8, "the reach is 8 search cells");

    // VP1b: only an enemy player's unit the bot does not perceive is hidden
    for (int bits = 0; bits < 8; ++bits)
    {
        bool const ofPlayer = bits & 1;
        bool const friendly = bits & 2;
        bool const perceived = bits & 4;
        Check(ReachRule::Hidden(ofPlayer, friendly, perceived) == (bits == 1), "hidden: case " + std::to_string(bits));
    }

    // Same map, in a chunk task
    Check(InReach(true, true, true, bot, along(30.0, 0.0)), "30 yd on the same map in a task: within reach");
    Check(!InReach(true, true, true, bot, along(700.0, 0.0)), "700 yd on the same map in a task: beyond reach");
    Check(!InReach(true, true, true, bot, along(0.0, -700.0)), "700 yd the other way: beyond reach");
    Check(InReach(true, true, true, bot, along(CellYards * 8.0, 0.0)), "8 cells (533 yd): within reach");
    Check(!InReach(true, true, true, bot, along(CellYards * 9.0, 0.0)), "9 cells (600 yd): beyond reach");
    Check(InReach(true, true, true, bot, along(CellYards * 8.0, CellYards * 8.0)),
          "8 cells in x and in y (754 yd): within reach, the rule is per axis");
    Check(!InReach(true, true, true, bot, along(CellYards * 9.0, CellYards * 1.0)), "9 cells in x, 1 in y: beyond");

    // Another map: never within reach, near or far, in a task or not
    Check(!InReach(true, false, false, bot, along(30.0, 0.0)), "another map, 30 yd: absent");
    Check(!InReach(true, false, true, bot, along(700.0, 0.0)), "another map, 700 yd: absent");

    // Off a task (an instance, a battleground, Chunks 0, the world thread): the whole map is within reach
    Check(InReach(true, true, false, bot, along(700.0, 0.0)), "instance or Chunks 0, 700 yd: within reach as before");
    Check(InReach(true, true, false, bot, along(3000.0, 3000.0)), "instance or Chunks 0, 4200 yd: within reach");

    // Out of the world (a teleport, a logout): never read
    Check(!InReach(false, true, true, bot, along(30.0, 0.0)), "not in the world, 30 yd in a task: absent");
    Check(!InReach(false, true, false, bot, along(30.0, 0.0)), "not in the world off a task: absent");

    // The bot itself
    Check(InReach(true, true, true, bot, bot), "the bot itself: within reach");

    std::printf("reach-rule: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
