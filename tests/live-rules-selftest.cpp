/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR1 and VR2 (LiveRules.h): the damage window at every phase of its buckets and over the clock's wrap,
// the loss before and after the first hit, newcomers, and the heals that land in time.

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

#include "LiveRules.h"

using namespace LiveRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

bool Near(float value, float expected, float tolerance) { return std::fabs(value - expected) <= tolerance; }

void Window()
{
    LossWindow empty;
    Check(!empty.Read(0).measured && !empty.Read(123456).measured, "window: empty measures nothing");
    empty.Add(1000, 0, true);
    Check(!empty.Read(1000).measured, "window: a missed swing adds nothing");

    // one hit of 15 % at every phase of the second: the loss is never above 15 / 2.5 a second, and it fades
    bool bounded = true;
    bool fades = true;
    bool ends = true;
    for (std::uint32_t phase = 0; phase < 1000; ++phase)
    {
        std::uint32_t const at = 100000 + phase;
        LossWindow window;
        window.Add(at, 1500, true);
        float last = std::numeric_limits<float>::max();
        for (std::uint32_t later = 0; later < WINDOW_MS + BUCKET_MS; later += 50)
        {
            Loss const loss = window.Read(at + later);
            bounded = bounded && loss.perSecond <= 1500.0f / SPAN_LEAST_S + 0.01f;
            fades = fades && loss.perSecond <= last;
            last = loss.perSecond;
        }
        ends = ends && !window.Read(at + WINDOW_MS + BUCKET_MS).measured;
    }
    Check(bounded, "window: one hit never reads faster than spread over 2.5 s");
    Check(fades, "window: a single hit only fades");
    Check(ends, "window: it ends after 5 s");

    // a steady loss of 500 a second reads as such, in half-second hits
    LossWindow steady;
    for (std::uint32_t ms = 0; ms <= 10000; ms += 500)
        steady.Add(50000 + ms, 250, ms % 1000 == 0);
    Loss const even = steady.Read(60000);
    Check(Near(even.perSecond, 500.0f, 80.0f), "window: a steady loss reads as it is");
    Check(Near(even.physicalShare, 0.5f, 0.1f), "window: half of it physical");

    // a burst after a calm: the short window reads it at once
    LossWindow burst;
    burst.Add(20000, 100, false);
    burst.Add(24000, 4000, false);
    Check(burst.Read(24000).perSecond >= 1600.0f, "window: a burst is not diluted by the calm before it");
    Check(burst.Read(24000).physicalShare == 0.0f, "window: a caster's damage is not physical");

    // over the wrap of the clock
    LossWindow wrap;
    std::uint32_t const before = std::numeric_limits<std::uint32_t>::max() - 600;
    wrap.Add(before, 1000, true);
    wrap.Add(before + 1200, 1000, true);
    Check(Near(wrap.Read(before + 1200).perSecond, 2000.0f / SPAN_LEAST_S, 0.01f), "window: the clock's wrap");
    Check(!wrap.Read(before + 1200 + WINDOW_MS + BUCKET_MS).measured, "window: it ends after the wrap too");
}

void Expected()
{
    Threat two;
    two.on = 4.0f;
    Check(Near(LossShare(0.0f, two), 0.1f, 0.0001f), "expected: in full at the start");
    two.fightAgeMs = EXPECTED_FULL_MS;
    Check(LossShare(0.0f, two) == 0.0f, "expected: unhurt after 3 s, no danger");
    two.fightAgeMs = 500;
    two.hit = true;
    Check(LossShare(0.0f, two) == 0.0f, "expected: a hit long gone at full health is no danger");
    two.healthPct = 15.0f;
    Check(Near(LossShare(0.0f, two), 0.05f, 0.0001f), "expected: low in a lull, at half weight");
    Check(LossShare(0.02f, two) == 0.02f, "expected: a measured loss wins");
    two.waiting = 2.0f;
    two.group = 2.0f;
    Check(Near(LossShare(0.0f, two), 0.05f + 0.5f * 0.5f / 40.0f, 0.0001f), "expected: a waiting enemy is shared");

    Threat third;
    third.on = 6.0f;
    third.newcomers = 2.0f;
    third.fightAgeMs = 9000;
    third.hit = true;
    Check(LossShare(0.0f, third) == 0.0f, "newcomer: nothing at full health");
    third.healthPct = 60.0f;
    Check(Near(LossShare(0.03f, third), 0.08f, 0.0001f), "newcomer: his share is added to what is measured");
    Check(Near(LossShare(0.0f, third), 0.05f + 0.05f, 0.0001f), "newcomer: his share in full, the others' at half");
}

