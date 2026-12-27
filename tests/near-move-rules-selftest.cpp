/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// When a move in an arena or battleground asks the near move, and for which place (src/Mgr/Move/NearMoveRules.h):
// hand-made ways, random ways against a fine walk along them, and the memory of the last question.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

#include "NearMoveRules.h"

namespace
{
using namespace NearMoveRules;
using Acore::PathStretches::Stretches;
using Acore::PathStretches::StretchKind;
using Way = std::vector<Place>;

constexpr float PRICE_FIGHT = 2.0f;
constexpr float PRICE_CALM = 10.0f;
constexpr float SLACK = 0.02f;

long passed = 0;
long failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    if (failed < 20)
        std::printf("FAILED: %s\n", what);
    ++failed;
}

bool Is(Ahead const& ahead, Place const& goal, float yards, bool overFloor = true)
{
    return Apart(ahead.goal, goal) < SLACK && std::fabs(ahead.yards - yards) < SLACK && ahead.overFloor == overFloor;
}

void Places()
{
    Way const straight{{0, 0, 0}, {100, 0, 0}};
    Check(Is(AheadOn(straight, {}), {30, 0, 0}, 30), "a long line: 30 yd ahead");
    Check(!MaySave(AheadOn(straight, {}), straight[0], PRICE_FIGHT), "a line is never asked for");

    Way const near{{0, 0, 0}, {12, 0, 0}};
    Check(Is(AheadOn(near, {}), {12, 0, 0}, 12), "a short way: its end");

    // Off a ledge: 50 yd along it, down a ramp and 50 yd back under it
    Way const ledge{{0, 0, 10}, {50, 0, 10}, {50, 5, 0}, {5, 5, 0}};
    Ahead const under = AheadOn(ledge, {});
    Check(Is(under, {5, 5, 0}, 50 + std::sqrt(125.0f) + 45), "a way round: its end under the ledge");
    Check(MaySave(under, ledge[0], PRICE_CALM), "a way round is asked for");

    // It passes under the ledge and goes on
    Way const passes{{0, 0, 10}, {50, 0, 10}, {50, 5, 0}, {-80, 5, 0}};
    Check(Is(AheadOn(passes, {}), {-std::sqrt(875.0f), 5, 0}, 50 + std::sqrt(125.0f) + 50 + std::sqrt(875.0f)),
          "the place where the way leaves the circle for good, between two points outside");

    Way const corner{{0, 0, 0}, {10, 0, 0}, {10, 10, 0}};
    Ahead const round = AheadOn(corner, {});  // 20 yd for 14.1
    Check(MaySave(round, corner[0], PRICE_FIGHT) && !MaySave(round, corner[0], PRICE_CALM), "a corner pays in a fight");
}

void WithoutWay()
{
    Place const here{10, 0, 20};
    Check(Apart(Toward(here, {20, 5, 0}), {20, 5, 0}) < SLACK, "no way to a near point: at it");
    Check(Apart(Toward(here, {130, 0, -20}), {40, 0, 10}) < SLACK, "no way to a far point: 30 yd toward it");
    Check(Apart(Toward(here, {10, 0, -100}), {10, 0, -100}) < SLACK, "a point right below is near");
}

void OverStretches()
{
    // Its connection goes down at 20 yd, and 8 yd on
    Way const link{{0, 0, 9}, {20, 0, 9}, {28, 0, 0}, {60, 0, 0}};
    Stretches const drop{{1, 2, StretchKind::Connection, true}};
    Ahead const beyond = AheadOn(link, drop);
    Check(Is(beyond, {30, 0, 0}, 20 + std::sqrt(145.0f) + 2, false), "a goal beyond a connection");
    Check(MaySave(beyond, link[0], PRICE_CALM), "a connection's cost is not known here: asked");

    Way const over{{0, 0, 9}, {25, 0, 9}, {35, 0, 0}, {60, 0, 0}};
    Check(Is(AheadOn(over, drop), {25, 0, 9}, 25), "the circle ends in the air: the take-off");

    Way const inner{{0, 0, 0}, {5, 0, 0}, {10, 0, -5}, {40, 0, -5}, {45, 0, 0}};
    Check(Is(AheadOn(inner, {{1, 3, StretchKind::Dive}}), {5, 0, 0}, 5), "no goal inside a stretch");
    Check(Is(AheadOn(Way{{0, 0, 9}, {8, 0, 0}, {16, 0, -9}, {60, 0, -9}},
                     {{0, 1, StretchKind::Connection}, {1, 2, StretchKind::Connection}}),
             {30, 0, -9}, 2 * std::sqrt(145.0f) + 14, false),
          "two connections with one end in common");
    Check(Is(AheadOn(Way{{1, 2, 3}, {1, 2, 3}}, {}), {1, 2, 3}, 0), "a way of no length");
}

