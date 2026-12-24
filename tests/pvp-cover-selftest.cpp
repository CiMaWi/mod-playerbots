/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of work in the reach of a player the bot keeps away from (src/Ai/World/Pvp/PvpCoverRules.h, world
// PvP WP67b): whom a threat covers, what a pick does with the covered ones, since when a work found nothing else, and
// when a target is let go. Then whole stays at a place with two camps, driven as the picks drive the rules and with the
// walk's one patience (src/Ai/Steering/ThreatWalkRules.h): the open camp is worked, nothing stays closed for ever, and
// a threat that walks about does not send the bot to and fro. Build (module root):
//   clang++ -std=c++20 -Wall -Wextra -I src/Ai/World/Pvp -I src/Ai/Steering tests/pvp-cover-selftest.cpp
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>

#include "PvpCoverRules.h"
#include "ThreatWalkRules.h"

using namespace WorldPvp;

namespace
{
constexpr uint32_t SECOND = 1000;
constexpr float REACH = 28.0f;  // an unflagged bot's 25 yd and the margin
constexpr float BAND = 30.0f;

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

Cover One(CoverPoint threat)
{
    Cover cover;
    cover.each[0] = threat;
    cover.count = 1;
    cover.reachYards = REACH;
    cover.bandYards = BAND;
    return cover;
}

void TestCovers()
{
    Check(!Covers(Cover(), {0, 0, 0}), "no threat covers nothing");
    Cover cover = One({0, 0, 0});
    Check(Covers(cover, {10, 0, 0}) && Covers(cover, {10, 0, 0}, true), "inside the reach");
    Check(Covers(cover, {REACH + 4, 0, 0}) && !Covers(cover, {REACH + 4, 0, 0}, true),
          "just outside: no new pick, a kept one stays");
    Check(!Covers(cover, {REACH + COVER_PICK_YARDS, 0, 0}), "outside the pick's margin");
    Check(!Covers(cover, {0, 0, BAND + 1}) && Covers(cover, {0, 0, -BAND}), "a threat far above or below covers none");
    cover.each[1] = {100, 0, 0};
    Check(!Covers(cover, {100, 0, 0}), "beyond the count");
    cover.count = 2;
    Check(Covers(cover, {100, 5, 0}) && !Covers(cover, {50, 0, 0}), "each of two threats, not between them");
}

void TestAct()
{
    for (bool const passes : {false, true})
    {
        std::string const way = passes ? " (goes past)" : "";
        Check(ActUnderCover(true, false, passes) == CoverAct::All, "none covered" + way);
        Check(ActUnderCover(false, false, passes) == CoverAct::All, "nothing found" + way);
        Check(ActUnderCover(true, true, passes) == CoverAct::Open, "another one comes first" + way);
    }
    Check(ActUnderCover(false, true, false) == CoverAct::Wait, "only covered ones: wait");
    Check(ActUnderCover(false, true, true) == CoverAct::All, "only covered ones, waited long enough: take");
}

void TestClock()
{
    for (uint32_t const start : {0u, 5000u, 0xFFFFFFFFu - 20 * SECOND})
    {
        std::string const at = " from " + std::to_string(start);
        CoverMemo memo;
        Check(!CoveredForMs(memo, start), "no clock at first" + at);
        Check(NoteCovered(memo, CoverWork::Quest, start), "begins" + at);
        bool again = false;
        for (uint32_t s = 3; s <= 60; s += 3)
            again = NoteCovered(memo, CoverWork::Quest, start + s * SECOND) || again;
        uint32_t const now = start + 60 * SECOND;
        uint32_t const ran = CoveredForMs(memo, now);
        Check(!again && ran >= 60 * SECOND - 1 && ran <= 60 * SECOND, "60 s on looks 3 s apart" + at);
        NoteOpen(memo, CoverWork::Grind);
        Check(CoveredForMs(memo, now) == ran, "another work's find says nothing about this one" + at);
        NoteCovered(memo, CoverWork::Place, now);
        Check(CoveredForMs(memo, now) == ran, "the longest of two" + at);
        CoverMemo walk;
        NoteCovered(walk, CoverWork::Place, start);
        NoteCovered(walk, CoverWork::Place, start + 5 * SECOND);
        Check(CoveredForMs(walk, start + 5 * SECOND) && !CoveredForMs(walk, start + 5 * SECOND, false),
              "a walk's own end counts only where the caller says so" + at);
        Check(CoveredForMs(walk, CoverWork::Place, start + 5 * SECOND) >= 5 * SECOND - 1 &&
                  !CoveredForMs(walk, CoverWork::Quest, start + 5 * SECOND),
              "one work's clock" + at);
        NoteOpen(memo, CoverWork::Quest);
        Check(!CoveredForMs(memo, now), "a find ends it" + at);
        Check(NoteCovered(memo, CoverWork::Quest, now), "begins anew after a find" + at);
        Check(!CoveredForMs(memo, now + COVER_LAPSE_MS), "a gap ends it" + at);
        Check(NoteCovered(memo, CoverWork::Quest, now + COVER_LAPSE_MS), "begins anew after a gap" + at);
    }
}

void TestLetsGo()
{
    CoverMemo memo;
    Check(!LetsGo(memo, true, 0), "a bot that goes past keeps its target");
    Check(LetsGo(memo, false, 0), "let go, at the clock's zero too");
    Check(!LetsGo(memo, false, COVER_LET_GO_MS - 1), "not again at once");
    Check(LetsGo(memo, false, COVER_LET_GO_MS + 1), "again later");
    CoverMemo rows;
    Check(CoverRowDue(rows, 0) && !CoverRowDue(rows, COVER_ROW_MS - 1) && CoverRowDue(rows, COVER_ROW_MS + 1),
          "a row a minute");
}

// --- Stays at a place with two camps, at x = -60 and x = 60 ---

struct Stay
{
    int left = 0;  // kills at each camp
    int right = 0;
    int turns = 0;  // changes of the target's camp
    int longestIdleS = 0;
    int firstCoveredS = -1;  // the first kill in the threat's reach
    uint32_t longestCoveredMs = 0;
};

// A bot that kills one creature after the other: it walks 7 yd/s, a fight takes 10 s. Looks each second
Stay Run(int seconds, std::function<CoverPoint(int)> const& threatAt, std::function<bool(int)> const& flagUp,
         bool oneCamp = false, int gone = 1 << 30)
{
    Stay stay;
    CoverMemo memo;
    SteeringRules::ThreatStop stop;
    float bot = 0.0f;
    int camp = 0;  // the held target: -1 left, 1 right
    int lastCamp = 0;
    int fight = 0;
    int idle = 0;
    for (int s = 0; s < seconds; ++s)
    {
        uint32_t const now = 1000u + static_cast<uint32_t>(s) * SECOND;
        Cover cover = One(threatAt(s));
        cover.count = s < gone ? 1 : 0;
        auto const covered = [&](int at, bool kept) { return Covers(cover, {at * 60.0f, 0, 0}, kept); };
        auto const held = [&](bool waits)
        {
            // Steering::HeldByThreat
            if (!SteeringRules::GoesPast(stop, flagUp(s), true, now) && waits)
                SteeringRules::HoldsUp(stop, flagUp(s), now);
            return stop.passes;
        };
        if (!cover.count)
            SteeringRules::GoesPast(stop, flagUp(s), false, now);
        if (fight)
        {
            if (!--fight)
            {
                ++(camp < 0 ? stay.left : stay.right);
                camp = 0;
            }
            continue;
        }
        if (camp && covered(camp, true) && LetsGo(memo, held(false), now))
            camp = 0;
        if (!camp)
        {
            // The nearer camp first
            int const near = bot > 0.0f && !oneCamp ? 1 : -1;
            int found = 0;
            bool seen = false;
            for (int const at : {near, -near})
            {
                if (at > 0 && oneCamp)
                    continue;
                if (covered(at, false))
                    seen = true;
                else if (!found)
                    found = at;
            }
            if (found)
                NoteOpen(memo, CoverWork::Quest);
            else
                NoteCovered(memo, CoverWork::Quest, now);
            CoverAct const act = ActUnderCover(found, seen, !found && seen && held(true));
            camp = act == CoverAct::Wait ? 0 : found ? found : near;
        }
        stay.longestCoveredMs = std::max(stay.longestCoveredMs, CoveredForMs(memo, now));
        idle = camp ? 0 : idle + 1;
        stay.longestIdleS = std::max(stay.longestIdleS, idle);
        if (!camp)
            continue;
        if (lastCamp && camp != lastCamp)
            ++stay.turns;
        lastCamp = camp;
        float const to = camp * 60.0f;
        bot += std::clamp(to - bot, -7.0f, 7.0f);
        if (bot == to)
        {
            if (covered(camp, true) && stay.firstCoveredS < 0)
                stay.firstCoveredS = s;
            fight = 10;
        }
    }
    return stay;
}

void TestStays()
{
    auto const down = [](int) { return false; };
    auto const up = [](int) { return true; };
    auto const atLeft = [](int) { return CoverPoint{-60, 5, 0}; };

    Stay const work = Run(600, atLeft, down);
    Check(!work.left && work.right > 30 && !work.turns, "the open camp alone is worked, by any bot");
    Check(!work.longestIdleS && !work.longestCoveredMs, "without a wait");

    Stay const alone = Run(600, atLeft, down, true);
    Check(alone.firstCoveredS >= 60 && alone.firstCoveredS < 75 && alone.left > 30,
          "the only camp: waited for 60 s, then worked, without a new wait after each kill");
    Check(alone.longestCoveredMs >= 60 * SECOND, "a giving up at 60 s could read it");
    Stay const flagged = Run(600, atLeft, up, true);
    Check(flagged.firstCoveredS >= 180 && flagged.firstCoveredS < 195, "its flag up: 180 s, not for ever");
    Stay const raised = Run(600, atLeft, [](int s) { return s >= 100; }, true);
    Check(raised.longestIdleS >= 170, "its flag goes up: it waits anew");

    Stay const freed = Run(200, atLeft, up, true, 40);
    Check(freed.longestIdleS <= 41 && freed.left > 10 && freed.firstCoveredS < 0, "the threat goes: at once");

    // Between the camps, 4 yd to and fro over the edge of the left one's reach
    Stay const edge = Run(600, [](int s) { return CoverPoint{-60 + REACH + (s % 2 ? 2.0f : -2.0f), 0, 0}; }, down);
    Check(edge.turns <= 1 && edge.right > 30, "a threat at the edge does not turn the bot round");
    // From camp to camp in 17 s, for ever
    for (int const period : {20, 34, 60, 120})
    {
        Stay const walks = Run(
            1200,
            [period](int s)
            {
                float const t = static_cast<float>(s % (2 * period)) / static_cast<float>(period);
                return CoverPoint{-60 + 120 * (t < 1.0f ? t : 2.0f - t), 0, 0};
            },
            down);
        Check(walks.turns <= 1200 / static_cast<int>(COVER_LET_GO_MS / SECOND) / 2,
              "a threat that walks about, period " + std::to_string(period) + ": turns " + std::to_string(walks.turns));
        Check(walks.left + walks.right > 15, "... and the bot works, period " + std::to_string(period) + ": " +
                                                 std::to_string(walks.left + walks.right));
    }
}
}  // namespace

int main()
{
    TestCovers();
    TestAct();
    TestClock();
    TestLetsGo();
    TestStays();
    std::printf("pvp-cover: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
