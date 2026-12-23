/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPCOVERRULES_H
#define _PLAYERBOT_PVPCOVERRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

// Work in the reach of a player the bot keeps away from (world PvP WP67b), without the game: whether a threat covers a
// creature, a node or an object, what a pick does with the covered ones, and since when it found nothing else.
// PvpCover.cpp is the glue; tests/pvp-cover-selftest.cpp checks the code the server runs
namespace WorldPvp
{
// A new pick lies this much outside the reach [E], one the bot goes to already is kept up to the reach: a threat that
// stands at an edge does not turn the bot round
constexpr float COVER_PICK_YARDS = 5.0f;
// A bot lets a covered target go at most this often [E]. Between two of them its walk waits outside the reach, so a
// threat that walks about does not send it to and fro
constexpr uint32_t COVER_LET_GO_MS = 10 * 1000;
// The time with nothing but covered work goes on over a gap this long [E]: the looks of a pick are seconds apart
constexpr uint32_t COVER_LAPSE_MS = 10 * 1000;
constexpr uint32_t COVER_ROW_MS = 60 * 1000;  // one row in this time for a pick that left covered ones out
constexpr std::size_t COVER_THREATS_MAX = 8;

struct CoverPoint
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// The threats near the bot at this moment, for every candidate of a pick
struct Cover
{
    std::array<CoverPoint, COVER_THREATS_MAX> each{};
    std::size_t count = 0;
    float reachYards = 0.0f;  // the radius the bot's walk keeps out of
    float bandYards = 0.0f;   // a threat this much higher or lower covers nothing
};

// `kept`: the bot goes there already
inline bool Covers(Cover const& cover, CoverPoint const& at, bool kept = false)
{
    float const reach = cover.reachYards + (kept ? 0.0f : COVER_PICK_YARDS);
    return std::any_of(cover.each.begin(), cover.each.begin() + cover.count,
                       [&](CoverPoint const& threat) {
                           return std::fabs(threat.z - at.z) <= cover.bandYards &&
                                  std::hypot(threat.x - at.x, threat.y - at.y) < reach;
                       });
}

// What a pick does with the covered ones among its candidates
enum class CoverAct : uint8_t
{
    All,   // it takes them as any other
    Open,  // it leaves them out: there is another
    Wait   // it takes nothing: there is no other
};

// `open`, `covered`: what the pick found. `passes`: the bot waited long enough and goes past the threats now
// (SteeringRules::ThreatStop); also then one that no threat covers comes first
constexpr CoverAct ActUnderCover(bool open, bool covered, bool passes)
{
    if (!covered)
        return CoverAct::All;
    if (open)
        return CoverAct::Open;
    return passes ? CoverAct::All : CoverAct::Wait;
}

// Whose pick it is. Each counts its own time: a grind's creature is not what a quest came for
enum class CoverWork : uint8_t
{
    Quest,
    Grind,
    Gather,
    Fish,
    Place,  // the walk's own end: a service, a quest's place
    Count
};

constexpr std::array<char const*, static_cast<std::size_t>(CoverWork::Count)> COVER_WORK_WORDS = {
    "quest", "grind", "gather", "fish", "place"};
constexpr char const* Word(CoverWork work) { return COVER_WORK_WORDS[static_cast<std::size_t>(work)]; }

struct CoverMemo
{
    struct Clock
    {
        uint32_t sinceMs = 0;  // 0: it does not run
        uint32_t lastMs = 0;
    };
    std::array<Clock, static_cast<std::size_t>(CoverWork::Count)> clocks{};
    uint32_t letGoMs = 0;  // the last target let go; 0: none
    uint32_t rowMs = 0;    // the last row of a pick that left covered ones out; 0: none
};

constexpr uint32_t CoverStamp(uint32_t nowMs) { return nowMs ? nowMs : 1; }

inline bool Runs(CoverMemo::Clock const& clock, uint32_t nowMs)
{
    return clock.sinceMs && nowMs - clock.lastMs < COVER_LAPSE_MS;
}

// Everything this work found is covered now. True once: it began
inline bool NoteCovered(CoverMemo& memo, CoverWork work, uint32_t nowMs)
{
    CoverMemo::Clock& clock = memo.clocks[static_cast<std::size_t>(work)];
    bool const began = !Runs(clock, nowMs);
    if (began)
        clock.sinceMs = CoverStamp(nowMs);
    clock.lastMs = nowMs;
    return began;
}

// This work found one that no threat covers
inline void NoteOpen(CoverMemo& memo, CoverWork work) { memo.clocks[static_cast<std::size_t>(work)] = {}; }

// How long threats have covered what a pick came for, without a break; 0: they do not
inline uint32_t CoveredForMs(CoverMemo const& memo, CoverWork work, uint32_t nowMs)
{
    CoverMemo::Clock const& clock = memo.clocks[static_cast<std::size_t>(work)];
    return Runs(clock, nowMs) ? nowMs - clock.sinceMs : 0;
}

// ... the longest over its works. Without `place` the walk's own end is left out: any walk runs that clock, also one
// to a corpse's loot or one that wanders
inline uint32_t CoveredForMs(CoverMemo const& memo, uint32_t nowMs, bool place = true)
{
    uint32_t longest = 0;
    for (std::size_t i = 0; i < memo.clocks.size(); ++i)
        if (place || static_cast<CoverWork>(i) != CoverWork::Place)
            longest = std::max(longest, CoveredForMs(memo, static_cast<CoverWork>(i), nowMs));
    return longest;
}

// Whether the bot lets a target go that a threat covers now, on its way there
inline bool LetsGo(CoverMemo& memo, bool passes, uint32_t nowMs)
{
    if (passes || (memo.letGoMs && nowMs - memo.letGoMs < COVER_LET_GO_MS))
        return false;
    memo.letGoMs = CoverStamp(nowMs);
    return true;
}

inline bool CoverRowDue(CoverMemo& memo, uint32_t nowMs)
{
    if (memo.rowMs && nowMs - memo.rowMs < COVER_ROW_MS)
        return false;
    memo.rowMs = CoverStamp(nowMs);
    return true;
}
}  // namespace WorldPvp

#endif
