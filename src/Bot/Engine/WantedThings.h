/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WANTEDTHINGS_H
#define _PLAYERBOT_WANTEDTHINGS_H

#include <cstdint>
#include <mutex>
#include <vector>

#include "ObjectGuid.h"
#include "WantedRules.h"

class PlayerbotAI;
class WorldObject;

// Logic cost LI27g: the wanted things in a bot's view (WantedRules.h). The core's hooks note what came into view and
// what changed; the bot's own update judges it, compares it with the bot's place and wakes the bot (BotEvents::Sight).
// A wake says when to look, never what to do: the engines decide as before.
namespace WantedThings
{
struct Note
{
    ObjectGuid guid;
    std::uint32_t entry = 0;
    bool object = false;  // a game object
    bool of = false;      // of use to some bot whatever its order: most things in view are not, and are not looked up
    bool seen = false;    // it came into view; else something about its use changed
};

// What the judgements read of the bot and no hook tells, compared while something is judged (some 55 fields,
// more only for a quest log over 25). The log stands for each quest taken, done, given up and handed in
struct Facts
{
    std::uint64_t quests = 0;
    std::uint32_t gameEvents = 0;  // the starts and stops of game events so far
    std::uint32_t level = 0;
    std::uint32_t pvp = 0;   // open to attack, free for all, sanctuary
    bool dailyDone = false;  // ends at the daily reset
    bool operator==(Facts const&) const = default;
};

// A refusal may be for want of room only while no more slots than these are free (a quest's reward items are the most)
constexpr std::uint32_t ROOM_SLOTS = 5;
constexpr std::uint32_t SLOTS_UNREAD = 0xFFFFFFFF;

struct Store
{
    // The hooks' side: chunk tasks write it from several threads. A leaf lock: hold it for the notes only
    std::mutex notesLock;
    WantedRules::Notes<Note> notes;
    // The bot changed (NoteBotChanged), under the lock too. The sort is due at first: the bot came into the world
    // before its AI
    bool sortDue = true;
    bool renewDue = false;
    std::uint8_t newKinds = 0;

    // The rest belongs to the bot's own update
    WantedRules::List list;
    std::vector<Note> taken;
    std::uint32_t comparedMs = 0;
    Facts facts;
    bool factsRead = false;                  // facts are those the things were judged with
    std::uint32_t freeSlots = SLOTS_UNREAD;  // watched only while something was refused with little room
    std::uint32_t giverDueMs = 0;            // when a giver the book of failures refused may be sought again; 0: none
};

// The hooks: any thread. No judgement here: a bot's quests and skills are its own update's to read
void NoteSeen(PlayerbotAI* botAI, WorldObject const* object);
void NoteUseChanged(PlayerbotAI* botAI, WorldObject const* object);

// Something about the bot changed that can make a visible thing wanted and that Facts does not read (a skill, a
// reputation, an order): its next compare judges again what it refused, and takes the kinds in newKinds (bits of
// WantedRules::Kind) as new. Some of them sort the whole view too (WantedRules::SortsView). Any thread; wakes nobody
void NoteBotChanged(PlayerbotAI* botAI, std::uint8_t newKinds = 0);

// The bot's own update, while BotWork::Sight is set
void Update(PlayerbotAI* botAI);

// The bot's non-combat engine ran: what asked for a look has it
void Looked(PlayerbotAI* botAI);

// Whether something the bot's order seeks stood in reach at the last compare. The bot's own update
bool OrderInSight(PlayerbotAI* botAI);
}  // namespace WantedThings

void AddWantedScripts();

#endif
