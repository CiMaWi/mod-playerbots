/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RECOVERRULES_H
#define _PLAYERBOT_RECOVERRULES_H

#include <array>
#include <cstdint>

#include "EscapeRules.h"
#include "PictureRules.h"
#include "PlaceRules.h"

// Recovery and leave; part of AwarenessRules.h
namespace AwarenessRules
{
// AW9, AS15 (INTERFACE.md §3.6, §19.5): what the recovery's readers know of a bot: its recovery runs (Recovery: begun
// and not ended, after a survived flight end or a rise), and resurrection sickness
struct RecoverFacts
{
    bool resting = false;  // the recovery runs
    bool sick = false;     // resurrection sickness (a bot that rose since its login)
};

// AW41, AS15 (AS.57): the end of the one recovery, sick or not: rested (needs and errands' full), the net, a fight or
// death (RecoveryStep). A sick bot's hand-over reads it (WorldTravel::SickErrandOpen)
constexpr bool RecoveryOver(RecoverFacts const& facts) { return !facts.resting; }

// Recovering: sick, or the recovery runs. The trigger asks only this (no judgement)
constexpr bool Recovering(RecoverFacts const& facts) { return facts.sick || facts.resting; }

// A bot the recovery holds keeps on foot (the mount policy's on-foot fact): mounted it can neither eat nor drink, and
// an idle bot mounts again at once after its rise (AWL2: every risen bot with a mount rode the recovery's minute out
// unfed). A sick bot is not held (upkeep's rest), so the sickness alone keeps none on foot
constexpr bool KeepsOnFoot(RecoverFacts const& facts) { return !facts.sick && facts.resting; }

// AS15 (AS.30, AS.56 to AS.58; INTERFACE.md §19.5): the one recovery after every flight end the bot survives and after
// a rise. A `reset` begins it at the end. `ground`, `bound`, `turned` and `spot` leave a fight running: they mark it
// due, and it begins when the core's combat flag falls with the bot alive (death drops the mark, a later end replaces
// it). A rise begins it at once. It ends rested (needs and errands' full, Upkeep::RestFull), at the net counted from
// its begin, when a fight begins, or at death, so it never waits without end. A fight begins when the flag rises after
// it was down; in a reset's gap, before the flag first falls (the core's last reference may still be timed), when a
// unit attacks the bot
// The net: AS.30 started at 120 s; AS15 step 1 (AS15-record.md): an unfed mana user of level 30 needs 123 to 148 s from
// 50 % to full sitting
constexpr std::uint32_t RECOVER_NET_SECONDS = 180;

enum class RecoverFrom : std::uint8_t
{
    None,
    Reset,
    Ground,
    Bound,
    Turned,
    Spot,
    Rise
};

enum class RecoverEnd : std::uint8_t
{
    None,
    Rested,
    Net,
    Fight,
    Died
};

struct Recovery
{
    RecoverFrom from = RecoverFrom::None;
    bool due = false;       // marked at ground, bound, turned or spot: it begins when the combat flag falls
    bool on = false;        // begun and not ended
    bool flagFell = false;  // the combat flag was down since the begin: the reset's gap is over
    bool stretch = false;   // the end opened the careful stretch (AfterFlight): its clock moves to recovery's end
    std::uint32_t beginMs = 0;
    bool riseUntold = false;  // AX28: the rise's begin row waits for the first step
};

// The facts of a step: the time and the net (a test may shorten it), the bot dead, the core's combat flag, a unit
// attacking the bot, and NQ31's full (Upkeep::RestFull)
struct RecoverNow
{
    std::uint32_t nowMs = 0;
    std::uint32_t netMs = RECOVER_NET_SECONDS * 1000;
    bool dead = false;
    bool inCombat = false;
    bool attacked = false;
    bool full = false;
};

// What a step did: begun now (a due recovery at the flag's fall), its end and the seconds from its begin to that end,
// what began it and whether its flight opened the careful stretch
struct RecoverStepOut
{
    bool begun = false;
    bool riseBegun = false;  // AX28: a rise's begin, told at its first step
    RecoverEnd end = RecoverEnd::None;
    RecoverFrom from = RecoverFrom::None;
    bool stretch = false;
    std::uint32_t seconds = 0;
};

constexpr char const* RecoverWord(RecoverFrom from)
{
    switch (from)
    {
        case RecoverFrom::Reset:
            return "reset";
        case RecoverFrom::Ground:
            return "ground";
        case RecoverFrom::Bound:
            return "bound";
        case RecoverFrom::Turned:
            return "turned";
        case RecoverFrom::Spot:
            return "spot";
        case RecoverFrom::Rise:
            return "rise";
        default:
            return "none";
    }
}

constexpr char const* RecoverWord(RecoverEnd end)
{
    switch (end)
    {
        case RecoverEnd::Rested:
            return "rested";
        case RecoverEnd::Net:
            return "net";
        case RecoverEnd::Fight:
            return "fight";
        case RecoverEnd::Died:
            return "died";
        default:
            return "none";
    }
}

// A flight's end (AS.58): reset begins the recovery now, ground, bound, turned and spot mark it due, a death drops
// it.
// `opensStretch`: this end opened the careful stretch (AfterFlight)
inline void RecoveryAtEnd(Recovery& recovery, FlightOutcome end, bool opensStretch, std::uint32_t nowMs)
{
    if (end == FlightOutcome::On)
        return;
    recovery = Recovery{};
    switch (end)
    {
        case FlightOutcome::Reset:
            recovery.from = RecoverFrom::Reset;
            recovery.on = true;
            recovery.beginMs = nowMs;
            break;
        case FlightOutcome::Ground:
            recovery.from = RecoverFrom::Ground;
            recovery.due = true;
            break;
        case FlightOutcome::Bound:
            recovery.from = RecoverFrom::Bound;
            recovery.due = true;
            break;
        case FlightOutcome::Turned:
            recovery.from = RecoverFrom::Turned;
            recovery.due = true;
            break;
        case FlightOutcome::Spot:
            recovery.from = RecoverFrom::Spot;
            recovery.due = true;
            break;
        default:
            return;
    }
    recovery.stretch = opensStretch;
}

// A rise begins its recovery at once (AS.30)
inline void RecoveryAtRise(Recovery& recovery, std::uint32_t nowMs)
{
    recovery = Recovery{};
    recovery.from = RecoverFrom::Rise;
    recovery.on = true;
    recovery.beginMs = nowMs;
    recovery.riseUntold = true;
}

// Whether the recovery is due or runs: the bot's update steps it (RecoveryStep)
constexpr bool RecoveryLive(Recovery const& recovery) { return recovery.on || recovery.due; }

// The step at every update while live: a due recovery begins at the flag's fall; a running one ends at death, at a
// fight that begins, rested, or at the net counted from its begin (in that order)
inline RecoverStepOut RecoveryStep(Recovery& recovery, RecoverNow const& now)
{
    RecoverStepOut out;
    if (!RecoveryLive(recovery))
        return out;
    out.from = recovery.from;
    out.stretch = recovery.stretch;
    out.riseBegun = recovery.riseUntold;
    recovery.riseUntold = false;
    if (now.dead)
    {
        if (recovery.on)
        {
            out.end = RecoverEnd::Died;
            out.seconds = (now.nowMs - recovery.beginMs) / 1000;
        }
        recovery = Recovery{};
        return out;
    }
    if (recovery.due)
    {
        if (now.inCombat)
            return out;
        recovery.due = false;
        recovery.on = true;
        recovery.beginMs = now.nowMs;
        out.begun = true;
    }
    if (!now.inCombat)
        recovery.flagFell = true;
    std::uint32_t const ran = now.nowMs - recovery.beginMs;
    bool netEnds = ran >= now.netMs;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::RecoverNoNet)
        netEnds = false;
    if (flightMutant == FlightMutant::RecoverNetFromFlag)
        netEnds = netEnds && recovery.flagFell;
#endif
    if (recovery.flagFell ? now.inCombat : now.attacked)
        out.end = RecoverEnd::Fight;
    else if (now.full)
        out.end = RecoverEnd::Rested;
    else if (netEnds)
        out.end = RecoverEnd::Net;
    if (out.end == RecoverEnd::None)
        return out;
    out.seconds = ran / 1000;
    recovery = Recovery{};
    return out;
}

