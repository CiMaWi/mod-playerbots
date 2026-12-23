/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPPLACE_H
#define _PLAYERBOT_PVPPLACE_H

#include <cstdint>
#include <string_view>
#include <vector>

class ChatHandler;
class PlayerbotAI;

namespace WorldTravel
{
struct SightPoint;
}

// A persistent bot gives its place up because of an enemy player (world PvP WP68, rules in PvpThreatRules.h): it left a
// fight, a threat stays near while its flag is up, or a threat covers its work. Its status ends as `danger`, the record
// of failed attempts keeps every pick out of the ground (FailedAttempts::Kind::Area), and the leaving of awareness
// (LeaveDangerAction) takes the bot away. In a group of bots only the leader judges. Call these on the bot's map thread
namespace WorldPvp
{
// The bot leaves its fight by its enthusiasm now: the place it may give up is here
void NoteLeavesFight(PlayerbotAI* botAI);
// A fight is over (the disengaged edge); `left`: the bot had left it
void NoteFightOver(PlayerbotAI* botAI, bool left);

// The trigger `leaving`: whether the bot has a reason to give its place up. A few compares for an unflagged bot without
// a threat and without a fight it left within PLACE_LEFT_MS; one look per PLACE_LOOK_MS with either; and one per
// PLACE_QUIET_LOOK_MS for a flagged bot without them, for somebody may come for it while it stands
bool PlaceDue(PlayerbotAI* botAI);
// Its action: gives the place up and begins the leaving. False: no reason holds any more, or the bot stays, for nobody
// may attack it and its plan has nothing elsewhere. A `decision leave` row either way
bool GiveUpPlace(PlayerbotAI* botAI);

// The bot has just risen (LeaveDangerAction, after awareness's own judgement of the rise): with a threat near it
// leaves, whatever PLACE_BOUND_MS says, for that bound and the ground given up outlive a death (WP61). A sick bot rests
// instead, and the steering layer keeps its rest out of every reach
void LeaveRise(PlayerbotAI* botAI);

// Whether a bot under way because of a player may let go: with its flag up it is clear as the flag's own rule has it
// (ClearLongEnough), else no threat is in its picture
bool LeavingClear(PlayerbotAI* botAI);

// The grounds the bot gave up, which its planner keeps every pick out of: none for one a person takes along
std::vector<WorldTravel::SightPoint> LeftAreas(PlayerbotAI* botAI);
// The travel graph's nodes within `areas` go into `shut`, sorted and each once. O(nodes near them)
void ShutAreaNodes(std::vector<WorldTravel::SightPoint> const& areas, std::vector<std::uint32_t>& shut);

// `playerbots fight place <bot> [expect=elsewhere]` (console, scenario wp-avoid): the grounds the bot gave up and the
// places of the plan it holds; elsewhere: it holds such a ground and a plan, and nothing of the plan lies within one
bool HandlePlaceCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest);
}  // namespace WorldPvp

#endif
