/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of where a bot stands to use a creature or an object (StandRules.h; pathing PA46, PA.16, PA.40):
// the target's reach, the region's ring, band and front, what a region search's answer leads to, the arrival, the
// visit's ring and the sight ladder (pathing PA161). Each case beside its mutant (one rule broken on purpose), which
// must fail it. The search itself is the core's (Acore::CornerPath::FindRegion, tests of the core); it is proven live
// by the stand scenarios and offline by `route check targets`; the sight cases model it (ToySearch: the cheapest end
// of a sampled ring by straight walk and the side's price, clear of the occupants and the blind ends).
// Usage: stand-selftest [replay]; `replay` runs only the replays of marked stands (questing QU19), which fail on the
// main line's rules and stay outside the default run until their fix (QU20)
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "StandRules.h"

using namespace StandRules;

namespace
{
struct Counts
{
    int passed{0};
    int failures{0};

    void Check(bool ok, std::string const& what)
    {
        if (ok)
        {
            ++passed;
            return;
        }
        ++failures;
        std::cout << "FAIL: " << what << "\n";
    }
};

bool Near(float a, float b) { return std::fabs(a - b) < 0.001f; }

Box const MAILBOX_BOX{-0.5f, -0.4f, 0.0f, 0.5f, 0.4f, 1.5f};
float const NO_TURN[4]{0.0f, 0.0f, 0.0f, 1.0f};

// The core's reach per kind and the caller's bound (PA46, PA47)
void Reach(Counts& counts)
{
    Target const banker = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    counts.Check(Near(banker.maxYards, 8.0f) && Near(ReachYards(banker), 8.5f) && Near(banker.minYards, LEAST_YARDS),
                 "reach: a creature's 5.5 plus both sizes, less the margin; the least 1.5");
    counts.Check(!Near(MaxYards(INTERACTION_YARDS), banker.maxYards),
                 "mutant killed: the reach fixed at 5.5 (no sizes)");
    Target const floating = ForCreature(0.0f, 0.0f, 6.0f, 0.0f, 6.0f, BOT_SIZE_YARDS, 3.5f);
    counts.Check(Near(floating.maxYards, 10.5f), "reach: the caller's reach plus both sizes (G187)");
    counts.Check(!Near(3.5f, floating.maxYards), "mutant killed: the caller's reach taken centre to centre");
    Target const mailbox =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    counts.Check(mailbox.boxed && Near(mailbox.maxYards, MAILBOX_YARDS - MARGIN_YARDS),
                 "reach: a mailbox's 10 to its model box, less the margin");
    counts.Check(!Near(MaxYards(ObjectReach(OBJECT_MAILBOX)), MaxYards(INTERACTION_YARDS)),
                 "mutant killed: the mailbox's reach at 5.5");
    Target const goal = ForPlace(0.0f, 0.0f, 0.0f, 10.0f);
    counts.Check(Near(goal.maxYards, 9.5f) && goal.minYards > 0.0f, "reach: a trip's goal, its reach less the margin");
    Target const forge = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, 29.0f);
    Target const anvil = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, 3.0f);
    counts.Check(Near(forge.maxYards, FOCUS_YARDS) && Near(anvil.maxYards, 3.0f),
                 "reach: a craft station within its range and at most the kind's greatest (PA148, a forge of 30 yd)");
    counts.Check(!Near(forge.maxYards, 29.0f), "mutant killed: a station's whole range taken as its greatest");
    Target const far = ForPlace(0.0f, 0.0f, 0.0f, 30.0f);
    counts.Check(Near(far.maxYards, 29.5f), "reach: a trip's goal is no craft station (no FOCUS_YARDS bound)");
    // PA148, PA155: a visit's spot (a spawn's height, not a floor) allows for a floor SPOT_DEPTH_YARDS off it, every
    // end on such a floor within the reach in 3D; a place and a stand allow for the floor's depth
    Target const spot = ForSpot(0.0f, 0.0f, 0.0f, 17.0f);
    float const spotAcross = GreatestAcross(spot);
    counts.Check(OnTargetFloor(spot, -SPOT_DEPTH_YARDS) && OnTargetFloor(spot, SPOT_DEPTH_YARDS) &&
                     !OnTargetFloor(spot, -SPOT_DEPTH_YARDS - 0.1f) &&
                     std::sqrt(spotAcross * spotAcross + SPOT_DEPTH_YARDS * SPOT_DEPTH_YARDS) <= spot.maxYards + 0.001f,
                 "depth: a spot's floor may lie up to SPOT_DEPTH_YARDS off it, each end within its reach in 3D");
    counts.Check(!OnTargetFloor(goal, -FLOOR_DEPTH_YARDS - 0.1f) && !OnTargetFloor(goal, FLOOR_DEPTH_YARDS + 0.1f) &&
                     OnTargetFloor(spot, -FLOOR_DEPTH_YARDS - 0.1f) &&
                     GreatestAcross(goal) > GreatestAcross(ForSpot(0.0f, 0.0f, 0.0f, 10.0f)),
                 "depth: a trip's goal keeps the floor's depth; mutant killed: the spot's depth on every place");
}

