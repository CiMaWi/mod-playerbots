/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLACTRULES_H
#define _PLAYERBOT_PULLACTRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "PullRules.h"

// How a found pull is carried out (awareness-supervised INTERFACE.md §5, *Carrying it out*): the bot walks to the place
// where the creature notices it, waits there, goes nearer, and leads it back to where it is fought. One that attacks
// from afar shoots from its place instead (AV7d). Game-free, no allocation, for the selftest
// (tests/pull-act-selftest.cpp). The time is one clock in ms, which may wrap
namespace PullActRules
{
using WayRoundRules::Spot;
using WayRoundRules::Yards;

// Tuning values
constexpr std::uint32_t AGAIN_MS = 2000;  // the plan is asked again on the way
constexpr std::uint32_t SOON_MS = 500;    // ... when it has no answer yet or no longer holds
constexpr std::uint32_t NOTICE_MS = static_cast<std::uint32_t>(PullRules::NOTICE_WAIT_SECONDS * 1000.0f);
constexpr std::uint32_t WAIT_MS = 30000;  // for a gap, all waits of one pull together (AV.56)
constexpr std::uint32_t PULL_MS = static_cast<std::uint32_t>(PullRules::PULL_SECONDS * 1000.0f);  // without the waits
constexpr float MOVED_YARDS = 3.0f;                           // the plan is for the place where the creature stood
constexpr float PASSED_YARDS = 0.5f;                          // a point of the way is passed
constexpr float THERE_YARDS = 1.0f;                           // the notice point and the stand point are reached
constexpr float STRIKES_YARDS = 5.0f;                         // the creature has come up to the bot
constexpr float OPENS_YARDS = PullRules::MELEE_YARDS + 1.0f;  // the bot attacks from here
constexpr std::uint8_t PLACES_TRIED = 2;                      // without a shot that draws, then the pull is left
constexpr float NEARER_YARDS = 5.0f;                          // the second place is this much nearer

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    NoEnd,
    WalksOnOldPlan,
    NeverAskedAgain,
    AsksAtOnce,
    StaysNoticed,
    OthersIgnored,
    NeverNearer,
    WaitsForEver,
    EachWaitItsOwn,
    WaitsUseUpTheTime,
    FightsOnTheWay,
    ShooterWaits,
    ShooterGoesNearer,
    ShootsForEver,
    ShooterClosesUp,
    NotAwaited,
    RimIsNotice,
    RefusedIsFailed,
    WaitedIsUntried,
    MissNotKept,
    VictimWaits
};

#ifdef PULL_ACT_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

enum class Phase : std::uint8_t
{
    None,
    Approach,  // on its way to the notice point
    Waits,     // for a gap
    Noticed,   // at the notice point, to be noticed
    Nearer,    // not noticed there: up to the creature
    Shoots,    // at the place it attacks from
    Back       // noticed: to the stand point
};

enum class End : std::uint8_t
{
    None,
    Fight,   // the creature is where it is fought
    Joined,  // another one fights the bot: the fight judgement has the word
    Left,    // the plan was asked again and there is none any more
    Late,    // PULL_MS are over
    Gone,    // the creature died, runs home or fights somebody else
    Stopped  // the bot may not act: it flees, is dead or carried
};

constexpr char const* Word(End end)
{
    constexpr char const* WORDS[] = {"none", "fight", "joined", "left", "late", "gone", "stopped"};
    return WORDS[static_cast<std::size_t>(end)];
}

// A pull that ended so was no fight: the creature is refused for a while. A bot that was stopped has tried nothing
constexpr bool Failed(End end) { return end == End::Left || end == End::Late || end == End::Gone; }

struct State
{
    Phase phase = Phase::None;
    std::uint64_t id = 0;
    PullRules::Plan plan;
    Spot targetAt;         // where the creature stood when the plan was asked
    std::size_t next = 1;  // the way's point the bot goes to
    std::uint32_t beganMs = 0;
    std::uint32_t askedMs = 0;
    bool open = false;           // the plan asked again is not answered yet
    std::uint32_t waitsMs = 0;   // since when it waits, in Waits
    std::uint32_t waitedMs = 0;  // the waits before
    std::uint32_t thereMs = 0;   // since when the bot stands at the notice point or at the stand point
    bool there = false;
    std::uint8_t missed = 0;  // places it attacked from without drawing the creature
    bool barred = false;      // ... the present plan's is one of them

    bool Runs() const { return phase != Phase::None; }
};

