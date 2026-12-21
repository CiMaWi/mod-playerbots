/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STAGE_H
#define _PLAYERBOT_STAGE_H

#include <atomic>

class ChatHandler;
class Player;

// The stage (awareness-4 AU41, PLAN §3.6): a player is put into a recorded bot scene's moment (a case of a list the hub
// writes to `<store>/stage/<list>.txt`, StageFile.h): its place, level, health and mount, in a phase of its own (bit
// 16 + slot) where the world's creatures are neither seen nor fight, with copies of the recorded creatures summoned
// in that phase, passive and rooted. `end`, a logout and a server stop leave no copy and the phase the player's auras
// give (1). A tool, off until used: nothing runs while no player stages. Threads: the commands, the world tick and the
// logout run on the world thread while no map update runs; all of the stage's state changes there.
namespace Stage
{
// True while a player stages; written on the world thread, one relaxed load per world tick and logout
extern std::atomic<bool> anyStage;

inline bool Any() { return anyStage.load(std::memory_order_relaxed); }

// World thread, each tick: the phase held, a placed player's copies summoned once it has landed, a stage whose player
// turned GM mode or the bot watch on ended
void Update();
// World thread, before a logout: the player's copies removed, the phase back, the stage ends
void OnLogout(Player* player);
// `.playerbots stage <character>|me load <list> [yes]|next|again|skip|end|status` (game master, console)
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Stage

#endif