// PA.40 item 4: a creature has a front, an object or a place none
void Front(Counts& counts)
{
    Target const vendor = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, BOT_SIZE_YARDS, 5.5f);
    Target const mailbox =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 5.5f);
    Target const station = ForFocus(0.0f, 0.0f, 0.0f, 1.0f, 3.0f);
    Target const goal = ForPlace(0.0f, 0.0f, 0.0f, 10.0f);
    counts.Check(vendor.faced && !mailbox.faced && !station.faced && !goal.faced,
                 "front: a creature has one; an object, a craft station and a place none");
    counts.Check(SideOf(vendor, 3.0f, 0.5f) == Side::Front && SideOf(vendor, 0.0f, 3.0f) == Side::Beside &&
                     SideOf(vendor, -3.0f, 0.5f) == Side::Behind && SideOf(mailbox, -3.0f, 0.0f) == Side::Front,
                 "front: the sides of a facing east; an object is in front everywhere");
    counts.Check(SideOf(vendor, 2.0f, 2.2f) == Side::Beside && SideOf(vendor, -2.0f, 2.2f) == Side::Beside,
                 "front: the sides, 45 and 135 degrees (beside at 48 and 132)");
    counts.Check(BEHIND_PRICE_YARDS > BESIDE_PRICE_YARDS && BESIDE_PRICE_YARDS > 0.0f,
                 "front: behind costs more than beside, beside more than in front");
    counts.Check(std::string(Word(Side::Front)) == "front" && std::string(Word(Side::Beside)) == "beside" &&
                     std::string(Word(Side::Behind)) == "behind",
                 "front: the row's side words");
}

// PA.40 items 2 and 3: each walk its own ring between the least and the greatest, the greatest keeping the core's
// check for an end anywhere on the band
void Ring_(Counts& counts)
{
    Target const banker = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    float const least = LeastAcross(banker);
    float const greatest = GreatestAcross(banker);
    float const depth = FLOOR_DEPTH_YARDS;
    counts.Check(least < greatest && std::sqrt(greatest * greatest + depth * depth) <= banker.maxYards + 0.001f,
                 "ring: an end at the greatest across, the band's depth under the target, keeps the core's reach");
    counts.Check(std::sqrt(banker.maxYards * banker.maxYards + depth * depth) > banker.maxYards,
                 "mutant killed: the greatest across taken as the 3D reach (an end under the target out of reach)");
    bool inside = true;
    bool narrow = true;
    for (int step = 0; step <= 10; ++step)
    {
        Ring const ring = DrawRing(banker, static_cast<float>(step) / 10.0f);
        inside =
            inside && ring.least >= least - 0.001f && ring.greatest <= greatest + 0.001f && ring.least <= ring.greatest;
        narrow = narrow && ring.greatest - ring.least <= RING_WIDTH_YARDS + 0.001f;
    }
    counts.Check(inside && narrow, "ring: every draw lies between the least and the greatest, a yard wide at most");
    Ring const nearest = DrawRing(banker, 0.0f);
    Ring const farthest = DrawRing(banker, 1.0f);
    counts.Check(Near(nearest.least, least) && Near(farthest.greatest, greatest) && farthest.least > nearest.greatest,
                 "ring: draws apart give rings apart (bots end at their own distances)");
    counts.Check(Near(DrawRing(banker, -1.0f).least, least) && Near(DrawRing(banker, 2.0f).greatest, greatest),
                 "ring: a draw out of [0, 1] is held to it");
    // A mailbox for the visit's 5.5 yd: its box, then the caller's bound
    Target const far =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    float const boxGreatest = GreatestAcross(far);
    bool held = true;
    for (int i = 0; i < 16; ++i)
    {
        float const angle = 2.0f * PI * static_cast<float>(i) / 16.0f;
        float const x = boxGreatest * std::cos(angle);
        float const y = boxGreatest * std::sin(angle);
        held = held && BoxYards(far, x, y, -far.depth) <= far.maxYards + 0.001f &&
               BoxYards(far, x, y, far.depth) <= far.maxYards + 0.001f;
    }
    counts.Check(held && Near(boxGreatest, far.maxYards + 0.4f),
                 "ring: a boxed object's greatest, its narrowest half plus the margin, holds the core's box check");
    float const wide = far.maxYards + 0.5f;  // mutant: the box's widest half
    counts.Check(BoxYards(far, 0.0f, wide, 0.0f) > far.maxYards, "mutant killed: a box's widest half (out of reach)");
    Target const visit =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 5.5f);
    float const capped = GreatestAcross(visit);
    counts.Check(capped < boxGreatest && std::sqrt(capped * capped + depth * depth) <= visit.capYards + 0.001f,
                 "ring: a boxed object keeps the caller's bound, centre to centre");
    Target tiny = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f);
    counts.Check(
        GreatestAcross(tiny) >= LeastAcross(tiny) && DrawRing(tiny, 0.5f).least <= DrawRing(tiny, 0.5f).greatest,
        "ring: a reach under the band's depth still gives a ring at the least");
}

