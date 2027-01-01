/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The door's rules (src/Mgr/Move/BotMotionRules.h) against a small copy of the core's motion master, which numbers each
// order, reuses the memory of an ended one and launches new splines for a running one. Hand-made cases first, then
// random streams of orders, stops, turns, foreign moves and fears, in which the copy knows how each order truly ended.
// Then the fight's step over the record. Its invariant: while no other code moves or stops the bot, an order of the
// layer or the fight's path is never another's and nothing pauses; an action's move that starts and each stop by other
// code pause once, from their time; nothing from before the fight pauses. The wait for the last move has an invariant
// too: an unchanged order given again while it runs launches nothing; a hold keeps every order of its priority or a
// lower one until its time, across the clock's wrap; else an equal order waits only for a walk that moves. Then wrong
// rules, each caught.

#define BOT_MOTION_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <random>
#include <string_view>

#include "BotMotionRules.h"
#include "MovementPriority.h"
#include "SteeringRanks.h"

namespace
{
namespace BM = BotMotionRules;
using BM::Answer;
using BM::End;
using BM::LayerHold;
using BM::Order;
using BM::Owner;
using BM::Place;
using BM::Word;
using Steering::Raw;
using Steering::Source;

constexpr auto WANDER = MovementPriority::MOVEMENT_WANDER;
constexpr auto NORMAL = MovementPriority::MOVEMENT_NORMAL;
constexpr auto COMBAT = MovementPriority::MOVEMENT_COMBAT;
constexpr auto FORCED = MovementPriority::MOVEMENT_FORCED;

long passed = 0;
long failed = 0;
bool quiet = false;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    if (!quiet && failed < 20)
        std::printf("FAILED: %s\n", what);
    ++failed;
}

// The core's motion master as the rules see it: one number for each order given, the idle movement's too
struct Engine
{
    std::uint32_t lastNumber = 1;
    std::uint32_t idle = 1;
    std::uint32_t active = 0;
    std::uint32_t controlled = 0;
    std::uint32_t spline = 0;
    bool splineRuns = false;
    std::uint32_t leftMs = 0;
    Place splineEnd;
    float velocity = 7.0f;
    float beyond = 0.0f;
    bool walks = false;
    bool arc = false;
    Place place;

    void Spline()
    {
        ++spline;
        splineRuns = true;
    }

    std::uint32_t Give()
    {
        active = ++lastNumber;
        if (!controlled)
            Spline();
        return active;
    }

    std::uint32_t GiveControlled()
    {
        controlled = ++lastNumber;
        Spline();
        return controlled;
    }

    void EndActive()
    {
        active = 0;
        splineRuns = false;
    }

    void EndControlled()
    {
        controlled = 0;
        splineRuns = false;
        if (active)
            Spline();  // the order below goes on with a new spline
    }
};

// The door as CN28b2 builds it: look, decide, do, note
struct Door
{
    Engine engine;
    BM::MoveRecord record;
    BM::Hold hold;
    LayerHold layer = LayerHold::None;
    std::uint32_t nowMs = 1000;
    bool watched = false;

    BM::Look Look() const
    {
        BM::Look look;
        look.running = engine.controlled ? engine.controlled : engine.active ? engine.active : engine.idle;
        look.slot = BM::InControlledSlot(record.asked) ? engine.controlled : engine.active;
        look.controlled = engine.controlled;
        look.arc = engine.arc;
        look.spline = engine.spline;
        look.splineRuns = engine.splineRuns;
        look.leftMs = engine.leftMs;
        look.splineEnd = engine.splineEnd;
        look.velocity = engine.velocity;
        look.beyond = engine.beyond;
        look.walks = engine.walks;
        look.place = engine.place;
        look.layer = layer;
        return look;
    }

    Answer Ask(Order const& order, std::string_view name = "test")
    {
        BM::Look const look = Look();
        Answer const answer = BM::Decide(record, order, look, hold, nowMs);
        BM::Launch launch{0, 0, nowMs};
        if (order.word == Word::Stop)
            BM::Note(record, order, name, answer, look, launch);
        if (answer == Answer::Made)
        {
            if (order.word == Word::Stop)
                engine.EndActive();
            else if (order.owner == Owner::Glide)
                engine.Spline();
            else
                launch.order = BM::InControlledSlot(order) ? engine.GiveControlled() : engine.Give();
            launch.spline = engine.spline;
        }
        if (order.word != Word::Stop)
            BM::Note(record, order, name, answer, look, launch);
        watched = watched || BM::ArmsWatch(order.word, answer);
        return answer;
    }

    void Turn(Owner owner = Owner::Action)
    {
        Order order;
        order.owner = owner;
        order.word = Word::Turn;
        BM::Note(record, order, "face", Answer::Made, Look(), BM::Launch{0, engine.spline, nowMs});
        watched = watched || BM::ArmsWatch(Word::Turn, Answer::Made);
    }

    End Settle()
    {
        BM::Settle(record, Look());
        return record.end;
    }
};

Order Walk(float x, MovementPriority priority = NORMAL, Raw kind = Raw::Order)
{
    Order order;
    order.owner = Owner::Action;
    order.word = Word::Move;
    order.kind = kind;
    order.place = Place{x, 0.0f, 0.0f};
    order.priority = priority;
    return order;
}

Order Steers(Source source, float x)
{
    Order order = Walk(x);
    order.owner = Owner::Layer;
    order.source = Steering::SourceValue(source);
    return order;
}

Order StopBy(Owner owner, Source source = Source::Test)
{
    Order order;
    order.owner = owner;
    order.source = owner == Owner::Layer ? Steering::SourceValue(source) : 0;
    order.word = Word::Stop;
    return order;
}

Order Unit(Word word, std::uint64_t target, float distance, float angle)
{
    Order order = Walk(0.0f, NORMAL, Raw::Own);
    order.word = word;
    order.target = target;
    order.distance = distance;
    order.angle = angle;
    return order;
}

// ---- By hand ----

void Identity()
{
    Door door;
    Check(door.Settle() == End::None, "a bot without an order has no end");
    Check(!BM::OwnRuns(door.record, door.Look()), "nothing recorded, nothing of its own runs");
    Check(door.Ask(Walk(30.0f), "a name that is longer than the record's thirty-two letters") == Answer::Made, "made");
    Check(std::string_view(door.record.name.data()) == "a name that is longer than the ", "the name is cut");
    std::uint32_t const first = door.record.order;
    Check(first == door.engine.active && !door.record.spline, "the record holds the slot's number, no spline id");

    door.engine.Spline();
    Check(BM::OwnRuns(door.record, door.Look()), "a new spline of the same order is the same order");
    Check(door.Ask(Walk(30.0f)) == Answer::StillRuns, "the same order still runs after a new spline");
    Check(door.Ask(Walk(31.0f)) == Answer::Made, "another place is another order");
    Check(door.record.order == door.engine.active && door.record.order != first, "each order made renews the number");

    door.engine.Give();  // foreign, in the memory of the last one
    Check(!BM::OwnRuns(door.record, door.Look()), "a foreign order in the slot is not the bot's own");
    Check(door.Settle() == End::Replaced, "a foreign order replaces");
    Check(door.Ask(Walk(31.0f)) == Answer::Made, "the replaced order does not still run");

    Door units;
    units.Ask(Unit(Word::Follow, 7, 3.0f, 1.0f));
    Check(units.Ask(Unit(Word::Follow, 7, 3.0f, 1.0f)) == Answer::StillRuns, "the same follow");
    Check(units.Ask(Unit(Word::Follow, 7, 3.0f, 2.0f)) == Answer::Made, "another angle");
    Check(units.Ask(Unit(Word::Follow, 7, 4.0f, 2.0f)) == Answer::Made, "another distance");
    Check(units.Ask(Unit(Word::Follow, 8, 4.0f, 2.0f)) == Answer::Made, "another unit");
    Check(units.Ask(Unit(Word::Chase, 8, 4.0f, 2.0f)) == Answer::Made, "a chase is not a follow");

    Door glides;
    Order glide = Walk(10.0f);
    glide.owner = Owner::Glide;
    glides.Ask(glide);
    Check(!glides.record.order && glides.record.spline == glides.engine.spline, "a bare spline is known by its id");
    Check(glides.Settle() == End::Runs && glides.Ask(glide) == Answer::StillRuns, "a bare spline runs");
    glides.engine.splineRuns = false;
    Check(glides.Settle() == End::EndedShort, "a bare spline that is over does not run");
    glides.Ask(glide);
    glides.engine.Spline();
    glides.engine.place = glide.place;
    Check(glides.Settle() == End::Arrived, "a bare spline ends with its id");

    glides.engine.place = Place{};
    glides.Ask(glide);
    glides.engine.Spline();
    Check(glides.Settle() == End::Replaced, "another spline that runs took the bare spline's place");
    glides.engine.EndActive();
    glides.Ask(glide);
    glides.engine.Give();
    glides.engine.splineRuns = false;
    Check(glides.Settle() == End::Replaced, "an order in the slot took the bare spline's place");

    BM::MoveRecord walked;
    BM::Note(walked, Walk(30.0f), "walk", Answer::Made, BM::Look{}, BM::Launch{7, 0, 1000});
    BM::Look there;
    there.place = Place{30.0f, 0.0f, 0.0f};
    there.otherMap = true;
    Check(BM::EndOf(walked, there) == End::EndedShort, "the target's place on another map is not the target");
}

