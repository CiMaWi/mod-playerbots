/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HOLDFIRSTRULES_H
#define _PLAYERBOT_HOLDFIRSTRULES_H

#include <cstdint>

#include "EngineRules.h"

// AX7d1: the promise to hold one neighbour before the fight with the target begins. The take was judged with that
// neighbour held (TargetAnswer::holds), so until it is, nothing else of the bot may start the fight. Free of core
// objects so tests/hold-first-selftest.cpp proves it offline; HoldFirst.cpp reads the facts. Raw GUIDs, 0 for none
namespace HoldFirstRules
{
struct Promise
{
    std::uint64_t target = 0;
    std::uint64_t held = 0;
    std::uint32_t spell = 0;
    bool begun = false;         // the fight has begun since the promise was made
    bool kept = false;          // the hold was on at the last step; in the fight this stays (Stepped)
    bool noWay = false;         // the walk to the held one found no way there
    std::uint32_t sinceMs = 0;  // when this hold was first promised: its clock

    constexpr explicit operator bool() const { return held != 0; }
};

// The bot's last answer about a target, as the promise reads it: an answer with a hold replaces it, one without ends
// the hold kept for that same target, and one about another target leaves it (a walk judges whom it passes)
constexpr Promise Answered(Promise const& last, std::uint64_t target, std::uint64_t held, std::uint32_t spell)
{
    if (held)
        return Promise{target, held, spell};
    return last.target == target ? Promise{} : last;
}

// How long a hold may stay to come, from the first promise of it: instances have no other drop (EngineRules step 6)
constexpr std::uint32_t PROMISE_MS = EngineRules::VICTIM_MS;

// The promise after the bot's attack on `target`: the last answer's hold when it is for this target and no fight runs
// yet; the promise there is when the same target is attacked again (another attack mode); else none.
// `stands`: the promise there is still stands for this target (Stands). Then its held one stays, whichever neighbour
// the new answer names: two like creatures that change places would have the bot walk to and fro (class-combat-5 KG.4)
constexpr Promise Made(Promise const& promise, Promise const& last, std::uint64_t target, bool fights, bool stands,
                       std::uint32_t nowMs = 0)
{
    bool const again = promise && promise.target == target;
    if (!last || last.target != target || fights)
        return again ? promise : Promise{};
    Promise made = last;
    if (!again || promise.held != last.held)
    {
        // Past its clock it stays too: the next step refuses it and leaves the target, no second clock begins
        if (again && (stands || nowMs - promise.sinceMs >= PROMISE_MS))
            return promise;
        made.sinceMs = nowMs;
        return made;
    }
    // A new answer naming the same held one, with whichever spell, restarts no clock; its way is asked anew
    made.sinceMs = promise.sinceMs;
    made.kept = promise.kept;
    return made;
}

enum class State : std::uint8_t
{
    Pending,  // the hold comes first: nothing else of the bot starts the fight
    Kept,     // the hold is on, or was on in this fight
    Begun,    // the fight has begun without the hold; a resisted hold is cast again
    Refused,  // before the fight: the hold cannot be cast any more
    Over      // the target is dead or changed, or the fight ended
};

struct Facts
{
    bool targetStands = false;  // the bot lives and its current target is the promise's, alive
    bool fights = false;        // the bot is in combat, with either of the two or with anyone else
    bool holdOn = false;        // the bot's own aura of the spell is on the held one
    bool heldStands = false;    // the held one is there and alive
    bool heldTaken = false;     // another holds or fights it
    bool castable = false;      // the bot can cast the spell, its range and sight aside, or has cast it at the held one
    std::uint32_t ageMs = 0;    // since this hold was first promised
};

// Before the fight the promise ends by a walk that finds no way, and at the latest by its clock (PROMISE_MS)
constexpr State StateOf(Promise const& promise, Facts const& facts)
{
    if (!facts.targetStands || (promise.begun && !facts.fights))
        return State::Over;
    if (facts.holdOn || (facts.fights && promise.kept))
        return State::Kept;
    if (facts.fights)
        return State::Begun;
    if (!facts.heldStands || facts.heldTaken || !facts.castable || promise.noWay || facts.ageMs >= PROMISE_MS)
        return State::Refused;
    return State::Pending;
}

// The standing promise after a step that found it in `state`. A hold that breaks in the fight was kept all the same;
// one that ends before the fight is to come again
constexpr Promise Stepped(Promise promise, State state, bool fights)
{
    promise.begun = promise.begun || fights;
    promise.kept = state == State::Kept;
    return promise;
}

// AY6: what the pending hold keeps back. `spell` is 0 for a swing, `at` the unit aimed at (0 for none but the bot),
// `harms` whether it does harm to an enemy
constexpr bool Bars(Promise const& promise, State state, std::uint32_t spell, std::uint64_t at, bool harms)
{
    return harms && state == State::Pending && !(spell == promise.spell && (at == promise.held || !at));
}

// AY.7: whether a hold may be promised: told to stay, only one the bot reaches from where it stands
constexpr bool Promisable(bool stays, bool reaches) { return !stays || reaches; }

// While the promise stands, the held one is judged as a marked unit by the hold's rule (ControlRules::HoldDue), also
// before it fights, and the bot's pet leaves it alone
constexpr bool Stands(State state) { return state == State::Pending || state == State::Kept || state == State::Begun; }

// The fight has a free enemy (EngineRules::RefusedForControl) also while the promise stands and its target is free: the
// neighbours come about 2 s after the hold, and until then the attackers scan lists the held one alone
constexpr bool FreeEnemy(bool scanned, bool stands, bool targetFree) { return scanned || (stands && targetFree); }

// BA15: while the hold is to come it comes first: nothing else of the bot starts the fight, and its walk orders
// nothing toward it, so the walk to the held one has one owner (HoldFirst)
constexpr bool ComesFirst(State state) { return state == State::Pending; }

constexpr char const* Word(State state)
{
    switch (state)
    {
        case State::Pending:
            return "pending";
        case State::Kept:
            return "kept";
        case State::Begun:
            return "begun";
        case State::Refused:
            return "refused";
        default:
            return "over";
    }
}
}  // namespace HoldFirstRules

#endif
