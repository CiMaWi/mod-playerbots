/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONASK_H
#define _PLAYERBOT_DUNGEONASK_H

#include <string>
#include <vector>

#include "Define.h"
#include "DungeonCatalogRules.h"
#include "SeatFit.h"

class ChatHandler;
class Player;

// A bot's own request for a dungeon party (dungeons WD5e-ii, plan section 3.4): the one entry that turns a reason into
// an assembly request. The order holds the party the dungeon needs around the bot's own role (DungeonWish::Needs),
// every step from friends to city, the meeting place of WD.26 (DungeonCatalog::MeetingOf) and the family's deadline.
// The quest reason's goal (GoalKind::Dungeon, PlannerService's start) calls Request; strength's gear remedy (SG11)
// checks DungeonWish::Eligible and calls it with REASON_GEAR; the console asks at once. The request reaches
// AssemblyMgr::Want only on the world thread (AssemblyMgr::PushWant, Ask), whose decision:dungeon row says want or
// refused.
namespace DungeonAsk
{
constexpr char const* REASON_QUESTS = "quests";  // Goals::DUNGEON_QUESTS_REASON: the goal's dungeon quests
constexpr char const* REASON_GEAR = "gear";      // strength's remedy (SG11)
constexpr char const* REASON_CONSOLE = "console";
constexpr char const* REASON_MEETING = "meeting";  // a guild meeting's party (AskFor)

// What the bot weighed, for its row: the worth (quests and a first visit), its dungeon quests, the minutes
struct Figures
{
    float worth = 0.0f;
    float quests = 0.0f;
    float minutes = 0.0f;
};

// The roles the bot's spec fills, one bit (AssemblyRules::RoleBit): an asker's own slot, a candidate's take
uint8 SpecRoles(Player* bot);
// WS17d: the bot's seat for the fit (SeatFit.h): its class, its main talent tab plus one, whether its spec heals. A map
// thread or the world thread (a Player read)
Planner::QuestGroupRules::Seat SeatOf(Player* bot);
// Groups-guilds WS17f review: the bot's seat as `reader`'s thread may read it: whole on the reader's map (its map
// thread updates the bot, so the talents are its own to read) or with no reader (the world thread); else the class
// alone (fixed at creation), as a seat after a reload: the talents of a player on another map are that map thread's
Planner::QuestGroupRules::Seat SeatSeenBy(Player* bot, Player const* reader);
// Any thread (the travel manager's startup caches): the meeting place of the bot's party for the catalogue entry,
// DungeonCatalog::MeetingOf with the capitals of the bot's faction (a finder row, dungeons WD6c) and the bot's place
DungeonCatalog::Meeting MeetingFor(Player* bot, DungeonCatalog::Entry const& entry);
// The bot's map thread: its request for the catalogue's dungeon, queued for the world thread's next assembly pass.
// Empty when queued, else why not (no such dungeon); assembly's refusals come later, in the row
std::string Request(Player* bot, uint32 dungeon, std::string const& reason, Figures const& figures);
// World thread: a guild meeting's party. The asker's request for the dungeon, offered in guild chat to `only` (the
// other members' guid counters) alone, asked at once, reason meeting. Empty when asked, else why not
std::string AskFor(Player* asker, uint32 dungeon, std::vector<uint32> only);
// World thread: a guild meeting's raid (PvE development WPE32). As AskFor, but once `only` is used up, friends, the
// guild and the asker's surroundings are asked too
std::string AskForRaid(Player* asker, DungeonCatalog::Entry const& raid, std::vector<uint32> only);
// `playerbots dungeon want <bot> <catalogue id>` (world thread): the bot's request at once, reason console
bool HandleWantCommand(ChatHandler* handler, char const* args);
}  // namespace DungeonAsk

#endif
