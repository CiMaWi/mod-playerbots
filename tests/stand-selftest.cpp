/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of where a bot stands to use a creature or an object (StandRules.h; pathing PA46, PA.16, PA.40):
// the target's reach, the region's ring and band, what a region search's answer leads to, the arrival, the visit's
// ring and the stand row's side (questing QU.16: CameFrom, SideWord). Each case
// beside its mutant (one rule broken on purpose), which must fail it. The search itself is the core's
// (Acore::CornerPath::FindRegion, tests of the core); it is proven live by the stand scenarios and offline by `route
// check targets`; the side cases model it (ToySearch: the cheapest end of a sampled ring by straight walk, clear of
// the occupants).
// Usage: stand-selftest [replay]; `replay` runs only the replays of marked stands (questing QU19), which the default
// run holds too
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "StandRules.h"
#include "WaterStandRules.h"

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

// Questing QU.16: the stand row's side of the target, near or far of where the bot came from along its way
void Came_(Counts& counts)
{
    Target const vendor = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, BOT_SIZE_YARDS, 5.5f);
    // a straight way from the west to the target's west side: the last point 8 yd out is the way's second
    std::vector<std::array<float, 3>> const straight{{-20.0f, 0.0f, 0.0f}, {-10.0f, 0.0f, 0.0f}, {-3.0f, 0.0f, 0.0f}};
    float const straightCame = CameFrom(straight, vendor);
    counts.Check(Near(std::fabs(straightCame), 180.0f) &&
                     std::string(SideWord(straightCame, Bearing(vendor, -3.0f, 0.0f))) == "near",
                 "came from: a straight way from the west ends near, on the target's west side");
    // a way bending round the target: from the east past its north-east to its west side
    std::vector<std::array<float, 3>> const round{
        {20.0f, 0.0f, 0.0f}, {8.0f, 8.0f, 0.0f}, {-2.0f, 2.0f, 0.0f}, {-3.0f, 0.0f, 0.0f}};
    float const roundCame = CameFrom(round, vendor);
    float const roundEnd = Bearing(vendor, -3.0f, 0.0f);
    counts.Check(Near(roundCame, 45.0f) && std::string(SideWord(roundCame, roundEnd)) == "far",
                 "came from: a way bending round the target, its last point 8 yd out north-east: the west end is far");
    float const lastBearing = Bearing(vendor, round.back()[0], round.back()[1]);
    counts.Check(std::string(SideWord(lastBearing, roundEnd)) != "far",
                 "mutant killed: the bearing of the way's last point calls the bent way's end near");
    // a way starting within COME_YARDS: its first point, east of the target, though the bot walked round to the west
    std::vector<std::array<float, 3>> const close{{5.0f, 0.0f, 0.0f}, {0.0f, 3.5f, 0.0f}, {-3.0f, 0.0f, 0.0f}};
    float const closeCame = CameFrom(close, vendor);
    counts.Check(
        Near(closeCame, 0.0f) && std::string(SideWord(closeCame, roundEnd)) == "far",
        "came from: a way within COME_YARDS takes its first point: the west end of a bot from the east is far");
    counts.Check(std::string(SideWord(Bearing(vendor, close.back()[0], close.back()[1]), roundEnd)) != "far",
                 "mutant killed: the last point's bearing calls the west end of a bot from the east near");
    // 90 degrees is near, beyond it far; the bearings wrap at +/-180
    counts.Check(std::string(SideWord(0.0f, 90.0f)) == "near" && std::string(SideWord(0.0f, -90.0f)) == "near" &&
                     std::string(SideWord(0.0f, 91.0f)) == "far" && std::string(SideWord(170.0f, -170.0f)) == "near" &&
                     std::string(SideWord(-135.0f, 135.0f)) == "near" &&
                     std::string(SideWord(-179.0f, 1.0f)) == "far" && std::string(SideWord(-45.0f, 136.0f)) == "far",
                 "side: within 90 degrees near, beyond far, across +/-180 too");
    float const unwrapped = std::fabs(135.0f - -135.0f);
    counts.Check(unwrapped > 90.0f,
                 "mutant killed: the bearings' difference unwrapped (270 degrees) calls that end far");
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
    // A mailbox for a caller's 20 yd: as far as its box check reaches (pathing PA208b, LOOKS L-28), the corner of its
    // box grown by the margin-kept reach on each axis (GameObject::IsAtInteractDistance), turned with it
    Target const far =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    float const boxGreatest = GreatestAcross(far);
    float const cornerX = MAILBOX_BOX.maxX + far.maxYards;
    float const cornerY = MAILBOX_BOX.maxY + far.maxYards;
    counts.Check(Near(boxGreatest, std::sqrt(cornerX * cornerX + cornerY * cornerY)) &&
                     Near(BoxYards(far, cornerX, cornerY, 0.0f), far.maxYards) &&
                     InReach(far, {cornerX, cornerY, -far.depth}) &&
                     !InReach(far, {cornerX * 1.06f, cornerY * 1.06f, 0.0f}),
                 "ring: a boxed object's greatest is its grown box's corner, which the core's box check passes");
    counts.Check(far.maxYards + 0.4f < boxGreatest - 1.0f,
                 "mutant killed: the box's narrowest half plus the margin (the corners the core allows lost)");
    counts.Check(
        !InReach(far, {0.0f, boxGreatest, 0.0f}) && InReach(far, {0.0f, far.maxYards + 0.4f, 0.0f}),
        "ring: on other bearings the ring runs beyond the box check (SightedFloor keeps only points in reach)");
    float const eighth[4]{0.0f, 0.0f, 0.38268343f, 0.92387953f};  // 45 degrees about the vertical
    Target const turned =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, eighth, 0.4f, BOT_SIZE_YARDS, 20.0f);
    float const c = 0.70710678f;
    std::array<float, 3> const turnedCorner{c * cornerX - c * cornerY, c * cornerX + c * cornerY, 0.0f};
    counts.Check(Near(GreatestAcross(turned), boxGreatest) &&
                     Near(BoxYards(turned, turnedCorner[0], turnedCorner[1], 0.0f), turned.maxYards) &&
                     !Near(BoxYards(far, turnedCorner[0], turnedCorner[1], 0.0f), far.maxYards),
                 "ring: a turned box's corner turns with it, the box check passes it there");
    // a quest object's small box (book 176192: about 0.7 by 0.34 yd), used at the interaction distance: the ring
    // reaches the caller's bound (6.42 yd), where its seen floor lies (5.39 to 6.32 yd, LOOKS L-28); the narrowest
    // half's ring stopped at 5.23 yd
    Box const bookBox{-0.35f, -0.17f, 0.0f, 0.35f, 0.17f, 0.25f};
    Target const book = ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_QUESTGIVER, &bookBox, NO_TURN, 0.389f, BOT_SIZE_YARDS,
                                  INTERACTION_YARDS);
    std::array<float, 3> const seenAt{6.3f * c, -6.3f * c, 0.0f};
    counts.Check(InRegion(book, WholeRing(book), seenAt) && InReach(book, seenAt) &&
                     Near(GreatestAcross(book), std::sqrt(book.capYards * book.capYards - book.depth * book.depth)),
                 "ring: a quest object's floor seen at 6.3 yd lies in its ring and within the core's reach");
    counts.Check(book.maxYards + 0.17f < 6.3f, "mutant killed: the narrowest half's ring (5.23 yd) loses it");
    Target const visit =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 5.5f);
    float const capped = GreatestAcross(visit);
    counts.Check(capped < boxGreatest && std::sqrt(capped * capped + depth * depth) <= visit.capYards + 0.001f,
                 "ring: a boxed object keeps the caller's bound, centre to centre");
    Target tiny = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f);
    counts.Check(
        GreatestAcross(tiny) >= LeastAcross(tiny) && DrawRing(tiny, 0.5f).least <= DrawRing(tiny, 0.5f).greatest,
        "ring: a reach under the band's depth still gives a ring at the least");
    // a range-3 cooking fire, approached at 2 yd (under the band's depth, pathing PA208b): the ring is a grid step
    // wide, a 1 yd grid at any offset has points in it, and the floor asked is within the core's reach
    Target const fire = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, 2.0f);
    bool everyOffset = GreatestAcross(fire) >= LeastAcross(fire) + SIGHT_GRID_YARDS;
    for (int ox = 0; ox < 10; ++ox)
        for (int oy = 0; oy < 10; ++oy)
        {
            bool usable = false;
            for (int ix = -4; ix <= 4; ++ix)
                for (int iy = -4; iy <= 4; ++iy)
                {
                    std::array<float, 3> const point{static_cast<float>(ix) + 0.1f * static_cast<float>(ox),
                                                     static_cast<float>(iy) + 0.1f * static_cast<float>(oy), 0.0f};
                    usable = usable || (InRegion(fire, WholeRing(fire), point) && InReach(fire, point));
                }
            everyOffset = everyOffset && usable;
        }
    counts.Check(everyOffset, "ring: a fire approached at 2 yd has floor to ask and use it from at every grid offset");
    // the same fire approached at the core's reach less a yard (PB.13: range 3, bot 1.5, object 0.4): a wider ring
    Target const wider = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, 3.9f);
    counts.Check(Near(wider.maxYards, 3.9f) && GreatestAcross(wider) > GreatestAcross(fire),
                 "ring: a range-3 fire approached at the core's reach has a wider ring");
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
                     AfterRegion(false, false, false, false, false, false, true) == RegionStep::Unreachable,
                 "after: no way on the drawn ring within the bound: ask the whole region; none there: not reachable");
    // PA196: the crowd's rung before any trip
    counts.Check(AfterRegion(false, false, false, true, false, false, true) == RegionStep::AskAlone,
                 "after: every end of the whole region taken reads as too long: ask again without the occupants");
    // PA196: one trip per approach
    counts.Check(TripFirst(false, true, false) && !TripFirst(false, true, true),
                 "trip: a way beyond the bound goes by a trip first, once; after it the approach ends");
    counts.Check(!TripFirst(false, false, false) && !TripFirst(true, false, false) && !TripFirst(true, true, false),
                 "trip: a region with no way at all, or with an end taken, asks none");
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
    std::array<float, 3> const stood{1.0f, 2.0f, 3.0f};
    std::array<float, 3> const target{4.0f, 2.0f, 3.0f};
    counts.Check(StillThere(stood, stood, target, target), "still: bot and object unmoved, the There holds");
    counts.Check(!StillThere({1.0f, 2.1f, 3.0f}, stood, target, target), "still: a moved bot is asked again");
    counts.Check(!StillThere(stood, stood, {4.0f, 2.0f, 3.1f}, target), "still: a moved object is asked again");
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

