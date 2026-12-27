/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AWARENESSREDIRECT_H
#define PLAYERBOTS_AWARENESSREDIRECT_H

#include <string_view>

class ChatHandler;
class Player;
class PlayerbotAI;
class WorldPacket;

// `playerbots aw redirect <bot> <interval ms> <course> [lead <yd>] [end stand|keep|halt] [for <s>]
// [order straight|curve]` (tests only, the
// scripted mover of awareness-2 AS1; the constraint `redirect`): the bot follows a course whose movement order is
// replaced every interval (0: at every update), and the rows say what the engine made of it. Courses, from the bot's
// place at the take:
// - `line <angle> <yd>`: straight on along the angle (radians on the map);
// - `zigzag <angle> <yd> [<leg yd>]`: legs of 25 yd (or the given) at 45 degrees off the angle, by turns, the first
//   to the left, as many as cover the yards along it;
// - `circle <spawn id> <radius yd> [<laps>]`: counterclockwise around the creature of that spawn on the bot's map
//   (followed as it walks), one lap or the given;
// - `places <x> <y> [<x> <y> ..]`: through the places in their order (ground heights from the map).
// Each order points the lead (12 yd, RedirectRules::LEAD_YD) along the course ahead of the bot's place on it, on the
// ground there, with the retreat's walk (Awareness::FleeWalk: MovementAction::MoveTo, the last move forgotten, forced
// priority), timed by the PerfMonitor row "AwarenessRedirect::Order". `end stand` (the default) orders the course's
// end once the lead reaches it and is done when that move ends; `end keep` goes on along the last leg's line and is
// done after `for` (20 s without it). `for` ends any course, done, after its seconds; 60 s is the deadline.
// `end halt` (with `for`) stops the bot when its seconds are over, in the middle of its order, and is done after one
// more second in which it should stand. `order straight|curve` launches each order as the steering layer does
// (LaunchMove, Steering.h; AV9b): one straight spline, or the turn from the bot's heading as a spline of points.
// The command posts on the world thread with the constraints passive and redirect; the bot's map thread takes the run
// at its next AI update and follows it at every update until it ends; meanwhile the run is all the bot's AI does. It
// ends with constraint redirect turned off too.
// The rows, type Mark (row only; RedirectRules.h defines the readings; tenths are yards x 10), written at the end:
// - redirect_start (at the take): id = the asked interval in ms, amount = the bot's run speed in yd/s x 10;
// - redirect_orders: id = the orders the engine took, amount = the calls refused (tried again at the next update);
// - redirect_interval: id = the mean ms between two orders taken, amount = the longest;
// - redirect_turns: id = the orders that turned (2 degrees or more off the bot's travel), amount = those whose turn
//   was seen before the next order;
// - redirect_latency: id = the mean ms from a turning order to the first update whose step lies nearer the new
//   direction than the old (the old line left), amount = the longest; 0 and 0 with no turn seen;
// - redirect_offline: id = the mean yards off the course (weighted by time) x 10, amount = the most x 10;
// - redirect_stops: id = the runs of updates in which the bot moved less than 0.01 yd while an order not the
//   course's last was under way, amount = their ms;
// - redirect_packets: id = the bot's SMSG_MONSTER_MOVE packets (its own session's copy), amount = those that stop it;
// - redirect_bend: id = the largest turn from one update's step to the next in degrees, amount = the most yards x 10 a
//   step was longer than the bot runs in its update;
// - redirect_curves (`order curve`, when any did): id = the orders that went out as a curve, amount = the orders;
// - redirect_jump (only when the bot jumped): id = the steps too long by a yard or more, amount = as redirect_bend's;
// - redirect_halt (`end halt`), or redirect_slide when the bot went on for more than half a yard: id = ms since the
//   stop, amount = the farthest it was from there x 10;
// - redirect_done: id = ms since the take, amount = the yards walked x 10; or
// - redirect_fail: id = 1 the bot died, 2 left the world or the map, 3 the deadline, 4 no creature (circle),
//   5 constraint redirect turned off; amount = ms since the take.
// Each has an "[AW] <bot> redirect ..." line (Playerbots.log).
namespace AwarenessRedirect
{
bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// On the bot's map thread, at every AI update with the order bit: the run taken and followed; true while it goes on,
// with the order bit set again. One atomic load while no run exists
bool Update(PlayerbotAI* botAI, Player* bot);
// A packet the bot's session sent, while the bot has constraint redirect: its own SMSG_MONSTER_MOVE counted
void CountPacket(Player* bot, WorldPacket const& packet);
}  // namespace AwarenessRedirect

#endif
