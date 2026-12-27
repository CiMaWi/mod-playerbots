/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLPETRULES_H
#define _PLAYERBOT_PULLPETRULES_H

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "TakeRules.h"

// The bot's pet in a pull (awareness-6 AY7): a pet sent at a creature that still stands near its group is noticed by
// that group. So it waits by the bot until the creature has come out, and where the creature does not come out, the
// pet's way to it counts among what the pull brings. Free of core objects so tests/pull-pet-selftest.cpp proves it;
// HoldFirst.cpp and PullAsk.cpp read the facts
namespace PullPetRules
{
using AwarenessRules::Approach;
using AwarenessRules::Picture;
using AwarenessRules::Seen;

// Tuning values
constexpr float BEHIND_YARDS = 3.0f;  // the core sends a pet behind its target: that much beyond it
constexpr float PET_SPEED = 7.0f;     // yards a second at the least: how far a wanderer gets meanwhile
constexpr float AT_BOT_YARDS = 5.0f;  // the creature has come up to the bot, where the pet stands already

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    NeverWaits,
    WaitsForEver,
    OnlyItsPlace,
    StopsAtTheTarget,
    FightersNotice,
    TargetNotices,
    ShooterComes,
    RootedComes
};

#ifdef PULL_PET_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

struct Place
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Whether the creature leaves its place for the bot. One that shoots stands and casts, unless it is drawn round a
// corner; one that cannot move stays
constexpr bool Comes(bool shoots, bool corner, bool cannotMove)
{
    return (!cannotMove || Wrong(Mutant::RootedComes)) && (!shoots || corner || Wrong(Mutant::ShooterComes));
}

// The pet's way at the creature, from where it stands to behind it
inline Approach WayAt(Place const& pet, Place const& creature)
{
    Approach way{pet.x, pet.y, pet.z, creature.x, creature.y, creature.z};
    float const yards = std::hypot(creature.x - pet.x, creature.y - pet.y);
    if (yards > 0.0f && !Wrong(Mutant::StopsAtTheTarget))
    {
        way.toX += (creature.x - pet.x) / yards * BEHIND_YARDS;
        way.toY += (creature.y - pet.y) / yards * BEHIND_YARDS;
    }
    way.seconds = (yards + BEHIND_YARDS) / PET_SPEED;
    return way;
}

// Who of the picture notices the pet on that way: the bot's own notice radii, the pet being of its level. `target` is
// the creature's slot
inline AwarenessRules::UnitList Noticing(Picture const& picture, std::int16_t target, Approach const& way)
{
    Approach asked = way;
    if (Wrong(Mutant::OnlyItsPlace))
        asked = {way.fromX, way.fromY, way.fromZ, way.fromX, way.fromY, way.fromZ};
    AwarenessRules::UnitList list;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if ((static_cast<std::int16_t>(i) != target || Wrong(Mutant::TargetNotices)) &&
            (!AwarenessRules::Fights(unit) || Wrong(Mutant::FightersNotice)) &&
            AwarenessRules::JoinsOnApproach(unit, asked))
            list.refs[list.size++] = static_cast<std::int16_t>(i);
    }
    return list;
}

// Whether the pet stays by the bot now
inline bool Waits(Picture const& picture, std::int16_t target, Place const& bot, Place const& pet,
                  Place const& creature)
{
    if (Wrong(Mutant::NeverWaits))
        return false;
    if (Wrong(Mutant::WaitsForEver))
        return true;
    float const yards = std::hypot(std::hypot(creature.x - bot.x, creature.y - bot.y), creature.z - bot.z);
    return yards > AT_BOT_YARDS && Noticing(picture, target, WayAt(pet, creature)).size > 0;
}
}  // namespace PullPetRules

#endif