// PA155: the band is what the reach allows, the height price picks the floor; an end is usable on the floor the
// search chose and within the reach (PA96: a banker's floor below him is none of his)
void Band(Counts& counts)
{
    Target const banker = ForCreature(0.0f, 0.0f, 100.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    counts.Check(Near(BandYards(banker), OuterYards(banker)) && BandYards(banker) > FLOOR_DEPTH_YARDS,
                 "band: the reach up and down, more than the target's floor: the height price picks the floor");
    counts.Check(OnTargetFloor(banker, 100.0f) && OnTargetFloor(banker, 98.0f) && OnTargetFloor(banker, 101.5f) &&
                     !OnTargetFloor(banker, 97.0f) && !OnTargetFloor(banker, 103.0f),
                 "occupants: on the target's floor, a step under and over it; a storey under or over is none");
    // a storey (2.5 yd) prices more than a walk round within a building (Ironforge vendor 5169's two walks); a
    // target 2 yd over its only floor pays the same at every end
    counts.Check(HEIGHT_PRICE * FLOOR_DEPTH_YARDS >= 50.0f, "height price: a storey costs 50 yd of walk or more");
    float const r = 0.5f * (LeastAcross(banker) + GreatestAcross(banker));
    counts.Check(Usable(banker, {r, 0.0f, 100.0f}, 100.0f) && Usable(banker, {r, 0.0f, 98.0f}, 99.2f),
                 "usable: an end on the target's floor, the ground a little under the mesh's");
    counts.Check(
        !Usable(banker, {r, 0.0f, 97.0f}, 100.0f),
        "usable: an end whose ground lookup falls 3 yd under the floor the search chose is none (vendor 5169)");
    counts.Check(!Usable(banker, {r, 0.0f, 92.4f}, 92.4f), "usable: an end on the floor 7.6 yd below him is none");
}

// PA.40 item 3, PA148: what a region search's answer leads to, one ladder (ring, whole, alone)
void After(Counts& counts)
{
    counts.Check(AfterRegion(true, true, false, true, true) == RegionStep::Take &&
                     AfterRegion(true, true, false, false, true) == RegionStep::Take &&
                     AfterRegion(false, true, false, true, true) == RegionStep::Take,
                 "after: a region point the target can be used from is taken, with or without occupants");
    counts.Check(AfterRegion(true, true, true, true, true) == RegionStep::Widen &&
                     AfterRegion(true, true, true, false, true) == RegionStep::Widen &&
                     AfterRegion(true, true, false, true, false) == RegionStep::Widen,
                 "after: the drawn ring has no usable end (a counter, a wall): ask the whole region, occupants kept");
    counts.Check(AfterRegion(false, true, true, true, true) == RegionStep::AskAlone &&
                     AfterRegion(false, true, false, true, false) == RegionStep::AskAlone,
                 "after: a crowd fills the whole region: ask again without the occupants (go near and wait)");
    counts.Check(AfterRegion(false, true, true, false, true) == RegionStep::Take,
                 "after: alone, the nearest point the target can be used from is taken");
    counts.Check(AfterRegion(false, true, true, false, false) == RegionStep::Unreachable &&
                     AfterRegion(false, true, false, false, false) == RegionStep::Unreachable,
                 "after: alone, an end off the band or out of reach (found or nearest): not reachable from here");
    counts.Check(AfterRegion(true, false, false, true, false) == RegionStep::Unreachable &&
                     AfterRegion(false, false, true, false, true) == RegionStep::Unreachable,
                 "after: no way: not reachable from here, not asked again");
    // PA115e: the drawn ring's way beyond the approach's bound asks the whole region; the whole region's does not widen
    counts.Check(AfterRegion(true, false, false, false, false, false, true) == RegionStep::Widen &&
                     AfterRegion(true, false, true, true, false, false, true) == RegionStep::Widen &&
                     AfterRegion(false, false, false, false, false, false, true) == RegionStep::Unreachable &&
                     AfterRegion(false, false, false, true, false, false, true) == RegionStep::Unreachable,
                 "after: no way on the drawn ring within the bound: ask the whole region; none there: not reachable");
    // PA155: the drawn ring's usable end off the target's floor asks the whole region; the whole region's answer has no
    // further rung for it; the cheaper of the two by cost
    counts.Check(AfterRegion(true, true, false, true, true, true) == RegionStep::Widen &&
                     AfterRegion(true, true, false, false, true, true) == RegionStep::Widen &&
                     AfterRegion(false, true, false, true, true, true) == RegionStep::Take &&
                     AfterRegion(true, true, true, false, true, true) == RegionStep::Widen,
                 "after: a usable end on the drawn ring off the target's floor asks the whole region as well");
    counts.Check(TakesWhole(RegionStep::Take, 35.5f, 40.0f) && TakesWhole(RegionStep::Take, 40.0f, 40.0f) &&
                     !TakesWhole(RegionStep::Take, 41.0f, 40.0f) && !TakesWhole(RegionStep::AskAlone, 10.0f, 40.0f) &&
                     !TakesWhole(RegionStep::Unreachable, 10.0f, 40.0f),
                 "after: the whole region's end is taken only where it is one and costs no more than the ring's");
    // mutant: the whole region asked for every ring's end (the off-floor test inverted)
    counts.Check(AfterRegion(true, true, false, true, true, false) == RegionStep::Take,
                 "mutant killed: a ring's end on the target's floor asks the whole region");
    // mutant: a found end taken without the band (PA148: an end over an anvil's floor was walked to)
    counts.Check(AfterRegion(false, true, false, false, false) != RegionStep::Take,
                 "mutant killed: a found end off the band is taken");
    Target const banker = ForCreature(0.0f, 0.0f, 100.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    counts.Check(
        !OffFloor(banker, 100.6f) && !OffFloor(banker, 99.0f) && OffFloor(banker, 101.5f) && OffFloor(banker, 98.0f),
        "after: an end's floor more than a yard under or over the target's place is off its floor");
    Ring const whole = WholeRing(banker);
    bool covers = true;
    for (int step = 0; step <= 10; ++step)
    {
        Ring const ring = DrawRing(banker, static_cast<float>(step) / 10.0f);
        covers = covers && ring.least >= whole.least - 0.001f && ring.greatest <= whole.greatest + 0.001f;
    }
    counts.Check(covers && whole.least < whole.greatest, "whole: every drawn ring lies in the whole region");
}

// PA47 (continued): occupants by place, the spacing beyond the body's width
void ByPlace(Counts& counts)
{
    counts.Check(APART_YARDS - ARRIVE_YARDS >= BODY_YARDS,
                 "spacing: one bot an arrival's width off its end stays a body from the next end");
    Target const bankerA = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 5.5f);
    Target const bankerB = ForCreature(0.0f, 4.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 5.5f);
    std::array<float, 3> const claimForB{5.5f, 3.0f, 0.0f};
    counts.Check(CountsFor(bankerB, claimForB[0], claimForB[1], claimForB[2]) &&
                     CountsFor(bankerA, claimForB[0], claimForB[1], claimForB[2]),
                 "by place: a claim at the neighbouring banker's end counts for both");
    Target const tripEnd = ForPlace(0.0f, 0.0f, 0.0f, 10.0f);
    counts.Check(CountsFor(tripEnd, 4.0f, 1.0f, 0.0f) && CountsFor(bankerA, 4.0f, 1.0f, 0.0f) &&
                     !CountsFor(bankerA, 30.0f, 0.0f, 0.0f),
                 "by place: a trip's end and an approach at one place count each other's ends, not far ones");
    counts.Check(OccupantYards(bankerA) > GreatestAcross(bankerA) + BODY_YARDS,
                 "by place: the occupants reach a body beyond the region");
}

// G350, PA96: the approach arrives on its end, and answers There only where the core's own check passes from the
// bot, on its end's floor. Each case beside its mutant
void Arrival_(Counts& counts)
{
    float const end[3]{2.89f, 0.0f, 0.0f};
    counts.Check(PointYards(1.07f, 0.0f, 0.0f, end[0], end[1], end[2]) > ARRIVE_YARDS,
                 "arrival: a bot near the target but off its end has not arrived");
    counts.Check(PointYards(2.6f, 0.2f, 0.8f, end[0], end[1], end[2]) <= ARRIVE_YARDS,
                 "arrival: on its end, the feet 0.8 yd off the mesh's height, the bot has arrived");
    counts.Check(PointYards(2.89f, 0.1f, 4.0f, end[0], end[1], end[2]) > ARRIVE_YARDS,
                 "arrival: over its end on another floor the bot has not arrived");
    Target const banker = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    auto const arrive = [&banker](std::array<float, 3> const& point, std::array<float, 3> const& bot, bool old)
    {
        return Arrive(PointYards(bot[0], bot[1], bot[2], point[0], point[1], point[2]),
                      [&] { return old || Reaches(banker, point, bot); });
    };
    std::array<float, 3> const edge{7.9f, 0.0f, 0.0f};
    std::array<float, 3> const under{8.3f, 0.0f, -1.9f};
    counts.Check(arrive(edge, under, false) == Arrival::Short,
                 "arrive: on its end beyond the core's reach the approach ends, no walk to where it stands");
    counts.Check(arrive(edge, under, true) == Arrival::There, "mutant killed: on its end, whatever the core");
    counts.Check(arrive(edge, {7.7f, 0.2f, 0.3f}, false) == Arrival::There, "arrive: on its end within reach, There");
    counts.Check(arrive({1.0f, 0.5f, -7.65f}, {1.0f, 0.5f, -9.55f}, false) == Arrival::Short,
                 "arrive: under an end a floor away, 9.6 yd off, the approach ends");
    int asks = 0;
    Arrival const walking = Arrive(3.0f,
                                   [&asks]
                                   {
                                       ++asks;
                                       return true;
                                   });
    counts.Check(walking == Arrival::Walk && asks == 0, "arrive: the core is asked only on the end");
    Target const mailbox =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    std::array<float, 3> const far{9.8f, 0.0f, 0.0f};
    counts.Check(Reaches(mailbox, far, far) && Distance(far[0], far[1], far[2], 0.0f, 0.0f, 0.0f) > mailbox.maxYards,
                 "arrive: a boxed object's reach measured to its box, not centre to centre");
}
// PA161: a visit's ring lies near the target (VisitDraw): its middle between the least and TALK_YARDS, never on the
// target
void Visit(Counts& counts)
{
    Target const banker = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    float const least = LeastAcross(banker);
    bool inside = true;
    for (int step = 0; step <= 10; ++step)
    {
        Ring const ring = DrawRing(banker, VisitDraw(banker, static_cast<float>(step) / 10.0f));
        float const middle = (ring.least + ring.greatest) * 0.5f;
        inside = inside && ring.least >= least - 0.001f && middle <= TALK_YARDS + 0.001f &&
                 ring.greatest <= TALK_YARDS + RING_WIDTH_YARDS * 0.5f + 0.001f;
    }
    Ring const farthest = DrawRing(banker, VisitDraw(banker, 1.0f));
    counts.Check(inside && Near(farthest.greatest, TALK_YARDS + RING_WIDTH_YARDS * 0.5f),
                 "visit: every drawn ring from the least (never on the target) to TALK_YARDS; the farthest reaches it");
    counts.Check(DrawRing(banker, 1.0f).greatest > TALK_YARDS + RING_WIDTH_YARDS,
                 "mutant killed: the whole draw (before PA161) puts a ring beyond the talking distance");
    Target const anvil = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, 3.0f);
    counts.Check(GreatestAcross(anvil) < TALK_YARDS && Near(VisitDraw(anvil, 0.7f), 0.7f) &&
                     Near(VisitDraw(banker, -1.0f), 0.0f),
                 "visit: a target whose region lies within TALK_YARDS keeps its whole draw");
}

