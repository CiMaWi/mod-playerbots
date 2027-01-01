/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the move to loot's rules (src/Ai/Base/Actions/MoveToLootRules.h): a target farther than max(loot
// distance, its reach) is beyond reach (planner PN41); a target without a way within the approach's bound is dropped at
// once, one whose order is held is not (PC5); the bot's own kill comes first (PX.14); a chest or a node gives way to a
// wait or a fight for the way (PQ9). A walk that gets no shorter is the walk record's (tests/walk-rules-selftest.cpp).
// The far target was shown live once (planner PN41's runs) and the night check move_to_loot_stalls_per_1000_bot_hours
// (stalls.sql) counts what it leaves.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/move-to-loot-rules-selftest.cpp

#include <cstdio>

#include "MoveToLootRules.h"

namespace
{
using namespace MoveToLootRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}
}  // namespace

int main()
{
    // The bot's own kill (PX.14)
    {
        Check(OwnKill(true, KillReach(true, false)), "the bot's own kill");
        Check(!OwnKill(true, 0.0f), "a corpse that is no kill of its own life");
        Check(!OwnKill(false, KILL_REACH_YARDS), "a node or a chest with a reach");
        Check(Sooner(true, 35.0f, false, 10.0f), "the own kill is fetched before a nearer chest");
        Check(!Sooner(false, 10.0f, true, 35.0f), "a nearer chest does not take the kill's place");
        Check(Sooner(true, 10.0f, true, 35.0f) && !Sooner(true, 35.0f, true, 10.0f), "of two kills the nearer one");
        Check(Sooner(false, 10.0f, false, 35.0f) && !Sooner(false, 35.0f, false, 35.0f),
              "of two others the nearer one, the first at a tie");
    }

    // A chest or a node gives way to a wait or a fight for the way (PQ9); a corpse never does (PX4)
    {
        Check(GivesWay(false, true, false), "a chest: the layer waits for the way: given up");
        Check(GivesWay(false, false, true), "a chest: the layer attacked for the way: given up");
        Check(!GivesWay(false, false, false), "a chest: a free way, or one round a creature, is walked");
        Check(!GivesWay(true, true, false) && !GivesWay(true, false, true), "a corpse is fetched through both");
    }

    // The bound (PN41): beyond max(loot distance, reach) a target is dropped before any path search
    {
        constexpr float LOOT = 15.0f;    // Playerbots.LootDistance's default
        constexpr float SIGHT = 100.0f;  // a chest the chest rule took: min(150, Playerbots.SightDistance)
        Check(!Beyond(14.0f, LOOT, 0.0f), "a corpse within the loot distance is in reach");
        Check(!Beyond(LOOT, LOOT, 0.0f), "the loot distance itself is in reach");
        Check(Beyond(15.5f, LOOT, 0.0f), "a corpse past the loot distance is beyond");
        Check(!Beyond(90.0f, LOOT, SIGHT), "a chest within the rule's sight is in reach");
        Check(Beyond(4150.0f, LOOT, SIGHT), "a chest the bot was carried 4150 yd from is beyond");
        Check(Beyond(16.0f, LOOT, 5.0f) && !Beyond(14.0f, LOOT, 5.0f),
              "a reach below the loot distance changes nothing");
    }

    // planner-5 PY15b (PY.11): the reach of the bot's own kill
    {
        constexpr float LOOT = 15.0f;
        Check(KillReach(true, false) == 40.0f, "a bot that runs its own life reaches its kill at 40 yd");
        Check(KillReach(false, false) == 0.0f, "a bot that serves a master keeps the loot distance");
        Check(KillReach(true, true) == 0.0f, "in an instance the loot distance holds");
        Check(!Beyond(25.0f, LOOT, KillReach(true, false)), "a kill 25 yd off is in reach");
        Check(Beyond(45.0f, LOOT, KillReach(true, false)), "a kill 45 yd off is beyond");
        Check(!Beyond(45.0f, LOOT, KillReach(true, false), true), "steered to its kill: 45 yd off does not drop it");
    }

    // No way within the bound (PC5): dropped at once; a held order (the steering, a passenger, no point in sight) keeps
    // the target; a walk that still runs keeps the turn too (PX4), so that no fight is chosen before the corpse
    {
        constexpr float SIGHT = 100.0f;
        Check(AfterNear(Order::NoWay, 0.0f) == Next::Drop, "no way to a target without a reach: dropped");
        Check(AfterNear(Order::Held, 0.0f) == Next::Keep, "a held order keeps the target");
        Check(AfterNear(Order::Moved, 0.0f) == Next::Walk, "a move made is walked");
        Check(AfterNear(Order::Moved, SIGHT) == Next::Walk, "a move made to a target with a reach is walked");
        Check(AfterNear(Order::NoWay, SIGHT) == Next::AskTarget, "a point round a passed target says nothing of it");
        Check(AfterNear(Order::Held, SIGHT) == Next::AskTarget, "no point in sight: the passed target is asked");
        Check(AfterTarget(Order::NoWay) == Next::Drop, "no way to the passed target itself: dropped");
        Check(AfterTarget(Order::Held) == Next::Keep, "a held order to the target itself keeps it");
        Check(AfterTarget(Order::Moved) == Next::Walk, "a move made to the target itself is walked");
        Check(AfterNear(Order::Walking, 0.0f) == Next::Walk, "a walk that still runs keeps the turn");
        Check(AfterNear(Order::Walking, SIGHT) == Next::Walk, "a running walk to a target with a reach asks no more");
        Check(AfterTarget(Order::Walking) == Next::Walk, "a running walk to the target itself keeps the turn");
        Check(AfterNear(Refused(true), 0.0f) == Next::Walk, "refused while the steering walks the bot: keeps the turn");
        Check(AfterTarget(Refused(true)) == Next::Walk, "the same to the target itself");
        Check(AfterTarget(Refused(false)) == Next::Keep, "refused by another hold of the steering: held");
    }

    // Logic cost LI27g: loot goes before a trip, once per target
    {
        Check(TakesTripWalk(true, false), "the first order to a target takes the trip's walk");
        Check(!TakesTripWalk(true, true), "a later one waits as any other");
        Check(!TakesTripWalk(false, false), "without a trip it waits as any other");
    }

    std::printf("move-to-loot-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
