/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the flight from attacking enemy players (src/Ai/Base/Actions/FleeRules.h, world-pvp WP21): when a flight
// begins, its three outcomes (escaped, cornered, bound), the time without a gain (only turns in which the bot can
// move, a pause of the AI counts once; without a way out however far the attackers are), the trigger's rule (a flight
// under way runs to its outcome, a bot that stood flees again only in a new PvP combat; pure) and the fight episode's
// one reset edge (WP38b: it ends the stand and leaves a flight under way alone; a death is a full reset). What the
// flight states to the steering layer is flee-entries-selftest's, the movement itself a live test (wp-flee).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/flee-rules-selftest.cpp

#include <cstdio>

#include "FleeRules.h"

namespace
{
using namespace FleeRules;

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

constexpr Limits LIMITS{40.0f, 6000, 30000};
constexpr std::uint32_t TICK = 200;

// A flight begun at `nowMs` with the nearest attacker `yards` off
Flight Begun(float yards, std::uint32_t nowMs)
{
    Flight flight;
    Begin(flight, yards, nowMs);
    return flight;
}

// Turns of TICK ms until an outcome or `forMs`; the nearest attacker's distance by `yardsAt` (ms since the start)
template <class YardsAt, class CanMoveAt>
Outcome Run(Flight& flight, std::uint32_t& nowMs, std::uint32_t forMs, YardsAt yardsAt, CanMoveAt canMoveAt)
{
    std::uint32_t const start = nowMs;
    while (nowMs - start < forMs)
    {
        nowMs += TICK;
        Outcome const outcome =
            Judge(flight, 1, yardsAt(nowMs - start), canMoveAt(nowMs - start), false, nowMs, LIMITS);
        if (outcome != Outcome::None)
            return outcome;
    }
    return Outcome::None;
}

bool Always(std::uint32_t) { return true; }

void TestBegin()
{
    Flight flight;
    Check(Begins(flight, 1, 8.0f, LIMITS), "begin: an enemy player in PvP combat with the bot, closer than the escape");
    Check(!Begins(flight, 0, 0.0f, LIMITS), "begin: not without an enemy player");
    Check(!Begins(flight, 2, 40.0f, LIMITS), "begin: not when every attacker is the escape distance away");
    Begin(flight, 8.0f, 1000);
    Check(flight.active && flight.startMs == 1000 && flight.bestYards == 8.0f && !flight.stood,
          "begin: the clock and the best distance start");
    Check(!Begins(flight, 1, 8.0f, LIMITS), "begin: not while a flight is under way");
    Flight stood;
    stood.stood = true;
    Check(!Begins(stood, 1, 8.0f, LIMITS), "begin: not after the bot stood in this PvP combat");
}

void TestEscaped()
{
    Flight flight = Begun(8.0f, 1000);
    Check(Judge(flight, 0, 0.0f, true, false, 1200, LIMITS) == Outcome::Escaped, "escaped: out of PvP combat");
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 2, 59.9f, true, false, 1200, LIMITS) == Outcome::None &&
              Judge(flight, 2, 60.0f, true, false, 1400, LIMITS) == Outcome::Escaped,
          "escaped: the nearest attacker well past the escape distance");
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 1, 40.0f, true, false, 31000, LIMITS) == Outcome::Escaped, "escaped: past it at the bound");
    // An attacker that stands still: 7 yd a second gained, escaped in under 8 s
    flight = Begun(8.0f, 1000);
    std::uint32_t now = 1000;
    Check(Run(
              flight, now, 30000, [](std::uint32_t ms) { return 8.0f + 7.0f * ms / 1000.0f; }, Always) ==
                  Outcome::Escaped &&
              now - 1000 < 8000,
          "escaped: a bot that gains on its attacker");
    End(flight, Outcome::Escaped);
    Check(!flight.active && !flight.stood && Begins(flight, 1, 8.0f, LIMITS), "escaped: it may flee again");
}

