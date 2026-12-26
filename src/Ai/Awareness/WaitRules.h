/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAITRULES_H
#define _PLAYERBOT_WAITRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "DeadRules.h"
#include "OrderDangerRules.h"
#include "PictureRules.h"
#include "PlaceRules.h"
#include "TakeRules.h"
#include "WorthRules.h"

// The pick and its wait; part of AwarenessRules.h
namespace AwarenessRules
{
// AW53 (§3.9 part 4): the pick. A caller passes at most PICK_CANDIDATES candidates, its first by its own order; it
// waits at a clear point for up to TARGET_WAIT_SECONDS when none is takeable. Tuning values: the few a player looks
// over, a wanderer's turn about its home, farther than the clear point's search around where the wait began
// (RISE_YARDS), so the wait's own walk never clears the clock
constexpr std::size_t PICK_CANDIDATES = 8;
constexpr std::int64_t TARGET_WAIT_SECONDS = 30;
constexpr float WAIT_AWAY_YARDS = 40.0f;
constexpr float WAIT_ARRIVED_YARDS = 2.0f;  // within this of the wait's point the bot stands and waits
static_assert(RISE_YARDS < WAIT_AWAY_YARDS, "a walk to the wait's clear point must never clear the wait's clock");

// A candidate: a slot of the picture, the caller's class for it (0 best), the units the engine's call at the pull
// would bring (Awareness::JoinersIn) and those its place does not see (AT1b, AsTaken's `endBlind`)
struct PickCandidate
{
    std::int16_t slot = -1;
    std::uint8_t tier = 0;
    UnitList joins;
    std::uint32_t endBlind = 0;
};

enum class PickAct : std::uint8_t
{
    Take,     // the candidate `index`
    Wait,     // at the clear point x y z
    Crowded,  // none takeable otherwise: the caller ends its status or takes another objective
    Ask,      // AV8: a candidate not answered yet could be quicker: nothing is taken and nothing counts as left
    Count
};

constexpr char const* Word(PickAct act)
{
    switch (act)
    {
        case PickAct::Take:
            return "take";
        case PickAct::Wait:
            return "wait";
        case PickAct::Crowded:
            return "crowded";
        case PickAct::Ask:
            return "ask";
        default:
            return "?";
    }
}

// The wait's clock (the store's): set at the first `wait` with the bot's place then; cleared at a take, a fight's open,
// a death, a map change, a quest look that leaves nothing while the bot waits (ClockAfter) and when the bot stands
// more than WAIT_AWAY_YARDS from that place (ClockAt) and when it ran out and another owner asks (AU2, ClockForOwner:
// a ran-out clock is not inherited); the owner's own `crowded` keeps it
struct WaitClock
{
    bool set = false;
    std::int64_t since = 0;  // seconds
    float x = 0.0f;          // where the wait began
    float y = 0.0f;
    float z = 0.0f;
};

enum class ClockEvent : std::uint8_t
{
    Take,
    FightOpen,
    Death,
    MapChange,
    NoneLeft,  // AW54d: the quest executor's look left nothing (HoldAnswer)
    RanOut,    // AU2: the clock ran out and another owner asks (ClockForOwner)
    Count
};

constexpr WaitClock ClockAfter(WaitClock const&, ClockEvent) { return WaitClock{}; }

inline WaitClock ClockAt(WaitClock const& clock, float x, float y)
{
    return clock.set && PlanarDistance(clock.x, clock.y, x, y) > WAIT_AWAY_YARDS ? WaitClock{} : clock;
}

// Whether the wait's clock is under its bound at `now`
constexpr bool WaitOpen(WaitClock const& clock, std::int64_t now)
{
    return !clock.set || now - clock.since < TARGET_WAIT_SECONDS;
}

// AU2: the clock `owner` asks on, the store's clock when `lastOwner` kept it last. A clock that ran out (not WaitOpen)
// is its last owner's alone: another owner begins a clock of its own (ClockEvent::RanOut), so an order is not ended in
// the tick it began. A running clock is inherited (AW.42 (b)); the last owner's own ran-out clock stays
constexpr WaitClock ClockForOwner(WaitClock const& clock, std::uint32_t owner, std::uint32_t lastOwner,
                                  std::int64_t now)
{
    return clock.set && !WaitOpen(clock, now) && owner != lastOwner ? ClockAfter(clock, ClockEvent::RanOut) : clock;
}

struct PickAnswer
{
    PickAct act = PickAct::Crowded;
    std::int16_t index = -1;  // the candidate taken
    std::int16_t ask = -1;    // Ask: the candidate to call for, the one that could be quickest
    float x = 0.0f;           // the wait's point
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;  // the clock after this pick, for the store
    std::uint8_t judged = 0;
    std::array<TargetAnswer, PICK_CANDIDATES> answers{};  // each candidate's, for the caller's rows
};

// AW54d: what a caller none of whose candidates is takeable does (the pick's tail, the quest executor's hold): `wait`
// at x y z, else `crowded`; the clock after the answer, for the store
struct WaitStep
{
    bool wait = false;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;
};

// `wait` when the clock (after ClockAt) is under its bound and `clearPoint(x, y, z)` finds a clear point within
// RISE_YARDS of where the wait began (the bot's place at the first wait); the clock is set at the first wait. A search
// out of tests with a clear point not tested yet waits where the bot stands and looks again. Else `crowded`, the clock
// as it was
template <typename ClearPoint>
WaitStep WaitAnswer(WaitClock const& clock, std::int64_t now, float selfX, float selfY, float selfZ,
                    ClearPoint&& clearPoint)
{
    WaitStep step;
    step.clock = ClockAt(clock, selfX, selfY);
    if (!WaitOpen(step.clock, now))
        return step;
    float const centreX = step.clock.set ? step.clock.x : selfX;
    float const centreY = step.clock.set ? step.clock.y : selfY;
    float const centreZ = step.clock.set ? step.clock.z : selfZ;
    SafePoint const point = clearPoint(centreX, centreY, centreZ);
    bool const untested = !point.found && point.outOfTests && point.untestedClear;
    if (!untested && (!point.found || !point.clear || PlanarDistance(centreX, centreY, point.x, point.y) > RISE_YARDS))
        return step;
    step.wait = true;
    step.x = untested ? selfX : point.x;
    step.y = untested ? selfY : point.y;
    step.z = untested ? selfZ : point.z;
    if (!step.clock.set)
        step.clock = WaitClock{true, now, centreX, centreY, centreZ};
    return step;
}

// AW54d (AW.42 (b)): an arrived quest order whose latest look left a creature and holds none waits as the grind does
enum class HoldAct : std::uint8_t
{
    None,     // the latest look left nothing: the order goes on (to its aim, or sits out at its point)
    Wait,     // at the clear point x y z, looking on
    Crowded,  // the wait ran out or has no clear point: the order ends `danger`
    Count
};

constexpr char const* Word(HoldAct act)
{
    switch (act)
    {
        case HoldAct::None:
            return "none";
        case HoldAct::Wait:
            return "wait";
        case HoldAct::Crowded:
            return "crowded";
        default:
            return "?";
    }
}

struct HoldStep
{
    HoldAct act = HoldAct::None;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    WaitClock clock;  // the clock after this answer, for the store
};

// Whether the order's latest look left a creature: the order arrived (arrivedAt), and a leave (lastLeft, stamped by
// NoteJudged with the ms clock) came no earlier than the look began (lastScan); 0 is never. Wraps of the clock read as
// differences. On the way (not arrived) never: passing left creatures is the way's question
constexpr bool LeftInLatestLook(std::uint32_t arrivedAt, std::uint32_t lastLeft, std::uint32_t lastScan)
{
    return arrivedAt != 0 && lastLeft != 0 && lastScan != 0 && static_cast<std::int32_t>(lastLeft - lastScan) >= 0;
}

// The hold: `left` (LeftInLatestLook) false is None, and ends a running wait (waiting: the store's last answer was a
// wait), else the clock as it is; `left` true is WaitAnswer's `wait` or `crowded`
template <typename ClearPoint>
HoldStep HoldAnswer(bool left, bool waiting, WaitClock const& clock, std::int64_t now, float selfX, float selfY,
                    float selfZ, ClearPoint&& clearPoint)
{
    HoldStep hold;
    if (!left)
    {
        hold.clock = waiting ? ClockAfter(clock, ClockEvent::NoneLeft) : clock;
        return hold;
    }
    WaitStep const step = WaitAnswer(clock, now, selfX, selfY, selfZ, clearPoint);
    hold.act = step.wait ? HoldAct::Wait : HoldAct::Crowded;
    hold.x = step.x;
    hold.y = step.y;
    hold.z = step.z;
    hold.clock = step.clock;
    return hold;
}

// The rows a wait's answers have written: `wait` and `crowded`, and the caller that answered last
struct WaitRows
{
    bool waitRowed = false;
    bool crowdedRowed = false;
    std::uint32_t owner = GRIND_WAIT;
};

struct RowStep
{
    WaitRows rows;
    bool due = false;  // this answer's row is due
};

// A wait's answer by `caller` (Awareness' KeepWait): each kind's row once per clock and caller. A new clock (set,
// cleared or begun again) or another caller than the last makes both due again, so a caller answering on a clock it
// did not start writes its row (an order's hold on the grind's clock, or on an earlier order's); the caller then owns
// the wait
constexpr RowStep RowAfter(WaitRows const& rows, bool newClock, std::uint32_t caller, bool wait, bool crowded)
{
    RowStep step{rows, false};
    if (newClock || rows.owner != caller)
    {
        step.rows.waitRowed = false;
        step.rows.crowdedRowed = false;
    }
    step.rows.owner = caller;
    if (wait)
    {
        step.due = !step.rows.waitRowed;
        step.rows.waitRowed = true;
    }
    else if (crowded)
    {
        step.due = !step.rows.crowdedRowed;
        step.rows.crowdedRowed = true;
    }
    return step;
}

// AS9: the `end` row of an order's wait clock: the clock `old` goes from set to cleared or to a new one (`next`), the
// order that owns it wrote its wait row (`rowed`); once per clock, since the clock is then gone
constexpr bool EndRowDue(WaitClock const& old, WaitClock const& next, std::uint32_t owner, bool rowed)
{
    return old.set && rowed && owner != GRIND_WAIT && (!next.set || next.since != old.since);
}

// Whether the grind walks to the store's wait point: only to a wait its own pick answered. A hold's point is read by
// the hold alone (HoldOff, WaitAside), so a wait left open when its order ends another way (time, danger, replaced)
// pulls no later trip or lone quest back; its clock runs on for whoever answers next
constexpr bool GrindWalks(bool waiting, std::uint32_t owner) { return waiting && owner == GRIND_WAIT; }

// AV8: what a candidate's fight costs in time (FightPriceOf): the bot's seconds for one fight, and the share of its
// health it gets back a second
struct PickCosts
{
    float fightSeconds = 0.0f;
    float pace = MEAL_PACE_LEAST;
};

// A stand point lies at most 25 yd from its target's home, and the target a few yards off it
constexpr float PICK_STAND_YARDS = 30.0f;

// AV8: the seconds until the candidate in `slot` is dead and the health is back: the way, the fight, the meal. A
// planned pull goes to its notice or shot point and back to its stand point, where the fight is judged; one too far off
// for the points is priced as the target alone. A candidate not answered (`asks`) gets the least its pull could take
inline float PickSeconds(Picture const& picture, std::int16_t slot, TargetAnswer const& answer, PickCosts const& costs)
{
    Seen const& unit = picture.units[slot];
    Self const& self = picture.self;
    auto const yards = [](float ax, float ay, float az, float bx, float by, float bz)
    { return std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay) + (bz - az) * (bz - az)); };
    float way = yards(self.x, self.y, self.z, unit.x, unit.y, unit.z);
    float healthLost = answer.healthLost;
    if (answer.asks || answer.pull)
    {
        double const full = StrengthWholeAt(picture, THE_BOT);
        double const share = full > 0.0 ? StrengthAt(picture, slot) / full : 1.0;
        healthLost = static_cast<float>(std::min(1.0, share * share));
    }
    if (answer.asks)
        way = std::max(0.0f, way - PICK_STAND_YARDS);
    else if (answer.pull && answer.planned)
    {
        PullPoints const& points = answer.points;
        way = yards(self.x, self.y, self.z, points.openX, points.openY, points.openZ) +
              yards(points.openX, points.openY, points.openZ, points.standX, points.standY, points.standZ);
        healthLost = points.healthLost;
    }
    float const seconds = self.speed > 0.0f ? way / self.speed : 0.0f;
    return seconds + FightPriceOf(costs.fightSeconds * answer.raise, healthLost, costs.pace);
}

