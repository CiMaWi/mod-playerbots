/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the flight's way out of a bay (world PvP WP63): the search over the mesh (src/Ai/Base/Actions/FleeWay.h)
// on small meshes drawn as text, and the layer's walk along the way it finds (src/Ai/Steering/FlightWayRules.h with
// SteeringRules::Decide): out of a bay behind the bot, past an attacker where nothing else leads out, round him where
// it does, to the end of a closed bay, off the walls round narrow corners; a lost way, a held bot, a false wall of the
// straight line. The real mesh is the offline replay's (the plan's research/WP63-replay)
// Build (Git Bash, module root, <core> the core's checkout):
//   clang-cl /std:c++20 /EHsc /O2 /I src/Ai/Base/Actions /I src/Ai/Steering /I <core>/src/common/Navigation
//     /I <core>/src/common /I <core>/src/server/game/Movement/MovementGenerators
//     /I <core>/deps/recastnavigation/Detour/Include /I <core>/deps/recastnavigation/Detour/Source
//     tests/flee-way-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "FleeWay.h"

// Detour and the core's straight line themselves: a selftest links no library
#include "CornerPath.cpp"
#include "DetourAlloc.cpp"
#include "DetourAssert.cpp"
#include "DetourCommon.cpp"
#include "DetourNavMesh.cpp"
#include "DetourNavMeshBuilder.cpp"
#include "DetourNavMeshQuery.cpp"
#include "DetourNode.cpp"

namespace
{
using SteeringRules::Length;
using SteeringRules::Point;
using SteeringRules::Sub;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

constexpr float CELL = 3.0f;
constexpr float RUN = 7.0f;
constexpr float TICK = SteeringRules::STEP_SECONDS;

struct FreeMesh
{
    void operator()(dtNavMesh* mesh) const { dtFreeNavMesh(mesh); }
    void operator()(dtNavMeshQuery* query) const { dtFreeNavMeshQuery(query); }
};

// A floor drawn as text, one square polygon a cell: '#' no floor, 'B' the bot, 'F' an attacker, 'H' a held one. The
// column is x, the line y
struct Field
{
    std::vector<std::string> rows;
    std::unique_ptr<dtNavMesh, FreeMesh> mesh;
    std::unique_ptr<dtNavMeshQuery, FreeMesh> query;
    dtQueryFilter floor;
    Point bot;
    std::vector<FleeRules::Foe> foes;

    explicit Field(std::vector<std::string> const& drawn) : rows(drawn)
    {
        std::size_t const width = rows.front().size();
        std::vector<unsigned short> verts;
        for (std::size_t y = 0; y <= rows.size(); ++y)
            for (std::size_t x = 0; x <= width; ++x)
                for (std::size_t const v : {y, std::size_t{0}, x})
                    verts.push_back(static_cast<unsigned short>(v));
        std::vector<unsigned int> at(rows.size() * width, 0xffffffff);
        unsigned int count = 0;
        for (std::size_t y = 0; y < rows.size(); ++y)
            for (std::size_t x = 0; x < width; ++x)
            {
                char const cell = rows[y][x];
                if (cell == '#')
                    continue;
                at[y * width + x] = count++;
                Point const middle{(static_cast<float>(x) + 0.5f) * CELL, (static_cast<float>(y) + 0.5f) * CELL};
                if (cell == 'B')
                    bot = middle;
                if (cell == 'F' || cell == 'H')
                    foes.push_back({foes.size() + 1, middle, cell == 'H'});
            }
        constexpr int CORNERS = DT_VERTS_PER_POLYGON;
        std::vector<unsigned int> polys(count * 2 * CORNERS, 0xffffffff);
        auto const beside = [&](std::size_t x, std::size_t y, int dx, int dy)
        {
            if ((!x && dx < 0) || (!y && dy < 0) || x + dx >= width || y + dy >= rows.size())
                return 0xffffffffu;
            return at[(y + dy) * width + x + dx];
        };
        for (std::size_t y = 0; y < rows.size(); ++y)
            for (std::size_t x = 0; x < width; ++x)
            {
                unsigned int const i = at[y * width + x];
                if (i == 0xffffffff)
                    continue;
                unsigned int const corner = static_cast<unsigned int>(y * (width + 1) + x);
                unsigned int const above = static_cast<unsigned int>(corner + width + 1);
                std::array<unsigned int, 4> const corners{corner, corner + 1, above + 1, above};
                std::array<unsigned int, 4> const next{beside(x, y, 0, -1), beside(x, y, 1, 0), beside(x, y, 0, 1),
                                                       beside(x, y, -1, 0)};
                for (std::size_t k = 0; k < corners.size(); ++k)
                {
                    polys[i * 2 * CORNERS + k] = corners[k];
                    polys[i * 2 * CORNERS + CORNERS + k] = next[k];
                }
            }
        std::vector<unsigned short> const flags(count, 1);
        std::vector<unsigned char> const areas(count, 1);
        dtNavMeshCreateParams params{};
        params.verts = verts.data();
        params.vertCount = static_cast<int>(verts.size() / 3);
        params.polys = polys.data();
        params.polyFlags = flags.data();
        params.polyAreas = areas.data();
        params.polyCount = static_cast<int>(count);
        params.nvp = CORNERS;
        params.bmax[0] = static_cast<float>(rows.size()) * CELL;
        params.bmax[1] = 1.0f;
        params.bmax[2] = static_cast<float>(width) * CELL;
        params.walkableHeight = 2.0f;
        params.walkableClimb = 1.0f;
        params.cs = CELL;
        params.ch = 1.0f;
        params.buildBvTree = true;
        unsigned char* data = nullptr;
        int size = 0;
        mesh.reset(dtAllocNavMesh());
        query.reset(dtAllocNavMeshQuery());
        bool const built = dtCreateNavMeshData(&params, &data, &size) &&
                           dtStatusSucceed(mesh->init(data, size, DT_TILE_FREE_DATA)) &&
                           dtStatusSucceed(query->init(mesh.get(), 1024));
        Check(built, "the test's mesh is built");
        floor.setIncludeFlags(1);
    }

