/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR9 (RegroupRules.h): begin, hold, ends and refusal, and a search over random fights for the invariants.

#include <cstdint>
#include <iostream>
#include <random>
#include <string>

#include "RegroupRules.h"

using namespace RegroupRules;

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

// A bot in trouble, 45 yd from its healer behind a corner
Facts Trouble(std::uint32_t nowMs = 1000)
{
    Facts facts;
    facts.nowMs = nowMs;
    facts.liveS = 6.0f;
    facts.healer = true;
    facts.healerYards = 45.0f;
    facts.walkSeconds = 2.0f;
    return facts;
}

Facts Near(std::uint32_t nowMs, float liveS)
{
    Facts facts = Trouble(nowMs);
    facts.healerSees = true;
    facts.healerYards = 20.0f;
    facts.liveS = liveS;
    return facts;
}

void Begins()
{
    Check(State().Step(Trouble()), "begin: in trouble, the healer out of reach");
    Facts facts = Trouble();
    facts.liveS = 9.0f;
    Check(!State().Step(facts), "begin: not in trouble");
    facts.burstOn = true;
    Check(State().Step(facts), "begin: a burst on the bot");
    facts = Trouble();
    facts.walkSeconds = 5.8f;
    Check(!State().Step(facts), "begin: it would die on the way");
    facts = Trouble();
    facts.healer = false;
    Check(!State().Step(facts), "begin: no healer");
    Check(!State().Step(Near(1000, 6.0f)), "begin: the healer reaches it already");
    facts = Trouble();
    facts.killInReach = true;
    Check(!State().Step(facts), "begin: the target dies first");
    facts = Trouble();
    facts.flees = true;
    Check(!State().Step(facts), "begin: the flight runs");
}

void Ends()
{
    State state;
    state.Step(Trouble(1000));
    Check(state.Step(Near(1500, 20.0f)), "hold: 2 s at least");
    Check(state.Step(Near(3100, 9.0f)), "end: in reach, but still in trouble");
    Check(!state.Step(Near(3200, 20.0f)) && state.LastEnd() == End::Reached, "end: reached");
    Check(state.Step(Trouble(3400)), "again: at once after a success");

    State stalled;
    stalled.Step(Trouble(1000));
    stalled.Step(Trouble(2900));
    Check(!stalled.Step(Trouble(3000)) && stalled.LastEnd() == End::Stalled, "end: no way made for 2 s");
    Check(!stalled.Step(Trouble(10900)), "again: not within 8 s of a failure");
    Check(stalled.Step(Trouble(11100)), "again: after them");

    State rooted;
    Facts held = Trouble(1000);
    held.held = true;
    rooted.Step(held);
    held.nowMs = 6000;
    Check(rooted.Step(held), "held: the time in a root is no failure");
    Check(rooted.Step(Trouble(7900)) && !rooted.Step(Trouble(8000)), "held: the clock goes on when it is free");

    State healer;
    healer.Step(Trouble(1000));
    Facts gone = Trouble(1300);
    gone.healer = false;
    Check(!healer.Step(gone) && healer.LastEnd() == End::Healer, "end: the healer died, at once");
}

void Movers()
{
    Check(!PatientWalks(true, false), "mover: the healer, when only the patient is under melee");
    Check(PatientWalks(false, true) && PatientWalks(true, true) && PatientWalks(false, false),
          "mover: else the patient");
}

// Random fights: no state shorter than its hold but for the healer or the flight, none begun that is longer than the
// bot lives, none within the refusal
void Search()
{
    std::mt19937 rng(7);
    auto const real = [&rng](float low, float high) { return std::uniform_real_distribution<float>(low, high)(rng); };
    int early = 0;
    int late = 0;
    int refused = 0;
    int begun = 0;
    for (int fight = 0; fight < 2000; ++fight)
    {
        State state;
        std::uint32_t beganMs = 0;
        std::uint32_t failedMs = 0;
        for (std::uint32_t nowMs = 1000; nowMs < 40000; nowMs += 100 + rng() % 400)
        {
            Facts facts;
            facts.nowMs = nowMs;
            facts.liveS = real(0.0f, 20.0f);
            facts.burstOn = rng() % 8 == 0;
            facts.healer = rng() % 20 != 0;
            facts.healerSees = rng() % 3 == 0;
            facts.healerYards = real(5.0f, 60.0f);
            facts.walkSeconds = real(0.0f, 8.0f);
            facts.held = rng() % 10 == 0;
            facts.killInReach = rng() % 12 == 0;
            facts.flees = rng() % 50 == 0;
            bool const before = state.On();
            bool const after = state.Step(facts);
            if (!before && after)
            {
                ++begun;
                beganMs = nowMs;
                late += facts.walkSeconds >= facts.liveS;
                refused += failedMs && nowMs - failedMs < REFUSE_MS;
            }
            if (before && !after)
            {
                End const end = state.LastEnd();
                early += nowMs - beganMs < HOLD_MS && end != End::Healer && end != End::Flight;
                failedMs = end == End::Healer || end == End::Stalled ? nowMs : 0;
            }
        }
    }
    Check(begun > 1000, "search: enough begun");
    Check(!early, "search: none ends within its 2 s");
    Check(!late, "search: no walk longer than the bot lives");
    Check(!refused, "search: none within 8 s of a failure");
}
}  // namespace

int main()
{
    Begins();
    Ends();
    Movers();
    Search();
    std::cout << "regroup-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