void TestCornered()
{
    // A pursuer that stays 3 yd behind: no gain, cornered after the cornered time and not before
    Flight flight = Begun(8.0f, 1000);
    std::uint32_t now = 1000;
    Check(Run(
              flight, now, 30000, [](std::uint32_t) { return 3.0f; }, Always) == Outcome::Cornered &&
              now - 1000 == 6000,
          "cornered: no distance gained for the cornered time");
    End(flight, Outcome::Cornered);
    Check(!flight.active && flight.stood, "cornered: the bot stands");

    // Under a yard farther than ever is no gain; a yard is, and the time starts again
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 1, 8.9f, true, false, 2000, LIMITS) == Outcome::None && flight.noGainMs == 1000 &&
              flight.bestYards == 8.0f,
          "gain: under a yard farther than the best is none");
    Check(Judge(flight, 1, 9.0f, true, false, 3000, LIMITS) == Outcome::None && flight.noGainMs == 0 &&
              flight.bestYards == 9.0f,
          "gain: a yard farther than the best starts the time again");
    Check(Judge(flight, 1, 5.0f, true, false, 4000, LIMITS) == Outcome::None && flight.bestYards == 9.0f,
          "gain: the best distance stays when the attacker closes in");

    // Who follows as fast, but not close behind, corners nobody: the flight goes on to its bound. Once he is on the
    // bot the time runs
    flight = Begun(8.0f, 1000);
    now = 1000;
    Check(Run(
              flight, now, 60000, [](std::uint32_t) { return CORNERED_YARDS + 1.0f; }, Always) == Outcome::Bound,
          "far behind: no corner, the bound ends it");
    flight = Begun(8.0f, 1000);
    Judge(flight, 1, 20.0f, true, false, 2000, LIMITS);
    Check(Judge(flight, 1, 5.0f, true, false, 3000, LIMITS) == Outcome::None && flight.noGainMs == 1000,
          "far behind: back on the bot the time runs from there");

    // A pause of the AI (a stun in which no turn runs) counts as one turn, not as its length
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 1, 8.0f, true, false, 9000, LIMITS) == Outcome::None && flight.noGainMs == TURN_MS,
          "pause: 8 s without a turn count as one turn");
}

void TestNoWay()
{
    // The layer found no way on (WP63): the time runs though the attacker, who shoots, is far off
    Flight flight = Begun(30.0f, 1000);
    std::uint32_t now = 1000;
    Outcome outcome = Outcome::None;
    while (outcome == Outcome::None && now < 60000)
        outcome = Judge(flight, 1, 30.0f, true, true, now += TICK, LIMITS);
    Check(outcome == Outcome::Cornered && now - 1000 == 6000,
          "no way: cornered after the cornered time, at any distance");

    // A yard more between them is no way out; a way found starts the time again
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 1, 12.0f, true, true, 2000, LIMITS) == Outcome::None && flight.noGainMs == 1000,
          "no way: an attacker who falls back opens none");
    Check(Judge(flight, 1, 12.0f, true, false, 3000, LIMITS) == Outcome::None && flight.noGainMs == 0,
          "no way: with a way again a far attacker corners nobody");
    // Rooted, no way is asked for; the other outcomes stand
    flight = Begun(8.0f, 1000);
    Check(Judge(flight, 1, 8.0f, false, true, 2000, LIMITS) == Outcome::None && flight.noGainMs == 0,
          "no way: a root's time does not count");
    Check(Judge(flight, 0, 0.0f, true, true, 2200, LIMITS) == Outcome::Escaped, "no way: out of the fight is escaped");
    flight = Begun(30.0f, 1000);
    Check(Judge(flight, 1, 30.0f, true, true, 31000, LIMITS) == Outcome::Bound, "no way: the bound still holds");
}

