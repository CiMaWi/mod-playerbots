/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC11d-1 (KC.35, KC.34): the warlock's soul shard facts (WarlockShards.h) and the pet rule's
// Summonable (WarlockPetRule.h). Drain Soul's bound by spec, the handout below the keep line, the destroy line, and a
// pet is summonable only with its spell known, a shard where the spell takes one and the mana for the cast (the
// wrong-pet loop's end). Exit code 1 on a failed check.
#include <iostream>
#include <string>

#include "WarlockPetRule.h"
#include "WarlockShards.h"

using namespace WarlockShards;
using WarlockPetRule::Summonable;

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
}  // namespace

int main()
{
    Check(ITEM == 6265, "the shard item");
    // Drain Soul: Affliction under the cap; the others under the keep line and only when no handout makes one
    Check(DrainSoulAllows(true, 25, true), "affliction drains at 25 even when granted");
    Check(!DrainSoulAllows(true, 26, false), "affliction stops at the cap");
    Check(DrainSoulAllows(false, 5, false), "destruction drains below the keep line, not granted");
    Check(!DrainSoulAllows(false, 6, false), "destruction does not drain at the keep line");
    Check(!DrainSoulAllows(false, 0, true), "a granted destruction warlock does not drain, the handout makes it");
    // the handout
    Check(HandoutAllows(true, 0, true), "the handout makes a shard when none is held");
    Check(!HandoutAllows(true, 6, true), "no handout at the keep line");
    Check(!HandoutAllows(false, 0, true), "no handout for a bot not granted");
    Check(!HandoutAllows(true, 0, false), "no handout without bag space");
    // the destroy line
    Check(!TooMany(25) && TooMany(26) && TooMany(27), "destroy from 26");
    Check(PET_RESERVE == 1 && KEEP == 6 && CAP == 26, "the lines");
    // Soul Fire: one shard stays for the pet, except under Decimation (KC.35, KC.40)
    Check(!SoulFireAllows(0, false) && !SoulFireAllows(1, false), "Soul Fire leaves the pet's shard");
    Check(SoulFireAllows(2, false), "Soul Fire with a shard to spare");
    Check(SoulFireAllows(0, true) && SoulFireAllows(1, true), "Soul Fire under Decimation takes no shard");
    // Summonable
    Check(Summonable(true, false, 0, 100, 50), "the imp (no shard) is summonable with none held");
    Check(!Summonable(true, true, 0, 100, 50), "the felguard is not summonable without a shard (the loop's end)");
    Check(Summonable(true, true, 1, 100, 50), "the felguard is summonable with one shard");
    Check(!Summonable(false, true, 3, 100, 50), "an unknown spell is not summonable");
    Check(!Summonable(true, true, 3, 49, 50), "too little mana is not summonable");
    Check(Summonable(true, true, 3, 50, 50), "mana equal to the cost is summonable");

    std::cout << "warlock-shards: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
