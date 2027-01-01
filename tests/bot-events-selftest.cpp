/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the scheduler's rules (src/Bot/Engine/BotEvents.h): which events wake a bot when, the sleep
// after a check, the health bands a group hears of, the wait for energy and the chain of passes. Exit code 1 on a
// failed check.
#include <algorithm>
#include <iostream>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "BotEvents.h"
#include "BotStepRows.h"
#include "ClockFinds.h"
#include "KnownTimes.h"

namespace
{
int failed = 0;
int checks = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

// Turns per hour of a habit with 1 chance in `sides`, looked at every `minMs` to `maxMs`: the old die (one roll at most
// in the 2 s RepeatDelay), or the drawn turns
double HabitsPerHour(bool die, int sides, std::uint32_t minMs, std::uint32_t maxMs)
{
    std::mt19937 random(27);
    std::uniform_int_distribution<std::uint32_t> look(minMs, maxMs);
    std::uniform_int_distribution<int> roll(0, sides - 1);
    std::uniform_real_distribution<double> part(0.0, 1.0);
    BotEvents::HabitTurn turn;
    // 20000 turns and more; the clock starts near its wrap
    std::uint64_t const span = std::uint64_t{20000} * sides * 3500;
    std::uint32_t const start = 0xFFFF0000u;
    std::uint32_t lastRollMs = start;
    std::uint64_t turns = 0;
    for (std::uint64_t at = 0; at < span; at += look(random))
    {
        std::uint32_t const now = start + static_cast<std::uint32_t>(at);
        if (die)
        {
            if (now - lastRollMs < 2000)
                continue;
            lastRollMs = now;
            turns += roll(random) == 0;
            continue;
        }
        bool const comes = turn.Drawn() && !turn.LeftMs(now);
        turns += comes;
        if (comes || !turn.Drawn())
            turn.Draw(now, BotEvents::HabitGapMs(sides, BotEvents::HabitRollMs(2000), 1.0 - part(random)));
    }
    return turns * 3600000.0 / span;
}
}  // namespace