// The goal is the last of the way's places within the circle, as small steps along it find it
void RandomWays()
{
    std::mt19937 random(20261227);
    std::uniform_real_distribution<float> turn(-1.5f, 1.5f);
    std::uniform_real_distribution<float> step(1.0f, 25.0f);
    constexpr int WAYS = 2000;
    constexpr int PARTS = 400;
    int wrong = 0;
    for (int run = 0; run < WAYS; ++run)
    {
        Way way{{0, 0, 0}};
        float angle = 0.0f;
        for (int point = 0; point < 12; ++point)
        {
            angle += turn(random);
            float const yards = step(random);
            way.push_back({way.back().x + std::cos(angle) * yards, way.back().y + std::sin(angle) * yards, 0.0f});
        }

        float walked = 0.0f;
        float last = 0.0f;
        for (std::size_t index = 1; index < way.size(); ++index)
        {
            float const length = Apart(way[index - 1], way[index]);
            for (int part = 1; part <= PARTS; ++part)
            {
                float const share = static_cast<float>(part) / PARTS;
                Place const at{way[index - 1].x + (way[index].x - way[index - 1].x) * share,
                               way[index - 1].y + (way[index].y - way[index - 1].y) * share, 0.0f};
                if (Flat(way[0], at) <= AHEAD_YARDS)
                    last = walked + length * share;
            }
            walked += length;
        }

        // It lies on the circle or is the way's end, and no step after it is within
        Ahead const ahead = AheadOn(way, {});
        float const off = Flat(way[0], ahead.goal);
        bool const end = off <= AHEAD_YARDS && Apart(ahead.goal, way.back()) < SLACK;
        wrong += !(end || std::fabs(off - AHEAD_YARDS) < SLACK) || ahead.yards < last - SLACK;
    }
    Check(wrong == 0, "random ways: the last place within the circle");
}

void Memory()
{
    Place const goal{100, 0, 0};
    Place const start{80, 0, 10};
    Asked last;
    Check(Asks(last, goal, start, 0, 5), "the first question");

    last = {goal, 1000, 0, {}, 0.0f};
    Check(!Asks(last, goal, start, 7, 1000), "a walk: not again for the same goal");
    Check(!Asks(last, {101, 1, 0}, {85, 0, 10}, 7, 9000), "... nor for one beside it, from elsewhere");
    Check(!Asks(last, goal, last.landing, 0, 2000), "a walk has no landing");
    Check(Asks(last, {104, 0, 0}, start, 7, 1500), "another goal");
    Check(Asks(last, goal, start, 7, 1000 + ASKED_MS + 1), "the answer is old");

    last = {goal, 0xFFFFFF00u, 0, {}, 0.0f};
    Check(!Asks(last, goal, start, 7, 0x100u), "the clock wraps");

    last = {goal, 1000, 42, {95, 0, 0}, 1.0f};
    Check(Asks(last, goal, start, 42, 2000), "the jump was on its way to the take-off: again");
    Check(!Asks(last, goal, start, 43, 2000), "the jump ended before its arc: not again");
    Check(Asks(last, goal, {95, 1, 0}, 0, 2000), "from the landing on: again");
}
}  // namespace

int main()
{
    Places();
    WithoutWay();
    OverStretches();
    RandomWays();
    Memory();
    std::printf("near-move-rules: %ld passed, %ld failed\n", passed, failed);
    return failed ? 1 : 0;
}
