/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PULLBUDGETRULES_H
#define _PLAYERBOT_PULLBUDGETRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "PullRules.h"

// When a bot looks for a pull, and what it keeps of the answers (awareness-supervised INTERFACE.md §5, AV.53). One of
// these a bot, whoever asks. Game-free, no allocation, for the selftest (tests/pull-budget-selftest.cpp). Every time is
// one clock in ms, which stands within one update of the bot and may wrap
namespace PullBudgetRules
{
using WayRoundRules::Spot;
using WayRoundRules::Yards;

// Tuning values
constexpr std::uint32_t CALL_MS = 500;  // between two calls
constexpr std::uint32_t REFUSED_MS = 10000;
constexpr std::uint32_t REFUSED_MOVING_MS = 2000;   // the reason is a creature that moves
constexpr std::uint32_t REFUSED_FAILED_MS = 60000;  // a pull of it ended without a fight
constexpr std::uint32_t STAND_MS = 2500;            // a bot stands no longer for one plan
constexpr std::uint32_t FLOOR_MS = 10000;           // the floor is freed this long after the last call
constexpr float MOVED_YARDS = 3.0f;                 // the target is where it was asked about

constexpr std::size_t KEPT_MAX = WayRoundRules::CIRCLES_MAX;

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    CallsAtOnce,
    CallsBesideTheWay,
    RefusedForEver,
    MovingRefusedLong,
    PlanOfAnotherPlace,
    PlanNotRead,
    OthersWhileOpen,
    WalksOn,
    StandsOn,
    FarthestFirst,
    TriedGoesAlong,
    UnaskedIsRefused,
    FailedRefusedShort,
    FailedForgotten
};

#ifdef PULL_BUDGET_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

// The answer to one plan's calls
struct Kept
{
    std::uint64_t id = 0;
    std::uint32_t atMs = 0;
    Spot at;  // where the target stood
    PullRules::NoPull why = PullRules::NoPull::Unknown;
    bool moves = false;  // what is in the way
    bool shoots = false;
    Spot open;
    Spot stand;
    float healthLost = 0.0f;  // AwarenessRules::TargetAnswer's, of the fight at `stand`
};

enum class Said : std::uint8_t
{
    Unasked,
    Open,  // its plan is begun and not answered
    Found,
    Refused
};

struct Budget
{
    std::array<Kept, KEPT_MAX> kept{};
    std::size_t keptCount = 0;
    bool called = false;
    std::uint32_t calledMs = 0;
    bool wayAsked = false;
    std::uint32_t wayMs = 0;
    // The plan begun and not answered; 0: none
    std::uint64_t openId = 0;
    Spot openAt;
    std::uint32_t openMs = 0;
    std::uint8_t openCalls = 0;
    PullRules::Tried tried;
};

// The walk asked its way in this step
inline void NoteWay(Budget& budget, std::uint32_t now)
{
    budget.wayAsked = true;
    budget.wayMs = now;
}

// What is known of a pull of this creature, which stands at `at`. holds(kept): both places of the plan still keep their
// distances from the circles now. `kept` gets the answer for Found and Refused
template <class Holds>
Said Read(Budget const& budget, std::uint64_t id, Spot const& at, std::uint32_t now, Holds&& holds,
          Kept const** kept = nullptr)
{
    if (budget.openId == id)
        return Said::Open;
    auto const end = budget.kept.begin() + static_cast<std::ptrdiff_t>(budget.keptCount);
    auto const one = std::find_if(budget.kept.begin(), end, [id](Kept const& each) { return each.id == id; });
    if (one == end)
        return Wrong(Mutant::UnaskedIsRefused) ? Said::Refused : Said::Unasked;
    if (kept)
        *kept = &*one;
    if (one->why == PullRules::NoPull::None)
        return (Yards(one->at, at) <= MOVED_YARDS || Wrong(Mutant::PlanOfAnotherPlace)) &&
                       (holds(*one) || Wrong(Mutant::PlanNotRead))
                   ? Said::Found
                   : Said::Unasked;
    std::uint32_t const keeps = one->why == PullRules::NoPull::Failed && !Wrong(Mutant::FailedRefusedShort)
                                    ? REFUSED_FAILED_MS
                                : one->moves && !Wrong(Mutant::MovingRefusedLong) ? REFUSED_MOVING_MS
                                                                                  : REFUSED_MS;
    return now - one->atMs < keeps || Wrong(Mutant::RefusedForEver) ? Said::Refused : Said::Unasked;
}

