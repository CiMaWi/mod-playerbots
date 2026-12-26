/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The guard of a quest giver's scene (questing-coverage WQC1 `escort`): its verdicts and whole scenes played look by
// look. Standalone:
//   clang-cl /std:c++20 /EHsc /W4 /I src/Ai/World/Rpg tests/quest-guard-selftest.cpp

#include <cstdio>
#include <string>

#include "QuestGuardRules.h"

using namespace Planner::QuestGuard;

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

constexpr std::uint32_t START = 5000;
constexpr std::uint32_t LOOK = 1000;

Act Once(Seen const& seen)
{
    Run run{START, START, START};
    return Verdict(run, seen, START + LOOK);
}

// Plays `looks` looks of one second; the act of the last, or the first that ends the guard, and when it came
template <typename See>
std::pair<Act, std::uint32_t> Play(std::uint32_t looks, See see)
{
    Run run{START, START, START};
    Act act = Act::Stay;
    for (std::uint32_t i = 1; i <= looks; ++i)
    {
        act = Verdict(run, see(i), START + i * LOOK);
        if (act == Act::Done || act == Act::Lost)
            return {act, i};
    }
    return {act, looks};
}

void Verdicts()
{
    Check(Once({}) == Act::Stay, "beside a giver that stands: stay");
    Check(Once({.yards = FAR_YARDS + 1.0f, .moving = true}) == Act::CloseUp, "the giver walks off: close up");
    Check(Once({.open = false, .attacked = true}) == Act::Done, "a ready or failed quest ends the guard first");
    Check(Once({.yards = 30.0f, .moving = true, .attacked = true, .needsRest = true}) == Act::Defend,
          "an attacked giver is defended before the bot closes up or rests");
    Check(Once({.yards = REST_YARDS, .moving = true, .needsRest = true}) == Act::Rest, "a hurt bot rests near it");
    Check(Once({.yards = REST_YARDS + 1.0f, .moving = true, .needsRest = true}) == Act::CloseUp,
          "too far behind, the bot closes up though hurt");
    Check(Once({.present = false}) == Act::Await, "a giver out of sight for a moment is awaited");
    Check(Once({.yards = LOST_YARDS}) == Act::Lost, "a scene beyond every bound is lost");
    Check(Once({.yards = 4.0f, .follows = true}) == Act::Lead, "a giver that follows the bot is led");
    Check(Once({.yards = FAR_YARDS + 1.0f, .moving = true, .follows = true}) == Act::Stay,
          "a follower that fell behind is waited for");
    Check(Once({.yards = 4.0f, .attacked = true, .follows = true}) == Act::Defend, "an attacked follower is defended");
    Run led{START, START, START};
    Verdict(led, {.yards = 4.0f, .moving = true, .follows = true}, START + LOOK);
    Check(Verdict(led, {.yards = 4.0f}, START + 2 * LOOK) == Act::Rouse, "a follower that stopped is roused");
    Check(Verdict(led, {.yards = FAR_YARDS + 1.0f}, START + 3 * LOOK) == Act::CloseUp,
          "the bot goes back to one that stopped far behind");
}

void Scenes()
{
    auto const walk = Play(600, [](std::uint32_t i) { return Seen{.yards = 8.0f, .moving = i % 60 < 40}; });
    Check(walk.first == Act::Stay && walk.second == 600, "ten minutes of a walk with halts are guarded");
    auto const idle = Play(600, [](std::uint32_t) { return Seen{.yards = 4.0f}; });
    Check(idle.first == Act::Lost && idle.second == QUIET_MS / LOOK, "a scene that never began is lost at the quiet");
    auto const waves = Play(900, [](std::uint32_t i) { return Seen{.yards = 4.0f, .attacked = i % 170 == 0}; });
    Check(waves.first == Act::Stay, "waves on a standing giver keep the scene");
    auto const dies = Play(600, [](std::uint32_t i) { return Seen{.present = i < 50, .moving = true}; });
    Check(dies.first == Act::Lost && dies.second == 49 + GONE_MS / LOOK, "a giver that died is lost after the wait");
    auto const shifts = Play(100, [](std::uint32_t i) { return Seen{.present = i < 50 || i > 60, .moving = true}; });
    Check(shifts.first == Act::Stay, "a giver gone for ten seconds comes back");
    auto const endless = Play(3600, [](std::uint32_t) { return Seen{.moving = true}; });
    Check(endless.first == Act::Lost && endless.second == LONGEST_MS / LOOK, "a walk without an end has a bound");
    // The clock's wrap: the looks count as before
    Run run{0xFFFFF000u, 0xFFFFF000u, 0xFFFFF000u};
    Check(Verdict(run, {.moving = true}, 200) == Act::Stay, "the millisecond clock's wrap ends nothing");
}

// Planner PQ18: what the bot loots beside the scene, and the scene's last word
void Loots()
{
    Check(MayLoot({.yards = 6.0f, .lootYards = 8.0f}), "a corpse beside a giver at peace is looted");
    Check(MayLoot({.yards = FAR_YARDS, .lootYards = FAR_YARDS}), "up to the distance the bot closes up from");
    Check(!MayLoot({.object = true, .yards = 6.0f}), "no chest, vein or herb, however near");
    Check(!MayLoot({.attacked = true, .yards = 6.0f}), "no corpse while the giver is attacked");
    Check(!MayLoot({.yards = FAR_YARDS + 1.0f}), "no corpse while the giver walks away");
    Check(!MayLoot({.yards = 6.0f, .lootYards = FAR_YARDS + 1.0f}), "no corpse far from the giver");
    Check(!MayLoot({.present = false}), "no corpse while the giver is out of sight");
    // A bot that may not loot has the guard's verdict to follow: the giver walks off or is attacked
    Check(Once({.yards = FAR_YARDS + 1.0f, .moving = true}) == Act::CloseUp && !MayLoot({.yards = FAR_YARDS + 1.0f}),
          "a loot is held where the bot closes up");
}

void Ends()
{
    Check(EndWord(true, false, true) == std::string("ready"), "a ready quest is ready whatever became of the giver");
    Check(EndWord(false, true, false) == std::string("played"), "the scene is done, the quest not");
    Check(EndWord(false, false, true) == std::string("died"), "a quest failed by its giver's death says so");
    Check(EndWord(false, false, false) == std::string("failed"), "a quest failed with its giver alive");
}
}  // namespace

int main()
{
    Verdicts();
    Scenes();
    Loots();
    Ends();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