// AW38b: the leaving (INTERFACE.md §3.6, Phase K). A risen bot leaves at LEAVE_ROW_AT deaths in a row (AW.24's number;
// AW55, AW.36: the third, the careful stretch after the first two) or where it stands in ground it cannot survive
constexpr std::uint32_t LEAVE_ROW_AT = 3;

// The facts of the judgement, asked once per rise on the bot's first tick alive (the core casts the sickness after its
// resurrect hook, so the rise hook cannot read it): the ground where the bot stands judged for it as it is (healthy, or
// sick: DangerRules::SICK), the row (§3.5) and the bot
struct LeaveFacts
{
    Ground ground = Ground::Quiet;
    std::uint32_t deathsInRow = 1;
    bool sick = false;
    bool ownedByPlayer = false;
    bool inBattleground = false;
};

// Stay, or Leave and why (the `leave` row's reason)
enum class LeaveCause : std::uint8_t
{
    Stay,
    Ground,
    Row,
    Player  // the bot gave its place up because of a player (world PvP WP68, WorldPvp::GiveUpPlace, LeaveRise)
};

// V1: Leave exactly for a bot that is no player's and in no battleground, in deadly ground or at its LEAVE_ROW_AT-th
// death in a row; a sick bot too (its leaving moves it nowhere: LeaveEffectsOf)
constexpr LeaveCause LeaveAtRise(LeaveFacts const& facts)
{
    if (facts.inBattleground || facts.ownedByPlayer)
        return LeaveCause::Stay;
    if (facts.ground == Ground::Deadly)
        return LeaveCause::Ground;
    return facts.deathsInRow >= LEAVE_ROW_AT ? LeaveCause::Row : LeaveCause::Stay;
}