// The side cases' model of the core's region search (Acore::CornerPath::FindRegion): ends sampled on a ring round the
// target at 0 (radius RING_YARDS, every degree), the cheapest by straight walk from the bot, none within APART_YARDS of
// an occupant; every side of the target alike (questing QU.16)
struct ToyAnswer
{
    RegionStep step{RegionStep::Unreachable};
    std::array<float, 3> end{};
};

constexpr float RING_YARDS = 3.0f;

struct ToySearch
{
    Target target;
    std::array<float, 2> from{};
    std::vector<std::array<float, 3>> occupants;
    // mutant: a creature's front priced as before questing QU.16, the target facing east: an end more than 35 degrees
    // off the facing costs 6 yd more, beyond 125 degrees 15 yd
    bool fronted{false};

    ToyAnswer operator()() const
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
            if (!free)
                continue;
            float cost = Distance(end[0], end[1], 0.0f, from[0], from[1], 0.0f);
            // the sector by whole degrees, so a bound is one sample and not a float either side of it
            float const degrees = std::round(std::fabs(Bearing(target, end[0], end[1])));
            if (fronted)
                cost += degrees <= 35.0f ? 0.0f : (degrees <= 125.0f ? 6.0f : 15.0f);
            if (cost < least)
            {
                least = cost;
                answer.step = RegionStep::Take;
                answer.end = end;
            }
        }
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

