/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_AWARENESSWALK_H
#define PLAYERBOTS_AWARENESSWALK_H

#include <string_view>

class ChatHandler;
class Player;
class PlayerbotAI;

// `playerbots aw walk <bot> away <yd> [<angle>] | to <x> <y> <z>` (tests only, awareness AW16, the bare flight of
// `aw-retreat`):
// the bot walks away from its fight with creatures and the walk records what the engine does with its chasers. The
// command posts on the world thread, together with the test constraint `passive` (the bot does not fight back or
// chase afterwards); the bot's map thread takes the walk at its next AI update, in combat too, and follows it at every
// update until it ends; meanwhile the walk is all the bot's AI does. At its take the bot stops its attack and its
// casts, its pets and guardians with pet controls are called back and held passive (the retreat's hold, AW17), and the
// bot walks with Awareness::FleeWalk (MovementAction::MoveTo, the walk the retreat uses, AW.47):
// `away` to the point the yards away from the middle of its chasers (the creatures in PvE combat with
// it), or the yards towards the angle (radians on the map: a test's line known to be open), `to` to the point (on the
// bot's map); the point is not shortened, MoveTo's path goes around. A refused MoveTo (rooted, stunned) is tried again
// at the next update.
// The rows, type Mark (row only; amounts in tenths are yards x 10, the clock is the take):
// - walk_start: id = the chasers, amount = the yards to the walk's point x 10;
// - walk_gap (AS2): at the take; id = the nearest chaser's entry, amount = its 2D centre distance x 10 (-10: none);
// - walk_blow (AS2): an update in which the bot's health fell (a blow; a damage over time counts too); id = ms since
//   the take, amount = the nearest chasing creature's 2D centre distance x 10;
// - walk_daze (AS2): each time the bot becomes dazed (1604); id = the count so far, amount = ms since the take;
// - walk_evade: a chaser evades; id = ms since the take, amount = its yards from its home (2D) x 10;
// - walk_leash: beside it; id = its entry, amount = the seconds from its last leash extension (the engine's last
//   direct blow on it) to the evade;
// - walk_died / walk_gone: a chaser died / is no longer on the map; id = its entry, amount = ms since the take;
// - walk_join: a creature entered the bot's fight during the walk (it becomes a chaser); id = its entry, amount = ms;
// - walk_aura: the first time a spell slows, roots or stuns the bot; id = the spell (0: a root or stun without an
//   aura, `scnfix root`), amount = the kind, 1 daze (1604), 2 slow, 3 root, 4 stun;
// - walk_arrived: within 2 yd of the point; id = ms since the take, amount = the yards walked (2D) x 10;
// - walk_speed (AS2): before walk_end; id = the bot's speed in yd/s x 10, amount = the chasers' x 10, each the yards
//   over the ms of the updates it was moving through from start to end (a chaser: while it chased);
// - walk_end: id = the end, 1 reset (every chaser evaded, died or is gone), 2 the bot died, 3 the deadline (60 s from
//   the take), 4 the bot left the map, 5 no fight at the take (no chaser); amount = the health the bot lost during
//   the walk (its start's health less its lowest), in thousandths of its maximum.
// Each row has an "[AW] <bot> walk ..." line with the numbers (Playerbots.log).
namespace AwarenessWalk
{
bool HandleCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
// On the bot's map thread, at every AI update with the order bit: the walk taken and followed; true while it goes on.
// One atomic load while no walk exists
bool Update(PlayerbotAI* botAI, Player* bot);
}  // namespace AwarenessWalk

#endif