// The turns of a flight whose attackers shoot from 20 yd off; `at` gives the bot's x by the ms since its begin
template <typename Place, typename Moves>
Outcome RunFrom(Flight& flight, std::uint32_t& now, std::uint32_t forMs, Place&& at, Moves&& moves)
{
    std::uint32_t const begin = now;
    while (now - begin < forMs)
    {
        now += TICK;
        bool const canMove = moves(now - begin);
        bool const stays = StaysPut(flight, at(now - begin), 0.0f, canMove, now, LIMITS);
        Outcome const outcome = Judge(flight, 1, 20.0f, canMove, false, now, LIMITS);
        if (outcome != Outcome::None || stays)
            return outcome != Outcome::None ? outcome : Outcome::Cornered;
    }
    return Outcome::None;
}

void TestStaysPut()
{
    // Into a bay after 28 yd, then to and fro on 4 yd of it: the time runs from the last place it left
    Flight flight = Begun(20.0f, 1000);
    std::uint32_t now = 1000;
    auto const bay = [](std::uint32_t ms)
    {
        return ms < 4000 ? 7.0f * ms / 1000.0f : ms % 2000 < 1000 ? 28.0f : 24.0f;
    };
    Check(RunFrom(flight, now, 60000, bay, Always) == Outcome::Cornered && now - 1000 >= 9000 && now - 1000 <= 10500,
          "stays put: on the spot in a bay it is cornered, though nobody comes near");
    // Slowed to a third it still leaves the circle
    flight = Begun(20.0f, 1000);
    now = 1000;
    Check(RunFrom(
              flight, now, 60000, [](std::uint32_t ms) { return 2.1f * ms / 1000.0f; }, Always) == Outcome::Bound,
          "stays put: a slowed bot runs on");
    // A root's time does not count, nor does a pause of the AI beyond one turn
    flight = Begun(20.0f, 1000);
    now = 1000;
    Check(RunFrom(
              flight, now, 5000, [](std::uint32_t) { return 0.0f; }, Always) == Outcome::None &&
              RunFrom(
                  flight, now, 3000, [](std::uint32_t) { return 0.0f; }, [](std::uint32_t) { return false; }) ==
                  Outcome::None &&
              RunFrom(
                  flight, now, 5000, [](std::uint32_t) { return 0.0f; }, Always) == Outcome::None,
          "stays put: a root starts the time again");
    flight = Begun(20.0f, 1000);
    Check(!StaysPut(flight, 0.0f, 0.0f, true, 9000, LIMITS) && flight.stayMs == TURN_MS,
          "stays put: 8 s without a turn count as one turn");
}

void TestRooted()
{
    // Rooted for 6 s with the attackers closing in to 2 yd: the time does not run, and the measure starts again at
    // the root's end from where the nearest attacker is then
    Flight flight = Begun(8.0f, 1000);
    std::uint32_t now = 1000;
    Check(Run(
              flight, now, 6000, [](std::uint32_t) { return 2.0f; }, [](std::uint32_t) { return false; }) ==
                  Outcome::None &&
              flight.noGainMs == 0 && flight.bestYards == 2.0f,
          "rooted: the time without a gain does not run, the best distance follows the attacker");
    Check(Run(
              flight, now, 30000, [](std::uint32_t ms) { return 2.0f + 7.0f * ms / 1000.0f; }, Always) ==
              Outcome::Escaped,
          "rooted: free again it gains from where the attacker stood and escapes");
    // A bot that can never move ends by the bound
    flight = Begun(8.0f, 1000);
    now = 1000;
    Check(Run(
              flight, now, 60000, [](std::uint32_t) { return 2.0f; }, [](std::uint32_t) { return false; }) ==
                  Outcome::Bound &&
              now - 1000 == 30000,
          "rooted: the bound still holds");
}