    SteeringRules::GroundAnswer Ground(Point from, float angle, float yards) const
    {
        return Steering::GroundPast(from.x, from.y, 0.0f, angle, yards,
                                    [this](float x, float y, float z, float lineAngle, float lineYards)
                                    {
                                        float const point[3] = {y, z, x};
                                        Acore::Straight::Step const line = Acore::Straight::From(
                                            *query, floor, point, std::sin(lineAngle), std::cos(lineAngle), lineYards);
                                        SteeringRules::GroundAnswer answer;
                                        answer.status = line.ground == Acore::Straight::Ground::FLOOR
                                                            ? SteeringRules::Ground::Floor
                                                            : SteeringRules::Ground::NoFloor;
                                        answer.reached = line.yards;
                                        answer.endX = line.end[2];
                                        answer.endY = line.end[0];
                                        answer.endZ = line.end[1];
                                        return answer;
                                    });
    }

    bool Find(Steering::FlightWay& way) const
    {
        return FleeRules::FindWay(*query, floor, {bot.x, bot.y, 0.0f}, foes.data(), foes.size(), way);
    }

    // The nearest a way comes to a point
    float Nearest(Steering::FlightWay const& way, Point to) const
    {
        float least = Length(Sub(bot, to));
        Point from = bot;
        for (std::size_t i = 0; i < way.count; ++i)
        {
            float const a[3] = {from.y, 0.0f, from.x};
            float const b[3] = {way.points[i].y, 0.0f, way.points[i].x};
            float const p[3] = {to.y, 0.0f, to.x};
            float t = 0.0f;
            least = std::min(least, std::sqrt(dtDistancePtSegSqr2D(p, a, b, t)));
            from = way.points[i];
        }
        return least;
    }