void Ends()
{
    {
        Door door;
        door.Ask(Walk(30.0f));
        door.engine.place = Place{30.5f, 0.0f, 1.0f};
        door.engine.EndActive();
        Check(door.Settle() == End::Arrived, "ended at its target: arrived");
        door.engine.place = Place{};
        Check(door.Settle() == End::Arrived, "an end stays when the bot goes on");
        door.engine.Give();
        Check(door.Settle() == End::Arrived, "an end stays when another order comes");
    }
    {
        Door door;
        door.Ask(Walk(30.0f));
        door.engine.place = Place{20.0f, 0.0f, 0.0f};
        door.engine.EndActive();
        Check(door.Settle() == End::EndedShort, "ended off its target: short, whoever ordered it");
        Check(door.record.stopOwner == Owner::None, "an end by itself has no stopper");
    }
    {
        Door door;
        door.Ask(Walk(30.0f));
        door.engine.place = Place{30.0f, 0.0f, 9.0f};
        door.engine.EndActive();
        Check(door.Settle() == End::EndedShort, "one floor above the target is not there");
    }
    {
        Door door;
        Order order = Walk(30.0f);
        order.distance = 5.0f;
        door.Ask(order);
        door.engine.place = Place{26.0f, 0.0f, 0.0f};
        door.engine.EndActive();
        Check(door.Settle() == End::Arrived, "within the distance asked for: arrived");
    }
    {
        Door door;
        door.Ask(Walk(30.0f));
        Check(door.Ask(StopBy(Owner::Layer, Source::Flight)) == Answer::Made, "the flight stops an action's walk");
        Check(door.Settle() == End::Stopped, "a stop through the door ends the order");
        Check(door.record.stopOwner == Owner::Layer &&
                  door.record.stopSource == Steering::SourceValue(Source::Flight) &&
                  door.record.asked.owner == Owner::Action,
              "the stopper is noted beside the owner");
        door.Ask(Walk(40.0f));
        Check(door.record.stopOwner == Owner::None && door.Settle() == End::Runs, "a new order has no stopper");
    }
    {
        Door door;
        door.Ask(Walk(30.0f));
        door.engine.EndActive();
        door.Ask(StopBy(Owner::Action));
        Check(door.Settle() == End::EndedShort, "a stop after the end did not end the order");
    }
    {
        Door door;
        door.Ask(Unit(Word::Follow, 7, 3.0f, 0.0f));
        door.engine.EndActive();
        Check(door.Settle() == End::EndedShort, "a follow has no place to arrive at");
    }
    {
        Door door;
        door.Ask(Walk(30.0f));
        door.engine.GiveControlled();
        Check(door.Settle() == End::Runs && !BM::OwnRuns(door.record, door.Look()),
              "below a fear the order waits: not ended, not running");
        door.engine.EndControlled();
        Check(door.Settle() == End::Runs && BM::OwnRuns(door.record, door.Look()), "after the fear it runs on");
    }
}

void TurnsAndRepeats()
{
    Door door;
    door.Ask(Walk(30.0f));
    BM::MoveRecord const before = door.record;
    door.Turn(Owner::Layer);
    Check(door.record.stopOwner == Owner::None && door.record.asked.owner == Owner::Action, "a turn stops nothing");
    door.engine.EndActive();
    Check(door.Settle() == End::EndedShort, "a walk that ends after a turn ended by itself");

    auto const same = [&door, &before]
    {
        return door.record.order == before.order && door.record.atMs == before.atMs &&
               door.record.asked.priority == before.asked.priority && door.record.asked.owner == before.asked.owner &&
               door.record.asked.place.x == before.asked.place.x;
    };
    door = Door{};
    door.Ask(Walk(30.0f));
    door.nowMs += 500;
    Order again = Walk(30.0f, COMBAT);
    Check(door.Ask(again) == Answer::StillRuns && same(), "a repeated order does not stamp the record");
    Check(door.Ask(Walk(50.0f, WANDER)) == Answer::Refused && same(), "a refused order does not stamp the record");
    door.hold = BM::Hold{door.nowMs, 300, COMBAT};
    Check(door.Ask(Walk(50.0f)) == Answer::Held && same(), "a held order does not stamp the record");
}

// Unit::StopMoving leaves the order in its slot until the motion master's next update
void AfterAStop()
{
    Door door;
    door.Ask(Walk(30.0f, FORCED));
    std::uint32_t const first = door.engine.active;
    door.Ask(StopBy(Owner::Action));
    door.engine.active = first;
    Check(door.Settle() == End::Runs, "a stopped order leaves its slot with the core's next update");
    Door lower = door;
    Check(door.Ask(Walk(30.0f, FORCED)) == Answer::Made && door.record.order != first,
          "the same order after a stop is a new one");
    lower.engine.splineRuns = true;
    BM::Look look = lower.Look();
    BM::Settle(lower.record, look);
    Check(BM::WasStopped(lower.record), "a turn after the stop does not make the order go on");
    Door again = lower;
    look.walks = true;
    BM::Settle(again.record, look);
    Check(!BM::WasStopped(again.record) && BM::StillRuns(again.record, Walk(30.0f, FORCED), look),
          "an order that walks again after a stop runs");
    Check(lower.Ask(Walk(9.0f, WANDER)) == Answer::Made, "a stopped order keeps nobody waiting");
}

void HigherRepeats()
{
    Door door;
    door.Ask(Steers(Source::Fight, 30.0f));
    Check(door.Ask(Walk(30.0f, WANDER)) == Answer::Made, "an action's order to the footwork's place is its own");
    Check(door.Ask(Steers(Source::Fight, 9.0f)) == Answer::Refused, "... so the footwork waits for it");
    Check(door.Ask(Steers(Source::Fight, 30.0f)) == Answer::StillRuns, "the footwork's repeat takes nothing over");
    Check(door.record.asked.owner == Owner::Action, "... and the action keeps its order");
    Check(door.Ask(Steers(Source::Flight, 30.0f)) == Answer::Made, "the flight to an action's place is its own");
    Check(door.Ask(Walk(9.0f, FORCED)) == Answer::Refused, "... so no action replaces it");
}

