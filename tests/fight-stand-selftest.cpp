/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The rule of a bot's stance against players (src/Ai/Steering/FightStandRules.h; positioning INTERFACE.md §1, VP13),
// against the interface's invariants 1 to 12 and 15 (13, 14, 16, 19 and 20 are the place search's, 17 and 18 the
// layer's). Four parts:
// - the forced cases of §1.16 as drawn facts, each with the entries and ends the interface writes down;
// - 10,000 random fact streams: places that fail, burn and gain, casts of three enemies, orders, back steps, heals;
//   between them stretches in which nothing changes. Each check reads the facts, not the rule's words;
// - a chase round a pillar with FightStandRules::Track, with and without a healer that watches (VP19);
// - a healer on an open field that keeps off a caster, and one that does not (KeepsOff);
// - a healer that steps out of its place for a control (StepsOut);
// - joint streams: a floor with pillars, on which FightPlaceRules::Entries, this rule and SteeringRules::Decide move a
//   bot in 0.2 s steps, with the real place search (FightCoverRules). In their last part the world stands still, and so
//   must the bot: a loop between the sources would show.
// Then wrong rules, each caught by the invariant it breaks. `trace <seed>` prints one joint stream.

#define FIGHT_STAND_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <queue>
#include <string_view>
#include <utility>
#include <vector>

#include "FightPlaceRules.h"
#include "FightStandRules.h"
#include "NamedPlaceRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace FC = FightCoverRules;
namespace FP = FightPlaceRules;
namespace FS = FightStandRules;
namespace NP = NamedPlaceRules;
namespace SR = SteeringRules;
using FS::End;
using FS::Stance;
using FS::Stay;
using FS::Watched;
using FS::Why;
using SR::Point;
using Steering::Rank;

constexpr int INVARIANTS = 15;
constexpr int JOINT = 16;   // the joint streams' own checks
constexpr int FORCED = 17;  // the forced cases
constexpr int LONG = 18;    // walks longer than STAND_WALK_YARDS
constexpr int CHASE = 19;   // a melee bot after an enemy that circles
constexpr int WORDS = 20;   // why a bot stays open
constexpr int OFF = 21;     // keeping off the enemies' range
constexpr int OUT = 22;     // a step out for a control
constexpr int HOLD = 23;    // a place an owner named
constexpr int GROUPS = 24;
constexpr std::uint32_t STREAMS = 10000;
constexpr std::uint32_t MUTANT_STREAMS = 1500;
constexpr std::uint32_t JOINT_STREAMS = 600;

std::array<long, GROUPS> passedBy{};
std::array<long, GROUPS> failedBy{};
bool quiet = false;
int printed = 0;
char const* currentCase = "";
std::uint32_t currentSeed = 0;
int currentStep = -1;

void Check(int group, bool pass, char const* what)
{
    ++(pass ? passedBy : failedBy)[group];
    if (pass || quiet || printed >= 30)
        return;
    ++printed;
    std::printf("FAIL %d: %s (case %s, seed %u, step %d)\n", group, what, currentCase, currentSeed, currentStep);
}

struct Generator
{
    explicit Generator(std::uint32_t seed) : state(seed * 2654435761u + 1u)
    {
        if (!state)
            state = 1u;
        for (int i = 0; i < 4; ++i)
            Next();
    }

    std::uint32_t state;

    std::uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    std::uint32_t Below(std::uint32_t count) { return Next() % count; }
    float In(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
    bool Chance(std::uint32_t pct) { return Below(100) < pct; }
};

bool Near(Point a, Point b, float yards = 0.01f) { return FS::Yards(a, b) <= yards; }

FC::Place PlaceAt(Point at, float walk, float edge = 0.0f)
{
    FC::Place place;
    place.found = true;
    place.at = at;
    place.walk = walk;
    place.edge = edge;
    return place;
}

FC::Stand StandAt(Point at, float walk, float exit, float cost)
{
    FC::Stand stand;
    stand.place = PlaceAt(at, walk);
    stand.exitYards = exit;
    stand.cost = cost;
    return stand;
}

// ---------------------------------------------------------------------------------------------- the forced cases

// A healer in an arena fight that watches its partner; it stands without cover, and none is known
FS::Facts Healer()
{
    FS::Facts f;
    f.nowMs = 100000;
    f.steers = true;
    f.enemyPlayer = true;
    f.role = FP::Role::Healer;
    f.speed = 7.0f;
    f.budget = 6.0f;
    f.mayHide = true;
    f.watched = Watched::Patient;
    f.anchorId = 50;
    f.mainEnemy = 9;
    f.searched = true;
    f.here = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
    return f;
}

// A cast of `total` ms with `left` to go, noticed, and an exit whose edge is `edge` yards away
void CastAt(FS::Facts& f, std::uint32_t total, std::uint32_t left, float edge)
{
    f.cast.caster = 9;
    f.cast.spell = 42842;
    f.cast.totalMs = total;
    f.cast.leftMs = left;
    f.cast.dueMs = f.nowMs - 1;
    f.exitKnown = true;
    f.exit = PlaceAt(Point{edge + 2.0f, 0.0f}, edge + 2.0f, edge);
}

// Steps on by `ms`, the cast with it; the held answers and orders of a step are its own
FS::Result Go(FS::Facts& f, FS::Result const& last, std::uint32_t ms = 200)
{
    f.nowMs += ms;
    f.cast.leftMs -= std::min(ms, f.cast.leftMs);
    return FS::Step(f, last.state);
}

void Expect(bool pass, char const* what) { Check(FORCED, pass, what); }

bool HidesAt(FS::Result const& r, Point at)
{
    return r.state.stance == Stance::Behind && r.hasEntry && r.stopsReach && Near(Point{r.entry.x, r.entry.y}, at) &&
           r.entry.range == FS::HIDE_RADIUS && r.entry.close && r.entry.kind == SR::Kind::Within;
}

bool NearAt(FS::Result const& r, Why why, Point at)
{
    return r.state.stance == Stance::Near && r.state.why == why && r.hasEntry && !r.stopOwnCast &&
           Near(Point{r.entry.x, r.entry.y}, at) && r.entry.range == FS::NEAR_RADIUS && r.entry.close;
}

bool OpenFor(FS::Result const& r, Why why)
{
    return r.state.stance == Stance::Open && r.state.why == why && !r.hasEntry && !r.stopsReach;
}

// Hides from a 2.5 s cast with its edge 4 yd away
FS::Result Hiding(FS::Facts& f)
{
    CastAt(f, 2500, 900, 4.0f);
    return FS::Step(f, FS::State{});
}

void Forced()
{
    FS::State const fresh;
    Point const cover{5.0f, 0.0f};
    Point const other{0.0f, 5.0f};
    {
        currentCase = "cover-leave";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        Expect(NearAt(r, Why::Better, cover) && r.changed && !r.stopsReach, "the healer stands near cover first");
        CastAt(f, 2500, 2100, 4.0f);
        r = FS::Step(f, r.state);
        // The walk is 571 ms, so the hide is planned for 971 ms before the end
        Expect(r.state.stance == Stance::Near && !r.changed && r.castsUntilMs > f.nowMs + 1120 &&
                   r.castsUntilMs < f.nowMs + 1140,
               "planned for about a second before the end");
        int steps = 0;
        while (r.state.stance != Stance::Behind && ++steps < 20)
            r = Go(f, r);
        Expect(HidesAt(r, f.exit.at) && r.changed && r.ended == End::Hides && r.state.why == Why::Cast &&
                   f.cast.leftMs <= 971 && f.cast.leftMs > 771,
               "behind in the step its moment falls in");
        f.castEnded = true;
        f.cast = FS::Cast{};
        r = Go(f, r);
        Expect(r.changed && r.ended == End::Broken && NearAt(r, Why::Better, cover) && !r.stopsReach,
               "the cast is broken, the place near cover is back in the same step");
        f = Healer();
        r = Hiding(f);
        f.castEnded = f.sawBot = true;
        r = Go(f, r);
        Expect(r.ended == End::Landed && OpenFor(r, Why::NoCover), "seen at the cast's end: landed; then open");
    }
    {
        currentCase = "cover-too-far";
        FS::Facts f = Healer();
        CastAt(f, 1500, 1400, 12.0f);
        FS::Result r = FS::Step(f, fresh);
        Expect(r.stays == Stay::Far && !r.hasEntry && !r.castsUntilMs, "farther than the whole cast");
        r = Go(f, r);
        Expect(r.stays == Stay::None, "... told once");
        f = Healer();
        CastAt(f, 2500, 600, 4.0f);
        Expect(FS::Step(f, fresh).stays == Stay::Late, "seen late");
        f.exitKnown = false;
        Expect(FS::Step(f, fresh).stays == Stay::None, "without the sweep's answer it waits");
        f.cast.leftMs = 100;
        Expect(FS::Step(f, fresh).stays == Stay::Late, "... while there is time");
        f.exitKnown = true;
        f.cast.leftMs = 900;
        f.cast.dueMs = f.nowMs + 1;
        Expect(!FS::Step(f, fresh).changed, "a cast not noticed yet moves nobody");
    }
    {
        currentCase = "cover-channel";
        FS::Facts f = Healer();
        CastAt(f, 5000, 900, 4.0f);
        f.cast.channel = true;
        FS::Result const r = FS::Step(f, fresh);
        Expect(r.stays == Stay::Channel && !r.hasEntry, "a channel");
        f = Healer();
        CastAt(f, 1000, 900, 4.0f);
        Expect(FS::Step(f, fresh).stays == Stay::None && !FS::Step(f, fresh).changed, "a short cast is no question");
        f.cast.control = true;
        Expect(FS::Step(f, fresh).state.why == Why::Control, "... unless it takes control");
        f.cast.needsSight = false;
        Expect(!FS::Step(f, fresh).changed, "... and needs sight");
    }
    {
        currentCase = "cover-refused";
        FS::Facts f = Healer();
        CastAt(f, 2500, 900, 4.0f);
        f.needed = true;
        FS::Result const r = FS::Step(f, fresh);
        Expect(r.stays == Stay::Needed && OpenFor(r, Why::NoCover), "a member under the line");
        f.needed = false;
        Expect(!Go(f, r).changed, "... decided for this cast");
        f.casting = true;
        f.ownLeftMs = 1200;
        f.cast.leftMs = 900;
        Expect(FS::Step(f, fresh).stays == Stay::OwnCast, "an own cast that ends too late");
        f.ownLeftMs = 100;
        Expect(FS::Step(f, fresh).stays == Stay::None && !FS::Step(f, fresh).changed, "one that ends in time: wait");
        f.casting = false;
        f.mayHide = false;
        Expect(FS::Step(f, fresh).stays == Stay::Off, "the key is 0: counted all the same");
        f.cast.leftMs = 2000;
        Expect(!FS::Step(f, fresh).castsUntilMs, "... and nothing planned");
    }
    {
        currentCase = "cover-return";
        FS::Facts f = Healer();
        FS::Result r = Hiding(f);
        Expect(HidesAt(r, f.exit.at), "behind");
        f.needed = true;
        r = Go(f, r);
        Expect(r.ended == End::Needed && r.changed && OpenFor(r, Why::NoCover), "the partner drops: out in that step");
        f.needed = false;
        r = Go(f, r, 100);
        Expect(!r.changed && !r.hasEntry, "the same cast begins it no second time");
    }
    {
        currentCase = "cover-end";
        FS::Facts f = Healer();
        FS::Result r = Hiding(f);
        f.castEnded = true;
        f.cast = FS::Cast{};
        r = Go(f, r);
        Expect(r.ended == End::Broken && r.changed && !r.stopsReach, "the caster stops by itself");
        f.castEnded = false;
        CastAt(f, 2500, 1100, 4.0f);
        r = Go(f, r);
        Expect(r.state.stance == Stance::Behind, "the next cast is another one, however soon it comes");
    }
    {
        currentCase = "cover-fire";
        FS::Facts f = Healer();
        FS::Result r = Hiding(f);
        f.heldShut = true;
        f.exitKnown = false;
        r = Go(f, r, 50);
        Expect(r.state.stance == Stance::Behind && !r.hasEntry && r.stopsReach, "no entry into the fire");
        f.exitKnown = true;
        f.exit = PlaceAt(other, 3.0f, 1.0f);
        FS::Result const moved = Go(f, r, 50);
        Expect(HidesAt(moved, other) && moved.changed && moved.ended == End::Shut, "another place that fits");
        f.exit.found = false;
        r = Go(f, r, 50);
        Expect(r.ended == End::Shut && r.state.stance == Stance::Open, "... or the end");
        f = Healer();
        r = Hiding(f);
        f.placeSeen = true;
        Expect(Go(f, r, 50).ended == End::Seen, "in sight again, and no other fits");
        f.placeSeen = false;
        f.carried = true;
        f.exitKnown = false;
        r = Go(f, r, 50);
        Expect(r.state.stance == Stance::Behind && !r.changed, "a bot in the air keeps its stance");
        f.carried = false;
        f.exitKnown = true;
        f.exit = PlaceAt(other, 3.0f, 1.0f);
        r = Go(f, r, 50);
        Expect(HidesAt(r, other) && r.ended == End::Moved, "... and asks anew where it lands");
    }
    {
        currentCase = "cover-doodad";
        FS::Facts f = Healer();
        CastAt(f, 2500, 900, 4.0f);
        f.exit = FC::Place{};
        Expect(FS::Step(f, fresh).stays == Stay::NoCover, "no cell is hidden");
    }
    {
        currentCase = "rooted";
        FS::Facts f = Healer();
        CastAt(f, 2500, 2000, 4.0f);
        f.canMove = false;
        FS::Result r = FS::Step(f, fresh);
        Expect(r.castsUntilMs && r.stays == Stay::None, "planned all the same");
        f.cast.leftMs = 900;
        r = FS::Step(f, r.state);
        Expect(r.stays == Stay::Held && !r.hasEntry, "still rooted at the moment to leave");
    }
    {
        currentCase = "own long cast, control comes";
        FS::Facts f = Healer();
        CastAt(f, 1500, 900, 4.0f);
        f.cast.control = f.casting = f.mayBreakOwn = true;
        f.ownLeftMs = 2000;
        FS::Result const r = FS::Step(f, fresh);
        Expect(HidesAt(r, f.exit.at) && r.stopOwnCast && r.state.why == Why::Control, "the own cast is stopped");
    }
    {
        currentCase = "near-cover";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        Expect(NearAt(r, Why::Better, cover), "the best stand");
        f.at = cover;
        f.here = f.held = StandAt(cover, 0.0f, 2.0f, 0.0f);
        r = Go(f, r);
        Expect(NearAt(r, Why::Better, cover) && !r.changed, "arrived: quiet");
        f = Healer();
        f.best = f.here;
        Expect(OpenFor(FS::Step(f, fresh), Why::NoCover), "among trees: nothing hides");
        f.here.exitYards = 4.0f;
        f.here.cost = 0.0f;
        Expect(NearAt(FS::Step(f, fresh), Why::Here, f.at), "a good place is where it stands");
        f.budget = 0.0f;
        Expect(OpenFor(FS::Step(f, fresh), Why::Off), "the key is 0");
        f.budget = 6.0f;
        f.enemyPlayer = false;
        Expect(OpenFor(FS::Step(f, fresh), Why::NoEnemy), "creatures only");
    }
    {
        currentCase = "stand-hold";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        f.heldAsked = true;
        f.held = f.best;
        f.best = StandAt(other, 5.0f, 2.0f, 1.8f);
        for (int i = 0; i < 50; ++i)
        {
            r = Go(f, r);
            Expect(!r.changed, "two places of equal worth: the first stays");
        }
        f.held.cost = 4.8f;
        r = Go(f, r);
        Expect(r.ended == End::Better && NearAt(r, Why::Better, other), "a gain takes it, once the hold is over");
        std::swap(f.held, f.best);
        f.held.cost = 9.0f;
        Expect(!Go(f, r).changed, "... and not within the hold");
    }
    {
        currentCase = "near-cover-hunter";
        FS::Facts f = Healer();
        f.role = FP::Role::Ranged;
        f.watched = Watched::Target;
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result const r = FS::Step(f, fresh);
        FS::Facts near = f;
        near.heldAsked = near.heldFails = true;
        FS::Result failed = Go(near, r);
        Expect(failed.ended == End::Failed && OpenFor(failed, Why::NoCover), "the target comes too near: failed");
        near.best = StandAt(other, 5.0f, 2.0f, 1.8f);
        failed = Go(near, r);
        Expect(NearAt(failed, Why::Failed, other), "... another place at once");
        near = f;
        near.backSteps = true;
        FS::Result const kites = Go(near, r);
        Expect(kites.ended == End::Kites && OpenFor(kites, Why::Rest), "a back step ends it");
    }
    {
        currentCase = "healer-reach";
        FS::Facts f = Healer();
        f.here = StandAt(f.at, 0.0f, 3.0f, 4.0f);
        f.here.healerSees = false;
        f.best = StandAt(cover, 2.0f, 3.0f, 0.7f);
        Expect(NearAt(FS::Step(f, fresh), Why::Better, cover), "the healer's sight is worth the walk");
    }
    {
        currentCase = "melee-circler";
        FS::Facts f = Healer();
        f.role = FP::Role::Melee;
        f.budget = 0.0f;
        f.watched = Watched::Healer;
        FS::Circler watch;
        FS::Result r;
        f.healerSaw = PlaceAt(cover, 5.0f);
        std::uint32_t began = 0;
        for (int i = 0; i < 40 && r.state.stance == Stance::Open; ++i, began += 200)
        {
            f.circled = FS::Circles(watch, 9, i % 5 == 0, 12.0f, f.nowMs + 200);
            r = Go(f, r);
        }
        Expect(NearAt(r, Why::Circler, cover) && r.stopsReach && began >= FS::CIRCLE_MS && began < 4000,
               "after 3 s, a third in sight, no gain: to the last place the healer saw");
        f.circled = FS::Circles(watch, 9, false, 14.0f, f.nowMs + 200);
        r = Go(f, r);
        Expect(f.circled && !r.changed && r.stopsReach, "it stays while the target is out of sight");
        f.circled = FS::Circles(watch, 9, true, 14.0f, f.nowMs + 200);
        FS::Result const seen = Go(f, r);
        Expect(!f.circled && seen.ended == End::Better && OpenFor(seen, Why::Off), "in sight: after it");
        f.circled = true;
        f.healerSaw = FC::Place{};
        Expect(Go(f, r).ended == End::Lost, "no healer any more");
        Expect(!FS::Step(f, fresh).changed, "without a healer it follows");
        watch = FS::Circler{};
        for (std::uint32_t ms = 1000; ms < 9000; ms += 200)
            Expect(!FS::Circles(watch, 9, false, 30.0f - static_cast<float>(ms) / 1000.0f, ms), "it gains: no circler");
    }
    {
        currentCase = "hold-place";
        FS::Facts f = Healer();
        f.watched = Watched::Spot;
        f.anchorId = 0;
        f.budget = 0.0f;
        f.enemyPlayer = false;
        f.mainEnemy = 0;
        f.here = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
        f.here.place.found = false;
        f.best = StandAt(cover, 5.0f, FC::EXIT_FAR_YARDS, 13.8f);
        FS::Result r = FS::Step(f, fresh);
        Expect(NearAt(r, Why::Named, cover), "a named place without cover and without a fight");
        f.at = Point{40.0f, 0.0f};
        r = Go(f, r);
        Expect(NearAt(r, Why::Named, cover) && !r.changed, "a target takes the bot away; the place stays");
        f.needed = f.healsFirst = true;
        Expect(Go(f, r).hasEntry, "it knows no patient");
        f.ordered = true;
        r = Go(f, r);
        Expect(r.ended == End::Order && OpenFor(r, Why::Rest), "an order pauses it");
    }
    {
        currentCase = "area-unseen";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        f.walksElse = true;
        r = Go(f, r);
        Expect(!r.hasEntry && !r.changed && r.state.stance == Stance::Near, "beside a path: quiet, the place kept");
        CastAt(f, 2500, 900, 4.0f);
        Expect(FS::Step(f, r.state).state.stance == Stance::Behind, "... Behind may begin there");
    }
    {
        currentCase = "near-hurt";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        f.needed = true;
        FS::Result r = FS::Step(f, fresh);
        Expect(NearAt(r, Why::Better, cover), "a hurt partner: it heals from near cover as well");
        f.healsFirst = true;
        r = Go(f, r);
        Expect(!r.hasEntry && !r.changed && r.state.stance == Stance::Near, "one near death: the heal, then the walk");
        f.healsFirst = false;
        Expect(NearAt(Go(f, r), Why::Better, cover), "... and on to the same place");
    }
    {
        currentCase = "turns";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        f.walksElse = true;
        r = Go(f, r);
        Expect(!r.changed && !r.hasEntry, "the path breaks in once: the place waits");
        f.walksElse = false;
        r = Go(f, r);
        Expect(r.hasEntry, "... and is walked to again");
        f.walksElse = true;
        r = Go(f, r);
        Expect(r.ended == End::Failed, "twice within the hold: the way does not serve");
    }
    {
        currentCase = "the anchor behind a wall";
        FS::Facts f = Healer();
        f.best = StandAt(cover, 5.0f, 2.0f, 1.8f);
        FS::Result r = FS::Step(f, fresh);
        f.heldAsked = f.heldFails = f.walksElse = true;
        r = Go(f, r);
        Expect(r.ended == End::Failed && OpenFor(r, Why::Rest), "failed beside the path: open");
        f.heldAsked = f.walksElse = false;
        std::uint32_t const failedMs = f.nowMs;
        while (r.state.stance == Stance::Open && f.nowMs < failedMs + 10000)
            r = Go(f, r);
        Expect(f.nowMs - failedMs == FS::PLACE_HOLD_MS && NearAt(r, Why::Better, cover), "the place is out for 4 s");
        f.watched = Watched::None;
        Expect(Go(f, r).ended == End::Lost, "no anchor");
    }
    {
        currentCase = "a person's order";
        FS::Facts f = Healer();
        FS::Result r = Hiding(f);
        f.ordered = true;
        r = Go(f, r);
        Expect(r.ended == End::Order && OpenFor(r, Why::Rest) && !r.castsUntilMs, "while it hides");
        f = Healer();
        CastAt(f, 2500, 2000, 4.0f);
        r = FS::Step(f, fresh);
        f.ordered = true;
        r = Go(f, r);
        Expect(!r.castsUntilMs && !r.hasEntry, "... or plans to");
        f.steers = false;
        Expect(!FS::Step(f, r.state).hasEntry, "no fight");
    }
    {
        currentCase = "the clock's wrap";
        FS::Facts f = Healer();
        f.nowMs = 0u - 900u;
        CastAt(f, 2500, 1500, 4.0f);
        FS::Result r = FS::Step(f, fresh);
        for (int i = 0; i < 4 && r.state.stance != Stance::Behind; ++i)
            r = Go(f, r);
        Expect(HidesAt(r, f.exit.at), "a hide");
        f.cast.leftMs = 5000;
        r = Go(f, r, 3900);
        Expect(HidesAt(r, f.exit.at), "... held across it");
        r = Go(f, r, 100);
        Expect(r.ended == End::Long, "... and ended after HIDE_MAX_MS");
    }
    {
        currentCase = "patient";
        std::array<FS::Mate, 3> mates{FS::Mate{1, 10.0f, 90.0f}, FS::Mate{2, 20.0f, 85.0f}, FS::Mate{3, 45.0f, 20.0f}};
        Expect(FS::Patient(mates, 3, 1) == 3, "the fight's latched one, however far");
        Expect(FS::Patient(mates, 0, 0) == 2 && FS::Patient(mates, 0, 1) == 1, "the lowest in reach; a held one stays");
        mates[1].healthPct = 79.0f;
        Expect(FS::Patient(mates, 0, 1) == 2, "one under the line replaces it");
        mates[0].healthPct = 79.5f;
        Expect(FS::Patient(mates, 0, 1) == 1, "... not when both are");
        mates[0].healthPct = 0.0f;
        Expect(FS::Patient(mates, 1, 1) == 2, "a dead one is none");
    }
}

// ---------------------------------------------------------------------------------------------- the random streams

struct Spot
{
    FC::Stand stand;
    bool fails = false;
    bool shut = false;
    bool seen = false;  // an exit's: the caster sees it
};

struct WorldCast
{
    FS::Cast cast;
    std::uint32_t endMs = 0;
    int answers = 0;
    bool runs = false;
    bool hangs = false;
};

// A drawn world of facts. Its own rules say which place is best and which exit is there, as the reader will
struct Stream
{
    static constexpr std::size_t SPOTS = 5;
    static constexpr std::size_t EXITS = 3;

