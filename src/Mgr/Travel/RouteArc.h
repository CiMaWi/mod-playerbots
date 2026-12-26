/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROUTEARC_H
#define PLAYERBOTS_ROUTEARC_H

// `playerbots route arc <map> x,y,z angle speed jump|run` (JM10): the core's one question about one arc
// (Acore::JumpArc::Ask, JumpProbe.h), asked of a map with no unit: the headless bot's body and floor, phase 1, a damage
// limit of 0.15 of the health. `route arc bench <file> [threads=N]` times a list of such questions (lines
// `map x y z angle speed jump|run`) beside the straight-line ground test (Acore::Straight) over the same arcs.
// The angle is in radians. Both run on the world thread and change nothing but the grids they load.

class ChatHandler;

namespace RouteArc
{
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace RouteArc

#endif
