/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the promise to hold a neighbour first (src/Ai/Awareness/HoldFirstRules.h, awareness-5 AX7d1):
// each state from its facts; over every set of facts that nothing is pending once a fight has begun and that a dead or
// changed target ends the promise; the promise's life from the answer over the attack, a resisted hold and the fight's
// end; which answer and which attack make, keep or end it. Exit code 1 on a failed check.
#include <iostream>
#include <string>

#include "EngineRules.h"
#include "HoldFirstRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace HoldFirstRules;

constexpr std::uint64_t TARGET = 11;
constexpr std::uint64_t HELD = 22;
constexpr std::uint32_t SPELL = 118;
constexpr Promise PROMISE{TARGET, HELD, SPELL};

// The bot on its way to the hold: nobody fights, the held one free, the spell ready
constexpr Facts Before()
{
    Facts facts;
    facts.targetStands = true;
    facts.heldStands = true;
    facts.castable = true;
    return facts;
}

template <class Change>
State With(Change change, bool begun = false)
{
    Facts facts = Before();
    change(facts);
    Promise promise = PROMISE;
    promise.begun = begun;
    return StateOf(promise, facts);
}

void States()
{
    Check(StateOf(PROMISE, Before()) == State::Pending, "before the hold: pending");
    Check(With([](Facts& f) { f.holdOn = true; }) == State::Kept, "the hold on, no fight (Sap): kept");
    Check(With([](Facts& f) { f.fights = true; }) == State::Kept, "a resisted hold, the fight begun: kept");
    Check(With([](Facts& f) { f.fights = f.holdOn = true; }) == State::Kept, "the hold on in the fight: kept");
    Check(With([](Facts& f) { f.heldStands = false; }) == State::Refused, "the held one dead or gone: refused");
    Check(With([](Facts& f) { f.heldTaken = true; }) == State::Refused, "another holds or fights it: refused");
    Check(With([](Facts& f) { f.castable = false; }) == State::Refused, "the spell cannot be cast: refused");
    Check(With([](Facts& f) { f.targetStands = false; }) == State::Over, "the target dead or changed: over");
    Promise noWay = PROMISE;
    noWay.noWay = true;
    Check(StateOf(noWay, Before()) == State::Refused, "no way to the held one: refused");
    Facts begun = Before();
    begun.fights = true;
    Check(StateOf(noWay, begun) == State::Kept, "no way to the held one, the fight begun: kept");
    Check(!Made(noWay, Promise{TARGET, HELD, SPELL}, TARGET, false).noWay, "a new promise asks for the way anew");
    Check(With([](Facts&) {}, true) == State::Over, "the fight ended, the target alive: over");
    Check(With([](Facts& f) { f.holdOn = true; }, true) == State::Over, "the fight ended, the hold still on: over");
    // What would refuse it before the fight refuses nothing in it
    Check(With([](Facts& f) { f.fights = true, f.heldStands = false; }, true) == State::Kept,
          "the held one dead in the fight: kept");
    Check(With([](Facts& f) { f.fights = true, f.castable = false; }, true) == State::Kept,
          "the spell on its cooldown in the fight: kept");
}

void EveryFact()
{
    int pendingInFight = 0;
    int pendingWithHold = 0;
    int refusedInFight = 0;
    int overMissed = 0;
    int standsAfterFight = 0;
    int pendings = 0;
    for (unsigned bits = 0; bits < 128; ++bits)
    {
        Facts facts;
        facts.targetStands = bits & 1;
        facts.fights = bits & 2;
        facts.holdOn = bits & 4;
        facts.heldStands = bits & 8;
        facts.heldTaken = bits & 16;
        facts.castable = bits & 32;
        Promise promise = PROMISE;
        promise.begun = bits & 64;
        State const state = StateOf(promise, facts);
        pendings += state == State::Pending;
        pendingInFight += state == State::Pending && (facts.fights || promise.begun);
        pendingWithHold += state == State::Pending && facts.holdOn;
        refusedInFight += state == State::Refused && (facts.fights || promise.begun);
        overMissed += !facts.targetStands && state != State::Over;
        standsAfterFight += promise.begun && !facts.fights && Stands(state);
    }
    Check(pendings == 1, "one set of facts alone is pending");
    Check(!pendingInFight, "never pending after a fight has begun");
    Check(!pendingWithHold, "never pending with the hold on");
    Check(!refusedInFight, "never refused after a fight has begun");
    Check(!overMissed, "a dead or changed target always ends the promise");
    Check(!standsAfterFight, "the promise never outlives its fight");
}

void Life()
{
    // The answer names a hold, a walk's answer about another creature comes between, then the attack
    Promise last = Answered(Promise{}, TARGET, HELD, SPELL);
    last = Answered(last, 77, 0, 0);
    Promise promise = Made(Promise{}, last, TARGET, false);
    Check(promise && promise.target == TARGET && promise.held == HELD && promise.spell == SPELL,
          "the attack on the answer's target promises its hold");

    Facts facts = Before();
    Check(StateOf(promise, facts) == State::Pending, "life: pending on the way");
    // Resisted: both fight the bot and the spell is cast again
    facts.fights = true;
    Check(StateOf(promise, facts) == State::Kept, "life: resisted, kept");
    promise.begun = true;
    // The attack again in another mode, now in the fight, keeps the promise and its begun fight
    promise = Made(promise, Promise{}, TARGET, true);
    Check(promise && promise.begun, "life: the same target attacked again keeps the promise");
    facts.holdOn = true;
    Check(StateOf(promise, facts) == State::Kept, "life: the second cast holds");
    facts.targetStands = false;
    Check(StateOf(promise, facts) == State::Over, "life: the target dead, over");
    Check(!Made(promise, Promise{}, HELD, true), "life: the attack on the held one ends the promise");
}