    Generator gen;
    FS::Facts f;  // the facts that hold until an event changes them
    std::array<Spot, SPOTS> spots;
    std::array<Spot, EXITS> exits;
    std::array<WorldCast, 3> casts;
    bool blind = false;  // the search takes places that fail at the first look
    std::uint32_t exitReadyMs = 0;
    std::uint32_t ownEndMs = 0;
    std::uint32_t checkMs = 0;
    bool heldWasBad = false;

    explicit Stream(std::uint32_t seed) : gen(seed)
    {
        f = Healer();
        f.nowMs = gen.Chance(5) ? 0u - gen.Below(20000) : 1000 + gen.Below(1000000);
        blind = gen.Chance(20);
        FP::Role const roles[] = {FP::Role::Healer, FP::Role::Healer, FP::Role::Ranged, FP::Role::Melee};
        f.role = roles[gen.Below(4)];
        f.mayHide = !gen.Chance(10);
        f.heldAsked = false;
        for (Spot& spot : spots)
            Draw(spot);
        for (std::size_t e = 0; e < EXITS; ++e)
            exits[e].stand = StandAt(Point{20.0f + 4.0f * static_cast<float>(e), 0.0f}, 9.0f, 0.0f, 0.0f);
        for (int i = 0; i < 6; ++i)
            Event();
    }

    void Draw(Spot& spot)
    {
        float const angle = gen.In(0.0f, SR::TWO_PI);
        float const walk = gen.In(2.5f, 7.5f);
        float const exit = gen.Chance(30) ? FC::EXIT_FAR_YARDS : gen.In(0.0f, 14.0f);
        float const cost = 0.35f * walk + 1.5f * std::max(0.0f, exit - f.budget) + (gen.Chance(30) ? 4.0f : 0.0f);
        spot.stand = StandAt(Point{walk * std::cos(angle), walk * std::sin(angle)}, walk, exit, cost);
        spot.fails = gen.Chance(25);
        spot.shut = gen.Chance(10);
    }

    void Event()
    {
        auto const flip = [&](bool& value, std::uint32_t onPct) { value = gen.Chance(onPct); };
        switch (gen.Below(20))
        {
            case 0:
                flip(f.steers, 90);
                break;
            case 1:
                flip(f.enemyPlayer, 90);
                break;
            case 2:
                flip(f.ordered, 25);
                break;
            case 3:
                flip(f.walksElse, 30);
                break;
            case 4:
                flip(f.backSteps, 30);
                break;
            case 5:
                flip(f.needed, 30);
                flip(f.healsFirst, 20);
                break;
            case 6:
                flip(f.canMove, 80);
                break;
            case 7:
                flip(f.carried, 20);
                break;
            case 8:
            {
                Watched const what[] = {Watched::Patient, Watched::Patient, Watched::Target,
                                        Watched::Spot,    Watched::Mate,    Watched::None};
                f.watched = what[gen.Below(6)];
                f.anchorId = f.watched == Watched::Spot || f.watched == Watched::None ? 0 : 50 + gen.Below(3);
                break;
            }
            case 9:
                f.mainEnemy = gen.Chance(80) ? 9 : 0;
                break;
            case 10:
                f.budget = gen.Chance(85) ? 6.0f : 0.0f;
                break;
            case 11:
                f.here.place.found = gen.Chance(80);
                f.here.exitYards = f.here.place.found && gen.Chance(50) ? gen.In(0.0f, 14.0f) : FC::EXIT_FAR_YARDS;
                f.here.cost = f.here.place.found ? 1.5f * std::max(0.0f, f.here.exitYards - f.budget) : 12.0f;
                break;
            case 12:
                f.casting = gen.Chance(60);
                ownEndMs = f.nowMs + 200 + gen.Below(2500);
                flip(f.mayBreakOwn, 40);
                break;
            case 13:
                flip(f.circled, 60);
                f.healerSaw = PlaceAt(spots[0].stand.place.at, 7.0f);
                break;
            case 14:
                f.healerSaw.found = gen.Chance(70);
                break;
            case 15:
                flip(f.searched, 90);
                break;
            case 16:
                exits[gen.Below(EXITS)].seen = gen.Chance(40);
                break;
            case 17:
                exits[gen.Below(EXITS)].shut = gen.Chance(40);
                break;
            default:
                Draw(spots[gen.Below(SPOTS)]);
                break;
        }
    }

    void CastEvent()
    {
        WorldCast& it = casts[gen.Below(3)];
        if (it.runs)
        {
            it.runs = gen.Chance(60);  // stopped, or left alone
            return;
        }
        it.runs = true;
        it.answers = 0;
        it.hangs = false;
        it.cast = FS::Cast{};
        it.cast.caster = 100 + static_cast<std::uint64_t>(&it - casts.data());
        it.cast.spell = 7 + gen.Below(2);
        it.cast.totalMs = 800 + 100 * gen.Below(30);
        it.hangs = gen.Chance(5);
        it.cast.channel = gen.Chance(15);
        it.cast.control = gen.Chance(30);
        it.cast.needsSight = !gen.Chance(15);
        it.cast.dueMs = f.nowMs + 250;
        it.endMs = f.nowMs + it.cast.totalMs;
        exitReadyMs = std::max(exitReadyMs, f.nowMs + 200 + gen.Below(400));
        for (Spot& exit : exits)
            exit.stand.place.edge = gen.In(0.0f, 9.0f);
    }

    // The facts of this step
    FS::Facts Facts(FS::State const& s, WorldCast*& asked)
    {
        for (WorldCast& it : casts)
        {
            it.runs = it.runs && static_cast<std::int32_t>(it.endMs - f.nowMs) > 0;
            it.cast.leftMs = it.runs ? it.endMs - f.nowMs : 0;
        }
        // A cast that hangs while the bot hides from it
        for (WorldCast& it : casts)
            if (it.hangs && it.runs && it.cast.leftMs < 700 && s.stance == Stance::Behind &&
                it.cast.caster == s.cast.caster)
            {
                it.cast.leftMs = 700;
                it.endMs = f.nowMs + 700;
            }
        f.casting = f.casting && static_cast<std::int32_t>(ownEndMs - f.nowMs) > 0;
        FS::Facts now = f;
        now.healerSaw.found = f.healerSaw.found && !ShutAt(f.healerSaw.at) && (blind || !spots[0].fails);
        now.ownLeftMs = f.casting ? ownEndMs - f.nowMs : 0;
        now.best = FC::Stand{};
        FS::Left const left = FS::LastLeft(s, now.nowMs);
        for (Spot const& spot : spots)
            if (!spot.shut && (blind || !spot.fails) && (!left.atMs || !Near(left.at, spot.stand.place.at, 2.0f)) &&
                (!now.best.place.found || spot.stand.cost < now.best.cost))
                now.best = spot.stand;

        asked = nullptr;
        bool bad = false;
        if (s.stance == Stance::Behind)
        {
            for (WorldCast& it : casts)
                if (it.runs && it.cast.caster == s.cast.caster && it.cast.spell == s.cast.spell)
                    asked = &it;
            now.castEnded = !asked;
            now.sawBot = gen.Chance(30);
            for (Spot const& exit : exits)
                if (Near(exit.stand.place.at, s.place.at))
                {
                    now.heldShut = exit.shut;
                    now.placeSeen = exit.seen;
                }
            bad = now.heldShut || now.placeSeen || f.carried;
        }
        else
        {
            for (WorldCast& it : casts)
                if (it.runs && !FS::Answered(s, it.cast, now.nowMs) && (!asked || it.cast.leftMs < asked->cast.leftMs))
                    asked = &it;
            if (s.stance == Stance::Near)
            {
                now.heldAsked = now.nowMs - checkMs >= 500;
                now.held = f.here;
                now.held.place.at = s.place.at;
                for (Spot const& spot : spots)
                    if (Near(spot.stand.place.at, s.place.at))
                    {
                        now.held = spot.stand;
                        now.heldFails = now.heldAsked && spot.fails;
                        now.heldShut = spot.shut;
                    }
                if (now.heldAsked)
                    checkMs = now.nowMs;
            }
        }
        if (bad && !heldWasBad)
            exitReadyMs = now.nowMs + 300;
        heldWasBad = bad;
        if (asked)
            now.cast = asked->cast;
        now.exitKnown = asked && !f.carried && static_cast<std::int32_t>(exitReadyMs - now.nowMs) <= 0;
        for (Spot const& exit : exits)
            if (now.exitKnown && !exit.shut && !exit.seen && !now.exit.found)
                now.exit = exit.stand.place;
        return now;
    }

    bool ShutAt(Point at) const
    {
        for (Spot const& spot : spots)
            if (spot.shut && Near(spot.stand.place.at, at))
                return true;
        for (Spot const& exit : exits)
            if (exit.shut && Near(exit.stand.place.at, at))
                return true;
        return false;
    }
};

struct Counts
{
    long steps = 0;
    long changes = 0;
    std::array<long, 3> in{};
    std::array<long, static_cast<std::size_t>(End::Count)> ends{};
    std::array<long, static_cast<std::size_t>(Stay::Count)> stays{};
};

// What of the facts can change a stance, the clock and the bars apart
std::vector<double> Print(FS::Facts const& f, FS::State const& s)
{
    auto const stand = [](FC::Stand const& it)
    { return std::array<double, 5>{it.place.found ? 1.0 : 0.0, it.place.at.x, it.place.at.y, it.exitYards, it.cost}; };
    std::vector<double> out{
        f.steers ? 1.0 : 0.0, f.enemyPlayer ? 1.0 : 0.0, f.ordered ? 1.0 : 0.0, f.walksElse ? 1.0 : 0.0,
        f.backSteps ? 1.0 : 0.0, f.canMove ? 1.0 : 0.0, f.carried ? 1.0 : 0.0, f.casting ? 1.0 : 0.0,
        f.needed ? 1.0 : 0.0, f.healsFirst ? 1.0 : 0.0, f.searched ? 1.0 : 0.0, f.heldShut ? 1.0 : 0.0,
        f.heldAsked ? 1.0 : 0.0, f.heldFails ? 1.0 : 0.0, f.placeSeen ? 1.0 : 0.0, f.castEnded ? 1.0 : 0.0,
        f.circled ? 1.0 : 0.0, f.healerSaw.found ? 1.0 : 0.0, f.exitKnown ? 1.0 : 0.0, f.exit.found ? 1.0 : 0.0,
        f.exit.at.x, f.healerSaw.at.x, f.healerSaw.at.y, f.exit.edge, f.budget, static_cast<double>(f.watched),
        static_cast<double>(f.anchorId), static_cast<double>(f.mainEnemy), static_cast<double>(f.cast.caster),
        static_cast<double>(f.cast.spell),
        // The held answers are of this place
        static_cast<double>(s.stance), s.place.at.x, s.place.at.y};
    for (FC::Stand const& it : {f.here, f.best})
        for (double const value : stand(it))
            out.push_back(value);
    return out;
}

bool Passed(std::uint32_t atMs, std::uint32_t lastMs, std::uint32_t nowMs)
{
    return static_cast<std::int32_t>(atMs - lastMs) > 0 && static_cast<std::int32_t>(atMs - nowMs) <= 0;
}

void RunStream(std::uint32_t seed, Counts& counts)
{
    currentSeed = seed;
    Stream w(seed);
    FS::State s;
    std::vector<double> print;
    std::uint32_t lastMs = w.f.nowMs - 1;
    std::uint32_t lastLeft = 0;
    std::uint32_t orderMs = 0;
    bool orderKnown = false;
    std::uint32_t hideMs = 0;
    std::vector<std::pair<Point, std::uint32_t>> bad;
    int frozen = 0;
    int freeChanges = 0;
    std::vector<Point> taken;
    for (int step = 0; step < 150; ++step)
    {
        currentStep = step;
        if (frozen)
            --frozen;
        else if (w.gen.Chance(3))
        {
            frozen = 45;
            freeChanges = 0;
            taken.clear();
        }
        if (!frozen && w.gen.Chance(30))
            w.Event();
        if (!frozen && w.gen.Chance(12))
            w.CastEvent();
        WorldCast* cast = nullptr;
        FS::Facts const f = w.Facts(s, cast);
        std::uint32_t const now = f.nowMs;
        FS::Result const r = FS::Step(f, s);
        FS::State const& a = r.state;
        bool const named = f.watched == Watched::Spot || f.watched == Watched::Mate;
        bool const newHide = a.stance == Stance::Behind && (s.stance != Stance::Behind || a.sinceMs != s.sinceMs);
        std::uint32_t const walk = static_cast<std::uint32_t>(f.exit.edge / f.speed * 1000.0f);
        std::uint32_t const left = f.cast.leftMs;
        ++counts.steps;
        ++counts.in[static_cast<std::size_t>(a.stance)];
        ++counts.stays[static_cast<std::size_t>(r.stays)];
        if (r.changed)
        {
            ++counts.changes;
            ++counts.ends[static_cast<std::size_t>(r.ended)];
        }

        // The result says what happened
        bool const other = a.stance != s.stance || (a.stance != Stance::Open && !Near(a.place.at, s.place.at));
        Check(0, r.changed || !other, "a change is told");
        Check(0, a.stance != Stance::Open || !r.hasEntry, "Open has an entry");
        Check(0, !r.changed || s.stance == Stance::Open || r.ended != End::None, "what was ended has its end");
        Check(0, !r.hasEntry || Near(Point{r.entry.x, r.entry.y}, a.place.at), "the entry is the place");

        Check(1, !r.hasEntry || !w.ShutAt(a.place.at), "an entry leads into shut ground");
        Check(2, !newHide || r.stopOwnCast == f.casting, "a hide begins beside an own cast");
        Check(2, !r.stopOwnCast || (f.casting && f.mayBreakOwn), "an own cast is stopped that may not be");
        Check(3, !r.hasEntry || f.enemyPlayer || named, "an entry without an enemy player");
        if (f.ordered && f.steers)
        {
            orderMs = now;
            orderKnown = true;
        }
        Check(4, !r.hasEntry || (f.steers && !f.ordered && (!orderKnown || now - orderMs >= FS::ORDER_REST_MS)),
              "an entry during or soon after an order");

        // 5: what ended a place for good keeps it out; a better one is better and comes after the hold
        std::erase_if(bad, [now](auto const& it) { return now - it.second >= FS::PLACE_HOLD_MS; });
        if (r.changed && s.stance == Stance::Near &&
            (r.ended == End::Failed || r.ended == End::Shut || r.ended == End::Kites))
            bad.push_back({s.place.at, now});
        if (r.changed && a.stance == Stance::Near)
        {
            bool out = false;
            for (auto const& it : bad)
                out = out || Near(it.first, a.place.at, FC::LEFT_YARDS - 0.01f);
            Check(5, !out, "a place that failed is taken again within the hold");
            if (r.ended == End::Better && s.stance == Stance::Near && a.why != Why::Circler && s.why != Why::Circler)
                Check(5, now - s.placedMs >= FS::PLACE_HOLD_MS && f.best.cost <= f.held.cost - f.gain,
                      "a better place without the hold or the gain");
        }
        // A stance changes only at a changed fact or at a clock's end
        std::vector<double> nowPrint = Print(f, s);
        bool clock = (s.restUntilMs && Passed(s.restUntilMs, lastMs, now)) ||
                     (s.stance != Stance::Open && Passed(s.placedMs + FS::PLACE_HOLD_MS, lastMs, now)) ||
                     (s.stance == Stance::Behind && Passed(s.sinceMs + FS::HIDE_MAX_MS, lastMs, now)) ||
                     (cast && (Passed(f.cast.dueMs, lastMs, now) ||
                               (lastLeft > walk + FS::EDGE_MARGIN_MS && left <= walk + FS::EDGE_MARGIN_MS)));
        for (FS::Left const& it : s.left)
            clock = clock || (it.atMs && Passed(it.atMs + FS::PLACE_HOLD_MS, lastMs, now));
        Check(5, !r.changed || step == 0 || clock || nowPrint != print, "a change without a changed fact");
        // Nothing in the world changes: one change at most, and no place twice
        bool const casts = w.casts[0].runs || w.casts[1].runs || w.casts[2].runs || a.stance == Stance::Behind ||
                           s.stance == Stance::Behind || f.casting;
        if (casts)
            freeChanges = 0;
        else if (frozen && r.changed && !clock)
        {
            ++freeChanges;
            Check(5, freeChanges <= 1 || w.blind, "equal facts, two changes");
        }
        if (frozen && r.changed && a.stance == Stance::Near && !w.blind && !casts)
        {
            bool again = false;
            for (Point const at : taken)
                again = again || Near(at, a.place.at);
            Check(5, !again, "equal facts, the same place twice");
            taken.push_back(a.place.at);
        }
        print = std::move(nowPrint);

        if (cast && (newHide || r.stays != Stay::None))
            Check(6, ++cast->answers == 1, "a cast is answered twice");
        if (newHide)
        {
            Check(7, walk + FS::ARRIVE_SLACK_MS <= left, "a hide too late for its edge");
            Check(7, left <= walk + FS::EDGE_MARGIN_MS, "a hide before its moment");
            hideMs = now;
        }
        if (r.castsUntilMs)
            Check(7, r.castsUntilMs - now == left - walk - FS::EDGE_MARGIN_MS || r.castsUntilMs == 1,
                  "planned for another moment");
        Check(8, a.stance != Stance::Behind || !f.needed, "it hides from its patient");
        if (newHide || r.castsUntilMs)
            Check(9, !f.cast.channel && f.cast.needsSight && (f.cast.totalMs >= 1500 || f.cast.control),
                  "it hides from a cast not worth it");
        if (a.stance == Stance::Behind)
            Check(10, now - hideMs < FS::HIDE_MAX_MS, "a hide without end");
        if (a.stance == Stance::Near)
        {
            Check(11, !r.hasEntry || (!f.walksElse && !f.backSteps && (!f.healsFirst || named)),
                  "Near pulls beside what goes first");
            Check(
                11,
                r.hasEntry || f.walksElse || f.backSteps || (f.healsFirst && !named) || r.state.stance != Stance::Near,
                "near cover waits for nothing");
        }
        Check(12, r.stopsReach == (a.stance == Stance::Behind || (a.stance == Stance::Near && a.why == Why::Circler)),
              "the reach is stopped without a cause, or not");

        if (r.stopOwnCast)
            w.f.casting = false;
        s = a;
        lastMs = now;
        lastLeft = left;
        // The layer steps at once after a change, else at its clock
        w.f.nowMs += r.changed ? 50 : 200;
    }
}

void Foes(std::uint32_t seed)
{
    currentSeed = seed;
    Generator gen(seed);
    std::vector<FS::Foe> foes(gen.Below(6));
    for (std::size_t i = 0; i < foes.size(); ++i)
    {
        FP::Style const styles[] = {FP::Style::Melee, FP::Style::Range, FP::Style::Range, FP::Style::Close};
        foes[i] = FS::Foe{i + 1, std::floor(gen.In(1.0f, 60.0f)), styles[gen.Below(4)], gen.Chance(50)};
    }
    std::uint64_t held = 0;
    for (int i = 0; i < 10; ++i)
    {
        std::uint64_t const now = FS::MainEnemy(foes, held);
        FS::Foe const* before = nullptr;
        FS::Foe const* after = nullptr;
        for (FS::Foe const& foe : foes)
        {
            if (foe.id == held && foe.style != FP::Style::Melee && foe.yards <= FS::MAIN_YARDS)
                before = &foe;
            if (foe.id == now)
                after = &foe;
        }
        Check(15, !after || after->style != FP::Style::Melee, "a melee enemy is the main one");
        if (now != held && before)
            Check(15,
                  after &&
                      ((after->afterBot && !before->afterBot) || after->yards <= before->yards - FS::MAIN_NEARER_YARDS),
                  "the main enemy changes without cause");
        std::vector<FS::Foe> turned(foes.rbegin(), foes.rend());
        Check(15, FS::MainEnemy(turned, held) == now, "the order of the foes matters");
        Check(15, FS::MainEnemy(foes, now) == now, "asked again, another answer");
        held = now;
        if (!foes.empty())
        {
            FS::Foe& foe = foes[gen.Below(static_cast<std::uint32_t>(foes.size()))];
            foe.yards = std::max(1.0f, foe.yards + std::floor(gen.In(-12.0f, 12.0f)));
            foe.afterBot = gen.Chance(50);
        }
    }
}

// ---------------------------------------------------------------------------------------------- the joint streams

constexpr std::uint8_t STAND_HIDE = Steering::RankValue(Rank::StandHide);
constexpr std::uint8_t STAND_NEAR = Steering::RankValue(Rank::StandNear);
constexpr std::uint8_t STAND_SOURCE = Steering::SourceValue(Steering::Source::Stand);

struct Pillar
{
    Point at;
    float radius = 0.0f;
};

constexpr int SIDE = 44;  // the floor's cells a yard apart, round 0,0
constexpr float FAR = 1.0e6f;

struct Arena
{
    std::vector<Pillar> pillars;
    std::array<bool, SIDE * SIDE> open{};

    static Point At(int cell)
    {
        return {static_cast<float>(cell % SIDE - SIDE / 2), static_cast<float>(cell / SIDE - SIDE / 2)};
    }
    static int CellOf(Point at)
    {
        auto const line = [](float value)
        { return std::clamp(static_cast<int>(std::lround(value)) + SIDE / 2, 0, SIDE - 1); };
        return line(at.y) * SIDE + line(at.x);
    }
    void Ready()
    {
        for (int c = 0; c < SIDE * SIDE; ++c)
            open[c] = Stands(At(c));
    }
    bool Stands(Point at) const
    {
        if (std::fabs(at.x) > SIDE / 2 - 1 || std::fabs(at.y) > SIDE / 2 - 1)
            return false;
        for (Pillar const& pillar : pillars)
            if (FS::Yards(at, pillar.at) < pillar.radius + 0.4f)
                return false;
        return true;
    }
    bool Sees(Point a, Point b) const
    {
        for (Pillar const& pillar : pillars)
            if (SR::SegmentMin(SR::Sub(a, pillar.at), SR::Sub(b, pillar.at)) < pillar.radius)
                return false;
        return true;
    }
    float Reached(Point from, Point way, float yards) const
    {
        float reached = 0.0f;
        for (float at = 0.25f; at < yards + 0.25f; at += 0.25f)
        {
            float const to = std::min(at, yards);
            if (!Stands(SR::Add(from, SR::Scale(way, to))))
                break;
            reached = to;
        }
        return reached;
    }
    bool Straight(Point a, Point b) const
    {
        float const yards = FS::Yards(a, b);
        return yards < 0.01f || Reached(a, SR::Scale(SR::Sub(b, a), 1.0f / yards), yards) >= yards - 0.01f;
    }
    // Yards from the starts over open cells, and the cell before on the way
    void Flood(std::vector<int> const& starts, float most, std::vector<float>& yards, std::vector<int>& from) const
    {
        yards.assign(SIDE * SIDE, FAR);
        from.assign(SIDE * SIDE, -1);
        std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<>> next;
        for (int const cell : starts)
        {
            yards[cell] = 0.0f;
            next.push({0.0f, cell});
        }
        while (!next.empty())
        {
            auto const [walk, cell] = next.top();
            next.pop();
            if (walk > yards[cell] || walk > most)
                continue;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    int const x = cell % SIDE + dx, y = cell / SIDE + dy;
                    if ((!dx && !dy) || x < 0 || y < 0 || x >= SIDE || y >= SIDE || !open[y * SIDE + x])
                        continue;
                    float const to = walk + (dx && dy ? 1.41421f : 1.0f);
                    if (to >= yards[y * SIDE + x])
                        continue;
                    yards[y * SIDE + x] = to;
                    from[y * SIDE + x] = cell;
                    next.push({to, y * SIDE + x});
                }
        }
    }
};

// What the real search (FightCoverRules) asks of the arena
// As FightCover::Unseen: each side of the anchor as far as the ground goes
std::size_t UnseenFrom(Arena const& arena, Point at, Point anchor, long& rays)
{
    std::size_t unseen = 0;
    for (Point const side : FC::SidesOf(at, anchor))
    {
        float const yards = arena.Reached(anchor, side, FC::SIDE_YARDS);
        if (yards < 1.0f)
            continue;
        ++rays;
        unseen += !arena.Sees(at, SR::Add(anchor, SR::Scale(side, yards)));
    }
    return unseen;
}

struct ArenaAsks
{
    Arena const& arena;
    FC::Floor const& floor;
    Point caster;
    Point anchor;
    Point healer;
    mutable long rays = 0;