// The sight cases' model of the core's region search (Acore::CornerPath::FindRegion): ends sampled on a ring round the
// target at 0 (radius RING_YARDS, every degree, the sectors' bounds among them), the cheapest by straight walk from the
// bot plus the price of its search sector (a creature's: SEARCH_FRONT_DEGREES, SEARCH_BEHIND_DEGREES; on a bound the
// cheaper), none within APART_YARDS of an occupant or BLIND_APART_YARDS of a blind end
struct ToyAnswer
{
    RegionStep step{RegionStep::Unreachable};
    std::array<float, 3> end{};
    bool shortOf{false};
};

constexpr float RING_YARDS = 3.0f;

struct ToySearch
{
    Target target;
    std::array<float, 2> from{};
    std::vector<std::array<float, 3>> occupants;
    float beside{BESIDE_PRICE_YARDS};
    float behind{BEHIND_PRICE_YARDS};
    float frontDegrees{SEARCH_FRONT_DEGREES};  // mutant: the sides' own bounds (FRONT_DEGREES, BEHIND_DEGREES)
    float behindDegrees{SEARCH_BEHIND_DEGREES};
    bool priced{true};    // mutant: false charges no side
    bool nearest{false};  // the search falls short of the region: its answer is the region's nearest point

    ToyAnswer operator()(std::vector<std::array<float, 3>> const& blind) const
    {
        ToyAnswer answer;
        float least = 1e9f;
        for (int step = 0; step < 360; ++step)
        {
            float const angle = static_cast<float>(step) * PI / 180.0f;
            std::array<float, 3> const end{RING_YARDS * std::cos(angle), RING_YARDS * std::sin(angle), 0.0f};
            bool free = true;
            for (std::array<float, 3> const& occupant : occupants)
                free = free && Distance(end[0], end[1], 0.0f, occupant[0], occupant[1], 0.0f) >= APART_YARDS;
            for (std::array<float, 3> const& point : blind)
                free = free && Distance(end[0], end[1], 0.0f, point[0], point[1], 0.0f) >= BLIND_APART_YARDS;
            if (!free)
                continue;
            float cost = Distance(end[0], end[1], 0.0f, from[0], from[1], 0.0f);
            // the sector by whole degrees, so a bound is one sample and not a float either side of it
            float const degrees = std::round(OffFacing(target, end[0], end[1]));
            if (priced && target.faced)
                cost += degrees <= frontDegrees ? 0.0f : (degrees <= behindDegrees ? beside : behind);
            if (cost < least)
            {
                least = cost;
                answer.step = RegionStep::Take;
                answer.end = end;
            }
        }
        answer.shortOf = nearest && answer.step == RegionStep::Take;
        return answer;
    }
};

