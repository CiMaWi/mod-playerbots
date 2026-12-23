/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTACTRULES_H
#define _PLAYERBOT_QUESTACTRULES_H

#include <algorithm>
#include <cstdint>
#include <vector>

// Questing-coverage: an objective or a quest's event that a script credits for an act of its own: a fight ended before
// the death, another creature's death, a walk into a place or up to a creature, an emote, a click, or a talk that only
// starts the fight. The world thread gathers the acts from the smart scripts (PlannerQuestActs.cpp) and the rows
// written by hand (QuestHandActs.h). No game header: tests/quest-act-selftest.cpp checks it
namespace Planner
{
enum class ActHow : std::uint8_t
{
    None,
    Fight,    // the entries are fought until the script credits
    Trigger,  // a walk into an area trigger
    Near,     // a walk up to the creature, and a stay there
    Emote,    // the emote at the creature
    Talk,     // the creature's talk (TalkCredit), which turns the foes on the bot or brings them out
    Click,    // a click on an object, and its talk's option where it has one
    Beat,     // the giver, whom taking the quest turns on the bot, is beaten; the credit comes at the end of a scene
    Count
};

// What an objective keeps of its act
struct QuestAct
{
    ActHow how{ActHow::None};
    std::vector<std::uint32_t> entries{};  // Fight: creatures; Click: objects
    std::vector<std::uint32_t> foes{};     // creatures the act brings out or turns hostile, fought when they are there
    std::uint32_t emote{0};                // Emote: the text emote
    float yards{0.0f};                     // Near: how near the script asks
    std::uint32_t holdMs{0};               // how long the credit may take after the act; 0: at once
};

struct ActPlace
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float radius{0.0f};
    std::uint32_t trigger{0};
};

// An act as gathered. Its talk is not here (QuestActFact in QuestIndex.h), so this header needs no other one
struct ActRow
{
    std::uint32_t questId{0};
    std::uint32_t goal{0};  // the kill objective's creature; 0: the quest's event
    QuestAct act{};
    std::uint32_t creature{0};       // Near, Emote, Talk: at whom
    std::int32_t needs{-2};          // the slot of the item that comes first (QuestObjective::needs); -2: none
    std::vector<ActPlace> places{};  // Trigger: its places; else where what no spawn holds is found
    bool byHand{false};              // wins over what the gather found otherwise
};

namespace QuestActs
{
constexpr std::uint32_t CREDIT_MS = 2000;     // the script answers the act at once
constexpr std::uint32_t FOES_MS = 25 * 1000;  // the foes speak first, or walk up
constexpr std::size_t ENTRIES = 8;

// An emote that a script is not ready for goes unheard: it is made again
constexpr std::uint8_t EMOTE_TRIES = 5;

inline std::uint32_t HoldMs(QuestAct const& act)
{
    return std::max(act.holdMs, act.foes.empty() ? CREDIT_MS : FOES_MS);
}

inline void AddEntry(std::vector<std::uint32_t>& entries, std::uint32_t entry)
{
    if (entries.size() < ENTRIES && std::find(entries.begin(), entries.end(), entry) == entries.end())
        entries.push_back(entry);
}

// Adds a gathered act: several of one kind for one goal are one act with more entries or places
inline void Add(std::vector<ActRow>& rows, ActRow const& row)
{
    for (ActRow& held : rows)
        if (held.questId == row.questId && held.goal == row.goal && held.act.how == row.act.how && !held.byHand &&
            !row.byHand)
        {
            for (std::uint32_t const entry : row.act.entries)
                AddEntry(held.act.entries, entry);
            for (ActPlace const& place : row.places)
                if (std::none_of(held.places.begin(), held.places.end(),
                                 [&place](ActPlace const& other) { return other.trigger == place.trigger; }))
                    held.places.push_back(place);
            return;
        }
    rows.push_back(row);
}
}  // namespace QuestActs
}  // namespace Planner

#endif
