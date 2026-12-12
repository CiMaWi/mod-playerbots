/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STALLNET_H
#define PLAYERBOTS_STALLNET_H

#include <cstdint>
#include <utility>

// Questing-4 QU35 (3.6 rule 3): the stall net. A goal of a kind without a hard end of its own that made no progress
// for STALL_MINUTES while its executor ran asks once for a plan, and its order ends as failed. The window counts only
// while the run is watched and starts anew when it resumes; the bot's progress is read only at a window's start and
// end, so a tick costs one comparison of two times
namespace Planner
{
constexpr std::uint32_t STALL_MINUTES = 10;  // a tuning value (QU.20)
constexpr std::uint32_t STALL_MS = STALL_MINUTES * 60 * 1000;

// What the bot's progress changes: its quest log and level (GoalApply::LogSignature), its level and XP (XpNow), its
// copper and bag items (GainNow; 0 where its kind's gain does not count)
struct ProgressMark
{
    std::uint64_t log{0};
    std::uint64_t xp{0};
    std::uint64_t gain{0};
};

// Progress between two marks (GoalApply::EndRun and the stall net): the log or level changed, the XP grew for a kind
// judged by it, the gain grew for a kind judged by it
constexpr bool MarkProgressed(ProgressMark const& from, ProgressMark const& to, bool xpCounts, bool gainCounts)
{
    return to.log != from.log || (xpCounts && to.xp > from.xp) || (gainCounts && to.gain > from.gain);
}

struct StallNet
{
    std::uint32_t sinceMs{0};  // the window's start (getMSTime)
    ProgressMark mark;         // the bot's progress then
    bool watched{false};       // a window runs
    bool held{false};          // the last tick was held (StallHeld): the time to this tick does not count
    std::uint32_t lastMs{0};   // the last tick (getMSTime)
};

enum class StallStep : std::uint8_t
{
    None,   // nothing this tick
    Begin,  // a window begins: the caller marks the bot's progress (StallNet::mark)
    Judge   // the window is full and the bot out of combat: the caller judges it (JudgeStall)
};

// One tick: a window begins when a watched run starts or resumes, and none runs while nothing is watched (an
// interlude, a trip, a fallback, death); a held tick inside the run pauses it; a full window is judged out of combat
// and unheld only. Wrap-safe (getMSTime)
inline StallStep StepStall(StallNet& net, bool watched, bool held, bool inCombat, std::uint32_t nowMs)
{
    if (!watched)
    {
        net.watched = false;
        return StallStep::None;
    }
    bool const wasHeld = std::exchange(net.held, held);
    std::uint32_t const lastMs = std::exchange(net.lastMs, nowMs);
    if (!net.watched)
    {
        net.watched = true;
        net.sinceMs = nowMs;
        return StallStep::Begin;
    }
    // A watched run held (a flight, a trip, a respawn wait: StallHeld) pauses the window: the time since a held tick
    // moves its start on, so neither the time before nor after it is lost
    if (wasHeld)
        net.sinceMs += nowMs - lastMs;
    return !held && !inCombat && nowMs - net.sinceMs >= STALL_MS ? StallStep::Judge : StallStep::None;
}

// A full window judged with the bot's mark now: it restarts from nowMs either way, so the next ask needs another full
// window. True: no progress, the bot asks (ASK_STALL)
inline bool JudgeStall(StallNet& net, ProgressMark const& now, bool xpCounts, bool gainCounts, std::uint32_t nowMs)
{
    bool const progressed = MarkProgressed(net.mark, now, xpCounts, gainCounts);
    net.mark = now;
    net.sinceMs = nowMs;
    return !progressed;
}

// Progress the marks do not show (an order's arrival): the next watched tick begins a window anew
inline void RestartStall(StallNet& net) { net.watched = false; }
}  // namespace Planner

#endif
