/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR14 (ShelterRules.h): begin, ends and refusal, and a search over random fights for the invariants.

#include <cstdint>
#include <iostream>
#include <random>
#include <string>

#include "ShelterRules.h"

using namespace ShelterRules;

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

// Two enemies shoot at a bot in trouble, a corner is 7 yd away
Facts Trouble(std::uint32_t nowMs = 1000)
{
    Facts facts;
    facts.nowMs = nowMs;
    facts.healthPct = 40.0f;
    facts.liveS = 5.0f;
    facts.shooters = 2;
    facts.place = true;
    facts.walkSeconds = 1.0f;
    return facts;
}

// The same bot behind the corner
Facts Hidden(std::uint32_t nowMs, float healthPct, float liveS)
{
    Facts facts = Trouble(nowMs);
    facts.shooters = 0;
    facts.atPlace = true;
    facts.healthPct = healthPct;
    facts.liveS = liveS;
    return facts;
}

void Begins()
{
    Check(State().Step(Trouble()), "begin: shot at and in trouble");
    auto const refuses = [](auto change, char const* what)
    {
        Facts facts = Trouble();
        change(facts);
        Check(!State().Step(facts), what);
    };
    refuses([](Facts& f) { f.liveS = 9.0f; }, "begin: lives long");
    Facts last = Trouble();
    last.healer = last.alone = true;
    last.liveS = 60.0f;
    last.healthPct = 80.0f;
    State stays;
    Check(stays.Step(last), "alone: goes while it still lives long");
    Facts behind = Hidden(3000, 80.0f, 60.0f);
    behind.healer = behind.alone = true;
    stays.Step(behind);
    behind.nowMs = 1000 + MOST_MS + 5000;
    Check(stays.Step(behind), "alone: no mate waits, it stays until it is healed up");
    behind.healthPct = 96.0f;
    Check(!stays.Step(behind) && stays.LastEnd() == End::Well, "alone: healed up");
    State chased;
    chased.Step(last);
    Facts next = last;
    next.nowMs = 1000 + WALK_MS;
    Check(!chased.Step(next) && chased.LastEnd() == End::Place, "alone: no way there in time");
    next.nowMs += 100;
    Check(!chased.Step(next), "alone: a walk that failed is refused too");
    next.nowMs += REFUSE_MS;
    Check(chased.Step(next), "alone: and tried again later");
    refuses([](Facts& f) { f.healthPct = 80.0f; }, "begin: healthy");
    refuses([](Facts& f) { f.mends = false; }, "begin: nothing heals it there");
    refuses([](Facts& f) { f.shooters = 0; }, "begin: nobody shoots");
    refuses([](Facts& f) { f.shooters = 1, f.melee = 2; }, "begin: mostly melee");
    refuses([](Facts& f) { f.place = false; }, "begin: no place");
    refuses([](Facts& f) { f.walkSeconds = 4.8f; }, "begin: dead before it is there");
    refuses([](Facts& f) { f.held = true; }, "begin: held");
    refuses([](Facts& f) { f.killInReach = true; }, "begin: a kill in reach");
    refuses([](Facts& f) { f.leaves = true; }, "begin: it flees");
    refuses([](Facts& f) { f.healer = true, f.mateSeconds = 3.0f; }, "begin: the mate dies first");
    Facts facts = Trouble();
    facts.mateSeconds = 3.0f;
    Check(State().Step(facts), "begin: only a healer stays for a mate");
}

End Run(State& state, Facts facts, std::uint32_t untilMs)
{
    for (; facts.nowMs < untilMs && state.On(); facts.nowMs += 100)
        state.Step(facts);
    return state.On() ? End::None : state.LastEnd();
}

void Ends()
{
    State state;
    state.Step(Trouble());
    Check(Run(state, Hidden(1500, 40.0f, 60.0f), 8000) == End::None, "stay: hurt behind the corner");
    state.Step(Hidden(8000, 65.0f, 60.0f));
    Check(state.LastEnd() == End::Well && !state.Refused(8001), "end: well, and it may go again");

    state = State();
    state.Step(Trouble());
    Check(Run(state, Hidden(1500, 40.0f, 60.0f), 60000) == End::Time && state.Refused(14000), "end: time");
    Check(!state.Refused(30000), "refusal ends");
    Check(!state.Refused(30000 + 0x80000000u), "an old refusal stays over");

    state = State();
    state.Step(Trouble());
    Check(Run(state, Trouble(1100), 60000) == End::Place, "end: never there");

    state = State();
    state.Step(Trouble());
    state.Step(Hidden(1500, 40.0f, 6.0f));
    Facts chased = Hidden(1600, 40.0f, 6.0f);
    chased.melee = 1;
    Check(Run(state, chased, 3400) == End::None, "stay: just followed");
    chased.nowMs = 3500;
    Check(Run(state, chased, 3600) == End::Followed, "end: followed");

    state = State();
    state.Step(Trouble());
    Facts mate = Hidden(1500, 40.0f, 60.0f);
    mate.healer = true;
    mate.mateSeconds = 4.0f;
    state.Step(mate);
    Check(state.LastEnd() == End::Mate, "end: a mate needs the healer");

    state = State();
    state.Step(Trouble());
    state.Leave(1200);
    Check(!state.On() && state.LastEnd() == End::Left, "end: left");
}

// Whatever happens it ends in time, and it never begins against its own refusal
void Search()
{
    std::mt19937 random(7);
    auto const roll = [&random](std::uint32_t below) { return static_cast<std::uint32_t>(random() % below); };
    std::uint32_t begun = 0;
    std::uint32_t late = 0;
    std::uint32_t early = 0;
    for (int fight = 0; fight < 400; ++fight)
    {
        State state;
        std::uint32_t since = 0;
        std::uint32_t nowMs = 0xFFFFF000u;  // over the clock's wrap
        for (int step = 0; step < 600; ++step, nowMs += 100 + roll(200))
        {
            Facts facts = Trouble(nowMs);
            facts.healthPct = static_cast<float>(roll(100));
            facts.liveS = static_cast<float>(roll(20));
            facts.shooters = roll(3);
            facts.melee = roll(8) ? 0 : 1;
            facts.healer = fight % 2 == 0;
            facts.mateSeconds = static_cast<float>(3 + roll(200));
            facts.place = roll(5) != 0;
            facts.atPlace = roll(3) != 0;
            facts.held = roll(10) == 0;
            bool const before = state.On();
            bool const refused = state.Refused(nowMs);
            bool const now = state.Step(facts);
            if (!before && now)
            {
                since = nowMs;
                ++begun;
                early += refused;
            }
            late += now && nowMs - since > MOST_MS + 300;
        }
    }
    Check(begun > 400, "search: it begins often enough to mean something");
    Check(!late, "search: always over in time");
    Check(!early, "search: never against a refusal");
}
}  // namespace

int main()
{
    Begins();
    Ends();
    Search();
    std::cout << "shelter-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
