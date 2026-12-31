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
    bool seen = false;  // it came into view; else something about its use changed
};

struct Store
{
    // The hooks' side: chunk tasks write it from several threads. A leaf lock: hold it for the vector only
    std::mutex notesLock;
    std::vector<Note> notes;
    // The bot changed (NoteBotChanged). Set at first: the bot came into the world before its AI. Under the lock too
    bool sortDue = true;

    // The rest belongs to the bot's own update
    WantedRules::List list;
    std::vector<Note> taken;
    std::uint32_t comparedMs = 0;
};

// The hooks: any thread. No judgement here: a bot's quests and skills are its own update's to read
void NoteSeen(PlayerbotAI* botAI, WorldObject const* object);
void NoteUseChanged(PlayerbotAI* botAI, WorldObject const* object);

// Something about the bot changed that can make a visible thing wanted (a quest, a level, a skill, an order): its next
// compare sorts its whole view again. Any thread; wakes nobody
void NoteBotChanged(PlayerbotAI* botAI);

// The bot's own update, while BotWork::Sight is set
void Update(PlayerbotAI* botAI);

// The bot's non-combat engine ran: what asked for a look has it
void Looked(PlayerbotAI* botAI);
}  // namespace WantedThings

void AddWantedScripts();

#endif