    Point Of(std::uint16_t cell) const { return FC::Flat(floor.cells[cell]); }
    bool Ray(std::uint16_t cell, Point to) const
    {
        ++rays;
        return arena.Sees(Of(cell), to);
    }
    bool Hidden(std::uint16_t cell, std::size_t) const { return !Ray(cell, caster); }
    bool SeesAnchor(std::uint16_t cell) const { return Ray(cell, anchor); }
    bool SeesHealer(std::uint16_t cell) const { return Ray(cell, healer); }
    std::size_t Unseen(std::uint16_t cell) const { return UnseenFrom(arena, Of(cell), anchor, rays); }
    bool Straight(FC::Cell from, FC::Cell to) const { return arena.Straight(FC::Flat(from), FC::Flat(to)); }
};

void FloorOf(Arena const& arena, Point centre, FC::Floor& floor, float yards = FC::FLOOR_YARDS)
{
    std::vector<FC::Cell> cells;
    for (int c = 0; c < SIDE * SIDE; ++c)
        if (arena.open[c] && FS::Yards(Arena::At(c), centre) <= yards)
            cells.push_back({Arena::At(c).x, Arena::At(c).y, 0.0f});
    FC::Build(floor, cells, centre, 0.0f, FC::CellsFor(yards));
}

struct Actor
{
    std::uint64_t id = 0;
    Point at;
    float speed = 7.0f;
    bool afterBot = false;
    bool ally = false;
    FP::Style style = FP::Style::Melee;
    std::uint32_t castEndMs = 0;
    std::uint32_t castMs = 0;  // 0: no cast
};

struct JointSum
{
    long steps = 0;
    long nearTaken = 0;
    long hides = 0;
    long kites = 0;
    long failed = 0;
    long breaks = 0;        // Fight's walk broke in on Near's
    long healing = 0;       // a healer's steps while the world moves ...
    long atPlace = 0;       // ... at its place near cover ...
    long ownCasts = 0;      // ... and the casts it began
    long returns = 0;       // a place taken again within the hold
    long turns = 0;         // a third break within the hold at one place
    long turning = 0;       // streams that do not come to rest ...
    long alone = 0;         // ... and those in which this rule gave nothing: Fight's path and its back step
    long ranged = 0;        // a ranged bot's steps while the world moves ...
    long rangedAt = 0;      // ... at its place near cover ...
    long rangedSeen = 0;    // ... in its healer's sight ...
    long rangedPlaces = 0;  // ... the places it took ...
    long rangedCasts = 0;   // ... the casts it began ...
    long rangedRays = 0;    // ... and the rays of its search and its looks
    long rangedMost = 0;    // the most of one stream
    long tooNear = 0;       // a hunter held a place within its least range though its target stood still
    long beginsAgainst = 0;
    long behind = 0;     // steps behind cover ...
    long restsSeen = 0;  // ... at rest there in the caster's sight
    long broken = 0;
    long landed = 0;
    long begins = 0;
    long covered = 0;                // a healer's steps with an exit in the budget where it stands, the world moving
    long farWalks = 0;               // long walks begun ...
    long farDone = 0;                // ... and ended at their place
    long farUrgent = 0;              // steps on such a way while a member is under HEAL_FIRST_PCT
    std::array<long, 6> restless{};  // of `turning`: by the bot's role and what goes on
    std::vector<std::uint32_t> seeds;
};

constexpr int LIVELY = 100;  // steps in which the world moves
constexpr int STILL = 100;   // ... and then stands still
constexpr int SETTLE = 45;   // of which the bot may still walk: a hold's 4 s and its walk
// With a long walk: its rest of 8 s, the walk itself and a hold on top
constexpr int FAR_STILL = 200;
constexpr int FAR_SETTLE = 145;

// `keyed`: a ranged bot regards its healer's sight (VP16). `castless`: nobody casts, so no search but Near's runs
void RunJoint(std::uint32_t seed, JointSum& sum, bool tracing, bool keyed = true, bool castless = false,
              float farWalk = FC::STAND_WALK_YARDS, bool sparse = false, bool wide = false)
{
    bool const far = FC::Far(farWalk);
    int const still = far ? FAR_STILL : STILL;
    int const settle = far ? FAR_SETTLE : SETTLE;
    currentSeed = seed;
    Generator gen(seed ^ 0x5a5a5a5au);
    Arena arena;
    for (std::uint32_t i = 1 + gen.Below(4); i; --i)
        arena.pillars.push_back({{gen.In(-12.0f, 12.0f), gen.In(-12.0f, 12.0f)}, gen.In(1.0f, 3.5f)});
    // Few and far apart
    if (sparse)
        for (std::size_t i = 0; i < arena.pillars.size(); ++i)
            arena.pillars[i].at = {(i % 2 ? 11.0f : -13.0f) + 0.2f * arena.pillars[i].at.x,
                                   (i / 2 ? 12.0f : -12.0f) + 0.2f * arena.pillars[i].at.y};
    arena.Ready();
    auto const stand = [&]
    {
        Point at;
        do
            at = {gen.In(-19.0f, 19.0f), gen.In(-19.0f, 19.0f)};
        while (!arena.Stands(at));
        return at;
    };
    bool const healer = gen.Chance(50);
    float const reach = healer ? 38.0f : gen.Chance(50) ? 28.0f : 20.0f;
    // Half of the ranged bots are hunters
    Generator own(seed ^ 0x3c3c3c3cu);
    FS::Range const range{reach, !healer && own.Chance(50) ? 7.0f : 0.0f};
    bool const healerCounts =
        FS::HealerCostOf(healer ? FP::Role::Healer : FP::Role::Ranged, {true, true, keyed}) > 0.0f;
    long streamRays = 0;
    Point bot = stand();
    float const speed = 7.0f;
    std::array<Actor, 3> actors;
    actors[0] = {9, stand(), 7.0f, gen.Chance(60), false, FP::Style::Range, 0, 0};
    actors[1] = {
        8, stand(), gen.Chance(50) ? 7.0f : gen.Chance(50) ? 3.5f : 0.0f, gen.Chance(60), false, FP::Style::Melee,
        0, 0};
    actors[2] = {50, stand(), 7.0f, false, true, FP::Style::Melee, 0, 0};
    std::vector<FP::Area> areas;
    // The caster casts at the bot also in the still part, in half of the streams: the back row's cause for a healer
    bool const castsOn = gen.Chance(50);
    std::array<Point, 3> goals{actors[0].at, actors[1].at, actors[2].at};

    FP::Memory fightMemory;
    SR::Memory layerMemory;
    FP::CastWait casts;
    FS::State s;
    FS::Watches watches{};
    FS::Result last;
    std::uint64_t lastBack = 0;
    std::uint32_t now = 100000;
    std::uint32_t solvedMs = 0;
    std::uint32_t lookedMs = 0;
    std::uint32_t areaEndMs = 0;
    std::uint32_t ownEndMs = 0;
    bool went = false;
    bool solve = true;
    FC::Stand here, best;
    FC::Place exit;
    bool exitKnown = false;
    Point exitAt;
    std::uint64_t sweptCast = 0;
    std::vector<std::pair<Point, std::uint32_t>> gone;
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    FC::Place way;  // the held place with the way as last drawn
    std::uint32_t drawnMs = 0;
    bool noWay = false;
    std::uint32_t needEndMs = 0;
    std::uint32_t urgentEndMs = 0;
    std::vector<std::uint32_t> breaks;
    std::uint32_t brokenMs = 0;
    float walkedStill = 0.0f;
    int changesStill = 0;
    float walkedAlone = 0.0f;
    FC::Stand target;  // the stand the held place was chosen as
    std::uint32_t entryMs = 0;
    std::uint32_t sightMs = 0;
    bool sight = false;
    for (int step = 0; step < LIVELY + still; ++step, now += 200)
    {
        currentStep = step;
        bool const lively = step < LIVELY;
        ++sum.steps;
        // The world
        for (std::size_t i = 0; lively && i < actors.size(); ++i)
        {
            Actor& actor = actors[i];
            if (gen.Chance(4))
                goals[i] = stand();
            Point const goal = actor.id == 8 && actor.afterBot ? bot : goals[i];
            float const apart = FS::Yards(actor.at, goal);
            float const stop = actor.id == 8 && actor.afterBot ? 3.0f : 0.5f;
            if (actor.castMs || apart <= stop || actor.speed <= 0.0f)
                continue;
            Point const to =
                SR::Add(actor.at, SR::Scale(SR::Sub(goal, actor.at), std::min(actor.speed * 0.2f, apart) / apart));
            if (arena.Stands(to))
                actor.at = to;
        }
        Actor& caster = actors[0];
        if (caster.castMs && now >= caster.castEndMs)
            caster.castMs = 0;
        else if (!castless && !caster.castMs && arena.Sees(caster.at, bot) && (lively ? gen.Chance(12) : castsOn))
        {
            // In the still part short ones, which nobody hides from
            caster.castMs = lively ? 1500 + 100 * gen.Below(15) : 1200;
            caster.castEndMs = now + caster.castMs;
        }
        if (lively && gen.Chance(6))
            needEndMs = now + 200 * gen.Below(40);
        if (lively && gen.Chance(3))
            urgentEndMs = now + 200 * gen.Below(20);
        if (lively && gen.Chance(2))
        {
            areas = {FP::Area{bot.x + gen.In(-2.0f, 2.0f), bot.y, 4.0f, 500.0f}};
            areaEndMs = now + 5000;
        }
        if (now >= areaEndMs)
            areas.clear();
        if (ownEndMs && now >= ownEndMs)
            ownEndMs = 0;

        // Fight
        Actor const& anchor = actors[healer ? 2 : 0];
        std::array<SR::Unit, 3> units;
        std::array<bool, 3> fightsUs{true, true, false};
        FP::BackPick pick;
        pick.role = healer ? FP::Role::Healer : FP::Role::Ranged;
        pick.selected = 9;
        pick.last = lastBack;
        pick.stepFrom = fightMemory.back.yards > 0.0f ? fightMemory.back.enemyId : 0;
        for (std::size_t i = 0; i < units.size(); ++i)
        {
            Actor const& actor = actors[i];
            units[i].id = actor.id;
            units[i].side = actor.ally ? SR::Side::Ally : SR::Side::Enemy;
            units[i].x = units[i].homeX = actor.at.x;
            units[i].y = units[i].homeY = actor.at.y;
            units[i].allowedSpeed = lively ? actor.speed : 0.0f;
            units[i].targetsBot = actor.afterBot;
            units[i].state = actor.afterBot ? SR::UnitState::FightsBot : SR::UnitState::FightsOther;
            units[i].closesTo = 3.0f;
            units[i].attacksFromRange = actor.style == FP::Style::Range;
            if (!actor.ally)
                pick.Offer({actor.id, FS::Yards(bot, actor.at), 5.0f, actor.afterBot, actor.style});
        }
        FP::Facts ff;
        ff.nowMs = now;
        ff.inFight = true;
        ff.x = bot.x;
        ff.y = bot.y;
        ff.speed = speed;
        ff.health = 1000.0f;
        ff.role = pick.role;
        ff.targetId = anchor.id;
        ff.reach = reach;
        // As old as the layer's (Steering's AnchorInSight)
        if (now - sightMs >= SR::SIGHT_RECHECK_MS)
        {
            sightMs = now;
            sight = arena.Sees(bot, anchor.at);
        }
        ff.targetInSight = sight;
        ff.units = units.data();
        ff.unitCount = units.size();
        ff.fightsUs = fightsUs.data();
        ff.areas = areas.data();
        ff.areaCount = areas.size();
        ff.casting = ownEndMs != 0;
        ff.enemyId = lastBack = pick.Enemy();
        ff.enemyReach = 5.0f;
        ff.hardFight = true;
        ff.enemyIsPlayers = true;
        for (Actor const& actor : actors)
            if (actor.id == ff.enemyId)
            {
                ff.enemyCasts = actor.castMs != 0;
                ff.enemySpeed = actor.speed;
                ff.enemyMoves = actor.speed > 0.0f;
            }
        ff.standHolds = last.stopsReach;
        std::array<SR::Entry, SR::LIST_MAX> rows;
        FP::Result const fight = FP::Entries(ff, fightMemory, rows.data(), rows.size() - 1);
        fightMemory = fight.memory;

        // The reader: the search every 1.6 s and when a place failed, the held place every 0.5 s
        FS::Facts f;
        f.nowMs = now;
        f.steers = f.enemyPlayer = f.mayHide = true;
        f.needed = healer && (now < needEndMs || now < urgentEndMs);
        f.healsFirst = healer && now < urgentEndMs;
        f.lowestPct = f.healsFirst ? 40.0f : f.needed ? 65.0f : 100.0f;
        f.walk = farWalk;
        f.role = ff.role;
        f.at = bot;
        f.speed = speed;
        f.casting = ff.casting;
        f.ownLeftMs = ff.casting ? ownEndMs - now : 0;
        f.budget = FS::BudgetOf(f.role, {true, true, keyed});
        f.watched = healer ? Watched::Patient : Watched::Target;
        f.anchorId = anchor.id;
        f.mainEnemy = caster.id;
        f.walksElse = fight.why == FP::Why::Path || fight.pathYields;
        f.backSteps = fightMemory.back.yards > 0.0f;
        std::vector<FC::Circle> shut;
        for (FP::Area const& area : areas)
            shut.push_back({{area.x, area.y}, area.radius + FP::DANGER_MARGIN_YARDS});
        for (std::size_t i = 0; i < fight.count; ++i)
            if (rows[i].rank == Steering::RankValue(Rank::FightBack))
                for (Actor const& actor : actors)
                    if (actor.id == ff.enemyId && FS::Yards(bot, actor.at) + SR::KEPT_YARDS < rows[i].range)
                        f.backSteps = true;
        // §1.4's shut ground: the enemy FightBack names
        for (Actor const& actor : actors)
            if (actor.id == ff.enemyId)
                if (auto const ground = FC::EnemyGround(ff, actor.at, actor.afterBot))
                    shut.push_back(*ground);
        std::vector<FC::Circle> beside = shut;
        bool const farWay = FS::OnFarWay(s, farWalk);
        for (Actor const& actor : actors)
            if (far && !actor.ally)
            {
                FP::Facts pace = ff;
                pace.enemySpeed = actor.speed;
                pace.enemyMoves = actor.speed > 0.0f;
                if (auto const ground = FC::EnemyGround(pace, actor.at, actor.afterBot))
                {
                    beside.push_back(*ground);
                    f.heldEnemy = f.heldEnemy || (farWay && FC::Shut(s.place.at, std::span(&*ground, 1)));
                }
            }
        auto const good = [&](Point at, float most)
        { return arena.Sees(at, anchor.at) && FS::Yards(at, anchor.at) <= most; };
        FC::Wish wish;
        wish.anchor = anchor.at;
        FS::Bound(range, wish);
        wish.hasHealer = healerCounts;
        wish.healer = actors[2].at;
        wish.healerMost = 36.5f;
        wish.healerCost = FS::HEALER_COST_YARDS;
        auto const healed = [&](Point at) { return !healerCounts || arena.Sees(at, actors[2].at); };
        wish.budget = f.budget;
        wish.walk = FS::WalkNow(farWalk, f.lowestPct, s.farRestMs != 0);
        wish.longest = farWalk;
        wish.sideCost = wide ? FS::SIDE_COST_YARDS : 0.0f;
        ArenaAsks const asks{arena, floor, caster.at, anchor.at, actors[2].at};
        bool const castNew = caster.castMs && sweptCast != caster.castEndMs;
        if (solve || castNew || (now - solvedMs >= 1600 && !(farWay && s.pulled)))
        {
            solve = false;
            solvedMs = now;
            sweptCast = caster.castMs ? caster.castEndMs : 0;
            if (floor.cells.empty() || FS::Yards(floor.centre, bot) >= FC::FLOOR_MOVED_YARDS)
                FloorOf(arena, bot, floor, FC::FloorYards(farWalk));
            FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, shut, walks, FC::SearchYards(farWalk));
            FC::Begin(sweep, floor, walks, caster.id, caster.at, 0.0f);
            asks.rays += FC::Advance(sweep, floor, walks, 1000, now, [&](std::uint16_t cell)
                                     { return arena.Sees(caster.at, FC::Flat(floor.cells[cell])); });
            std::array<FC::Sweep*, 1> const sweeps{&sweep};
            long const asked = asks.rays;
            exit = FC::Exit(floor, walks, sweeps, shut, asks);
            asks.rays = castless ? asked : asks.rays;
            FS::Left const left = FS::LastLeft(s, now);
            wish.hasLeft = left.atMs != 0;
            wish.left = left.at;
            if (far)
                FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, beside, walks, FC::SearchYards(farWalk));
            FC::Solve steps;
            if (!wide)
                best = FC::Best(floor, walks, &sweep, beside, wish, asks);
            while (wide && !FC::BestOver(floor, walks, &sweep, beside, wish, asks, steps, best))
                ;
            std::size_t const unseen = !wide                        ? 0
                                       : arena.Sees(bot, anchor.at) ? UnseenFrom(arena, bot, anchor.at, asks.rays)
                                                                    : FC::SIDES;
            here = FC::Judge(floor, good(bot, reach) ? &sweep : nullptr, {bot.x, bot.y, 0.0f}, healed(bot), wish, shut,
                             unseen);
            asks.rays += healerCounts;
            exitKnown = true;
            exitAt = bot;
        }
        else if (caster.castMs && exitKnown && s.stance != Stance::Behind && FS::Yards(bot, exitAt) >= FC::CELL_YARDS)
        {
            // As FightCover: the caster stands, so its sweep holds, and only the way is drawn anew
            FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, shut, walks);
            std::array<FC::Sweep*, 1> const sweeps{&sweep};
            exit = FC::Exit(floor, walks, sweeps, shut, asks);
            exitAt = bot;
        }
        f.searched = true;
        f.here = here;
        f.best = best;
        if (s.stance != Stance::Open)
            f.heldShut = noWay || FC::Shut(s.place.at, shut);
        noWay = noWay && s.stance == Stance::Behind;
        if (s.stance == Stance::Near && now - lookedMs >= 500)
        {
            lookedMs = now;
            f.heldAsked = true;
            bool const there = Near(bot, s.place.at, FS::NEAR_RADIUS);
            f.heldFails = !arena.Sees(there ? bot : s.place.at, anchor.at) ||
                          FS::OutOfRange(FS::Yards(s.place.at, anchor.at), range);
            asks.rays += !there + healerCounts;
            f.held =
                FC::Judge(floor, f.heldFails ? nullptr : &sweep, {s.place.at.x, s.place.at.y, 0.0f}, healed(s.place.at),
                          wish, shut, wide && !f.heldFails ? UnseenFrom(arena, s.place.at, anchor.at, asks.rays) : 0);
            f.held.cost += FC::WALK_WEIGHT * FS::Yards(bot, s.place.at);
            if (farWay && target.exitKnown && !f.heldFails)
            {
                f.exitAsked = true;
                f.exitBare = arena.Sees(FC::Flat(target.exit), caster.at);
            }
        }
        std::array<FS::Bar, 1> bars;
        if (caster.castMs)
        {
            FS::Cast& cast = bars[0].cast;
            cast.caster = caster.id;
            cast.spell = 1;
            cast.totalMs = caster.castMs;
            cast.leftMs = caster.castEndMs - now;
            bars[0].atBot = true;
        }
        asks.rays += FS::Read(watches, s, std::span(bars).first(caster.castMs ? 1 : 0), 0, now,
                              [&](std::uint64_t) { return arena.Sees(caster.at, bot); });
        f.cast = FS::CastNow(watches, s, now);
        if (s.stance == Stance::Behind)
        {
            f.castEnded = FS::HiddenOver(s);
            f.sawBot = arena.Sees(caster.at, bot);
            f.placeSeen = arena.Sees(caster.at, s.place.at);
            if ((f.placeSeen || f.heldShut) && solvedMs != now)
            {
                exitKnown = false;
                solve = true;
            }
        }
        f.exitKnown = exitKnown;
        f.exit = exit;
        FS::Result const r = FS::Step(f, s);

        // 5 between the sources: no place twice within the hold, whoever drove the bot from it
        std::erase_if(gone, [now](auto const& it) { return now - it.second >= FS::PLACE_HOLD_MS; });
        if (r.changed && s.stance == Stance::Near && r.ended != End::Hides && r.ended != End::Better &&
            (r.ended != End::Moved || !lively))
            gone.push_back({s.place.at, now});
        sum.farDone += farWay && r.state.stance == Stance::Near && !r.changed && !FS::OnFarWay(r.state, farWalk);
        sum.farUrgent += farWay && f.healsFirst && r.hasEntry && r.state.stance == Stance::Near;
        if (r.changed && r.state.stance == Stance::Near)
        {
            target = r.state.why == Why::Here ? here : best;
            sum.farWalks += FS::OnFarWay(r.state, farWalk);
            ++sum.nearTaken;
            for (auto const& it : gone)
                if (Near(it.first, r.state.place.at, 1.5f))
                {
                    ++sum.returns;
                    break;
                }
        }
        // The fight's walk and Near in turns: a step back into the entry after a walk that broke in on it
        bool const stops = s.pulled && f.walksElse;
        sum.breaks += stops;
        if (stops)
        {
            if (brokenMs != s.placedMs)
                breaks.clear();
            brokenMs = s.placedMs;
            breaks.push_back(now);
            std::erase_if(breaks, [now](std::uint32_t at) { return now - at >= FS::PLACE_HOLD_MS; });
            sum.turns += breaks.size() > 2;
        }
        if (r.changed && (r.ended == End::Failed || r.ended == End::Shut))
            solve = true;
        sum.kites += r.changed && r.ended == End::Kites;
        sum.failed += r.changed && r.ended == End::Failed;
        if (r.hasEntry)
            entryMs = now;
        bool const begins = r.stopsReach && !last.stopsReach;
        sum.hides += begins;
        sum.broken += r.ended == End::Broken;
        sum.landed += r.ended == End::Landed;

        // The layer
        std::size_t count = fight.count;
        for (std::size_t i = 0; i < count; ++i)
            rows[i].source = Steering::SourceValue(Steering::Source::Fight);
        if (r.changed)
        {
            way = r.state.place;
            noWay = false;
        }
        Point aim = r.state.place.at;
        if (r.hasEntry)
        {
            FC::Aimed aimed = FC::Aim(way, {bot.x, bot.y, 0.0f}, r.entry.range, asks);
            if (!aimed.straight && now - drawnMs >= FC::CHECK_MS)
            {
                // Something moved the bot: the way is drawn anew
                drawnMs = now;
                FC::Walks again;
                FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, shut, again, FC::SearchYards(farWalk));
                std::uint16_t const cell = FC::CellNear(floor, {aim.x, aim.y, 0.0f});
                std::size_t asked = 0;
                FC::Place drawn;
                noWay = cell == FC::NO_CELL || again.yards[cell] >= FC::NO_WAY ||
                        FC::Draw(floor, again, cell, shut, asks, asked, drawn) != FC::Drawn::Yes;
                if (!noWay)
                {
                    way = drawn;
                    aimed = FC::Aim(way, {bot.x, bot.y, 0.0f}, r.entry.range, asks);
                }
            }
            aim = aimed.straight ? aimed.at : bot;
            SR::Entry entry = r.entry;
            entry.x = aim.x;
            entry.y = aim.y;
            entry.range = aimed.range;
            entry.rank = r.state.stance == Stance::Behind ? STAND_HIDE : STAND_NEAR;
            entry.source = STAND_SOURCE;
            rows[count++] = entry;
        }
        SR::Input in;
        in.bot.x = bot.x;
        in.bot.y = bot.y;
        in.bot.speed = speed;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = rows.data();
        in.entryCount = count;
        in.defaultRank = Steering::RankValue(Rank::DefaultKeepOut);
        in.memory = layerMemory;
        in.nowMs = now;
        SR::Output const out = SR::Decide(in,
                                          [&](float angle, float yards)
                                          {
                                              Point const way{std::cos(angle), std::sin(angle)};
                                              SR::GroundAnswer answer;
                                              answer.status = SR::Ground::Floor;
                                              answer.reached = arena.Reached(bot, way, yards);
                                              Point const end = SR::Add(bot, SR::Scale(way, answer.reached));
                                              answer.endX = end.x;
                                              answer.endY = end.y;
                                              return answer;
                                          });
        layerMemory = out.memory;
        Point const before = bot;
        went = false;
        if (fight.why == FP::Why::Path && !r.stopsReach)
        {
            // The movement action's path: to the nearest cell in sight and in reach
            std::vector<float> yards;
            std::vector<int> way;
            arena.Flood({Arena::CellOf(bot)}, 60.0f, yards, way);
            int to = -1;
            for (int c = 0; c < SIDE * SIDE; ++c)
                if (yards[c] < FAR && good(Arena::At(c), reach) && (to < 0 || yards[c] < yards[to]))
                    to = c;
            while (to >= 0 && !arena.Straight(bot, Arena::At(to)))
                to = way[to];
            float const apart = to >= 0 ? FS::Yards(bot, Arena::At(to)) : 0.0f;
            if (apart > 0.01f)
                bot = SR::Add(bot, SR::Scale(SR::Sub(Arena::At(to), bot), std::min(1.4f, apart) / apart));
            went = true;
        }
        else if (out.decision.move == SR::Move::Go)
        {
            Point const way{std::cos(out.decision.angle), std::sin(out.decision.angle)};
            bot = SR::Add(bot, SR::Scale(way, std::min(out.decision.yards, speed * 0.2f)));
            went = true;
        }
        if (begins && r.hasEntry && !ff.casting && areas.empty())
        {
            // Fight's rows are a step old here: its reach row is there, and the hide goes before it
            ++sum.begins;
            float const was = FS::Yards(before, aim);
            sum.beginsAgainst += out.report.state != SR::State::Blocked &&
                                 was > rows[count - 1].range + SR::KEPT_YARDS && FS::Yards(bot, aim) > was - 0.3f;
        }
        if (r.stopsReach && r.hasEntry && !begins)
        {
            ++sum.behind;
            sum.restsSeen += !went && !ff.casting && areas.empty() && out.report.state != SR::State::Blocked &&
                             arena.Sees(caster.at, bot);
        }
        // The next own cast: standing, or the casts have waited long enough; none past a planned hide
        std::uint32_t const own = 1500;
        bool const between =
            out.decision.move == SR::Move::Go && out.memory.broken &&
            (out.memory.worstRank == STAND_NEAR || out.memory.worstRank == Steering::RankValue(Rank::FightBack));
        if (!went)
            casts = FP::CastWait{};
        else if (between && !casts.waits)
            casts = FP::CastWait{true, now};
        if (!ownEndMs && !r.stopsReach && arena.Sees(bot, anchor.at) && FS::Yards(bot, anchor.at) <= reach &&
            FS::Yards(bot, anchor.at) > range.least &&
            (!went || (casts.waits && now - casts.fromMs >= FP::STEP_FIRST_MS)) &&
            (!r.castsUntilMs || now + own <= r.castsUntilMs) && step % 3 == 0)
        {
            ownEndMs = now + own;
            sum.ownCasts += healer && lively;
            sum.rangedCasts += !healer && lively;
        }
        if (!healer && lively)
        {
            bool const near = r.state.stance == Stance::Near;
            ++sum.ranged;
            sum.rangedAt += near && Near(bot, r.state.place.at, 1.0f);
            sum.rangedSeen += arena.Sees(bot, actors[2].at);
            sum.rangedPlaces += near && r.changed;
            streamRays += asks.rays;
        }
        // With the target at rest for a look's time
        sum.tooNear += step > LIVELY + 5 && r.state.stance == Stance::Near &&
                       FS::Yards(r.state.place.at, anchor.at) <= range.least;
        sum.healing += healer && lively;
        sum.covered += healer && lively && here.exitYards <= f.budget;
        sum.atPlace += healer && lively && r.state.stance == Stance::Near && Near(bot, r.state.place.at, 1.0f);
        if (tracing)
            std::printf(
                "%3d bot %.1f %.1f %s why %d %s end %d place %.1f %.1f entry %d | fight %d rows %zu back %d enemy %llu "
                "| go %d own %d cast %u | best %.1f %.1f cost %.1f here %.1f\n",
                step, bot.x, bot.y,
                r.state.stance == Stance::Open   ? "open"
                : r.state.stance == Stance::Near ? "near"
                                                 : "BEHIND",
                static_cast<int>(r.state.why), r.changed ? "CHANGE" : "", static_cast<int>(r.ended), r.state.place.at.x,
                r.state.place.at.y, r.hasEntry ? 1 : 0, static_cast<int>(fight.why), fight.count, f.backSteps ? 1 : 0,
                static_cast<unsigned long long>(ff.enemyId), went ? 1 : 0, ownEndMs ? 1 : 0, caster.castMs,
                best.place.at.x, best.place.at.y, best.cost, here.cost);
        if (step >= LIVELY + settle)
        {
            (now - entryMs < 1000 ? walkedStill : walkedAlone) += FS::Yards(before, bot);
            changesStill += r.changed ? 1 : 0;
        }
        s = r.state;
        last = r;
    }
    sum.rangedRays += streamRays;
    sum.rangedMost = std::max(sum.rangedMost, streamRays);
    // One step back from a slower enemy may fall into the time
    sum.alone += walkedAlone > FP::BACK_STEP_YARDS;
    // A step of the layer's now and then is no loop: the walk to a place that is out for a while, and back
    if (walkedStill > 9.5f || changesStill > 3)
    {
        ++sum.turning;
        ++sum.restless[(healer ? 0 : 2) + (castsOn ? 1 : 0)];
        sum.seeds.push_back(seed);
    }
}