    // Whether each leg of a way lies on the floor
    bool OnFloor(Steering::FlightWay const& way) const
    {
        Point from = bot;
        for (std::size_t i = 0; i < way.count; ++i)
        {
            Point const leg = Sub(way.points[i], from);
            float const yards = Length(leg);
            if (!SteeringRules::Passes(Ground(from, std::atan2(leg.y, leg.x), yards),
                                       yards - SteeringRules::RANK_TOLERANCE_YARDS))
                return false;
            from = way.points[i];
        }
        return true;
    }
};

// The layer's walk along a way: how many seconds until its end (0: not within `seconds`), and whether each step's
// ground held
float Walk(Field const& field, Steering::FlightWay way, float seconds, bool& onFloor)
{
    Point at = field.bot;
    SteeringRules::Memory memory;
    std::array<SteeringRules::Entry, FleeRules::FLEE_ENTRIES_MAX> entries{};
    std::size_t const count = FleeRules::EntriesOf(at, 0.0f, field.foes.data(), field.foes.size(), nullptr, 0, entries);
    onFloor = true;
    int const steps = static_cast<int>(seconds / TICK);
    for (int step = 1; step <= steps; ++step)
    {
        std::uint32_t const now = static_cast<std::uint32_t>(step) * 200;
        auto const ground = [&](float angle, float yards) { return field.Ground(at, angle, yards); };
        if (!Steering::FollowWay(way, at, now, ground))
            return Length(Sub(way.points[way.count - 1], at)) < 1.5f ? static_cast<float>(step) * TICK : 0.0f;
        Steering::StateLeg(entries.data(), count, at, Steering::LegEnd(way, at));
        SteeringRules::Input in;
        in.bot.x = at.x;
        in.bot.y = at.y;
        in.bot.speed = RUN;
        in.bot.canMove = true;
        in.entries = entries.data();
        in.entryCount = count;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.memory = memory;
        in.nowMs = now;
        SteeringRules::Output const out = SteeringRules::Decide(in, ground);
        memory = out.memory;
        if (out.decision.move != SteeringRules::Move::Go)
        {
            onFloor = false;
            return 0.0f;
        }
        Point const leg = Sub({out.decision.endX, out.decision.endY}, at);
        float const share = std::min(1.0f, RUN * TICK / std::max(Length(leg), 0.01f));
        at = SteeringRules::Add(at, SteeringRules::Scale(leg, share));
        onFloor = onFloor && ground(0.0f, 0.1f).status == SteeringRules::Ground::Floor;
    }
    return 0.0f;
}

// The floor beyond a bay: far enough that the flood's rim lies on it
std::vector<std::string> Wide(std::vector<std::string> rows, int left, int right, int above, int below)
{
    for (std::string& row : rows)
        row = std::string(left, '.') + row + std::string(right, '.');
    std::string const open(rows.front().size(), '.');
    rows.insert(rows.begin(), above, open);
    rows.insert(rows.end(), below, open);
    return rows;
}

void TestBay()
{
    // The way straight out ends in a bay; its mouth lies back beside the attacker's place
    Field const bay(Wide({"########",  //
                          ".......#",  //
                          "F..B...#",  //
                          ".......#",  //
                          "########"},
                         25, 25, 25, 25));
    Steering::FlightWay way;
    Check(bay.Find(way) && way.open, "bay: a way out is found");
    Check(way.count && Length(Sub(way.points[way.count - 1], bay.bot)) > 40.0f, "bay: it leads far out");
    Check(bay.OnFloor(way), "bay: each leg lies on the floor");
    bool onFloor = false;
    float const seconds = Walk(bay, way, 30.0f, onFloor);
    Check(seconds > 0.0f && onFloor, "bay: the layer walks it to its end");

    // With a second mouth on the far side nobody runs past him
    Field const through(Wide({"########",  //
                              ".......#",  //
                              "F..B....",  //
                              ".......#",  //
                              "########"},
                             25, 25, 25, 25));
    Check(through.Find(way) && way.open && through.Nearest(way, through.foes[0].at) >= 3.0f * CELL - 0.01f,
          "bay: a mouth on the far side is taken, away from the attacker");
}

void TestFoe()
{
    // Two gaps lead out behind the attacker: one beside him, one a little farther off
    std::vector<std::string> const gaps{"##.####",  //
                                        "#.....#",  //
                                        "#..B..#",  //
                                        "#.....#",  //
                                        "#.....#",  //
                                        "#.F...#",  //
                                        "##.##.#"};
    Field const free(Wide(gaps, 25, 25, 0, 25));
    Steering::FlightWay way;
    Check(free.Find(way) && way.open && free.Nearest(way, free.foes[0].at) > 4.0f,
          "foe: the gap farther from the attacker is taken");
    // The only gap leads past him: caught in the bay is worse
    Field const past(Wide({"#######",  //
                           "#..B..#",  //
                           "#.....#",  //
                           "#..H..#",  //
                           "#.....#",  //
                           "##...##"},
                          25, 25, 0, 25));
    Check(past.Find(way) && way.open, "foe: where nothing else leads out, the way leads past him");
    Check(past.Nearest(way, past.foes[0].at) > 1.0f, "foe: and not through him");
}

void TestShut()
{
    // No way out at all: to the place farthest from him, which is no way out
    Field const shut({"##########",  //
                      "#F..B....#",  //
                      "##########"});
    Steering::FlightWay way;
    Check(shut.Find(way) && !way.open, "shut: a way without an exit says so");
    Check(way.count && way.points[way.count - 1].x > shut.bot.x + 2.0f * CELL, "shut: it leads to the far end");
    // Nor on no floor
    Field off({"###",  //
               "#F#",  //
               "###"});
    off.bot = {30.0f, 30.0f};
    Check(!off.Find(way) && !way.count, "shut: off the floor there is none");
}

void TestCorners()
{
    // A passage one cell wide, round five corners
    Field const maze(Wide({"##########",  //
                           "#F.B##...#",  //
                           "####.#.#.#",  //
                           "###...##.#",  //
                           "###.####.#",  //
                           "###......#",  //
                           "########.#"},
                          0, 40, 0, 25));
    // The cells touch by their sides only: B's cell opens to none below it, so the passage starts beside it
    Field const passage(Wide({"##########",  //
                              "#F.B.....#",  //
                              "########.#",  //
                              "#........#",  //
                              "#.########",  //
                              "#........#",  //
                              "########.#"},
                             0, 40, 0, 25));
    Steering::FlightWay way;
    Check(maze.Find(way) && !way.open, "corners: cells that meet at a corner are no passage");
    Check(passage.Find(way) && way.open && way.count >= 6, "corners: the way keeps its corners");
    Check(passage.OnFloor(way), "corners: each leg lies on the floor");
    bool off = true;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
        for (int k = 0; k < 8; ++k)
            off = off &&
                  passage.Ground(way.points[i], static_cast<float>(k) * SteeringRules::TWO_PI / 8.0f, 0.6f).reached >=
                      0.5f;
    Check(off, "corners: they stand off the walls");
    bool onFloor = false;
    Check(Walk(passage, way, 40.0f, onFloor) > 0.0f && onFloor, "corners: the layer walks round them");
}

void TestFollow()
{
    auto const open = [](float, float yards)
    {
        SteeringRules::GroundAnswer answer;
        answer.status = SteeringRules::Ground::Floor;
        answer.reached = yards;
        return answer;
    };
    auto const shut = [](float, float)
    {
        SteeringRules::GroundAnswer answer;
        answer.status = SteeringRules::Ground::Floor;
        return answer;
    };
    Steering::FlightWay way;
    way.points = {{{5.0f, 0.0f}, {5.0f, 5.0f}, {20.0f, 5.0f}}};
    way.count = 3;
    Steering::FlightWay cut = way;
    Check(Steering::FollowWay(cut, {}, 1000, open) && cut.next == 2, "follow: a point in sight cuts the way short");
    Steering::FlightWay held = way;
    Check(Steering::FollowWay(held, {}, 1000, shut) && held.next == 0, "follow: else its corners are run");
    Check(Steering::FollowWay(held, {4.5f, 0.0f}, 1200, shut) && held.next == 1, "follow: a point reached is passed");
    Check(Steering::FollowWay(held, {4.5f, 0.0f}, 1200 + Steering::FLIGHT_LOST_MS - 1, shut) &&
              !Steering::FollowWay(held, {4.5f, 0.0f}, 1200 + Steering::FLIGHT_LOST_MS, shut),
          "follow: a bot that gets no nearer lost its way");
    Steering::FlightWay last = way;
    last.next = 2;
    Check(Steering::FollowWay(last, {0.0f, 5.0f}, 1000, open) && !Steering::FollowWay(last, {19.5f, 5.0f}, 1200, open),
          "follow: the last point ends it");
    Point const on = Steering::LegEnd(last, {19.5f, 5.0f});
    Check(on.x > 100.0f && std::fabs(on.y - 5.0f) < 0.1f, "follow: past its end the bot runs on ahead");
}

void TestFalseWall()
{
    // The straight line stops at 4 yd of 10 and goes on from behind the stop; at 7 yd stands a wall
    auto const line = [](bool wall)
    {
        return [wall](float x, float, float, float, float yards)
        {
            float const stop = x < 4.0f ? 4.0f : wall ? 7.0f : 100.0f;
            SteeringRules::GroundAnswer answer;
            answer.status = SteeringRules::Ground::Floor;
            answer.reached = std::max(0.0f, std::min(yards, (stop - x) * 0.99f));
            answer.endX = x + answer.reached;
            return answer;
        };
    };
    Check(SteeringRules::Passes(Steering::GroundPast(0.0f, 0.0f, 0.0f, 0.0f, 10.0f, line(false)), 10.0f),
          "false wall: the line goes on behind it");
    float const reached = Steering::GroundPast(0.0f, 0.0f, 0.0f, 0.0f, 10.0f, line(true)).reached;
    Check(reached > 6.8f && reached <= 7.0f, "false wall: a wall ends it");
}
}  // namespace

int main()
{
    TestBay();
    TestFoe();
    TestShut();
    TestCorners();
    TestFollow();
    TestFalseWall();
    std::printf("flee-way: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
