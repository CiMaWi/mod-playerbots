/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveRunRules.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>

#include "ObjectiveRunRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}
}  // namespace

using namespace Objectives;
using StatusEnd::Outcome;

int main()
{
    RunFacts run;
    run.owner = SIDE_NEUTRAL;
    Check(Judge(run).step == Step::Go, "outside: it goes there");
    for (AreaRow const& row : AREAS)
        for (Point const& point : row.points)
            for (float const radius : {60.0f, 75.0f, 80.0f, 100.0f})
            {
                float const reach = WalkReach(point, radius);
                float const aside = std::hypot(point.asideX, point.asideY);
                // Only Terokkar's towers have their foot aside, and their radius is 75
                if (aside > 0.0f && radius < 75.0f)
                    continue;
                float const room = aside > 0.0f ? 10.0f : 0.4f * radius;
                Check(reach >= room || radius < 75.0f, std::string("a walk has room to end: ") + point.word);
                Check(std::hypot(aside + reach, point.rise) <= 0.85f * radius,
                      std::string("it ends inside: ") + point.word);
            }
    Check(SetsOutAgain(Outcome::Stuck, "off_mesh", 0), "a way that failed: it sets out again");
    Check(SetsOutAgain(Outcome::Abandoned, "no_route", 1), "and once more");
    Check(!SetsOutAgain(Outcome::Stuck, "off_mesh", 2), "not for ever");
    Check(!SetsOutAgain(Outcome::Danger, "way_blocked", 0), "not into a danger");
    Check(!SetsOutAgain(Outcome::Abandoned, "trip_deaths", 0), "not after its deaths on the way");
    Check(!SetsOutAgain(Outcome::Ordered, "order", 0), "not against an order");
    run.inside = true;
    Check(Judge(run).step == Step::Hold, "inside: it holds");
    run.owner.reset();
    Check(Judge(run).step == Step::Hold, "an unknown owner is held too");
    run.owner = SIDE_HORDE;
    Check(Judge(run).step == Step::Hold, "the other side's point is worked");
    run.owner = SIDE_ALLIANCE;
    Check(Judge(run).step == Step::Next, "its own side's: the next one");
    run.locked = true;
    Check(Judge(run).step == Step::Next, "the point that closed the lock is a result, not a refusal");
    run.owner = SIDE_HORDE;
    Check(Judge(run).step == Step::End && Judge(run).outcome == Outcome::Abandoned, "locked: it leaves");
    run.locked = false;

    run.stillMs = 4 * 60 * 1000;
    Check(std::string(Judge(run).word) == "no_progress", "no progress: it leaves");
    run.inside = false;
    Check(Judge(run).step == Step::Go, "standing still counts only inside");
    run.stillMs = 0;
    run.walkMs = 20 * 60 * 1000;
    Check(Judge(run).outcome == Outcome::Stuck && Judge(run).step == Step::End, "never arrived");
    run.inside = true;
    Check(Judge(run).step == Step::Hold, "a long walk that arrived is fine");
    run.stayMs = 1000;
    run.visitMs = 1000;
    Check(Judge(run).outcome == Outcome::TimedOut && Judge(run).step == Step::End, "the visit's time is over");
    run.owner = SIDE_ALLIANCE;
    Check(Judge(run).step == Step::Next, "a result at the last moment is a result");
    run.deaths = 3;
    Check(std::string(Judge(run).word) == "deaths", "too many deaths end it");
    run.deaths = 0;
    run.stayMs = 0;
    run.owner = SIDE_HORDE;
    Check(Judge(run).step == Step::Hold, "a visit without a length ends by its work");
    run.switchedOff = true;
    Check(Judge(run).step == Step::End, "switched off: it ends");
    run.switchedOff = false;
    run.grouped = true;
    Check(std::string(Judge(run).word) == "grouped", "a person without the flag invited it: it ends");
    RunFacts far;
    far.walkMs = 30 * 60 * 1000;
    far.wayMs = WayMs(20.0f);
    Check(Judge(far).step == Step::Go, "a planned long way has twice its figure");
    far.wayMs = WayMs(1.0f);
    Check(Judge(far).step == Step::End, "a short one the rule's limit");

    Check(Progressed(50, 51, SIDE_ALLIANCE) && !Progressed(50, 50, SIDE_ALLIANCE) && Progressed(50, 49, SIDE_HORDE) &&
              !Progressed(50, 51, SIDE_HORDE),
          "progress has a direction");

    Check(Failed(Outcome::Stuck, "no_route") && Failed(Outcome::Abandoned, "deaths") &&
              Failed(Outcome::Abandoned, "no_progress") && !Failed(Outcome::Abandoned, "locked") &&
              !Failed(Outcome::Finished, "taken") && !Failed(Outcome::TimedOut, "stay_over"),
          "what speaks against the area");
    Check(GoesOn(1, false) && !GoesOn(2, false) && GoesOn(3, true), "it goes on once, or while a quest wants more");
    Check(Paused(100, 1000, 2000) == 100 && Paused(100, 1000, 61000) == 60100 && Paused(100, 0, 61000) == 100,
          "a fight stops the clock, a tick does not");

    AreaRow const& row = RowOf(Area::EasternPlaguelands);
    AreaState state;
    state.points[0].owner = SIDE_ALLIANCE;
    state.points[1].owner = SIDE_NEUTRAL;
    state.points[2].owner = SIDE_HORDE;
    std::array<PointFacts, MAX_POINTS> facts{};
    facts[0].yards = 10.0f;
    facts[1].yards = 900.0f;
    facts[2].yards = 400.0f;
    facts[3].yards = 1500.0f;
    Check(ChoosePoint(row, state, SIDE_ALLIANCE, facts) == 2u, "the nearest with work");
    Check(ChoosePoint(row, state, SIDE_HORDE, facts) == 0u, "the other side's nearest");
    facts[3].wanted = true;
    Check(ChoosePoint(row, state, SIDE_ALLIANCE, facts) == 3u, "a wanted one first, its state unknown");
    facts[3].skip = true;
    facts[2].skip = true;
    facts[1].skip = true;
    Check(!ChoosePoint(row, state, SIDE_ALLIANCE, facts), "none is left");
    Check(!ChoosePoint(RowOf(Area::Silithus), state, SIDE_ALLIANCE, facts), "an area without points has none");

    AreaState twin;
    Check(!StandardDue(twin, SIDE_HORDE), "standard: nothing known, nothing due");
    twin.holdsBoth = SIDE_HORDE;
    twin.graveyard = SIDE_ALLIANCE;
    Check(StandardDue(twin, SIDE_HORDE) && !StandardDue(twin, SIDE_ALLIANCE), "standard: due to who holds both");
    twin.graveyard = SIDE_HORDE;
    Check(!StandardDue(twin, SIDE_HORDE), "standard: planted already");
    StandardFacts standard;
    Check(JudgeStandard(standard).step == StandardStep::None, "standard: not due, the points are worked");
    standard.due = true;
    Check(JudgeStandard(standard).step == StandardStep::Fetch, "standard: due, it is fetched");
    standard.refused = true;
    Check(JudgeStandard(standard).step == StandardStep::None, "standard: another one carries it");
    standard.carrying = true;
    Check(JudgeStandard(standard).step == StandardStep::Plant, "standard: in hand, it is planted");
    standard.stayMs = 1000;
    standard.visitMs = 2000;
    Check(JudgeStandard(standard).step == StandardStep::Plant, "standard: planted whatever the time");
    standard.carrying = standard.refused = false;
    Check(std::string(JudgeStandard(standard).word) == "stay_over", "standard: not fetched after the visit's time");
    standard.stayMs = 0;
    standard.stepMs = 30 * 60 * 1000;
    Check(std::string(JudgeStandard(standard).word) == "never_arrived", "standard: the way has a limit");
    standard.grouped = true;
    Check(std::string(JudgeStandard(standard).word) == "grouped", "standard: not for an unflagged person's group");

    CarryFacts carry;
    carry.placeLeft = true;
    carry.grouped = true;
    Check(std::string(JudgeCarry(carry).word) == "grouped", "a carrier's visit ends for the same person");
    carry.grouped = false;
    Check(JudgeCarry(carry).step == CarryStep::Seek, "carry: no load in sight, it seeks");
    carry.loadInSight = true;
    Check(JudgeCarry(carry).step == CarryStep::Take, "carry: a load in sight is taken");
    carry.stayMs = 1000;
    carry.visitMs = 1000;
    Check(JudgeCarry(carry).outcome == Outcome::TimedOut, "carry: the time is over before the next load");
    carry.carrying = true;
    Check(JudgeCarry(carry).step == CarryStep::Deliver, "carry: a load in hand is brought home whatever the time");
    carry.stepMs = 20 * 60 * 1000;
    Check(JudgeCarry(carry).outcome == Outcome::Stuck, "carry: never arrived");
    carry.atDepot = true;
    Check(JudgeCarry(carry).step == CarryStep::End, "carry: a hand-in that is never taken ends too");
    carry.stepMs = 0;
    Check(JudgeCarry(carry).step == CarryStep::HandIn, "carry: at the depot it hands in");
    carry.deaths = 3;
    Check(std::string(JudgeCarry(carry).word) == "deaths", "carry: too many deaths");
    carry = {};
    carry.loadInSight = carry.placeLeft = true;
    carry.delivered = 1;
    Check(std::string(JudgeCarry(carry).word) == "delivered", "carry: done after its work");
    carry.goesOn = true;
    Check(JudgeCarry(carry).step == CarryStep::Take, "carry: the wish holds, it goes on");
    carry.loadInSight = carry.placeLeft = false;
    Check(JudgeCarry(carry).outcome == Outcome::Finished, "carry: no more loads after a delivery is a result");
    carry.delivered = 0;
    Check(JudgeCarry(carry).outcome == Outcome::Abandoned && Failed(Outcome::Abandoned, JudgeCarry(carry).word),
          "carry: no load at all speaks against the area");
    carry.switchedOff = true;
    Check(std::string(JudgeCarry(carry).word) == "off", "carry: switched off");

    Source const sources[] = {{0.0f, 0.0f, 0.0f}, {100.0f, 0.0f, 0.0f}, {300.0f, 0.0f, 0.0f}};
    Check(ChooseSource(sources, 0, 90.0f, 0.0f) == 1u, "carry: the nearest source");
    Check(ChooseSource(sources, 0b010, 90.0f, 0.0f) == 0u, "carry: one looked at is passed");
    Check(!ChooseSource(sources, 0b111, 0.0f, 0.0f), "carry: none is left");

    // What the bot's quests still want (WOP15)
    AreaRow const& towers = RowOf(Area::EasternPlaguelands);
    AreaState seen;
    Check(WantedLeft(towers, seen, SIDE_HORDE, 0b0010, 0), "a lacked point nothing is known of is worth a look");
    Check(!WantedLeft(towers, seen, SIDE_HORDE, 0b0010, 0b0010), "a tried one is not");
    Check(!WantedLeft(towers, seen, SIDE_HORDE, 0, 0), "a quest that lacks nothing wants nothing");
    seen.points[1].owner = SIDE_HORDE;
    Check(!WantedLeft(towers, seen, SIDE_HORDE, 0b0010, 0), "the own side's point gives no credit");
    Check(WantedLeft(towers, seen, SIDE_HORDE, ALL_WANTED, 0), "any other does where all are wanted");
    Check(WantedLeft(RowOf(Area::Silithus), {}, SIDE_HORDE, ALL_WANTED, 0) &&
              !WantedLeft(RowOf(Area::Silithus), {}, SIDE_HORDE, 0, 0),
          "carrying: as long as a quest wants a delivery");
    Check(Failed(Outcome::Abandoned, "no_quest"), "a giver that gave nothing keeps it away for a while");

    // A party's visit (WOP22b)
    PartyFacts party{true, 5, 3, true};
    Check(!JudgeParty(party), "a running party's visit goes on");
    party.members = 3;
    Check(!JudgeParty(party), "also with the fewest it needs");
    party.members = 2;
    Check(JudgeParty(party) && std::string(JudgeParty(party)->word) == PARTY_BROKEN,
          "too few are left: it falls apart");
    party.members = 0;
    Check(JudgeParty(party) && JudgeParty(party)->outcome == Outcome::Abandoned, "a bot out of the group goes too");
    party.members = 5;
    party.askerHere = false;
    Check(JudgeParty(party) && std::string(JudgeParty(party)->word) == PARTY_BROKEN, "the asker logged out");
    party.runs = false;
    Check(JudgeParty(party) && JudgeParty(party)->outcome == Outcome::Finished, "the party's work is done: no failure");

    std::cout << "objective-run: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
