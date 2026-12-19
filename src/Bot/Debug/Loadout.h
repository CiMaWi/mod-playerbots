/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUT_H
#define _PLAYERBOT_LOADOUT_H

class ChatHandler;

// Loadouts console command (WLO1b), on the world thread: reads a bot's talent groups without activating one (the
// groups' talents from the talent map, their glyphs from the talent info packet the client gets). Read only.
namespace Loadout
{
// playerbots loadout <verb> <bot> [<level>]
//   show <bot>             one line: `LOADOUT show <bot>: class= level= count= active= g1=<premade> spent= free=
//                          tabs=a/b/c glyphs= g2=<premade> spent= free= tabs=a/b/c glyphs= pvpspec=<n>`; group 1's
//                          free points are the core's field (the active group's), group 2's the level's points
//                          (CalculateTalentsPoints) minus its spent ranks
//   check <bot> [<level>]  the verdict a scenario reads: `LOADOUT check <bot>: ok|error, ...`: count 2, group 1 active
//                          and on the stored spec's tree, group 2 on the paired PvP premade's, spent + free the level's
//                          points per group, group 2 glyphs from level 15; with a level, the bot must be at it
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Loadout

#endif
