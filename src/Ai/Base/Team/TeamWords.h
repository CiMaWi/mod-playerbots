/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TEAMWORDS_H
#define PLAYERBOTS_TEAMWORDS_H

#include "Define.h"

class PlayerbotAI;

// Arena team play (VA10): the bot nearest to a person tells its team in the arena what it is after, one short line for
// each new goal (TeamWordsRules.h). A team of bots stays silent and pays nothing but the look for a person
namespace TeamWords
{
constexpr uint32 LOOK_MS = 500;

// At the bot's update in an arena, on its map thread
void Update(PlayerbotAI* botAI, uint32 nowMs);
}  // namespace TeamWords

#endif
