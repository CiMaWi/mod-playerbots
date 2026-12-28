/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of which Core Hound the raid hits (src/Ai/Raid/MC/MCHoundRules.h, pve-development WPE54).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Raid/MC tests/mc-hound-rules-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <deque>
#include <vector>

#include "MCHoundRules.h"

namespace
{
using namespace McHoundRules;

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

void Rules()
{
    std::vector<Hound> const oneDown = {{1, 90.0f, true}, {2, 40.0f, false}, {3, 60.0f, false}};
    Check(Mark(oneDown, 1) == 3, "the skull leaves a downed hound for the healthiest one");
    Check(Mark(oneDown, 0) == 3, "a downed hound is not marked, also with the most health");
    Check(Mark(oneDown, 2) == 3, "the skull leaves a hound that fell behind");
    Check(Own(oneDown, 7) == 3, "a downed hound and one behind the band are nobody's own");

    std::vector<Hound> const even = {{1, 50.0f, false}, {2, 50.0f - BAND_PCT, false}, {3, 49.0f - BAND_PCT, false}};
    Check(Mark(even, 2) == 2, "the skull stays while its hound is within the band");
    std::vector<int> on(4, 0);
    for (std::uint64_t member = 1; member <= 40; ++member)
        ++on[Own(even, member)];
    Check(on[1] > 10 && on[2] > 10 && !on[3] && !on[0], "the raid spreads over the hounds within the band");

    std::vector<Hound> const fresh = {{1, 90.0f, false}, {2, 85.0f, false}, {3, 80.0f, false}};
    std::vector<Hound> const third = {{1, 90.0f, false}, {2, 85.0f, false}, {3, 70.0f, false}};
    std::vector<Hound> const rose = {{1, 10.0f, false}, {2, 5.0f, false}, {3, 100.0f, false}};
    bool stays = true;
    bool turns = true;
    for (std::uint64_t member = 1; member <= 40; ++member)
    {
        stays = stays && Own(third, member) != 3;
        stays = stays && (Own(fresh, member) == 3 || Own(fresh, member) == Own(third, member));
        turns = turns && Own(rose, member) == 3;
    }
    Check(stays, "when one falls behind only its own members change");
    Check(turns, "all turn to a hound that rose again");

    std::vector<Hound> const allDown = {{1, 1.0f, true}, {2, 1.0f, true}};
    Check(Mark(allDown, 1) == 0 && Own(allDown, 7) == 0, "none stands: no mark, no target");
    Check(Mark({}, 1) == 0 && Own({}, 7) == 0, "no hound: no mark, no target");
}

// The raid of the simulation, by what the lab showed (pve-development WPE54): 23 damage dealers with 10,000 to 14,000 a
// second on their targets, 1,500 to 3,000 a second of area damage and dots on every hound that stands, a change of
// target up to 3 s after its cause
struct Raid
{
    float dps = 12000.0f;
    float area = 2000.0f;
    float lagS = 2.0f;
    std::uint64_t seed = 0;
};

// Seconds until all are down, 300: never. The hounds beyond the first five come 5 s later
float Fight(int count, Raid const& raid)
{
    constexpr float HEALTH = 47160.0f;
    constexpr float STEP = 0.1f;
    constexpr int DEALERS = 23;
    std::vector<Hound> hounds;
    std::vector<float> downFor(count, 0.0f);
    std::vector<std::uint64_t> targets(DEALERS, 0);
    std::deque<std::vector<Hound>> past;
    float seconds = 0.0f;
    for (; seconds < 300.0f; seconds += STEP)
    {
        while (int(hounds.size()) < (seconds < 5.0f ? std::min(count, 5) : count))
            hounds.push_back({100 + raid.seed * 50 + hounds.size(), 100.0f, false});
        past.push_back(hounds);
        if (past.size() > std::size_t(raid.lagS / STEP) + 1)
            past.pop_front();
        if (std::all_of(hounds.begin(), hounds.end(), [](Hound const& hound) { return hound.down; }))
            break;

        std::vector<float> damage(hounds.size(), raid.area * STEP);
        for (int k = 0; k < DEALERS; ++k)
        {
            targets[k] = Own(past.front(), k + 1 + raid.seed * 977);
            for (std::size_t i = 0; i < hounds.size(); ++i)
                if (hounds[i].guid == targets[k])
                    damage[i] += raid.dps / DEALERS * STEP;
        }
        for (std::size_t i = 0; i < hounds.size(); ++i)
        {
            Hound& hound = hounds[i];
            if (hound.down)
            {
                downFor[i] += STEP;
                if (downFor[i] >= 10.0f)
                    hound = {hound.guid, 100.0f, false};
                continue;
            }
            hound.healthPct -= damage[i] / HEALTH * 100.0f;
            if (hound.healthPct <= 0.0f)
            {
                hound = {hound.guid, 1.0f, true};
                downFor[i] = 0.0f;
            }
        }
    }
    return seconds;
}

// Up to two packs at once are the rule's claim, three are only shown. Spread over all that stand, without the band, 43 of
// these 135 raids brought two packs down within a minute
void Simulation()
{
    for (int count : {5, 10, 15})
    {
        float longest = 0.0f;
        for (float dps : {10000.0f, 12000.0f, 14000.0f})
            for (float area : {1500.0f, 2000.0f, 3000.0f})
                for (float lagS : {0.5f, 1.5f, 3.0f})
                    for (std::uint64_t seed = 0; seed < 5; ++seed)
                        longest = std::max(longest, Fight(count, {dps, area, lagS, seed}));
        std::printf("%d hounds: all down after %.0f s at the longest\n", count, longest);
        Check(count > 10 || longest < 60.0f, "one pack and two at once fall together");
    }
}
}  // namespace

int main()
{
    Rules();
    Simulation();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