// Long walks in the joint streams: what holds for the short one holds for them, and a walk begun is mostly finished
JointSum JointFar(std::uint32_t streams, float walk, bool sparse, bool prints, bool wide = false)
{
    currentCase = "joint far";
    JointSum sum;
    for (std::uint32_t seed = 1; seed <= streams; ++seed)
        RunJoint(seed, sum, false, true, false, walk, sparse, wide);
    currentStep = -1;
    Check(LONG, sum.returns == 0, "far: a place another source drove the bot from is taken again within the hold");
    Check(LONG, sum.turns == 0, "far: the fight's path and Near take turns");
    Check(LONG, sum.turning == 0, "far: in a world that stands still the bot does not come to rest");
    Check(LONG, sum.alone == 0, "far: in a world that stands still the fight alone walks the bot to and fro");
    Check(LONG, sum.tooNear == 0, "far: a hunter keeps a place within its least range");
    Check(LONG, sum.farUrgent == 0, "far: a healer walks on while a member has to be healed first");
    Check(LONG, !FC::Far(walk) || sum.farWalks > 0, "far: no long walk is met");
    auto const share = [](long part, long of)
    { return 100.0 * static_cast<double>(part) / static_cast<double>(std::max(1L, of)); };
    if (prints)
        std::printf(
            "walk %2.0f%s: a healer with an exit in reach %.1f %% of its steps, at its place %.1f %%, %.1f own casts a "
            "minute; %ld long walks, %.0f %% ended at the place; %ld streams without rest; %ld places, %.0f %% "
            "failed\n",
            walk,
            wide     ? sparse ? ", few pillars, wide" : ", wide"
            : sparse ? ", few pillars"
                     : "",
            share(sum.covered, sum.healing), share(sum.atPlace, sum.healing), 3.0 * share(sum.ownCasts, sum.healing),
            sum.farWalks, share(sum.farDone, sum.farWalks), sum.turning, sum.nearTaken,
            share(sum.failed, sum.nearTaken));
    if (prints)
        for (std::size_t i = 0; i < std::min<std::size_t>(5, sum.seeds.size()); ++i)
            std::printf("  no rest: seed %u\n", sum.seeds[i]);
    return sum;
}

JointSum Joint(std::uint32_t streams, bool keyed = true)
{
    currentCase = "joint";
    JointSum sum;
    for (std::uint32_t seed = 1; seed <= streams; ++seed)
        RunJoint(seed, sum, false, keyed);
    currentStep = -1;
    Check(JOINT, sum.returns == 0, "a place another source drove the bot from is taken again within the hold");
    Check(JOINT, sum.turns == 0, "the fight's path and Near take turns");
    Check(JOINT, sum.turning == 0, "in a world that stands still the bot does not come to rest");
    Check(JOINT, sum.alone == 0, "in a world that stands still the fight alone walks the bot to and fro");
    Check(JOINT, sum.beginsAgainst == 0, "in the step a hide begins Fight's old rows win");
    Check(JOINT, sum.restsSeen * 500 <= sum.behind, "a bot behind cover comes to rest in the caster's sight");
    Check(JOINT, sum.tooNear == 0, "a hunter keeps a place within its least range");
    Check(JOINT, sum.begins > 0 && sum.kites > 0 && sum.failed > 0 && sum.nearTaken > 0, "the streams meet the cases");
    return sum;
}

// ---------------------------------------------------------------------------------------------- the wrong rules

struct WrongRule
{
    FS::Mutant which;
    int invariant;
    char const* rule;
};

constexpr WrongRule WRONG[] = {{FS::Mutant::StaysInDanger, 1, "a place in shut ground is kept"},
                               {FS::Mutant::HideBreaksCast, 2, "an own cast is stopped unasked"},
                               {FS::Mutant::StandsAlone, 3, "Near without an enemy player"},
                               {FS::Mutant::IgnoresOrder, 4, "an order ends nothing"},
                               {FS::Mutant::NoHold, 5, "no hold and no gain"},
                               {FS::Mutant::TakesFailed, 5, "a failed place is taken at once"},
                               {FS::Mutant::KeepsLastFailed, 5, "only the last failed place is out"},
                               {FS::Mutant::TakesTurns, FORCED, "the fight's path and Near take turns"},
                               {FS::Mutant::KitesReturn, 5, "a back step's place is taken at once"},
                               {FS::Mutant::AsksTwice, 6, "an answered cast is asked again"},
                               {FS::Mutant::KeepsOneCast, 6, "one cast is remembered"},
                               {FS::Mutant::HidesLate, 7, "a hide begins too late"},
                               {FS::Mutant::HidesAtOnce, 7, "a hide begins at once"},
                               {FS::Mutant::HidesFromPatient, 8, "a patient keeps nobody"},
                               {FS::Mutant::HidesFromAll, 9, "every cast is hidden from"},
                               {FS::Mutant::HidesForever, 10, "a hide has no end"},
                               {FS::Mutant::NearPulls, 11, "Near pulls always"},
                               {FS::Mutant::NearShy, 11, "every hurt patient keeps the bot from cover"},
                               {FS::Mutant::NearStopsReach, 12, "Near stops the reach"},
                               {FS::Mutant::FirstFoe, 15, "the first foe is the main one"},
                               {FS::Mutant::ForgetsLeast, FORCED, "a hunter's place knows no least range"},
                               {FS::Mutant::OneBudget, FORCED, "one key for healers and ranged bots"},
                               {FS::Mutant::NearestHealer, FORCED, "the own healer is always the nearest"},
                               {FS::Mutant::RestsInSight, JOINT, "a hide rests short of the edge"},
                               {FS::Mutant::HidesUnseen, FORCED, "a cast counts that the bot does not see"},
                               {FS::Mutant::HidesAtOthers, FORCED, "a cast at somebody else counts"},
                               {FS::Mutant::NoticesAtOnce, FORCED, "a cast is noticed at once"},
                               {FS::Mutant::RecastIsSame, FORCED, "a cast begun anew is the old one"},
                               {FS::Mutant::HidesMelee, FORCED, "the key makes a melee bot hide"},
                               {FS::Mutant::LeavesPatient, LONG, "a long walk regards no patient"},
                               {FS::Mutant::LeftStraight, LONG, "a way round a corner counts as a straight one"},
                               {FS::Mutant::WalksToBare, LONG, "a long walk to a place without its exit goes on"},
                               {FS::Mutant::WalksIntoEnemy, LONG, "a long walk ends beside an enemy"},
                               {FS::Mutant::WalksAgain, LONG, "a long walk follows one that failed"},
                               {FS::Mutant::WalksForever, LONG, "a long walk has no end in time"},
                               {FS::Mutant::HoldsFromStart, LONG, "the hold runs while the bot walks"},
                               {FS::Mutant::GainOverCover, LONG, "the only exit needs a gain"},
                               {FS::Mutant::ChasesOn, CHASE, "a circler is never let go"},
                               {FS::Mutant::LimitsUnasked, CHASE, "the healer's key lets a circler go"},
                               {FS::Mutant::LeavesOrdered, CHASE, "an ordered target is let go"},
                               {FS::Mutant::TrailsUnseen, CHASE, "a place counts that the healer did not see"},
                               {FS::Mutant::TrustsHealer, CHASE, "a place counts that the healer no longer sees"},
                               {FS::Mutant::WaitsForever, CHASE, "the wait for a circler has no end"},
                               {FS::Mutant::DetourCircles, CHASE, "a way that gets shorter is a circle"},
                               {FS::Mutant::ForgetsLetGo, CHASE, "a circler left counts again at once"},
                               {FS::Mutant::LimitsHeld, CHASE, "a bot in a fear lets go"},
                               {FS::Mutant::BlamesCover, WORDS, "a bot nobody shoots at finds no cover"},
                               {FS::Mutant::HidesTheWalk, WORDS, "a place too far for now is none"},
                               {FS::Mutant::OffForAll, OFF, "the healers' key makes ranged bots keep off"},
                               {FS::Mutant::OffNeedsCover, OFF, "a place in the open is none"},
                               {FS::Mutant::OffRunsOn, OFF, "a walk follows the one before at once"},
                               {FS::Mutant::OffRestsNear, OFF, "the bot is well beside an enemy"},
                               {FS::Mutant::OffFromTarget, OFF, "a ranged bot keeps off its target"},
                               {FS::Mutant::IdleForAll, OFF, "the idle dealers' key makes healers keep off"},
                               {FS::Mutant::IdleBesideFree, OFF, "a dealer with an enemy to hit is idle"},
                               {FS::Mutant::IdleUnhurt, OFF, "a cast makes an unhurt dealer idle"},
                               {FS::Mutant::IdleUnnoticed, OFF, "a cast counts before it is noticed"},
                               {FS::Mutant::IdleWalksLate, OFF, "a walk longer than the lock begins"},
                               {FS::Mutant::IdleFlickers, OFF, "a place is left as the lock ends"},
                               {FS::Mutant::IdleWalksOn, OFF, "a walk goes on after the lock"},
                               {FS::Mutant::IdleLeavesHealer, OFF, "an idle dealer leaves its healer"},
                               {FS::Mutant::OutForAll, OUT, "the healers' key makes ranged bots step out"},
                               {FS::Mutant::OutLeavesPatient, OUT, "a step out leaves a patient"},
                               {FS::Mutant::OutIntoCast, OUT, "a step out begins into a cast"},
                               {FS::Mutant::OutUnderBlade, OUT, "a step out begins beside a back step"},
                               {FS::Mutant::OutWhileBusy, OUT, "a step out breaks what the bot does"},
                               {FS::Mutant::OutInSight, OUT, "a step out begins though the control reaches"},
                               {FS::Mutant::OutFar, OUT, "a step out of any walk"},
                               {FS::Mutant::OutAgain, OUT, "a step out follows the one before at once"},
                               {FS::Mutant::OutStays, OUT, "a step out goes on after its control"},
                               {FS::Mutant::OutForgetsWish, OUT, "a step out goes on without a wish"},
                               {FS::Mutant::OutPastPatient, OUT, "a step out goes on beside a patient"},
                               {FS::Mutant::OutSoonNeeded, OUT, "a step out ends for a member hardly hurt"},
                               {FS::Mutant::OutStaysInCast, OUT, "a step out goes on in a cast"},
                               {FS::Mutant::OutStaysStruck, OUT, "a step out goes on beside a back step"},
                               {FS::Mutant::OutForever, OUT, "a step out has no end in time"},
                               {FS::Mutant::OutToBare, OUT, "a step out to a point that does not serve"},
                               {FS::Mutant::OutInDanger, OUT, "a step out into shut ground"},
                               {FS::Mutant::OutCarried, OUT, "a step out goes on after a knockback"},
                               {FS::Mutant::OutRunsOn, OUT, "the bot runs on in reach and sight"},
                               {FS::Mutant::OutForgetsHome, OUT, "the bot does not go back"},
                               {FS::Mutant::NamedAnywhere, HOLD, "it is well out of its place's sight"},
                               {FS::Mutant::NamedStaysAway, HOLD, "it does not go back from afar"},
                               {FS::Mutant::NamedRests, HOLD, "it stops behind a mate that walks on"},
                               {FS::Mutant::NamedKites, HOLD, "a back step ends a named place"},
                               {FS::Mutant::NamedTakesTurns, HOLD, "a named place and a walk take turns"},
                               {FS::Mutant::NamedBreaksCast, HOLD, "the way back breaks a cast"},
                               {FS::Mutant::NamedHidesOff, HOLD, "a hide leaves the named place"},
                               {FS::Mutant::NamedStepsOff, HOLD, "a step out leaves the named place"},
                               {FS::Mutant::NamedCircles, HOLD, "a circle leaves the named place"},
                               {FS::Mutant::NamedChases, HOLD, "the melee limit leaves the named place"},
                               {FS::Mutant::NamedSettles, HOLD, "it takes no stand on its way back"}};

void Streams(std::uint32_t streams, Counts& counts)
{
    currentCase = "streams";
    for (std::uint32_t seed = 1; seed <= streams; ++seed)
    {
        RunStream(seed, counts);
        Foes(seed);
    }
    currentStep = -1;
}

void Reader();
void LongWalks();
void OpenWords();
void Chases(bool prints);
void KeepsOff(bool prints);
void StepsOut();
void HoldsPlace(bool prints);

