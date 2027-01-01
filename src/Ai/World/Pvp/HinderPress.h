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

// The best ready tool at `foe`; `hold`: what was pressed. `press` false only looks whether there is one.
// `waitsForTurn`: stop at a tool that needs a turn (Turns); else try the tools behind it. `slowsOnly`: only a slow or a
// root, also while an older slow runs on him (the caller found it about to end)
Press PressAt(PlayerbotAI* botAI, Player* foe, bool press, bool waitsForTurn, HinderRules::Hold& hold,
              bool slowsOnly = false);
}  // namespace Hinder

#endif