// The pick's choice over judged candidates (`answer.answers`, `answer.judged` of them): among those the bot can take,
// by itself or by a pull, of the best class (lowest tier) the one that takes the least time, ties in the caller's
// order; the clock clears. AV8: but `ask` while a candidate not answered yet could come before it. Else `wait` when the
// clock (after ClockAt) is under its bound and `clearPoint(x, y, z)` (Awareness: FindSafePoint around where the wait
// began, the bot's place at the first wait) finds a clear point within RISE_YARDS of it, or has a clear one left to
// test (WaitAnswer); the clock is set at the first wait. Else `crowded`, the clock as it was
template <typename ClearPoint>
void ChoosePick(Picture const& picture, PickCandidate const* candidates, std::int64_t now, ClearPoint&& clearPoint,
                PickCosts const& costs, PickAnswer& answer)
{
    answer.index = answer.ask = -1;
    float takes = 0.0f;
    float asked = 0.0f;
    for (std::int16_t i = 0; i < answer.judged; ++i)
    {
        TargetAnswer const& judged = answer.answers[i];
        if (!judged.take && !judged.pull && !judged.asks)
            continue;
        float const seconds = PickSeconds(picture, candidates[i].slot, judged, costs);
        std::int16_t& best = judged.asks ? answer.ask : answer.index;
        float& least = judged.asks ? asked : takes;
        if (best < 0 || candidates[i].tier < candidates[best].tier ||
            (candidates[i].tier == candidates[best].tier && seconds < least))
        {
            best = i;
            least = seconds;
        }
    }
    if (answer.ask >= 0 && (answer.index < 0 || candidates[answer.ask].tier < candidates[answer.index].tier ||
                            (candidates[answer.ask].tier == candidates[answer.index].tier && asked < takes)))
    {
        answer.act = PickAct::Ask;
        answer.index = -1;
        return;
    }
    answer.ask = -1;
    if (answer.index >= 0)
    {
        answer.act = PickAct::Take;
        answer.clock = ClockAfter(answer.clock, ClockEvent::Take);
        return;
    }
    // The wait's tail (WaitAnswer; ClockAt again changes nothing)
    WaitStep const step = WaitAnswer(answer.clock, now, picture.self.x, picture.self.y, picture.self.z, clearPoint);
    answer.act = step.wait ? PickAct::Wait : PickAct::Crowded;
    answer.x = step.x;
    answer.y = step.y;
    answer.z = step.z;
    answer.clock = step.clock;
}