void Mutants()
{
    auto const keptPassed = passedBy;
    auto const keptFailed = failedBy;
    std::vector<std::array<long, GROUPS>> found;
    quiet = true;
    for (WrongRule const& row : WRONG)
    {
        failedBy.fill(0);
        FS::mutant = row.which;
        Counts counts;
        Streams(MUTANT_STREAMS, counts);
        if (row.which == FS::Mutant::KitesReturn || row.which == FS::Mutant::ForgetsLeast || row.invariant == JOINT)
            Joint(JOINT_STREAMS / 2);
        if (row.invariant == FORCED)
        {
            Forced();
            Reader();
        }
        if (row.invariant == LONG)
            LongWalks();
        if (row.invariant == WORDS)
            OpenWords();
        if (row.invariant == CHASE)
            Chases(false);
        if (row.invariant == OFF)
            KeepsOff(false);
        if (row.invariant == OUT)
            StepsOut();
        if (row.invariant == HOLD)
            HoldsPlace(false);
        found.push_back(failedBy);
    }
    FS::mutant = FS::Mutant::None;
    quiet = false;
    passedBy = keptPassed;
    failedBy = keptFailed;
    currentCase = "mutants";
    for (std::size_t m = 0; m < found.size(); ++m)
    {
        bool const caught = found[m][WRONG[m].invariant] > 0;
        std::printf("mutant \"%s\": %s by invariant %d (%ld; failing:", WRONG[m].rule, caught ? "caught" : "NOT caught",
                    WRONG[m].invariant, found[m][WRONG[m].invariant]);
        for (int i = 0; i < GROUPS; ++i)
            if (found[m][i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught");
        if (WRONG[m].which == FS::Mutant::KitesReturn || WRONG[m].which == FS::Mutant::ForgetsLeast)
            Check(JOINT, found[m][JOINT] > 0, "a wrong rule does not show in the joint streams");
    }
}

void Timing()
{
    constexpr int CALLS = 2000000;
    auto const run = [](char const* what, FS::Facts f, FS::State const& kept)
    {
        std::size_t sink = 0;
        auto const start = std::chrono::steady_clock::now();
        for (int i = 0; i < CALLS; ++i)
        {
            f.at.x = static_cast<float>(i & 1) * 0.1f;
            FS::Result const r = FS::Step(f, kept);
            sink += r.hasEntry + r.changed;
        }
        double const ns =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / CALLS;
        std::printf("time per call, %s: %.0f ns%s\n", what, ns, sink ? "" : ".");
    };
    FS::Facts f = Healer();
    f.best = StandAt(Point{5.0f, 0.0f}, 5.0f, 2.0f, 1.8f);
    f.heldAsked = true;
    f.held = f.best;
    FS::Result const near = FS::Step(f, FS::State{});
    run("Near held", f, near.state);
    CastAt(f, 2500, 2000, 4.0f);
    run("Near, a hide planned", f, near.state);
    f.cast.leftMs = 900;
    run("Behind held", f, FS::Step(f, near.state).state);
}

// VP17: what counts of the enemies' bars, and from when on
void Bars()
{
    std::uint32_t now = 50000;
    auto const barOf = [](std::uint64_t caster, std::uint32_t total, std::uint32_t left)
    {
        FS::Bar bar;
        bar.cast.caster = caster;
        bar.cast.spell = 118;
        bar.cast.totalMs = total;
        bar.cast.leftMs = left;
        bar.atBot = true;
        return bar;
    };
    FS::Watches watches{};
    FS::State state;
    std::vector<FS::Bar> bars{barOf(9, 2500, 2400)};
    bool sees = false;
    std::size_t rays = 0;
    std::uint32_t notice = 0;
    auto const read = [&]
    {
        rays = FS::Read(watches, state, bars, notice, now, [&sees](std::uint64_t) { return sees; });
        return FS::CastNow(watches, state, now);
    };
    auto const on = [&](std::uint32_t ms)
    {
        now += ms;
        for (FS::Bar& bar : bars)
            bar.cast.leftMs -= std::min(ms, bar.cast.leftMs);
    };
    Expect(!read().caster && rays == 1, "a caster out of sight casts unseen");
    on(200);
    sees = true;
    FS::Cast cast = read();
    Expect(cast.caster == 9 && cast.dueMs == now + FS::NOTICE_MIN_MS && cast.leftMs == 2200,
           "in sight it is seen, and noticed no sooner than a person does");
    std::uint32_t const due = cast.dueMs;
    sees = false;
    on(200);
    bars[0].atBot = false;
    cast = read();
    Expect(cast.caster == 9 && cast.dueMs == due && !rays, "once seen it counts to its end, and costs no more rays");
    state.casts[0] = FS::Looked{cast, now, true, false};
    Expect(!read().caster, "a decided one is not handed in again");
    // Stopped and begun anew within a second: another cast, to be seen and noticed again
    on(200);
    bars.clear();
    read();
    now += 200;
    sees = true;
    bars = {barOf(9, 2500, 2500)};
    cast = read();
    Expect(cast.caster == 9 && cast.dueMs == now + FS::NOTICE_MIN_MS, "a bar begun anew is another cast");

    // The bot's own delay; a caster that has somebody else selected; three new bars: two rays, the first to end first
    watches = {};
    state = {};
    notice = 700;
    Expect(read().dueMs == now + 700, "a slower bot notices later");
    watches = {};
    bars[0].atBot = false;
    Expect(!read().caster && !rays, "a cast at somebody else is not the bot's");
    on(200);
    bars[0].atBot = true;
    Expect(read().caster == 9, "... until its caster has the bot selected");
    watches = {};
    bars = {barOf(9, 2500, 2000), barOf(8, 2000, 900), barOf(7, 2000, 1200)};
    Expect(read().caster == 8 && rays == FS::BAR_LOOKS && !watches[0].seenMs, "the bars that end first are looked at");
    on(200);
    read();
    Expect(rays == 1 && watches[0].seenMs, "... the others in the next step");
    watches = {};
    bars = {barOf(9, 1000, 900)};
    Expect(!read().caster && !rays, "a short cast costs no ray");
    bars[0].cast.control = true;
    Expect(read().caster == 9, "... but for one that takes control");

    // Behind cover: its own cast, and whether that is over
    state = {};
    watches = {};
    notice = 0;
    bars = {barOf(9, 2500, 1500), barOf(8, 2000, 300)};
    read();
    state.stance = Stance::Behind;
    state.cast = bars[0].cast;
    state.casts[0] = FS::Looked{bars[0].cast, now, true, false};
    on(200);
    Expect(read().caster == 9 && !FS::HiddenOver(state), "behind cover the cast hidden from stays the bot's");
    bars[0] = barOf(9, 2500, 2500);
    now += 1200;
    bars.pop_back();
    cast = read();
    Expect(FS::HiddenOver(state) && cast.caster == 9 && cast.dueMs > now,
           "it is over when a new one of its caster runs");
    bars.clear();
    Expect(!read().caster && FS::HiddenOver(state), "... or none");
}

// VP18: what a fight's stances came to
void Sums()
{
    FS::Tally tally;
    FS::Facts f = Healer();
    FS::Result r = Hiding(f);
    FS::Count(tally, FS::State{}, f, r, true, 200);
    Expect(tally.hides == 1 && tally.ms[0] == 200 && !tally.awayMs, "a hide begins");
    FS::State was = r.state;
    r = Go(f, r);
    FS::Count(tally, was, f, r, false, 200);
    Expect(tally.ms[2] == 200 && !tally.awayMs, "nobody needs the bot: its patient out of sight costs nothing");
    was = r.state;
    f.needed = true;
    r = Go(f, r);
    FS::Count(tally, was, f, r, false, 200);
    was = r.state;
    r = Go(f, r);
    FS::Count(tally, was, f, r, false, 200);
    Expect(r.state.stance != Stance::Behind && tally.awayMs == 400, "the way back counts while the patient is unseen");
    was = r.state;
    r = Go(f, r);
    FS::Count(tally, was, f, r, true, 200);
    was = r.state;
    r = Go(f, r);
    FS::Count(tally, was, f, r, false, 200);
    Expect(tally.awayMs == 400, "seen again, a later loss is not the hide's");
    f.nowMs += 5000;
    CastAt(f, 2500, 900, 4.0f);
    r = FS::Step(f, FS::State{});
    FS::Count(tally, FS::State{}, f, r, true, 200);
    Expect(r.stays == Stay::Needed && tally.stays[static_cast<std::size_t>(Stay::Needed)] == 1 && tally.hides == 1,
           "a refusal counts by its reason");
}

// Walks longer than STAND_WALK_YARDS: when one begins, what ends it on the way, and that nothing of it runs without
// the key
void LongWalks()
{
    currentCase = "long walks";
    auto const expect = [](bool pass, char const* what) { Check(LONG, pass, what); };
    using FP::Role;
    FS::Keys keys;
    keys.far14 = keys.far20 = true;
    expect(FS::WalkOf(Role::Healer, keys) == FC::STAND_WALK_YARDS, "the far keys do nothing without a stand's");
    keys.nearHeal = true;
    expect(FS::WalkOf(Role::Healer, keys) == 20.0f && FS::WalkOf(Role::Ranged, keys) == FC::STAND_WALK_YARDS,
           "the larger wins, for the role that stands");
    keys.far28 = true;
    expect(FS::WalkOf(Role::Healer, keys) == 28.0f, "far28 is the largest");
    expect(FS::SideCostOf(Role::Healer, keys) == 0.0f, "the sides cost nothing without their key");
    keys.wide = true;
    expect(FS::SideCostOf(Role::Healer, keys) == FS::SIDE_COST_YARDS && FS::SideCostOf(Role::Ranged, keys) == 0.0f,
           "... with it for the role that stands");
    keys.far28 = keys.wide = false;
    keys.far20 = false;
    expect(FS::WalkOf(Role::Healer, keys) == 14.0f, "far14 alone is 14 yd");
    expect(FS::WalkNow(20.0f, 100.0f, false) == 20.0f && FS::WalkNow(20.0f, 65.0f, false) == 14.0f &&
               FS::WalkNow(14.0f, 79.0f, false) == 14.0f && FS::WalkNow(20.0f, 45.0f, false) == 8.0f &&
               FS::WalkNow(20.0f, 100.0f, true) == 8.0f && FS::WalkNow(28.0f, 79.0f, false) < 20.0f &&
               FS::WalkNow(28.0f, 80.0f, false) == 28.0f && FS::WalkNow(8.0f, 10.0f, false) == 8.0f,
           "the walk that allows falls with the lowest member's health");

    FS::State const fresh;
    Point const cover{18.0f, 0.0f};
    auto const farHealer = [&]
    {
        FS::Facts f = Healer();
        f.walk = 20.0f;
        f.best = StandAt(cover, 18.0f, 2.0f, 6.3f);
        return f;
    };
    // Begun and carried on, one step of 1.4 yd after the other
    auto const walkOn = [](FS::Facts& f, FS::Result& r, int steps)
    {
        for (int i = 0; i < steps && r.hasEntry; ++i)
        {
            f.at.x += 1.4f;
            r = Go(f, r);
        }
    };

    FS::Facts f = farHealer();
    f.lowestPct = 70.0f;
    f.needed = true;
    FS::Result r = FS::Step(f, fresh);
    expect(!r.hasEntry && r.state.why == Why::Rest, "a member at 70 % keeps the healer from a walk of 18 yd ...");
    FS::Facts near = f;
    near.best = StandAt(Point{5.0f, 0.0f}, 5.0f, 2.0f, 1.8f);
    expect(FS::Step(near, fresh).hasEntry, "... not from one of 5");
    f = farHealer();
    r = FS::Step(f, fresh);
    expect(NearAt(r, Why::Better, cover) && r.hasEntry, "with everybody well it goes");
    walkOn(f, r, 4);
    f.lowestPct = 70.0f;
    f.needed = true;
    r = Go(f, r);
    expect(r.hasEntry, "with 12 yd left a member at 70 % no longer stops it");
    f.lowestPct = 55.0f;
    r = Go(f, r);
    expect(!r.hasEntry && r.state.stance == Stance::Near && !r.changed, "one at 55 % does, and the place stays");
    f.lowestPct = 90.0f;
    f.needed = false;
    r = Go(f, r, 2000);
    expect(r.hasEntry && !r.changed, "healed, it walks on");
    walkOn(f, r, 8);
    expect(r.state.stance == Stance::Near && !FS::OnFarWay(r.state, 20.0f), "at its end the way is over");
    // The hold counts from here on
    f.heldAsked = true;
    f.held = StandAt(cover, 0.0f, 8.0f, 3.0f);
    f.best = StandAt(Point{f.at.x, 5.0f}, 5.0f, 1.0f, 0.0f);
    r = Go(f, r);
    expect(!r.changed, "a better place waits for the hold, which begins at the way's end");
    r = Go(f, r, FS::PLACE_HOLD_MS);
    expect(r.changed && r.ended == End::Better, "... and is taken after it");

    // Round a corner the way counts, not the yards straight to its end: 9 there, 9 back
    f = farHealer();
    Point const behind{0.0f, 2.0f};
    f.best = StandAt(behind, 18.0f, 2.0f, 6.3f);
    f.best.place.corners = {Point{9.0f, 1.0f}, behind};
    f.best.place.cornerCount = 2;
    r = FS::Step(f, fresh);
    expect(r.hasEntry, "with everybody well it goes round the corner");
    f.at = {1.0f, 0.1f};
    f.lowestPct = 60.0f;
    f.needed = true;
    r = Go(f, r);
    expect(!r.hasEntry && !r.changed, "a place 2 yd beyond a wall is still 17 yd away for a member at 60 %");
    f.at = {5.0f, 1.5f};
    expect(Go(f, r).hasEntry, "... and round the corner it is 5");

    // The exit is seen: once is a passing enemy, twice the end, and no other long walk for a while
    f = farHealer();
    r = FS::Step(f, fresh);
    walkOn(f, r, 2);
    f.exitAsked = f.exitBare = true;
    r = Go(f, r);
    expect(r.hasEntry && !r.changed, "an exit in sight for a moment ends nothing");
    f.exitAsked = false;
    r = Go(f, r);
    f.exitAsked = true;
    f.best = StandAt(Point{0.0f, 17.0f}, 17.5f, 2.0f, 6.1f);
    r = Go(f, r);
    expect(r.ended == End::Failed && !r.hasEntry, "in two looks it ends the walk, and no other long one follows");
    f.exitAsked = f.exitBare = false;
    r = Go(f, r, 5000);
    expect(!r.hasEntry, "... for some seconds");
    near = f;
    near.best = StandAt(Point{f.at.x + 5.0f, 0.0f}, 5.0f, 2.0f, 1.8f);
    expect(FS::Step(near, r.state).hasEntry, "... but a short one may");
    expect(Go(f, r, 4000).hasEntry, "... and later a long one again");

    f = farHealer();
    r = FS::Step(f, fresh);
    walkOn(f, r, 2);
    f.heldEnemy = true;
    r = Go(f, r);
    expect(r.ended == End::Shut && !r.hasEntry, "an enemy at the place ends the walk");
    f = farHealer();
    r = FS::Step(f, fresh);
    f.canMove = false;
    for (int i = 0; i < 60 && r.ended == End::None; ++i)
        r = Go(f, r);
    expect(r.ended == End::Failed, "a walk that does not get there ends");

    // Without any exit a place with one needs no gain
    f = farHealer();
    f.walk = 28.0f;
    f.best = StandAt(Point{27.0f, 0.0f}, 27.0f, 2.0f, 9.5f);
    expect(FS::Step(f, fresh).hasEntry, "27 yd are worth it for the only exit");
    f.here.exitYards = 13.0f;
    expect(!FS::Step(f, fresh).hasEntry, "... but not where there is one");
    f.here.exitYards = FC::EXIT_FAR_YARDS;
    f.best.exitYards = 9.0f;
    expect(!FS::Step(f, fresh).hasEntry, "... nor for a poor one");

    // A ranged bot has no patient; without the key none of the facts counts
    f = farHealer();
    f.role = Role::Ranged;
    f.watched = Watched::Target;
    expect(FS::Step(f, fresh).hasEntry, "a ranged bot walks far");
    f = Healer();
    f.best = StandAt(Point{7.5f, 0.0f}, 7.5f, 2.0f, 2.7f);
    r = FS::Step(f, fresh);
    f.lowestPct = 51.0f;
    f.heldEnemy = f.exitAsked = f.exitBare = true;
    for (int i = 0; i < 4; ++i)
        r = Go(f, r);
    expect(r.hasEntry && !r.state.farRestMs, "without the key nothing of a long walk runs");
}

// Why a bot stays open: nobody to hide from, a place too far for now, or none
void OpenWords()
{
    currentCase = "open words";
    auto const why = [](FS::Facts const& f) { return FS::Step(f, FS::State{}).state.why; };
    FS::Facts f = Healer();
    Check(WORDS, why(f) == Why::NoCover, "nothing near is better");
    f.mainEnemy = 0;
    Check(WORDS, why(f) == Why::NoShooter, "no caster or shooter to leave");
    f.searched = false;
    Check(WORDS, why(f) == Why::NoShooter, "... whether a search runs or not");
    f = Healer();
    f.walk = 28.0f;
    f.lowestPct = 60.0f;
    f.best.farther = 8.0f;
    Check(WORDS, why(f) == Why::Rest, "a place beyond the walk that allows now");
    f.best.farther = 9.5f;
    Check(WORDS, why(f) == Why::NoCover, "... but only one that would be worth it");
    Check(WORDS,
          !std::strcmp(FS::WordOf(Why::NoShooter), "noshooter") && !std::strcmp(FS::WordOf(Why::NoCover), "nocover") &&
              !std::strcmp(FS::WordOf(Why::Rest), "rest"),
          "the words fit their values");
}

// What the bot's chase asks (FightStandRules::Track), on the arena
struct ChaseAsks
{
    Arena const& arena;
    Point bot;
    Point healer;
    mutable long ways = 0;

    bool Serves(FC::Cell at) const
    {
        return FS::Yards(FC::Flat(at), healer) <= 40.0f && arena.Sees(FC::Flat(at), healer);
    }
    bool Straight(FC::Cell from, FC::Cell to) const { return arena.Straight(FC::Flat(from), FC::Flat(to)); }
    FC::Place Way(FC::Cell to) const
    {
        ++ways;
        FC::Floor floor;
        FloorOf(arena, bot, floor);
        FC::Place place;
        std::size_t ground = 0;
        for (std::size_t tries = 0; tries < FC::TRIES_MAX; ++tries)
        {
            FC::Walks walks;
            FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, {}, walks);
            std::uint16_t const cell = FC::CellNear(floor, to);
            if (cell == FC::NO_CELL || walks.yards[cell] >= FC::NO_WAY)
                return {};
            FC::Drawn const drawn = FC::Draw(floor, walks, cell, {}, *this, ground, place);
            if (drawn == FC::Drawn::Closed)
                continue;
            FC::EndAt(place, to, {}, *this);
            return drawn == FC::Drawn::Yes ? place : FC::Place{};
        }
        return {};
    }
};

struct ChaseSum
{
    std::uint32_t blindMs = 0;  // the longest time in a row out of the healer's sight
    std::uint32_t blindAllMs = 0;
    std::uint32_t begins = 0;
    std::uint32_t heldMs = 0;
    std::uint32_t staleMs = 0;  // the longest time in a row at a place the healer does not see
    std::uint32_t unseenTaken = 0;
    std::uint32_t reachMs = 0;  // the fight's reach had the bot
    std::uint32_t idleMs = 0;   // the longest time in a row at the place, with nobody to hit
    std::uint32_t idleAllMs = 0;
    std::uint32_t caughtMs = 0;
    std::uint32_t wrongAsks = 0;
    long rays = 0;
    long steps = 0;
};

struct ChaseSet
{
    float pillar = 4.0f;
    bool healer = true;
    bool ordered = false;
    bool player = true;
    bool circles = true;       // else the enemy runs straight on
    bool healerMoves = false;  // it goes to the other side after a while
    std::uint32_t healerDies = 0;
    std::uint32_t stops = 0;  // from then on the enemy stands still
    float enemySpeed = 7.0f;
};

// One minute of a melee bot after an enemy that keeps the pillar between them
ChaseSum RunChase(ChaseSet const& set, std::uint32_t seed)
{
    constexpr std::uint32_t STEP = 200;
    currentSeed = seed;
    Generator draw(seed);
    Arena arena;
    arena.pillars.push_back({{0.0f, 0.0f}, set.pillar});
    arena.Ready();
    float const ring = set.pillar + 1.2f;
    auto const onRing = [ring](float angle) { return Point{ring * std::cos(angle), ring * std::sin(angle)}; };
    // The way round the pillar to an angle, or straight where the ground leaves that. `side`: the way round it began
    // with; at the far side both are as long, and a bot that chose anew in each step would not get away
    auto const walk = [&](Point from, Point to, float yards, float* side = nullptr)
    {
        if (arena.Straight(from, to))
        {
            float const apart = FS::Yards(from, to);
            return apart <= yards ? to : SR::Add(from, SR::Scale(SR::Sub(to, from), yards / apart));
        }
        float const angle = std::atan2(from.y, from.x);
        float turn = std::remainder(std::atan2(to.y, to.x) - angle, 6.2831853f);
        if (side && (*side == 0.0f || std::fabs(turn) < 2.2f))
            *side = std::copysign(1.0f, turn);
        else if (side && *side * turn < 0.0f)
            turn += *side * 6.2831853f;
        return onRing(angle + std::copysign(std::min(std::fabs(turn), yards / ring), turn));
    };
    Point healer{-draw.In(set.pillar + 7.0f, set.pillar + 14.0f), draw.In(-6.0f, 6.0f)};
    float const start = draw.In(-3.1f, 3.1f);
    Point bot = onRing(start);
    Point enemy = onRing(start + 2.4f);
    ChaseSum sum;
    FS::Chase chase;
    FS::Result r;
    FC::Place way;
    std::uint32_t blind = 0, stale = 0, idle = 0;
    float side = 0.0f;
    for (std::uint32_t now = 1000; now < 61000; now += STEP)
    {
        currentStep = static_cast<int>(now / STEP);
        if (set.healerMoves && now == 21000 + seed % 12 * 1000)
            healer = {-healer.x, healer.y};
        // It runs from the bot, round the pillar's shorter side away from it
        if (set.stops && now >= set.stops)
            ;
        else if (!set.circles)
            enemy = walk(enemy, {20.0f, 20.0f}, set.enemySpeed * 0.2f);
        else
        {
            float const angle = std::atan2(enemy.y, enemy.x);
            float const apart = std::remainder(angle - std::atan2(bot.y, bot.x), 6.2831853f);
            float const more = std::min(3.1415926f - std::fabs(apart), set.enemySpeed * 0.2f / ring);
            enemy = onRing(angle + std::copysign(std::max(0.0f, more), apart));
        }

        FS::Facts f;
        f.nowMs = now;
        f.steers = f.enemyPlayer = true;
        f.role = FP::Role::Melee;
        f.speed = 7.0f;
        f.at = bot;
        f.watched = Watched::Healer;
        f.anchorId = set.healer && (!set.healerDies || now < set.healerDies) ? 7 : 0;
        ChaseAsks const asks{arena, bot, healer};
        FS::Chased const target{9, set.player, set.ordered, arena.Sees(bot, enemy), FS::Yards(bot, enemy), enemy};
        sum.rays += static_cast<long>(FS::Track(chase, r.state, target, f.anchorId, {bot.x, bot.y, 0.0f}, f, asks));
        ++sum.steps;
        sum.wrongAsks += asks.ways > 0 && !f.circled;
        bool const held = FS::Circling(r.state);
        r = FS::Step(f, r.state);
        bool const holds = FS::Circling(r.state);
        if (holds && !held)
        {
            ++sum.begins;
            way = r.state.place;
            sum.unseenTaken += !asks.Serves({way.at.x, way.at.y, 0.0f});
        }
        sum.wrongAsks +=
            holds != r.stopsReach || (holds && !FS::LetGo(r.state, chase, 9, now)) || FS::LetGo(r.state, chase, 8, now);
        bool const rests = holds && FS::Yards(bot, r.state.place.at) <= FS::NEAR_RADIUS && FS::Yards(bot, enemy) > 5.0f;
        idle = rests ? idle + STEP : 0;
        sum.idleMs = std::max(sum.idleMs, idle);
        sum.idleAllMs += rests ? STEP : 0;
        if (holds)
        {
            sum.heldMs += STEP;
            side = 0.0f;
            if (FS::Yards(bot, r.state.place.at) > FS::NEAR_RADIUS)
            {
                FC::Aimed aimed = FC::Aim(way, {bot.x, bot.y, 0.0f}, FS::NEAR_RADIUS, asks);
                // Off its way it is drawn anew, as Steering's KeepStand does
                if (!aimed.straight)
                    if (FC::Place const again = asks.Way({r.state.place.at.x, r.state.place.at.y, 0.0f}); again.found)
                    {
                        way = again;
                        aimed = FC::Aim(way, {bot.x, bot.y, 0.0f}, FS::NEAR_RADIUS, asks);
                    }
                Point const to = aimed.straight ? aimed.at : bot;
                float const apart = FS::Yards(bot, to);
                bot = apart <= 1.4f ? to : SR::Add(bot, SR::Scale(SR::Sub(to, bot), 1.4f / apart));
            }
        }
        else
        {
            sum.reachMs += STEP;
            if (FS::Yards(bot, enemy) > 3.0f)
                bot = walk(bot, enemy, 1.4f, &side);
        }
        sum.caughtMs += FS::Yards(bot, enemy) <= 5.0f ? STEP : 0;
        bool const seen = arena.Sees(bot, healer);
        blind = seen ? 0 : blind + STEP;
        stale = holds && !arena.Sees(r.state.place.at, healer) ? stale + STEP : 0;
        sum.blindMs = std::max(sum.blindMs, blind);
        sum.blindAllMs += seen ? 0 : STEP;
        sum.staleMs = std::max(sum.staleMs, stale);
    }
    currentStep = -1;
    return sum;
}

// VP19: a melee bot after an enemy player that keeps a pillar between them
void Chases(bool prints)
{
    auto const expect = [](bool pass, char const* what) { Check(CHASE, pass, what); };
    constexpr std::uint32_t RUNS = 100;
    using FP::Role;
    currentCase = "chase keys";
    FS::Keys key;
    key.noChase = true;
    expect(FS::LimitsHere(Role::Melee, key) && FS::LimitsHere(Role::Tank, key), "with the key a melee bot lets go");
    expect(!FS::LimitsHere(Role::Healer, key) && !FS::LimitsHere(Role::Ranged, key), "... and nobody else");
    key = {true, true, true, true, true, true, false};
    expect(!FS::LimitsHere(Role::Melee, key), "the other keys leave it as it was");
    expect(FS::Runs(false, true, 0.0f, true) && !FS::Runs(false, false, 0.0f, true), "it asks in a player's fight");

    // The way ends on the place itself, not on the cell beside it; where the ground is closed it stays on the cell
    currentCase = "chase way";
    {
        Arena arena;
        arena.pillars.push_back({{0.0f, 0.0f}, 3.0f});
        arena.Ready();
        ChaseAsks const asks{arena, {-6.0f, 0.3f}, {}};
        FC::Place const place = asks.Way({4.4f, 1.4f, 0.0f});
        float walked = 0.0f;
        Point from = place.from;
        for (std::size_t i = 0; i < place.cornerCount; from = place.corners[i++])
            walked += FS::Yards(from, place.corners[i]);
        expect(place.found && Near(place.at, {4.4f, 1.4f}) && Near(place.corners[place.cornerCount - 1u], place.at) &&
                   std::fabs(walked - place.walk) < 0.05f,
               "a way ends on the very place");
        FC::Place const inside = asks.Way({3.2f, 0.0f, 0.0f});
        expect(!inside.found || arena.Stands(inside.at), "... but not within the pillar");
    }

    std::uint32_t leastCaught = 0;  // of the last set's runs
    auto const all = [&](ChaseSet const& set, char const* what)
    {
        currentCase = what;
        ChaseSum most;
        leastCaught = 60000;
        for (std::uint32_t seed = 1; seed <= RUNS; ++seed)
        {
            ChaseSum const one = RunChase(set, seed);
            most.blindMs = std::max(most.blindMs, one.blindMs);
            most.blindAllMs += one.blindAllMs;
            most.staleMs = std::max(most.staleMs, one.staleMs);
            most.idleMs = std::max(most.idleMs, one.idleMs);
            most.idleAllMs += one.idleAllMs;
            leastCaught = std::min(leastCaught, one.caughtMs);
            most.begins += one.begins;
            most.heldMs += one.heldMs;
            most.unseenTaken += one.unseenTaken;
            most.reachMs += one.reachMs;
            most.caughtMs += one.caughtMs;
            most.wrongAsks += one.wrongAsks;
            most.rays += one.rays;
            most.steps += one.steps;
        }
        if (prints)
            std::printf(
                "chase, %s: %.0f %% of the time out of the healer's sight, at most %.1f s in a row; let go %.1f times "
                "a minute, %.0f %% of the time; idle %.0f %%, at most %.1f s in a row; beside it %.0f %%; "
                "%.2f rays a second\n",
                what, 100.0 * most.blindAllMs / static_cast<double>(most.heldMs + most.reachMs), most.blindMs / 1000.0,
                static_cast<double>(most.begins) / RUNS,
                100.0 * most.heldMs / static_cast<double>(most.heldMs + most.reachMs),
                100.0 * most.idleAllMs / static_cast<double>(most.heldMs + most.reachMs), most.idleMs / 1000.0,
                100.0 * most.caughtMs / static_cast<double>(most.heldMs + most.reachMs),
                5.0 * static_cast<double>(most.rays) / static_cast<double>(most.steps));
        expect(!most.wrongAsks, "a way is asked only of a circler; the reach, the let-go target and the stance agree");
        expect(!most.unseenTaken, "a place is taken that the healer does not see");
        expect(most.idleMs <= FS::CIRCLE_WAIT_MS + 200, "the wait for a circler has an end");
        return most;
    };
    ChaseSum const round = all({}, "round a pillar");
    expect(round.begins >= RUNS, "every circler is let go");
    expect(round.blindMs <= 4000, "the bot stays too long out of its healer's sight");
    all({.pillar = 2.0f}, "round a thin one");
    all({.pillar = 7.0f}, "round a thick one");
    ChaseSum const moves = all({.healerMoves = true}, "the healer changes sides");
    expect(moves.begins > RUNS, "it lets go anew where the healer is now");
    expect(moves.staleMs <= FC::CHECK_MS + 200, "a place is held that the healer no longer sees");
    expect(all({.healer = false}, "without a healer").begins == 0, "without a healer it follows");
    ChaseSum const ordered = all({.ordered = true}, "an ordered target");
    expect(ordered.begins == 0, "an ordered target is followed");
    expect(round.blindAllMs * 5 < ordered.blindAllMs * 4, "letting go does not keep the bot in its healer's sight");
    ChaseSum const far = all({.pillar = 12.0f, .stops = 1}, "a long way round to one that stands");
    expect(!far.begins && leastCaught > 45000, "a way that gets shorter is no circle: it goes to its target");
    expect(all({.pillar = 12.0f, .healer = false, .stops = 1}, "... without a healer").caughtMs == far.caughtMs,
           "... as fast as without the limit");
    ChaseSum const stays = all({.stops = 11000}, "a circler stops behind the pillar");
    expect(stays.begins && leastCaught > 35000, "one left behind the pillar is gone after");
    ChaseSum const dies = all({.healerDies = 5400}, "the healer dies");
    expect(dies.begins && dies.idleMs <= 2400, "without its healer nothing keeps it");

    // Along a wall away from its target, which grows farther off in a straight line until the wall ends
    currentCase = "chase detour";
    for (float const pace : {0.0f, 0.5f, 1.0f})
    {
        FS::Chase chase;
        ChaseAsks const asks{{}, {}, {5.0f, 0.0f}};
        bool circled = false;
        for (std::uint32_t ms = 0; ms < 8000; ms += 200)
        {
            float const run = static_cast<float>(ms) * 0.007f;
            FC::Cell const bot{run, 0.0f, 0.0f};
            Point const target{-run * pace, 6.0f};
            FS::Facts f;
            f.nowMs = 1000 + ms;
            FS::Track(chase, {}, {9, true, false, false, FS::Yards(FC::Flat(bot), target), target}, 7, bot, f, asks);
            circled = circled || f.circled;
        }
        expect(circled == (pace == 1.0f), "one that stands or is slow does not circle, one as fast does");
    }

    // It turns to another target: the circler is not taken again at once, but it is when the bot is on it again
    currentCase = "chase let go";
    {
        FS::Chase chase;
        FS::State state;
        ChaseAsks const asks{{}, {}, {5.0f, 0.0f}};
        FS::Facts f;
        chase.watch.target = 9;
        state.stance = Stance::Near;
        state.why = Why::Circler;
        f.nowMs = 1000;
        FS::Track(chase, state, {8, true, false, true, 5.0f, {5.0f, 0.0f}}, 7, {}, f, asks);
        state = FS::State{};
        for (f.nowMs = 1200; f.nowMs < 7000; f.nowMs += 200)
        {
            FS::Track(chase, state, {8, true, false, true, 5.0f, {5.0f, 0.0f}}, 7, {}, f, asks);
            expect(FS::LetGo(state, chase, 9, f.nowMs) && !FS::LetGo(state, chase, 8, f.nowMs),
                   "the circler it left stays out for the choice");
        }
        expect(!FS::LetGo(state, chase, 9, 7000), "... for a while");
        FS::Track(chase, state, {9, true, false, true, 5.0f, {5.0f, 0.0f}}, 7, {}, f, asks);
        expect(!FS::LetGo(state, chase, 9, 6800), "... or until the bot is after it again");
    }
    expect(all({.player = false}, "a creature").begins == 0, "a creature is followed");

    // A root, a fear or a knockback has the bot: no stance begins, and the first step after it one does
    currentCase = "chase held";
    for (bool const carried : {false, true})
    {
        FS::Facts f;
        f.nowMs = 1000;
        f.steers = f.enemyPlayer = f.circled = true;
        f.role = Role::Melee;
        f.speed = 7.0f;
        f.watched = Watched::Healer;
        f.anchorId = 7;
        f.healerSaw.found = true;
        f.healerSaw.at = {5.0f, 0.0f};
        f.healerSaw.walk = 5.0f;
        f.canMove = carried;
        f.carried = carried;
        FS::Result const held = FS::Step(f, {});
        expect(!FS::Circling(held.state) && !held.stopsReach, "a bot that is held or carried off lets nobody go");
        f.nowMs = 1200;
        f.canMove = true;
        f.carried = false;
        expect(FS::Circling(FS::Step(f, held.state).state), "... but once it is free again it does");
    }
    expect(all({.enemySpeed = 4.0f}, "a slower enemy").caughtMs > 0, "a slower enemy is caught");
    expect(all({.circles = false}, "an enemy that runs away").begins == 0, "one that runs in sight is no circler");
}

// ---------------------------------------------------------------------------------------------- keeping off

// An arena's floor without obstacles: everybody sees everybody
struct Field
{
    static constexpr float WIDE = 45.0f;
    static constexpr float DEEP = 35.0f;

    static Point Inside(Point at) { return {std::clamp(at.x, -WIDE, WIDE), std::clamp(at.y, -DEEP, DEEP)}; }
    static void FloorOf(Point centre, float yards, FC::Floor& floor)
    {
        std::vector<FC::Cell> cells;
        for (float y = std::max(-DEEP, std::ceil(centre.y - yards)); y <= std::min(DEEP, centre.y + yards); y += 1.0f)
            for (float x = std::max(-WIDE, std::ceil(centre.x - yards)); x <= std::min(WIDE, centre.x + yards);
                 x += 1.0f)
                if (FS::Yards({x, y}, centre) <= yards)
                    cells.push_back({x, y, 0.0f});
        FC::Build(floor, cells, centre, 0.0f, FC::CellsFor(yards));
    }
};

struct FieldAsks
{
    mutable long rays = 0;

    bool Hidden(std::uint16_t, std::size_t) const { return false; }
    bool SeesAnchor(std::uint16_t) const { return ++rays; }
    bool SeesHealer(std::uint16_t) const { return true; }
    std::size_t Unseen(std::uint16_t) const { return 0; }
    bool Straight(FC::Cell, FC::Cell) const { return true; }
};

struct OffSum  // [0]: the caster is after the patient, [1]: after the healer
{
    std::array<long, 2> steps{};
    std::array<long, 2> in30{};
    std::array<long, 2> in20{};
    std::array<long, 2> walks{};
    long places = 0;
    long rays = 0;
    long solves = 0;
    double us = 0.0;
    double most = 0.0;  // the largest share of one fight spent walking
};

Point Toward(Point from, Point to, float yards)
{
    float const apart = FS::Yards(from, to);
    return apart <= yards ? to : SR::Add(from, SR::Scale(SR::Sub(to, from), yards / apart));
}

// One fight of 160 s: the patient fights a melee enemy on the spot; a caster holds 28 yd to the patient and changes its
// place now and then, from the half on to the healer, whom it follows. `keeps` false: the healer stands, as without the
// tactic. `restless`: the caster goes anywhere round its target every 3 s
void PlayOff(std::uint32_t seed, bool keeps, float gain, OffSum& sum, bool restless = false)
{
    constexpr int STEPS = 800;
    constexpr float STEP_YARDS = 1.4f;
    constexpr float CASTS_FROM = 28.0f;
    currentSeed = seed;
    Generator gen(seed ^ 0x77777777u);
    auto const round = [&](Point middle, float yards)
    {
        float const angle = gen.In(0.0f, 6.2832f);
        return Field::Inside({middle.x + yards * std::cos(angle), middle.y + yards * std::sin(angle)});
    };
    Point const patient{gen.In(-15.0f, 15.0f), gen.In(-10.0f, 10.0f)};
    Point bot = round(patient, 19.0f);
    Point caster = round(patient, CASTS_FROM);
    Point goal = caster;
    float lowest = 100.0f;
    FS::Keys keys;
    keys.keepOff = true;
    FS::Range const range{38.0f, 0.0f};
    FS::State s;
    FC::Floor floor;
    FC::Walks walks;
    FC::Stand here, best;
    std::uint32_t now = 100000;
    std::uint32_t solvedMs = 0;
    std::uint32_t lookedMs = 0;
    long walked = 0;
    for (int step = 0; step < STEPS; ++step, now += 200)
    {
        currentStep = step;
        std::size_t const half = step >= STEPS / 2;
        if (step % 15 == 0)
            lowest = gen.In(45.0f, 100.0f);
        Point const target = half ? bot : patient;
        if (step % (restless ? 15 : 40) == 0)
        {
            Point const line = SR::Sub(caster, target);
            float const angle = std::atan2(line.y, line.x) + (restless ? 4.0f : 1.0f) * gen.In(-0.7f, 0.7f);
            float const yards = half ? std::min(CASTS_FROM, FS::Yards(caster, target)) : CASTS_FROM;
            goal = Field::Inside({target.x + yards * std::cos(angle), target.y + yards * std::sin(angle)});
        }
        if (FS::Yards(goal, target) > CASTS_FROM)
            goal = Toward(target, goal, CASTS_FROM);
        caster = Toward(caster, goal, STEP_YARDS);
        ++sum.steps[half];
        sum.in30[half] += FS::Yards(bot, caster) <= 30.0f;
        sum.in20[half] += FS::Yards(bot, caster) <= 20.0f;
        if (!keeps)
            continue;

        FS::Facts f;
        f.nowMs = now;
        f.steers = f.enemyPlayer = f.searched = true;
        f.at = bot;
        f.speed = 7.0f;
        f.gain = gain;
        f.budget = FS::BudgetOf(f.role, keys);
        f.walk = FS::WalkOf(f.role, keys);
        f.watched = Watched::Patient;
        f.anchorId = 50;
        f.lowestPct = lowest;
        f.needed = lowest < FS::PATIENT_LINE_PCT;
        f.healsFirst = lowest < FS::HEAL_FIRST_PCT;
        std::array<FS::Foe, 2> const foes{
            {{9, FS::Yards(bot, caster), FP::Style::Range, half != 0, caster},
             {8, FS::Yards(bot, patient), FP::Style::Melee, false, {patient.x + 1.0f, patient.y}}}};
        std::array<FC::Threat, 2> threats;
        std::size_t const count = FS::ThreatsOf(foes, f.anchorId, threats);
        f.keepsOff = count > 0;
        FC::Wish wish;
        FS::Bound(range, wish, FS::OFF_SPARE_YARDS);
        wish.anchor = patient;
        wish.budget = f.budget;
        wish.walk = FS::WalkNow(f.walk, lowest, s.farRestMs != 0);
        wish.longest = f.walk;
        wish.threats = std::span(threats).first(count);
        f.hereServes = FC::InReach(bot, wish);
        FS::Left const left = FS::LastLeft(s, now);
        wish.hasLeft = left.atMs != 0;
        wish.left = left.at;
        bool const farWay = FS::OnFarWay(s, f.walk);
        if (!solvedMs || (now - solvedMs >= FC::SWEEP_MS && !(farWay && s.pulled)))
        {
            solvedMs = now;
            FieldAsks const asks;
            if (floor.cells.empty() || FS::Yards(floor.centre, bot) >= FC::FLOOR_MOVED_YARDS)
                Field::FloorOf(bot, FC::FloorYards(f.walk), floor);
            auto const start = std::chrono::steady_clock::now();
            FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, {}, walks, FC::SearchYards(f.walk));
            best = FC::Best(floor, walks, nullptr, {}, wish, asks);
            here = FC::Judge(floor, nullptr, {bot.x, bot.y, 0.0f}, true, wish);
            sum.us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            sum.rays += asks.rays;
            ++sum.solves;
            Check(OFF, !best.place.found || FC::InReach(best.place.at, wish),
                  "a place lies out of the patient's reach");
        }
        FC::KeepOffAnew(here, wish.threats);
        FC::KeepOffAnew(best, wish.threats);
        f.here = here;
        f.best = best;
        if (s.stance == Stance::Near && now - lookedMs >= FC::CHECK_MS)
        {
            lookedMs = now;
            f.heldAsked = true;
            f.heldFails = FS::OutOfRange(FS::Yards(s.place.at, patient), range);
            f.held = FC::Judge(floor, nullptr, {s.place.at.x, s.place.at.y, 0.0f}, true, wish);
            f.held.cost += FC::WALK_WEIGHT * FS::Yards(bot, s.place.at);
        }
        FS::Result const r = FS::Step(f, s);
        s = r.state;
        sum.places += r.changed && s.stance == Stance::Near && s.why != Why::Here;
        Check(OFF, !r.hasEntry || lowest >= FS::HEAL_FIRST_PCT, "a walk while a heal goes first");
        if (r.hasEntry && FS::Yards(bot, s.place.at) > r.entry.range)
        {
            bot = Toward(bot, s.place.at, STEP_YARDS);
            ++sum.walks[half];
            ++walked;
        }
    }
    currentStep = -1;
    sum.most = std::max(sum.most, static_cast<double>(walked) / STEPS);
}