void Precedence()
{
    struct Row
    {
        Order runs;
        Order asks;
        Answer answer;
        char const* what;
    };
    Order test = Walk(9.0f);
    test.owner = Owner::Test;
    Row const rows[] = {
        {Walk(1.0f, NORMAL), Walk(9.0f, WANDER), Answer::Refused, "a lower priority waits"},
        {Walk(1.0f, FORCED), Walk(9.0f, COMBAT), Answer::Refused, "combat waits for a forced move"},
        {Walk(1.0f, NORMAL), Walk(9.0f, NORMAL), Answer::Made, "an equal priority replaces"},
        {Walk(1.0f, COMBAT), Walk(9.0f, FORCED), Answer::Made, "a higher priority replaces"},
        {Walk(1.0f, FORCED), StopBy(Owner::Action), Answer::Made, "an action's stop has no priority"},
        {Walk(1.0f, FORCED), Steers(Source::Flight, 9.0f), Answer::Made, "the flight goes before any action"},
        {Walk(1.0f, FORCED), Steers(Source::Recover, 9.0f), Answer::Made, "the recovery goes before any action"},
        {Walk(1.0f, FORCED), Steers(Source::Walk, 9.0f), Answer::Made, "the way round goes before any action"},
        {Walk(1.0f, FORCED), Steers(Source::Test, 9.0f), Answer::Made, "the layer's test goes before any action"},
        {Walk(1.0f, FORCED), test, Answer::Made, "a scenario's order goes before any action"},
        {Walk(1.0f, WANDER), Steers(Source::Fight, 9.0f), Answer::Refused, "the fight's place waits for an action"},
        {Walk(1.0f, WANDER), Steers(Source::Shift, 9.0f), Answer::Refused, "the shift waits for an action"},
        {Walk(1.0f, WANDER), Steers(Source::Stand, 9.0f), Answer::Refused, "the stand waits for an action"},
        {Walk(1.0f, WANDER), StopBy(Owner::Layer, Source::Fight), Answer::Refused, "so does the footwork's stop"},
        {Steers(Source::Fight, 1.0f), Walk(9.0f, WANDER), Answer::Made, "any action replaces the footwork"},
        {Steers(Source::Fight, 1.0f), Steers(Source::Stand, 9.0f), Answer::Made, "the footwork replaces its own"},
        {Steers(Source::Flight, 1.0f), Walk(9.0f, FORCED), Answer::Refused, "no action replaces the flight"},
        {Steers(Source::Flight, 1.0f), StopBy(Owner::Action), Answer::Refused, "no action stops the flight"},
        {Steers(Source::Flight, 1.0f), Steers(Source::Fight, 9.0f), Answer::Refused, "nor does the footwork"},
        {Steers(Source::Walk, 1.0f), Steers(Source::Flight, 9.0f), Answer::Made, "the layer settles its own"},
    };
    for (Row const& row : rows)
    {
        Door door;
        door.Ask(row.runs);
        Check(door.Ask(row.asks) == row.answer, row.what);

        Door ended;
        ended.Ask(row.runs);
        ended.engine.EndActive();
        Check(ended.Ask(row.asks) == Answer::Made, "an order that ended keeps nobody waiting");

        Door feared;
        feared.Ask(row.runs);
        feared.engine.GiveControlled();
        Check(feared.Ask(row.asks) == Answer::Refused, "nobody moves a bot under the engine's control");
    }

    Door jumps;
    Order jump = Walk(20.0f, COMBAT);
    jump.word = Word::Jump;
    Check(jumps.Ask(jump) == Answer::Made && jumps.Settle() == End::Runs, "a jump runs in the controlled slot");
    Check(jumps.Ask(jump) == Answer::StillRuns, "the bot's own jump is not the engine's control");
    jumps.engine.GiveControlled();
    Check(jumps.Ask(jump) == Answer::Refused && jumps.Settle() == End::Replaced, "a knockback replaces the jump");

    Door nearMove;
    Order walks = jump;
    walks.walksFirst = true;
    Check(nearMove.Ask(walks) == Answer::Made && nearMove.record.order == nearMove.engine.active &&
              nearMove.Settle() == End::Runs,
          "a near move runs in the active slot");
    nearMove.engine.GiveControlled();
    Check(nearMove.Settle() == End::Runs && !BM::OwnRuns(nearMove.record, nearMove.Look()), "... waits below a fear");
    nearMove.engine.arc = true;
    Check(nearMove.Settle() == End::Runs && BM::OwnRuns(nearMove.record, nearMove.Look()), "... and runs in its arc");
    BM::Look const flies = nearMove.Look();
    Check(BM::WaitsForLast(nearMove.record, nearMove.hold, NORMAL, flies, nearMove.nowMs),
          "an equal order waits for the landing");
    nearMove.engine.arc = false;
    nearMove.engine.EndControlled();
    nearMove.engine.EndActive();
    nearMove.engine.place = walks.place;
    Check(nearMove.Settle() == End::Arrived, "... and arrives at its landing");
    Check(!BM::SameOrder(jump, walks), "a jump from where the bot stands is another order");
    Order const made = BM::NearMoveOrder(Owner::Action, walks.place, FORCED);
    Check(made.word == Word::Jump && made.walksFirst && !BM::InControlledSlot(made) && made.priority == FORCED,
          "a near move is a jump of the active slot");

    Door crosses;
    crosses.Ask(Walk(30.0f));
    crosses.engine.GiveControlled();
    crosses.engine.arc = true;
    Check(BM::OwnRuns(crosses.record, crosses.Look()) && crosses.Settle() == End::Runs,
          "a walk runs on in the arc over a connection of its way");
    crosses.engine.Give();
    Check(!BM::OwnRuns(crosses.record, crosses.Look()) && crosses.Settle() == End::Replaced,
          "... until another order takes its slot");
}

void HoldsAndLayer()
{
    Door door;
    door.nowMs = 0xFFFFFFF0u;  // the clock wraps within the hold
    door.hold = BM::Hold{door.nowMs, 1000, COMBAT};
    door.nowMs += 500;
    Check(door.Ask(Walk(9.0f, NORMAL)) == Answer::Held, "a hold keeps a lower order");
    Check(door.Ask(Walk(9.0f, COMBAT)) == Answer::Held, "a hold keeps an equal order");
    Check(door.Ask(StopBy(Owner::Action)) == Answer::Made, "a hold keeps no stop");
    Check(door.Ask(Steers(Source::Fight, 9.0f)) == Answer::Made, "a hold does not pause the footwork");
    Check(door.Ask(Walk(8.0f, FORCED)) == Answer::Made, "a hold gives way to a higher order");
    door.nowMs += 500;
    door.engine.EndActive();
    Check(door.Ask(Walk(9.0f, WANDER)) == Answer::Made, "a hold ends with its time");

    Door layer;
    layer.layer = LayerHold::Full;
    Check(layer.Ask(Walk(9.0f, FORCED)) == Answer::Refused, "the layer holds a standing bot against an order");
    Check(layer.Ask(StopBy(Owner::Action)) == Answer::Refused, "... and against a stop");
    Check(layer.Ask(Steers(Source::Fight, 9.0f)) == Answer::Refused, "... and against the footwork");
    Check(layer.Ask(Steers(Source::Recover, 9.0f)) == Answer::Made, "... and moves it itself");

    Door hides;
    hides.layer = LayerHold::Hide;
    Check(hides.Ask(Walk(9.0f, FORCED, Raw::Own)) == Answer::Refused, "a hide refuses a walk of the AI's own");
    Check(hides.Ask(StopBy(Owner::Action)) == Answer::Refused, "a hide refuses a stop");
    Check(hides.Ask(Steers(Source::Stand, 8.0f)) == Answer::Made, "a hide takes its own steps");
    Check(hides.Ask(Walk(9.0f, WANDER, Raw::Order)) == Answer::Made, "an order ends a hide");
}

void Watch()
{
    for (Word const word : {Word::Move, Word::Follow, Word::Chase, Word::Jump})
    {
        Door door;
        Order order = Walk(9.0f);
        order.word = word;
        door.Ask(order);
        Check(door.watched, "each launch arms the look at the walk");
        door.watched = false;  // the bot paused, the look went to rest
        Check(door.Ask(order) == Answer::StillRuns && door.watched, "each repeat of a running order arms it again");
    }
    Door door;
    door.Ask(Walk(9.0f));
    door.watched = false;
    door.Turn();
    door.Ask(Walk(20.0f, WANDER));
    door.Ask(StopBy(Owner::Action));
    Check(!door.watched, "a turn, a refused order and a stop arm nothing");
}

