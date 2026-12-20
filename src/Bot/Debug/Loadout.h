/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUT_H
#define _PLAYERBOT_LOADOUT_H

class ChatHandler;

// Loadouts console command (WLO1b, WLO2), on the world thread: reads a bot's talent groups without activating one (the
// groups' talents from the talent map, their glyphs from the talent info packet the client gets); stamp, pvpspec and
// reset are test-only fixture verbs.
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
//   rank <bot>             `LOADOUT check <bot>: ok|gap|error, ranks level <l> <held>/<n> <rank1>:<top>..`: each ranked
//                          spell the active group's talents teach held at the highest class trainer rank of the level
//   reset <bot> [<g1> <g2>] the login's check (CheckTalentGroups): `LOADOUT check <bot>: ok|error, reset g1=<step>
//                          g2=<step>` (keep|stamp|era|build|pairing); error when a wanted step differs or a group that
//                          was not reset changed its talents
//   stamp <bot> <1|2> cap <n>  plants that cap in the group's stamp (its build's stamp when it has none)
//   pvpspec <bot> <n>|other    sets the stored pvpSpecNo (other: the class's next premade, a "pvp" one first)
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Loadout

#endif