constexpr char const* LeaveWord(LeaveCause cause)
{
    switch (cause)
    {
        case LeaveCause::Ground:
            return "ground";
        case LeaveCause::Row:
            return "row";
        case LeaveCause::Player:
            return "player";
        default:
            return "stay";
    }
}

// What a Leave does at once, in this order (V7: the goal is given up first): the held trip's goal to the record of
// failed attempts (DangerRules::RECORD_WORD, by the record's own call), the `leave` row, then the end of the status
// with the outcome danger (the trip's abort abort:danger). A sick bot's status is upkeep's sickness rule's (the outcome
// sick, one owner), so its leaving records and writes the row only (V5: it is never moved); and where that sick end
// records the goal itself (TravelLegs::SickEndFailure, at the trip's third death) the leaving does not, so the record
// sees the goal once (its expiry doubles per repeat)
enum class LeaveEffect : std::uint8_t
{
    Record,
    Row,
    End
};

struct LeaveEffects
{
    std::array<LeaveEffect, 3> order{};
    std::uint8_t count = 0;
};

constexpr LeaveEffects LeaveEffectsOf(LeaveCause cause, bool sick, bool tripHeld, bool sickEndRecords)
{
    LeaveEffects effects;
    if (cause == LeaveCause::Stay)
        return effects;
    if (tripHeld && !(sick && sickEndRecords))
        effects.order[effects.count++] = LeaveEffect::Record;
    effects.order[effects.count++] = LeaveEffect::Row;
    if (!sick)
        effects.order[effects.count++] = LeaveEffect::End;
    return effects;
}

// The leaving's steps, for a bot that is not sick (V5: a sick one has none). Tuning values: the distance from the rise
// that is away (the nights' "near its rise" reads 150 yd), the reach of the walk's place, the hearthstone's tries, the
// wait at a clear point and the bound of the whole leaving, from the rise
constexpr float LEAVE_AWAY_YARDS = 150.0f;
constexpr float LEAVE_SEARCH_YARDS = 1000.0f;
constexpr std::uint32_t LEAVE_HEARTH_TRIES = 2;
constexpr std::uint32_t LEAVE_WAIT_SECONDS = 300;
constexpr std::uint32_t LEAVE_BOUND_SECONDS = 600;
// World PvP WP68, of a leaving because of a player: its bound, from its start (a test's shortgiveup shortens it), and
// the walks that may fail before the bot waits instead
constexpr std::uint32_t LEAVE_PLAYER_BOUND_SECONDS = 300;
constexpr std::uint32_t LEAVE_PLAYER_SHORT = 12;
constexpr std::uint32_t LEAVE_PLAYER_WALKS_FAILED = 3;

