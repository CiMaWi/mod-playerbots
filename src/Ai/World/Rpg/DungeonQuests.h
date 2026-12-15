/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONQUESTS_H
#define _PLAYERBOT_DUNGEONQUESTS_H

#include <cstdint>
#include <optional>
#include <vector>

#include "ObjectGuid.h"

class Player;
class PlayerbotAI;

namespace DungeonCatalog
{
struct Entry;
}

// A dungeon party's quests before its set-out (dungeons WD27, WD.33; the rule DungeonWish::TakeList). At Ready, inside
// the provisions wait, each member takes the dungeon's quests it can take from givers within the bound of the meeting
// place (its own thread, NewRpgDoJoinAction::Hold), and the world thread has a member that holds a shareable one share
// it with those that lack it (GroupPurposeMgr::SetOutParties). Each member's list for its purpose is kept here under a
// lock: the bot's thread makes and works it, the world thread asks whether takes are pending (the set-out waits for
// them) and at the set-out writes each member's rows and forgets the party. Nothing is saved: after a restart the
// member makes its list again
namespace DungeonQuests
{
// The giver a member walks to next: its spawn (the quest index's place) and the listed quests it gives
struct Visit
{
    std::uint32_t giver = 0;  // index into the quest index's places
    std::uint32_t entry = 0;
    bool isObject = false;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float yards = 0.0f;  // from the meeting place (2D)
    std::vector<std::uint32_t> quests;
};

// Bot thread: the member's next visit for the asker's purpose. Its list is made once per purpose: the game's take
// check on the dungeon's quests (entry null: none, an empty list), DungeonWish::TakeList within
// Playerbots.Assembly.DungeonQuestBoundYards of the meeting place; a quest the bot meanwhile holds (a share) leaves it.
// None when nothing is left
std::optional<Visit> Next(Player* bot, PlayerbotAI* botAI, std::uint32_t asker, DungeonCatalog::Entry const* entry,
                          std::uint32_t mapId, float x, float y);
// Bot thread: the quest leaves the member's list, taken or not (reason: taken, else why not); a `decision:take` row
void Done(Player* bot, std::uint32_t asker, std::uint32_t quest, char const* reason, float yards);
// Bot thread: every listed quest of the giver leaves the member's list (reason: the giver not found or not reached)
void DropGiver(Player* bot, std::uint32_t asker, std::uint32_t giver, char const* reason, float yards);

// World thread: the members whose list for the asker's purpose is not made yet or not worked through
std::uint32_t Pending(std::vector<Player*> const& members, std::uint32_t asker);
// World thread: a member that holds a shareable quest of the dungeon shares it, once per purpose and quest, when a
// member on its map lacks it and the game would offer it (QuestShare::GiveShare and its rows); counts what each took
void Share(std::vector<Player*> const& members, std::uint32_t asker, DungeonCatalog::Entry const& entry);
// World thread, at the set-out: per member the rows `DungeonRun quests` (index taken, value got by a share) and
// `DungeonRun quests_held` (index the dungeon's quests it holds, value the takes left undone), then forgets the party
void NoteSetOut(std::vector<Player*> const& members, std::uint32_t asker, DungeonCatalog::Entry const& entry);
// World thread: the purpose ended
void Forget(std::uint32_t asker);

// Dungeons WD28 (WD.33): an ender inside the dungeon of a quest the bot holds complete
struct InsideEnder
{
    std::uint32_t quest = 0;
    ObjectGuid ender;
    bool alive = false;  // a living creature, a spawned object
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Bot thread, inside a dungeon: per quest in the log that is complete, every ender spawn the quest index places on
// the bot's map and its side may use (EnderUsable), found on the map by its spawn id; none outside a dungeon or before
// the index is built. The quest log and a lookup per ender place: called once per point of a run, never per tick
std::vector<InsideEnder> EndersInside(Player* bot);
}  // namespace DungeonQuests

#endif
