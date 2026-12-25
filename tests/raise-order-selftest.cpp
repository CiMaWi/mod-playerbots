/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Self-test of the order a bot raises the dead in (class combat KE5c, RaiseOrderRules.h), run by the hub's
// tools/selftests.js

#include <iostream>

#include "RaiseOrderRules.h"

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
}  // namespace

int main()
{
    using RaiseOrderRules::Rank;
    // {master, can raise in a fight, tank, healer, in a fight}
    int const druid = Rank(false, true, false, false, true);
    int const tank = Rank(false, false, true, false, true);
    int const healer = Rank(false, false, false, true, true);
    int const other = Rank(false, false, false, false, true);
    Check(druid < tank && tank < healer && healer < other, "in a fight: who can raise, the tank, the healer, the rest");
    Check(Rank(true, false, false, false, true) < druid && Rank(true, false, false, false, false) == 0,
          "the master first, in and out of a fight");
    Check(Rank(false, true, true, true, true) == druid, "a tank or healer that can raise counts as one that can");
    Check(Rank(false, false, false, true, false) < Rank(false, false, true, false, false) &&
              Rank(false, false, true, false, false) < Rank(false, false, false, false, false),
          "out of a fight: the healer, the tank, the rest");
    Check(Rank(false, true, false, false, false) == Rank(false, false, false, false, false),
          "out of a fight raising in a fight counts for nothing");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
