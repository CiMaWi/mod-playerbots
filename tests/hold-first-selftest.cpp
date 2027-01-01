/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the promise to hold a neighbour first (src/Ai/Awareness/HoldFirstRules.h, awareness-5 AX7d1):
// each state from its facts; over every set of facts that nothing is pending once a fight has begun and that a dead or
// changed target ends the promise; the promise's life from the answer over the attack, a resisted hold and the fight's
// end; which answer and which attack make, keep or end it; one promise and one clock per target while two like
// creatures change places (class-combat-5 KG10). Exit code 1 on a failed check.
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
    Check(With([](Facts& f) { f.fights = true; }) == State::Begun, "a resisted hold, the fight begun: begun");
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
    Check(StateOf(noWay, begun) == State::Begun, "no way to the held one, the fight begun: begun");
    Check(!Made(noWay, Promise{TARGET, HELD, SPELL}, TARGET, false, false).noWay,
          "a new promise asks for the way anew");
    Check(With([](Facts&) {}, true) == State::Over, "the fight ended, the target alive: over");
    Check(With([](Facts& f) { f.holdOn = true; }, true) == State::Over, "the fight ended, the hold still on: over");
    // What would refuse it before the fight refuses nothing in it
    Check(With([](Facts& f) { f.fights = true, f.heldStands = false; }, true) == State::Begun,
          "the held one dead in the fight: begun");
    Check(With([](Facts& f) { f.fights = true, f.castable = false; }, true) == State::Begun,
          "the spell on its cooldown in the fight: begun");
}

void EveryFact()
{
    int pendingInFight = 0;
    int pendingWithHold = 0;
    int refusedInFight = 0;
    int overMissed = 0;
    int standsAfterFight = 0;
    int begunWrong = 0;
    int keptWrong = 0;
    int pendings = 0;
    for (unsigned bits = 0; bits < 256; ++bits)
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
        promise.kept = bits & 128;
        State const state = StateOf(promise, facts);
        pendings += state == State::Pending;
        pendingInFight += state == State::Pending && (facts.fights || promise.begun);
        pendingWithHold += state == State::Pending && facts.holdOn;
        refusedInFight += state == State::Refused && (facts.fights || promise.begun);
        overMissed += !facts.targetStands && state != State::Over;
        begunWrong += state == State::Begun && (!facts.fights || facts.holdOn || promise.kept);
        keptWrong += state == State::Kept && !facts.holdOn && !(facts.fights && promise.kept);
        standsAfterFight += promise.begun && !facts.fights && Stands(state);
    }
    Check(pendings == 2, "one set of facts alone is pending, whether or not the hold was on before");
    Check(!begunWrong, "begun only in a fight whose hold never came");
    Check(!keptWrong, "kept only with the hold on, or once on in this fight");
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
    Promise promise = Made(Promise{}, last, TARGET, false, false);
    Check(promise && promise.target == TARGET && promise.held == HELD && promise.spell == SPELL,
          "the attack on the answer's target promises its hold");

    Facts facts = Before();
    Check(StateOf(promise, facts) == State::Pending, "life: pending on the way");
    // Resisted: both fight the bot and the spell is cast again
    facts.fights = true;
    Check(StateOf(promise, facts) == State::Begun, "life: resisted, begun");
    promise = Stepped(promise, State::Begun, true);
    // The attack again in another mode, now in the fight, keeps the promise and its begun fight
    promise = Made(promise, Promise{}, TARGET, true, false);
    Check(promise && promise.begun, "life: the same target attacked again keeps the promise");
    facts.holdOn = true;
    Check(StateOf(promise, facts) == State::Kept, "life: the second cast holds, kept");
    promise = Stepped(promise, State::Kept, true);
    facts.holdOn = false;
    Check(StateOf(promise, facts) == State::Kept, "life: the hold breaks in the fight, kept all the same");
    promise = Stepped(promise, State::Kept, true);
    Check(StateOf(promise, facts) == State::Kept, "life: and stays so");
    facts.targetStands = false;
    Check(StateOf(promise, facts) == State::Over, "life: the target dead, over");
    Check(!Made(promise, Promise{}, HELD, true, false), "life: the attack on the held one ends the promise");
}

void WhichAnswer()
{
    Promise const last = Answered(Promise{}, TARGET, HELD, SPELL);
    Check(!Answered(last, TARGET, 0, 0), "a later answer for the same target without a hold ends the kept one");
    Check(Answered(last, 77, 33, SPELL).target == 77, "a hold for another target replaces it");
    Check(!Made(Promise{}, last, 77, false, false), "an attack on another target promises nothing");
    Check(!Made(PROMISE, Promise{}, 77, false, false), "an attack on another target ends the promise");
    Check(!Made(Promise{}, last, TARGET, true, false), "in a fight nothing is promised");
    Check(!Made(Promise{}, Promise{}, TARGET, false, false), "a target taken without a hold: no promise");
}