// Whether the bot stands at the end of a way that stops at the rim of the sight
inline bool AtRim(State const& state, Spot const& bot)
{
    return state.phase == Phase::Approach && state.plan.outOfSight && state.plan.way.count &&
           Yards(bot, state.plan.way.points[state.plan.way.count - 1]) <= THERE_YARDS && !Wrong(Mutant::RimIsNotice);
}

struct Facts
{
    std::uint32_t nowMs = 0;
    Spot bot;
    Spot target;
    bool canAct = true;
    bool gone = false;      // the creature is dead, runs home, or fights somebody else
    bool noticed = false;   // it fights the bot
    bool others = false;    // another one does
    bool shot = false;      // the bot's shot is in the air
    bool victim = false;    // the bot attacks it by hand: it is its victim
    bool attentive = true;  // it has a circle; one without notices nobody and is attacked at once
    bool holds = true;      // both places keep their distances from the present circles (PullRules::Keeps)
};

struct Result
{
    End end = End::None;
    Spot aim;  // where the bot goes; its own place: it stands
    bool strikes = false;
};

// All waits of the pull so far
inline std::uint32_t WaitedMs(State const& state, std::uint32_t now)
{
    std::uint32_t const before = Wrong(Mutant::EachWaitItsOwn) ? 0 : state.waitedMs;
    return before + (state.phase == Phase::Waits ? now - state.waitsMs : 0);
}

// Whether the pull that was in this state and ended so at `now` refuses its creature. One that never had a way (its
// first question was refused) has tried nothing, unless its waits are used up: else the call's own refusal stands
// (AV.59)
inline bool Failed(State const& state, End end, std::uint32_t now)
{
    bool const waited = WaitedMs(state, now) >= WAIT_MS && !Wrong(Mutant::WaitedIsUntried);
    bool const untried =
        end == End::Left && state.plan.way.count < 2 && !state.missed && !waited && !Wrong(Mutant::RefusedIsFailed);
    return Failed(end) && !untried;
}

// What the pull has used of PULL_MS
inline std::uint32_t SpentMs(State const& state, std::uint32_t now)
{
    return now - state.beganMs - (Wrong(Mutant::WaitsUseUpTheTime) ? 0 : WaitedMs(state, now));
}

// The range the plan is asked with after a place without a shot: nearer than that place, `least` at the least
inline float NearerShot(float shotYards, float leastYards, float missedYards)
{
    return std::min(shotYards, std::max(leastYards, missedYards - NEARER_YARDS));
}

// How long the bot waits at the stand point for the creature to come up
inline std::uint32_t ComesMs(PullRules::Plan const& plan)
{
    return Wrong(Mutant::NotAwaited) ? 0 : static_cast<std::uint32_t>(plan.comesSeconds * 1000.0f);
}

inline void Begin(State& state, std::uint64_t id, PullRules::Plan const& plan, Spot const& targetAt, std::uint32_t now)
{
    state = State{};
    state.phase = Phase::Approach;
    state.id = id;
    state.plan = plan;
    state.targetAt = targetAt;
    state.beganMs = state.askedMs = state.waitsMs = now;
    if (plan.way.count < 2)
    {
        // Its way is asked first, at the next step that may
        state.phase = Phase::Waits;
        state.askedMs = now - SOON_MS;
    }
}

