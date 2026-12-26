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

// Logic cost LH17 (LG.6, LH.3): when a sitting bot's quest order can decide next, so that its check names the next one
// instead of looking four times a second. Every check skipped would have decided nothing, but that a giver come into
// reach is seen later. Only the clocks read outside the look: what only the look reads is due with the look, and a
// credit, a plan, a danger or a moved spot ends the wait as an event (BotEvents::ORDER_WAIT_ENDS).
// Something else that stands the sitting bot up (a cast, a hit) is no such event, and the poll check that sees it
// stamps stoodAt, from which the next sit counts: the caller ends the wait at the next poll check once
// run.wait.sitting and the bot's stand state differ.
// A check names its next one only when it ended in the sit, or in the wait aside without a walk, and neither
// - a pull stands (Steering::StandsForPull: the looks come faster), nor
// - an open need has an act that brings its source out here (WorkBring: its own clocks, a cooldown among them)
namespace Planner
{
namespace QuestFieldExec
{
enum class WaitClock : std::uint8_t
{
    Look,    // the next look (LookDue)
    Relook,  // a flight's pass-overs looked at again, or dropped as its time ends (QuestExec::Relook)
    Walk,    // the walk's bound before the arrival (End)
    Stay,    // the stay, or the respawn wait that outlasts it (End)
    Paid,    // the wait the plan paid for (End, PaidWait)
    Quiet,   // the quiet's look time (End, QuietMs)
    Sit,     // the sit-down (SitsDown)
    MoveOn,  // the sit at a drawn place lasted its length (MovesOn)
    Aside,   // awareness's wait aside runs out (Awareness::HoldOff)
    Giver,   // the book of failures lets the bot to a giver again (Planner::GiverRefused)
    Count
};

constexpr std::uint32_t NOT_DUE = std::numeric_limits<std::uint32_t>::max();

// The ms left of a span begun `elapsed` ago; 0: over
constexpr std::uint32_t Left(std::uint32_t elapsed, std::uint32_t span) { return elapsed >= span ? 0 : span - elapsed; }

// The wait aside's clock counts whole seconds: the ms that surely pass before its last one
constexpr std::uint32_t AsideLeftMs(std::int64_t secondsLeft)
{
    return secondsLeft > 1 ? static_cast<std::uint32_t>(secondsLeft - 1) * 1000 : 0;
}

// The giver search keeps its answer this long (NewRpgQuestGiverValue)
constexpr std::uint32_t GIVER_KEPT_MS = 500;

// The ms until a refused giver's time ends (both on the book's clock, GameMs). One that ended within GIVER_KEPT_MS is
// due at once: the search may still hold the answer from before
constexpr std::uint32_t GiverLeftMs(std::uint64_t untilMs, std::uint64_t nowMs)
{
    if (untilMs <= nowMs)
        return nowMs - untilMs < GIVER_KEPT_MS ? 0 : NOT_DUE;
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(untilMs - nowMs, NOT_DUE));
}

// What the caller reads beside the run; each time left may be too short, never too long
struct WaitStamps
{
    std::uint32_t lastScan{0};        // NewRpgInfo::DoQuest; 0: the look is due at once
    std::uint32_t relookAt{0};        // NewRpgInfo::DoQuest; 0: no pass-over to look at again
    std::uint32_t flightMs{NOT_DUE};  // until AwarenessRules::AfterSurvivedFlight turns false; read with relookAt only
    std::uint32_t asideMs{NOT_DUE};   // AsideLeftMs; NOT_DUE: no wait aside
    std::uint32_t giverMs{NOT_DUE};   // the least GiverLeftMs of the book's givers; NOT_DUE: none
};

using WaitDues = std::array<std::uint32_t, static_cast<std::size_t>(WaitClock::Count)>;

// The ms from now to each clock (NOT_DUE: it does not run), as End, SitsDown and MovesOn read them at a check that
// holds no target. O(1)
inline WaitDues DuesOf(QuestOrderRun const& run, WaitStamps const& stamps, std::uint32_t now)
{
    WaitDues dues;
    dues.fill(NOT_DUE);
    auto const due = [&dues](WaitClock clock) -> std::uint32_t& { return dues[static_cast<std::size_t>(clock)]; };
    due(WaitClock::Look) = stamps.lastScan ? Left(now - stamps.lastScan, SCAN_MS) : 0;
    if (stamps.relookAt)
        due(WaitClock::Relook) = std::min(Left(now - stamps.relookAt, QuestExec::RELOOK_MS), stamps.flightMs);
    due(WaitClock::Aside) = stamps.asideMs;
    due(WaitClock::Giver) = stamps.giverMs;
    if (run.wait.sitting && run.waitSpot && run.sitMs)
        due(WaitClock::MoveOn) = Left(now - run.wait.satAt, run.sitMs);
    QuestOrder const& order = run.order;
    if (!run.arrivedAt)
    {
        if (!run.startedAt)
            return dues;
        // a pause that goes on moves the bound on: this one is then too early, never too late
        auto const since = [&run, now](std::uint32_t stamp, std::uint32_t pausedAt)
        {
            std::uint32_t const wall = now - stamp;
            return wall - std::min(run.pausedMs - pausedAt, wall);
        };
        std::uint32_t walked = run.lastCount ? since(run.lastCount, run.pausedAtCount) : since(run.startedAt, 0);
        if (run.closerAt)
            walked = std::min(walked, since(run.closerAt, run.pausedAtCloser));
        due(WaitClock::Walk) = Left(walked, MinutesMs(WalkBoundMinutes(order)) + NpcSlackMs(order));
        return dues;
    }
    if (!run.wait.sitting)
    {
        std::uint32_t const since = SitQuiet(run);
        if (run.wait.satQuiet != since)
            due(WaitClock::Sit) =
                std::max(Left(now - since, SIT_AFTER_MS), run.stoodAt ? Left(now - run.stoodAt, SIT_AFTER_MS) : 0);
    }
    std::uint32_t const atPlace = now - run.arrivedAt;
    bool const atNpc = order.word == QuestOrderWord::HandIn;
    std::uint32_t const stayed = atNpc && run.lastCount ? std::min(atPlace, now - run.lastCount) : atPlace;
    std::uint32_t const stay = QuickMs(run, MinutesMs(order.minutes)) + NpcSlackMs(order);
    bool const paid = PaidWait(run);
    std::uint32_t const paidLeft = paid ? Left(now - run.wait.paidSince, run.wait.paidMs) : NOT_DUE;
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
        std::uint32_t const sign = LastSign(run);
        if (!Later(run.pointAt, sign && Later(sign, run.arrivedAt) == sign ? sign : 0))
            return dues;  // no quiet before the point or a sign (QuietMs)
    }
    due(WaitClock::Quiet) = Left(QuietMs(run, now), QuickMs(run, LOOK_MS));
    return dues;
}