// The stand row's side of a toy's end: its way is straight, from the bot to the end
std::string SideOfToy(ToySearch const& search, ToyAnswer const& answer)
{
    std::vector<std::array<float, 3>> const way{{search.from[0], search.from[1], 0.0f}, answer.end};
    return SideWord(CameFrom(way, search.target), Bearing(search.target, answer.end[0], answer.end[1]));
}

// PA161, questing QU.16: the end on the bot's side, two bots on two spots. Each beside its mutant
void Sides_(Counts& counts)
{
    Target const vendor = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.0f, BOT_SIZE_YARDS, 5.5f);
    // 1. a bot from any of 8 directions ends on its own side of the target, near it
    bool allNear = true;
    for (int direction = 0; direction < 8; ++direction)
    {
        float const angle = static_cast<float>(direction) * PI / 4.0f;
        ToySearch const toy = Toy(vendor, 10.0f * std::cos(angle), 10.0f * std::sin(angle));
        ToyAnswer const end = toy();
        float const yards = Distance(end.end[0], end.end[1], 0.0f, 0.0f, 0.0f, 0.0f);
        allNear = allNear && end.step == RegionStep::Take && SideOfToy(toy, end) == "near" &&
                  yards >= LeastAcross(vendor) && yards <= TALK_YARDS;
    }
    counts.Check(allNear, "every side: a bot from each of 8 directions ends near");
    ToySearch const fromBehind = Toy(vendor, -10.0f, 0.0f);
    ToyAnswer const behindEnd = fromBehind();
    float const behindYards = Distance(behindEnd.end[0], behindEnd.end[1], 0.0f, 0.0f, 0.0f, 0.0f);
    ToySearch fronted = fromBehind;
    fronted.fronted = true;
    counts.Check(SideOfToy(fronted, fronted()) == "far",
                 "mutant killed: the front's old prices send a bot from behind the target round to its far side");
    // 2. two bots: the second's occupants hold the first's end, so it takes another, APART_YARDS off; both near
    ToyAnswer const first = fromBehind();
    ToySearch second = fromBehind;
    second.occupants.push_back(first.end);
    ToyAnswer const next = second();
    float const apart = Distance(first.end[0], first.end[1], 0.0f, next.end[0], next.end[1], 0.0f);
    counts.Check(next.step == RegionStep::Take && apart >= APART_YARDS && SideOfToy(fromBehind, first) == "near" &&
                     SideOfToy(second, next) == "near",
                 "two bots: two spots, APART_YARDS apart, both near");
    ToySearch const ignoring = fromBehind;
    ToyAnswer const same = ignoring();
    counts.Check(Near(same.end[0], first.end[0]) && Near(same.end[1], first.end[1]),
                 "mutant killed: occupants ignored, the second bot takes the first's spot");
    // 3. never on the target: every end taken here lies at or beyond the least (Visit: every ring from the least)
    counts.Check(behindYards >= LeastAcross(vendor) &&
                     Distance(next.end[0], next.end[1], 0.0f, 0.0f, 0.0f, 0.0f) >= LeastAcross(vendor),
                 "never on the target: every end at or beyond the least");
    // 4. a creature and an object at one place give one end: neither has a front
    Target const mailbox =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_MAILBOX, &MAILBOX_BOX, NO_TURN, 0.4f, BOT_SIZE_YARDS, 20.0f);
    ToySearch const toMailbox = Toy(mailbox, -10.0f, 0.0f);
    ToyAnswer const mail = toMailbox();
    counts.Check(Near(mail.end[0], behindEnd.end[0]) && Near(mail.end[1], behindEnd.end[1]) &&
                     SideOfToy(toMailbox, mail) == "near",
                 "alike: a creature and an object at one place, from one bot, give one end, near");
    ToySearch frontedVendor = Toy(vendor, -10.0f, 0.0f);
    frontedVendor.fronted = true;
    ToyAnswer const walkedRound = frontedVendor();
    counts.Check(!Near(walkedRound.end[0], mail.end[0]) || !Near(walkedRound.end[1], mail.end[1]),
                 "mutant killed: a creature charged a front walks round to another end than the object's");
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
// searched by the side cases' model widened to the ring's band (every degree, every quarter yard from the least to
// the greatest; the cheapest end by straight walk, as ToySearch). Each prints the taken end and its side (its way runs
// straight from the bot's turn to the end: CameFrom, SideWord) and expects it near, on the side the bot came from.
// Read from the night: the target, the ring (the row's least and reach) and the bot's last turn before its straight
// walk to the ring (the trail's, where the core's search on that night's mesh turns too: `corner region`, QU19's
// notes). Modelled: the walk from that turn is straight and the creature no obstacle (the mesh holds no creature: the
// core's way at #22 passes within a yard of the deputy's centre). Not modelled: the mesh itself, sight,
// occupants
struct Replay
{
    char const* name;
    float x;  // the target's place (world yards); the replay moves it to 0, 0
    float y;
    float fromX;  // the bot's last turn before its straight walk to the ring (world yards)
    float fromY;
    float least;  // the stand row's ring
    float greatest;
};