// ---- The wait for the last move ----

constexpr std::uint32_t BOUND_MS = 5000;

bool Waits(Door const& door, MovementPriority priority)
{
    return BM::WaitsForLast(door.record, door.hold, priority, door.Look(), door.nowMs);
}

bool LaunchWaits(Door const& door, MovementPriority priority, bool renews = false)
{
    return BM::LaunchWaits(door.record, door.hold, priority, door.Look(), door.nowMs, BOUND_MS, renews);
}

void SetsHold()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}})
    {
        BM::Hold const high = BM::SetHold(BM::Hold{}, 3000, COMBAT, at);
        Check(BM::Holds(high, at) && BM::Holds(high, at + 10) && BM::Holds(high, at + 2999) &&
                  !BM::Holds(high, at + 3000),
              "a hold lasts for its time");
        BM::Hold const under = BM::SetHold(high, 500, NORMAL, at + 1000);
        Check(under.priority == COMBAT && BM::Holds(under, at + 2999) && !BM::Holds(under, at + 3000),
              "a lower wait leaves a higher hold its priority and its time");
        BM::Hold const longer = BM::SetHold(high, 5000, NORMAL, at + 1000);
        Check(longer.priority == COMBAT && BM::Holds(longer, at + 5999) && !BM::Holds(longer, at + 6000),
              "... and a longer one makes it longer");
        BM::Hold const equal = BM::SetHold(high, 500, COMBAT, at + 1000);
        Check(BM::Holds(equal, at + 1499) && !BM::Holds(equal, at + 1500), "an equal wait replaces the hold");
        Check(!BM::Holds(BM::SetHold(high, 0, COMBAT, at), at), "an equal wait of 0 ends it");
        Check(BM::SetHold(high, 500, FORCED, at).priority == FORCED, "a higher wait replaces it");
        Check(BM::HoldLeftMs(high, at + 1000) == 2000 && BM::HoldLeftMs(high, at + 3000) == 0,
              "what is left of a hold");
        Check(BM::SetHold(high, 500, NORMAL, at + 3000).priority == NORMAL, "a hold that is over leaves nothing");
    }
    Check(!BM::HoldKeeps(BM::Hold{}, MovementPriority::MOVEMENT_IDLE, 0), "no hold keeps nobody");
}

void WaitsByHand()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}})
    {
        Door door;
        door.nowMs = at;
        Check(!Waits(door, WANDER) && !LaunchWaits(door, WANDER), "without an order nobody waits");
        door.Ask(Walk(200.0f));
        door.nowMs = at + 10;
        Check(Waits(door, WANDER) && Waits(door, NORMAL) && !Waits(door, COMBAT),
              "a walk keeps an equal and a lower order waiting");
        Check(LaunchWaits(door, NORMAL) && !LaunchWaits(door, NORMAL, true), "a renewal passes the caller's own walk");
        door.nowMs = at + BOUND_MS - 1;
        Check(LaunchWaits(door, NORMAL), "a launch waits for a walk that moves");
        door.nowMs = at + BOUND_MS;
        Check(!LaunchWaits(door, NORMAL), "... up to the bound");
        Check(LaunchWaits(door, WANDER), "a lower launch waits past the bound");
        Check(Waits(door, NORMAL), "a caller that asks for its walk is told that it still moves");

        Door rooted = door;
        rooted.nowMs = at + 10;
        rooted.engine.splineRuns = false;
        Check(!Waits(rooted, NORMAL) && !LaunchWaits(rooted, NORMAL),
              "a walk that stands keeps no equal order waiting");
        Check(Waits(rooted, WANDER), "... but a lower one, while the order runs");

        door.Ask(StopBy(Owner::Action));
        Check(!Waits(door, WANDER), "a walk that was stopped keeps nobody waiting");
    }

    Door given;
    given.Ask(Walk(30.0f, COMBAT));
    BM::Release(given.record);
    Check(!Waits(given, NORMAL) && !LaunchWaits(given, COMBAT), "a walk that was given up keeps nobody waiting");
    Check(given.Settle() == End::Runs && given.Ask(Walk(30.0f, COMBAT)) == Answer::StillRuns, "... and runs on");
    given.Ask(Walk(9.0f, COMBAT));
    Check(Waits(given, COMBAT), "the next walk keeps others waiting again");

    Door higher;
    higher.Ask(Walk(30.0f, COMBAT));
    Check(LaunchWaits(higher, NORMAL, true), "a renewal does not pass a higher order");

    Door steps;
    Order step = Walk(30.0f);
    step.leadMs = 100;
    steps.Ask(step);
    steps.engine.leftMs = 100;
    Check(Waits(steps, NORMAL), "a walk that leads to the next one keeps an equal order waiting");
    steps.engine.leftMs = 99;
    Check(!Waits(steps, NORMAL) && !LaunchWaits(steps, NORMAL), "... until just before its end");
    Check(Waits(steps, WANDER), "... and a lower one to its end");

    Door held;
    held.hold = BM::SetHold(held.hold, 1000, COMBAT, held.nowMs);
    Check(Waits(held, NORMAL) && Waits(held, COMBAT) && !Waits(held, FORCED), "a hold keeps equal and lower orders");
    Check(LaunchWaits(held, COMBAT, true), "a renewal does not pass a hold");

    for (Word const word : {Word::Follow, Word::Chase})
    {
        Door follows;
        follows.Ask(Unit(word, 7, 3.0f, 0.0f));
        Check(!Waits(follows, WANDER) && !Waits(follows, NORMAL), "a follow and a chase keep nobody waiting");
    }
    Door jumps;
    Order jump = Walk(20.0f);
    jump.word = Word::Jump;
    jumps.Ask(jump);
    Check(Waits(jumps, NORMAL) && !Waits(jumps, COMBAT), "a jump keeps an equal order waiting");
    Door layer;
    layer.Ask(Steers(Source::Fight, 30.0f));
    Check(!Waits(layer, WANDER), "the layer's own move is asked of the layer");
    Door feared;
    feared.Ask(Walk(30.0f));
    feared.engine.GiveControlled();
    Check(!Waits(feared, NORMAL), "under the engine's control the walk itself does not run");
}

// The leader stands: the follower's order runs on without a spline, and the same order again launches nothing
// The bot flies an arc on the way of its order, which waits below
std::uint32_t TakeOff(Door& door)
{
    door.engine.arc = true;
    door.engine.walks = true;
    return door.engine.GiveControlled();
}

void Land(Door& door)
{
    door.engine.arc = false;
    door.engine.EndControlled();
}

// What the core makes of a stop in the air: nothing
void StopInAir(Door& door, Owner owner = Owner::Action)
{
    BM::Note(door.record, StopBy(owner, Source::Flight), {}, Answer::Made, door.Look(), BM::Launch{});
}

// The door's update. True: it did the stop that was kept
bool Updates(Door& door)
{
    door.Settle();
    if (!BM::StopDue(door.record, door.Look()))
        return false;
    door.engine.active = 0;
    if (!door.engine.controlled)
        door.engine.splineRuns = door.engine.walks = false;
    door.Settle();
    return true;
}