void Fight()
{
    PlayerFight fight;
    fight.Step(1000, true, false);
    Check(fight.On() && !fight.Hit() && fight.AgeMs(3000) == 2000, "fight: its age and no hit yet");
    Check(!fight.Joins(1000, 1) && !fight.Joins(3500, 2), "fight: who is there in the first seconds is no newcomer");
    Check(fight.Joins(6000, 3) && fight.Joins(8900, 3) && !fight.Joins(9000, 3), "fight: a newcomer for 3 s");
    Check(!fight.Joins(20000, 3) && !fight.Joins(20000, 1), "fight: one who returns is none");
    fight.Step(21000, true, true);
    fight.SawHealer();
    fight.Step(22000, true, false);
    Check(fight.Hit() && fight.Healer(), "fight: the first hit and the healer are remembered");
    fight.Step(23000, false, false);
    fight.Step(24000, true, false);
    Check(!fight.Hit() && !fight.Healer() && fight.AgeMs(24000) == 0, "fight: the next one starts anew");
    for (std::uint64_t enemy = 10; enemy < 40; ++enemy)
        fight.Joins(24000, enemy);
    Check(!fight.Joins(40000, 99), "fight: a full list adds nobody");
}

void Heals()
{
    Landings none;
    Check(Near(SecondsHealed(0.4f, 0.1f, none), 4.0f, 0.001f), "heal: none");
    Landings inTime;
    inTime.Add({0.3f, 2.0f});
    Check(Near(SecondsHealed(0.4f, 0.1f, inTime), 7.0f, 0.001f), "heal: one that lands in time");
    Landings late;
    late.Add({0.3f, 4.0f});
    Check(Near(SecondsHealed(0.4f, 0.1f, late), 4.0f, 0.001f), "heal: one that lands at the death does not count");
    Landings chain;
    chain.Add({0.3f, 6.0f});
    chain.Add({0.3f, 2.0f});
    Check(Near(SecondsHealed(0.4f, 0.1f, chain), 10.0f, 0.001f), "heal: the first lets the second land");
    Landings over;
    over.Add({5.0f, 1.0f});
    Check(Near(SecondsHealed(0.4f, 0.1f, over), 11.0f, 0.001f), "heal: none lifts over the full health");
    Check(SecondsHealed(0.4f, 0.0f, inTime) == NO_LOSS_SECONDS, "heal: no loss");
    Check(SecondsHealed(0.0f, 0.1f, inTime) == 0.0f, "heal: no health");
    Landings many;
    for (int i = 0; i < 20; ++i)
        many.Add({0.01f, 1.0f});
    Check(many.count == many.list.size(), "heal: a full list");
}

void Since()
{
    LossWindow window;
    window.Add(1000, 100, true);
    Check(!window.HitSince(1100) && !window.HitSince(1000), "since: the hit of the moment itself is none after it");
    window.Add(1600, 100, true);
    Check(window.HitSince(1100), "since: a later hit");
    Check(!window.HitSince(1600), "since: nothing after the last one");
}
}  // namespace

int main()
{
    Window();
    Expected();
    Fight();
    Heals();
    Since();
    std::cout << "live-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