void ReplayOne(Replay const& replay, Counts& counts)
{
    Target target;
    std::array<float, 3> const from{replay.fromX - replay.x, replay.fromY - replay.y, 0.0f};
    std::array<float, 3> taken{};
    float least = 1e9f;
    int const radii = static_cast<int>(std::ceil((replay.greatest - replay.least) / 0.25f));
    for (int step = 0; step < 360; ++step)
    {
        float const angle = static_cast<float>(step) * PI / 180.0f;
        for (int ring = 0; ring <= radii; ++ring)
        {
            float const across = ring == radii ? replay.greatest : replay.least + 0.25f * static_cast<float>(ring);
            std::array<float, 3> const end{across * std::cos(angle), across * std::sin(angle), 0.0f};
            float const walk = Distance(end[0], end[1], 0.0f, from[0], from[1], 0.0f);
            if (walk < least)
            {
                least = walk;
                taken = end;
            }
        }
    }
    float const came = CameFrom({from, taken}, target);
    float const bearing = Bearing(target, taken[0], taken[1]);
    std::string const word = SideWord(came, bearing);
    std::printf(
        "replay %s: ring %.2f to %.2f yd, the bot from %.1f yd at %.1f deg; taken %.2f yd at %.1f deg, walk "
        "%.1f: %s\n",
        replay.name, replay.least, replay.greatest, std::sqrt(from[0] * from[0] + from[1] * from[1]), came,
        std::sqrt(taken[0] * taken[0] + taken[1] * taken[1]), bearing, least, word.c_str());
    counts.Check(word == "near",
                 std::string("replay ") + replay.name + ": the end on the side the bot came from, " + word);
}

// The sighted floor (pathing PA.55, PA206): where a ray looks at an object (ObjectAim: towards its middle until it
// reaches its body) and at a creature (CreatureAim: the core's hit sphere), and the rule that keeps the floor points
// that see the target (SightedFloor). A wall here is the plane x = wallX: a ray is blind when its segment crosses it
using Place = std::array<float, 3>;

bool Crosses(float wallX, Place const& from, Place const& to) { return (from[0] - wallX) * (to[0] - wallX) < 0.0f; }

bool NearPlace(Place const& a, Place const& b) { return Near(a[0], b[0]) && Near(a[1], b[1]) && Near(a[2], b[2]); }

