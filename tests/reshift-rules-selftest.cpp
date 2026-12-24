/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class matchups VM28: when a druid takes its form again against a root or snare
// (src/Ai/Class/Druid/Action/ReshiftRules.h). Not with the target in melee reach unless the druid flees, not soon after
// the last one; a fight in which the snare comes back at once never shows two in a row. Exit code 1 on a failed check.
#include <cstdint>
#include <iostream>
#include <string>

#include "ReshiftRules.h"

using ReshiftRules::Facts;
using ReshiftRules::PAUSE_MS;
using ReshiftRules::Worth;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

void Reach()
{
    Check(Worth({true, false, false, false, 0}), "a cat kept from its target shifts");
    Check(!Worth({true, true, false, false, 0}), "a cat with its target in reach fights on");
    Check(Worth({true, true, true, false, 0}), "one that flees shifts beside its target");
    Check(Worth({false, true, false, false, 0}), "a moonkin shifts with an enemy in reach: it wants to leave");
}

void Pause()
{
    Check(!Worth({true, false, false, true, 0}), "not in the moment of the last one");
    Check(!Worth({true, false, false, true, PAUSE_MS - 1}), "not before the pause is over");
    Check(Worth({true, false, false, true, PAUSE_MS}), "again after the pause");
    Check(!Worth({true, false, true, true, PAUSE_MS - 1}), "the pause holds for one that flees");
    Check(!Worth({false, false, false, true, PAUSE_MS - 1}), "the pause holds for a moonkin");
}

// The snare is back at once and the target stays out of reach: a global cooldown a step, 60 s
void NoLoop()
{
    constexpr uint32_t GLOBAL_COOLDOWN_MS = 1500;
    bool shifted = false;
    uint32_t last = 0;
    int row = 0;
    int longest = 0;
    int count = 0;
    for (uint32_t now = 0; now < 60000; now += GLOBAL_COOLDOWN_MS)
    {
        if (Worth({true, false, false, shifted, now - last}))
        {
            shifted = true;
            last = now;
            ++count;
            longest = ++row > longest ? row : longest;
        }
        else
            row = 0;
    }
    Check(longest == 1, "never two in a row");
    Check(count == 10, "one in a pause: " + std::to_string(count));
}
}  // namespace

int main()
{
    Reach();
    Pause();
    NoLoop();
    std::cout << "reshift-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