void WhichAnswer()
{
    Promise const last = Answered(Promise{}, TARGET, HELD, SPELL);
    Check(!Answered(last, TARGET, 0, 0), "a later answer for the same target without a hold ends the kept one");
    Check(Answered(last, 77, 33, SPELL).target == 77, "a hold for another target replaces it");
    Check(!Made(Promise{}, last, 77, false), "an attack on another target promises nothing");
    Check(!Made(PROMISE, Promise{}, 77, false), "an attack on another target ends the promise");
    Check(!Made(Promise{}, last, TARGET, true), "in a fight nothing is promised");
    Check(!Made(Promise{}, Promise{}, TARGET, false), "a target taken without a hold: no promise");
}

// Until the neighbours come the scan lists the held one alone, and the bot must not turn on it
void TheHeldOneIsLeft()
{
    using EngineRules::RefusedForControl;
    Check(RefusedForControl(true, false, FreeEnemy(false, true, true), false),
          "the promise stands, its target free and not yet in the scan: the held one is refused");
    Check(!RefusedForControl(true, false, FreeEnemy(false, false, true), false),
          "the promise over: the held one is the next target");
    Check(!FreeEnemy(false, true, false), "the promise's target held too: no free enemy");
    Check(FreeEnemy(true, false, false), "a free enemy in the scan: as before");
}

// AY6: a pending hold keeps back the bot's harm, not the hold itself
void Gate()
{
    constexpr std::uint32_t FROSTBOLT = 116;
    State const pending = State::Pending;
    Check(Bars(PROMISE, pending, FROSTBOLT, TARGET, true), "pending: no spell at the target");
    Check(Bars(PROMISE, pending, 0, TARGET, true), "pending: no swing");
    Check(Bars(PROMISE, pending, FROSTBOLT, HELD, true), "pending: no other spell at the held one");
    Check(Bars(PROMISE, pending, SPELL, TARGET, true), "pending: the hold's spell not at another unit");
    Check(Bars(PROMISE, pending, FROSTBOLT, 0, true), "pending: no harm aimed at no unit (an area)");
    Check(!Bars(PROMISE, pending, SPELL, HELD, true), "pending: the hold at the held one passes");
    Check(!Bars(PROMISE, pending, SPELL, 0, true), "pending: the hold cast at no unit (a trap) passes");
    Check(!Bars(PROMISE, pending, FROSTBOLT, TARGET, false), "pending: a heal and a buff pass");
    Check(!Bars(PROMISE, State::Kept, FROSTBOLT, TARGET, true), "kept: nothing barred");
    Check(!Bars(PROMISE, State::Refused, FROSTBOLT, TARGET, true), "refused: nothing barred");
    Check(!Bars(PROMISE, State::Over, 0, TARGET, true), "over: nothing barred");
}

// AY6: the pending hold ends by the promise's clock, so nothing stays barred
void Clock()
{
    Check(With([](Facts& f) { f.ageMs = PROMISE_MS - 1; }) == State::Pending, "within its clock: pending");
    Check(With([](Facts& f) { f.ageMs = PROMISE_MS; }) == State::Refused, "past its clock: refused");
    Check(!Bars(PROMISE, With([](Facts& f) { f.ageMs = PROMISE_MS; }), 0, TARGET, true),
          "past its clock: the swing passes");
    Check(With([](Facts& f) { f.ageMs = PROMISE_MS, f.holdOn = true; }) == State::Kept,
          "the hold on: the clock ends nothing");

    Promise const answer = Answered(Promise{}, TARGET, HELD, SPELL);
    Promise const first = Made(Promise{}, answer, TARGET, false, 1000);
    Check(first.sinceMs == 1000, "the clock starts at the promise");
    Check(Made(first, Promise{}, TARGET, false, 5000).sinceMs == 1000, "the attack again restarts no clock");
    Check(Made(first, answer, TARGET, false, 5000).sinceMs == 1000, "a new answer naming the same hold neither");
    Check(Made(first, Answered(answer, TARGET, 33, SPELL), TARGET, false, 5000).sinceMs == 5000,
          "another held one: a new clock");
}

void Stay()
{
    Check(Promisable(false, false), "free to walk: any hold");
    Check(Promisable(true, true), "told to stay: the one in reach");
    Check(!Promisable(true, false), "told to stay: none out of reach");
}

void Words()
{
    Check(std::string(Word(State::Pending)) == "pending" && std::string(Word(State::Kept)) == "kept" &&
              std::string(Word(State::Refused)) == "refused" && std::string(Word(State::Over)) == "over",
          "the row's words");
    Check(Stands(State::Pending) && Stands(State::Kept) && !Stands(State::Refused) && !Stands(State::Over),
          "it stands while pending or kept");
}
}  // namespace

int main()
{
    States();
    EveryFact();
    Life();
    WhichAnswer();
    TheHeldOneIsLeft();
    Gate();
    Clock();
    Stay();
    Words();
    std::cout << "hold-first: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