// One step. ask(plan): one call of PullRules::Find into `plan`, its time spent being SpentMs; false: no call may be
// made now
template <class Ask>
Result Step(State& state, Facts const& f, Ask&& ask)
{
    Result r;
    r.aim = f.bot;
    auto const ends = [&](End end)
    {
        r.end = end;
        r.aim = f.bot;
        state = State{};
        return r;
    };
    auto const goesOn = [&](Phase phase)
    {
        state.waitedMs = WaitedMs(state, f.nowMs);
        state.phase = phase;
    };
    if (!f.canAct)
        return ends(End::Stopped);
    if (f.others && !Wrong(Mutant::OthersIgnored))
        return ends(End::Joined);
    if (f.gone)
        return ends(End::Gone);
    if (f.noticed)
    {
        if (state.phase != Phase::Back)
        {
            goesOn(Phase::Back);
            state.there = false;
            state.thereMs = f.nowMs;
        }
        if (Wrong(Mutant::FightsOnTheWay))
            return ends(End::Fight);
        r.aim = Wrong(Mutant::StaysNoticed) ? f.bot : state.plan.stand;
        state.there = state.there || Yards(f.bot, state.plan.stand) <= THERE_YARDS;
        if (!state.there)
            state.thereMs = f.nowMs;
        else if (Yards(f.bot, f.target) <= STRIKES_YARDS || f.nowMs - state.thereMs >= ComesMs(state.plan))
            return ends(End::Fight);
        // A way back that does not end is the fight's
        return SpentMs(state, f.nowMs) >= 2 * PULL_MS && !Wrong(Mutant::NoEnd) ? ends(End::Fight) : r;
    }
    if (state.phase == Phase::Back)
        return ends(End::Gone);
    if (SpentMs(state, f.nowMs) >= PULL_MS && !Wrong(Mutant::NoEnd))
        return ends(End::Late);

    if (state.phase == Phase::Shoots)
    {
        // The first shot flies
        if (f.shot)
            return r;
        // A bot that attacks from afar by its role has the creature as its victim while its casts fly
        if (f.victim && state.plan.comesSeconds <= 0.0f)
            return r;
        // One that comes to fight by hand has no shot out and has the creature: the fight's from here
        if (f.victim && !Wrong(Mutant::VictimWaits))
            return ends(End::Fight);
    }
    // No shot from there drew it (the door refuses it: out of range or sight)
    bool const misses =
        state.phase == Phase::Shoots && f.nowMs - state.thereMs >= NOTICE_MS && !Wrong(Mutant::ShootsForEver);
    if (misses && !state.barred)
    {
        state.barred = true;
        if (!Wrong(Mutant::MissNotKept))
            ++state.missed;
        if (state.missed >= PLACES_TRIED)
            return ends(End::Left);
    }
    // The plan is for another place, or another creature has come too near to it: the bot stands until it is asked
    // again
    bool const stale =
        misses || ((Yards(f.target, state.targetAt) > MOVED_YARDS || !f.holds) && !Wrong(Mutant::WalksOnOldPlan));
    bool const waits = state.phase == Phase::Waits;
    bool const again = state.phase == Phase::Approach || waits || state.open || stale;
    std::uint32_t const after = state.open || waits || stale || AtRim(state, f.bot) ? SOON_MS : AGAIN_MS;
    bool const due = f.nowMs - state.askedMs >= after || Wrong(Mutant::AsksAtOnce);
    bool found = false;
    PullRules::Plan plan;
    if (again && due && !Wrong(Mutant::NeverAskedAgain) && ask(plan))
    {
        found = plan.Found();
        state.askedMs = f.nowMs;
        state.open = plan.why == PullRules::NoPull::NotYet;
        if (found)
        {
            goesOn(Phase::Approach);
            state.barred = false;
            state.plan = plan;
            state.targetAt = f.target;
            state.next = 1;
        }
        else if (!state.open)
        {
            if (!waits)
                state.waitsMs = f.nowMs;
            state.phase = Phase::Waits;
            if (!plan.wait)
                return ends(End::Left);
        }
    }
    // Also while no call is answered
    if (state.phase == Phase::Waits && WaitedMs(state, f.nowMs) >= WAIT_MS && !Wrong(Mutant::WaitsForEver))
        return ends(End::Left);
    if ((stale && !found) || state.phase == Phase::Waits)
        return r;

    if (state.phase == Phase::Approach)
    {
        auto const& way = state.plan.way;
        while (state.next + 1 < way.count && Yards(f.bot, way.points[state.next]) <= PASSED_YARDS)
            ++state.next;
        if (state.next < way.count &&
            Yards(f.bot, way.points[state.next]) > (state.next + 1 < way.count ? PASSED_YARDS : THERE_YARDS))
        {
            r.aim = way.points[state.next];
            return r;
        }
        // The rim of the sight is no notice point: the bot stays on its way and the plan is due at once
        if (state.plan.outOfSight && !Wrong(Mutant::RimIsNotice))
            return r;
        state.phase = state.plan.shoots && !Wrong(Mutant::ShooterWaits) ? Phase::Shoots : Phase::Noticed;
        state.thereMs = f.nowMs;
    }
    if (state.phase == Phase::Shoots && !Wrong(Mutant::ShooterGoesNearer))
    {
        // It stands where it is: a step to its place would break the shot
        r.aim = Wrong(Mutant::ShooterClosesUp) ? state.plan.open : f.bot;
        r.strikes = true;
        return r;
    }
    if (state.phase == Phase::Noticed)
    {
        if ((f.attentive && f.nowMs - state.thereMs < NOTICE_MS) || Wrong(Mutant::NeverNearer))
        {
            r.aim = state.plan.open;
            return r;
        }
        state.phase = Phase::Nearer;
    }
    float const yards = Yards(f.bot, f.target);
    r.strikes = yards <= OPENS_YARDS;
    if (yards > PullRules::MELEE_YARDS)
        r.aim = WayRoundRules::Between(f.target, f.bot, PullRules::MELEE_YARDS / yards);
    return r;
}
}  // namespace PullActRules

#endif
