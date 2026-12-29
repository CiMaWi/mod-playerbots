/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPWATERRULES_H
#define _PLAYERBOT_GROUPWATERRULES_H

#include <cstdint>

// A group in water (water-movement WM16). Game-free: BotMotion.cpp does what it says. Proven by
// tests/dive-rules-selftest.cpp.
namespace GroupWaterRules
{
#ifdef DIVE_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    AlwaysDive,   // a follower never holds above the unit it follows
    HoldInFight,  // it holds also above a fight
    HoldFarEnd,   // it holds for a move that ends under water far ahead
    HoldRoofed,   // it holds although rock lies between the surface and the unit
    PlanOwnOnly   // the breathing spells ignore the leader
};
inline Mutant mutant = Mutant::None;
#define GROUP_WATER_MUTANT(which) (mutant == Mutant::which)
#else
#define GROUP_WATER_MUTANT(which) false
#endif

// A move of the followed unit that ends under water this near on the map takes it down to something there; one that
// ends farther off is a way it is still on
constexpr float LOCAL_END_YARDS = 15.0f;

// What a follower reads of the unit it follows. The place is where it stands, or where its move ends
struct Followed
{
    bool inCombat = false;   // the followed unit fights
    bool endsUnder = false;  // the place is under water
    float endYards = 0.0f;   // from the unit to the place, on the map
    bool openAbove = false;  // open water from the surface down to the place
};

// The follower holds at the surface above a unit that only works below (WM.7: a fight is a reason to go down). Under a
// roof there is no surface above to wait at, so a way through is followed
inline bool HoldsAbove(Followed const& followed)
{
    if (GROUP_WATER_MUTANT(AlwaysDive) || !followed.endsUnder)
        return false;

    if (followed.inCombat && !GROUP_WATER_MUTANT(HoldInFight))
        return false;

    return (followed.endYards <= LOCAL_END_YARDS || GROUP_WATER_MUTANT(HoldFarEnd)) &&
           (followed.openAbove || GROUP_WATER_MUTANT(HoldRoofed));
}

// Whether the breathing spells are wanted: the bot swims, or a dive is planned: its own, or its leader is below
inline bool WantsBreathing(bool swimming, bool ownDive, bool leaderUnder)
{
    return swimming || ownDive || (leaderUnder && !GROUP_WATER_MUTANT(PlanOwnOnly));
}
}  // namespace GroupWaterRules

#undef GROUP_WATER_MUTANT

#endif
