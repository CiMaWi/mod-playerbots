/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUESAPRULES_H
#define PLAYERBOTS_ROGUESAPRULES_H

#include <cstdint>

// Class combat KC16e-3 (KC.209): the Sap before a pull. A creature beside the bot's target that would join the fight
// is sapped first, while the target is not yet fighting the bot; the next Opener row then opens on the target. Pure:
// `RogueOpeningActions.cpp` reads the facts of the bot's near list, the selftest `spec-table` decides them
namespace rogue::SapRules
{
#ifdef ROGUE_SAP_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    NoCombatTerm,  // a creature already fighting is picked (the spell refuses it: the row would fail on every tick)
    NoRadiusTerm   // a creature beyond the assistance radius is picked (one that would not join)
};

inline Mutant mutant = Mutant::None;
#endif

// What the pick reads of one unit of the bot's near list
struct Near
{
    bool creature = false;  // a creature no player controls (a player's Sap is the PvP plans')
    bool alive = false;
    bool enemy = false;     // one the bot may attack (neutral or hostile: a neutral one joins by assistance too)
    bool fighting = false;  // in combat with anyone
    bool held = false;      // under a crowd control damage breaks (a Sap already on it)
    bool sappable = false;  // of a creature type the spell accepts (Humanoid, Beast, Demon, Dragonkin)
    bool isTarget = false;  // the bot's current target
    float toTarget = 0.0f;  // yards to the current target, the object sizes taken off (as the core's assistance)
};

// The unit would join the fight on the target and the Sap can hold it (KC.209): a creature the bot may attack, out of
// combat, of a type Sap accepts, not held already, within the core's assistance radius of the target and not the
// target. Not "hostile": the core's assistance asks the helper's friendship with the target, not its reaction to the
// bot, so a neutral creature joins as well (KC16e-3 run 1: Grell and Young Thistle Boar, faction template 189)
inline bool Joins(Near const& unit, float assistRadius)
{
    bool outOfCombat = !unit.fighting;
    bool inRadius = unit.toTarget <= assistRadius;
#ifdef ROGUE_SAP_MUTANTS
    if (mutant == Mutant::NoCombatTerm)
        outOfCombat = true;
    if (mutant == Mutant::NoRadiusTerm)
        inRadius = true;
#endif
    return unit.creature && unit.alive && unit.enemy && outOfCombat && !unit.held && unit.sappable && !unit.isTarget &&
           inRadius;
}

// The Sap row is useful only before the pull: the current target is not yet in combat with the bot
inline bool Due(bool targetFightsBot) { return !targetFightsBot; }
}  // namespace rogue::SapRules

#endif