void StopsInTheAir()
{
    Door flies;
    flies.Ask(Walk(30.0f));
    TakeOff(flies);
    StopInAir(flies);
    for (int tick = 0; tick < 3; ++tick)
        Check(!Updates(flies) && flies.record.end == End::Runs, "in the air no stop is done");
    Check(BM::WasStopped(flies.record) && !Waits(flies, WANDER), "... but the order is stopped for who asks");

    Door lands = flies;
    Land(lands);
    Check(!BM::Runs(lands.record, lands.Look()), "at the landing the stop holds before the door's update too");
    Check(Updates(lands) && !lands.engine.active, "the stop is done at the landing");
    Check(lands.record.end == End::Stopped && lands.record.stopOwner == Owner::Action, "... and ends the order");
    Check(!Updates(lands), "... once");
    lands.Ask(Walk(40.0f));
    lands.engine.walks = true;
    Check(!Updates(lands) && lands.record.end == End::Runs, "... and the next order walks");

    Door newer = flies;
    BM::Note(newer.record, Walk(50.0f), "test", Answer::Made, newer.Look(), BM::Launch{newer.engine.Give(), 0, 1000});
    Check(!Updates(newer), "a newer order in the air takes the stop away");
    Land(newer);
    Check(!Updates(newer) && newer.engine.active && newer.record.end == End::Runs, "... also after the landing");
    TakeOff(newer);
    Land(newer);
    Check(!Updates(newer) && BM::Runs(newer.record, newer.Look()), "... and after its own arc");

    Door hops = flies;
    Land(hops);
    TakeOff(hops);
    Check(Updates(hops) && !hops.engine.active && hops.engine.controlled,
          "the way's next arc began at the landing: the order goes, and the arc flies on");
    Check(hops.engine.splineRuns && hops.record.end == End::Stopped, "... with its spline");

    Door twice = flies;
    StopInAir(twice, Owner::Layer);
    Land(twice);
    StopInAir(twice, Owner::Layer);
    Check(Updates(twice) && twice.record.stopOwner == Owner::Layer && !Updates(twice),
          "a second stop, also just after the landing, is the same one with the later owner");

    Door cleared = flies;
    cleared.engine.active = 0;
    Check(!Updates(cleared) && cleared.record.end == End::Stopped, "a stop that took the order away leaves none");
    Land(cleared);
    cleared.engine.Give();
    Check(!Updates(cleared) && cleared.engine.active, "... for an order that is not the door's");

    Door jump;
    Order leap = Walk(9.0f);
    leap.word = Word::Jump;
    jump.Ask(leap);
    jump.engine.arc = true;
    StopInAir(jump);
    Check(!Updates(jump), "a jump of its own ends at its landing");
    jump.engine.place = leap.place;
    Land(jump);
    Check(!Updates(jump) && jump.record.end == End::Arrived, "... and has arrived");

    Door ground;
    ground.Ask(Walk(30.0f));
    ground.engine.walks = true;
    StopInAir(ground);
    TakeOff(ground);
    Land(ground);
    Check(!Updates(ground), "a stop on the ground keeps nothing for a later landing");
}

// A walk of 40 yards at 5 yd/s over a take-off at 10 and a landing at 14
void WholeWays()
{
    std::array<Place, 6> const way{{{0.0f}, {9.0f}, {9.5f}, {10.0f}, {14.0f}, {40.0f}}};
    auto const ends = [&way](Door& door, float x)
    {
        door.engine.splineEnd = Place{x, 0.0f, 0.0f};
        door.engine.beyond = BM::YardsBeyond(way, door.engine.splineEnd);
    };
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFF000}})
    {
        Door door;
        door.nowMs = at;
        Order order = Walk(42.0f);
        order.distance = 1.0f;
        order.leadMs = 100;
        BM::Launch const launch{door.engine.Give(), 0, at, way.back()};
        BM::Note(door.record, order, "test", Answer::Made, BM::Look{}, launch);
        door.engine.walks = true;
        door.engine.velocity = 5.0f;
        ends(door, 10.0f);
        door.engine.leftMs = 50;
        door.nowMs = at + 1950;
        Check(Waits(door, NORMAL), "just before a take-off the walk keeps an equal order waiting");
        BM::Hold const hold = BM::HoldForWalk(door.record, door.hold, door.Look(), door.nowMs, 60000);
        Check(hold.ms == 6050, "a follow leaves the whole way's rest to who waited");
        Check(std::fabs(BM::LeftYards(door.Look()) - 30.25f) < 0.01f, "... and its yards are those before the bot");
        door.nowMs = at + 1950 + 3000;
        Check(BM::HoldForWalk(door.record, door.hold, door.Look(), door.nowMs, 60000).ms == hold.ms,
              "a halt takes nothing off the way's rest");

        // In the air, and turned to its way at the take-off
        ends(door, 14.0f);
        door.engine.leftMs = 400;
        Check(std::fabs(BM::LeftYards(door.Look()) - 28.0f) < 0.01f, "an arc has the way behind its landing left");
        ends(door, 0.0f);
        door.engine.leftMs = 0;
        Check(std::fabs(BM::LeftYards(door.Look()) - 40.0f) < 0.01f, "a turn at the way's start has all of it left");
        ends(door, 20.0f);
        door.engine.leftMs = 50;
        Check(BM::LeftYards(door.Look()) < 0.0f && BM::LeftMs(door.Look()) == 50 && Waits(door, NORMAL),
              "a spline to no point of the way does not tell the rest, nor ends the walk");

        ends(door, 10.0f);
        Door fails = door;
        fails.engine.place = Place{10.0f, 0.0f, 0.0f};
        fails.engine.EndActive();
        Check(fails.Settle() == End::EndedShort && !fails.record.wayDone,
              "a walk that ends at its take-off is not done");

        door.nowMs = at + 3000;
        ends(door, 40.0f);
        door.engine.leftMs = 2500;
        Check(BM::LeftMs(door.Look()) == 2500, "the last piece's time is the way's");
        door.engine.leftMs = 50;
        Check(!Waits(door, NORMAL), "just before the way's end an equal order passes");
        door.engine.place = Place{40.0f, 0.0f, 0.0f};
        door.engine.EndActive();
        Check(door.Settle() == End::EndedShort && door.record.wayDone, "a walk that jumped is done at its way's end");
    }
}

void FollowsOnce()
{
    Door door;
    Order const follow = Unit(Word::Follow, 7, 3.0f, 1.0f);
    Check(door.Ask(follow) == Answer::Made, "the first follow is an order");
    std::uint32_t const number = door.engine.lastNumber;
    door.engine.splineRuns = false;
    bool runs = true;
    for (int tick = 0; tick < 100; ++tick)
    {
        door.nowMs += 100;
        door.Settle();
        door.watched = false;
        runs = runs && door.Ask(follow) == Answer::StillRuns && door.watched;
    }
    Check(runs && door.engine.lastNumber == number, "a standing leader's follower has one order, watched at each tick");
    Check(door.Ask(Unit(Word::Follow, 7, 3.0f, 2.0f)) == Answer::Made, "another angle is another order");
    Check(door.Ask(Unit(Word::Follow, 8, 3.0f, 2.0f)) == Answer::Made, "another leader too");
}

// The live question before a follow: a follower that walks or stands at its place has its order; one that was stopped
// off its place without a word to the door gets it anew, not at each tick
void FollowsOn()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}})
    {
        Door door;
        door.nowMs = at;
        Order const follow = Unit(Word::Follow, 7, 3.0f, 1.0f);
        auto const goesOn = [&door](Order const& order, bool atPlace, std::uint32_t nowMs)
        { return BM::FollowGoesOn(door.record, order, door.Look(), atPlace, nowMs); };
        Check(!goesOn(follow, true, at), "without an order there is no follow to go on");
        door.Ask(follow);
        Check(goesOn(follow, false, at + 10) && goesOn(follow, false, at + BM::FOLLOW_RENEW_MS - 1),
              "a follow just ordered goes on before its first step");
        Check(!goesOn(follow, false, at + BM::FOLLOW_RENEW_MS), "one that stands off its place is ordered anew");
        Check(goesOn(follow, true, at + 60000), "one that stands at its place is not");
        Check(BM::FollowsAgain(door.record, follow, at + 10) &&
                  !BM::FollowsAgain(door.record, follow, at + BM::FOLLOW_RENEW_MS) &&
                  !BM::FollowsAgain(door.record, Unit(Word::Follow, 8, 3.0f, 1.0f), at + 10),
              "a second order for the same leader within a second is told");
        door.engine.walks = true;
        Check(goesOn(follow, false, at + 60000), "nor is one that walks");
        Check(!goesOn(Unit(Word::Follow, 7, 3.0f, 2.0f), true, at + 10), "another place is another order");
        door.engine.walks = false;
        door.Ask(StopBy(Owner::Layer, Source::Fight));
        door.record.stopOwner = Owner::Layer;
        Check(!goesOn(follow, true, at + 10), "a follow that was stopped is ordered anew");
    }
}