// A ranged damage dealer that keeps off only while it can do no damage (§1.21)
void KeepsOffIdle()
{
    currentCase = "keeping off while idle";
    using FP::Role;
    auto const expect = [](bool pass, char const* what) { Check(OFF, pass, what); };
    FS::Keys keys;
    keys.keepOffIdle = true;
    expect(FS::IdlesHere(Role::Ranged, keys) && !FS::IdlesHere(Role::Ranged, {}), "the key is the ranged dealers'");
    expect(!FS::IdlesHere(Role::Healer, keys) && !FS::IdlesHere(Role::Melee, keys), "... and nobody else's");
    expect(FS::BudgetOf(Role::Ranged, keys) == 0.0f && !FS::KeepsOffHere(Role::Ranged, keys),
           "the key alone asks for no place");
    keys.keepOffRanged = true;
    expect(!FS::IdlesHere(Role::Ranged, keys), "one that always keeps off needs no reason");

    // The reasons
    std::array<std::uint32_t, 2> const oneFree{4000, 0};
    std::array<std::uint32_t, 2> const noneFree{4000, 2500};
    expect(FS::BarredMs(oneFree) == 0, "an enemy it can hit is enough");
    expect(FS::BarredMs(noneFree) == 2500, "it waits for the first that is free");
    expect(FS::BarredMs({}) == 0, "without an enemy it perceives there is nothing to keep off");
    FS::Watches watches{};
    watches[0].bar.cast.caster = 9;
    watches[0].bar.cast.leftMs = 1800;
    watches[0].bar.cast.dueMs = 99900;
    watches[0].seenMs = 99600;
    expect(FS::DangerMs(watches, 30.0f, 100000) == 1800, "a cast at a bot that is low");
    expect(FS::DangerMs(watches, 60.0f, 100000) == 0, "... not at one that is not");
    expect(FS::DangerMs(watches, 30.0f, 99800) == 0, "... nor before it has noticed it");
    watches[0].seenMs = 0;
    expect(FS::DangerMs(watches, 30.0f, 100000) == 0, "... nor one it has not seen");

    // The walk
    auto const walk = [](FS::Idle const& idle) { return FS::IdleWalk(idle, 7.0f); };
    expect(std::fabs(walk({4000, 0, 0}) - 14.0f) < 0.01f && std::fabs(walk({2000, 6000, 0}) - 21.0f) < 0.01f,
           "there and back within the longer lock");
    expect(std::fabs(walk({0, 0, 1150}) - 7.0f) < 0.01f && walk({0, 0, 100}) == 0.0f, "there before the cast is over");
    expect(walk({}) == 0.0f, "no time, no walk");

    auto const facts = []
    {
        FS::Facts f = Healer();
        f.role = Role::Ranged;
        f.watched = Watched::Target;
        f.budget = FC::EXIT_FAR_YARDS;
        f.walk = FS::OFF_WALK_YARDS;
        f.mainEnemy = 0;
        f.keepsOff = f.hereServes = f.idle = true;
        f.idleWalk = FS::IdleWalk({4000, 0, 0}, f.speed);
        f.here.off = f.here.cost = 10.0f;
        f.best = StandAt(Point{10.0f, 0.0f}, 10.0f, FC::EXIT_FAR_YARDS, 3.5f);
        return f;
    };
    FS::State const fresh;
    FS::Facts f = facts();
    FS::Result r = FS::Step(f, fresh);
    expect(NearAt(r, Why::Apart, f.best.place.at) && r.hasEntry && !r.stopsReach, "locked for 4 s it walks 10 yd");
    f.idleWalk = FS::IdleWalk({2000, 0, 0}, f.speed);
    expect(!FS::Step(f, fresh).hasEntry, "locked for 2 s it does not");
    f = facts();
    f.best.healerSees = false;
    expect(!FS::Step(f, fresh).hasEntry, "not out of its healer's sight or reach");
    f = facts();
    f.here.off = f.here.cost = 0.0f;
    f.here.healerSees = false;
    expect(FS::Step(f, fresh).state.stance == Stance::Open, "nor does it settle there");

    // The end
    FS::State const taken = r.state;
    std::uint32_t lastMs = 0;
    FS::Idle const none;
    expect(!FS::Idles(none, fresh, {}, lastMs, 100000), "without a reason it is not idle");
    expect(FS::Idles({4000, 0, 0}, fresh, {}, lastMs, 100000) && lastMs == 100000, "with one at once");
    std::uint32_t kept = lastMs;
    expect(FS::Idles(none, taken, taken.place.at, kept, 100800), "at its place it stays a moment after the lock");
    expect(FS::Idles({3000, 0, 0}, taken, taken.place.at, kept, 100900) && kept == 100900, "... and for the next one");
    expect(!FS::Idles(none, taken, taken.place.at, kept, 101900) && !kept, "... but no longer");
    kept = lastMs;
    expect(!FS::Idles(none, taken, Point{4.0f, 0.0f}, kept, 100200) && !kept, "on the way there it turns at once");
    f = facts();
    f.idle = f.keepsOff = false;
    f.budget = 0.0f;
    r = Go(f, r);
    expect(!r.hasEntry && r.state.stance == Stance::Open, "then nothing holds it");
}

void KeepsOff(bool prints)
{
    currentCase = "keeping off";
    KeepsOffIdle();
    currentCase = "keeping off";
    using FP::Role;
    auto const expect = [](bool pass, char const* what) { Check(OFF, pass, what); };
    // The keys
    FS::Keys heal;
    heal.keepOff = true;
    FS::Keys ranged;
    ranged.keepOffRanged = true;
    expect(FS::KeepsOffHere(Role::Healer, heal) && !FS::KeepsOffHere(Role::Ranged, heal) &&
               FS::KeepsOffHere(Role::Ranged, ranged) && !FS::KeepsOffHere(Role::Healer, ranged),
           "each key is its role's");
    heal.keepOffRanged = true;
    expect(FS::BudgetOf(Role::Melee, heal) == 0.0f && FS::BudgetOf(Role::Tank, heal) == 0.0f,
           "a melee bot keeps off nobody");
    expect(FS::BudgetOf(Role::Healer, heal) > 0.0f && !FS::AsksCover(FS::BudgetOf(Role::Healer, heal)) &&
               FS::WalkOf(Role::Healer, heal) == 20.0f && FS::SideCostOf(Role::Healer, heal) == 0.0f,
           "alone it asks for no cover and walks 20 yd");
    heal.nearHeal = true;
    expect(FS::BudgetOf(Role::Healer, heal) == FS::NEAR_BUDGET_YARDS && FS::WalkOf(Role::Healer, heal) == 20.0f,
           "with the stand's key cover counts as ever");
    heal.far14 = true;
    expect(FS::WalkOf(Role::Healer, heal) == 14.0f, "a far key says how far");

    // Whom it keeps off
    std::array<FS::Foe, 4> const foes{{{1, 25.0f, FP::Style::Range, true, {25.0f, 0.0f}},
                                       {2, 25.0f, FP::Style::Close, false, {0.0f, 25.0f}},
                                       {3, 5.0f, FP::Style::Melee, true, {5.0f, 0.0f}},
                                       {4, 9.0f, FP::Style::Melee, false, {0.0f, 9.0f}}}};
    std::array<FC::Threat, 4> threats;
    expect(FS::ThreatsOf(foes, 50, threats) == 3 && !threats[0].melee && !threats[1].melee && threats[2].melee &&
               threats[2].at.y == 9.0f,
           "every enemy but the melee one that comes along");
    expect(FS::ThreatsOf(foes, 2, threats) == 2 && threats[1].melee, "not its own target");

    // A place in the open is one, for a real gain only
    FS::State const fresh;
    auto const facts = []
    {
        FS::Facts f = Healer();
        f.budget = FC::EXIT_FAR_YARDS;
        f.walk = FS::OFF_WALK_YARDS;
        f.mainEnemy = 0;
        f.keepsOff = f.hereServes = true;
        f.here.off = f.here.cost = 10.0f;
        f.best = StandAt(Point{10.0f, 0.0f}, 10.0f, FC::EXIT_FAR_YARDS, 3.5f);
        return f;
    };
    FS::Facts f = facts();
    FS::Result r = FS::Step(f, fresh);
    expect(NearAt(r, Why::Apart, f.best.place.at) && r.hasEntry && !std::strcmp(FS::WordOf(r.state.why), "off"),
           "it walks out of range, to a place in the open");
    f.here.off = f.here.cost = 6.0f;
    expect(OpenFor(FS::Step(f, fresh), Why::NoCover), "not for less than the gain; and it is not well there");
    f.here.off = f.here.cost = 0.0f;
    expect(NearAt(FS::Step(f, fresh), Why::Here, f.at), "out of range it is well where it stands");
    f.hereServes = false;
    expect(FS::Step(f, fresh).state.stance == Stance::Open, "... but not out of its patient's sight");
    f = facts();
    f.healsFirst = true;
    f.lowestPct = 45.0f;
    expect(OpenFor(FS::Step(f, fresh), Why::Rest), "a heal goes first");
    f = facts();
    f.keepsOff = false;
    expect(!FS::Step(f, fresh).hasEntry, "with nobody to keep off it walks nowhere");
    // With cover asked for too, one cost for both
    f = facts();
    f.budget = FS::NEAR_BUDGET_YARDS;
    f.mainEnemy = 9;
    f.here.exitYards = 2.0f;
    expect(NearAt(FS::Step(f, fresh), Why::Apart, f.best.place.at),
           "a covered place in range is left for a better one");
    f.best.off = 10.0f;
    f.best.exitYards = 1.0f;
    expect(NearAt(FS::Step(f, fresh), Why::Better, f.best.place.at), "one chosen for its cover says so");

    // After a walk of 10 yd (1.4 s) no other for 9.5 s
    f = facts();
    r = FS::Step(f, fresh);
    f.at = f.best.place.at;
    f.heldAsked = true;
    f.held = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 10.0f);
    f.held.off = 10.0f;
    f.best = StandAt(Point{20.0f, 0.0f}, 10.0f, FC::EXIT_FAR_YARDS, 3.5f);
    r = Go(f, r);
    r = Go(f, r, 8000);
    expect(!r.changed, "the next walk waits for its share of the time, longer than a place's hold");
    expect(Go(f, r, 1500).changed, "... and then goes");

    std::uint32_t const fights = quiet ? 12 : 100;
    OffSum still, now, restless;
    for (std::uint32_t seed = 1; seed <= fights; ++seed)
    {
        PlayOff(seed, false, FS::NEAR_GAIN_YARDS, still);
        PlayOff(seed, true, FS::NEAR_GAIN_YARDS, now);
        PlayOff(seed, true, FS::NEAR_GAIN_YARDS, restless, true);
    }
    auto const share = [](OffSum const& of, std::array<long, 2> const& what, std::size_t half)
    { return static_cast<double>(what[half]) / static_cast<double>(std::max(1L, of.steps[half])); };
    auto const show = [&](OffSum const& of, char const* what)
    {
        for (std::size_t half = 0; half < 2; ++half)
            std::printf("off, %s, the caster after the %s: within 30 yd %.1f s of 80, within 20 yd %.1f, walks %.1f\n",
                        what, half ? "healer" : "patient", 80.0 * share(of, of.in30, half),
                        80.0 * share(of, of.in20, half), 80.0 * share(of, of.walks, half));
        if (of.solves)
            std::printf("off, %s: %.1f places a fight, walks at most %.1f %% of one; %.1f rays and %.0f us a solve\n",
                        what, static_cast<double>(of.places) / static_cast<double>(fights), 100.0 * of.most,
                        static_cast<double>(of.rays) / static_cast<double>(of.solves),
                        of.us / static_cast<double>(of.solves));
    };
    if (prints)
    {
        show(still, "standing");
        show(now, "the tactic");
        show(restless, "a restless caster");
        for (float const gain : {5.0f, 8.0f})
        {
            OffSum other;
            for (std::uint32_t seed = 1; seed <= fights; ++seed)
                PlayOff(seed, true, gain, other);
            show(other, gain < 6.0f ? "gain 5" : "gain 8");
        }
#ifdef FIGHT_STAND_RULES_MUTANTS
        OffSum eager;
        FS::mutant = FS::Mutant::OffRunsOn;
        for (std::uint32_t seed = 1; seed <= fights; ++seed)
            PlayOff(seed, true, FS::NEAR_GAIN_YARDS, eager, true);
        FS::mutant = FS::Mutant::None;
        show(eager, "a restless caster, without the rest");
#endif
    }
    expect(share(now, now.in30, 0) < 0.7 * share(still, still.in30, 0), "it is no less in the caster's range");
    expect(now.in20[0] + now.in20[1] < (still.in20[0] + still.in20[1]) / 2, "nor in that of the short spells");
    expect(std::max(now.most, restless.most) <= 0.17, "a healer walks more than its share");
}