ToySearch Toy(Target const& target, float x, float y)
{
    ToySearch search;
    search.target = target;
    search.from = {x, y};
    return search;
}

template <class SeesFn>
ToyAnswer Pick(ToySearch const& search, SeesFn&& sees, Sight& sight)
{
    return AskInSight<ToyAnswer>(search, sees, sight);
}

bool SeesAll(std::array<float, 3> const&) { return true; }

// PA161: the front first, sight asked for a few ends of one visit, two bots on two spots. Each beside its mutant
void Sight_(Counts& counts)
{
    counts.Check(AfterSight(true, true, 1) == SightStep::Take && AfterSight(true, false, 1) == SightStep::AskAgain &&
                     AfterSight(true, false, MAX_SIGHT_ASKS) == SightStep::TakeBest &&
                     AfterSight(false, false, 2) == SightStep::TakeBest,
                 "sight: an end in sight is taken, a blind one asks again until the asks are spent, then the first");
    Target const vendor = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, BOT_SIZE_YARDS, 5.5f);
    // 1. the front free: a bot from behind the target walks round to its front
    ToySearch const fromBehind = Toy(vendor, -10.0f, 0.0f);
    Sight sight;
    ToyAnswer const front = Pick(fromBehind, SeesAll, sight);
    float const frontYards = Distance(front.end[0], front.end[1], 0.0f, 0.0f, 0.0f, 0.0f);
    counts.Check(front.step == RegionStep::Take && SideOf(vendor, front.end[0], front.end[1]) == Side::Front &&
                     sight.seen && sight.asks == 1 && frontYards >= LeastAcross(vendor) && frontYards <= TALK_YARDS,
                 "front free: a bot from behind takes the front, in sight at the first ask, near the target");
    ToySearch oldPrices = fromBehind;
    oldPrices.beside = 3.0f;
    oldPrices.behind = 10.0f;
    Sight oldSight;
    ToyAnswer const old = Pick(oldPrices, SeesAll, oldSight);
    counts.Check(SideOf(vendor, old.end[0], old.end[1]) != Side::Front,
                 "mutant killed: the prices before PA161 (3 and 10 yd) leave a bot from behind beside the target");
    // 2. the front behind a wall (every end east of the target blind): the nearest side end in sight, not behind
    auto const wall = [](std::array<float, 3> const& end) { return end[0] <= 0.0f; };
    ToySearch const fromFlank = Toy(vendor, 0.0f, 10.0f);
    Sight walled;
    ToyAnswer const side = Pick(fromFlank, wall, walled);
    counts.Check(side.step == RegionStep::Take && wall(side.end) && walled.seen &&
                     SideOf(vendor, side.end[0], side.end[1]) == Side::Beside && walled.asks <= MAX_SIGHT_ASKS,
                 "front walled: the nearest end beside the target in sight, within MAX_SIGHT_ASKS asks");
    Sight unasked;
    ToyAnswer const blindFront = Pick(fromFlank, SeesAll, unasked);
    counts.Check(!wall(blindFront.end), "mutant killed: without sight the end behind the wall is taken");
    // 3. no candidate with sight: the first end (the cheapest) is taken, marked out of sight; the asks bounded
    int tests = 0;
    auto const never = [&tests](std::array<float, 3> const&)
    {
        ++tests;
        return false;
    };
    Sight none;
    ToyAnswer const best = Pick(fromFlank, never, none);
    counts.Check(best.step == RegionStep::Take && Near(best.end[0], blindFront.end[0]) &&
                     Near(best.end[1], blindFront.end[1]) && !none.seen && none.asks == MAX_SIGHT_ASKS &&
                     tests == static_cast<int>(MAX_SIGHT_ASKS),
                 "no sight: the first end is taken out of sight (no refusal), after MAX_SIGHT_ASKS sight tests");
    counts.Check(AfterSight(true, false, MAX_SIGHT_ASKS * 10) != SightStep::AskAgain,
                 "mutant killed: an ask without bound (AskAgain past MAX_SIGHT_ASKS)");
    // 4. two bots: the second's occupants hold the first's end, so it takes another, APART_YARDS off
    Sight firstSight;
    ToyAnswer const first = Pick(fromBehind, SeesAll, firstSight);
    ToySearch second = fromBehind;
    second.occupants.push_back(first.end);
    Sight secondSight;
    ToyAnswer const next = Pick(second, SeesAll, secondSight);
    float const apart = Distance(first.end[0], first.end[1], 0.0f, next.end[0], next.end[1], 0.0f);
    counts.Check(next.step == RegionStep::Take && apart >= APART_YARDS, "two bots: two spots, APART_YARDS apart");
    ToySearch const ignoring = fromBehind;
    Sight ignoringSight;
    ToyAnswer const same = Pick(ignoring, SeesAll, ignoringSight);
    counts.Check(Near(same.end[0], first.end[0]) && Near(same.end[1], first.end[1]),
                 "mutant killed: occupants ignored, the second bot takes the first's spot");
    // 5. never on the target: every end taken here lies at or beyond the least (Visit: every ring from the least)
    counts.Check(frontYards >= LeastAcross(vendor) &&
                     Distance(side.end[0], side.end[1], 0.0f, 0.0f, 0.0f, 0.0f) >= LeastAcross(vendor) &&
                     Distance(next.end[0], next.end[1], 0.0f, 0.0f, 0.0f, 0.0f) >= LeastAcross(vendor),
                 "never on the target: every end at or beyond the least");
    // 6. an object has no front: no side pays, the nearest end is taken
    Target const mailbox =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    ToySearch const toMailbox = Toy(mailbox, -10.0f, 0.0f);
    Sight mailSight;
    ToyAnswer const mail = Pick(toMailbox, SeesAll, mailSight);
    counts.Check(mail.end[0] < -2.9f && SideOf(mailbox, mail.end[0], mail.end[1]) == Side::Front,
                 "object: no front, the end nearest the bot (behind its facing) is taken and counts as in front");
    Target faced = mailbox;
    faced.faced = true;
    ToySearch const facedMailbox = Toy(faced, -10.0f, 0.0f);
    Sight facedSight;
    counts.Check(Pick(facedMailbox, SeesAll, facedSight).end[0] > 0.0f,
                 "mutant killed: an object charged a creature's front walks round it");
    // 7. the region's nearest point (the search fell short of the region): taken as it is, its sight not asked (blind
    //    discs cannot bring a region the search does not reach), the row's word nearest, not out_of_sight (PA161d)
    ToySearch shortOfRegion = fromFlank;
    shortOfRegion.nearest = true;
    int nearTests = 0;
    auto const blindNear = [&nearTests](std::array<float, 3> const&)
    {
        ++nearTests;
        return false;
    };
    Sight nearSight;
    ToyAnswer const near = Pick(shortOfRegion, blindNear, nearSight);
    counts.Check(near.step == RegionStep::Take && near.shortOf && nearSight.asks == 0 && nearTests == 0 &&
                     std::string(TakenWord(near.shortOf, nearSight.seen, false, false)) == "nearest",
                 "nearest: the region's nearest point is taken without a sight ask, its row's word nearest");
    ToySearch unmarked = shortOfRegion;
    unmarked.nearest = false;
    nearTests = 0;
    Sight unmarkedSight;
    ToyAnswer const asked = Pick(unmarked, blindNear, unmarkedSight);
    counts.Check(nearTests == static_cast<int>(MAX_SIGHT_ASKS) &&
                     std::string(TakenWord(asked.shortOf, unmarkedSight.seen, false, false)) == "out_of_sight",
                 "mutant killed: a nearest point asked as a ring's end: every sight test spent, out_of_sight");
    // 8. pathing PA167: a bot from the flank walks round to the front's nearest point, the search sector's bound, which
    // lies SIDE_MARGIN_DEGREES inside the front SideOf names: the row says front, and so does the place the bot may
    // reach within ARRIVE_YARDS of the end, turned away from the front
    Sight flankSight;
    ToyAnswer const flank = Pick(fromFlank, SeesAll, flankSight);
    float const flankDegrees = OffFacing(vendor, flank.end[0], flank.end[1]);
    float const arrival = std::asin(ARRIVE_YARDS / RING_YARDS) * 180.0f / PI;
    float const reached = (flankDegrees + arrival) * PI / 180.0f;
    counts.Check(flank.step == RegionStep::Take && std::fabs(flankDegrees - SEARCH_FRONT_DEGREES) < 0.5f &&
                     SideOf(vendor, flank.end[0], flank.end[1]) == Side::Front &&
                     SideOf(vendor, RING_YARDS * std::cos(reached), RING_YARDS * std::sin(reached)) == Side::Front &&
                     FRONT_DEGREES - flankDegrees >= SIDE_MARGIN_DEGREES - 0.5f,
                 "flank: the end at the search front's bound, inside the front by the margin, the arrival too");
    ToySearch edged = fromFlank;
    edged.frontDegrees = FRONT_DEGREES;
    edged.behindDegrees = BEHIND_DEGREES;
    Sight edgedSight;
    ToyAnswer const edge = Pick(edged, SeesAll, edgedSight);
    counts.Check(std::fabs(OffFacing(vendor, edge.end[0], edge.end[1]) - FRONT_DEGREES) < 0.5f,
                 "mutant killed: with the sides' own bounds the flank's end lies on the front's edge, where rounding "
                 "names the side");
    counts.Check(SEARCH_FRONT_DEGREES < FRONT_DEGREES && SEARCH_BEHIND_DEGREES < BEHIND_DEGREES &&
                     SEARCH_FRONT_DEGREES > 0.0f && SEARCH_FRONT_DEGREES < 90.0f && SEARCH_BEHIND_DEGREES > 90.0f &&
                     SEARCH_BEHIND_DEGREES < 180.0f,
                 "sectors: the search's inside the sides, within the core's bounds (0 < front < 90 < behind < 180)");
}

