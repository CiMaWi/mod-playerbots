/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the context swap's rule (src/Bot/Factory/LoadoutRules.h, loadouts WLO3): the wanted group per
// map kind; the step per state (swap, defer, wait, refuse, nothing); the rows it names; a round trip arrival, leave,
// login ends on group 1; and a sequence property: from any start, with random moments and random states, every
// moment that finds the bot able leaves the wanted group active, and no step ever swaps an unable bot.
#include <cstdint>
#include <iostream>
#include <random>
#include <string>

#include "LoadoutRules.h"

using LoadoutRules::SwapInput;
using LoadoutRules::SwapStep;
using LoadoutRules::SwapStepOf;
using LoadoutRules::WantedGroup;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

SwapInput Able(uint8_t want, uint8_t active)
{
    SwapInput in;
    in.want = want;
    in.active = active;
    in.groups = 2;
    in.owned = true;
    return in;
}

// The swap's effect on the bot's active group, as the server applies it
uint8_t Apply(SwapInput const& in) { return SwapStepOf(in) == SwapStep::Swap ? in.want : in.active; }

void Wanted()
{
    Check(WantedGroup(true) == 1, "a battleground or arena map wants group 2");
    Check(WantedGroup(false) == 0, "every other map wants group 1");
}

void Steps()
{
    Check(SwapStepOf(Able(1, 1)) == SwapStep::Nothing, "group 2 active on a pvp map: nothing");
    Check(SwapStepOf(Able(0, 0)) == SwapStep::Nothing, "group 1 active elsewhere: nothing");
    Check(SwapStepOf(Able(1, 0)) == SwapStep::Swap, "arrival, able: swap");
    Check(SwapStepOf(Able(0, 1)) == SwapStep::Swap, "leave, able: swap");

    SwapInput dead = Able(1, 0);
    dead.alive = false;
    Check(SwapStepOf(dead) == SwapStep::Defer, "dead: defer");
    SwapInput fighting = Able(0, 1);
    fighting.inCombat = true;
    Check(SwapStepOf(fighting) == SwapStep::Defer, "in combat: defer");
    SwapInput near = Able(1, 0);
    near.nearTeleport = true;
    Check(SwapStepOf(near) == SwapStep::Defer, "near teleport: defer");
    SwapInput far = Able(0, 1);
    far.farTeleport = true;
    Check(SwapStepOf(far) == SwapStep::Wait, "far teleport (the leave's): wait for the map arrival");
    SwapInput gone = Able(0, 1);
    gone.inWorld = false;
    gone.alive = false;
    Check(SwapStepOf(gone) == SwapStep::Wait, "not in the world: wait, before the dead check");

    SwapInput one = Able(1, 0);
    one.groups = 1;
    Check(SwapStepOf(one) == SwapStep::Refuse, "one group: refuse");
    one.alive = false;
    Check(SwapStepOf(one) == SwapStep::Refuse, "one group, dead: still refuse (a fault, not a deferral)");
    SwapInput oneHome = Able(0, 0);
    oneHome.groups = 1;
    Check(SwapStepOf(oneHome) == SwapStep::Nothing, "one group, group 1 wanted: nothing");

    SwapInput led = Able(1, 0);
    led.owned = false;
    Check(SwapStepOf(led) == SwapStep::Nothing, "a bot a player leads keeps its group");
    SwapInput ledBack = Able(0, 1);
    ledBack.owned = false;
    Check(SwapStepOf(ledBack) == SwapStep::Nothing, "a led bot's group 2 stays outside a battleground too");
    led.groups = 1;
    Check(SwapStepOf(led) == SwapStep::Nothing, "a led bot with one group: no refuse row");
}

