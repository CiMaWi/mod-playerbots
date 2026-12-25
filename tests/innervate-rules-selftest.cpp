/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Self-test of the Innervate receiver rule (class combat KE5a, InnervateRules.h), run by the hub's
// tools/selftests.js

#include <iostream>
#include <vector>

#include "InnervateRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}

using InnervateRules::Healer;
using InnervateRules::NOBODY;
using InnervateRules::SELF;

int Pick(std::vector<Healer> const& healers, float own, bool ownHas = false)
{
    return InnervateRules::Receiver(healers, own, ownHas, 40.0f, 40.0f);
}

// a druid in a feral form: itself only below 15 %
int Feral(std::vector<Healer> const& healers, float own)
{
    return InnervateRules::Receiver(healers, own, false, 40.0f, 15.0f);
}

bool Lower(std::vector<Healer> const& healers, float own) { return InnervateRules::HealerLower(healers, own, 40.0f); }
}  // namespace

int main()
{
    // {mana %, alive, in reach, has Innervate}
    Check(Pick({{30, true, true, false}, {20, true, true, false}}, 80) == 1, "the healer with the least mana");
    Check(Pick({{45, true, true, false}}, 80) == NOBODY, "a healer at 40 % or more gets none");
    Check(Pick({{30, true, true, false}}, 20) == SELF && Pick({{30, true, true, false}}, 30) == SELF,
          "a healer that is not lower than the druid: the druid keeps it");
    Check(Pick({{30, true, true, false}}, 60) == 0, "a healer low on mana with the druid above the line");
    Check(Pick({{10, true, true, true}, {30, true, true, false}}, 80) == 1, "not onto a running Innervate");
    Check(Pick({{10, false, true, false}, {10, true, false, false}}, 80) == NOBODY, "not the dead or out of reach");
    Check(Pick({}, 39) == SELF && Pick({}, 40) == NOBODY, "the druid itself below 40 %");
    Check(Pick({}, 20, true) == NOBODY && Pick({{10, true, true, false}}, 20, true) == 0,
          "the druid with an Innervate of its own gets none, a healer still does");
    Check(Feral({}, 15) == NOBODY && Feral({}, 14) == SELF && Feral({{30, true, true, false}}, 35) == 0,
          "a feral druid takes it itself only below 15 %, a healer gets it as ever");
    Check(Lower({{30, true, true, false}}, 60) && !Lower({{30, true, true, false}}, 30) &&
              !Lower({{5, false, true, false}, {5, true, false, false}}, 60),
          "before a drink: a healer of the group is lower");
    Check(!Lower({{40, true, true, false}}, 60), "before a drink: a healer at 40 % or more holds nothing back");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