void TestBound()
{
    // A ranged pursuer that falls back a yard every 5 s: gains all the way, never the escape distance
    Flight flight = Begun(8.0f, 1000);
    std::uint32_t now = 1000;
    Check(Run(
              flight, now, 60000, [](std::uint32_t ms) { return 8.0f + ms / 5000.0f * 1.01f; }, Always) ==
                  Outcome::Bound &&
              now - 1000 == 30000,
          "bound: a flight that keeps gaining ends after the bound");
    End(flight, Outcome::Bound);
    Check(flight.stood, "bound: the bot stands");

    // Every flight ends within the bound, whatever the attacker's distance and the bot's roots do
    bool bounded = true;
    for (std::uint32_t seed = 1; seed <= 200; ++seed)
    {
        std::uint32_t state = seed * 2654435761u;
        auto const next = [&state]()
        {
            state = state * 1664525u + 1013904223u;
            return state >> 8;
        };
        Flight any = Begun(8.0f, 5000);
        std::uint32_t at = 5000;
        Outcome outcome = Outcome::None;
        while (outcome == Outcome::None && at - 5000 <= 30000 + 3000)
        {
            at += 100 + next() % 3000;
            outcome = Judge(any, 1 + next() % 3, static_cast<float>(next() % 39), next() % 4 != 0, next() % 5 == 0, at,
                            LIMITS);
        }
        bounded = bounded && outcome != Outcome::None;
    }
    Check(bounded, "bound: 200 random flights all end by one turn after the bound");
}

void TestDue()
{
    Flight flight;
    Check(!Due(flight, false, true) && Due(flight, true, true), "due: on when the strategy wants it, in PvP combat");
    Check(!Due(flight, true, false), "due: no flight begins out of PvP combat");
    Begin(flight, 8.0f, 1000);
    Check(Due(flight, false, true) && Due(flight, false, false) && Due(flight, true, false),
          "due: a flight under way stays on until its outcome, whatever the strategy wants");
    End(flight, Outcome::Cornered);
    Check(!Due(flight, true, true) && flight.stood, "due: a bot that stood does not flee again in that PvP combat");
    // Pure: asking out of PvP combat (the bot engaged, its PvP combat lapsed for a moment) does not end the stand
    Check(!Due(flight, true, false) && flight.stood && !Due(flight, true, true),
          "due: pure, out of PvP combat within the episode the stand holds");
    Check(Word(Outcome::Escaped)[0] == 'e' && Word(Outcome::Cornered)[0] == 'c' && Word(Outcome::Bound)[0] == 'b',
          "words: escaped, cornered, bound");
}

// The fight episode (in PvP combat or engaged) and its one reset edge (PlayerbotAI::UpdateAI): the falling edge
// fires once, ends the stand and leaves a flight under way to its outcome; a death resets the whole flight
void TestEpisode()
{
    bool was = false;
    bool const rose = EpisodeFell(was, true);
    bool const held = EpisodeFell(was, true);
    bool const fell = EpisodeFell(was, false);
    bool const after = EpisodeFell(was, false);
    Check(!rose && !held, "episode: the rising edge does not fire, nor the episode under way");
    Check(!held && fell && !after && !was, "episode: the falling edge fires once, not while on, not twice");

    // Disengaged: a bound bot stands in one PvP combat, the episode ends, the next PvP combat may be fled
    Flight flight = Begun(8.0f, 0);
    End(flight, Outcome::Bound);
    Check(flight.stood && !Due(flight, true, true), "episode: a bound bot stands while the episode lasts");
    was = true;
    if (EpisodeFell(was, false))
        EpisodeEnd(flight);
    Check(!flight.stood && !flight.active && Due(flight, true, true),
          "episode: after the disengaged edge a new PvP combat may be fled");

    // A flight under way at the edge (the foes' combat ended this tick) runs on to its outcome, Escaped
    flight = Begun(8.0f, 0);
    flight.stood = true;
    was = true;
    if (EpisodeFell(was, false))
        EpisodeEnd(flight);
    Check(flight.active && !flight.stood && flight.startMs == 0 && Due(flight, false, false),
          "episode: the edge ends only the stand, a flight under way stays");
    Check(Judge(flight, 0, 0.0f, true, false, TICK, LIMITS) == Outcome::Escaped, "episode: that flight ends escaped");
    End(flight, Outcome::Escaped);
    Check(!flight.stood && !flight.active && Due(flight, true, true), "episode: an escape needs no reset");

    // Death: the full reset drops the stand and a flight under way (no stale escape after the resurrection)
    flight = Begun(8.0f, 0);
    flight.stood = true;
    flight = Flight();
    Check(!flight.stood && !flight.active && !Due(flight, false, true) && Due(flight, true, true),
          "episode: a death resets the stand and the flight");
}

