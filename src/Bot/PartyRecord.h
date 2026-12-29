/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PARTYRECORD_H
#define _PLAYERBOT_PARTYRECORD_H

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>

#include "DungeonCompanyRules.h"
#include "GroupPurposeRules.h"

// What GroupPurposeMgr keeps in memory of a party that goes into an instance: one record per purpose, by its asker,
// from its first need until the purpose ends. Nothing here is stored: a restart starts every record empty. Game-free;
// the selftest group-purpose-selftest.cpp compiles it.
namespace PartyRecord
{
using GroupPurposeRules::EndReason;

// Where a party is on its way through the instance. The stored step names all but the last: a held end is memory only
enum class Phase : uint8_t
{
    None,       // no party of an instance, or its members still gather
    Waits,      // at the meeting place
    SetsOut,    // its members go in
    AllInside,  // it waits for its run's start
    Runs,
    Leaves  // its end is held until all are out, whatever its step
};

inline Phase PhaseOf(GroupPurposeRules::Kind kind, GroupPurposeRules::State state, uint8_t step, bool endHeld)
{
    if (endHeld)
        return Phase::Leaves;
    if (!GroupPurposeRules::EntersInstance(kind) || state != GroupPurposeRules::State::Ready)
        return Phase::None;
    switch (step)
    {
        case 0:
            return Phase::Waits;
        case GroupPurposeRules::SET_OUT_STEP:
            return Phase::SetsOut;
        case GroupPurposeRules::ALL_IN_STEP:
            return Phase::AllInside;
        default:
            return Phase::Runs;
    }
}

// The copy of the instance the run goes through
struct RunPlace
{
    uint32_t map = 0;
    uint32_t instance = 0;
};

struct HeldEnd
{
    EndReason reason = EndReason::None;
    uint32_t since = 0;
};

// Groups-3 GC9: what a dungeon's party with a person has besides, from the join or the arrival that makes it one (a
// restart: from the first pass) until the last person leaves
struct Persons
{
    bool inside = false;      // a person stands on the dungeon's map, as of the last pass
    bool byFinder = false;    // the finder took the group to the dungeon, as of the last pass (GC12)
    uint32_t personInAt = 0;  // since when (game seconds), the entry bound's start; 0: none inside
    // A company's members' answers to the dungeon (Judge, the trip's), by guid; empty for a party bots made, whose
    // members agreed when they took its offer
    std::unordered_map<uint32_t, DungeonCompanyRules::Answer> answers;
    // Groups-3 GC13: the run's words. What is kept between two looks, the published facts, where the person came
    // in (Look::userYards), its open ready check
    DungeonCompanyRules::Watch watch;
    DungeonCompanyRules::Facts facts;
    float entryX = 0.0f;
    float entryY = 0.0f;
    float entryZ = 0.0f;
    DungeonCompanyRules::ReadyCheck readyCheck;
    DungeonCompanyRules::Ending ending;  // the last look's (GC18): the pass ends the purpose at End
};

// Clocks are game seconds, 0: not begun
struct Record
{
    // Waits: since when the party waits for its provisions
    uint32_t waitsSince = 0;
    // SetsOut and AllInside: the entry bound's start (DungeonCompanyRules::EntryMoveOf moves it on)
    uint32_t setOutAt = 0;
    // Leaves: the run's end, and since when it is held. The clock above goes on beside it
    std::optional<HeldEnd> heldEnd;

    std::unordered_map<uint32_t, GroupPurposeRules::EntrySeen> entries;  // by member
    uint32_t finderJoins = 0;                                            // in this server run
    bool leaderIn = false;                                               // GroupPurposeMgr::ViewEntry::leaderIn
    std::optional<GroupPurposeRules::StartRefusal> refusal;              // AllInside: the last refused start
    bool refusalTold = false;  // the start is still refused and its person heard of it (GroupPurposeMgr::StartRuns)
    std::optional<Persons> persons;
    // From the run's start, or its saved row's return after a server stop, until the purpose ends; empty for a run that
    // no stop saves (DungeonRunRules::Book::Start refused it)
    std::optional<RunPlace> run;

    void SetOut() { waitsSince = 0; }

    // A member of the all-in party is outside again: the entry bound goes on, a refused start counts anew
    void StepOut()
    {
        if (refusal)
            refusal->since = 0;
    }

    void RunStarted()
    {
        setOutAt = 0;
        refusal.reset();
    }

    // The way in is closed before a run (Book::CloseWayIn)
    void CloseWayIn()
    {
        waitsSince = 0;
        setOutAt = 0;
    }

    // False when an end is held already: the first one is the outcome
    bool Hold(EndReason reason, uint32_t now)
    {
        if (heldEnd)
            return false;
        heldEnd = {reason, now};
        return true;
    }

    // As Hold, but a party with a person goes on after a failed run and may still be done. True: the end is news
    bool HoldRunEnd(EndReason reason, uint32_t now)
    {
        if (Hold(reason, now))
            return true;
        if (reason != EndReason::Done || heldEnd->reason == EndReason::Done || !persons)
            return false;
        heldEnd = {reason, now};
        return true;
    }
};

using Records = std::unordered_map<uint32_t, Record>;

// A clock's start: now where it has not begun
inline uint32_t Begin(uint32_t& clock, uint32_t now)
{
    if (!clock)
        clock = now;
    return clock;
}

template <typename Map>
inline auto Find(Map& records, uint32_t asker) -> decltype(&records.begin()->second)
{
    auto const it = records.find(asker);
    return it == records.end() ? nullptr : &it->second;
}

// Null for a party of bots alone, and for no purpose
template <typename Map>
inline auto PersonsOf(Map& records, GroupPurposeRules::Purpose const* purpose)
    -> decltype(&*records.begin()->second.persons)
{
    auto* const record = purpose ? Find(records, purpose->asker) : nullptr;
    return record && record->persons ? &*record->persons : nullptr;
}

// The purpose has another asker: the whole record goes along and keeps its address
inline void Pass(Records& records, uint32_t from, uint32_t to)
{
    auto node = records.extract(from);
    if (!node)
        return;
    records.erase(to);
    node.key() = to;
    records.insert(std::move(node));
}
}  // namespace PartyRecord

#endif
