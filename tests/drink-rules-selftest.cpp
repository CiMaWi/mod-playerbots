/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR10 (DrinkRules.h): the phases of a drink in a fight, its ends and its refusal.

#include <cstdint>
#include <iostream>
#include <string>

#include "DrinkRules.h"

using namespace DrinkRules;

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

Facts Dry(std::uint32_t nowMs = 1000)
{
    Facts facts;
    facts.nowMs = nowMs;
    facts.manaPct = 30.0f;
    facts.healer = true;
    facts.arena = true;
    facts.drink = true;
    facts.place = true;
    facts.inCombat = true;
    return facts;
}

Phase After(Facts facts, void (*change)(Facts&))
{
    change(facts);
    return State().Step(facts);
}

// A state that sits, begun at 1000: at the place by 2000, out of combat by 4000
State Seated()
{
    State state;
    state.Step(Dry(1000));
    Facts facts = Dry(2000);
    facts.atPlace = true;
    state.Step(facts);
    facts.nowMs = 4000;
    facts.inCombat = false;
    state.Step(facts);
    return state;
}

Facts Sitting(std::uint32_t nowMs, float manaPct)
{
    Facts facts = Dry(nowMs);
    facts.atPlace = true;
    facts.inCombat = false;
    facts.seated = true;
    facts.manaPct = manaPct;
    return facts;
}
}  // namespace

int main()
{
    Check(State().Step(Dry()) == Phase::Walk, "begin: a dry healer");
    Check(After(Dry(), [](Facts& f) { f.atPlace = true; }) == Phase::Clear, "begin: at the place already");
    Check(After(Dry(), [](Facts& f) { f.manaPct = 65.0f; }) == Phase::None, "begin: mana left");
    Check(After(Dry(),
                [](Facts& f)
                {
                    f.healer = false;
                    f.manaPct = 50.0f;
                }) == Phase::None,
          "begin: no healer, a lower line");
    Check(After(Dry(), [](Facts& f) { f.preparation = true; }) == Phase::None, "begin: not in the preparation");
    Check(After(Dry(), [](Facts& f) { f.mateSeconds = 10.0f; }) == Phase::None, "begin: a mate needs the bot");
    Check(After(Dry(), [](Facts& f) { f.enemySeconds = 5.0f; }) == Phase::None,
          "begin: an enemy is there before the first mana");
    Check(After(Dry(),
                [](Facts& f)
                {
                    f.enemySeconds = 5.0f;
                    f.arena = false;
                }) == Phase::Walk,
          "begin: the same outside of an arena");
    Check(After(Dry(), [](Facts& f) { f.drink = false; }) == Phase::None, "begin: no drink");

    Facts hurt = Dry();
    hurt.manaPct = 100.0f;
    hurt.drink = false;
    hurt.healthPct = 40.0f;
    Check(State().Step(hurt) == Phase::None, "begin: hurt, but somebody heals it or it has no food");
    hurt.food = true;
    State meal;
    Check(meal.Step(hurt) == Phase::Walk, "begin: a meal for a hurt bot whom nobody heals");
    hurt.atPlace = true;
    hurt.inCombat = false;
    hurt.seated = true;
    hurt.nowMs = 2000;
    meal.Step(hurt);
    hurt.nowMs = 2100;
    Check(meal.Step(hurt) == Phase::Sit, "meal: it sits");
    hurt.nowMs = 7000;
    hurt.healthPct = 50.0f;
    Check(meal.Step(hurt) == Phase::Sit && meal.Paid(), "meal: health pays too");
    hurt.nowMs = 20000;
    hurt.healthPct = 86.0f;
    Check(meal.Step(hurt) == Phase::None && meal.LastEnd() == End::Full, "meal: enough health");

    State state = Seated();
    Check(state.Now() == Phase::Sit, "phases: walk, clear, sit");
    Check(state.Step(Sitting(5000, 30.0f)) == Phase::Sit, "sit: no mana yet, no enemy");
    State broken = state;
    Facts coming = Sitting(5500, 30.0f);
    coming.enemySeconds = 2.0f;
    Check(broken.Step(coming) == Phase::None && broken.LastEnd() == End::Enemy, "sit: an enemy before the first mana");
    Check(broken.Step(Dry(15000)) == Phase::None && broken.Step(Dry(15600)) == Phase::Walk,
          "refusal: 10 s after a drink for nothing");
    coming.nowMs = 7000;
    State waits = state;
    Check(waits.Step(coming) == Phase::Sit, "sit: the first mana comes before the enemy");

    state.Step(Sitting(8500, 40.0f));
    Check(state.Paid(), "sit: it paid");
    State mate = state;
    Facts needed = Sitting(9000, 45.0f);
    needed.mateSeconds = 7.0f;
    Check(mate.Step(needed) == Phase::None && mate.LastEnd() == End::Mate, "sit: once paid a mate counts for more");
    Check(mate.Step(Dry(9500)) == Phase::Walk, "again: at once after a drink that paid");
    State full = state;
    Check(full.Step(Sitting(20000, 86.0f)) == Phase::None && full.LastEnd() == End::Full, "sit: enough mana");
    Facts over = Sitting(20000, 60.0f);
    over.seated = false;
    Check(state.Step(over) == Phase::None && state.LastEnd() == End::Used, "sit: the drink is used up, the bot stands");

    State fight;
    Facts stuck = Dry(1000);
    stuck.atPlace = true;
    fight.Step(stuck);
    stuck.nowMs = 9000;
    Check(fight.Step(stuck) == Phase::None && fight.LastEnd() == End::Combat, "clear: the combat does not end");

    State never;
    stuck.nowMs = 1000;
    never.Step(stuck);
    stuck.nowMs = 2000;
    stuck.inCombat = false;
    Check(never.Step(stuck) == Phase::Sit, "sit: the combat ended");
    stuck.nowMs = 3900;
    Check(never.Step(stuck) == Phase::Sit, "sit: the drink may still start");
    stuck.nowMs = 4000;
    Check(never.Step(stuck) == Phase::None && never.LastEnd() == End::Used && never.Refused(4100),
          "sit: a drink that never runs holds nobody");

    Check(After(Dry(), [](Facts& f) { f.ownSeconds = 10.0f; }) == Phase::None, "begin: the bot itself is in trouble");
    State own = Seated();
    Facts dying = Sitting(5000, 30.0f);
    dying.ownSeconds = 5.0f;
    Check(own.Step(dying) == Phase::None && own.LastEnd() == End::Enemy, "sit: the bot's own life counts");

    State seen;
    seen.Step(Dry(1000));
    Facts open = Dry(2000);
    open.atPlace = true;
    seen.Step(open);
    open.nowMs = 2200;
    open.atPlace = open.place = false;
    Check(seen.Step(open) == Phase::None && seen.LastEnd() == End::Place, "clear: seen, and no other place");

    State left = Seated();
    left.Leave(5000);
    Check(left.Now() == Phase::None && left.LastEnd() == End::Left && left.Refused(5000), "leave: the match is over");

    std::cout << "drink-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
