/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ORDERSTATE_H
#define _PLAYERBOT_ORDERSTATE_H

#include <cstdint>

// Where a bot's route order stands, and the one function that changes it (MoveOrder). Free of game types
// (tests/order-state-selftest.cpp)
namespace Planner
{
enum class OrderPhase : std::uint8_t
{
    None,           // no order: the route gives the next one
    FarTrip,        // travels to the order's area
    UnderWay,       // walks to the place or works there
    SetAside,       // the bot does something else and comes back
    Leaving,        // the newest plan or a pressing need ends the order
    WaitingForPlan  // arrived in a new area without an order: only a plan for it gives one
};

enum class OrderLeave : std::uint8_t
{
    Stays,
    AtTargetEnd,  // still under way until the creature or object in hand is finished
    Now           // the executor ends the order at its next look
};

// Two phases can hold at once, so the state keeps its parts and Phase() names the one that counts. An order set aside
// can be one to leave: the bot drops it when it comes back. A far goal can have an order under way: a hand-in before
// its trip, or the order at its arrival
struct OrderState
{
    OrderPhase order{OrderPhase::None};  // None, UnderWay, or FarTrip: the trip to the group's far stop
    OrderPhase goal{OrderPhase::None};   // None, or what the goal does without an order: FarTrip, WaitingForPlan
    OrderLeave leave{OrderLeave::Stays};
    bool aside{false};

    constexpr bool HasOrder() const { return order != OrderPhase::None; }
    constexpr bool LeavesNow() const { return leave == OrderLeave::Now; }
    // A far goal arrived: its order may run, and the held route gives nothing until a plan for the new area is taken
    constexpr bool AwaitsPlan() const { return goal == OrderPhase::WaitingForPlan; }

    constexpr OrderPhase Phase() const
    {
        if (!HasOrder())
            return goal;
        if (aside)
            return OrderPhase::SetAside;
        return leave == OrderLeave::Stays ? order : OrderPhase::Leaving;
    }

