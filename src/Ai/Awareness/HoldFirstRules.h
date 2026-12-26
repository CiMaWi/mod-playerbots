/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HOLDFIRSTRULES_H
#define _PLAYERBOT_HOLDFIRSTRULES_H

#include <cstdint>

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
    bool begun = false;  // the fight has begun since the promise was made
    bool noWay = false;  // the walk to the held one found no way there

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

// The promise after the bot's attack on `target`: the last answer's hold when it is for this target and no fight runs
// yet; the promise there is when the same target is attacked again (another attack mode); else none
constexpr Promise Made(Promise const& promise, Promise const& last, std::uint64_t target, bool fights)
{
    if (last && last.target == target && !fights)
        return last;
    return promise.target == target ? promise : Promise{};
}

enum class State : std::uint8_t
{
    Pending,  // the hold comes first: nothing else of the bot starts the fight
    Kept,     // the hold is on, or the fight has begun; a resisted hold is cast again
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
};

// No clock: a walk to the held one that finds no way refuses the promise, one that gets nowhere ends by the engine's
// own drop (EngineRules::VICTIM_MS)
constexpr State StateOf(Promise const& promise, Facts const& facts)
{
    if (!facts.targetStands || (promise.begun && !facts.fights))
        return State::Over;
    if (facts.holdOn || facts.fights)
        return State::Kept;
    if (!facts.heldStands || facts.heldTaken || !facts.castable || promise.noWay)
        return State::Refused;
    return State::Pending;
}

// While the promise stands, the held one is judged as a marked unit by the hold's rule (ControlRules::HoldDue), also
// before it fights, and the bot's pet leaves it alone
constexpr bool Stands(State state) { return state == State::Pending || state == State::Kept; }

// The fight has a free enemy (EngineRules::RefusedForControl) also while the promise stands and its target is free: the
// neighbours come about 2 s after the hold, and until then the attackers scan lists the held one alone
constexpr bool FreeEnemy(bool scanned, bool stands, bool targetFree) { return scanned || (stands && targetFree); }

constexpr char const* Word(State state)
{
    switch (state)
    {
        case State::Pending:
            return "pending";
        case State::Kept:
            return "kept";
        case State::Refused:
            return "refused";
        default:
            return "over";
    }
}
}  // namespace HoldFirstRules

#endif
