/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR17 (BesetRules.h): when a bot puts armor before damage, and how long.

#include <iostream>
#include <string>

#include "BesetRules.h"

using namespace BesetRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

Facts Beaten(std::uint32_t enemies, float health, float liveS)
{
    Facts facts;
    facts.enemies = enemies;
    facts.physicalShare = 1.0f;
    facts.health = health;
    facts.liveS = liveS;
    facts.quietMs = 0;
    return facts;
}
}  // namespace

int main()
{
    Check(!Holds(false, Facts{}), "nobody there");
    Check(!Holds(false, Beaten(1, 100.0f, 60.0f)), "one enemy on a healthy bot");
    Check(!Holds(false, Beaten(1, BEGIN_HEALTH, 60.0f)), "at the health line");
    Check(Holds(false, Beaten(1, BEGIN_HEALTH - 1.0f, 60.0f)), "below the health line");
    Check(Holds(false, Beaten(1, 100.0f, BEGIN_LIVE_S - 1.0f)), "it dies soon");
    Check(Holds(false, Beaten(2, 100.0f, 60.0f)), "two on it");
    Facts spells = Beaten(2, 30.0f, 4.0f);
    spells.physicalShare = PHYSICAL_SHARE - 0.1f;
    Check(!Holds(false, spells), "armor stops no spells");
    Check(!Holds(false, Beaten(0, 30.0f, 4.0f)), "hurt and left alone");

    Facts left = Beaten(0, 100.0f, 60.0f);
    left.quietMs = QUIET_MS - 1;
    Check(Holds(true, left), "a short pause changes nothing");
    left.quietMs = QUIET_MS;
    Check(!Holds(true, left), "left alone long enough");
    Check(Holds(true, spells), "once begun it holds while they are on it");

    std::cout << "beset-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
