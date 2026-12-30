/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GIVEUPRULES_H
#define _PLAYERBOT_GIVEUPRULES_H

#include <cmath>
#include <cstdint>

#include "SteeringRules.h"
#include "WayRoundTypes.h"

// How long the layer holds a bot whose walk gave up (awareness-6 AY5, AY.6). The give-up goes to the record of the walk
// (WalkRules.h), whose owner acts on it at the turn the give-up wakes it for. A walk without a record has nobody who
// would: it is forgotten at once, and the bot takes another step
namespace GiveUpRules
{
// A dungeon run's driver keeps no record and asks before each of its walks (Steering::TakeBlocked): one that asked this
// recently takes the end
constexpr std::uint32_t ASKED_MS = 60000;
// The same walk forgotten once more before the same creature stands this long: its next order would else fail many
// times a second
constexpr std::uint32_t REPEAT_MS = 2000;
constexpr float SAME_END_YARDS = 3.0f;

#ifdef GIVE_UP_RULES_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    NobodyForgets,
    DriverForgets,
    RecordForgets,
    RepeatsAtOnce,
    RepeatIsAnyEnd,
    RepeatIsAnyCreature,
    NoNet
};
inline Mutant mutant = Mutant::None;
inline bool Is(Mutant one) { return mutant == one; }
#endif

enum class End : std::uint8_t
{
    Stands,     // the hold goes on: its caller has the turn
    Forgotten,  // nobody would take it: over at once
    Net         // nobody took it in time: over all the same
};

struct Walk
{
    WayRoundRules::Spot end;
    std::uint64_t creature = 0;  // the one the give-up names
};

// The last walk forgotten
struct Memory
{
    std::uint32_t atMs = 0;  // 0: none
    Walk walk;
};

struct Facts
{
    bool heard = false;         // the walk has a record
    std::uint32_t askedMs = 0;  // when the driver last asked for a walk's end, 0: never
    std::uint32_t gaveUpMs = 0;
    std::uint32_t nowMs = 0;
    Walk walk;
};

// O(1)
inline End EndOf(Facts const& facts, Memory& memory)
{
    bool forgets = !facts.heard && !(facts.askedMs && facts.nowMs - facts.askedMs <= ASKED_MS);
#ifdef GIVE_UP_RULES_MUTANTS
    forgets = (!facts.heard || Is(Mutant::RecordForgets)) && !Is(Mutant::NobodyForgets) &&
              (Is(Mutant::DriverForgets) || !(facts.askedMs && facts.nowMs - facts.askedMs <= ASKED_MS));
#endif
    if (forgets)
    {
        bool sameEnd =
            std::hypot(memory.walk.end.x - facts.walk.end.x, memory.walk.end.y - facts.walk.end.y) <= SAME_END_YARDS;
        bool sameCreature = memory.walk.creature == facts.walk.creature;
        bool soon = memory.atMs && facts.nowMs - memory.atMs < REPEAT_MS;
#ifdef GIVE_UP_RULES_MUTANTS
        sameEnd = sameEnd || Is(Mutant::RepeatIsAnyEnd);
        sameCreature = sameCreature || Is(Mutant::RepeatIsAnyCreature);
        soon = soon && !Is(Mutant::RepeatsAtOnce);
#endif
        if (soon && sameEnd && sameCreature)
            return End::Stands;
        memory = {facts.nowMs ? facts.nowMs : 1, facts.walk};
        return End::Forgotten;
    }
#ifdef GIVE_UP_RULES_MUTANTS
    if (Is(Mutant::NoNet))
        return End::Stands;
#endif
    return facts.nowMs - facts.gaveUpMs >= SteeringRules::BLOCKED_HOLD_MS ? End::Net : End::Stands;
}
}  // namespace GiveUpRules

#endif