void Rows()
{
    using LoadoutRules::SwapRowSource;
    Check(std::string(SwapRowSource(SwapStep::Swap, 1)) == "pvp swapped", "row pvp swapped");
    Check(std::string(SwapRowSource(SwapStep::Swap, 0)) == "pve swapped", "row pve swapped");
    Check(std::string(SwapRowSource(SwapStep::Defer, 1)) == "pvp deferred", "row pvp deferred");
    Check(std::string(SwapRowSource(SwapStep::Defer, 0)) == "pve deferred", "row pve deferred");
    Check(std::string(SwapRowSource(SwapStep::Refuse, 1)) == "pvp refused", "row pvp refused");
    Check(SwapRowSource(SwapStep::Wait, 0) == nullptr, "wait writes no row");
    Check(SwapRowSource(SwapStep::Nothing, 1) == nullptr, "nothing writes no row");
}

void RoundTrip()
{
    uint8_t active = 0;
    active = Apply(Able(WantedGroup(true), active));
    Check(active == 1, "round trip: group 2 after the arrival");
    SwapInput leave = Able(WantedGroup(false), active);
    leave.farTeleport = true;
    active = Apply(leave);
    Check(active == 1, "round trip: the leave's teleport waits");
    active = Apply(Able(WantedGroup(false), active));
    Check(active == 0, "round trip: group 1 at the map arrival after the leave");

    // a logout on the battleground map (group 2 active), the login outside it
    active = 1;
    active = Apply(Able(WantedGroup(false), active));
    Check(active == 0, "login outside a battleground with group 2 active: group 1");
    // a rejoin: the login on the battleground map keeps group 2
    Check(Apply(Able(WantedGroup(true), 1)) == 1, "login on a battleground map keeps group 2");

    // a bot killed before its leave: dead at the arena, revived at the leave (the core resurrects first)
    SwapInput killed = Able(WantedGroup(true), 1);
    killed.alive = false;
    Check(Apply(killed) == 1, "a dead bot on the arena map keeps group 2");
    Check(Apply(Able(WantedGroup(false), 1)) == 0, "revived at its release, outside: group 1");
}

// From any start, moments arrive in random states; whenever a moment finds the bot able, the wanted group is active
// after it; an unable bot's group never changes; a bot nobody's leads never changes
void Sequences()
{
    std::mt19937 rng(4711);
    std::uniform_int_distribution<int> coin(0, 1);
    std::uniform_int_distribution<int> die(0, 5);
    int ableMoments = 0;
    bool ableHolds = true;
    bool unableHolds = true;
    bool ledHolds = true;
    for (int run = 0; run < 2000; ++run)
    {
        uint8_t active = uint8_t(coin(rng));
        bool const owned = run % 10 != 0;
        bool onPvp = coin(rng) != 0;
        for (int moment = 0; moment < 30; ++moment)
        {
            if (die(rng) == 0)
                onPvp = !onPvp;
            SwapInput in;
            in.want = WantedGroup(onPvp);
            in.active = active;
            in.groups = 2;
            in.owned = owned;
            in.alive = die(rng) != 0;
            in.inCombat = die(rng) == 0;
            in.inWorld = die(rng) != 0;
            in.farTeleport = die(rng) == 0;
            in.nearTeleport = die(rng) == 0;
            bool const able = in.alive && !in.inCombat && in.inWorld && !in.farTeleport && !in.nearTeleport;
            uint8_t const next = Apply(in);
            if (!owned)
                ledHolds = ledHolds && next == active;
            else if (able)
            {
                ++ableMoments;
                ableHolds = ableHolds && next == in.want;
            }
            else
                unableHolds = unableHolds && next == active;
            active = next;
        }
    }
    Check(ableMoments > 1000, "the sequences reach able moments");
    Check(ableHolds, "every able moment ends on the wanted group");
    Check(unableHolds, "an unable moment never changes the group");
    Check(ledHolds, "a led bot's group never changes");
}
}  // namespace

int main()
{
    Wanted();
    Steps();
    Rows();
    RoundTrip();
    Sequences();
    std::cout << "loadout-swap: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
