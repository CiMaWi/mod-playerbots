/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CLASSREAGENTREADER_H
#define _PLAYERBOT_CLASSREAGENTREADER_H

#include <vector>

#include "ClassReagents.h"

class Player;

// The bought list of a bot's class spells (ClassReagents.h); the kept list is ItemUsageValue::ClassSpellReagents.
// Read in ItemUsageValue.cpp.
namespace ClassReagentReader
{
std::vector<ClassReagents::Purchase> Bought(Player* bot);
}

#endif
