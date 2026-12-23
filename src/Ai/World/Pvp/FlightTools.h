/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLIGHTTOOLS_H
#define _PLAYERBOT_FLIGHTTOOLS_H

#include <string_view>

#include "Define.h"

class PlayerbotAI;
class Unit;

// The game side of FlightToolRules. The bot's map thread
namespace FlightTools
{
// The bot has a spell ready that would carry it away from its attackers
bool Ready(PlayerbotAI* botAI);

// What was pressed: the spell (0: nothing) and the world log's words for it
struct Pressed
{
    uint32 spellId = 0;
    char const* choice = "";
    std::string_view reason;
};

// The presses of a flight, on the run. Each gives way to a cast under way and to the global cooldown
// The protection that is due (Survival::PickFor)
Pressed Guard(PlayerbotAI* botAI);
// The tool of FlightToolRules that fits the flight now
Pressed Away(PlayerbotAI* botAI, Unit* pursuer);
}  // namespace FlightTools

#endif