int main()
{
    using namespace BotEvents;

    // No event, no wake
    Check(!WakeFor(0, 200).any, "no event wakes nothing");

    // The look at a surprise waits a human's shortest reaction; with a foreseen event among them the bot looks at once
    Wake const hit = WakeFor(Damage, 200);
    Check(hit.any && !hit.urgent && hit.inMs == 200, "damage: one reaction time, no urgency");
    Check(WakeFor(Damage | AuraOn | EnemyCast | AllyHurt | AllyAura, 250).inMs == 250,
          "surprises together: one reaction time");
    Check(WakeFor(Damage | CastEnd, 200).inMs == 0, "a surprise with the cast's end: at once");
    for (std::uint32_t const foreseen :
         {AuraOwn, AuraOff, AuraGone, Kill, Hit, CastEnd, MoveEnd, VictimGone, Packet, Sight})
        Check(WakeFor(foreseen, 300).inMs == 0 && !WakeFor(foreseen, 300).urgent,
              std::string("foreseen, at once and not urgent: ") + Name(foreseen));
    // Where a model times the reaction the wake is at once
    Check(WakeFor(EnemyCast, 0).inMs == 0, "a surprise with a model: at once");

    // The combat edges and the death end a wait an action asked for
    for (std::uint32_t const urgent : {CombatBegin, CombatEnd, Died})
        Check(WakeFor(urgent, 300).urgent && WakeFor(urgent, 300).inMs == 0,
              std::string("urgent, at once: ") + Name(urgent));
    Check(WakeFor(Damage | CombatBegin, 300).urgent, "the first hit comes with the combat edge: urgent");

    // LG17: a change of the bot's work from outside (a finished plan, the group's spot, a flight's danger): at once,
    // not urgent, not a surprise
    Check(WakeFor(Work, 300).any && WakeFor(Work, 300).inMs == 0 && !WakeFor(Work, 300).urgent && !(Work & SURPRISE),
          "work: at once, not urgent, not a surprise");
    Check(WakeFor(Damage | Work, 300).inMs == 0, "a surprise with a change of work: at once");
    // An action's wait (a meal, the hold after a kill): only an urgent edge ends it, for every kind as WakeFor says
    for (std::uint32_t bit = 1; bit < KindEnd; bit <<= 1)
        Check(EndsWait(bit, false) == WakeFor(bit, 300).urgent,
              std::string("an action's wait ends only at an urgent edge: ") + Name(bit));
    Check(!EndsWait(Work, false) && !EndsWait(Kill, false) && !EndsWait(Work | Kill | Damage, false),
          "an action's wait goes on through a change of work and a kill");
    // The quest order's wait ends at the urgent edges and at what changes its work, and at nothing else
    for (std::uint32_t const ends : {Work, Kill, CombatBegin, CombatEnd, Died})
        Check(EndsWait(ends, true), std::string("the order's wait ends: ") + Name(ends));
    std::uint32_t const goOn[] = {Damage, AuraOn,  AuraOwn, AuraOff,    AuraGone, EnemyCast, AllyHurt,
                                  Hit,    CastEnd, MoveEnd, VictimGone, Packet,   Steer};
    for (std::uint32_t const stays : goOn)
        Check(!EndsWait(stays, true), std::string("the order's wait goes on: ") + Name(stays));
    Check(EndsWait(Damage | Work, true) && !EndsWait(Damage | Hit | MoveEnd, true),
          "the order's wait: one change of work among other events ends it");

    // The wake's delay: not before the action's wait is over, not later than the check already due
    Check(WakeDelayMs(2000, 0, 0) == 0, "a regular wait of 2 s, a foreseen event: now");
    Check(WakeDelayMs(2000, 0, 200) == 200, "a regular wait of 2 s, a surprise: after the reaction time");
    Check(WakeDelayMs(2000, 800, 200) == 800, "a wait of 800 ms an action asked for stays");
    Check(WakeDelayMs(2000, 2000, 0) == 2000, "a meal is not cut by an event that is not urgent");
    Check(WakeDelayMs(100, 0, 200) == 100, "a check due in 100 ms is not pushed back by a surprise");
    Check(WakeDelayMs(0, 0, 200) == 0, "a check that is due stays due");

    // The hold after a kill with no enemy left (QT39): a few tenths, ended by its own time, a new fight, the bot's
    // death or an enemy on it; the kill's own combat end and its other events leave it
    Check(KILL_HOLD_MS >= 300 && KILL_HOLD_MS < 1000, "the hold after a kill: a few tenths of a second, under one");
    Check(KillHoldGoesOn(0, CombatEnd, false), "the kill's own combat end leaves the hold");
    Check(KillHoldGoesOn(100, Kill | VictimGone | MoveEnd, false), "the kill's other events leave the hold");
    Check(KillHoldGoesOn(KILL_HOLD_MS - 1, 0, false), "the hold goes on until its time");
    Check(!KillHoldGoesOn(KILL_HOLD_MS, 0, false), "the hold ends by its own time");
    Check(!KillHoldGoesOn(KILL_HOLD_MS + 5000, CombatEnd, false), "a late combat end finds the hold over");
    Check(!KillHoldGoesOn(100, 0, true), "an enemy on the bot ends the hold");
    Check(!KillHoldGoesOn(100, Damage, true), "a new attacker's hit ends the hold");
    Check(!KillHoldGoesOn(100, CombatBegin, false), "a new fight ends the hold");
    Check(!KillHoldGoesOn(100, CombatEnd | Died, false), "the bot's death ends the hold");

    // The sleep: the first timer, or the fallback
    bool byTimer = false;
    Check(SleepMs(1000, 400, byTimer) == 400 && byTimer, "a global cooldown's end in 400 ms before a 1 s fallback");
    Check(SleepMs(1000, 1000, byTimer) == 1000 && byTimer, "a timer at the fallback: the timer (no stagger)");
    Check(SleepMs(1000, 5000, byTimer) == 1000 && !byTimer, "a cooldown in 5 s: the fallback");
    Check(SleepMs(1000, UINT32_MAX, byTimer) == 1000 && !byTimer, "no timer: the fallback");
    Check(SleepMs(1000, 0, byTimer) == TIMER_MIN_MS && byTimer, "a timer that is due: the shortest sleep, no spin");
    Check(FALLBACK_COMBAT_MS == 1000, "the combat fallback is 1 s");

    // Health bands of 10 %: a group hears of a member's hit when it takes the health through an edge (full health
    // is its own band, so the first hit is heard)
    Check(CrossesHealthBand(1000, 50, 1000), "the first hit on full health: an edge");
    Check(!CrossesHealthBand(990, 50, 1000), "99 % to 94 %: the same band");
    Check(CrossesHealthBand(1000, 150, 1000), "100 % to 85 %: an edge");
    Check(CrossesHealthBand(910, 20, 1000), "91 % to 89 %: an edge");
    Check(!CrossesHealthBand(890, 20, 1000), "89 % to 87 %: the same band");
    Check(CrossesHealthBand(100, 100, 1000), "a killing blow");
    Check(CrossesHealthBand(100, 5000, 1000), "more damage than health");
    Check(!CrossesHealthBand(0, 100, 1000) && !CrossesHealthBand(500, 0, 1000) && !CrossesHealthBand(500, 10, 0),
          "no health, no damage, no maximum: nothing");
    int edges = 0;
    for (std::uint32_t health = 1000; health > 10; health -= 10)
        edges += CrossesHealthBand(health, 10, 1000) ? 1 : 0;
    Check(edges == 10, "a slow drain from full to 1 % crosses ten edges: full health and nine bands");
    // The lines between them, where the rules' own lie
    for (std::uint32_t const line : {95u, 85u, 65u, 45u, 25u, 5u})
        Check(CrossesHealthLine(line * 1000, 1, 100000) && !CrossesHealthLine(line * 1000 + 4999, 4999, 100000),
              "under a line of the heals: heard; down to it: not");
    Check(!CrossesHealthLine(949, 90, 1000) && !CrossesHealthLine(1000, 10, 1000), "between two lines: nothing");
    Check(!CrossesHealthLine(100, 100, 1000) && !CrossesHealthLine(0, 10, 1000) && !CrossesHealthLine(500, 0, 1000) &&
              !CrossesHealthLine(500, 10, 0),
          "lines: a killing blow (the band's), no hit, no unit");

    // Energy: 10 a second; the wait is the missing energy's time plus a margin
    Check(PowerWaitMs(45, 45, 10.0f) == 0 && PowerWaitMs(60, 45, 10.0f) == 0, "the energy is there: no wait");
    Check(PowerWaitMs(35, 45, 10.0f) == 1000 + TIMER_MIN_MS, "10 energy short: 1 s and the margin");
    Check(PowerWaitMs(35, 45, 20.0f) == 500 + TIMER_MIN_MS, "at twice the rate: half");
    Check(PowerWaitMs(35, 45, 0.0f) == 0, "no regeneration: no timer");

    // Where the victim is: into the melee reach, out of the front there, and each step of range either way, once
    {
        VictimPlace const far{false, true, 31.0f};
        Check(PlaceChanged(far, {false, true, 29.9f}) && PlaceChanged({false, true, 29.0f}, {false, true, 31.0f}),
              "a step of range, nearer or farther");
        Check(!PlaceChanged(far, {false, true, 30.1f}) && !PlaceChanged({false, true, 30.2f}, {false, true, 29.8f}),
              "within a step, or a wobble at its edge: nothing");
        Check(!PlaceChanged({false, true, 60.0f}, {false, true, 46.0f}), "beyond every spell: nothing");
        Check(PlaceChanged({false, true, 60.0f}, {false, true, 44.0f}), "into the longest range");
        Check(PlaceChanged({false, true, 4.0f}, {true, true, 3.9f}) &&
                  !PlaceChanged({true, true, 4.0f}, {false, true, 4.1f}),
              "into the melee reach, not out of it");
        Check(PlaceChanged({true, true, 1.0f}, {true, false, 1.0f}) &&
                  !PlaceChanged({true, false, 1.0f}, {true, false, 1.0f}) &&
                  !PlaceChanged({true, false, 1.0f}, {true, true, 1.0f}),
              "out of the front in melee, once");
        int seen = 0;
        VictimPlace was{false, true, 44.0f};
        for (float yards = 44.0f; yards > 0.0f; yards -= 0.07f)
        {
            VictimPlace is{yards < 4.0f, true, yards};
            if (PlaceChanged(was, is))
                ++seen;
            else
                is.yards = was.yards;
            was = is;
        }
        Check(seen == 9, "a run from 44 yards to the victim: eight steps and the melee reach");
    }

    // The chain: a fresh action that took no time goes on, up to the last pass
    Check(ChainGoesOn(1, true, false), "a fresh step that took no time: on");
    Check(!ChainGoesOn(1, false, false), "the same action again (or none): the check ends");
    Check(!ChainGoesOn(1, true, true), "a step that took time: the check ends");
    Check(ChainGoesOn(CHAIN_PASSES - 1, true, false) && !ChainGoesOn(CHAIN_PASSES, true, false),
          "the last pass ends the check");

    // Names, for the watch's idle line
    Check(Names(0) == "none", "no events: none");
    Check(Names(Damage | AuraOn) == "damage+aura", "damage+aura");
    Check(Names(CombatBegin | Packet) == "combat+packet", "combat+packet");
    Check(Names(Kill | Work) == "kill+work" && std::string(Name(Work)) == "work", "work's name");
    for (std::uint32_t bit = 1; bit < KindEnd; bit <<= 1)
        Check(std::string(Name(bit)) != "?", "every kind has a name");
    Check(std::string(CauseName(Cause::Event)) == "event" && std::string(CauseName(Cause::Fallback)) == "regular" &&
              std::string(CauseName(Cause::Hold)) == "wait",
          "cause names");
    // Every kind is urgent, a surprise or foreseen, and no kind is both urgent and a surprise
    Check((URGENT & SURPRISE) == 0, "urgent and surprise are apart");

    // LG3: the step rows. The outcome: cast, then moved, then changed, else none
    {
        using namespace BotStepRows;
        Check(StepOutcome(true, true, true) == Outcome::Cast, "outcome: cast wins over moved and changed");
        Check(StepOutcome(true, false, true) == Outcome::Moved, "outcome: moved wins over changed");
        Check(StepOutcome(false, false, true) == Outcome::Changed, "outcome: changed");
        Check(StepOutcome(false, false, false) == Outcome::None, "outcome: none");
        Check(StatusIndex(5, false, true) == 5 && StatusIndex(13, false, true) == 13, "status: the rpg word's place");
        Check(StatusIndex(5, true, true) == STATUS_COMBAT, "status: combat is combat, whatever the rpg status");
        Check(StatusIndex(5, true, false) == STATUS_DEAD && StatusIndex(0, false, false) == STATUS_DEAD,
              "status: dead is dead");
        Check(StatusIndex(-1, false, true) == STATUS_OTHER && StatusIndex(14, false, true) == STATUS_OTHER,
              "status: outside 0..13 is other");
        Check(StepIndex(Cause::Fallback, 0, Outcome::None) == 0, "index: the first row");
        Check(StepIndex(Cause::Hold, STATUS_OTHER, Outcome::Cast) == ROWS - 1, "index: the last row");
        Check(StepName(StepIndex(Cause::Step, 5, Outcome::None)) == "Scheduler step: step do quest none",
              "name: step do quest none");
        Check(StepName(StepIndex(Cause::Event, STATUS_COMBAT, Outcome::Cast)) == "Scheduler step: event combat cast",
              "name: event combat cast");
        Check(StepName(StepIndex(Cause::Hold, STATUS_DEAD, Outcome::Moved)) == "Scheduler step: wait dead moved",
              "name: wait dead moved");
        Check(StepName(0) == "Scheduler step: regular idle none", "name: the first");
        std::set<std::string> names;
        for (std::uint32_t i = 0; i < ROWS; ++i)
            names.insert(StepName(i));
        Check(names.size() == ROWS, "every row has its own name");
        Check(std::string(StatusWord(STATUSES + 5)) == "other" && std::string(StatusWord(11)) == "errands",
              "status words");
        Check(std::string(PartWord(PartWalk)) == "walk" && std::string(PartWord(PartCount + 3)) == "other",
              "poll part words");
        // LG16: the `other` poll's row and the empty event rows
        Check(PollOtherName("new rpg do quest") == "Standing poll other: new rpg do quest", "poll other: name");
        Check(PollOtherName(nullptr) == "Standing poll other: none" && PollOtherName("") == "Standing poll other: none",
              "poll other: none");
        Check(EmptyEventName(BotEvents::Kill, 5) == "Scheduler empty event: kill do quest", "empty event: name");
        Check(EmptyEventName(0, 11) == "Scheduler empty event: none errands", "empty event: none kind");
        Check(EmptyEventKinds(0) == std::vector<std::uint32_t>{0}, "empty event: no bit is kind none");
        Check(EmptyEventKinds(BotEvents::Kill | BotEvents::Packet | BotEvents::Damage).size() == 3,
              "empty event: one count per bit");
        {
            // Every bit is counted once: the kinds of all bits together are every kind, in order
            std::vector<std::uint32_t> const all = EmptyEventKinds(BotEvents::KindEnd - 1);
            bool every = all.size() == 23;
            for (std::uint32_t i = 0; i < all.size(); ++i)
                every = every && all[i] == (1u << i);
            Check(every, "empty event: all bits, each once");
            Check(EmptyEventKinds(BotEvents::Kill | BotEvents::Packet)[0] == BotEvents::Kill &&
                      EmptyEventKinds(BotEvents::Kill | BotEvents::Packet)[1] == BotEvents::Packet,
                  "empty event: the higher bit is counted too (a lowest-bit-only rule fails)");
        }
    }

    // LI27a: what only the clock finds
    {
        using ClockFinds::Done;
        using ClockFinds::Look;
        Done const act{false, false, false, "", "loot"};
        Check(ClockFinds::FindName({Cause::Fallback}, "do quest", act) == "Clock find: regular, do quest, loot",
              "find: a regular look's action");
        Check(ClockFinds::FindName({Cause::Step}, "idle", act) == "Clock find: step, idle, loot",
              "find: a standing look's action");
        Check(
            ClockFinds::FindName({.cause = Cause::Step, .paced = true}, "idle", act) == "Clock find: pace, idle, loot",
            "find: a paced look is named pace");
        // LI27j: after which checks the clock goes on
        using ClockFinds::ClockGoesOn;
        Check(!ClockGoesOn({}) && ClockGoesOn({.acted = true}) && ClockGoesOn({.asked = true}) &&
                  ClockGoesOn({.questing = true}) && ClockGoesOn({.dead = true}) && ClockGoesOn({.joining = true}),
              "clock: it goes on after a check that did something or left work without a known time");
        // LI27j: a look after one that did something comes in any case
        Check(ClockFinds::FindName({.follows = true}, "idle", act).empty(),
              "find: a look that follows one that did something is none");
        Check(
            ClockFinds::FindName({.net = true}, "idle", act) == "Clock find: net, idle, loot" &&
                ClockFinds::FindName({.net = true, .arm = "blind"}, "idle", act) == "Clock find: blind net, idle, loot",
            "find: the 30 s look is named net, a test's arm before it");
        Check(ClockFinds::FindName({Cause::Step}, "idle", {false, false, false, "", "loot", "sit none"}) ==
                  "Clock find: step, idle, loot [sit none]",
              "find: a find says what its look came to");
        // LI27k: only what no look would have brought soon goes to the world log
        Check(ClockFinds::IsLogged({.net = true}) && ClockFinds::IsLogged({.cause = Cause::Step, .net = true}) &&
                  ClockFinds::IsLogged({.cause = Cause::Timer, .habit = Due::Scan}) && !ClockFinds::IsLogged({}) &&
                  !ClockFinds::IsLogged({.paced = true}) &&
                  !ClockFinds::IsLogged({.cause = Cause::Event, .net = true}) &&
                  !ClockFinds::IsLogged({.cause = Cause::Timer, .net = true}),
              "find: the world log takes the 30 s look's and the habits'");
        // LI27k: a look only a habit brought, and what of it is the habits' own work
        {
            Due const habit = Due::Scan;
            std::string const word = "scan";
            for (Cause const cause : {Cause::Timer, Cause::Step})
                Check(ClockFinds::FindName({.cause = cause, .habit = habit}, "idle", act) ==
                          "Clock find: " + word + ", idle, loot",
                      "find: a " + word + "'s look that finds other work is one");
            Look const look{.cause = Cause::Timer, .habit = habit};
            Done own = act;
            own.habits = true;
            Check(ClockFinds::FindName(look, "idle", own).empty(), "find: a " + word + "'s own work is none");
            own.packet = "group invite";
            Check(ClockFinds::Found(look, own) == "packet group invite", "find: a packet beside its own work is one");
            own = act;
            own.habits = true;
            Check(ClockFinds::Found({.net = true}, own) == "loot", "find: a habit's work at the 30 s look is one");
            Check(!ClockFinds::Counts({Cause::Timer, BotEvents::Kill, false, false, false, false, habit}) &&
                      !ClockFinds::Counts({.cause = Cause::Event, .habit = habit}) &&
                      !ClockFinds::Counts({.cause = Cause::Hold, .habit = habit}),
                  "find: a look something else asked for is no " + word + "'s");
        }
        Check(ClockFinds::IsHabit("often") && ClockFinds::IsHabit("random") && ClockFinds::IsHabit("seldom") &&
                  ClockFinds::IsHabit("loot scan") && !ClockFinds::IsHabit("loot available") &&
                  !ClockFinds::IsHabit(""),
              "find: the habits' triggers");
        {
            std::uint32_t const start = UINT32_MAX - 3000;  // the clock wraps within the wait
            HabitWait wait{Due::Scan, start, 10000, NO_TIME};
            Check(wait.Brought(start + 10000) == Due::Scan && wait.Brought(start + 9900) == Due::Scan,
                  "habit: its time brought the look, a part of an update early too");
            Check(wait.Brought(start + 5000) == Due::Count, "habit: a look before its time is another's");
            wait.Other(20000);
            Check(wait.Brought(start + 10200) == Due::Scan, "habit: another time still far off leaves it alone");
            wait.Other(10300);
            Check(wait.Brought(start + 10200) == Due::Count, "habit: another time that has come too is not its alone");
            Check(HabitWait{}.Brought(start) == Due::Count, "habit: none named, none brought it");
        }
        // A planted wrong cause: none of these is the clock's, so no rule may call them a find
        for (Look const& look : {Look{Cause::Event}, Look{Cause::Timer}, Look{Cause::Hold},
                                 Look{Cause::Fallback, BotEvents::Kill}, Look{Cause::Step, 0, true}})
            Check(ClockFinds::FindName(look, "idle", act).empty(), "find: a look something asked for is none");
        Check(ClockFinds::FindName({Cause::Fallback}, "idle", Done{}).empty(), "find: nothing done is none");
        Check(ClockFinds::What({true, true, true, "invite", "a"}) == "command" &&
                  ClockFinds::What({false, true, true, "invite", "a"}) == "reply" &&
                  ClockFinds::What({false, false, true, "invite", "a"}) == "packet invite" &&
                  ClockFinds::What({false, false, true, "", "a"}) == "plan" &&
                  ClockFinds::What({false, false, false, "", "a"}) == "a",
              "find: command, reply, packet, plan, action");
        Check(ClockFinds::NoOpReason("random bot update") && !ClockFinds::NoOpReason("loot"), "find: the no-ops");
        // LI27c: what brings no look is no find; a request is one (a planted name must not be left out)
        for (char const* const name :
             {"xpgain", "cast failed", "group destroyed", "receive emote", "receive text emote"})
            Check(ClockFinds::LeftOutReason(name) &&
                      ClockFinds::FindName({Cause::Fallback}, "idle", Done{false, false, false, name, ""}).empty(),
                  "find: a packet left out is none");
        for (char const* const name : {"group invite", "loot roll", "trade status", "item push result"})
            Check(!ClockFinds::LeftOutReason(name) &&
                      ClockFinds::What({false, false, false, name, "a"}) == std::string("packet ") + name,
                  "find: a request is one");
        Check(ClockFinds::What({false, false, false, "xpgain", "loot"}) == "loot" && ClockFinds::NoOpReason("xp gain"),
              "find: a packet left out hides no action");
        Check(ClockFinds::ChanceName("often", "do quest") == "Chance trigger: often, do quest", "chance: name");
    }

    // LI27h: the known times outside a fight; the first of them all, the habits' (LI27k) among them
    auto const nextOf = [](KnownTimes& times, std::uint32_t nowMs)
    {
        HabitTime habit;
        std::uint32_t const other = times.NextMs(nowMs, habit);
        return std::min(other, habit.ms);
    };
    for (std::size_t kind = 0; kind < static_cast<std::size_t>(Due::Count); ++kind)
    {
        Due const due = static_cast<Due>(kind);
        std::string const which = "known time " + std::to_string(kind) + ": ";
        std::uint32_t const start = UINT32_MAX - 500;  // the clock wraps within the wait
        KnownTimes times;
        Check(nextOf(times, start) == NO_TIME, which + "none named");
        times.Name(due, start, 2000);
        Check(nextOf(times, start + 800) == 1200, which + "an earlier look does not lose it");
        Check(SleepMs(4500, nextOf(times, start + 800), byTimer) == 1200 && byTimer, which + "it ends the sleep");
        times.Name(due, start + 800, 5000);
        Check(nextOf(times, start + 800) == 1200, which + "a later time does not put it off");
        times.Name(due, start + 800, 300);
        Check(nextOf(times, start + 800) == 300, which + "a sooner one takes its place");
        Check(nextOf(times, start + 1100) == NO_TIME, which + "its look has been: forgotten");
        times.Name(due, start + 1100, 0);
        Check(nextOf(times, start + 1100) == 1, which + "due at once: the next look, no clock wrap");
        times.Name(due, start + 5000, 700);
        Check(nextOf(times, start + 5000) == 700, which + "named again after it passed between two sleeps");
    }
    {
        KnownTimes times;
        times.Name(Due::Buff, 1000, 8000);
        times.Name(Due::Errand, 1000, 250);
        Check(nextOf(times, 1000) == 250 && nextOf(times, 1250) == 7750, "known times: the first, then the other");
        KnownTimes mixed;
        HabitTime habit;
        mixed.Name(Due::Errand, 1000, 250);
        mixed.Name(Due::Scan, 1000, 100);
        Check(mixed.Ahead(Due::Errand, 1249) && !mixed.Ahead(Due::Errand, 1250) && !mixed.Ahead(Due::Walk, 1000),
              "known times: one named lies ahead until it has come");
        std::uint32_t const errand = 1u << static_cast<unsigned>(Due::Errand);
        Check(mixed.Come(1000) == 1u << static_cast<unsigned>(Due::Scan) && (mixed.Come(1300) & errand) &&
                  !KnownTimes{}.Come(1000),
              "known times: what a look was wanted for");
        Check(mixed.NextMs(1000, habit) == 250 && habit.ms == 100 && habit.due == Due::Scan,
              "known times: the habits' first stands apart");
        Check(Sooner(NO_TIME, 0) == NO_TIME && Sooner(700, 0) == 700 && Sooner(700, 300) == 300,
              "known times: a pause or a hold that is over names nothing");
        Check(WaitLeftMs(100, 500, 300) == 300 && !WaitLeftMs(100, 500, 600) && !WaitLeftMs(100, 0, 100),
              "known times: what is left of a wait");
        PlanWait wait{.lastJobMs = 1000, .asked = true, .spacingMs = 5000, .keepMs = 120000, .fallbackMs = 30000};
        Check(PlanDueMs(wait, 2000) == 4000, "plan: an ask inside the jobs' spacing waits for its end");
        Check(PlanDueMs(wait, 6000) == NO_TIME, "plan: an ask nobody takes up does not spin");
        wait.askedNew = true;
        Check(PlanDueMs(wait, 6000) == 1, "plan: a new ask past the spacing gets one look");
        wait.jobOut = true;
        Check(PlanDueMs(wait, 2000) == 119001, "plan: a job out is waited for until it is lost");
        wait = {.lastJobMs = 1000, .spacingMs = 5000, .keepMs = 120000, .fallbackMs = 30000};
        Check(PlanDueMs(wait, 2000) == 29000, "plan: a fallback status asks on its own clock");
        wait.fallbackMs = 0;
        Check(PlanDueMs(wait, 2000) == NO_TIME, "plan: nothing asked, nothing awaited");
    }

    // LI27i: drawn habits come as often as the die gave them at the regular look, whatever the looks' interval
    for (int const sides : {3, 5, 20, 300})
    {
        double const old = HabitsPerHour(true, sides, 1500, 4500);
        struct Looks
        {
            std::uint32_t minMs, maxMs;
        };
        for (Looks const looks : {Looks{250, 250}, Looks{1500, 4500}, Looks{4500, 4500}, Looks{9000, 9000}})
        {
            // A look rarer than the habit cannot take every turn
            if (looks.maxMs > 4500 && sides < 20)
                continue;
            double const drawn = HabitsPerHour(false, sides, looks.minMs, looks.maxMs);
            Check(drawn > old * 0.95 && drawn < old * 1.05,
                  "habit 1 in " + std::to_string(sides) + ", looks to " + std::to_string(looks.maxMs) +
                      " ms: " + std::to_string(drawn) + " per hour, the die " + std::to_string(old));
        }
    }
    {
        HabitTurn turn;
        turn.Draw(1000, 7000);
        Check(turn.LeftMs(1000) == 7000 && turn.LeftMs(9000) == 0, "habit: the turn comes at its time");
        turn.Draw(9000, 7000);
        Check(turn.LeftMs(9000) == 6000, "habit: the next turn runs from the last one, not from the look");
        turn.Draw(60000, 7000);
        Check(turn.LeftMs(60000) == 7000, "habit: after a long time without a look the turns start anew");
        Check(HabitGapMs(1, 3500, 0.5) == 3500 && HabitGapMs(5, 3500, 1.0) == 3500, "habit: one roll at the least");
    }

    std::cout << "bot-events selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