// What the module knows of no pull
struct NoPulls
{
    void operator()(std::size_t, TargetAnswer&) const {}
};

// The pick (§3.9 part 4): each of the first PICK_CANDIDATES candidates judged by `target` (careful as the caller sets
// it), `pulls(i, answer)` adding what is known of a pull of one it leaves, then ChoosePick
template <typename ClearPoint, typename Pulls = NoPulls>
PickAnswer PickTarget(Picture const& picture, PickCandidate const* candidates, std::size_t count, bool careful,
                      WaitClock const& clock, std::int64_t now, ClearPoint&& clearPoint, PickCosts const& costs = {},
                      Pulls&& pulls = {})
{
    PickAnswer answer;
    answer.clock = ClockAt(clock, picture.self.x, picture.self.y);
    count = std::min(count, PICK_CANDIDATES);
    for (std::size_t i = 0; i < count; ++i)
    {
        TargetAnswer& judged = answer.answers[i] =
            JudgeTarget(picture, THE_BOT, candidates[i].slot, candidates[i].joins, careful, candidates[i].endBlind);
        ++answer.judged;
        if (!judged.take && judged.reason == TargetReason::Many)
            pulls(i, judged);
    }
    ChoosePick(picture, candidates, now, clearPoint, costs, answer);
    return answer;
}
}  // namespace AwarenessRules

#endif
