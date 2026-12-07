/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of where a bot stands to use a creature or an object (StandRules.h; pathing PA46, PA.16, PA.40):
// the target's reach, the region's ring, band and front, what a region search's answer leads to, the arrival. Each
// case beside its mutant (one rule broken on purpose), which must fail it. The search itself is the core's
// (Acore::CornerPath::FindRegion, tests of the core); it is proven live by the stand scenarios and offline by
// `route check targets`.
// Usage: stand-selftest
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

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
                 "front: the search's sectors, 45 and 135 degrees (beside at 48 and 132)");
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
}  // namespace

int main()
{
    Counts counts;
    Reach(counts);
    Front(counts);
    Ring_(counts);
    Band(counts);
    After(counts);
    ByPlace(counts);
    Arrival_(counts);
    std::cout << "stand: " << counts.passed << " passed, " << counts.failures << " failed\n";
    return counts.failures ? 1 : 0;
}
