/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the rules near a player the bot keeps away from (src/Ai/Steering/ThreatWalkRules.h, world PvP
// WP67a): the count of the time held up, the places in its reach, where a wait stands, a rest, and the layer beside
// one. Build (module root): clang++ -std=c++20 -Wall -Wextra -I src/Ai/Steering tests/threat-walk-selftest.cpp
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "SteeringRanks.h"
#include "ThreatWalkRules.h"

using namespace SteeringRules;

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
        std::printf("FAIL %s\n", what.c_str());
    }
}

Unit Player(std::uint64_t id, Point at, float reach)
{
    Unit unit;
    unit.id = id;
    unit.player = true;
    unit.x = unit.homeX = at.x;
    unit.y = unit.homeY = at.y;
    unit.aggroReach = reach;
    unit.bandYards = 30.0f;
    return unit;
}

Unit Creature(std::uint64_t id, Point at, float reach)
{
    Unit unit = Player(id, at, reach);
    unit.player = false;
    return unit;
}

Way WayAlong(std::vector<Point> const& points)
{
    Way way;
    for (Point const& point : points)
        way.points[way.count++] = point;
    return way;
}

void Clock()
{
    // Held up for the patience, step by step: past once, with the flag up later, and in a test sooner
    for (bool flag : {false, true})
        for (bool shortened : {false, true})
        {
            ThreatStop stop;
            std::uint32_t firstMs = 0;
            int times = 0;
            for (std::uint32_t ms = 1000; ms <= 200000; ms += 200)
                if (HoldsUp(stop, flag, ms, shortened))
                {
                    ++times;
                    firstMs = firstMs ? firstMs : ms;
                }
            std::uint32_t const patienceMs = shortened ? (flag ? 30000 : 10000) : (flag ? 180000 : 60000);
            Check(times == 1 && firstMs == 1000 + patienceMs, "clock: past once, after the patience");
            Check(GoesPast(stop, flag, true, 200000), "clock: it goes past while they are near");
            Check(GoesPast(stop, flag, false, 200000 + THREAT_FREE_MS - 1),
                  "clock: a short while without one is no end");
            ThreatStop over = stop;
            Check(!GoesPast(over, flag, false, 200000 + THREAT_FREE_MS), "clock: a long one is");
            Check(GoesPast(stop, true, true, 200000) == flag, "clock: a flag that goes up on the way ends it");
            Check(flag || (!stop.on && !stop.passes), "clock: ... and the next one counts anew");
            Check(!flag || GoesPast(stop, false, true, 200000), "clock: one that goes down does not");
        }
    // At the contested place it came for: a look of a few seconds, whatever its flag and the test
    for (bool flag : {false, true})
    {
        ThreatStop stop;
        bool early = false;
        for (std::uint32_t ms = 1000; ms < 1000 + THREAT_PATIENCE_CONTEST_MS; ms += 200)
            early = HoldsUp(stop, flag, ms, flag, true) || early;
        Check(!early && HoldsUp(stop, flag, 1000 + THREAT_PATIENCE_CONTEST_MS, flag, true),
              "clock: soon past at a contested place");
        // Its way past them does not start the wait anew
        Check(!HoldsUp(stop, flag, 1000 + 5 * THREAT_FREE_MS, flag, false) && stop.passes,
              "clock: a way past them is no wait");
    }
    // A way past them that failed: straight on until none is near
    ThreatStop past;
    past.on = past.passes = past.straight = true;
    past.nearMs = 2000;
    Check(GoesPast(past, false, false, 2000 + THREAT_FREE_MS - 1) && past.straight, "clock: straight on for a while");
    Check(!GoesPast(past, false, false, 2000 + THREAT_FREE_MS) && !past.straight, "clock: ... until the next threat");
    // The clock crosses waits and ways round, and starts anew once nobody held the bot up for a while
    ThreatStop stop;
    HoldsUp(stop, false, 0);
    HoldsUp(stop, false, THREAT_FREE_MS - 1);
    Check(stop.sinceMs == 0, "clock: a short pause goes on");
    HoldsUp(stop, false, 3 * THREAT_FREE_MS);
    Check(stop.sinceMs == 3 * THREAT_FREE_MS, "clock: a long one starts it anew");
}

