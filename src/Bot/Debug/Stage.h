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
// The run (AU42): the player's first step (more than 0.5 yd) lets the copies go, each following its recorded places
// until it notices the player or the record ends, and starts the player's recording; a try ends at the goal (3 yd),
// `done`, death (revived on the spot) or logout, is written to `<store>/stage/tries/<case>/` and makes a line in
// `<store>/stage/<list>-results.jsonl`. A player that leaves the case's map ends the stage; the copies are removed
// on the case's map.
namespace Stage
{
// True while a player stages; written on the world thread, one relaxed load per world tick and logout
extern std::atomic<bool> anyStage;

inline bool Any() { return anyStage.load(std::memory_order_relaxed); }

// World thread, each tick: the phase held, a placed player's copies summoned once it has landed, the release, the
// copies' record, the try's ends, a stage whose player turned GM mode or the bot watch on or left the case's map ended
void Update();
// World thread, before a logout (and before the scene's): the try written, the copies removed, the phase back
void OnLogout(Player* player);
// The death hook, on the thread that killed the player (its map's): the slot only marks the death, the next world tick
// ends the try (whoever revived the player meanwhile, as the headless test player does itself)
void OnDied(Player* player);
// `.playerbots stage <character>|me load <list> [yes]|next|again|skip|done|end|status` (game master, console)
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Stage

#endif
