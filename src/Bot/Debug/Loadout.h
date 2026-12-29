/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUT_H
#define _PLAYERBOT_LOADOUT_H

class ChatHandler;

// Loadouts console command (WLO1b, WLO2, WLO3, WLO4), on the world thread: reads a bot's talent groups without
// activating one (the groups' talents from the talent map, their glyphs from the talent info packet the client gets);
// stamp, pvpspec and reset are test-only fixture verbs; items, store, restore and delete read and move stored items.
namespace Loadout
{
// playerbots loadout <verb> <bot> [<level>]
//   show <bot>             one line: `LOADOUT show <bot>: class= level= count= active= g1=<premade> spent= free=
//                          tabs=a/b/c glyphs= g2=<premade> spent= free= tabs=a/b/c glyphs= pvpspec=<n>`; group 1's
//                          free points are the core's field (the active group's), group 2's the level's points
//                          (CalculateTalentsPoints) minus its spent ranks
//   check <bot> [<level>]  a scenario's verdict: `LOADOUT check <bot>: ok|gap|error, ..`: count 2, group 1 active
//                          and on the stored spec's tree, group 2 on the paired PvP premade's, spent + free the level's
//                          points per group; no glyph in either group from level 15 is a gap; with a level, the bot
//                          must be at it
//   glyphs <bot>           (economy EC62b) the glyphs its groups lack worked out now, as every 300 s: `LOADOUT glyphs
//                          <bot>: level= active=<0|1> g1=<glyph id per slot> lacks=<slot>:<item>,..|none g2=.. lacks=`
//   rank <bot>             `LOADOUT check <bot>: ok|gap|error, ranks level <l> <held>/<n> <rank1>:<top>..`: each ranked
//                          spell the active group's talents teach held at the highest class trainer rank of the level
//   reset <bot> [<g1> <g2>] the login's check (CheckTalentGroups): `LOADOUT check <bot>: ok|error, reset g1=<step>
//                          g2=<step>` (keep|stamp|era|build|pairing); error when a wanted step differs or a group that
//                          was not reset changed its talents
//   stamp <bot> <1|2> cap <n>  plants that cap in the group's stamp (its build's stamp when it has none)
//   pvpspec <bot> <n>|other    sets the stored pvpSpecNo (other: the class's next premade, a "pvp" one first)
//   swap <bot> pvp|pve     (WLO3) the context swap's body now with that context forced (Loadout rows id 1):
//                          `LOADOUT check <bot>: ok|wait|error, swap <ctx> <step> active=<n> health=<%> mana=<%>`
//   context <bot> [prep]   `LOADOUT check <bot>: ok|error, context map=<arena|bg|world> active= wanted= status=`: ok
//                          when the active group is the place's (prep: and its battleground still before the gates)
//   login <bot>            the login's block (the swap, then reset): `LOADOUT check <bot>: ok|wait|error, login ..`
//   items <bot> [<slot>]   (WLO4) `LOADOUT items <bot>: count= stored=`, then per worn or stored item `LOADOUT items
//                          <bot>: slot= guid= entry= ench=<perm>,<temp> gems=<1>,<2>,<3>,<bonus>,<prismatic> suffix=
//                          dur= where=worn|stored`
//   store <bot> <slot>|all, restore <bot> <slot>|all  (WLO4, test-only, a lab only, as delete) the store's
//                          primitives on set 0: `LOADOUT
//                          check <bot>: ok|error, store|restore done=<n> slots=<list> refused=<slot>:<reason>,..`
//   empty <bot>            (test-only, a lab only) every item stored in the PvP set (set 1) destroyed: the same reply,
//                          ok too when it held none
//   delete <bot>           (WLO4, test-only) an offline random bot's complete delete (BotStores::Delete):
//                          `LOADOUT check <bot>: ok|error, delete guid=<n> stored=<rows>`
bool HandleCommand(ChatHandler* handler, char const* args);
}  // namespace Loadout

#endif