// The held trip is the leaving's walk out (spared by the way's judgement, its goal word `leave`): a walk was begun and
// the trip goes to the walk's place. Any other trip while a leaving lasts (one the planner starts while `recover` holds
// the step after a failed walk) is the bot's own, judged and named as every trip is
constexpr float LEAVE_TRIP_YARDS = 1.0f;
inline bool IsLeaveWalk(bool walkBegun, std::uint32_t placeMap, float placeX, float placeY, std::uint32_t tripMap,
                        float tripX, float tripY)
{
    return walkBegun && placeMap == tripMap && PlanarDistance(placeX, placeY, tripX, tripY) <= LEAVE_TRIP_YARDS;
}

// AS33 (AS32 fault 4): the trip a death drops (the store's droppedWalk; 0: none): the held trip while it is the
// leaving's walk (`leaveWalks`, IsLeaveWalk), and the same trip after the leaving's `done` (`leaveTripAfterDone`: the
// walk goes on to its place, ASL1, and stays the leave's). Any other trip is the bot's own
inline std::uint32_t TripDeathDrops(std::uint32_t heldTrip, bool leaveWalks, std::uint32_t leaveTripAfterDone)
{
    return heldTrip && (leaveWalks || heldTrip == leaveTripAfterDone) ? heldTrip : 0;
}

// AW55 (AW46's cause A): the walk's place is reached within the follower's reached distance at a route's end
// (GoTo::ARRIVED_YARDS; ReviveFromCorpseAction.cpp asserts the two agree)
constexpr float LEAVE_ARRIVED_YARDS = 10.0f;

// The facts of one step, asked each tick of the leaving: the ground where the bot stands (judged for it healthy), the
// rise's age and distance, the hearthstone (hearthReady: the stone, no cooldown, no fight, its bind point's ground
// not deadly for the bot) and its begun casts, whether a try now would meet the global cooldown or another cast
// (castBlocked, AW55: the core would refuse it), the recovery (Recovering), the walk's place, whether the walk ended
// without letting go and whether it ended at its place (walkArrived, within LEAVE_ARRIVED_YARDS), the wait's seconds;
// a player who takes the bot or a battleground ends the leaving
struct LeaveStepFacts
{
    Ground ground = Ground::Quiet;
    std::uint32_t sinceRiseSeconds = 0;
    float riseYards = 0.0f;  // planar, from where the bot rose
    bool otherMap = false;
    bool hearthReady = false;
    bool castBlocked = false;
    std::uint32_t hearthCasts = 0;
    bool recovering = false;
    bool cannotHold = false;  // AS15 (AS.30): the layer, while the bot recovers, reports blocked or no progress
    bool placeKnown = false;
    bool walkFailed = false;
    bool walkArrived = false;
    std::uint32_t waitSeconds = 0;
    bool taken = false;  // a player's bot now, or in a battleground
    // World PvP WP68: with Player the start and the origin above are those of the leaving, not of a rise. `clear`: the
    // players it leaves because of are away (WorldPvp::LeavingClear)
    LeaveCause cause = LeaveCause::Ground;
    bool clear = false;
    bool shortened = false;
};

// Hold (AW55, AW46's cause B): the stone is due but a try now would only be refused; the tick is held and no try is
// counted, until the cooldown or the cast ends
enum class LeaveAct : std::uint8_t
{
    Done,
    Hearth,
    Yield,
    Walk,
    Wait,
    Hold
};

// Why a leaving lets go (the `done` row's reason): quiet and away in ground it survives, the bound and the wait's end
// (it says so), taken by a player or a battleground (LeaveAtRise's Stay, met during the leaving)
enum class LeaveEnd : std::uint8_t
{
    None,
    Quiet,
    Away,
    Bound,
    WaitEnded,
    Taken,
    Clear  // of the players it leaves because of
};

struct LeaveAnswer
{
    LeaveAct act = LeaveAct::Done;
    LeaveEnd end = LeaveEnd::None;
};

