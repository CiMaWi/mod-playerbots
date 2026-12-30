/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the answer to a finder proposal (src/Ai/Base/Actions/LfgAnswerRules.h): every combination of
// "can accept" and "silent" at the waits around the limit. Exit code 1 on a failed check.
#include <cstdint>
#include <iostream>

#include "LfgAnswerRules.h"

using LfgAnswerRules::Answer;

int main()
{
    struct Case
    {
        bool canAccept;
        bool silent;
        std::uint32_t waited;
        Answer expected;
    };

    Answer const wait = Answer::Wait;
    Answer const yes = Answer::Accept;
    Answer const no = Answer::Decline;
    Case const cases[] = {
        {true, false, 0, yes},   {true, false, 29, yes},  {true, false, 30, yes},  {true, false, 31, yes},
        {true, false, 40, yes},  {true, true, 0, yes},    {true, true, 29, yes},   {true, true, 30, yes},
        {true, true, 31, yes},   {true, true, 40, yes},   {false, false, 0, wait}, {false, false, 29, wait},
        {false, false, 30, no},  {false, false, 31, no},  {false, false, 40, no},  {false, true, 0, wait},
        {false, true, 29, wait}, {false, true, 30, wait}, {false, true, 31, wait}, {false, true, 40, wait},
    };

    int checks = 0;
    int failed = 0;
    for (Case const& c : cases)
    {
        ++checks;
        Answer const got = LfgAnswerRules::AnswerProposal(c.canAccept, c.silent, c.waited);
        if (got == c.expected)
            continue;

        ++failed;
        std::cout << "FAIL canAccept " << c.canAccept << " silent " << c.silent << " waited " << c.waited << ": got "
                  << static_cast<int>(got) << ", want " << static_cast<int>(c.expected) << "\n";
    }

    std::cout << "LFG ANSWER selftest: " << checks << " checks, " << failed << " failed (" << (failed ? "FAIL" : "PASS")
              << ")\n";
    return failed ? 1 : 0;
}