// A healer steps out of its place for a control (VP18b, §1.20): each begin and each end, then random facts
void StepsOut()
{
    currentCase = "steps-out";
    auto const expect = [](bool pass, char const* what) { Check(OUT, pass, what); };
    using FP::Role;
    FS::Keys keys;
    keys.stepOut = true;
    expect(FS::StepsOutHere(Role::Healer, keys) && !FS::StepsOutHere(Role::Healer, {}), "healers step out by the key");
    expect(!FS::StepsOutHere(Role::Ranged, keys) && !FS::StepsOutHere(Role::Melee, keys), "... and nobody else");
    std::array<FS::Mate, 3> const mates{{{1, 10.0f, 90.0f}, {2, 45.0f, 20.0f}, {3, 12.0f, 0.0f}}};
    expect(FS::ServedPct(mates, 38.0f, 95.0f) == 90.0f && FS::ServedPct(mates, 38.0f, 70.0f) == 70.0f,
           "those in reach that live, and itself");

    Point const home{};
    Point const point{5.0f, 0.0f};
    auto const facts = [&]
    {
        FS::Facts f = Healer();
        f.here = StandAt(home, 0.0f, 2.0f, 0.0f);
        f.held = f.here;
        f.mayStepOut = true;
        f.out.target = 7;
        f.out.spell = 33786;
        return f;
    };
    // At its place near cover, then the point is known
    auto const begin = [&](FS::Facts& f)
    {
        FS::Result const near = FS::Step(f, FS::State{});
        f.nowMs += 200;
        f.out.place = PlaceAt(point, 5.0f);
        return FS::Step(f, near.state);
    };
    auto const isOut = [](FS::Result const& r, Point at)
    {
        return r.state.stance == Stance::StepOut && r.hasEntry && r.stopsReach && !r.stopOwnCast &&
               Near(Point{r.entry.x, r.entry.y}, at) && r.entry.close;
    };
    // The next look has nothing new to say
    auto const quietly = [](FS::Facts& f) { f.out.place = {}; };

    FS::Facts f = facts();
    FS::Result r = begin(f);
    expect(isOut(r, point) && r.changed && r.ended == End::Steps && r.state.why == Why::OutOfReach,
           "it leaves its place for a point in reach");
    expect(FS::HoldsBot(r.state.stance), "no other walk has it");
    f = facts();
    f.out.inReach = true;
    expect(begin(f).state.why == Why::OutOfSight, "one in reach is only out of sight");
    f = facts();
    f.budget = 0.0f;
    expect(isOut(begin(f), point), "the key works without a place near cover");

    // What keeps it
    auto const stays = [&](auto const& change, char const* what)
    {
        FS::Facts g = facts();
        FS::Result const near = FS::Step(g, FS::State{});
        g.nowMs += 200;
        g.out.place = PlaceAt(point, 5.0f);
        change(g);
        expect(FS::Step(g, near.state).state.stance != Stance::StepOut, what);
    };
    stays([](FS::Facts& g) { g.mayStepOut = false; }, "not without the key");
    stays([](FS::Facts& g) { g.out.target = 0; }, "not without a wish");
    stays([](FS::Facts& g) { g.servedPct = 79.0f; }, "not with a member under the line");
    stays(
        [](FS::Facts& g)
        {
            CastAt(g, 2500, 2100, 4.0f);
            g.cast.dueMs = g.nowMs + 100;
        },
        "not with a cast to hide from coming, noticed or not");
    stays([](FS::Facts& g) { g.backSteps = true; }, "not beside a back step");
    stays([](FS::Facts& g) { g.casting = true; }, "not in an own cast");
    stays([](FS::Facts& g) { g.walksElse = true; }, "nor in another walk");
    stays([](FS::Facts& g) { g.canMove = false; }, "nor rooted");
    stays([](FS::Facts& g) { g.at = Point{-6.0f, 0.0f}; }, "nor on the way to its place");
    stays([](FS::Facts& g) { g.out.there = true; }, "not where the control goes out already");
    stays([](FS::Facts& g) { g.out.place.walk = 14.5f; }, "not for a long walk");
    stays([](FS::Facts& g) { g.out.place.found = false; }, "not without a point");
    f = facts();
    f.mayHide = false;
    CastAt(f, 2500, 2100, 4.0f);
    expect(isOut(begin(f), point), "a bot that does not hide does not wait for a cast");

    // The control goes out: it stands from where it can, through the cast, and goes back
    f = facts();
    r = begin(f);
    quietly(f);
    f.at = Point{6.0f, 0.0f};
    f.out.there = f.out.inReach = true;
    r = Go(f, r);
    expect(isOut(r, f.at) && !r.changed, "in reach and sight it stands");
    f.out.cast = f.casting = true;
    f.out.target = 0;
    r = Go(f, r, 5000);
    expect(isOut(r, f.at), "... while its control casts, whatever becomes of the wish");
    f.casting = false;
    r = Go(f, r);
    expect(NearAt(r, Why::Back, home) && r.changed && r.ended == End::Went && !r.stopsReach,
           "then it goes back to its place");
    f.out = {};
    f.out.target = 7;
    f.at = home;
    f.out.place = PlaceAt(point, 5.0f);
    FS::Result const back = r;
    r = Go(f, back, FS::OUT_REST_MS - 400);
    expect(r.state.stance != Stance::StepOut, "it rests after one");
    expect(Go(f, r, 600).state.stance == Stance::StepOut, "... for its time alone");
    // Back also while a bot that keeps off rests from walks (§1.19), and by a far key's long walk
    f = facts();
    f.keepsOff = f.hereServes = true;
    f.walk = FS::FARTHEST_YARDS;
    r = begin(f);
    quietly(f);
    r.state.offRestMs = r.state.farRestMs = f.nowMs + 60000;
    f.at = Point{12.0f, 0.0f};
    f.here = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 14.0f);
    f.here.off = 14.0f;
    f.out.cast = true;
    r = Go(f, r);
    expect(NearAt(r, Why::Back, home), "no rest from walks keeps it out");
    r = Go(f, r);
    expect(NearAt(r, Why::Back, home) && !r.changed, "... and the way back is no long walk");

    // What ends it. Every end but a back step's has the place again
    auto const ends = [&](End end, auto const& change, char const* what)
    {
        FS::Facts g = facts();
        FS::Result const out = begin(g);
        quietly(g);
        g.at = Point{2.5f, 0.0f};
        change(g);
        FS::Result const last = Go(g, out);
        expect(out.state.stance == Stance::StepOut && last.ended == end && last.state.outRestMs &&
                   (end == End::Kites ? last.state.stance == Stance::Open : last.state.why == Why::Back),
               what);
    };
    ends(End::Needed, [](FS::Facts& g) { g.servedPct = 54.0f; }, "a member under the line");
    ends(
        End::Hides,
        [](FS::Facts& g)
        {
            CastAt(g, 2500, 2300, 4.0f);
            g.cast.dueMs = g.nowMs + 1000;
        },
        "a cast to hide from");
    ends(End::Kites, [](FS::Facts& g) { g.backSteps = true; }, "a back step");
    ends(End::Moved, [](FS::Facts& g) { g.carried = true; }, "a knockback");
    ends(End::Gone, [](FS::Facts& g) { g.out.target = 0; }, "the wish is gone");
    ends(End::Gone, [](FS::Facts& g) { g.out.target = 8; }, "... or for another enemy");
    ends(End::Long, [](FS::Facts& g) { g.nowMs += FS::OUT_MAX_MS; }, "five seconds");
    ends(End::Shut, [](FS::Facts& g) { g.out.shut = true; }, "an area on the point");
    ends(End::Failed, [](FS::Facts& g) { g.out.fails = true; }, "the point does not serve and none else does");
    f = facts();
    r = begin(f);
    f.out.fails = true;
    f.out.place = PlaceAt(Point{5.0f, 2.0f}, 5.5f);
    r = Go(f, r);
    expect(isOut(r, f.out.place.at) && !r.changed, "a new point for one that fails is no new step out");
    f = facts();
    r = begin(f);
    f.servedPct = 70.0f;
    expect(isOut(Go(f, r), f.out.place.at), "a member hardly hurt does not end it");
    f = facts();
    r = begin(f);
    f.ordered = true;
    r = Go(f, r);
    expect(r.ended == End::Order && OpenFor(r, Why::Rest), "an order ends it");
    f = facts();
    r = begin(f);
    quietly(f);
    f.heldShut = true;
    f.out.cast = true;
    expect(Go(f, r).state.why != Why::Back, "a place in shut ground is not taken again");

    // The way to the hold of a set-up (pvp-2 VZ18a): limits of its own, and its rule has looked after the mate already
    {
        FS::Keys part;
        part.holds = true;
        expect(FS::StepsOutHere(Role::Healer, part) && !FS::StepsOutHere(Role::Ranged, part) &&
                   !FS::StepsOutHere(Role::Melee, part),
               "only a healer has the stance for a hold");
        Point const far{20.0f, 0.0f};
        auto const away = [&]
        {
            FS::Facts g = facts();
            g.outHolds = true;
            g.servedPct = 50.0f;
            return g;
        };
        auto const goes = [&](FS::Facts& g)
        {
            FS::Result const near = FS::Step(g, FS::State{});
            g.nowMs += 200;
            g.out.place = PlaceAt(far, 20.0f);
            return FS::Step(g, near.state);
        };
        FS::Facts g = away();
        FS::Result way = goes(g);
        expect(isOut(way, far) && way.state.outHolds, "twenty yards for a hold, beside a mate at half");
        g.out.place = {};
        g.nowMs += FS::OUT_MAX_MS;
        expect(isOut(Go(g, way), far), "... in a time of its own");
        g.nowMs += FS::HOLD_MAX_MS;
        expect(Go(g, way).ended == End::Long, "... which ends too");
        g = away();
        way = goes(g);
        g.out.place = {};
        g.out.cast = true;
        way = Go(g, way);
        expect(way.ended == End::Went && way.state.why != Why::Back, "no near place has it after the hold");
        g = away();
        way = goes(g);
        g.out = {};
        g.outHolds = false;
        expect(Go(g, way).ended == End::Gone, "the set-up is over");
        g = away();
        g.outHolds = false;
        expect(goes(g).state.stance != Stance::StepOut, "the key's own step out has its old limits");
        g = away();
        g.backSteps = true;
        expect(goes(g).state.stance != Stance::StepOut, "not beside a back step");
    }

    // Random facts: what holds in every step
    std::uint32_t const streams = quiet ? 100 : 1500;
    long begun = 0;
    for (std::uint32_t seed = 1; seed <= streams; ++seed)
    {
        currentSeed = seed;
        Generator gen(seed);
        f = facts();
        FS::State s;
        std::uint32_t restsMs = 0;
        for (int step = 0; step < 200; ++step)
        {
            currentStep = step;
            bool const was = s.stance == Stance::StepOut;
            f.nowMs += 200;
            f.servedPct = gen.Chance(4) ? 50.0f : gen.Chance(4) ? 70.0f : 90.0f;
            f.backSteps = gen.Chance(3);
            f.casting = gen.Chance(was ? 0 : 10);
            f.carried = gen.Chance(2);
            f.out.target = gen.Chance(95) ? 7 : 0;
            f.out.there = f.out.target && gen.Chance(was ? 20 : 5);
            f.out.fails = was && gen.Chance(10);
            f.out.shut = was && gen.Chance(3);
            f.out.cast = was && gen.Chance(6);
            f.out.place =
                gen.Chance(50) ? PlaceAt(Point{gen.In(-12.0f, 12.0f), 0.0f}, gen.In(1.0f, 16.0f)) : FC::Place{};
            FS::Result const one = FS::Step(f, s);
            bool const is = one.state.stance == Stance::StepOut;
            begun += is && !was;
            expect(!is || (one.stopsReach && one.hasEntry), "a step out has the bot");
            expect(is || !one.stopsReach, "... and nothing keeps it after its end");
            expect(!is || was ||
                       (f.servedPct >= FS::PATIENT_LINE_PCT && !f.backSteps && !f.casting && !f.carried &&
                        !f.out.there && f.out.place.walk <= FS::OUT_WALK_YARDS && f.nowMs >= restsMs),
                   "it begins beside what goes first");
            expect(!is || !was || (f.nowMs - one.state.sinceMs < FS::OUT_MAX_MS && f.servedPct >= FS::OUT_NEEDED_PCT),
                   "it goes on beside what goes first");
            if (was && !is)
                restsMs = f.nowMs + FS::OUT_REST_MS;
            s = one.state;
            f.at = is && one.hasEntry ? Point{one.entry.x, one.entry.y} : s.place.found ? s.place.at : f.at;
        }
    }
    currentStep = -1;
    expect(begun > static_cast<long>(streams), "the streams meet the case");

    FS::Tally tally;
    FS::State was;
    FS::Result now;
    now.state.stance = Stance::StepOut;
    FS::Count(tally, was, f, now, true, 200);
    was = now.state;
    now = FS::Result{};
    now.ended = End::Went;
    FS::Count(tally, was, f, now, true, 200);
    expect(tally.outs == 1 && tally.outCasts == 1 && tally.ms[static_cast<std::size_t>(Stance::StepOut)] == 200,
           "the fight's sums count it");
    expect(!std::strcmp(FS::WordOf(Stance::StepOut), "stepout") && !std::strcmp(FS::WordOf(End::Went), "cast") &&
               !std::strcmp(FS::WordOf(End::Steps), "steps") && !std::strcmp(FS::WordOf(Why::Back), "back") &&
               !std::strcmp(FS::WordOf(Why::OutOfReach), "reach") && !std::strcmp(FS::WordOf(Why::OutOfSight), "sight"),
           "the words fit their values");
}

// The reader's pure part (VP14a): when a step asks anything, whom a healer has to heal first, how long an order lasts
// ---------------------------------------------------------------------------------------- a place an owner named

