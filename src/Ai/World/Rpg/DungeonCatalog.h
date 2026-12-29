/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONCATALOG_H
#define _PLAYERBOT_DUNGEONCATALOG_H

#include <cstdint>
#include <memory>
#include <vector>

#include "DungeonCatalogRules.h"

class ChatHandler;
class Player;

// The dungeon catalogue (dungeons WD5b; rules in DungeonCatalogRules.h). Built on the world thread: the table rows,
// the finder's facts and the entrance triggers at startup, the provisions places once the planner's indexes are built.
// Published immutable; any thread reads it.
namespace DungeonCatalog
{
struct Catalogue
{
    std::vector<Entry> entries;  // the party rows, by band, then id
    // The raid rows (WPE30), same order; kept apart so no party path offers, asks or walks them
    std::vector<Entry> raids;
    bool provisionsResolved = false;
    bool gatheringResolved = false;
    bool questsResolved = false;  // dungeons WD27: Entry::quests filled

    Entry const* Find(std::uint32_t id) const
    {
        for (Entry const& entry : entries)
            if (entry.row.id == id)
                return &entry;
        return nullptr;
    }

    Entry const* FindRaid(std::uint32_t id) const
    {
        for (Entry const& raid : raids)
            if (raid.row.id == id)
                return &raid;
        return nullptr;
    }

    // Either's row (WPE34: the way into the instance a purpose names); the finder's ids are one number space
    Entry const* FindAny(std::uint32_t id) const
    {
        Entry const* const party = Find(id);
        return party ? party : FindRaid(id);
    }
};

// World thread, once at startup after the planner's indexes started: one query, then publish
void Load();
// World thread, every world update: resolves the provisions places once the planner's and upkeep indexes are built,
// the gathering places (WD8a) once the travel graph is, and each dungeon's quests (WD27) once the quest index is; each
// publishes again; afterwards three bools
void TryResolve();
// Any thread: the published catalogue (null before Load); a reader keeps its copy alive
std::shared_ptr<Catalogue const> Current();

// World thread, at a raid's ask (WPE30): the raid copy the member is saved to and whether the entrance would take it
// (the raid group the core also asks for is the group's, not the member's); CheckRaider judges them
RaidFacts RaidFactsOf(Player* member, Entry const& raid);

// The bot's own thread (dungeons WD8a, WD.22): the bot is a member of a set-out dungeon party or raid on its way in
// (GroupPurposeMgr::GoesIn) and its entrance's outside point is not deadly for the gathered party at the bot's level;
// awareness then walks it in by the least deadly way instead of refusing the way
bool PartyWalksIn(Player const* bot);

// `playerbots dungeon catalogue [<id>|<wing>]` (read only)
bool HandleCatalogueCommand(ChatHandler* handler, char const* args);
}  // namespace DungeonCatalog

#endif