// KG10: the bot attacks its target every half second, and each answer names the other of two like creatures. One
// promise, one clock, until the limit ends it, also when the attack comes before the step that would refuse it
void ChangingPlaces()
{
    constexpr std::uint64_t OTHER = 33;
    constexpr std::uint32_t START = 1000;
    Promise promise;
    int changed = 0;
    int restarted = 0;
    int early = 0;
    std::uint32_t refusedAt = 0;
    for (std::uint32_t now = START, i = 0; now < START + 3 * PROMISE_MS && !refusedAt; now += 500, ++i)
    {
        Facts facts = Before();
        facts.ageMs = now - promise.sinceMs;
        bool const stands = promise && Stands(StateOf(promise, facts));
        promise = Made(promise, Answered(Promise{}, TARGET, i % 2 ? OTHER : HELD, SPELL), TARGET, false, stands, now);
        changed += promise.held != HELD;
        restarted += promise.sinceMs != START;
        facts.ageMs = now - promise.sinceMs;
        State const state = StateOf(promise, facts);
        if (state == State::Refused)
            refusedAt = now;
        else
        {
            early += state != State::Pending;
            promise = Stepped(promise, state, false);
        }
    }
    Check(!changed, "changing places: the first held one stays");
    Check(!restarted, "changing places: one clock");
    Check(!early, "changing places: pending until the limit");
    Check(refusedAt == START + PROMISE_MS, "changing places: the limit ends it");

    // What refuses the first gives way to the second, on a clock of its own
    Promise const first = Made(Promise{}, Answered(Promise{}, TARGET, HELD, SPELL), TARGET, false, false, START);
    Promise const second = Answered(Promise{}, TARGET, OTHER, SPELL);
    auto next = [&](auto change)
    {
        Facts facts = Before();
        facts.ageMs = 5000;
        Promise old = first;
        change(old, facts);
        Promise const made = Made(old, second, TARGET, facts.fights, Stands(StateOf(old, facts)), START + facts.ageMs);
        return made.held == OTHER && made.sinceMs == START + facts.ageMs && !made.noWay;
    };
    Check(!next([](Promise&, Facts&) {}), "the first can come: the second waits");
    Check(!next([](Promise&, Facts& f) { f.holdOn = true; }), "the first is on: the second is not promised");
    Check(!next([](Promise&, Facts& f) { f.fights = true; }), "the fight begun: the second is not promised");
    Check(next([](Promise&, Facts& f) { f.heldStands = false; }), "the first dead or gone: the second");
    Check(next([](Promise&, Facts& f) { f.heldTaken = true; }), "the first taken by another: the second");
    Check(next([](Promise&, Facts& f) { f.castable = false; }), "the first cannot be cast at: the second");
    Check(next([](Promise& p, Facts&) { p.noWay = true; }), "no way to the first: the second");
    Check(!next([](Promise&, Facts& f) { f.ageMs = PROMISE_MS; }), "the first past the limit: no second clock");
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
    Check(!Bars(PROMISE, State::Begun, FROSTBOLT, TARGET, true), "begun: nothing barred");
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
    Promise const first = Made(Promise{}, answer, TARGET, false, false, 1000);
    Check(first.sinceMs == 1000, "the clock starts at the promise");
    Check(Made(first, Promise{}, TARGET, false, false, 5000).sinceMs == 1000, "the attack again restarts no clock");
    Check(Made(first, answer, TARGET, false, false, 5000).sinceMs == 1000, "a new answer naming the same hold neither");
    Check(Made(first, Answered(answer, TARGET, 33, SPELL), TARGET, false, true, 5000).sinceMs == 1000,
          "another held one while the first stands: no new clock");
    Check(Made(first, Answered(answer, TARGET, HELD, 339), TARGET, false, true, 5000).sinceMs == 1000,
          "another spell for the same held one: no new clock");
}

void Stay()
{
    Check(Promisable(false, false), "free to walk: any hold");
    Check(Promisable(true, true), "told to stay: the one in reach");
    Check(!Promisable(true, false), "told to stay: none out of reach");
}

void WalkGivesWay()
{
    Check(ComesFirst(With([](Facts&) {})), "BA15: a hold to come: the walk orders nothing");
    Check(!ComesFirst(With([](Facts& f) { f.holdOn = true; })), "BA15: the hold on: the walk may go on");
    Check(!ComesFirst(With([](Facts& f) { f.fights = true; })), "BA15: the fight begun without it: the walk's again");
    Check(!ComesFirst(With([](Facts& f) { f.heldStands = false; })), "BA15: refused: the walk's again");
    Check(!ComesFirst(With([](Facts& f) { f.targetStands = false; })), "BA15: over: the walk's again");
}

void Words()
{
    Check(std::string(Word(State::Pending)) == "pending" && std::string(Word(State::Kept)) == "kept" &&
              std::string(Word(State::Begun)) == "begun" && std::string(Word(State::Refused)) == "refused" &&
              std::string(Word(State::Over)) == "over",
          "the row's words");
    Check(Stands(State::Pending) && Stands(State::Kept) && Stands(State::Begun) && !Stands(State::Refused) &&
              !Stands(State::Over),
          "it stands while pending, kept or begun");
    Promise expired = Stepped(PROMISE, State::Kept, false);
    Check(StateOf(expired, Before()) == State::Pending, "the hold ended before the fight: pending again");
    expired = Stepped(expired, State::Pending, false);
    Facts fight = Before();
    fight.fights = true;
    Check(StateOf(expired, fight) == State::Begun, "and the fight begun without it: begun");
}
}  // namespace

int main()
{
    States();
    EveryFact();
    Life();
    WhichAnswer();
    ChangingPlaces();
    TheHeldOneIsLeft();
    Gate();
    Clock();
    Stay();
    WalkGivesWay();
    Words();
    std::cout << "hold-first: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