// Whether a call about this creature may be made now
inline bool MayCall(Budget const& budget, std::uint64_t id, std::uint32_t now)
{
    if (budget.openId && budget.openId != id && !Wrong(Mutant::OthersWhileOpen))
        return false;
    if (budget.wayAsked && budget.wayMs == now && !Wrong(Mutant::CallsBesideTheWay))
        return false;
    return !budget.called || now - budget.calledMs >= CALL_MS || Wrong(Mutant::CallsAtOnce);
}

// One creature a walk would ask about
struct Wish
{
    std::uint64_t id = 0;
    float yards = 0.0f;  // from the bot
};

// The one that gets the walk's next call: the nearest; 0: none
inline std::uint64_t Next(std::span<Wish const> wishes)
{
    Wish const* next = nullptr;
    for (Wish const& wish : wishes)
        if (!next || (wish.yards < next->yards) != Wrong(Mutant::FarthestFirst))
            next = &wish;
    return next ? next->id : 0;
}

// A call is made: what the calls before have tried, for PullRules::Find
inline PullRules::Tried& Call(Budget& budget, std::uint64_t id, Spot const& at, std::uint32_t now)
{
    if (budget.openId != id)
    {
        budget.openId = id;
        budget.openMs = now;
        budget.openCalls = 0;
        budget.openAt = at;
        budget.tried = {};
    }
    else if (Yards(budget.openAt, at) > MOVED_YARDS && !Wrong(Mutant::TriedGoesAlong))
    {
        // The directions tried were those of the place before
        budget.openAt = at;
        budget.tried = {};
    }
    budget.called = true;
    budget.calledMs = now;
    ++budget.openCalls;
    return budget.tried;
}

inline void Keep(Budget& budget, Kept const& answer)
{
    auto const end = budget.kept.begin() + static_cast<std::ptrdiff_t>(budget.keptCount);
    auto one = std::find_if(budget.kept.begin(), end, [&](Kept const& each) { return each.id == answer.id; });
    if (one == end && budget.keptCount < budget.kept.size())
        ++budget.keptCount;
    else if (one == end)
        one = std::max_element(budget.kept.begin(), end, [&](Kept const& a, Kept const& b)
                               { return answer.atMs - a.atMs < answer.atMs - b.atMs; });
    *one = answer;
}

// The call's answer. A plan that is not answered yet stays open
inline void Answered(Budget& budget, PullRules::Plan const& plan, std::uint32_t now, float healthLost = 0.0f)
{
    if (plan.why == PullRules::NoPull::NotYet)
        return;
    Keep(budget,
         {budget.openId, now, budget.openAt, plan.why, plan.wait, plan.shoots, plan.open, plan.stand, healthLost});
    budget.openId = 0;
}

// The plan is given up: the bot fights, or the creature is gone
inline void Drop(Budget& budget) { budget.openId = 0; }

// A pull of it was begun and ended without a fight: whoever asks is refused for a while, so nobody tries it again and
// again
inline void Fail(Budget& budget, std::uint64_t id, Spot const& at, std::uint32_t now)
{
    if (budget.openId == id)
        budget.openId = 0;
    Kept failed;
    failed.id = id;
    failed.atMs = now;
    failed.at = at;
    failed.why = PullRules::NoPull::Failed;
    Keep(budget, failed);
}

// Whether the bot stands until its plan is answered. 5 yd before a circle one that walks on is noticed between two
// calls
inline bool Stands(Budget const& budget, std::uint32_t now)
{
    return budget.openId && !Wrong(Mutant::WalksOn) && (now - budget.openMs < STAND_MS || Wrong(Mutant::StandsOn));
}

// At each update while a plan is open: one that has taken too long is refused with what it has tried. True: refused
inline bool Expire(Budget& budget, std::uint32_t now)
{
    if (!budget.openId || now - budget.openMs < STAND_MS || Wrong(Mutant::StandsOn))
        return false;
    PullRules::Plan plan;
    plan.why = budget.tried.why;
    plan.wait = budget.tried.wait;
    Answered(budget, plan, now);
    return true;
}

// No plan is open and no call was made for a while: the floor may go
inline bool Idle(Budget const& budget, std::uint32_t now)
{
    return !budget.openId && (!budget.called || now - budget.calledMs >= FLOOR_MS);
}

// ... and all that is kept with it, but for a pull that failed lately
inline bool Forgets(Budget const& budget, std::uint32_t now)
{
    auto const end = budget.kept.begin() + static_cast<std::ptrdiff_t>(budget.keptCount);
    return Idle(budget, now) &&
           (Wrong(Mutant::FailedForgotten) ||
            std::none_of(budget.kept.begin(), end, [now](Kept const& one)
                         { return one.why == PullRules::NoPull::Failed && now - one.atMs < REFUSED_FAILED_MS; }));
}
}  // namespace PullBudgetRules

#endif