// PA161d: an object's floor over its base. A smithy's forge (Goldshire's, 4090): its base on the ground, the building's
// floor 1.86 yd over it, both layers of the mesh at its place; the smith stands on the building's floor
void Lift_(Counts& counts)
{
    std::vector<float> const twoLayers{56.5f, 58.36f};
    float const lift = LiftOf(56.5f, twoLayers);
    counts.Check(Near(lift, 1.86f), "lift: of two layers at an object's place, the floor over its base");
    counts.Check(Near(LiftOf(56.5f, {56.4f, 56.5f}), 0.0f) && Near(LiftOf(56.5f, {59.5f}), 0.0f) &&
                     Near(LiftOf(56.5f, {}), 0.0f),
                 "lift: none for a base on its floor, a storey over it, or no floor at its place");
    Target forge = ForFocus(-9460.0f, 94.2f, 56.5f, 0.0f, FOCUS_YARDS);
    forge.lift = lift;
    counts.Check(
        Near(FloorZ(forge), 58.36f) && !OffFloor(forge, 58.36f) && OffFloor(forge, 56.5f) &&
            OnTargetFloor(forge, 58.4f) && Reaches(forge, {-9457.0f, 94.2f, 58.36f}, {-9457.0f, 94.2f, 58.36f}),
        "lift: an end on the smithy's floor is on the forge's floor and reaches it, the ground under it is off");
    Target based = forge;
    based.lift = 0.0f;
    counts.Check(OffFloor(based, 58.36f),
                 "mutant killed: the base as the forge's floor puts the smithy's floor off it (PA161b's far ends)");
    auto const nearestLayer = [](float base, std::vector<float> const& floors)
    {
        float best = 1e9f;
        float pick = base;
        for (float const floor : floors)
            if (std::fabs(floor - base) < best)
            {
                best = std::fabs(floor - base);
                pick = floor;
            }
        return pick - base;
    };
    counts.Check(!Near(nearestLayer(56.5f, twoLayers), lift),
                 "mutant killed: the layer nearest the base taken (the ground under the smithy's floor)");
}

