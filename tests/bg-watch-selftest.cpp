/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// What is remembered of a match (src/Bot/Battleground/MatchWatch.h).
// g++ -std=c++20 -I src/Bot/Battleground tests/bg-watch-selftest.cpp -o /tmp/bg-watch && /tmp/bg-watch

#include <cstdio>

#include "MatchWatch.h"
#include "WaveRules.h"

using namespace BgSide;

namespace
{
constexpr Team BLUE = 0;
constexpr Team RED = 1;
constexpr uint32_t MINUTE_MS = 60000;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

void TestPlace()
{
    PlaceWatch place;
    Check(!place.See(NO_TEAM, NO_TEAM, 0, MINUTE_MS), "nobody's at the start is no news");
    Check(place.See(NO_TEAM, BLUE, 1000, MINUTE_MS), "an assault is news");
    Check(place.Owner() == NO_TEAM && place.Assault() == BLUE && place.TurnsAtMs() == 61000, "its minute runs");
    Check(!place.See(NO_TEAM, BLUE, 2000, MINUTE_MS) && place.TurnsAtMs() == 61000, "the minute keeps its end");
    Check(place.See(NO_TEAM, RED, 3000, MINUTE_MS) && place.TurnsAtMs() == 63000, "the other side starts it anew");
    Check(place.See(RED, NO_TEAM, 63000, MINUTE_MS) && place.Owner() == RED && place.TurnsAtMs() == 0, "it turned");
    place.See(NO_TEAM, BLUE, 70000, MINUTE_MS);
    Check(place.Owner() == RED && place.Assault() == BLUE, "under assault it is still theirs");
    place.See(RED, NO_TEAM, 80000, MINUTE_MS);
    Check(place.Owner() == RED && place.Assault() == NO_TEAM, "defended");
    place.See(NO_TEAM, BLUE, 90000, MINUTE_MS);
    place.See(BLUE, NO_TEAM, 150000, MINUTE_MS);
    Check(place.Owner() == BLUE, "lost to the other side");
}

void TestFlag()
{
    FlagWatch flag;
    Check(flag.See(1, 1000) && !flag.See(1, 5000) && flag.SinceMs() == 1000, "time runs from the change");
    Check(flag.See(3, 9000) && flag.SinceMs() == 9000, "and anew from the next");
}

void TestCaptures()
{
    CaptureWatch captures;
    Check(!captures.See({0, 0}) && captures.Last() == NO_TEAM, "none yet");
    Check(captures.See({0, 1}) && captures.Last() == RED, "red scored");
    Check(captures.See({1, 1}) && captures.Last() == BLUE, "blue scored last");
}

void TestWave()
{
    Check(!ReleasesNow(1s, 20s), "a wave far off: the body waits");
    Check(!ReleasesNow(1s, 7s), "in time for the wave after the usual wait");
    Check(ReleasesNow(1s, 6900ms), "it would miss the wave: it goes now");
    Check(!ReleasesNow(0s, 5s), "but not in the moment of death");
    Check(!ReleasesNow(1s, 900ms), "a wave it cannot reach any more: the usual wait");
    Check(ReleasesNow(6s, 20s), "the usual wait is over");
    Check(!ReleasesNow(5s, std::nullopt) && ReleasesNow(6s, std::nullopt), "without a clock the usual wait");
    Check(!AsksGraveyardAgain(true, false, 615.0f), "a ghost with a guide in reach stays");
    Check(!AsksGraveyardAgain(false, true, 615.0f), "a teleport runs already");
    Check(!AsksGraveyardAgain(false, false, AT_GRAVEYARD_YARDS), "it stands at its own graveyard");
    Check(AsksGraveyardAgain(false, false, 615.0f), "no guide and far off: it asks again");
}
}  // namespace

int main()
{
    TestPlace();
    TestFlag();
    TestCaptures();
    TestWave();
    std::printf("bg-watch selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
