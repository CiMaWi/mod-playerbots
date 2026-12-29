/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_VISITLIFECYCLE_H
#define _PLAYERBOT_VISITLIFECYCLE_H

#include <cstddef>
#include <cstdint>
#include <optional>

#include "BankMailTypes.h"

// How a mailbox, bank or craft visit ends (bank-mail plan; the craft visit: professions WR7): pure rules, std only,
// so the lifecycle harness (tests/VisitLifecycleSelftest.h) checks the functions the live code calls
// (BankMailState.cpp, MailVisit.cpp, BankVisit.cpp, CraftVisit.cpp, PlayerbotAI.cpp). Invariant: whatever happens,
// a started visit ends within its limit plus one AI update with exactly one row and one counter, so started = done +
// timeout + no spot + unreached + the craft's own ends + interrupted; a bot runs one visit at a time. The limit is one
// deadline from the start; the auction visit renews it at every step the core answered (RenewedLimitMs).
namespace BankMail
{
// The GM visit commands take the nearest mailbox or banker only within this reach (WB.12: getting farther is the
// travel errand's job)
constexpr float VISIT_COMMAND_REACH_YARDS = 60.0f;
constexpr char const* VISIT_TOO_FAR = "too_far";

// The deadline of an errand stop's creature visit, the walk included
constexpr uint32_t ERRAND_VISIT_SECONDS = 120;
inline uint32_t ErrandVisitSeconds() { return ERRAND_VISIT_SECONDS; }

// A visit that is an errand stop's own: it works the trip's tasks, so it ends with the errand
inline bool TripBound(VisitKind kind)
{
    return kind == VisitKind::Vendor || kind == VisitKind::Trainer || kind == VisitKind::HandIn ||
           kind == VisitKind::Stable || kind == VisitKind::GuildMaster;
}

inline char const* VisitEndWord(VisitKind kind, VisitEnd end)
{
    switch (end)
    {
        case VisitEnd::Done:
            return "done";
        case VisitEnd::Timeout:
            return "timeout";
        case VisitEnd::NoSpot:
            return kind == VisitKind::Mail          ? "no_mailbox"
                   : kind == VisitKind::Bank        ? "no_banker"
                   : kind == VisitKind::Auction     ? "no_auctioneer"
                   : kind == VisitKind::GuildBank   ? "no_guild_bank"
                   : kind == VisitKind::Vendor      ? "no_vendor"
                   : kind == VisitKind::Trainer     ? "no_trainer"
                   : kind == VisitKind::HandIn      ? "no_ender"
                   : kind == VisitKind::Stable      ? "no_stable_master"
                   : kind == VisitKind::GuildMaster ? "no_guild_master"
                                                    : "no_spot";
        case VisitEnd::Unreached:
            return "unreached";
        case VisitEnd::NoMaterials:
            return "no_materials";
        case VisitEnd::NoStation:
            return "no_station";
        case VisitEnd::BagsFull:
            return "bags_full";
        case VisitEnd::Cooling:
            return "cooling";
        case VisitEnd::NoTab:
            return "no_tab";
        case VisitEnd::Combat:
            return "combat";
        case VisitEnd::Teleport:
            return "teleport";
        case VisitEnd::Reset:
            return "reset";
        case VisitEnd::Death:
            return "death";
        case VisitEnd::MapChange:
            return "map_change";
        case VisitEnd::Logout:
            return "logout";
        default:
            return "unknown";
    }
}

// The end of a visit whose walk to the object failed (the object is there; pathing's fault, not a missing one)
inline VisitEnd ApproachFailedEnd() { return VisitEnd::Unreached; }

// The visit's walk to its spawn (pathing PA148, PA.40: every approach searches to a region), decided once per visit
// at its first walk: within the walk's local range on loaded tiles, one region search round the spawn
// (StandRules::ForSpot, SpotRegionYards) from where the bot stands, never a point search to the spawn's own place (a
// station or a banker off the bots' floor answers that with no connection, and the walk fell to a trip's detour). A
// region taken: the walk goes to its end. One not reachable from here ends the visit, unreached (as a failed approach,
// ApproachFailedEnd). Not searched (a spawn beyond the local range or on an unloaded tile, a bot carried), a way beyond
// GoTo::ApproachBound (too long: a way far round is the trip's, pathing PA115e) or a bot with no mesh under it (no
// start): the walk to the spawn, whose trip's goal walk searches the same region
enum class SpotAim : uint8_t
{
    Spawn,
    RegionEnd,
    Unreached
};

inline SpotAim SpotAimOf(bool searched, bool taken, bool noStart, bool tooLong = false)
{
    if (!searched || (!taken && (noStart || tooLong)))
        return SpotAim::Spawn;
    return taken ? SpotAim::RegionEnd : SpotAim::Unreached;
}

// The region round the spawn lies this far inside the kind's search reach, so the walk's reach to its end (SpotReach)
// leaves the path's end room and a There on it puts the bot within the search reach of the spawn
constexpr float SPOT_SLACK_YARDS = 3.0f;

inline float SpotRegionYards(float searchYards)
{
    return searchYards > SPOT_SLACK_YARDS ? searchYards - SPOT_SLACK_YARDS : searchYards;
}

// The walk's reach to its region end: within it the bot is within the search reach of the spawn (the end lies
// endToSpawnYards from it)
inline float SpotReach(float searchYards, float endToSpawnYards)
{
    return searchYards > endToSpawnYards ? searchYards - endToSpawnYards : 0.0f;
}

// The approach's answer in an update whose reach test was false (StepVisit's walk to the object): does it end the
// visit (with ApproachFailedEnd)? A failed approach does (NE5). One that answers there does too once neither the bot
// nor the object moves (NR9; NR8: a stand point a floor below the banker, where the bot stood in sight and out of reach
// to the visit's limit): nothing walks it closer. While either moves the visit goes on: the last yards end, or the
// approach picks a new stand point as the object moves
inline bool ApproachEndsVisit(bool failed, bool there, bool botMoving, bool objectMoving)
{
    return failed || (there && !botMoving && !objectMoving);
}

// An end the visit did not reach by itself
inline bool IsInterruption(VisitEnd end) { return end >= VisitEnd::Combat && end < VisitEnd::Count; }

// The bot puts on what the visit brought only when the visit ends in its own AI update out of combat
inline bool EquipsAfter(VisitEnd end)
{
    return end == VisitEnd::Done || end == VisitEnd::Timeout || end == VisitEnd::NoSpot || end == VisitEnd::Unreached ||
           end == VisitEnd::NoMaterials || end == VisitEnd::NoStation || end == VisitEnd::BagsFull ||
           end == VisitEnd::Cooling || end == VisitEnd::NoTab || end == VisitEnd::MapChange;
}

// One visit at a time per bot, across the mailbox, bank and craft visits: why a visit of the kind may not start while
// the running visit is of the kind `running` (none: nullptr)
inline char const* VisitStartRefusal(VisitKind kind, std::optional<VisitKind> running)
{
    if (!running)
        return nullptr;
    if (*running == kind)
        return "a visit runs already";
    return *running == VisitKind::Mail          ? "a mailbox visit runs"
           : *running == VisitKind::Bank        ? "a bank visit runs"
           : *running == VisitKind::Auction     ? "an auction visit runs"
           : *running == VisitKind::GuildBank   ? "a guild bank visit runs"
           : *running == VisitKind::Vendor      ? "a vendor visit runs"
           : *running == VisitKind::Trainer     ? "a trainer visit runs"
           : *running == VisitKind::HandIn      ? "a hand-in visit runs"
           : *running == VisitKind::Stable      ? "a stable visit runs"
           : *running == VisitKind::GuildMaster ? "a guild master visit runs"
                                                : "a craft visit runs";
}

inline bool WithinVisitReach(float distance) { return distance <= VISIT_COMMAND_REACH_YARDS; }

struct VisitWatchIn
{
    bool alive = true;
    bool inCombat = false;
    bool onSpotMap = true;
    uint32_t elapsedMs = 0;
    uint32_t limitMs = 0;
    bool reached = true;  // false: the visit never came into reach of its object (only the auction visit tells)
};

// Every AI update while a visit runs, whatever engine runs, and at each step of the visit: the end it meets now
inline std::optional<VisitEnd> WatchVisit(VisitWatchIn const& in)
{
    if (!in.alive)
        return VisitEnd::Death;
    if (!in.onSpotMap)
        return VisitEnd::MapChange;
    if (in.elapsedMs >= in.limitMs)
        return in.inCombat ? VisitEnd::Combat : in.reached ? VisitEnd::Timeout : VisitEnd::Unreached;
    return std::nullopt;
}

// A fight cuts the cast a craft visit awaits: the bot's engine stops it, or damage and movement do (ED10b)
inline bool CutByFight(VisitKind kind, bool awaiting, bool inCombat)
{
    return kind == VisitKind::Craft && awaiting && inCombat;
}

// The end of an awaited cast that made nothing: a cut cast ends as the fight, so the recipe is not recorded as failed
inline VisitEnd CutOr(bool cut, VisitEnd otherwise) { return cut ? VisitEnd::Combat : otherwise; }

// The moves one step of a bank visit makes at most (NR.15)
constexpr uint32_t BANK_MOVES_PER_STEP = 8;

// What one try for a move did: moved an item; stopped the step (the core refused, the item was not where the plan saw
// it, or the step went to a bank slot); or found nothing left to move
enum class BankMove : uint8_t
{
    Moved,
    Stopped,
    NoneLeft,
};

// One step of a bank visit: up to BANK_MOVES_PER_STEP tries, each planned anew by `move`. False: the visit is done
template <typename Move>
bool RunBankStep(Move&& move)
{
    for (uint32_t made = 0; made < BANK_MOVES_PER_STEP; ++made)
    {
        BankMove const turn = move();
        if (turn != BankMove::Moved)
            return turn != BankMove::NoneLeft;
    }
    return true;
}

// The limit after an answered step (AH.9): one step's time from now, counted from the visit's start, which stays
inline uint32_t RenewedLimitMs(uint32_t elapsedMs, uint32_t stepMs) { return elapsedMs + stepMs; }
}  // namespace BankMail

#endif