// Replays of marked stands (questing QU19): a mark's target, the stand row's ring and where the bot came from,
// searched by the sight cases' model widened to the ring's band (every degree, every quarter yard from the least to
// the greatest; the cheapest end by straight walk plus its search sector's price, as ToySearch). Each prints the
// cheapest end per sector, so the taken end's weight stands beside the others', and expects the end on the side the
// bot came from. Read from the night: the target, its facing, the ring (the row's least and reach) and the bot's last
// turn before its straight walk to the ring (the trail's, where the core's search on that night's mesh turns too:
// `corner region`, QU19's notes). Modelled: the walk from that turn is straight and the creature no obstacle (the
// mesh holds no creature: the core's way at #22 passes within a yard of the deputy's centre). Not modelled: the mesh
// itself, the sight asks, occupants
struct Replay
{
    char const* name;
    float x;  // the target's place (world yards); the replay moves it to 0, 0
    float y;
    float facing;
    float fromX;  // the bot's last turn before its straight walk to the ring (world yards)
    float fromY;
    float least;  // the stand row's ring
    float greatest;
};

struct ReplayEnd
{
    bool found{false};
    float x{0.0f};
    float y{0.0f};
    float walk{0.0f};
    float price{0.0f};

    float Cost() const { return walk + price; }
};

