/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CONTROLWINDOW_H
#define _PLAYERBOT_CONTROLWINDOW_H

#include "CcState.h"

class PlayerbotAI;

// Trial: the team's burst window (PvP control VC12), a stand-in for the arena team's reading. While it is open the
// team fights `Victim` and keeps `ShutOut`, an enemy healer, from its work
namespace ControlWindow
{
// The answer of the bot's own reading or of a mate that called the window, kept CC_READY_REFRESH_MS
CcWindow const& Of(PlayerbotAI* botAI);

// How precious a control is, 0..1: what it costs the team to have spent it when the window opens
float Precious(CcBotState const& state, uint8 row);
}  // namespace ControlWindow

#endif
