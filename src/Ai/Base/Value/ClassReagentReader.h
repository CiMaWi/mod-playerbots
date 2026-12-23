/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLASSREAGENTREADER_H
#define _PLAYERBOT_CLASSREAGENTREADER_H

#include "ClassReagents.h"

class Player;

// The kept and the bought list of a bot's class spells (ClassReagents.h), from one walk over its spell map. Defined in
// ItemUsageValue.cpp.
namespace ClassReagentReader
{
ClassReagents::Lists Read(Player* bot);
}

#endif
