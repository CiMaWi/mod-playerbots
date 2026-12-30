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

    // WJ20a, a party of five in a fight: every set of dead roles (bit 1 tank, 2 healer, 4 damage dealer)
    using RaiseOrderRules::FightRank;
    using RaiseOrderRules::NO_RAISE;
    for (int dead = 1; dead < 8; ++dead)
    {
        bool const tankAlive = !(dead & 1);
        bool const healerAlive = !(dead & 2);
        int pick = 0;
        int lowest = 0;
        for (int role : {1, 2, 4})
        {
            if (!(dead & role))
                continue;
            int const rank = FightRank(false, role == 1, role == 2, tankAlive, healerAlive);
            if (rank != NO_RAISE && (!pick || rank < lowest))
            {
                pick = role;
                lowest = rank;
            }
        }
        int const expected = dead & 2 ? 2 : dead & 1 ? 1 : 0;
        Check(pick == expected, "in a fight of five: the healer, else the tank, else the damage dealer is left");
    }
    Check(FightRank(false, false, false, false, true) != NO_RAISE &&
              FightRank(false, false, false, true, false) != NO_RAISE,
          "a damage dealer is raised while the tank or the healer is not alive (and not to be raised itself)");
    Check(FightRank(false, false, false, true, true) == NO_RAISE, "tank and healer alive: Rebirth is kept");
    Check(FightRank(true, false, false, true, true) < FightRank(false, false, true, false, false),
          "the master first here too");

    using RaiseOrderRules::FightNearlyOver;
    Check(FightNearlyOver(1, RaiseOrderRules::LAST_ATTACKER_PCT - 1.0f), "one attacker nearly dead: nearly over");
    Check(!FightNearlyOver(1, RaiseOrderRules::LAST_ATTACKER_PCT), "one attacker with health left: not over");
    Check(!FightNearlyOver(2, 1.0f), "two attackers: not over");
    Check(!FightNearlyOver(0, 0.0f), "no attacker known: not judged over");

    // GD.14: a bot under "wait here" in a dungeon
    using RaiseOrderRules::MayRaise;
    Check(MayRaise(true, false, false), "in a dungeon, nobody waits: raised as before");
    Check(!MayRaise(true, true, false), "a waiting healer raises nobody");
    Check(!MayRaise(true, false, true), "a dead waiting bot is not raised");
    Check(MayRaise(false, true, false) && MayRaise(false, false, true), "outside a dungeon stay holds only the feet");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
