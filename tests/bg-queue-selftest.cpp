/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Self test of BgQueueRules.h:
// clang++ -std=c++20 -Wall -Wextra -Werror -I src/Bot/Battleground tests/bg-queue-selftest.cpp -o /tmp/t && /tmp/t

#include <cstdio>

#include "BgQueueRules.h"

using BgQueue::Answer;
using BgQueue::Ask;
using BgQueue::SideCount;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool isRight, char const* what)
{
    ++(isRight ? passed : failed);
    if (!isRight)
        std::printf("FAILED: %s\n", what);
}

// Bots ask one after the other, a healer every so many; how many healers the full side has
SideCount Fill(uint32_t slots, int healerEvery)
{
    SideCount side{slots};
    for (int asked = 1; asked <= 400; ++asked)
    {
        bool const heals = healerEvery && asked % healerEvery == 0;
        if (Ask(side, heals) != Answer::Join)
            continue;

        ++side.Members;
        side.Healers += heals;
    }

    return side;
}
}  // namespace

int main()
{
    Check(BgQueue::HealersWanted(10) == 2 && BgQueue::HealersWanted(15) == 3 && BgQueue::HealersWanted(40) == 8 &&
              BgQueue::HealersWanted(3) == 1 && !BgQueue::HealersWanted(0),
          "a fifth of a side heals, one at least");
    Check(Ask({}, true) == Answer::Full, "no match, no queue");
    Check(Ask({10, 10, 0, BgQueue::HEALERS_FIRST_MS}, true) == Answer::Full, "a full side stays full");
    Check(Ask({10, 7, 0, 0}, false) == Answer::Join, "the first spots are for all");
    Check(Ask({10, 8, 0, 0}, false) == Answer::HealersFirst, "the last two for healers");
    Check(Ask({10, 8, 0, 0}, true) == Answer::Join, "who may come");
    Check(Ask({10, 8, 1, 0}, false) == Answer::Join, "with one there, one more spot is free");
    Check(Ask({10, 8, 0, BgQueue::HEALERS_FIRST_MS}, false) == Answer::Join, "nobody waits for healers for long");
    Check(Ask({10, 6, 4, 0}, true) == Answer::EnoughHealers, "not healers alone");
    Check(Ask({10, 6, 4, BgQueue::HEALERS_FIRST_MS}, true) == Answer::Join, "better a healer than nobody");
    Check(Fill(10, 12).Members == 10 && Fill(10, 12).Healers == 2, "few healers around: a side still has two");
    Check(Fill(10, 1).Healers == 4, "only healers around: four at first");
    Check(Fill(40, 5).Healers >= 8, "forty have their eight");
    Check(Fill(10, 0).Members == 8, "none around: eight wait for them");
    std::printf("bg-queue selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
