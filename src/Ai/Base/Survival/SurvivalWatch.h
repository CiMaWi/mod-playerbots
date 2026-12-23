/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SURVIVALWATCH_H
#define PLAYERBOTS_SURVIVALWATCH_H

#include "Define.h"

class PlayerbotAI;

// PvP survival (VR8): what the match record says about how a bot lives and dies, counted for every bot of a harness
// match whatever its rules are, so both sides of a comparison are measured alike. Off outside of counted matches
namespace SurvivalWatch
{
// Every bot tick of a counted match
void Tick(PlayerbotAI* botAI);
// A cast or item use of the bot that succeeded
void Cast(PlayerbotAI* botAI, uint32 spellId);
// The bot died (the map thread, at the death)
void Died(PlayerbotAI* botAI);
}  // namespace SurvivalWatch

#endif