void SightFloor_(Counts& counts)
{
    // a bench 4 yd long (x), 1 yd deep, 2 yd high about its base at the origin, standing on its floor
    Box const bench{-2.0f, -0.5f, 0.0f, 2.0f, 0.5f, 2.0f};
    Place const base{0.0f, 0.0f, 0.0f};
    Place const east{10.0f, 0.0f, 1.0f};
    Place const north{0.0f, 10.0f, 1.0f};
    Place const flat = ObjectAim(base, 0.0f, &bench, NO_TURN, 1.5f, east);
    counts.Check(NearPlace(flat, {2.0f, 0.0f, 1.0f}), "object aim: the ray towards the box's centre stops at its face");
    counts.Check(!NearPlace(flat, {0.0f, 0.0f, 1.0f}), "mutant killed: the aim at the middle (the body never reached)");

    // the bench turned a quarter about the vertical: its 4 yd now run along y
    float const quarter[4]{0.0f, 0.0f, 0.70710678f, 0.70710678f};
    Place const turnedEast = ObjectAim(base, 0.0f, &bench, quarter, 1.5f, east);
    Place const turnedNorth = ObjectAim(base, 0.0f, &bench, quarter, 1.5f, north);
    counts.Check(NearPlace(turnedEast, {0.5f, 0.0f, 1.0f}) && NearPlace(turnedNorth, {0.0f, 2.0f, 1.0f}),
                 "object aim: a box turned a quarter is entered at its turned faces");
    counts.Check(!NearPlace(turnedEast, flat), "mutant killed: the turn ignored");

    // an eye inside the body sees it: the box's, and the sphere's of a body without a box
    Place const inside{1.0f, 0.2f, 1.5f};
    counts.Check(NearPlace(ObjectAim(base, 0.0f, &bench, NO_TURN, 1.5f, inside), inside) &&
                     NearPlace(ObjectAim(base, 0.0f, nullptr, NO_TURN, 1.5f, {1.0f, 0.0f, 1.0f}), {1.0f, 0.0f, 1.0f}),
                 "object aim: an eye inside the body looks at itself (seen)");

    // a spell focus: its target holds no box (its ring stays the radius's); without a usable display box the sphere of
    // its least distance round the point a yard over its floor, with one the box like any other object's
    Target const focus = ForFocus(0.0f, 0.0f, 0.0f, 0.0f, FOCUS_YARDS);
    float const radius = LeastAcross(focus);
    Box const none{};
    Place const sphere = ObjectAim(base, FloorZ(focus), nullptr, NO_TURN, radius, east);
    counts.Check(!focus.boxed && Near(radius, 1.5f) && NearPlace(sphere, {1.5f, 0.0f, 1.0f}) &&
                     NearPlace(ObjectAim(base, FloorZ(focus), &none, NO_TURN, radius, east), sphere),
                 "object aim: a focus without a usable box is a sphere of its least distance, a yard over its floor");
    counts.Check(!UsableBox(none) && UsableBox(bench) &&
                     NearPlace(ObjectAim(base, FloorZ(focus), &bench, NO_TURN, radius, east), flat),
                 "object aim: a focus with a usable display box takes the box");

    // the point looked at lies above the floor: a flat box's centre is raised to a yard over the floor (here 0.5 yd
    // over the base: the object's floor, FloorZ)
    Box const mat{-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.2f};
    Place const raised = ObjectAim(base, 0.5f, &mat, NO_TURN, 1.5f, {10.0f, 0.0f, 1.5f});
    counts.Check(NearPlace(raised, {0.0f, 0.0f, 1.5f}),
                 "object aim: a box's centre under a yard over the floor raised");
    counts.Check(!Near(raised[2], 0.1f), "mutant killed: the box's centre in the floor");

    // a wall in front of the body hides it; one behind the body's near face (inside the bench's length) does not,
    // which the old single point at the middle would have called blind
    Target const benchTarget =
        ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_CHAIR, &bench, NO_TURN, 1.0f, BOT_SIZE_YARDS, INTERACTION_YARDS);
    std::vector<Place> const stand{{4.5f, 0.0f, 0.0f}};
    Place const* const noOwn = nullptr;
    auto const placeOf = [](Place const& place) { return place; };
    auto const behindWall = [&](float wallX)
    {
        return [&, wallX](Place const& feet)
        {
            Place const eye{feet[0], feet[1], feet[2] + 1.0f};
            return !Crosses(wallX, eye, ObjectAim(base, 0.0f, &bench, NO_TURN, 1.5f, eye));
        };
    };
    std::size_t asked = 0;
    bool const frontBlind =
        SightedFloor(stand, noOwn, benchTarget, WholeRing(benchTarget), placeOf, behindWall(3.0f), asked).empty();
    bool const behindSeen =
        SightedFloor(stand, noOwn, benchTarget, WholeRing(benchTarget), placeOf, behindWall(1.0f), asked).size() == 1;
    counts.Check(frontBlind && behindSeen && asked == 1,
                 "sight: a wall in front of the body hides it, a wall behind its near face does not");
    counts.Check(Crosses(1.0f, {4.5f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}),
                 "mutant killed: the ray to the middle meets the wall behind the face");

    // a creature: the core's hit sphere, its middle at its collision height, towards the eye by its combat reach
    Place const hit = CreatureAim({0.0f, 0.0f, 0.0f}, 2.0f, 1.5f, {10.0f, 0.0f, 2.0f});
    Place const close = CreatureAim({0.0f, 0.0f, 0.0f}, 2.0f, 1.5f, {0.6f, 0.0f, 2.0f});
    counts.Check(NearPlace(hit, {1.5f, 0.0f, 2.0f}) && NearPlace(close, {1.5f, 0.0f, 2.0f}),
                 "creature aim: the hit sphere's point facing the eye (an eye inside the sphere still takes its reach "
                 "while its feet lie farther)");
    counts.Check(!NearPlace(hit, {0.0f, 0.0f, 2.0f}), "mutant killed: the creature's middle");

    // the own place: asked when it lies in the ring and band, else not; an empty set and a blind set told apart
    Target const place = ForPlace(0.0f, 0.0f, 0.0f, 6.0f);
    Ring const ring = WholeRing(place);
    std::vector<Place> const floor{{2.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f}};
    Place const ownIn{3.0f, 0.0f, 0.0f};
    Place const ownOut{ring.greatest + 1.0f, 0.0f, 0.0f};
    Place const ownHigh{3.0f, 0.0f, BandYards(place) + 1.0f};
    auto const always = [](Place const&) { return true; };
    auto const never = [](Place const&) { return false; };
    std::vector<Place> const withOwn = SightedFloor(floor, &ownIn, place, ring, placeOf, always, asked);
    counts.Check(asked == 3 && withOwn.size() == 3 && NearPlace(withOwn.back(), ownIn),
                 "sight: the own place inside the ring and band is one of the points");
    std::size_t outAsked = 0;
    std::size_t highAsked = 0;
    bool const outKept = SightedFloor(floor, &ownOut, place, ring, placeOf, always, outAsked).size() == 2;
    bool const highKept = SightedFloor(floor, &ownHigh, place, ring, placeOf, always, highAsked).size() == 2;
    counts.Check(outKept && highKept && outAsked == 2 && highAsked == 2,
                 "sight: the own place outside the ring or above the band is not asked");
    std::vector<Place> const empty;
    std::vector<Place> blind;
    bool const noneAsked = SightedFloor(empty, &ownOut, place, ring, placeOf, always, asked).empty() && asked == 0;
    bool const noneSeen = SightedFloor(floor, &ownIn, place, ring, placeOf, never, asked, &blind).empty() && asked == 3;
    counts.Check(noneAsked && noneSeen && blind.size() == 3,
                 "sight: an empty set asks nothing; a set that sees nothing answers none seen of 3 asked");

    // only floor the target can be used from is asked (pathing PA208b): a boxed object's ring reaches its box's
    // corners, and its points beyond the box check on other bearings are none of the floor; the seen and the blind
    // points together, the ends of an ask without sight, all pass the core's check
    Box const bookBody{-0.35f, -0.17f, 0.0f, 0.35f, 0.17f, 0.25f};
    Target const book = ForObject(0.0f, 0.0f, 0.0f, 0.0f, OBJECT_QUESTGIVER, &bookBody, NO_TURN, 0.389f, BOT_SIZE_YARDS,
                                  INTERACTION_YARDS);
    Ring const bookRing = WholeRing(book);
    std::vector<Place> grid;
    for (int ix = -16; ix <= 16; ++ix)
        for (int iy = -16; iy <= 16; ++iy)
        {
            Place const point{0.5f * static_cast<float>(ix), 0.5f * static_cast<float>(iy), -0.5f};
            if (InRegion(book, bookRing, point))
                grid.push_back(point);
        }
    auto const westSees = [](Place const& feet) { return feet[0] < 0.0f; };
    std::vector<Place> bookBlind;
    std::vector<Place> const bookSeen = SightedFloor(grid, noOwn, book, bookRing, placeOf, westSees, asked, &bookBlind);
    bool allReach = !bookSeen.empty() && !bookBlind.empty();
    std::vector<Place> listed = bookSeen;
    listed.insert(listed.end(), bookBlind.begin(), bookBlind.end());
    for (Place const& point : listed)
        allReach = allReach && InReach(book, point) && Usable(book, point, point[2]);
    bool anyOut = false;
    for (Place const& point : grid)
        anyOut = anyOut || !InReach(book, point);
    counts.Check(allReach && asked == bookSeen.size() + bookBlind.size() && asked < grid.size() && anyOut,
                 "sight: of the ring's floor only points within the core's reach are asked, seen or blind");
}

