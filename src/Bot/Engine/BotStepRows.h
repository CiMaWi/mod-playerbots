/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTSTEPROWS_H
#define _PLAYERBOT_BOTSTEPROWS_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "BotEvents.h"

// Logic cost LG3: the rows that say what a bot's check (a step of the scheduler) did, and what plumbing the engine
// paid for it. Counters only: nothing here changes what a bot decides (LG.6). Pure rules, no bots and no server, so
// tests/bot-events-selftest.cpp drives them; the rows themselves (PerformanceData) are kept in PlayerbotAI.cpp.
//
// A check's row is `Scheduler step: <cause> <status> <outcome>`, one call a check, its time the engine's step inside
// the check (LI19):
//  - cause: BotEvents::CauseName (event, timer, step, regular, wait);
//  - status: the bot's rpg status word as the check began (StatusWord), `combat` for a bot in combat, `dead` for a
//    dead one (a dead or combat bot is that, whatever its rpg status says);
//  - outcome: the first that holds of `cast` (a spell was started), `moved` (a move was ordered), `changed` (the rpg
//    status, the bot's target or the quest order's state differs after the check than before), else `none`.
namespace BotStepRows
{
enum class Outcome : std::uint8_t
{
    None,
    Changed,
    Moved,
    Cast
};

constexpr std::uint32_t CAUSES = 5;
constexpr std::uint32_t RPG_STATUSES = 14;               // NewRpgStatus 0..13 (PlayerbotAIConfig.h)
constexpr std::uint32_t STATUS_COMBAT = RPG_STATUSES;    // in combat
constexpr std::uint32_t STATUS_DEAD = RPG_STATUSES + 1;  // dead
constexpr std::uint32_t STATUS_OTHER = RPG_STATUSES + 2;
constexpr std::uint32_t STATUSES = RPG_STATUSES + 3;
constexpr std::uint32_t OUTCOMES = 4;
constexpr std::uint32_t ROWS = CAUSES * STATUSES * OUTCOMES;

// The standing poll's part: where the quest order's executor ended the check (NewRpgQuestExec's DoOrder)
enum Part : std::uint8_t
{
    PartOther,  // the check did not run the order (an errands step, a status that waits)
    PartDanger,
    PartArrival,
    PartEnd,
    PartEngage,
    PartAside,
    PartWalk,
    PartSit,
    PartCount
};

// The first outcome of cast, moved, changed that holds
constexpr Outcome StepOutcome(bool moved, bool cast, bool changed)
{
    return cast ? Outcome::Cast : moved ? Outcome::Moved : changed ? Outcome::Changed : Outcome::None;
}

// The status index of a check: a bot in combat or dead is that; an rpg status outside 0..13 is `other`
constexpr std::uint32_t StatusIndex(int rpgStatus, bool inCombat, bool alive)
{
    if (!alive)
        return STATUS_DEAD;
    if (inCombat)
        return STATUS_COMBAT;
    return rpgStatus >= 0 && rpgStatus < static_cast<int>(RPG_STATUSES) ? static_cast<std::uint32_t>(rpgStatus)
                                                                        : STATUS_OTHER;
}

// The row's place: cause by status by outcome. Cause values beyond the five fall to the last
constexpr std::uint32_t CauseIndex(BotEvents::Cause cause)
{
    return static_cast<std::uint32_t>(cause) < CAUSES ? static_cast<std::uint32_t>(cause) : CAUSES - 1;
}

constexpr std::uint32_t StepIndex(BotEvents::Cause cause, std::uint32_t status, Outcome outcome)
{
    return (CauseIndex(cause) * STATUSES + (status < STATUSES ? status : STATUS_OTHER)) * OUTCOMES +
           static_cast<std::uint32_t>(outcome);
}

// The words, by NewRpgStatus value (WorldLog::RPG_STATUS_WORDS, WorldLogStatus.h; the same words, a test checks the
// count and PlayerbotAI.cpp asserts the enum)
inline char const* StatusWord(std::uint32_t status)
{
    static char const* const words[STATUSES] = {"idle",     "go grind",      "go camp", "wander random", "wander npc",
                                                "do quest", "travel flight", "rest",    "outdoor pvp",   "do gather",
                                                "travel",   "errands",       "do fish", "do join",       "combat",
                                                "dead",     "other"};
    return words[status < STATUSES ? status : STATUS_OTHER];
}

inline char const* OutcomeWord(Outcome outcome)
{
    switch (outcome)
    {
        case Outcome::Cast:
            return "cast";
        case Outcome::Moved:
            return "moved";
        case Outcome::Changed:
            return "changed";
        default:
            return "none";
    }
}

// The name of row `index` (StepIndex's inverse): `Scheduler step: step do quest none`
inline std::string StepName(std::uint32_t index)
{
    std::uint32_t const outcome = index % OUTCOMES;
    std::uint32_t const status = (index / OUTCOMES) % STATUSES;
    std::uint32_t const cause = index / (OUTCOMES * STATUSES);
    std::string name = "Scheduler step: ";
    name += BotEvents::CauseName(static_cast<BotEvents::Cause>(cause));
    name += ' ';
    name += StatusWord(status);
    name += ' ';
    name += OutcomeWord(static_cast<Outcome>(outcome));
    return name;
}

inline char const* PartWord(std::uint32_t part)
{
    static char const* const words[PartCount] = {"other", "danger", "arrival", "end", "engage", "aside", "walk", "sit"};
    return words[part < PartCount ? part : PartOther];
}

// LG16: the name of a standing poll's `other` row: the action the engine executed in the check ("none" for none)
inline std::string PollOtherName(char const* action)
{
    std::string name = "Standing poll other: ";
    name += (action && *action) ? action : "none";
    return name;
}

// LG16: the name of an empty event check's row for one woken-by kind: `Scheduler empty event: kill do quest`
inline std::string EmptyEventName(std::uint32_t bit, std::uint32_t status)
{
    std::string name = "Scheduler empty event: ";
    name += bit ? BotEvents::Name(bit) : "none";
    name += ' ';
    name += StatusWord(status);
    return name;
}

// LG16: the kinds an empty event check counts: one per bit of `wokenBy` (every kind it was woken by, so the counts
// add to more than the checks), the kind 0 (`none`: a kill hold's check) when no bit is set
inline std::vector<std::uint32_t> EmptyEventKinds(std::uint32_t wokenBy)
{
    std::vector<std::uint32_t> kinds;
    for (std::uint32_t bit = 1; bit < BotEvents::KindEnd; bit <<= 1)
        if (wokenBy & bit)
            kinds.push_back(bit);
    if (kinds.empty())
        kinds.push_back(0);
    return kinds;
}

// The tallies of the bot's thread: a check, and the engine's step inside it, run on one map thread, so plain per-thread
// counters are exact and cost one add. Read as deltas (a nested step does not lose the outer count).
struct Tally
{
    std::uint32_t valueReads = 0;   // AiObjectContext::GetUntypedValue and reads by handle (SlotOf)
    std::uint32_t pushes = 0;       // MultiplyAndPush elements pushed
    std::uint32_t triggers = 0;     // triggers that reached Check()
    std::uint32_t casts = 0;        // spells started (PlayerbotAI::CastSpell)
    std::uint32_t moves = 0;        // moves ordered (LastMovement::Set)
    std::uint8_t part = PartOther;  // the quest order's part the executor last entered
    // LG16: the first action the engine executed (its Execute returned true) in the check; empty for none. A copy of
    // the name (getName builds a string), taken only with the PerfMonitor on
    std::string action;
    // LG15: of the value reads, those by handle the context's slot answered
    std::uint32_t valueHandleHits = 0;
    // LI19: nanoseconds in Engine::DoNextAction, counted only with the PerfMonitor on
    std::uint64_t engineNs = 0;
    // LI27a: what the check did, for the `Clock find:` row (ClockFinds.h); reset as the check begins, with the
    // PerfMonitor on. The action is the first executed one that is no no-op, unlike `action`
    bool command = false;
    bool reply = false;
    bool planned = false;
    std::string packet;
    std::string findAction;
    // LI27h: the action only waited (its Execute says true to keep the turn): no find. Read after each action
    bool onlyWaited = false;
    // LI27j: the check's first world log rows about a bot (NoteLogged); empty for none. Kept with the PerfMonitor on
    std::string logged;
};

inline thread_local Tally tally;

// The check's first rows say what it did; a later one adds to them only while they are few
inline void NoteLogged(std::string_view word, std::string_view detail)
{
    constexpr std::size_t MOST = 60;
    if (tally.logged.size() > MOST)
        return;
    (tally.logged += tally.logged.empty() ? "" : "+") += word;
    if (!detail.empty())
        (tally.logged += ':') += detail;
}
}  // namespace BotStepRows

#endif