// The rule alone: each begin and end of what §1.11 says of a named place
void NamedForced()
{
    currentCase = "hold-place";
    auto const expect = [](bool pass, char const* what) { Check(HOLD, pass, what); };
    using FP::Role;
    Point const spot{};
    Point const stand{4.0f, 0.0f};
    auto const facts = [&](Point at)
    {
        FS::Facts f = Healer();
        f.watched = Watched::Spot;
        f.anchorId = 0;
        f.enemyPlayer = false;
        f.mainEnemy = 0;
        f.at = at;
        f.inRange = FS::Yards(at, spot) <= 10.0f;
        f.hereServes = f.inRange;
        f.walk = FS::NAMED_WALK_YARDS;
        f.here = StandAt(at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
        f.best = StandAt(stand, FS::Yards(at, stand), FC::EXIT_FAR_YARDS, 12.0f + 0.35f * FS::Yards(at, stand));
        f.spot = PlaceAt(spot, FS::Yards(at, spot));
        return f;
    };
    // Without a fight, out of sight of the place: to a stand
    FS::Facts f = facts({6.0f, 6.0f});
    f.hereServes = false;
    FS::Result r = FS::Step(f, FS::State{});
    expect(NearAt(r, Why::Named, stand) && !r.arrived && !r.stopsReach, "from where it does not see it, to a stand");
    f.at = stand;
    r = Go(f, r);
    expect(r.arrived && r.state.there && !r.changed, "its arrival is told");
    r = Go(f, r);
    expect(!r.arrived && r.hasEntry, "... once");
    f.at = {4.0f, 5.0f};
    r = Go(f, r);
    expect(!r.state.there, "it has left it");
    f.at = stand;
    expect(Go(f, r).arrived, "... and is back");
    f = facts({6.0f, 6.0f});
    r = FS::Step(f, FS::State{});
    expect(NearAt(r, Why::Named, f.at) && r.arrived, "where it stands well it stays");

    // From afar: to the place itself, and on the way to the first stand
    f = facts({30.0f, 0.0f});
    f.searched = false;
    f.best = {};
    r = FS::Step(f, FS::State{});
    expect(NearAt(r, Why::Returns, spot), "from afar to the place itself, the search not asked");
    f = facts({15.0f, 0.0f});
    f.nowMs += 1000;
    FS::Result const settled = FS::Step(f, r.state);
    expect(NearAt(settled, Why::Named, stand) && settled.ended == End::Better, "the first stand on the way is taken");
    f.best = {};
    f.at = {8.0f, 0.0f};
    f.here = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
    f.inRange = f.hereServes = true;
    expect(NearAt(FS::Step(f, r.state), Why::Named, f.at), "... or where it sees it, if there is no other");
    f = facts({6.0f, 6.0f});
    f.best = {};
    f.hereServes = false;
    expect(NearAt(FS::Step(f, FS::State{}), Why::Returns, spot), "no stand near it serves: to the place itself");
    f.spot.found = false;
    expect(!FS::Step(f, FS::State{}).hasEntry, "... not into shut ground");

    // The place is a mate that walks away for 10 s, and no stand serves: each place on the way fails, the way goes on
    {
        Point mate{};
        Point bot{12.0f, 0.0f};
        FS::Result guard;
        std::size_t fails = 0;
        std::size_t halts = 0;
        for (int step = 0; step < 50; ++step)
        {
            FS::Facts g = facts(bot);
            g.nowMs = 5000 + 200 * step;
            g.spot = PlaceAt(mate, FS::Yards(bot, mate));
            g.inRange = FS::Yards(bot, mate) <= 10.0f;
            g.hereServes = false;
            g.best = {};
            g.heldAsked = step % 3 == 2;
            g.heldFails = g.heldAsked && FS::Yards(guard.state.place.at, mate) > 3.0f;
            guard = FS::Step(g, guard.state);
            fails += guard.ended == End::Failed;
            halts += !guard.hasEntry;
            if (guard.hasEntry)
                bot = SR::Add(bot,
                              SR::Scale(SR::Sub(guard.state.place.at, bot),
                                        std::min(1.0f, 1.4f / std::max(0.1f, FS::Yards(bot, guard.state.place.at)))));
            mate.x -= 1.4f;
        }
        expect(fails > FS::LEFT_KEPT, "a place behind a mate that walks fails again and again");
        expect(!halts, "... and the bot goes after it all the same");
    }
    // ... but a place that stays where it is and has just failed is not taken again at once, however many are left
    {
        FS::Facts g = facts({15.0f, 0.0f});
        g.best = {};
        g.hereServes = false;
        FS::Result back = FS::Step(g, FS::State{});
        expect(NearAt(back, Why::Returns, spot), "on the way back");
        for (std::size_t i = 0; i < FS::LEFT_KEPT; ++i)
            FS::Leave(back.state, {40.0f + 5.0f * i, 0.0f}, g.nowMs + 10 * i);
        g.nowMs += 200;
        g.heldAsked = g.heldFails = true;
        back = FS::Step(g, back.state);
        expect(back.ended == End::Failed && !back.hasEntry, "a named place that failed rests, the memory full or not");
        g.heldAsked = g.heldFails = false;
        g.nowMs += 200;
        expect(!FS::Step(g, back.state).hasEntry, "... in the next step too");
    }

    // What goes first outside a fight
    f = facts({15.0f, 0.0f});
    f.busy = true;
    expect(!FS::Step(f, FS::State{}).hasEntry, "a cast or a rest outside a fight goes first");
    f.busy = false;
    r = FS::Step(f, FS::State{});
    f.busy = true;
    r = Go(f, r);
    expect(!r.hasEntry && !r.changed && !r.state.yieldsMs, "... and the stand is kept");

    // A fight's back step makes it quiet and is no end; what breaks in twice has four seconds
    f = facts({15.0f, 0.0f});
    f.enemyPlayer = true;
    r = FS::Step(f, FS::State{});
    f.backSteps = true;
    r = Go(f, r);
    expect(!r.hasEntry && !r.changed && r.ended == End::None, "a step back does not end it");
    f.backSteps = false;
    r = Go(f, r);
    expect(NearAt(r, Why::Named, stand), "... after it the bot goes back");
    f.walksElse = true;
    r = Go(f, r);
    f.walksElse = false;
    r = Go(f, r);
    expect(!r.hasEntry && !r.changed && r.state.yieldsMs, "two walks that broke in on it: they have their time");
    r = Go(f, r, FS::PLACE_HOLD_MS);
    expect(NearAt(r, Why::Named, stand), "... and then it goes back to the same stand");

    // No other stance leads away from it
    auto const inFight = [&]
    {
        FS::Facts g = facts(stand);
        g.enemyPlayer = true;
        g.mainEnemy = 9;
        return g;
    };
    f = inFight();
    r = FS::Step(f, FS::State{});
    CastAt(f, 2500, 900, 4.0f);
    f.exitKeeps = false;
    FS::Result hide = Go(f, r, 0);
    expect(hide.state.stance == Stance::Near && hide.stays == Stay::NoCover, "no hide out of its radius or sight");
    f.exitKeeps = true;
    hide = Go(f, r, 0);
    expect(hide.state.stance == Stance::Behind, "one within them it takes");
    f.placeSeen = true;
    f.exit.at = {9.0f, 3.0f};
    f.exitKeeps = false;
    expect(Go(f, hide).state.stance != Stance::Behind, "... and leaves it for none without");
    f = inFight();
    r = FS::Step(f, FS::State{});
    f.mayStepOut = true;
    f.out.target = 7;
    f.out.place = PlaceAt({9.0f, 0.0f}, 5.0f);
    f.out.keeps = false;
    expect(Go(f, r).state.stance == Stance::Near, "no step out of its radius or sight");
    f.out.keeps = true;
    FS::Result const out = Go(f, r);
    expect(out.state.stance == Stance::StepOut, "one within them it takes");
    f.out.cast = true;
    FS::Result const back = Go(f, out);
    expect(back.state.stance == Stance::Near && FS::Yards(back.state.place.at, spot) <= 10.0f, "... and is back");
    f = inFight();
    f.role = Role::Melee;
    f.circled = true;
    f.healerSaw = PlaceAt({7.0f, 7.0f}, 7.0f);
    r = FS::Step(f, FS::State{});
    expect(r.state.why == Why::Named && !r.stopsReach, "the melee limit has no say");
    {
        f = inFight();
        std::vector<FC::Cell> points;
        for (int i = 0; i < 40; ++i)
        {
            float const angle = SR::TWO_PI * static_cast<float>(i) / 40.0f;
            points.push_back({5.0f * std::cos(angle), -5.0f * std::sin(angle), 0.0f});
        }
        FightCircleRules::Ring const ring = FightCircleRules::RingOf(points);
        if (!ring.at.empty())
        {
            f.at = FC::Flat(ring.at[0]);
            f.here = StandAt(f.at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
            f.mayCircle = f.circlesAll = f.ringClear = true;
            f.ring = &ring;
            f.chaser.id = 8;
            f.chaser.at = {-5.0f, 0.0f};
            f.chaser.yards = 10.0f;
            f.chaser.speed = 7.0f;
            f.chaser.reach = 5.0f;
            f.chaser.after = f.chaser.alone = f.chaser.inSight = true;
            expect(FS::Step(f, FS::State{}).state.stance == Stance::Near, "no circle leads round something else");
            f.watched = Watched::Patient;
            f.anchorId = 50;
            expect(FS::Step(f, FS::State{}).state.stance == Stance::Circle, "... which it would without a place");
        }
        else
            expect(false, "a ring for the case");
    }
}

// Whose the place is and when it is over
void NamedOwners()
{
    currentCase = "hold-owner";
    auto const expect = [](bool pass, char const* what) { Check(HOLD, pass, what); };
    NP::Hold const hold{{{10.0f, 0.0f, 5.0f}, 12.0f, true, {30.0f, 0.0f, 5.0f}}, 0, 489, 3};
    expect(!NP::Over(hold, true, 489, 3), "it holds where it was handed in");
    expect(NP::Over(hold, true, 489, 4) && NP::Over(hold, true, 0, 0), "another battleground or map ends it");
    expect(NP::Over(hold, false, 489, 3), "a death ends it");
    expect(NP::MayName(nullptr, 1) && NP::MayName(&hold, 0) && !NP::MayName(&hold, 1), "the first owner wins");
    expect(NP::MayEnd(&hold, 0) && !NP::MayEnd(&hold, 1) && !NP::MayEnd(nullptr, 0), "only its owner ends it");
    NP::Named other = hold.place;
    expect(NP::Same(hold.place, other), "handed in again it is the same");
    other.watch.x += 3.0f;
    expect(!NP::Same(hold.place, other), "another approach is another place");
    other = hold.place;
    other.radius = 0.5f;
    expect(!NP::Same(hold.place, other) && NP::Tidy(other).radius == NP::LEAST_YARDS, "a radius has a least");
    using NP::Holding;
    auto const at = [&](float x, float z, bool seen, bool wayless)
    { return NP::HoldingOf(hold.place, {x, 0.0f, z}, seen, wayless); };
    expect(at(15.0f, 5.0f, true, false) == Holding::There, "within its radius and in sight: there");
    expect(at(15.0f, 5.0f, false, false) == Holding::Coming, "not where it does not see it");
    expect(at(15.0f, -5.0f, true, false) == Holding::Coming, "nor on the storey under it");
    expect(at(30.0f, 5.0f, true, false) == Holding::Coming, "outside: on its way");
    expect(at(30.0f, 5.0f, true, true) == Holding::Away && at(80.0f, 5.0f, true, false) == Holding::Away,
           "without a way, or too far off: its owner's walk");
    // On its way for good
    std::uint32_t const since = NP::ComingSince(0, false, 5000);
    expect(since == 5000 && NP::ComingSince(since, false, 9000) == since, "the time on its way counts from its begin");
    expect(NP::ComingSince(since, true, 9000) == 0, "... not through a fight, a rest or at the place");
    expect(!NP::Late(0, 90000) && !NP::Late(since, since + NP::COMING_MS - 1) && NP::Late(since, since + NP::COMING_MS),
           "after its bound it is its owner's walk");
    expect(NP::ComingSince(0, false, 0) != 0, "a begin at the clock's zero is one");
    // An owner that hands in a point a little beside the last one
    other = hold.place;
    other.spot.x += 1.0f;
    expect(!NP::Same(hold.place, other) && NP::Slides(hold.place, other), "a place moved a yard is no new one");
    other.spot.x += 5.0f;
    expect(!NP::Slides(hold.place, other), "one elsewhere is");
}

struct NamedSum
{
    long streams = 0;
    long backs = 0;            // back at a stand after the fight
    std::uint32_t mostMs = 0;  // ... the longest time it took
    double backMs = 0.0;
    long hides = 0;
    long outs = 0;
    long watched = 0;     // stands at the end that see the approach
    long couldWatch = 0;  // ... where one near them would
};

// One bot, one place, the real search: it comes to the place without a fight, a fight takes it away, orders and casts
// come, the fight ends, it is back; then its owner has it back
void RunNamed(std::uint32_t seed, NamedSum& sum)
{
    currentSeed = seed;
    Generator gen(seed);
    Arena arena;
    int const pillars = 3 + static_cast<int>(gen.Below(5));
    for (int i = 0; i < pillars; ++i)
        arena.pillars.push_back({{gen.In(-18.0f, 18.0f), gen.In(-18.0f, 18.0f)}, gen.In(1.0f, 3.5f)});
    arena.Ready();
    auto const open = [&](Point near, float yards)
    {
        for (int tries = 0; tries < 500; ++tries)
        {
            Point const at{std::round(near.x + gen.In(-yards, yards)), std::round(near.y + gen.In(-yards, yards))};
            if (FS::Yards(at, near) <= yards && arena.Stands(at))
                return at;
        }
        return near;
    };
    Point const spot = open({}, 14.0f);
    float const radius = gen.In(8.0f, 15.0f);
    Point const watch = open(spot, 24.0f);
    Point bot = open({}, 20.0f);
    // The pieces of a floor cut in two are no case
    std::vector<float> yards;
    std::vector<int> from;
    arena.Flood({Arena::CellOf(spot)}, FAR, yards, from);
    if (!arena.Stands(spot) || !arena.Stands(watch) || yards[Arena::CellOf(bot)] >= FAR)
        return;
    ++sum.streams;
    Point const caster = open({}, 20.0f);
    Point const lure = open({}, 20.0f);
    auto const serves = [&](Point at) { return FS::Yards(at, spot) <= radius && arena.Sees(at, spot); };

    FS::State s;
    FC::Floor floor;
    FC::Stand here;
    FC::Stand best;
    bool searched = false;
    std::uint32_t solvedMs = 0;
    std::uint32_t now = 100000;
    std::uint32_t orderMs = 0;
    std::uint32_t castEndMs = 0;
    std::uint32_t endedMs = 0;
    bool backTold = false;
    Point exitAt{};
    bool exitFound = false;
    Point outAt{};
    constexpr int CALM = 75, FIGHT = 90, STEPS = 260;
    for (int step = 0; step < STEPS; ++step, now += 200)
    {
        currentStep = step;
        bool const fights = step >= CALM && step < CALM + FIGHT;
        if (step == CALM + FIGHT)
            endedMs = now;
        FS::Facts f;
        f.nowMs = now;
        f.steers = true;
        f.enemyPlayer = fights;
        f.role = FP::Role::Healer;
        f.speed = 7.0f;
        f.at = bot;
        f.budget = FS::NEAR_BUDGET_YARDS;
        f.walk = FS::NAMED_WALK_YARDS;
        f.watched = Watched::Spot;
        f.mainEnemy = fights ? 9 : 0;
        f.mayHide = f.mayStepOut = fights;
        f.inRange = FS::Yards(bot, spot) <= radius;
        f.spot = PlaceAt(spot, FS::Yards(bot, spot));
        // The fight has the bot for the first half and by turns after it
        bool const lured = fights && (step < CALM + FIGHT / 2 || step % 10 < 4);
        f.walksElse = lured;
        if (fights && gen.Chance(2))
            orderMs = now;
        f.ordered = orderMs == now;
        f.backSteps = fights && gen.Chance(4);

        FC::Wish wish;
        FS::Bound({radius, 0.0f}, wish, FS::NAMED_SPARE_YARDS);
        wish.anchor = spot;
        wish.budget = f.budget;
        wish.walk = wish.longest = f.walk;
        wish.hasHealer = true;
        wish.healer = watch;
        wish.healerMost = FC::NO_WAY;
        wish.healerCost = FS::WATCH_COST_YARDS;
        ArenaAsks const asks{arena, floor, caster, spot, watch};
        bool const near = FS::Yards(bot, spot) <= radius + FS::NAMED_WALK_YARDS;
        if (near && (!searched || now - solvedMs >= FC::SWEEP_MS))
        {
            FC::Walks walks;
            FloorOf(arena, bot, floor, FC::FloorYards(f.walk));
            FC::WalkFrom(floor, {bot.x, bot.y, 0.0f}, {}, walks, FC::SearchYards(f.walk));
            FC::Sweep sweep;
            if (fights)
            {
                FC::Begin(sweep, floor, walks, 9, caster, 0.0f);
                FC::Advance(sweep, floor, walks, 1000, now,
                            [&](std::uint16_t cell) { return arena.Sees(caster, FC::Flat(floor.cells[cell])); });
            }
            FC::Solve solve;
            while (!FC::BestOver(floor, walks, fights ? &sweep : nullptr, {}, wish, asks, solve, best))
                ;
            here = FC::Judge(floor, fights && arena.Sees(bot, spot) ? &sweep : nullptr, {bot.x, bot.y, 0.0f},
                             arena.Sees(bot, watch), wish);
            Check(HOLD, !best.place.found || serves(best.place.at), "the search gives a stand that does not serve");
            searched = true;
            solvedMs = now;
        }
        f.searched = near && searched;
        searched = searched && near;
        f.here = here;
        f.here.place.at = bot;
        f.best = best;
        f.hereServes = FC::InReach(bot, wish) && arena.Sees(bot, spot);
        if (s.stance == Stance::Near && s.why != Why::Returns)
        {
            f.heldAsked = step % 3 == 0;
            f.heldFails = f.heldAsked && !serves(s.place.at);
            f.held = StandAt(s.place.at, 0.0f, FC::EXIT_FAR_YARDS, 12.0f);
        }
        // A cast at the bot, with any covered cell near it as the way out; a point for a control, wherever it lies
        if (fights && static_cast<std::int32_t>(castEndMs - now) <= 0 && gen.Chance(10))
        {
            castEndMs = now + 2500;
            exitAt = open(bot, 9.0f);
            exitFound = !arena.Sees(exitAt, caster) && FS::Yards(exitAt, bot) > 1.0f;
        }
        std::uint32_t const left = fights && static_cast<std::int32_t>(castEndMs - now) > 0 ? castEndMs - now : 0;
        if (left)
        {
            CastAt(f, 2500, left, std::max(0.0f, FS::Yards(bot, exitAt) - 2.0f));
            f.exit = PlaceAt(exitAt, FS::Yards(bot, exitAt), std::max(0.0f, FS::Yards(bot, exitAt) - 2.0f));
            f.exit.found = exitFound;
            f.exitKeeps = serves(exitAt);
        }
        f.castEnded = s.stance == Stance::Behind && !left;
        if (fights && gen.Chance(20))
        {
            outAt = open(bot, 6.0f);
            f.out.place = PlaceAt(outAt, FS::Yards(bot, outAt));
            f.out.keeps = serves(outAt);
        }
        f.out.target = fights ? 7 : 0;
        f.out.cast = s.stance == Stance::StepOut && gen.Chance(10);

        FS::Result const r = FS::Step(f, s);
        Check(HOLD,
              !r.changed || r.state.stance == Stance::Open || r.state.why == Why::Returns || serves(r.state.place.at),
              "a stance leads out of the radius or the sight of the place");
        Check(HOLD, r.state.why != Why::Returns || Near(r.state.place.at, spot), "the way back leads elsewhere");
        sum.hides += r.changed && r.state.stance == Stance::Behind && s.stance != Stance::Behind;
        sum.outs += r.changed && r.state.stance == Stance::StepOut && s.stance != Stance::StepOut;
        s = r.state;
        if (step == CALM - 1)
            Check(HOLD, s.there && serves(bot), "it does not hold the place before a fight");
        if (endedMs && !backTold && s.there && serves(bot))
        {
            backTold = true;
            ++sum.backs;
            sum.backMs += now - endedMs;
            sum.mostMs = std::max(sum.mostMs, now - endedMs);
        }

        // The walks: the fight's to the lure, else the entry's, along the floor as the engine draws it
        Point const goal = lured ? lure : r.hasEntry ? Point{r.entry.x, r.entry.y} : bot;
        if (FS::Yards(bot, goal) > (lured ? 1.0f : r.entry.range))
        {
            Point to = goal;
            if (!arena.Straight(bot, goal))
            {
                arena.Flood({Arena::CellOf(goal)}, FAR, yards, from);
                int const cell = Arena::CellOf(bot);
                to = from[cell] >= 0 ? Arena::At(from[cell]) : goal;
            }
            float const far = FS::Yards(bot, to);
            float const go = std::min(1.4f, far);
            if (far > 0.0f)
                bot = SR::Add(bot, SR::Scale(SR::Sub(to, bot), go / far));
        }
    }
    Check(HOLD, backTold && s.there && serves(bot), "it is not back after the fight");
    bool could = false;
    for (int c = 0; c < SIDE * SIDE; ++c)
        could =
            could || (arena.open[c] && FS::Yards(Arena::At(c), spot) <= radius - 1.0f &&
                      FS::Yards(Arena::At(c), bot) <= 8.0f && serves(Arena::At(c)) && arena.Sees(Arena::At(c), watch));
    sum.couldWatch += could;
    sum.watched += could && arena.Sees(bot, watch);
    // Taken back: no named place any more, so no entry in that step
    FS::Facts over;
    over.nowMs = now;
    over.steers = true;
    over.at = bot;
    FS::Result const free = FS::Step(over, s);
    Check(HOLD, !free.hasEntry && free.state.stance == Stance::Open, "the owner's end is not at once");
}

void HoldsPlace(bool prints)
{
    NamedForced();
    NamedOwners();
    NamedSum sum;
    currentCase = "hold-streams";
    for (std::uint32_t seed = 1; seed <= (prints ? 400u : 80u); ++seed)
        RunNamed(seed, sum);
    currentStep = -1;
    Check(HOLD, sum.watched * 10 >= sum.couldWatch * 9, "stands without the approach in view beside those with it");
    if (!prints)
        return;
    Check(HOLD, sum.hides > 0 && sum.outs > 0, "no stance changed at a named place");
    std::printf(
        "a named place: %ld streams, back after the fight in %ld, %.1f s on average, %.1f at most; %ld hides and %ld "
        "steps out from it; the approach in view at the end in %ld of %ld\n",
        sum.streams, sum.backs, sum.backMs / 1000.0 / static_cast<double>(std::max(1L, sum.backs)),
        static_cast<double>(sum.mostMs) / 1000.0, sum.hides, sum.outs, sum.watched, sum.couldWatch);
    // The owners' wrong rules
    long const failed = failedBy[HOLD];
    long const passed = passedBy[HOLD];
    static constexpr char const* WORDS_OF[] = {"",
                                               "a place is kept on another map",
                                               "a dead bot keeps its place",
                                               "the last owner wins",
                                               "anybody ends it",
                                               "there without seeing it",
                                               "there a storey under it",
                                               "on its way for good",
                                               "a fight counts as time on the way",
                                               "a place elsewhere is the old one"};
    std::array<bool, std::size(WORDS_OF)> caught{};
    quiet = true;
    for (std::size_t m = 1; m < caught.size(); ++m)
    {
        failedBy[HOLD] = 0;
        NP::mutant = static_cast<NP::Mutant>(m);
        NamedOwners();
        caught[m] = failedBy[HOLD] > 0;
    }
    NP::mutant = NP::Mutant::None;
    quiet = false;
    failedBy[HOLD] = failed;
    passedBy[HOLD] = passed;
    for (std::size_t m = 1; m < caught.size(); ++m)
    {
        std::printf("mutant \"%s\": %s\n", WORDS_OF[m], caught[m] ? "caught" : "NOT caught");
        Check(HOLD, caught[m], "a wrong rule of the owners went uncaught");
    }
}

void Reader()
{
    currentCase = "reader";
    // A fight with creatures: nothing is asked; and asked all the same, the rule gives no entry whatever else holds
    Expect(!FS::Runs(false, false, FS::NEAR_BUDGET_YARDS), "a fight with creatures only asks nothing");
    Expect(!FS::Runs(false, true, 0.0f), "a bot without a budget asks nothing");
    Expect(FS::Runs(false, true, FS::NEAR_BUDGET_YARDS), "a fight with a player asks");
    Expect(FS::Runs(true, false, 0.0f), "a held stance is asked to its end");
    FS::Facts f = Healer();
    f.best = StandAt(Point{5.0f, 0.0f}, 5.0f, 2.0f, 1.8f);
    Expect(FS::Step(f, FS::State{}).hasEntry, "against a player the healer goes to the place ...");
    f.enemyPlayer = false;
    FS::Result const alone = FS::Step(f, FS::State{});
    Expect(!alone.hasEntry && !alone.changed && alone.state.why == Why::NoEnemy, "... against creatures it does not");

    std::array<FS::Mate, 3> mates{{{1, 10.0f, 90.0f}, {2, 20.0f, 85.0f}, {3, 45.0f, 20.0f}}};
    Expect(!FS::HurtOf(mates, 38.0f, 80.0f).needed, "a member out of reach needs nobody");
    mates[1].healthPct = 70.0f;
    Expect(FS::HurtOf(mates, 38.0f, 80.0f).needed && !FS::HurtOf(mates, 38.0f, 80.0f).healsFirst,
           "a member under the line needs the healer, which still walks");
    mates[0].healthPct = 40.0f;
    Expect(FS::HurtOf(mates, 38.0f, 80.0f).healsFirst, "one under half its health is healed first");
    Expect(!FS::HurtOf(mates, 38.0f, 10.0f).needed, "... but not without mana");
    mates[0].healthPct = 0.0f;
    mates[1].healthPct = 90.0f;
    Expect(!FS::HurtOf(mates, 38.0f, 80.0f).needed, "a dead member needs no heal");

    // VP15, VP16: each key for its role alone
    using FP::Role;
    FS::Keys const heal{true, false, false};
    FS::Keys const ranged{false, true, false};
    FS::Keys const healer{false, false, true};
    Expect(FS::BudgetOf(Role::Healer, heal) > 0.0f && FS::BudgetOf(Role::Ranged, heal) == 0.0f,
           "the healers' key is the healers'");
    Expect(FS::BudgetOf(Role::Ranged, ranged) > 0.0f && FS::BudgetOf(Role::Healer, ranged) == 0.0f,
           "the ranged bots' key is theirs");
    Expect(
        FS::BudgetOf(Role::Melee, {true, true, true}) == 0.0f && FS::BudgetOf(Role::Tank, {true, true, true}) == 0.0f,
        "a melee bot and a tank take no place");
    Expect(FS::BudgetOf(Role::Ranged, healer) == 0.0f && FS::HealerCostOf(Role::Ranged, healer) > 0.0f &&
               FS::HealerCostOf(Role::Ranged, ranged) == 0.0f && FS::HealerCostOf(Role::Healer, healer) == 0.0f,
           "the healer's sight has a key of its own, for ranged bots");

    // A hunter's bounds: a place is chosen outside its least range and given up only once a shot from it is refused
    FC::Wish wish;
    FS::Range const bow{28.0f, 7.0f};
    FS::Bound(bow, wish);
    Expect(!FC::InReach({7.9f, 0.0f}, wish) && FC::InReach({8.1f, 0.0f}, wish) && FC::InReach({25.9f, 0.0f}, wish) &&
               !FC::InReach({26.1f, 0.0f}, wish),
           "a hunter's place lies outside its least range and within its reach");
    Expect(!FS::OutOfRange(7.6f, bow) && FS::OutOfRange(7.4f, bow) && !FS::OutOfRange(28.0f, bow) &&
               FS::OutOfRange(28.1f, bow),
           "it holds until the target is too near or out of reach");
    FS::Bound({28.0f, 0.0f}, wish);
    Expect(FC::InReach({1.0f, 0.0f}, wish) && !FS::OutOfRange(1.0f, {28.0f, 0.0f}), "a caster has no least range");

    // The own healer: the nearest, and not another with each step
    std::array<FS::Mate, 3> healers{{{4, 20.0f, 90.0f}, {5, 17.0f, 50.0f}, {6, 61.0f, 90.0f}}};
    Expect(FS::OwnHealer(healers, 0) == 5, "the nearest healer is the own one");
    Expect(FS::OwnHealer(healers, 4) == 4, "... but one held stays for a small gain");
    healers[0].yards = 23.0f;
    Expect(FS::OwnHealer(healers, 4) == 5, "... and goes for one much nearer");
    healers[1].healthPct = 0.0f;
    Expect(FS::OwnHealer(healers, 5) == 4, "a dead one is none");
    healers[0].yards = 60.5f;
    Expect(FS::OwnHealer(healers, 4) == 0 && FS::OwnHealer({}, 4) == 0, "one too far away neither");

    // VP17: the key is for healers and ranged bots, and opens a fight's steps by itself
    FS::Keys hide;
    hide.hide = true;
    Expect(FS::HidesHere(Role::Healer, hide) && FS::HidesHere(Role::Ranged, hide) && !FS::HidesHere(Role::Healer, heal),
           "healers and ranged bots hide with the key");
    Expect(!FS::HidesHere(Role::Melee, hide) && !FS::HidesHere(Role::Tank, hide), "a melee bot does not");
    Expect(FS::Runs(false, true, 0.0f, true) && !FS::Runs(false, false, 0.0f, true),
           "the key asks in a fight with a player, not in one with creatures");
    Bars();
    Sums();

    FS::Orders orders;
    Expect(!orders.Take(true), "a foreign move alone is no order");
    orders.Note();
    Expect(orders.Take(false) && !orders.Take(false), "an order that does not walk lasts one step");
    orders.Note();
    Expect(orders.Take(true) && orders.Take(true), "one that walks lasts as long as the walk");
    Expect(!orders.Take(false) && !orders.Take(true), "... and no other move takes it up again");
    orders.Note();
    orders.Take(true);
    orders.Own();
    Expect(!orders.Take(true), "a walk of the AI's own ends it");
    orders.Note();
    orders.Own();
    Expect(orders.Take(true), "... but not before a step has seen it");

    // The words are those of the enums' order
    Expect(!std::strcmp(FS::WordOf(Why::Circler), "circler") && !std::strcmp(FS::WordOf(Why::Control), "control") &&
               !std::strcmp(FS::WordOf(End::Shut), "shut") && !std::strcmp(FS::WordOf(End::Fight), "fight") &&
               !std::strcmp(FS::WordOf(Stance::Behind), "behind"),
           "the log's words fit their values");
    Expect(!std::strcmp(FS::WordOf(Stay::Channel), "channel") && !std::strcmp(FS::WordOf(Stay::Off), "off"),
           "the refusals' words fit their values");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 2 && std::strcmp(argv[1], "trace") == 0)
    {
        JointSum sum;
        float const walk = argc > 3 ? std::strtof(argv[3], nullptr) : FC::STAND_WALK_YARDS;
        RunJoint(static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)), sum, true, true, false, walk,
                 argc > 4);
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "off") == 0)
    {
        KeepsOff(true);
        std::printf("keeping off: %ld passed, %ld failed\n", passedBy[OFF], failedBy[OFF]);
        return failedBy[OFF] ? 1 : 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "hold") == 0)
    {
        HoldsPlace(true);
        std::printf("a named place: %ld passed, %ld failed\n", passedBy[HOLD], failedBy[HOLD]);
        return failedBy[HOLD] ? 1 : 0;
    }
    Forced();
    Reader();
    LongWalks();
    OpenWords();
    Chases(true);
    KeepsOff(true);
    StepsOut();
    HoldsPlace(true);
    std::printf("forced cases: %ld passed, %ld failed\n", passedBy[FORCED], failedBy[FORCED]);
    Counts counts;
    Streams(STREAMS, counts);
    std::printf("streams: %u, %ld steps, %ld changes; open %ld, near %ld, behind %ld steps\nends:", STREAMS,
                counts.steps, counts.changes, counts.in[0], counts.in[1], counts.in[2]);
    for (long const count : counts.ends)
        std::printf(" %ld", count);
    std::printf("\nstays:");
    for (long const count : counts.stays)
        std::printf(" %ld", count);
    std::printf("\n");
    JointSum const sum = Joint(JOINT_STREAMS);
    std::printf(
        "joint: %u streams, %ld steps, %ld places near, %ld ended by a back step, %ld failed, %ld times the path broke "
        "in "
        "on the walk there; %ld hides; %ld taken again within the hold, %ld times in turns with the path, %ld hides "
        "begun against Fight's old rows, %ld streams without rest, %ld by Fight alone\n",
        JOINT_STREAMS, sum.steps, sum.nearTaken, sum.kites, sum.failed, sum.breaks, sum.hides, sum.returns, sum.turns,
        sum.beginsAgainst, sum.turning, sum.alone);
    std::printf("behind cover: %ld steps, %ld of them at rest in sight; %ld casts broken, %ld landed\n", sum.behind,
                sum.restsSeen, sum.broken, sum.landed);
    std::printf("a healer's steps at its place near cover: %.1f %%, %.1f own casts a minute\n",
                100.0 * static_cast<double>(sum.atPlace) / static_cast<double>(std::max(1L, sum.healing)),
                300.0 * static_cast<double>(sum.ownCasts) / static_cast<double>(std::max(1L, sum.healing)));
    auto const show = [](JointSum const& of, char const* what)
    {
        double const steps = static_cast<double>(std::max(1L, of.ranged));
        std::printf(
            "a ranged bot, %s: at its place %.1f %%, in its healer's sight %.1f %%, %.1f places and %.1f own "
            "casts a minute, %.1f rays a second, %.1f in the worst stream\n",
            what, 100.0 * static_cast<double>(of.rangedAt) / steps, 100.0 * static_cast<double>(of.rangedSeen) / steps,
            300.0 * static_cast<double>(of.rangedPlaces) / steps, 300.0 * static_cast<double>(of.rangedCasts) / steps,
            5.0 * static_cast<double>(of.rangedRays) / steps, 5.0 * static_cast<double>(of.rangedMost) / LIVELY);
    };
    JointSum const plain = Joint(JOINT_STREAMS, false);
    show(plain, "the healer's key off");
    show(sum, "the key on");
    currentCase = "healer-share";
    Check(JOINT, sum.rangedSeen > plain.rangedSeen, "with the key a ranged bot is no longer in its healer's sight");
    // What runs until hiding is built (VP17): the search anew each SWEEP_MS, also where nothing moved
    for (bool const keyed : {false, true})
    {
        JointSum near;
        for (std::uint32_t seed = 1; seed <= JOINT_STREAMS; ++seed)
            RunJoint(seed, near, false, keyed, true);
        currentStep = -1;
        show(near, keyed ? "no casts, the key on" : "no casts, the key off");
    }
    for (bool const sparse : {false, true})
        for (float const walk : {FC::STAND_WALK_YARDS, 14.0f, 20.0f, 28.0f})
        {
            JointFar(JOINT_STREAMS, walk, sparse, true);
            if (walk == FC::STAND_WALK_YARDS || walk == FS::FARTHEST_YARDS)
                JointFar(JOINT_STREAMS, walk, sparse, true, true);
        }
    Mutants();
    for (int i = 1; i <= INVARIANTS; ++i)
        if (i < 13 || i == 15)
        {
            std::printf("invariant %d: %ld checks passed, %ld failed\n", i, passedBy[i], failedBy[i]);
            currentCase = "invariants";
            Check(0, passedBy[i] > 0, "an invariant has no passing check");
        }
    Timing();
    long passed = 0;
    long failed = 0;
    for (int i = 0; i < GROUPS; ++i)
    {
        passed += passedBy[i];
        failed += failedBy[i];
    }
    std::printf("counterexamples: %ld\nfight-stand: %ld passed, %ld failed\n", failed, passed, failed);
    return failed ? 1 : 0;
}
