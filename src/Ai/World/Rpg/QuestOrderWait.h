/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTORDERWAIT_H
#define _PLAYERBOT_QUESTORDERWAIT_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "QuestExecRules.h"
#include "QuestFieldExec.h"
#include "QuestOrderTypes.h"

// Logic cost LG22 (LG.11): when a waiting quest order (its check ended in the sit or the wait aside) can decide next,
// so that check names its next one instead of the standing poll. Only the clocks such a check reads outside the look:
// what only the look reads (the group spot's marks, the sight and camp asks) is due with the look, and what comes from
// outside (a kill, a plan, a danger, a moved spot) ends the wait as an event (BotEvents::ORDER_WAIT_ENDS)
namespace Planner
{
namespace QuestFieldExec
{
enum class WaitClock : std::uint8_t
{
    Look,    // the next look (LookDue)
    Relook,  // a flight's pass-overs looked at again (QuestExec::Relook)
    Walk,    // the walk's bound before the arrival (End)
    Stay,    // the stay, or the respawn wait that outlasts it (End)
    Paid,    // the wait the plan paid for (End, PaidWait)
    Quiet,   // the quiet's look time (End, QuietMs)
    Sit,     // the sit-down (SitsDown)
    MoveOn,  // the sit at a drawn place lasted its length (MovesOn)
    Aside,   // awareness's wait aside runs out (the caller's: Awareness::HoldOff)
    Count
};

constexpr std::uint32_t NOT_DUE = std::numeric_limits<std::uint32_t>::max();

// The executor's stamps beside the run (NewRpgInfo::DoQuest) and the wait aside, which the caller reads
struct WaitStamps
{
    std::uint32_t lastScan{0};       // 0: the look is due at once
    std::uint32_t relookAt{0};       // 0: no pass-over to look at again
    std::uint32_t asideMs{NOT_DUE};  // ms until the wait aside runs out, never later than it does; NOT_DUE: none
};

using WaitDues = std::array<std::uint32_t, static_cast<std::size_t>(WaitClock::Count)>;

// The ms left of a span begun `elapsed` ago; 0: over
constexpr std::uint32_t Left(std::uint32_t elapsed, std::uint32_t span) { return elapsed >= span ? 0 : span - elapsed; }

// The ms from now to each clock (NOT_DUE: it does not run), as End, SitsDown and MovesOn read them at a check that
// holds no target. O(1)
inline WaitDues DuesOf(QuestOrderRun const& run, WaitStamps const& stamps, std::uint32_t now)
{
    WaitDues dues;
    dues.fill(NOT_DUE);
    auto const due = [&dues](WaitClock clock) -> std::uint32_t& { return dues[static_cast<std::size_t>(clock)]; };
    due(WaitClock::Look) = stamps.lastScan ? Left(now - stamps.lastScan, SCAN_MS) : 0;
    if (stamps.relookAt)
        due(WaitClock::Relook) = Left(now - stamps.relookAt, QuestExec::RELOOK_MS);
    due(WaitClock::Aside) = stamps.asideMs;
    if (run.sitting && run.waitSpot && run.sitMs)
        due(WaitClock::MoveOn) = Left(now - run.satAt, run.sitMs);
    QuestOrder const& order = run.order;
    if (!run.arrivedAt)
    {
        if (!run.startedAt)
            return dues;
        float const bound = std::min(WALK_SLACK * order.walkMinutes + order.minutes, MAX_MINUTES);
        std::uint32_t walked = now - (run.lastCount ? run.lastCount : run.startedAt);
        if (run.closerAt)
            walked = std::min(walked, now - run.closerAt);
        due(WaitClock::Walk) = Left(walked, MinutesMs(bound) + NpcSlackMs(order));
        return dues;
    }
    if (!run.sitting)
    {
        std::uint32_t const since = SitQuiet(run);
        if (run.satQuiet != since)
            due(WaitClock::Sit) =
                std::max(Left(now - since, SIT_AFTER_MS), run.stoodAt ? Left(now - run.stoodAt, SIT_AFTER_MS) : 0);
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    bool const atNpc = order.word == QuestOrderWord::HandIn;
    std::uint32_t const stayed = atNpc && run.lastCount ? std::min(atPlace, now - run.lastCount) : atPlace;
    std::uint32_t const stay = QuickMs(run, MinutesMs(order.minutes)) + NpcSlackMs(order);
    bool const paid = PaidWait(run);
    std::uint32_t const paidLeft = paid ? Left(now - run.paidSince, run.paidMs) : NOT_DUE;
    // past the stay only a respawn awaited holds the order, until its wait ends
    due(WaitClock::Stay) = stayed < stay ? stay - stayed : (run.respawnMs && paid ? paidLeft : 0);
    if (order.stop == QuestStopKind::Service)
        return dues;
    if (paid)
    {
        due(WaitClock::Paid) = paidLeft;
        return dues;
    }
    if (HasPoint(run))
    {
        bool const found = run.lastFound && Later(run.lastFound, run.arrivedAt) == run.lastFound;
        if (!Later(run.pointAt, found ? run.lastFound : 0))
            return dues;  // no quiet before the point or a find (QuietMs)
    }
    due(WaitClock::Quiet) = Left(QuietMs(run, now), QuickMs(run, LOOK_MS));
    return dues;
}

// The ms to the order's next possible decision, never more than SCAN_MS
inline std::uint32_t NextDueMs(WaitDues const& dues)
{
    return std::min(*std::min_element(dues.begin(), dues.end()), SCAN_MS);
}

inline std::uint32_t NextDueMs(QuestOrderRun const& run, WaitStamps const& stamps, std::uint32_t now)
{
    return NextDueMs(DuesOf(run, stamps, now));
}

// The wait a check names for a due: the poll's own check for it, the first at least one poll step (stepMs, the bot's)
// after this check and not before the due, so the named check falls where the poll's would and decides as it would
constexpr std::uint32_t WaitMs(std::uint32_t dueMs, std::uint32_t stepMs)
{
    if (!stepMs)
        return dueMs;
    std::uint32_t const capped = std::min(dueMs, SCAN_MS);
    return (capped ? (capped - 1) / stepMs + 1 : 1) * stepMs;
}
}  // namespace QuestFieldExec
}  // namespace Planner

#endif
