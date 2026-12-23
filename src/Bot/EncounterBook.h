/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENCOUNTERBOOK_H
#define PLAYERBOTS_ENCOUNTERBOOK_H

#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "Define.h"
#include "EncounterBookRules.h"

class ChatHandler;
class Map;

// Which dungeon and raid encounters a person has cleared (living-world pve-development WPE21): one row per encounter
// in playerbots_encounter_clears, loaded with one query at startup. One clear opens the encounter for every bot at
// every size and difficulty.
class EncounterBook
{
public:
    // What bots know at one moment. A holder keeps its copy however often the book changes meanwhile
    struct View
    {
        bool All = false;                   // Playerbots.EncounterKnowledge = all
        std::unordered_set<uint32> Opened;  // DungeonEncounter ids, those of every difficulty

        bool Knows(uint32 encounter) const { return All || Opened.contains(encounter); }
    };

    static EncounterBook& Instance()
    {
        static EncounterBook instance;
        return instance;
    }

    // Startup, world thread, before any bot logs in and after the core's encounter lists
    void Load();
    // World thread, after a config reload
    void LoadConfig();
    // Any thread; never null
    std::shared_ptr<View const> Current() const;

    // The instance's map thread: the core credited these encounters
    void OnCredit(Map* map, std::vector<uint32> const& encounters);

    // .playerbots encounter list | learn <id> | forget <id>
    static bool HandleListCommand(ChatHandler* handler, char const* args);
    static bool HandleLearnCommand(ChatHandler* handler, char const* args);
    static bool HandleForgetCommand(ChatHandler* handler, char const* args);

private:
    EncounterBook() = default;

    // Any thread: opens the encounter in memory, the table and the view; false when it is open already
    bool Learn(uint32 encounter);
    // Under _lock
    void Publish();

    mutable std::mutex _lock;  // the book and the order of its writes
    EncounterBookRules::Book _book;
    EncounterBookRules::Knowledge _knowledge = EncounterBookRules::Knowledge::Cleared;
};

#endif
