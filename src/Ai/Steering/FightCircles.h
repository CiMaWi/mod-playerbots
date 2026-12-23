/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCIRCLES_H
#define _PLAYERBOT_FIGHTCIRCLES_H

#include <memory>
#include <vector>

#include "FightCircleRules.h"

class Player;

// The obstacles of an arena's map that a bot can circle (positioning INTERFACE.md section 1.18, VP21), found once a map
// id for the whole server. The arenas of one map id share them: they do not move, and nothing in them names a mesh, a
// map or a unit.
namespace FightCircles
{
using Rings = std::shared_ptr<std::vector<FightCircleRules::Ring> const>;

// The rings of the bot's map. Empty while they are searched, and outside the arenas they are searched in; a call does
// one bounded step of the search, or none while another map's thread is at it. On the bot's map thread
Rings Of(Player* bot);
}  // namespace FightCircles

#endif
