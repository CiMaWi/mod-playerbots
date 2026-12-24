/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_WARWATCH_H
#define PLAYERBOTS_WARWATCH_H

#include "Define.h"

// Bots in Wintergrasp's war: they take the invitation, fight by their side's plan (WintergraspRules.h) while it lasts,
// and go back to their own lives after it
namespace WarWatch
{
void Update(uint32 diff);  // world thread
}

#endif