// Water-movement WM8a: a target under water is used from open water, taken from the boxes. Here the boxes are every
// place west of x = 2, the rest is rock
void WaterStand(Counts& counts)
{
    Target const target = ForCreature(0.0f, 0.0f, -20.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    Ring const ring = WholeRing(target);
    auto const open = [](std::array<float, 3> const& place) { return place[0] < 2.0f; };
    std::vector<std::array<float, 3>> const points = WaterPoints(target, ring, open);
    bool wet = !points.empty();
    for (std::array<float, 3> const& point : points)
        wet = wet && open(point) && InRegion(target, ring, point);
    counts.Check(wet, "water: every stand point lies in open water and in the region");
    bool rock = false;
    for (std::array<float, 3> const& point : WaterPoints(target, ring, [](auto const&) { return true; }))
        rock = rock || !open(point);
    counts.Check(rock, "mutant killed: a stand in rock (the boxes not asked)");
    auto const placeOf = [](std::array<float, 3> const& point) { return point; };
    std::array<float, 3> const bot{-30.0f, 0.0f, -18.0f};
    std::size_t const nearest = NearestStand(points, bot, {}, placeOf);
    bool least = nearest < points.size();
    for (std::array<float, 3> const& point : points)
        least = least && Distance(bot[0], bot[1], bot[2], points[nearest][0], points[nearest][1], points[nearest][2]) <=
                             Distance(bot[0], bot[1], bot[2], point[0], point[1], point[2]) + 0.001f;
    counts.Check(least, "water: the stand judged is the nearest to the bot");
    std::size_t const apart = NearestStand(points, bot, {points[nearest]}, placeOf);
    counts.Check(apart < points.size() && apart != nearest, "water: a place another bot holds is left to it");
    counts.Check(NearestStand(points, bot, points, placeOf) == nearest, "water: with every place held, the nearest");
}

// PA.55, pathing PA207: the approach's rules under the sighted floor (the go-to selftest searches their invariant)
struct LadderAnswer
{
    RegionStep step{RegionStep::Unreachable};
    bool usable{false};
    bool shortOf{false};
    float cost{0.0f};
    int rung{0};
};

void Sighted_(Counts& counts)
{
    // the ladder with listed ends: the drawn ring, the whole ring, then alone, then unreachable; never the nearest
    counts.Check(AfterRegion(true, true, false, true, true, false, false, true) == RegionStep::Take &&
                     AfterRegion(false, true, false, false, true, false, false, true) == RegionStep::Take,
                 "listed: a seen point the target can be used from is taken");
    counts.Check(AfterRegion(true, true, true, true, true, false, false, true) == RegionStep::Widen &&
                     AfterRegion(false, true, true, true, true, false, false, true) == RegionStep::AskAlone &&
                     AfterRegion(false, true, true, false, true, false, false, true) == RegionStep::Unreachable,
                 "listed: the region's nearest point widens, asks alone, then is unreachable (item 7)");
    counts.Check(AfterRegion(false, true, true, false, true) == RegionStep::Take,
                 "mutant killed: without listed ends the nearest point is taken (the ladder before sight)");
    counts.Check(AfterRegion(true, false, false, true, false, false, true, true) == RegionStep::Widen &&
                     AfterRegion(false, false, false, true, false, false, true, true) == RegionStep::AskAlone &&
                     AfterRegion(false, false, false, false, false, false, true, true) == RegionStep::Unreachable,
                 "listed: no way within the bound keeps its rungs (a trip first is the approach's)");

    // the verdict: per bot from its own set (PA.55 item 8, pathing PA208b: every target but a fire without sight)
    counts.Check(JudgeSight(140, 3, false) == SightVerdict::Seen && JudgeSight(140, 3, true) == SightVerdict::Seen,
                 "verdict: seen points lead, a fire with sighted floor is judged by sight like any target");
    counts.Check(
        JudgeSight(139, 0, true) == SightVerdict::Refused && JudgeSight(0, 0, true) == SightVerdict::Refused,
        "verdict: a fire no floor sees (campfire 3797: 139 points, none sees) or with no floor asked: refused");
    counts.Check(
        JudgeSight(139, 0, true, 30) == SightVerdict::Unsighted && JudgeSight(139, 3, true, 30) == SightVerdict::Seen,
        "verdict: a fire no floor sees with floor in its own room is used from there, without sight (PB.13)");
    counts.Check(JudgeSight(139, 0, false) == SightVerdict::Unsighted,
                 "verdict: any other target no floor sees (a forge, a banker, a book) is used without sight");
    counts.Check(JudgeSight(0, 0, false) == SightVerdict::NoFloor,
                 "verdict: no floor asked is no floor, not \"none sees\" (the ladder's own unreachable)");
    counts.Check(BySight(SightVerdict::Seen) && !BySight(SightVerdict::NoFloor) && !BySight(SightVerdict::Unsighted) &&
                     !BySight(SightVerdict::Refused),
                 "verdict: points listed and sight asked on arrival only with seen points");
    counts.Check(FallsBack(true, false) && !FallsBack(true, true) && !FallsBack(false, false),
                 "fallback: seeing floor none of which can be walked to: every target but a fire without sight, and "
                 "only from an ask by sight");
    counts.Check(FallsBack(true, true, true) && !FallsBack(true, true, false) && !FallsBack(false, true, true),
                 "fallback: a fire whose seeing floor cannot be walked to falls back to its room's floor only (PB.13)");
    counts.Check(std::string(SightedWord(SightVerdict::Refused, false, false, false)) == "out_of_sight" &&
                     std::string(SightedWord(SightVerdict::Unsighted, true, true, true)) == "out_of_sight" &&
                     std::string(SightedWord(SightVerdict::Seen, false, true, true)) == "crowded" &&
                     std::string(SightedWord(SightVerdict::Seen, false, false, true)) == "wide" &&
                     std::string(SightedWord(SightVerdict::Seen, false, false, false)) == "ok" &&
                     std::string(SightedWord(SightVerdict::NoFloor, true, false, false)) == "nearest",
                 "word: out_of_sight for a target used without sight or a fire refused, else the ladder's word");

    // the grid's offset: in [0, 1), also for a draw a float rounds up to the step
    float const almost = GridOffset(0.99999999);
    counts.Check(GridOffset(0.0) == 0.0f && Near(GridOffset(0.5), 0.5f) && almost < SIGHT_GRID_YARDS &&
                     almost > 0.99f && GridOffset(1.0) < SIGHT_GRID_YARDS && GridOffset(-0.1) == 0.0f,
                 "offset: a draw in [0, 1] lies in [0, SIGHT_GRID_YARDS)");
    counts.Check(static_cast<float>(0.99999999) == SIGHT_GRID_YARDS,
                 "offset: the plain float cast of that draw is the step (the clamp is needed)");

    // the region's answer: take, a trip first once, the status's trip awaited, else no_path
    int awaitsAsked = 0;
    auto const awaits = [&awaitsAsked](bool answer)
    {
        return [&awaitsAsked, answer]
        {
            ++awaitsAsked;
            return answer;
        };
    };
    counts.Check(AfterAsk(true, false, false, awaits(true)) == AskStep::Take &&
                     AfterAsk(false, true, false, awaits(true)) == AskStep::Trip && awaitsAsked == 0,
                 "ask: an end is taken; no way within the bound goes by a trip first; the trip under way not asked");
    counts.Check(AfterAsk(false, true, true, awaits(false)) == AskStep::NoPath &&
                     AfterAsk(false, false, false, awaits(true)) == AskStep::Await &&
                     AfterAsk(false, false, false, awaits(false)) == AskStep::NoPath && awaitsAsked == 3,
                 "ask: after its trip no second; the status's trip awaited; else no_path");

    // the trip's aim: the seen point nearest the target across the map
    Target const smith = ForPlace(0.0f, 0.0f, 10.0f, 8.0f);
    auto const placeOf = [](Place const& place) { return place; };
    std::vector<Place> const seen{{6.0f, 0.0f, 10.0f}, {0.0f, -4.0f, 2.0f}, {4.0f, 0.0f, 30.0f}, {-4.0f, 0.0f, 10.0f}};
    std::vector<Place> const none;
    counts.Check(TripAim(seen, smith, placeOf) == 1 && TripAim(none, smith, placeOf) == 0,
                 "trip aim: the seen point nearest across the map, the first of equals; none seen, no aim");

    // the arrival: in reach and in sight; the ray asked only on the end within reach and by sight
    Target const banker = ForCreature(0.0f, 0.0f, 0.0f, 0.0f, 1.5f, BOT_SIZE_YARDS, 10.0f);
    std::array<float, 3> const end{3.0f, 0.0f, 0.0f};
    int rays = 0;
    auto const arrive = [&](std::array<float, 3> const& bot, bool bySight, bool sees)
    {
        return Arrive(
            PointYards(bot[0], bot[1], bot[2], end[0], end[1], end[2]), [&] { return Reaches(banker, end, bot); },
            bySight,
            [&]
            {
                ++rays;
                return sees;
            });
    };
    counts.Check(arrive({3.1f, 0.0f, 0.0f}, true, false) == Arrival::Blind && rays == 1,
                 "arrive: on its end in reach, the target out of sight: not There");
    counts.Check(arrive({3.1f, 0.0f, 0.0f}, true, true) == Arrival::There && rays == 2,
                 "arrive: on its end in reach and in sight: There");
    counts.Check(arrive({3.1f, 0.0f, 0.0f}, false, false) == Arrival::There && rays == 2,
                 "arrive: without seen points (a forge, no floor) no ray, There by reach");
    counts.Check(arrive({6.0f, 0.0f, 0.0f}, true, true) == Arrival::Walk &&
                     arrive({3.0f, 0.0f, -9.0f}, true, true) != Arrival::There && rays == 2,
                 "arrive: off its end, or a floor under it, no ray");
    counts.Check(AfterArrival(Arrival::Blind, false) == ArrivalStep::AskAgain &&
                     AfterArrival(Arrival::Blind, true) == ArrivalStep::NoPath &&
                     AfterArrival(Arrival::Short, false) == ArrivalStep::NoPath &&
                     AfterArrival(Arrival::There, true) == ArrivalStep::There &&
                     AfterArrival(Arrival::Walk, true) == ArrivalStep::Walk,
                 "arrival: a first blind arrival asks again, a second ends no_path; short ends no_path");

    // a person who walked off is picked again; a blind spot with nothing left takes the fallback (PD.4)
    counts.Check(AfterArrival(Arrival::Short, false, 2.0f) == ArrivalStep::Repick &&
                     AfterArrival(Arrival::Short, true, 1.1f) == ArrivalStep::Repick,
                 "arrival: short on a target that moved is picked again");
    counts.Check(AfterArrival(Arrival::Short, false, 0.0f) == ArrivalStep::NoPath &&
                     AfterArrival(Arrival::Short, false, STAND_MOVED_YARDS) == ArrivalStep::NoPath,
                 "arrival: short on a target that stood still ends no_path");
    bool const person = FallsBack(true, false);
    bool const fire = FallsBack(true, true, false);
    bool const roomFire = FallsBack(true, true, true);
    counts.Check(AfterArrival(Arrival::Blind, true, 0.0f, person) == ArrivalStep::Unsighted &&
                     AfterArrival(Arrival::Blind, true, 0.0f, roomFire) == ArrivalStep::Unsighted,
                 "arrival: blind with no point left, a person or a fire with room is used without sight");
    counts.Check(AfterArrival(Arrival::Blind, true, 0.0f, fire) == ArrivalStep::NoPath,
                 "arrival: blind with no point left, a fire without room ends no_path");
    counts.Check(AfterArrival(Arrival::Blind, false, 0.0f, person) == ArrivalStep::AskAgain,
                 "arrival: a first blind arrival asks again before any fallback");

    // a stand claim's age: a stamp a little ahead (another map thread) stays, across the clock's wrap too
    counts.Check(!ClaimExpired(1005, 1000, 60000), "claim: a stamp later than now stays");
    counts.Check(ClaimExpired(1000, 61001, 60000) && !ClaimExpired(1000, 61000, 60000),
                 "claim: older than the keep time goes");
    counts.Check(!ClaimExpired(0xFFFFFFF0u, 10, 60000) && ClaimExpired(0xFFFFFFF0u, 70000, 60000) &&
                     !ClaimExpired(5, 0xFFFFFFF0u, 60000),
                 "claim: right across the 49-day wrap");

    // a blind arrival's set: the seen points round where the bot stands dropped; a floor over it kept
    std::vector<Place> left{{1.0f, 0.0f, 0.0f}, {3.0f, 2.0f, 0.5f}, {1.0f, 0.0f, 5.0f}, {6.0f, 0.0f, 0.0f}};
    bool const some = DropBlind(left, {1.0f, 0.5f, 0.0f}, placeOf);
    counts.Check(
        some && left.size() == 2 && NearPlace(left[0], {1.0f, 0.0f, 5.0f}) && NearPlace(left[1], {6.0f, 0.0f, 0.0f}),
        "drop: the seen points within SIGHT_DROP_YARDS on its floor go, another floor's stays");
    std::vector<Place> last{{1.0f, 0.0f, 0.0f}};
    counts.Check(!DropBlind(last, {1.0f, 0.0f, 0.0f}, placeOf) && last.empty(),
                 "drop: none left ends the approach (an empty list would be the whole region)");

    // the ladder's searches in order: at most three; the drawn ring's usable end kept against a dearer whole one
    auto const ladder = [](std::vector<LadderAnswer> const& rungs, int& asks)
    {
        asks = 0;
        return AskLadder<LadderAnswer>(
            [&](bool onRing, bool alone)
            {
                LadderAnswer answer = rungs[static_cast<std::size_t>(asks++)];
                answer.rung = onRing ? 0 : (alone ? 2 : 1);
                return answer;
            });
    };
    int asks = 0;
    LadderAnswer const widened = ladder({{RegionStep::Widen, false, false, 0.0f, 0},
                                         {RegionStep::AskAlone, false, true, 0.0f, 0},
                                         {RegionStep::Take, true, false, 9.0f, 0}},
                                        asks);
    counts.Check(asks == 3 && widened.rung == 2 && widened.step == RegionStep::Take,
                 "ladder: the drawn ring, the whole region, then alone");
    LadderAnswer const ringKept =
        ladder({{RegionStep::Widen, true, false, 10.0f, 0}, {RegionStep::Take, true, false, 12.0f, 0}}, asks);
    counts.Check(asks == 2 && ringKept.rung == 0 && ringKept.step == RegionStep::Take,
                 "ladder: the drawn ring's usable end stands against a dearer whole region's");
    LadderAnswer const taken = ladder({{RegionStep::Take, true, false, 3.0f, 0}}, asks);
    counts.Check(asks == 1 && taken.rung == 0, "ladder: an end on the drawn ring asks nothing more");
}

// The marks (QU19): #22, Northshire's abbey (lab25-20261210-152743, the bot Trenz): it walked past Deputy Willem (823)
// and talked to him from the other side, on both walks to him (rows 1796917678679 and 1796917708383; the mark fell
// on the second). #3053, Stormwind (lab25-20261210-173108, Trenz, row 1796945866760): it walked behind a counter to
// Clavicus Knavingham (14722); the bot came onto his floor up a ramp and in front of him, so the side is not what
// went wrong there: the counter lies in no data the server holds (no game object but a sign within 15 yd; the
// mesh's floor runs straight from the ramp's top to the end) and is not modelled. This case passes
void Replays(Counts& counts)
{
    Replay const replays[]{
        {"#22 first walk", -8947.64f, -132.32f, -8924.1f, -135.7f, 2.05f, 3.05f},
        {"#22 second walk", -8947.64f, -132.32f, -8919.7f, -137.3f, 2.3f, 3.3f},
        {"#3053", -8942.03f, 785.8f, -8934.7f, 788.5f, 1.5f, 2.28f},
    };
    for (Replay const& replay : replays)
        ReplayOne(replay, counts);
}
}  // namespace

int main(int argc, char** argv)
{
    Counts counts;
    if (argc > 1 && std::string(argv[1]) == "replay")
    {
        Replays(counts);
        std::cout << "stand replay: " << counts.passed << " passed, " << counts.failures << " failed\n";
        return counts.failures ? 1 : 0;
    }
    Reach(counts);
    Came_(counts);
    Ring_(counts);
    Band(counts);
    After(counts);
    ByPlace(counts);
    Arrival_(counts);
    Visit(counts);
    Sides_(counts);
    Lift_(counts);
    SightFloor_(counts);
    Sighted_(counts);
    WaterStand(counts);
    Replays(counts);
    std::cout << "stand: " << counts.passed << " passed, " << counts.failures << " failed\n";
    return counts.failures ? 1 : 0;
}
