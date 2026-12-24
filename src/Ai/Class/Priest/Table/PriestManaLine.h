/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PRIESTMANALINE_H
#define PLAYERBOTS_PRIESTMANALINE_H

#include <cstdint>

namespace priest
{
// KC.56: the damage rows of "holy dps" and "shadow" spend at or above the line (the medium-mana line) or in
// Shadowform, which forbids every heal, so a line there would only cost damage; below it the heals, the survival
// rows and the wand keep the mana (the "damage mana" trigger, PriestTriggers.h)
constexpr bool SpendsOnDamage(bool shadowform, uint32_t manaPct, uint32_t line)
{
    return shadowform || manaPct >= line;
}
}  // namespace priest

#endif
