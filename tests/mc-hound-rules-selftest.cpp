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
    Check(Mark(oneDown, 1) == 3, "the skull leaves a downed hound for the one with the most health");
    Check(Mark(oneDown, 0) == 3, "a downed hound is not marked, also with the most health");
    Check(Spared(oneDown, 1), "a downed hound is spared");
    Check(Mark(oneDown, 2) == 2, "the skull stays while its hound stands above the floor");
    Check(!Spared(oneDown, 2) && !Spared(oneDown, 3), "hounds above the floor are hit");

    std::vector<Hound> const oneLow = {{1, FLOOR_PCT, false}, {2, FLOOR_PCT + 1.0f, false}};
    Check(Spared(oneLow, 1), "a hound at the floor is spared while another is above it");
    Check(!Spared(oneLow, 2), "the one above it is hit");
    Check(Mark(oneLow, 1) == 2, "the skull leaves a hound at the floor");

    std::vector<Hound> const finish = {{1, 4.0f, false}, {2, 9.0f, false}, {3, 5.0f, true}};
    Check(!Levelling(finish), "all at the floor: the finish");
    Check(!Spared(finish, 1) && !Spared(finish, 2), "the finish spares no standing hound");
    Check(Spared(finish, 3), "the finish spares a downed one");
    Check(Mark(finish, 1) == 1, "the skull stays in the finish while its hound stands");
    Check(Mark(finish, 3) == 2, "the finish goes on with the most health");

    Check(Own(finish, 7) == 1 || Own(finish, 7) == 2, "a member's own hound stands");
    std::vector<Hound> const fresh = {{1, 90.0f, false}, {2, 80.0f, false}, {3, 70.0f, false}};
    std::vector<Hound> const third = {{1, 90.0f, false}, {2, 80.0f, false}, {3, 5.0f, false}};
    bool stays = true;
    std::vector<int> on(4, 0);
    for (std::uint64_t member = 1; member <= 40; ++member)
    {
        ++on[Own(fresh, member)];
        stays = stays && (Own(fresh, member) == 3 || Own(fresh, member) == Own(third, member));
        stays = stays && Own(third, member) != 3;
    }
    Check(on[1] > 5 && on[2] > 5 && on[3] > 5, "the raid spreads over the hounds");
    Check(stays, "when one is spared only its own members change");
    Check(!AreaWaits(fresh) && AreaWaits(third), "area damage waits while one is spared");
    Check(!AreaWaits(finish), "area damage goes on in the finish");

    std::vector<Hound> const allDown = {{1, 1.0f, true}, {2, 1.0f, true}};
    Check(Mark(allDown, 1) == 0 && Own(allDown, 7) == 0, "none stands: no mark, no target");
    Check(Mark({}, 1) == 0, "no hound: no mark");
    Check(!Spared(finish, 9), "an unknown creature is not spared");

    bool someHit = true;
    for (int a = 0; a <= 100; a += 5)
        for (int b = 0; b <= 100; b += 5)
        {
            std::vector<Hound> const two = {{1, float(a), false}, {2, float(b), false}};
            someHit = someHit && (!Spared(two, 1) || !Spared(two, 2));
        }
    Check(someHit, "never are all standing hounds spared");
}

// The raid of the simulation, its numbers assumed: 28 damage dealers, a part of the damage area damage on every hound
// that stands, each member acting on what it saw lagS ago and losing a second at a change of target
struct Raid
{
    float dps = 12000.0f;
    float areaShare = 0.5f;
    float lagS = 1.5f;
    std::uint64_t seed = 0;
    bool spread = true;  // false: all on the skull and area damage without a rule (the first live run)
};

// Seconds until all are down, 300: never
float Fight(int count, Raid const& raid, float floorPct = FLOOR_PCT)
{
    constexpr float HEALTH = 47160.0f;
    constexpr float STEP = 0.1f;
    constexpr int DEALERS = 28;
    std::vector<Hound> hounds;
    for (int i = 0; i < count; ++i)
        hounds.push_back({100 + raid.seed * 50 + i, 100.0f, false});
    std::vector<float> downFor(count, 0.0f);
    std::vector<std::uint64_t> targets(DEALERS, 0);
    std::vector<float> lost(DEALERS, 0.0f);
    std::deque<std::vector<Hound>> past;
    std::uint64_t skull = 0;
    float seconds = 0.0f;
    for (; seconds < 300.0f; seconds += STEP)
    {
        past.push_back(hounds);
        if (past.size() > std::size_t(raid.lagS / STEP) + 1)
            past.pop_front();
        std::vector<Hound> const& seen = past.front();
        if (std::all_of(hounds.begin(), hounds.end(), [](Hound const& hound) { return hound.down; }))
            break;

        std::vector<float> damage(count, 0.0f);
        skull = Mark(seen, skull, floorPct);
        for (int k = 0; k < DEALERS; ++k)
        {
            std::uint64_t const target = raid.spread ? Own(seen, k + 1 + raid.seed * 977, floorPct) : skull;
            if (target != targets[k])
            {
                targets[k] = target;
                lost[k] = 1.0f;
            }
            if (lost[k] > 0.0f)
            {
                lost[k] -= STEP;
                continue;
            }
            for (int i = 0; i < count; ++i)
                if (hounds[i].guid == target)
                    damage[i] += raid.dps * (1.0f - raid.areaShare) / DEALERS * STEP;
        }
        bool const area = !raid.spread || !AreaWaits(seen, floorPct);
        for (int i = 0; i < count; ++i)
        {
            Hound& hound = hounds[i];
            if (hound.down)
            {
                downFor[i] += STEP;
                if (downFor[i] >= 10.0f)
                    hound = {hound.guid, 100.0f, false};
                continue;
            }
            if (area)
                damage[i] += raid.dps * raid.areaShare / float(count) * STEP;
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

// How many of the raids bring them down within two minutes, in percent
float Success(int count, bool spread, float floorPct)
{
    int within = 0;
    int all = 0;
    for (float dps : {8000.0f, 12000.0f, 16000.0f})
        for (float areaShare : {0.3f, 0.5f, 0.65f})
            for (float lagS : {0.5f, 1.5f, 2.5f})
                for (std::uint64_t seed = 0; seed < 3; ++seed)
                {
                    ++all;
                    if (Fight(count, {dps, areaShare, lagS, seed, spread}, floorPct) < 120.0f)
                        ++within;
                }
    return 100.0f * float(within) / float(all);
}

void Simulation()
{
    for (int count : {5, 10})
        for (float floorPct : {15.0f, 20.0f, 25.0f, 30.0f})
            std::printf("%d hounds, floor %.0f%%: all down within 120 s in %.0f %% of the raids\n", count, floorPct,
                        Success(count, true, floorPct));

    Check(Success(5, true, FLOOR_PCT) == 100.0f, "one pack falls together");
    Check(Success(10, true, FLOOR_PCT) >= 90.0f, "two packs fall together in the model");
    // Two packs: only the rule in the model. A live fight with two at once did not end (pve-development WPE54, run 2)
    // The model shows what the live run showed: all on one mark and area damage without a rule never end it
    Check(Fight(5, {15000.0f, 0.5f, 1.5f, 0, false}, 15.0f) >= 300.0f, "the raid on one mark does not end the fight");
}
}  // namespace

int main()
{
    Rules();
    Simulation();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