void Ways()
{
    // The waypoints a way round leaves behind
    Way const kept = WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}, {140.0f, 0.0f}});
    Check(LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 0.0f}), "left behind: a waypoint the bot has gone round");
    Check(!LeftBehind(kept, {40.0f, 40.0f}, {60.0f, 0.0f}), "left behind: not one ahead");
    Check(!LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 20.0f}), "left behind: not a place off the kept way");
    Check(Covers(Player(1, {60.0f, 0.0f}, 25.0f), {80.0f, 0.0f}, 0.0f) &&
              !Covers(Player(1, {60.0f, 0.0f}, 25.0f), {90.0f, 0.0f}, 0.0f) &&
              !Covers(Creature(1, {60.0f, 0.0f}, 25.0f), {60.0f, 0.0f}, 0.0f),
          "covers: a place in a player's reach");
    std::array<Unit, 2> const near{Creature(1, {60.0f, 0.0f}, 25.0f), Player(2, {100.0f, 0.0f}, 25.0f)};
    Check(InThreatReach({80.0f, 0.0f}, near.data(), near.size(), 0.0f) &&
              !InThreatReach({60.0f, 0.0f}, near.data(), near.size(), 0.0f) &&
              InThreatReach({60.0f, 0.0f}, near.data(), near.size(), 16.0f),
          "covers: in the reach of one of those near, its pet's room included");
    // The way kept goes on past the walk's own end, as far as THREAT_WAY_YARDS
    std::array<Point, 3> const onward{Point{60.0f, 0.0f}, Point{60.0f, 50.0f}, Point{60.0f, 300.0f}};
    Way const on = WayOn(WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}}), onward.data(), onward.size());
    Check(on.count == 5 && on.points[3].y == 50.0f && std::fabs(on.points[4].y - 90.0f) < 0.01f,
          "way on: along the trip's next waypoints, as far as it is kept");
    Check(LeftBehind(on, {90.0f, 70.0f}, {60.0f, 50.0f}), "way on: ... and one of them can be left behind");
    Check(WayOn(WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}}), nullptr, 0).count == 2, "way on: any other walk's own way");
    Check(!WayOn(Way{}, onward.data(), onward.size()).count, "way on: none without a way");
}

void Waits()
{
    Point const from{0.0f, 0.0f};
    Unit enemy = Player(1, {50.0f, 5.0f}, 40.0f);
    Point spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: where it began, while the other stands");
    enemy.moving = true;
    enemy.allowedSpeed = 7.0f;
    enemy.moveAngle = 0.0f;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: ... or goes away");
    enemy.moveAngle = 3.14159f;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(std::fabs(spot.x + 3.0f) < 0.1f && spot.y <= -39.0f,
          "wait: beside its way when it comes on, on the bot's side");
    enemy.player = false;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: a creature moves no wait");

    // A rest: led off by a player, not by a creature; a recovery by both. It goes on short of the wider reach the
    // layer leads it out of, so no rest is moved to and fro at the edge
    Watcher const bot{0.0f, 0.0f, Point{}, 0.0f};
    auto const near = [&](Unit const& unit, bool creatures, bool led)
    { return AnyRestNear(bot, &unit, 1, creatures, led); };
    Check(near(Player(1, {27.0f, 0.0f}, 25.0f), false, false), "rest: a player near");
    Check(!near(Player(1, {29.0f, 0.0f}, 25.0f), false, false), "rest: one a yard beyond its reach");
    Check(!near(Creature(1, {8.0f, 0.0f}, 10.0f), false, false), "rest: no creature moves it");
    Check(near(Creature(1, {8.0f, 0.0f}, 10.0f), true, false), "rest: ... but a recovery");
    float const wide = 25.0f + THREAT_REST_YARDS;
    Check(near(Player(1, {31.0f, 0.0f}, wide), false, true), "rest: led on past the reach");
    Check(!near(Player(1, {34.0f, 0.0f}, wide), false, true), "rest: ... and at rest before the edge it is led to");
}

// The layer beside a player: its keep-out leads a bot out, and a bot that fights has none (the glue gives no reach)
void Layer()
{
    Unit const enemy = Player(1, {20.0f, 0.0f}, 25.0f);
    Entry entry;
    entry.anchor = Anchor::Point;
    entry.kind = Kind::Within;
    entry.range = WAY_POINT_YARDS;
    entry.rank = Steering::RankValue(Steering::Rank::Walk);
    entry.source = Steering::SourceValue(Steering::Source::Walk);
    auto const step = [&](Unit const& unit)
    {
        Input in;
        in.bot.speed = 7.0f;
        in.units = &unit;
        in.unitCount = 1;
        in.entries = &entry;
        in.entryCount = 1;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.nowMs = 1000;
        return Decide(
            in, [](float angle, float yards)
            { return GroundAnswer{Ground::Floor, yards, yards * std::cos(angle), yards * std::sin(angle), 0.0f}; });
    };
    Output const out = step(enemy);
    Check(out.decision.move == Move::Go && std::cos(out.decision.angle) < 0.0f, "layer: out of a player's reach first");
    Unit busy = enemy;
    busy.state = UnitState::FightsOther;
    Check(step(busy).decision.move == Move::Go, "layer: also one's that fights a creature");
    Unit none = enemy;
    none.aggroReach = 0.0f;
    Check(step(none).decision.move != Move::Go, "layer: a player with no reach moves nobody");
    Unit high = enemy;
    high.heightToBot = 40.0f;
    Check(step(high).decision.move != Move::Go, "layer: nor one 40 yd above");
}
}  // namespace

int main()
{
    Clock();
    Ways();
    Waits();
    Layer();
    std::printf("threat-walk: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
