/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the rated arena team rule (src/Ai/World/Rpg/ContentLocks.h, GP17) at the caps 60, 70 and 80: no
// bot below the cap, no class without a set of its own in an open PvP gear step, and without a step list (tier 12, no
// module) every class at the cap, as before. Exit code 1 on a failed check.
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ContentLocks.h"

namespace
{
int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

constexpr std::uint8_t Warrior = 1;
constexpr std::uint8_t Paladin = 2;
constexpr std::uint8_t Rogue = 4;
constexpr std::uint8_t Priest = 5;
constexpr std::uint8_t DeathKnight = 6;
constexpr std::uint8_t Druid = 11;
// item_template.AllowableClass of an item every class can use, and of one for priests and death knights (36)
constexpr std::uint16_t AllClasses = 1535;

using ContentLocks::ClassBit;
using ContentLocks::PvpStepItem;

// A step list like tier 1's: a set for warriors, rogues and druids, a weapon for all, a piece two classes share
std::vector<PvpStepItem> EarlySteps()
{
    return {{1, 1, ClassBit(Warrior)},
            {2, 1, ClassBit(Rogue)},
            {3, 1, ClassBit(Druid)},
            {4, 1, AllClasses},
            {5, 1, static_cast<std::uint16_t>(ClassBit(Priest) | ClassBit(DeathKnight))}};
}
}  // namespace

int main()
{
    using ContentLocks::ArenaTeamAllowed;
    using ContentLocks::LockSet;

    LockSet open;  // tier 12 or no module: no step list
    LockSet early;
    early.SetPvpItems(EarlySteps());
    LockSet later = early;
    std::vector<PvpStepItem> laterItems = EarlySteps();
    laterItems.push_back({6, 8, ClassBit(DeathKnight)});
    later.SetPvpItems(laterItems);

    Check(ContentLocks::PvpSetClasses(early.pvpItems) == (ClassBit(Warrior) | ClassBit(Rogue) | ClassBit(Druid)),
          "a set is an item of one class alone; weapons for all and shared pieces are none");

    for (std::uint32_t cap : {60u, 70u, 80u})
    {
        std::string const at = " at cap " + std::to_string(cap);
        std::uint8_t const level = static_cast<std::uint8_t>(cap);

        // No team below the cap, at any step list
        Check(!ArenaTeamAllowed(open, static_cast<std::uint8_t>(cap - 1), Warrior, cap),
              "a bot one level below the cap is refused" + at);
        Check(!ArenaTeamAllowed(early, static_cast<std::uint8_t>(cap - 10), Warrior, cap),
              "a bot ten levels below the cap is refused" + at);
        Check(ArenaTeamAllowed(early, level, Warrior, cap), "a warrior at the cap with a set is allowed" + at);

        // None of a class without a set: a death knight waits for a step with its own set; a paladin has none here
        Check(!ArenaTeamAllowed(early, level, DeathKnight, cap), "a death knight without a set is refused" + at);
        Check(!ArenaTeamAllowed(early, level, Paladin, cap), "a class with only weapons for all is refused" + at);
        Check(!ArenaTeamAllowed(early, level, Priest, cap), "a class with only a shared piece is refused" + at);
        Check(ArenaTeamAllowed(later, level, DeathKnight, cap), "a death knight with its set is allowed" + at);

        // The same teams as today without a step list: every class at the cap
        for (std::uint8_t cls : {Warrior, Paladin, Rogue, Priest, DeathKnight, Druid})
            Check(ArenaTeamAllowed(open, level, cls, cap),
                  "class " + std::to_string(cls) + " at the cap is allowed without a step list" + at);
    }

    // Bots above the cap (a lab whose tier was lowered) count as at it
    Check(ArenaTeamAllowed(early, 80, Rogue, 60), "a bot above the cap is allowed");
    // An unknown class has no bit and no set
    Check(!ArenaTeamAllowed(early, 60, 0, 60) && ArenaTeamAllowed(open, 60, 0, 60),
          "class 0 has no set; without a step list it is not asked");

    std::cout << "arena-team-rule: " << (checks - failed) << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
