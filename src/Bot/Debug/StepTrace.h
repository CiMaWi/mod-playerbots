/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STEPTRACE_H
#define _PLAYERBOT_STEPTRACE_H

#include <atomic>

class ChatHandler;
class Player;
class PlayerbotAI;
class WorldPacket;

// `playerbots watch steps <bot> on|off` and `playerbots watch steps off` (tests only; pathing-2 PB31): where the server
// has the bot at each update, and each move that a client is sent for it. Two kinds of JSON line, `t` in UTC ms:
// - `step`, after the bot's AI update, unless nothing changed: place, spline (id, whether it is new, the piece under
//   way of how many, its two ends), the heights at the place (`grid`: the terrain; `ground`: the server's ground;
//   `mesh`: the bots' floor, with `off`, the yards across to it; null: none), movement flags and generator, the trip's
//   last act and target;
// - `move`, a movement packet that begins with the bot's guid, to the bot's own session (`self`) or to a person who
//   sees it: SMSG_MONSTER_MOVE with its start, flags, duration and points as the client unpacks them (the points
//   between are sent in quarter yards), a MSG_MOVE_* with its flags and place, any other by its name.
// Written to `<store>/scenes/<session>/<utc>-<bot>-steps-<piece>.jsonl`, a piece when 1 MB is full and at `off`; the
// world log must be on. Bots' map threads and the world thread share the traces under one lock, taken only while a
// trace runs.
namespace StepTrace
{
// True while a trace runs: one relaxed load per bot update and per packet
extern std::atomic<bool> any;

inline bool Any() { return any.load(std::memory_order_relaxed); }

// The bot's map thread, after its AI update
void Sample(PlayerbotAI* botAI, Player* bot);
// The sender's thread: a packet to `receiver`, a bot (`receiverIsBot`) or a person
void OnPacket(Player* receiver, bool receiverIsBot, WorldPacket const& packet);
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace StepTrace

#endif
