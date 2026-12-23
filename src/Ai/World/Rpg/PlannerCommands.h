/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERCOMMANDS_H
#define _PLAYERBOT_PLANNERCOMMANDS_H

#include <string>
#include <vector>

class ChatHandler;

// The planner's `playerbots ...` commands and the lines they print
namespace Planner
{
// `playerbots planner goal <bot>`: the bot's group, goal, last ranking and fallback as its map thread published them
bool HandleGoalCommand(ChatHandler* handler, char const* args);
// The lines of `playerbots planner status`
std::vector<std::string> PlannerStatus();

bool HandleStatusCommand(ChatHandler* handler, char const* args);

// The index and crowding lines of `playerbots planner status|indexes`
std::vector<std::string> IndexStatus();
bool HandleIndexesCommand(ChatHandler* handler, char const* args);
bool HandleHubCommand(ChatHandler* handler, char const* args);
bool HandleServiceCommand(ChatHandler* handler, char const* args);
// `playerbots professions stations [<spell focus id>]`: read-only, lines start "STATION", the last "STATIONS:"
bool HandleStationCommand(ChatHandler* handler, std::vector<std::string> const& words);
bool HandleCrowdCommand(ChatHandler* handler, char const* args);
// `playerbots who <zone id>`: the who snapshot's bots of the zone (read only)
bool HandleWhoCommand(ChatHandler* handler, char const* args);
// LC18g: `playerbots bridge sides`, every town's and service NPC's side (PLACESIDE and SERVICE lines)
bool HandleSidesCommand(ChatHandler* handler, char const* args);

// The quest index line of `playerbots planner status|indexes`
std::string QuestIndexStatus();
// The node lines of `playerbots fields status`: the build row, the state, members, spawns without a node, ms, MB
std::vector<std::string> NodeTargetsStatusLines();
// `playerbots fields status`: the node targets' lines (NodeTargetsStatusLines)
bool HandleFieldsStatusCommand(ChatHandler* handler, char const* args);
// `playerbots fields at <bot> | <map> <x> <y> <z>`: the graph nodes within 150 yd with their quest targets by kind;
// for a bot also the nodes of its selected creature with their walked yards (QS23)
bool HandleFieldsAtCommand(ChatHandler* handler, char const* args);
// `playerbots fields dump <map> <zone>`: the rows of the zone's nodes as a TSV in the log folder (WQ13)
bool HandleFieldsDumpCommand(ChatHandler* handler, char const* args);
// `playerbots planner benchfixture`: the quest index's and node targets' inputs gathered again and written to
// <LogsDir>/quest-bench-fixture.bin for the route's cost bench (questing-2 QS21)
bool HandleBenchFixtureCommand(ChatHandler* handler, char const* args);
// `playerbots fields census`: per side the offered quests' needs no node holds on their maps, by kind and
// cause; writes <LogsDir>/fieldcensus.txt (questing WQ14)
bool HandleFieldsCensusCommand(ChatHandler* handler, char const* args);
// `playerbots planner quest <id> | stats | flush`: the quest's entry and statistics, the book's state, a flush now
bool HandleQuestCommand(ChatHandler* handler, char const* args);
// `playerbots planner questuse <quest>`: which item or spell the quest uses on which target (upkeep plan WU20b)
bool HandleQuestUseCommand(ChatHandler* handler, char const* args);
// `playerbots planner capability`: what the quest feed offers by the capability table, by work, side and level (WT36a)
bool HandleCapabilityCommand(ChatHandler* handler, char const* args);
// `playerbots planner classquests [<quest>]`: the class-quest table on the quest index, chains with levels, givers and
// refusals; writes <LogsDir>/classquests.txt without an argument (upkeep WU38)
bool HandleClassQuestsCommand(ChatHandler* handler, char const* args);
// `playerbots planner sources <item>`: the creatures, skins and objects the item comes from (WT32a)
bool HandleSourcesCommand(ChatHandler* handler, char const* args);
// `playerbots planner places poionly [all]`: the objectives only a POI polygon places, for the baked floor (WT32b)
bool HandlePlacesCommand(ChatHandler* handler, char const* args);

// The upkeep index lines of `playerbots planner status|indexes`
std::vector<std::string> UpkeepIndexStatus();
// `playerbots planner needs <bot>`: an online bot's needs, reserve and shortfall (UpkeepNeedRules.h), from a snapshot
// taken on the world thread while no map updates
bool HandleNeedsCommand(ChatHandler* handler, char const* args);
// The pet fixture of the functional tests (WU21b, a test cheat): playerbots planner pet <bot> [has|none|unpet|give
// <entry>]
bool HandlePetCommand(ChatHandler* handler, char const* args);

// `playerbots planner goals selftest | <player name>`: the harness, or the ranked goals of an online player (read
// only; writes a `goal` decision row when the world log is on)
bool HandleGoalsCommand(ChatHandler* handler, char const* args);
}  // namespace Planner

#endif