    constexpr bool operator==(OrderState const& other) const = default;
};

// What happened to the order. Whether a plan keeps or ends it is the caller's judgement (GoalApply::RefreshRoute)
enum class OrderEvent : std::uint8_t
{
    Given,                  // the near route gives an order
    FarGiven,               // a far goal takes its far order
    StopGiven,              // a far goal gives a hand-in before its trip
    TripStarted,            // the trip to the group's far stop
    TripArrived,            // a far goal's trip or the group's; also a far goal that is there without one
    TripFailed,             // a far goal's; the group's failed trip ends its order (Ended)
    TakenAway,              // the bot was taken from the order; also a kept order whose new start was refused
    Broken,                 // a forced option or a pressing need started over the order
    ComeBack,               // the bot returns to an order that still ran, or to one it was to leave
    PlanKeeps,              // a plan was taken: the order goes on, or there is none
    PlanLeaves,             // the plan ends the order now
    PlanLeavesAtTargetEnd,  // the plan ends the order once the target in hand is finished
    TargetFinished,
    Ended,    // the order's own end or its failure
    Dropped,  // given up without an end: danger at its node, a refused start, another map, too many starts;
              // also an order the near route gives again (Given)
    Count
};

// The words of a log line
constexpr char const* OrderPhaseName(OrderPhase phase)
{
    switch (phase)
    {
        case OrderPhase::None:
            return "none";
        case OrderPhase::FarTrip:
            return "far trip";
        case OrderPhase::UnderWay:
            return "under way";
        case OrderPhase::SetAside:
            return "set aside";
        case OrderPhase::Leaving:
            return "leaving";
        case OrderPhase::WaitingForPlan:
            return "waiting for a plan";
    }
    return "?";
}

constexpr char const* OrderEventName(OrderEvent event)
{
    switch (event)
    {
        case OrderEvent::Given:
            return "given";
        case OrderEvent::FarGiven:
            return "far given";
        case OrderEvent::StopGiven:
            return "stop given";
        case OrderEvent::TripStarted:
            return "trip started";
        case OrderEvent::TripArrived:
            return "trip arrived";
        case OrderEvent::TripFailed:
            return "trip failed";
        case OrderEvent::TakenAway:
            return "taken away";
        case OrderEvent::Broken:
            return "broken";
        case OrderEvent::ComeBack:
            return "come back";
        case OrderEvent::PlanKeeps:
            return "plan keeps";
        case OrderEvent::PlanLeaves:
            return "plan leaves";
        case OrderEvent::PlanLeavesAtTargetEnd:
            return "plan leaves at target end";
        case OrderEvent::TargetFinished:
            return "target finished";
        case OrderEvent::Ended:
            return "ended";
        case OrderEvent::Dropped:
            return "dropped";
        case OrderEvent::Count:
            break;
    }
    return "?";
}

// Changes the state by the event. False: the event does not fit, and the state is as before; the caller logs it.
// Another goal's start is no event: its route begins with a new state.
//
//   event                  from                                   to
//   Given                  none                                   under way
//   FarGiven               none                                   far trip
//   StopGiven              far trip (goal)                        under way, far trip behind it
//   TripStarted            the near route's order, not aside      far trip (one to leave: leaving)
//   TripArrived            far goal, whatever its order           under way, a wait for a plan behind it
//                          the near route's order, not aside      under way (one to leave: leaving)
//   TripFailed             far trip (goal), no order              none
//   TakenAway              an order                               set aside
//   Broken                 an order                               leaving (set aside: stays aside, and is one to leave)
//   ComeBack               an order                               as before it was set aside
//                          one to leave now, near route           none
//                          one to leave now, a wait behind it     under way
//   PlanKeeps              any                                    stays, no wait for a plan any more
//   PlanLeaves             an order, no far goal                  leaving, no wait for a plan any more
//   PlanLeavesAtTargetEnd  the same, neither aside nor on a trip  leaving, no wait for a plan any more
//   TargetFinished         an order to leave at the target's end  leaving now
//   Ended, Dropped         an order                               what is behind it, else none
constexpr bool MoveOrder(OrderState& state, OrderEvent event)
{
    bool const farGoal = state.goal == OrderPhase::FarTrip;
    bool const nearRoute = state.goal == OrderPhase::None;
    bool const atWork = state.HasOrder() && !state.aside;
    switch (event)
    {
        case OrderEvent::Given:
            if (state.HasOrder() || !nearRoute)
                return false;
            state.order = OrderPhase::UnderWay;
            return true;
        case OrderEvent::FarGiven:
            if (state.HasOrder() || !nearRoute)
                return false;
            state.goal = OrderPhase::FarTrip;
            return true;
        case OrderEvent::StopGiven:
            if (state.HasOrder() || !farGoal)
                return false;
            state.order = OrderPhase::UnderWay;
            return true;
        case OrderEvent::TripStarted:
            if (!atWork || !nearRoute)
                return false;
            state.order = OrderPhase::FarTrip;
            return true;
        case OrderEvent::TripArrived:
            if (farGoal)
            {
                state = {OrderPhase::UnderWay, OrderPhase::WaitingForPlan};
                return true;
            }
            if (!atWork || !nearRoute)
                return false;
            state.order = OrderPhase::UnderWay;
            return true;
        case OrderEvent::TripFailed:
            if (state.HasOrder() || !farGoal)
                return false;
            state = {};
            return true;
        case OrderEvent::TakenAway:
            if (!state.HasOrder())
                return false;
            state.order = OrderPhase::UnderWay;  // a trip is told again when it starts again
            state.aside = true;
            return true;
        case OrderEvent::Broken:
            if (!state.HasOrder())
                return false;
            state.leave = OrderLeave::Now;
            return true;
        case OrderEvent::ComeBack:
            if (!state.HasOrder())
                return false;
            if (nearRoute && state.leave == OrderLeave::Now)
            {
                state = {};
                return true;
            }
            state.aside = false;
            if (!nearRoute && !farGoal)  // no route has another order for it until the plan
                state.leave = OrderLeave::Stays;
            return true;
        case OrderEvent::PlanKeeps:
        case OrderEvent::PlanLeaves:
        case OrderEvent::PlanLeavesAtTargetEnd:
            if (event != OrderEvent::PlanKeeps && (!state.HasOrder() || farGoal))
                return false;
            if (event == OrderEvent::PlanLeavesAtTargetEnd && (!atWork || state.order == OrderPhase::FarTrip))
                return false;  // only an order at work holds a target
            state.leave = event == OrderEvent::PlanKeeps    ? OrderLeave::Stays
                          : event == OrderEvent::PlanLeaves ? OrderLeave::Now
                                                            : OrderLeave::AtTargetEnd;
            if (!farGoal)
                state.goal = OrderPhase::None;
            return true;
        case OrderEvent::TargetFinished:
            if (state.leave != OrderLeave::AtTargetEnd)
                return false;
            state.leave = OrderLeave::Now;
            return true;
        case OrderEvent::Ended:
        case OrderEvent::Dropped:
            if (!state.HasOrder())
                return false;
            state = {OrderPhase::None, state.goal};
            return true;
        case OrderEvent::Count:
            break;
    }
    return false;
}
}  // namespace Planner

#endif
