/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HINDERPRESS_H
#define _PLAYERBOT_HINDERPRESS_H

#include "HinderRules.h"

class Player;
class PlayerbotAI;

// The press of a tool of HinderRules.h at an enemy player: a fleeing bot at its pursuer (FleeAttackersAction), a bot
// that fights from a distance at who is on it (HoldOffAction)
namespace Hinder
{
enum class Press : std::uint8_t
{
    None,      // the bot has no tool that helps against him from there
    NotReady,  // it has one, not now
    Turns,     // it turns towards him first (or he is not to be hit from here): ask again
    Pressed
};

// The best ready tool at `foe`; `hold`: what was pressed. `press` false only looks whether there is one
Press PressAt(PlayerbotAI* botAI, Player* foe, bool press, HinderRules::Hold& hold);
}  // namespace Hinder

#endif