constexpr char const* LeaveEndWord(LeaveEnd end)
{
    switch (end)
    {
        case LeaveEnd::Quiet:
            return "quiet";
        case LeaveEnd::Away:
            return "away";
        case LeaveEnd::Bound:
            return "bound";
        case LeaveEnd::WaitEnded:
            return "wait_ended";
        case LeaveEnd::Taken:
            return "taken";
        case LeaveEnd::Clear:
            return "clear";
        default:
            return "none";
    }
}

constexpr char const* LeaveActWord(LeaveAct act)
{
    switch (act)
    {
        case LeaveAct::Hearth:
            return "hearth";
        case LeaveAct::Yield:
            return "yield";
        case LeaveAct::Walk:
            return "walk";
        case LeaveAct::Wait:
            return "wait";
        case LeaveAct::Hold:
            return "hold";
        default:
            return "done";
    }
}

// A leaving because of a player (world PvP WP68) asks nothing of the ground: it lets go once the bot is clear, or on
// another map (its places are searched on the origin's alone), else at its bound, wherever the bot is. Its walk goes on
// from place to place (LeaveDangerAction::NextWalk); the wait is for a bot with no place to walk to
constexpr LeaveAnswer LeavePlayerStep(LeaveStepFacts const& facts)
{
    if (facts.taken)
        return {LeaveAct::Done, LeaveEnd::Taken};
    if (facts.clear)
        return {LeaveAct::Done, LeaveEnd::Clear};
    if (facts.otherMap)
        return {LeaveAct::Done, LeaveEnd::Away};
    if (facts.sinceRiseSeconds >= LEAVE_PLAYER_BOUND_SECONDS / (facts.shortened ? LEAVE_PLAYER_SHORT : 1))
        return {LeaveAct::Done, LeaveEnd::Bound};
    if (facts.recovering && !facts.cannotHold)
        return {LeaveAct::Yield, LeaveEnd::None};
    return {facts.placeKnown && !facts.walkFailed ? LeaveAct::Walk : LeaveAct::Wait, LeaveEnd::None};
}

// The first line that matches (INTERFACE.md §3.6): let go where the ground is quiet, or away from the rise (or at the
// walk's place, AW55) in ground the bot survives; the bound; the hearthstone out of deadly ground, held while a try
// would only be refused; the recovery first (recover moves the bot to a clear point); the walk to the known place (a
// trip with the goal word leave; while it is held the caller yields to it, its end comes back here); else the bounded
// wait at a clear point
constexpr LeaveAnswer LeaveStep(LeaveStepFacts const& facts)
{
    if (facts.cause == LeaveCause::Player)
        return LeavePlayerStep(facts);
    if (facts.taken)
        return {LeaveAct::Done, LeaveEnd::Taken};
    if (facts.ground == Ground::Quiet)
        return {LeaveAct::Done, LeaveEnd::Quiet};
    if (facts.ground != Ground::Deadly &&
        (facts.otherMap || facts.riseYards >= LEAVE_AWAY_YARDS || (facts.walkFailed && facts.walkArrived)))
        return {LeaveAct::Done, LeaveEnd::Away};
    if (facts.sinceRiseSeconds >= LEAVE_BOUND_SECONDS)
        return {LeaveAct::Done, LeaveEnd::Bound};
    if (facts.ground == Ground::Deadly && facts.hearthReady && facts.hearthCasts < LEAVE_HEARTH_TRIES)
        return {facts.castBlocked ? LeaveAct::Hold : LeaveAct::Hearth, LeaveEnd::None};
    // AS15 (AS.30): the leave begins once the layer reports it cannot hold the keep-outs where the bot recovers
    if (facts.recovering && !facts.cannotHold)
        return {LeaveAct::Yield, LeaveEnd::None};
    if (facts.placeKnown && !facts.walkFailed)
        return {LeaveAct::Walk, LeaveEnd::None};
    if (facts.waitSeconds >= LEAVE_WAIT_SECONDS)
        return {LeaveAct::Done, LeaveEnd::WaitEnded};
    return {LeaveAct::Wait, LeaveEnd::None};
}
}  // namespace AwarenessRules

#endif