// A follow takes the place of a walk: who waited for the walk waits for what it had left, not for a moment only, so a
// walk and a follow that one action orders in turn do not alternate at each check
void FollowsAfterAWalk()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}})
    {
        Door door;
        door.nowMs = at;
        auto const follows = [&door](std::uint32_t leftMs)
        {
            door.engine.leftMs = leftMs;
            // The hold is for the others: the follow itself does not wait
            BM::Hold const hold = BM::HoldForWalk(door.record, door.hold, door.Look(), door.nowMs, BOUND_MS);
            door.Ask(Unit(Word::Follow, 7, 3.0f, 1.0f));
            door.hold = hold;
        };
        follows(0);
        Check(!Waits(door, NORMAL), "a follow after no walk keeps nobody waiting");
        door.Ask(Walk(20.0f));
        door.nowMs = at + 200;
        follows(1500);
        int walks = 0;
        for (int tick = 0; tick < 15; ++tick, door.nowMs += 100)
            walks += !LaunchWaits(door, NORMAL);
        Check(!walks && !LaunchWaits(door, NORMAL), "a follow leaves the walk's time to who waited for it");
        Check(!LaunchWaits(door, COMBAT), "... and a higher order passes");

        door.Ask(Walk(200.0f));
        door.nowMs += 4000;
        follows(30000);
        door.nowMs += 999;
        Check(LaunchWaits(door, NORMAL), "a long walk's rest counts");
        door.nowMs += 1;
        Check(!LaunchWaits(door, NORMAL), "... within the bound of a launch");
    }
}

void Repeats()
{
    for (std::uint32_t const at : {std::uint32_t{1000}, std::uint32_t{0xFFFFFF00}})
        Check(BM::RepeatsWithin(at, BOUND_MS, at) && BM::RepeatsWithin(at, BOUND_MS, at + 10) &&
                  BM::RepeatsWithin(at, BOUND_MS, at + BOUND_MS) && !BM::RepeatsWithin(at, BOUND_MS, at + BOUND_MS + 1),
              "the same place again is a repeat for the window's time");
    Check(!BM::RepeatsWithin(0, BOUND_MS, 100), "without a move there is no repeat, just after the wrap too");
}

// Walks, holds, ends and pauses at random, near the clock's wrap; the times are kept apart in 64 bits
void WaitStreams(int streams)
{
    std::mt19937 random(31);
    for (int s = 0; s < streams; ++s)
    {
        Door door;
        std::uint64_t now = 0xFFFFFFFFull - random() % 20000;
        std::uint64_t launched = 0;
        std::uint64_t holdEnd = 0;
        int holdPriority = 0;
        int walkPriority = -1;  // -1: no order runs
        bool moves = false;
        for (int step = 0; step < 60; ++step)
        {
            now += random() % 1500;
            door.nowMs = static_cast<std::uint32_t>(now);
            int const draw = static_cast<int>(random() % 5);
            auto const priority = static_cast<MovementPriority>(draw);
            switch (random() % 6)
            {
                case 0:
                case 1:
                {
                    if (LaunchWaits(door, priority))
                        break;
                    float const x = 10.0f * static_cast<float>(1 + random() % 3);
                    std::uint32_t const number = door.engine.lastNumber;
                    Answer const answer = door.Ask(Walk(x, priority));
                    Check(answer == Answer::Made || answer == Answer::StillRuns,
                          "waits: what may launch is not refused");
                    if (answer == Answer::Made)
                    {
                        walkPriority = draw;
                        launched = now;
                        moves = true;
                    }
                    Check((answer == Answer::Made) == (door.engine.lastNumber != number),
                          "waits: a repeat launches nothing");
                    break;
                }
                case 2:
                {
                    std::uint32_t const ms = random() % 4000;
                    door.hold = BM::SetHold(door.hold, ms, priority, door.nowMs);
                    bool const higher = now < holdEnd && holdPriority > draw;
                    holdEnd = higher ? std::max(holdEnd, now + ms) : now + ms;
                    holdPriority = higher ? holdPriority : draw;
                    break;
                }
                case 3:
                    door.engine.EndActive();
                    walkPriority = -1;
                    moves = false;
                    break;
                case 4:  // a root
                    door.engine.splineRuns = false;
                    moves = false;
                    break;
                default:
                    break;
            }
            door.Settle();
            for (int p = 0; p < 5; ++p)
            {
                auto const asks = static_cast<MovementPriority>(p);
                bool const held = now < holdEnd && p <= holdPriority;
                bool const lower = p < walkPriority;
                bool const equal = p == walkPriority && moves;
                Check(Waits(door, asks) == (held || lower || equal), "waits: for a hold and for the last walk alone");
                Check(LaunchWaits(door, asks) == (held || lower || (equal && now < launched + BOUND_MS)),
                      "waits: a launch waits no longer than the bound for an equal walk");
                Check(LaunchWaits(door, asks, true) == (held || lower), "waits: a renewal passes its own walk alone");
            }
        }
    }
}

// ---- Random streams ----

Order Draw(std::mt19937& random)
{
    auto const roll = [&random](std::uint32_t n) { return random() % n; };
    float const x = 10.0f * static_cast<float>(1 + roll(3));
    Order order = Walk(x, static_cast<MovementPriority>(roll(5)), roll(2) ? Raw::Own : Raw::Order);
    std::uint32_t const kind = roll(8);
    if (kind < 3)
        return order;
    if (kind == 3)
        return Steers(static_cast<Source>(roll(static_cast<std::uint32_t>(Source::Count))), x);
    if (kind == 4)
        return Unit(roll(2) ? Word::Follow : Word::Chase, 1 + roll(2), 3.0f, 0.0f);
    if (kind == 5)
        order.owner = Owner::Test;
    if (kind >= 6)
        return StopBy(roll(2) ? Owner::Action : Owner::Layer, static_cast<Source>(roll(7)));
    return order;
}

// The door is asked at each step, so the copy of the engine knows how the recorded order truly stands
void Streams(int streams)
{
    std::mt19937 random(28);
    for (int s = 0; s < streams; ++s)
    {
        Door door;
        End truth = End::None;
        std::uint32_t number = 0;
        for (int step = 0; step < 60; ++step)
        {
            door.nowMs += random() % 400;
            bool const runs = truth == End::Runs;
            bool const has = HasPlace(door.record.asked.word);
            float const x = door.record.asked.place.x;
            switch (random() % 9)
            {
                case 0:  // a foreign order
                    door.engine.Give();
                    truth = runs ? End::Replaced : truth;
                    break;
                case 1:  // a foreign stop, off every target
                    door.engine.place = Place{-50.0f, 0.0f, 0.0f};
                    truth = runs ? End::EndedShort : truth;
                    door.engine.EndActive();
                    break;
                case 2:  // the way is done
                    if (!runs || !has || door.engine.controlled)
                        break;
                    door.engine.place = Place{x, 0.0f, 0.0f};
                    door.engine.EndActive();
                    truth = End::Arrived;
                    break;
                case 3:
                    if (door.engine.controlled)
                        door.engine.EndControlled();
                    else
                        door.engine.GiveControlled();
                    break;
                case 4:
                    if (runs && !door.engine.controlled)
                        door.engine.Spline();
                    break;
                case 5:
                    door.Turn(Owner::Layer);
                    break;
                default:
                {
                    Order const order = Draw(random);
                    door.engine.place = Place{-50.0f, 0.0f, 0.0f};
                    bool const moved = runs && !door.engine.controlled;
                    Answer const answer = door.Ask(order);
                    if (door.engine.controlled)
                        Check(answer == Answer::Refused, "stream: refused under the engine's control");
                    if (answer == Answer::StillRuns)
                        Check(moved, "stream: only a running order still runs");
                    if (answer != Answer::Made)
                        break;
                    if (order.word == Word::Stop)
                        truth = runs ? End::Stopped : truth;
                    else
                    {
                        truth = End::Runs;
                        number = door.engine.active;
                    }
                }
            }
            Check(door.Settle() == truth, "stream: the record tells how the order truly stands");
            Check(door.record.order == number, "stream: the record holds the number of the last order made");
            Check(BM::OwnRuns(door.record, door.Look()) == (truth == End::Runs && !door.engine.controlled),
                  "stream: the bot's own order runs exactly while the engine runs it");
        }
    }
}

