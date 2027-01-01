/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KEEPCLEARRULES_H
#define _PLAYERBOT_KEEPCLEARRULES_H

#include <cstddef>
#include <cstdint>
#include <limits>

#include "SteeringRanks.h"
#include "SteeringRules.h"

// Awareness-9 BE3 (BE.5): a creature after the bot that nothing can hurt and that is slower than it. It is no target,
// so with only it left the party is at peace, rests, and is struck. Whoever it is after keeps out of its reach, in a
// fight and out of it. Creatures only: a player's immunities and the fight's own steps back are FightPlaceRules'
namespace KeepClearRules
{
// Beyond its reach: this near it moves the bot, and the step goes this far. At 2 yd/s that leaves about 3.5 s between
// two steps
constexpr float NEAR_YARDS = 3.0f;
constexpr float OUT_YARDS = 10.0f;
// The step is over this much before its end: the layer stands as soon as a row breaks by no more than its tolerance
constexpr float DONE_YARDS = 1.0f;
constexpr std::size_t FOES_MAX = 4;
constexpr std::uint32_t ALL_SCHOOLS = 0x7F;  // SPELL_SCHOOL_MASK_ALL

struct Foe
{
    std::uint64_t id = 0;
    bool creature = false;  // and no player's
    bool afterBot = false;
    std::uint32_t immuneSchools = 0;   // no damage of these schools hurts it now
    std::uint32_t endlessSchools = 0;  // ... by an effect without an end
    float speed = 0.0f;                // 0: it cannot move
    float yards = 0.0f;                // from centre to centre, like its reach
    float reach = 0.0f;
    float walkEndYards = -1.0f;  // from it to the end of a walk of the bot's own; negative: none runs
};

struct Self
{
    float speed = 0.0f;  // 0: the bot cannot move
    bool casts = false;  // what a step would break
    float castSeconds = 0.0f;
};

#ifdef KEEP_CLEAR_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    SpeedNotAsked,  // one as fast as the bot too
    EndNotAsked,    // a shield of a few seconds too
    AfterNotAsked,  // one that is after another too
    SomeSchools,    // immune to one school is enough
    CastNotAsked,   // every cast is broken
    HoldsWalk       // a walk that leads away from it is stopped for it
};
inline Mutant mutant = Mutant::None;
#endif

// Nothing hurts it for as long as it shows, and the bot can always walk away from it
inline bool Untouchable(Foe const& foe, float botSpeed)
{
    bool after = foe.afterBot;
    bool slower = foe.speed < botSpeed;
    std::uint32_t immune = foe.immuneSchools & foe.endlessSchools;
#ifdef KEEP_CLEAR_MUTANTS
    after = after || mutant == Mutant::AfterNotAsked;
    slower = slower || mutant == Mutant::SpeedNotAsked;
    if (mutant == Mutant::EndNotAsked)
        immune = foe.immuneSchools;
    if (mutant == Mutant::SomeSchools && immune)
        immune = ALL_SCHOOLS;
#endif
    return foe.creature && after && slower && (immune & ALL_SCHOOLS) == ALL_SCHOOLS;
}

// How long it needs to come within reach of a bot that stands
inline float ArrivalSeconds(Foe const& foe)
{
    float const way = foe.yards - foe.reach;
    if (way <= 0.0f)
        return 0.0f;
    return foe.speed > 0.0f ? way / foe.speed : std::numeric_limits<float>::max();
}

// Whether the bot keeps clear of it now. `held`: it did at the step before
inline bool Keeps(Foe const& foe, Self const& self, bool held)
{
    if (!Untouchable(foe, self.speed))
        return false;
    bool castFirst = self.casts && self.castSeconds < ArrivalSeconds(foe);
    bool leaves = !held && foe.walkEndYards >= foe.reach + OUT_YARDS;
#ifdef KEEP_CLEAR_MUTANTS
    castFirst = castFirst && mutant != Mutant::CastNotAsked;
    leaves = leaves && mutant != Mutant::HoldsWalk;
#endif
    return !castFirst && !leaves && foe.yards < foe.reach + (held ? OUT_YARDS - DONE_YARDS : NEAR_YARDS);
}

// The keep-out round it, for the layer
inline SteeringRules::Entry EntryOf(Foe const& foe)
{
    SteeringRules::Entry entry;
    entry.anchor = SteeringRules::Anchor::Unit;
    entry.unitId = foe.id;
    entry.kind = SteeringRules::Kind::FartherThan;
    entry.range = foe.reach + OUT_YARDS;
    entry.rank = Steering::RankValue(Steering::Rank::Untouchable);
    return entry;
}
}  // namespace KeepClearRules

#endif