void PrintEnd(char const* what, Target const& target, ReplayEnd const& end)
{
    if (!end.found)
    {
        std::printf("    %-14s none\n", what);
        return;
    }
    float const degrees = std::atan2(end.y, end.x) * 180.0f / PI;
    std::printf("    %-14s %.2f yd at %6.1f deg (%5.1f off the facing, %s): walk %5.1f + price %4.1f = %5.1f\n", what,
                std::sqrt(end.x * end.x + end.y * end.y), degrees, OffFacing(target, end.x, end.y),
                Word(SideOf(target, end.x, end.y)), end.walk, end.price, end.Cost());
}

void ReplayOne(Replay const& replay, Counts& counts)
{
    Target target;
    target.facing = replay.facing;
    target.faced = true;
    float const fromX = replay.fromX - replay.x;
    float const fromY = replay.fromY - replay.y;
    ReplayEnd taken;
    ReplayEnd sectors[3];  // the cheapest end in front, beside and behind (the search's sectors)
    int const radii = static_cast<int>(std::ceil((replay.greatest - replay.least) / 0.25f));
    for (int step = 0; step < 360; ++step)
    {
        float const angle = static_cast<float>(step) * PI / 180.0f;
        for (int ring = 0; ring <= radii; ++ring)
        {
            float const across = ring == radii ? replay.greatest : replay.least + 0.25f * static_cast<float>(ring);
            ReplayEnd end;
            end.found = true;
            end.x = across * std::cos(angle);
            end.y = across * std::sin(angle);
            end.walk = Distance(end.x, end.y, 0.0f, fromX, fromY, 0.0f);
            // the sector by whole degrees, as ToySearch
            float const degrees = std::round(OffFacing(target, end.x, end.y));
            int const sector = degrees <= SEARCH_FRONT_DEGREES ? 0 : (degrees <= SEARCH_BEHIND_DEGREES ? 1 : 2);
            end.price = sector == 0 ? 0.0f : (sector == 1 ? BESIDE_PRICE_YARDS : BEHIND_PRICE_YARDS);
            if (!sectors[sector].found || end.Cost() < sectors[sector].Cost())
                sectors[sector] = end;
            if (!taken.found || end.Cost() < taken.Cost())
                taken = end;
        }
    }
    Side const came = SideOf(target, fromX, fromY);
    Side const took = SideOf(target, taken.x, taken.y);
    std::printf("replay %s: ring %.2f to %.2f yd, the bot from %.1f yd at %.1f deg (%s)\n", replay.name, replay.least,
                replay.greatest, std::sqrt(fromX * fromX + fromY * fromY), std::atan2(fromY, fromX) * 180.0f / PI,
                Word(came));
    PrintEnd("front sector", target, sectors[0]);
    PrintEnd("beside sector", target, sectors[1]);
    PrintEnd("behind sector", target, sectors[2]);
    PrintEnd("taken", target, taken);
    counts.Check(took == came, std::string("replay ") + replay.name + ": the end on the side the bot came from (" +
                                   Word(came) + "), taken " + Word(took));
}

// The marks (QU19): #22, Northshire's abbey (lab25-20261210-152743, the bot Trenz): it walked past Deputy Willem (823)
// and talked to him from the other side, on both walks to him (rows 1796917678679 and 1796917708383; the mark fell
// on the second). #3053, Stormwind (lab25-20261210-173108, Trenz, row 1796945866760): it walked behind a counter to
// Clavicus Knavingham (14722); the bot came onto his floor up a ramp and in front of him, so the side is not what
// went wrong there: the counter lies in no data the server holds (no game object but a sign within 15 yd; the
// mesh's floor runs straight from the ramp's top to the end) and is not modelled. This case passes
int Replays()
{
    Counts counts;
    Replay const replays[]{
        {"#22 first walk", -8947.64f, -132.32f, 3.334f, -8924.1f, -135.7f, 2.05f, 3.05f},
        {"#22 second walk", -8947.64f, -132.32f, 3.334f, -8919.7f, -137.3f, 2.3f, 3.3f},
        {"#3053", -8942.03f, 785.8f, 0.209f, -8934.7f, 788.5f, 1.5f, 2.28f},
    };
    for (Replay const& replay : replays)
        ReplayOne(replay, counts);
    std::cout << "stand replay: " << counts.passed << " passed, " << counts.failures << " failed\n";
    return counts.failures ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string(argv[1]) == "replay")
        return Replays();
    Counts counts;
    Reach(counts);
    Front(counts);
    Ring_(counts);
    Band(counts);
    After(counts);
    ByPlace(counts);
    Arrival_(counts);
    Visit(counts);
    Sight_(counts);
    Lift_(counts);
    std::cout << "stand: " << counts.passed << " passed, " << counts.failures << " failed\n";
    return counts.failures ? 1 : 0;
}