// ---- The fight's step ----

struct Fight
{
    Door door;
    BM::FightLook kept;

    BM::Moves Now() const
    {
        BM::Look look = door.Look();
        look.walks = look.splineRuns;
        BM::Moves now;
        now.record = door.record;
        BM::Settle(now.record, look);
        now.runs = BM::Runs(now.record, look);
        now.own = true;
        now.generator = door.engine.controlled || door.engine.active;
        now.generatorType = door.engine.controlled ? 9 : door.engine.active ? 8 : 0;
        now.spline = now.walks = look.splineRuns;
        return now;
    }

    void Launch(Order const& order, std::uint32_t number, float wayEnd)
    {
        BM::Note(door.record, order, "test", Answer::Made, BM::Look{},
                 BM::Launch{number, door.engine.spline, door.nowMs, Place{wayEnd, 0.0f, 0.0f}});
    }

    void Layer(float x, float wayEnd)
    {
        LayerStop();
        door.engine.Spline();
        Launch(Steers(Source::Fight, x), 0, wayEnd);
    }

    void Action(float x, float wayEnd)
    {
        std::uint32_t const number = door.engine.Give();
        Launch(Walk(x), number, wayEnd);
    }

    void Path(float x, float wayEnd)
    {
        BM::TakeLaunch(kept, Now());
        Action(x, wayEnd);
        BM::TakePath(kept, Now());
    }

    void LayerStop()
    {
        BM::Note(door.record, StopBy(Owner::Layer, Source::Fight), {}, Answer::Made, door.Look(), BM::Launch{});
        door.engine.EndActive();
    }

    void OtherStop()
    {
        BM::TakeAsked(kept, door.engine.splineRuns, door.nowMs);
        door.engine.EndActive();
    }

    void Arrive()
    {
        door.engine.place = door.record.wayEnd;
        door.engine.EndActive();
    }

    void Step()
    {
        door.nowMs += 100;
        door.Settle();
        BM::TakeMoves(kept, Now(), door.nowMs);
    }
};

void FightByHand()
{
    {
        Fight fight;
        Order jump = Steers(Source::Fight, 12.0f);
        jump.word = Word::Jump;
        std::uint32_t const number = fight.door.engine.GiveControlled();
        fight.door.engine.arc = true;
        fight.Launch(jump, number, 12.0f);
        fight.Step();
        Check(BM::LayerMoves(fight.Now()) && !fight.kept.other && !fight.kept.pauseMs,
              "the layer's own jump is not another's");
        fight.door.engine.GiveControlled();
        fight.Step();
        Check(!BM::LayerMoves(fight.Now()) && fight.kept.other, "a knockback in the air is");
    }
    {
        Fight fight;
        fight.Path(30.0f, 30.0f);
        fight.door.engine.GiveControlled();
        fight.door.engine.arc = true;
        fight.Step();
        Check(fight.kept.path && !fight.kept.other, "the fight's path goes on in an arc of its own");
    }
    {
        Fight fight;
        fight.Layer(30.0f, 30.0f);
        fight.door.engine.active = ++fight.door.engine.lastNumber;
        fight.Step();
        Check(fight.kept.other, "an order of the core beside the layer's bare spline is another's");
    }
    {
        Fight fight;
        fight.Layer(30.0f, 30.0f);
        fight.Step();
        Check(BM::LayerMoves(fight.Now()) && !fight.kept.other, "the layer's order is not another's");
        fight.LayerStop();
        fight.Step();
        Check(!BM::LayerMoves(fight.Now()) && !fight.kept.pauseMs, "the layer's own stop pauses nothing");
        fight.Layer(30.0f, 30.0f);
        fight.door.engine.EndActive();
        fight.Step();
        std::uint32_t const stopped = fight.kept.pauseMs;
        Check(stopped == fight.door.nowMs, "the layer's order that a cast ended pauses");
        fight.Step();
        Check(fight.kept.pauseMs == stopped, "... once");
    }
    {
        Fight fight;
        fight.Path(30.0f, 22.0f);
        fight.Step();
        Check(fight.kept.path && !fight.kept.other && !fight.kept.pauseMs, "the fight's path is its own");
        fight.door.engine.GiveControlled();
        fight.Step();
        Check(!fight.kept.path && fight.kept.other, "a fear is another's move");
        fight.door.engine.EndControlled();
        fight.Step();
        Check(fight.kept.path && !fight.kept.other, "after the fear the path is the fight's again");
        fight.Arrive();
        fight.Step();
        Check(fight.door.record.end == End::EndedShort && !fight.kept.pauseMs,
              "a path that found only a part of the way ends there by itself");
    }
    {
        Fight fight;
        fight.Path(30.0f, 30.0f);
        fight.Step();
        fight.door.engine.splineRuns = false;
        fight.Step();
        std::uint32_t const rooted = fight.door.nowMs;
        fight.Step();
        fight.door.engine.EndActive();
        fight.Step();
        Check(fight.door.record.end == End::EndedShort && fight.kept.pauseMs == rooted,
              "a path that a root stopped pauses from the root's begin, not its end");
    }
    {
        Fight fight;
        fight.Path(30.0f, 30.0f);
        fight.Step();
        fight.OtherStop();
        std::uint32_t const at = fight.door.nowMs;
        Check(fight.kept.pauseMs == at, "an action's stop of a bot that moves pauses");
        fight.Step();
        fight.Step();
        fight.OtherStop();
        fight.Step();
        Check(fight.kept.pauseMs == at + 100, "a stop of a bot that stands does not");
        fight.OtherStop();
        std::uint32_t const asked = fight.door.nowMs;
        fight.door.engine.Give();
        fight.Step();
        Check(fight.kept.other && fight.kept.pauseMs == asked, "a move the door does not record pauses when it begins");
    }
    {
        Fight fight;
        fight.Action(30.0f, 30.0f);
        std::uint32_t const at = fight.door.nowMs;
        fight.Step();
        Check(fight.kept.other && fight.kept.pauseMs == at, "an action's move that starts pauses from its launch");
        std::uint32_t const since = fight.kept.otherSinceMs;
        fight.door.Turn();
        fight.door.Ask(Walk(9.0f, WANDER));
        fight.Step();
        Check(fight.kept.pauseMs == at, "a turn and a refused order pause nothing");
        fight.Action(31.0f, 31.0f);
        fight.Step();
        Check(fight.kept.otherSinceMs == since, "a walk given anew has had the bot since its first");
        fight.door.engine.GiveControlled();
        fight.Step();
        Check(fight.kept.otherSinceMs == fight.door.nowMs, "another kind of move has a clock of its own");
    }
    {
        Fight fight;
        fight.Action(30.0f, 30.0f);
        fight.door.nowMs += 50;
        fight.OtherStop();
        std::uint32_t const at = fight.door.nowMs;
        fight.Step();
        Check(fight.kept.pauseMs == at, "a launch before a stop does not take the pause back");
    }
    {
        Fight fight;
        fight.Layer(30.0f, 30.0f);
        fight.door.engine.EndActive();
        BM::Begin(fight.kept, fight.Now());
        fight.Step();
        Check(!fight.kept.pauseMs, "a walk that was stopped before the fight pauses nothing");
        fight.Action(30.0f, 30.0f);
        BM::Begin(fight.kept, fight.Now());
        fight.Step();
        Check(fight.kept.other && !fight.kept.pauseMs, "a walk from before the fight has the bot, but pauses nothing");
        fight.Layer(30.0f, 30.0f);
        BM::Begin(fight.kept, fight.Now());
        fight.Step();
        fight.door.engine.EndActive();
        fight.Step();
        Check(fight.kept.pauseMs == fight.door.nowMs, "an order that ran as the fight began is watched on");
    }
    {
        Fight fight;
        BM::Moves aboard = fight.Now();
        Order order = Walk(30.0f);
        BM::Note(aboard.record, order, "test", Answer::Made, BM::Look{}, BM::Launch{7, 0, 1000});
        aboard.runs = true;
        aboard.own = false;
        BM::TakePath(fight.kept, aboard);
        Check(!fight.kept.path && !BM::PathMoves(fight.kept, aboard), "an order of the bot's vehicle is no path");
    }
}