// The ms to the order's next possible decision, never more than SCAN_MS
inline std::uint32_t NextDueMs(WaitDues const& dues)
{
    return std::min(*std::min_element(dues.begin(), dues.end()), SCAN_MS);
}

// Whether the check that follows asks the giver search anew instead of taking its kept answer: a refusal ends before it
// or just ended. Without it that check may still read the answer from before, and the next is up to SCAN_MS off
inline bool AsksGiverAnew(WaitDues const& dues) { return dues[static_cast<std::size_t>(WaitClock::Giver)] <= SCAN_MS; }

// The checks the regular poll would have made, counted on through a named wait, which ends at the first of them at or
// after its due. A poll check is the first update a step or more after the last one and the overrun is dropped
// (PlayerbotAIBase::TickDelay), so its times follow from the updates alone: a wait of whole steps would end late
struct PollClock
{
    // A due is read some ms into its check, the poll's a few later in theirs: a wait may end one poll check early
    // (which decides nothing and names the next), never late
    static constexpr std::uint32_t MARGIN_MS = 10;

    std::uint32_t stepMs{0};  // the bot's poll step (BotEvents::STEP_CHECK_MS and its stagger)
    std::uint32_t leftMs{0};  // to the next poll check
    std::uint32_t dueMs{0};
    std::uint32_t passedMs{0};
    std::uint32_t namedAt{0};

    // At the end of a check. due 0: the next poll check
    void Name(std::uint32_t due, std::uint32_t step, std::uint32_t now)
    {
        stepMs = step;
        leftMs = step;
        dueMs = due;
        passedMs = 0;
        namedAt = now;
    }

    // One update; true: the named check is now. Both clocks are asked, the updates' sum (game time: the book of
    // failures, the wait aside) and getMSTime
    bool Tick(std::uint32_t elapsed, std::uint32_t now)
    {
        passedMs += elapsed;
        leftMs = Left(elapsed, leftMs);
        if (leftMs)
            return false;
        leftMs = stepMs;
        return std::max(passedMs, now - namedAt) + MARGIN_MS >= dueMs;
    }
};
}  // namespace QuestFieldExec
}  // namespace Planner

#endif