// Who a bot that wants to leave gets away from (open-world fights VW.28)
void TestGetsAway()
{
    constexpr Leaver FREE{};
    constexpr Leaver SLOWED{false, true};
    constexpr Leaver HELD{true, false};
    auto const at = [](float yards) { return Pursuer{yards, true}; };
    auto const shooter = [](float yards) { return Pursuer{yards, false}; };
    Check(!GetsAway(at(3.0f), FREE) && !GetsAway(at(CORNERED_YARDS), FREE), "away: not from one at its heels");
    Check(GetsAway(at(CORNERED_YARDS + 1.0f), FREE), "away: from one who fell behind");
    Pursuer rooted = at(3.0f);
    rooted.rooted = true;
    Check(GetsAway(rooted, SLOWED), "away: from one who is rooted");
    Pursuer slowed = at(8.0f);
    slowed.slowed = true;
    Check(GetsAway(slowed, FREE), "away: from one who is slowed and out of reach");
    Check(!GetsAway(slowed, SLOWED), "away: not when the bot is slowed as well");
    slowed.yards = 3.0f;
    Check(!GetsAway(slowed, FREE), "away: not while the slowed one still strikes");
    Pursuer helpless = shooter(20.0f);
    helpless.helpless = true;
    Check(GetsAway(helpless, HELD), "away: from one who cannot act");
    Check(!GetsAway(shooter(25.0f), FREE) && GetsAway(shooter(SHOT_YARDS + 1.0f), FREE),
          "away: from one who shoots only beyond his shot");
    Pursuer held = shooter(20.0f);
    held.rooted = held.slowed = true;
    Check(!GetsAway(held, FREE), "away: a root does not stop his shots");
    Check(!GetsAway(rooted, HELD) && !GetsAway(at(CORNERED_YARDS + 1.0f), HELD) &&
              !GetsAway(shooter(SHOT_YARDS + 1.0f), HELD),
          "away: not while the bot itself cannot move, unless he cannot act");
}

void TestHeadings()
{
    float const limit = 0.785f;
    float const turn = 6.2831853f;
    Check(HeadingsWithin(0.1f, turn - 0.1f, limit), "headings: 0.1 and 2 pi - 0.1 are close");
    Check(HeadingsWithin(turn - 0.1f, 0.1f, limit), "headings: 2 pi - 0.1 and 0.1 are close");
    Check(HeadingsWithin(0.0f, turn - 0.001f, limit), "headings: 0 and just under 2 pi are close");
    Check(!HeadingsWithin(0.5f, turn - 0.5f, limit), "headings: a radian apart over 0 is not close");
    Check(!HeadingsWithin(0.0f, 3.14f, limit), "headings: opposite are not close");
    Check(HeadingsWithin(1.0f, 1.5f, limit), "headings: half a radian apart are close");
}

// The flights remembered: the same answers at any time of the clock, its wrap too
void TestClock()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}, std::uint32_t{0xFFFFFFFF}})
    {
        Check(!Forgotten(at, at) && !Forgotten(at, at + 10) && !Forgotten(at, at + REMEMBER_MS),
              "clock: a flight is remembered for its time");
        Check(Forgotten(at, at + REMEMBER_MS + 1), "clock: ... and forgotten after it");
        Check(TooSoon(at, 1000, at) && TooSoon(at, 1000, at + 10) && TooSoon(at, 1000, at + 999),
              "clock: the next flight waits for the interval");
        Check(!TooSoon(at, 1000, at + 1000) && !TooSoon(at, 0, at), "clock: ... and no longer");
    }
}
}  // namespace

int main()
{
    TestBegin();
    TestEscaped();
    TestCornered();
    TestNoWay();
    TestStaysPut();
    TestRooted();
    TestBound();
    TestDue();
    TestEpisode();
    TestHeadings();
    TestGetsAway();
    TestClock();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