void FightStreams(int streams, bool others)
{
    std::mt19937 random(others ? 29 : 30);
    for (int s = 0; s < streams; ++s)
    {
        Fight fight;
        bool ours = false;    // the last order is the layer's, or the fight's path
        bool action = false;  // the last order is an action's, no path
        bool runs = false;
        std::uint32_t pause = 0;
        for (int step = 0; step < 60; ++step)
        {
            float const x = 10.0f * static_cast<float>(1 + random() % 3);
            float const wayEnd = random() % 2 ? x : x - 5.0f;
            fight.door.engine.place = Place{-50.0f, 0.0f, 0.0f};
            bool unseen = false;
            switch (random() % (others ? 9 : 5))
            {
                case 0:
                    fight.Layer(x, wayEnd);
                    ours = runs = true;
                    action = false;
                    break;
                case 1:
                    fight.Path(x, wayEnd);
                    ours = runs = true;
                    action = false;
                    break;
                case 2:
                    fight.LayerStop();
                    runs = false;
                    break;
                case 3:
                    if (runs)
                        fight.Arrive();
                    runs = false;
                    break;
                case 4:
                    break;
                case 5:
                    fight.Action(x, wayEnd);
                    pause = fight.door.nowMs;
                    ours = false;
                    action = runs = true;
                    break;
                case 6:  // a stop that nobody told of
                    fight.door.engine.EndActive();
                    unseen = runs && ours;
                    runs = false;
                    break;
                case 7:  // one that asked; the end it causes is seen at the step
                    if (runs)
                        pause = fight.door.nowMs;
                    fight.OtherStop();
                    unseen = runs && ours;
                    runs = false;
                    break;
                default:  // a new fight; the path of the last one is another's
                    if (fight.kept.pathLaunch == fight.door.record.launch && fight.kept.pathLaunch)
                    {
                        ours = false;
                        action = true;
                    }
                    BM::Begin(fight.kept, fight.Now());
                    pause = 0;
                    break;
            }
            fight.Step();
            if (unseen)
                pause = fight.door.nowMs;
            Check(fight.kept.other == (runs && action), "fight: only another's move is another's");
            Check(fight.kept.pauseMs == pause, "fight: each move and stop of other code pauses once, from its time");
            if (!others)
                Check(!fight.kept.other && !fight.kept.pauseMs,
                      "fight: alone, nothing is another's and nothing pauses");
        }
    }
}

void Prove(int streams)
{
    FightByHand();
    FightStreams(streams, false);
    FightStreams(streams, true);
    Identity();
    Ends();
    TurnsAndRepeats();
    AfterAStop();
    HigherRepeats();
    Precedence();
    HoldsAndLayer();
    Watch();
    SetsHold();
    WaitsByHand();
    StopsInTheAir();
    WholeWays();
    FollowsOnce();
    FollowsOn();
    FollowsAfterAWalk();
    Repeats();
    Streams(streams);
    WaitStreams(streams);
}

// One name for each wrong rule, in the enum's order
constexpr char const* MUTANTS[] = {"identity by the spline id alone",
                                   "a reused address is the same order",
                                   "a turn counts as a stop",
                                   "a refused or repeated order stamps the record",
                                   "the number is not renewed",
                                   "a natural end off the target is an arrival",
                                   "a stop without an owner goes to the last owner",
                                   "no look at the walk at a launch",
                                   "no look at the walk at a repeat",
                                   "a lower priority replaces a running order",
                                   "an equal priority does not",
                                   "a hold gives way to an equal order",
                                   "the footwork replaces an action's order",
                                   "an order goes through the engine's control",
                                   "the idle movement replaces an ended order",
                                   "a hide refuses an order",
                                   "a stopped order still runs",
                                   "a repeat by a higher owner leaves the lower one its order",
                                   "a bare spline is never replaced",
                                   "a place of another map is the target",
                                   "an order that walks again stays stopped",
                                   "the fight's path is another's move",
                                   "the layer's own stop pauses the footwork",
                                   "an end pauses at each look",
                                   "a stop from before the fight pauses",
                                   "a launch from before the fight pauses",
                                   "a way that ends short of the place was stopped",
                                   "the launch of the fight's path pauses",
                                   "an action's launch pauses nothing",
                                   "a stop of a standing bot pauses",
                                   "an older launch takes a pause back",
                                   "each look starts another's clock anew",
                                   "a path that a root stopped pauses when the root is over",
                                   "a hold ends at an absolute time",
                                   "a lower wait takes a higher hold's priority",
                                   "a lower wait shortens a higher hold",
                                   "an equal order does not wait for a walk that moves",
                                   "an equal order waits for a walk that stands",
                                   "a lower order passes a walk that stands",
                                   "a follow keeps others waiting",
                                   "the layer's move keeps an action waiting",
                                   "a launch waits past the bound",
                                   "the bound is an absolute time",
                                   "a renewal passes a hold",
                                   "a renewal passes a higher order",
                                   "a repeat's window ends at an absolute time",
                                   "a repeat without a move",
                                   "a walk that was given up keeps others waiting",
                                   "a walk keeps an equal order waiting to its very end",
                                   "just before a walk's end a lower order passes too",
                                   "a follow that stands off its place is never renewed",
                                   "a follow at its place is renewed",
                                   "a follow is renewed before its first step",
                                   "the renewal of a follow is due at an absolute time",
                                   "a follow frees who waited for the walk it replaces",
                                   "a follow keeps them waiting for a long walk's whole rest",
                                   "the arc on an order's way is another's move",
                                   "the layer's own jump is another's move",
                                   "a stop in the air is lost",
                                   "a kept stop outlives its order",
                                   "a kept stop waits until no arc flies",
                                   "a kept stop is done in the air",
                                   "a way ends with its first piece",
                                   "the first point near a spline's end is its end",
                                   "a spline that left the way is the whole way"};
static_assert(std::size(MUTANTS) + 1 == static_cast<std::size_t>(BM::Mutant::Count), "a name for each wrong rule");
}  // namespace

int main()
{
    Prove(2000);
    long const good = passed;
    long const bad = failed;
    quiet = true;
    int missed = 0;
    for (std::size_t m = 0; m < std::size(MUTANTS); ++m)
    {
        BM::mutant = static_cast<BM::Mutant>(m + 1);
        failed = 0;
        Prove(0);
        long const hand = failed;
        failed = 0;
        Streams(50);
        FightStreams(50, false);
        FightStreams(50, true);
        WaitStreams(50);
        std::printf("mutant \"%s\": %s (%ld hand-made, %ld in the streams)\n", MUTANTS[m],
                    hand ? "caught" : "NOT caught", hand, failed);
        missed += !hand;
    }
    std::printf("mutants missed: %d\n", missed);
    std::printf("bot-motion: %ld passed, %ld failed\n", good, bad);
    return bad || missed ? 1 : 0;
}
