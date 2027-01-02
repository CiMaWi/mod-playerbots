/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The walk on free feet (src/Ai/Steering/FreeFeetRules.h and the stance Feet of FightStandRules.h; pvp-2 VZ3):
// - drawn facts: the begin, each end, what goes before the walk, equal places, the way round an edge;
// - a search: random floors with obstacles and shut ground, attackers, a patient and a target that move, a bot that
//   walks where the rule sends it, against the invariants (a) to (e) measured here without the rule's own functions.
// Then wrong rules, each caught.

#define FREE_FEET_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "FightCircleRules.h"
#include "FightStandRules.h"
#include "FreeFeetRules.h"
#include "SteeringRules.h"

namespace
{
namespace FC = FightCircleRules;
namespace FF = FreeFeetRules;
namespace FS = FightStandRules;
namespace SR = SteeringRules;
using FS::End;
using FS::Stance;
using FS::Why;
using SR::Point;

long passed = 0;
long failed = 0;
bool quiet = false;
std::map<std::string, long> broken;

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
    ++broken[what];
}

float Apart(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

// ---- Drawn facts ----

// A healer at the origin in the open, a melee enemy in reach of it at (-3, 0), its patient 10 yd off
struct Scene
{
    std::vector<FF::Enemy> enemies{{{-3.0f, 0.0f}, 5.0f, true, true}};
    std::vector<FF::Way> ways;
    FS::Facts f;

    Scene()
    {
        f.nowMs = 10000;
        f.steers = f.enemyPlayer = f.mayWalk = true;
        f.speed = 7.0f;
        f.feet.patient = {true, {0.0f, 10.0f}, 40.0f};
        f.feet.held = Free({});
        for (Point const to : FF::Fan({}))
            ways.push_back(Free(to));
    }
    static FF::Way Free(Point to)
    {
        FF::Way way;
        way.to = to;
        way.floor = way.patientSees = way.targetSees = true;
        return way;
    }
    FS::Result Step(FS::State const& state = {})
    {
        f.feet.enemies = enemies;
        f.feet.ways = ways;
        return FS::Step(f, state);
    }
};

using Change = std::function<void(Scene&)>;

bool Begins(Change const& change)
{
    Scene scene;
    change(scene);
    return scene.Step().state.stance == Stance::Feet;
}

void Forced()
{
    Scene first;
    FS::Result const begun = first.Step();
    Check(begun.state.stance == Stance::Feet && begun.hasEntry && begun.stopsReach && begun.changed &&
              begun.state.why == Why::Reach && Apart({begun.entry.x, begun.entry.y}, {6.0f, 0.0f}) < 0.01f,
          "an attacked bot walks, straight away from the enemy");
    Check(Begins([](Scene& s) { s.f.role = FightPlaceRules::Role::Ranged; }), "a ranged bot too");
    using FightPlaceRules::Role;
    Check(FS::FeetHere(Role::Healer, false, true, false), "the key of the healers switches their walk on");
    Check(FS::FeetHere(Role::Ranged, false, false, true), "... that of the ranged dealers theirs");
    Check(!FS::FeetHere(Role::Healer, false, false, true) && !FS::FeetHere(Role::Ranged, false, true, false),
          "... neither the other's");
    Check(!FS::FeetHere(Role::Melee, false, true, true) && !FS::FeetHere(Role::Tank, false, true, true),
          "no melee bot walks");
    Check(!FS::FeetHere(Role::Ranged, true, true, true), "nor one sent to a named place");
    // Without its key a ranged dealer has no budget and nothing to do here, so no step is asked for it, as before
    Check(!FS::Runs(false, true, 0.0f, FS::FeetHere(Role::Ranged, false, true, false)) &&
              FS::Runs(false, true, 0.0f, FS::FeetHere(Role::Ranged, false, true, true)),
          "without its key nothing is asked of a ranged dealer");
    Check(!FS::LeavesNoHold(Stance::Feet, true, false), "c: a cast refused on the walk holds the bot");
    Check(FS::LeavesNoHold(Stance::Feet, true, true), "... but not where a hide is planned");
    for (Stance const stance : {Stance::Behind, Stance::Circle, Stance::StepOut})
        Check(FS::LeavesNoHold(stance, true, false), "... nor in a stance that goes on");
    Check(!FS::LeavesNoHold(Stance::Near, false, false) && !FS::LeavesNoHold(Stance::Open, false, false),
          "near cover it is held as ever");
    FS::State s;
    s.stance = Stance::Feet;
    Check(FS::KeepsCastsBack(s, true, FightPlaceRules::NEVER_MS, 50) &&
              !FS::KeepsCastsBack(s, false, FightPlaceRules::NEVER_MS, 50),
          "c: no other cast goes out before the bot has stopped for the one it wants");
    s.stance = Stance::Open;
    s.why = FS::Why::Bar;
    Check(FS::KeepsCastsBack(s, true, 0, 50), "... nor while that one waits for the bot's turn");
    Check(!FS::KeepsCastsBack(s, true, 50, 50), "... which is asked anew, so what ranks higher goes first");
    Check(!FS::KeepsCastsBack(s, false, 0, 50), "... and not once the cast is no longer wanted");
    FS::State moves;
    moves.stance = Stance::Feet;
    Check(FS::EndsForControl(moves, true, true), "the walk ends for a control's bar too");
    Check(!FS::EndsForControl(moves, true, false) && !FS::EndsForControl(moves, false, true),
          "... not without its key, nor for a bot that has no such walk");
    for (Stance const stance : {Stance::Open, Stance::Near, Stance::Behind, Stance::Circle, Stance::StepOut})
    {
        moves.stance = stance;
        Check(!FS::EndsForControl(moves, true, true), "... and no other move ends for one");
    }
    s.why = FS::Why::NoCover;
    Check(!FS::KeepsCastsBack(s, true, 0, 50), "a turn outside a walk's end keeps nothing back");
    Check(!Begins([](Scene& s) { s.f.role = FightPlaceRules::Role::Melee; }), "a melee bot does not");
    Check(!Begins([](Scene& s) { s.f.mayWalk = false; }), "without its key nothing begins");
    Check(Begins([](Scene& s) { s.enemies[0].attacks = false; }), "a melee enemy in reach is enough");
    Check(Begins([](Scene& s) { s.enemies[0] = {{25.0f, 0.0f}, 0.0f, false, true}; }), "... or a shooting attacker");
    Check(!Begins([](Scene& s) { s.enemies[0] = {{25.0f, 0.0f}, 0.0f, false, false}; }), "nobody attacks: no walk");
    Check(!Begins([](Scene& s) { s.enemies[0] = {{-9.0f, 0.0f}, 5.0f, true, false}; }), "... nor is in reach");
    Check(!Begins([](Scene& s) { s.f.enemyPlayer = false; }), "nor without an enemy player");
    Check(!Begins([](Scene& s) { s.f.canMove = false; }), "nor on held feet");
    Check(!Begins([](Scene& s) { s.f.ordered = true; }), "nor under an order");
    Check(!Begins([](Scene& s) { s.f.watched = FS::Watched::Spot; }), "nor from a named place");
    Check(!Begins([](Scene& s) { s.ways.clear(); }), "nor without a place");

    // (a), (d): each fact alone shuts the one place left
    auto const only = [](Change const& change)
    {
        return Begins(
            [&change](Scene& s)
            {
                s.ways.resize(1);
                change(s);
            });
    };
    Check(only([](Scene&) {}), "one place is enough");
    Check(!only([](Scene& s) { s.f.feet.patient.at = {-35.0f, 0.0f}; }), "a: out of the patient's reach");
    Check(!only([](Scene& s) { s.ways[0].patientSees = false; }), "a: out of the patient's sight");
    Check(!only([](Scene& s) { s.f.feet.target = {true, {-26.0f, 0.0f}, 30.0f}; }), "a: out of the target's reach");
    Check(!only(
              [](Scene& s)
              {
                  s.f.feet.target = {true, {20.0f, 0.0f}, 30.0f};
                  s.ways[0].targetSees = false;
              }),
          "a: out of the target's sight");
    Check(only([](Scene& s) { s.ways[0].targetSees = false; }), "without a target its sight is no matter");
    Check(!only([](Scene& s) { s.ways[0].floor = false; }), "d: off the floor");
    Check(!only([](Scene& s) { s.ways[0].shut = true; }), "d: shut ground");
    Check(!only([](Scene& s) { s.enemies.push_back({{9.0f, 0.0f}, 5.0f, true, false}); }), "d: a second one's reach");
    Check(!only([](Scene& s) { s.enemies.push_back({{8.0f, 5.0f}, 5.0f, true, false}); }), "d: ... beside the way");
    Check(only([](Scene& s) { s.enemies.push_back({{9.0f, 0.0f}, 5.0f, false, false}); }), "a shooter shuts nothing");
    Check(!only([](Scene& s) { s.enemies[0].at = {3.0f, 0.0f}; }), "d: nor through the one that reaches the bot");

    // What a place is worth
    auto const to = [](Change const& change)
    {
        Scene scene;
        change(scene);
        FS::Result const r = scene.Step();
        return r.hasEntry ? Point{r.entry.x, r.entry.y} : Point{};
    };
    Point const line = to([](Scene& s) { s.ways[0].shooters = 1; });
    Check(line.x > 0.0f && std::fabs(line.y) > 1.0f, "a place out of a shooter's line is worth a little distance");
    Point const edge = to(
        [](Scene& s)
        {
            s.ways.push_back(Scene::Free({5.6f, 1.0f}));
            s.ways.back().edge = true;
        });
    Check(Apart(edge, {5.6f, 1.0f}) < 0.01f, "... so is one round an edge");

    // (e): two places that mirror each other, a little noise on everything
    std::mt19937 engine(3);
    std::uniform_real_distribution<float> noise(-0.001f, 0.001f);
    bool same = true;
    for (int i = 0; i < 300; ++i)
        for (bool const turned : {false, true})
        {
            Scene scene;
            scene.ways[0].shut = true;
            scene.enemies[0].at = {-3.0f + noise(engine), noise(engine)};
            for (FF::Way& way : scene.ways)
                way.to = {way.to.x + noise(engine), way.to.y + noise(engine)};
            FS::State state;
            if (turned)
            {
                state.feet.direction = {1.0f, 0.0f};
                state.feet.directionMs = scene.f.nowMs - 200;
            }
            FS::Result const r = scene.Step(state);
            same = same && Apart({r.entry.x, r.entry.y}, scene.ways[1].to) < 0.01f;
        }
    Check(same, "e: of two equal places always the same one");

    // One step later
    auto const next = [&](Change const& change, std::uint32_t ms = 200)
    {
        Scene scene;
        scene.f.nowMs += ms;
        scene.f.at = {1.4f, 0.0f};
        scene.enemies[0].at = {-1.6f, 0.0f};
        scene.ways.clear();
        for (Point const way : FF::Fan(scene.f.at))
            scene.ways.push_back(Scene::Free(way));
        change(scene);
        return scene.Step(begun.state);
    };
    FS::Result const on = next([](Scene&) {});
    Check(!on.changed && on.hasEntry && on.ended == End::None, "b: it goes on to its place");
    Check(!next([](Scene& s) { s.enemies[0].at = {-1.6f, 3.0f}; }).changed, "b: ... though another is better by now");
    FS::Result const reached = next([](Scene& s) { s.f.at = {5.2f, 0.0f}; });
    Check(reached.ended == End::Reached && reached.changed && reached.hasEntry && reached.entry.x > 6.0f &&
              reached.state.sinceMs == begun.state.sinceMs,
          "there, it chooses the next one in the same step");
    auto const stops = [&](Change const& change, End end, char const* what, std::uint32_t ms = 200)
    {
        FS::Result const r = next(change, ms);
        Check(r.ended == end && r.state.stance != Stance::Feet && !r.hasEntry && !r.stopsReach, what);
    };
    stops([](Scene& s) { s.f.castWantedMs = 1500; }, End::Bar, "c: a cast that waits ends it");
    stops([](Scene& s) { s.f.casting = true; }, End::Bar, "c: ... and one that runs");
    stops([](Scene& s) { s.f.feet.needsBar = true; }, End::Needed, "a patient about to die ends it");
    stops([](Scene& s) { s.f.backSteps = true; }, End::Kites, "a back step ends it");
    stops([](Scene& s) { s.f.walksElse = true; }, End::Yields, "another's walk ends it");
    stops([](Scene& s) { s.f.mayWalk = false; }, End::Yields, "the key's end ends it");
    stops([](Scene& s) { s.f.watched = FS::Watched::Mate; }, End::Yields, "a named place ends it");
    stops([](Scene& s) { s.f.carried = true; }, End::Moved, "a throw ends it");
    stops([](Scene& s) { s.f.canMove = false; }, End::Held, "a hold ends it");
    stops([](Scene& s) { s.f.ordered = true; }, End::Order, "an order ends it");
    stops([](Scene& s) { s.f.enemyPlayer = false; }, End::Fight, "the fight's end ends it");
    auto const calm = [](Scene& s) { s.enemies[0] = {{-20.0f, 0.0f}, 5.0f, true, false}; };
    Check(next(calm).state.stance == Stance::Feet, "a moment without an attacker does not end it");
    stops(calm, End::Calm, "... a longer one does", FF::CALM_MS + 200);
    auto const lost = [](Scene& s)
    {
        s.f.feet.held.patientSees = false;
        s.ways.clear();
    };
    stops(lost, End::Spoiled, "a: a place that lost the patient's sight is over");
    FS::Result const other = next([](Scene& s) { s.f.feet.held.shut = true; });
    Check(other.ended == End::Spoiled && other.state.stance == Stance::Feet && other.changed, "d: a shut one too");

    // A bot that does not get on gives the place up, and what lies beside it
    FS::Result const stuck = next(
        [](Scene& s)
        {
            s.f.at = {};
            s.enemies[0].at = {-3.0f, 0.0f};
            s.ways = Scene().ways;
        },
        3000);
    Check(stuck.ended == End::Spoiled && stuck.state.stance == Stance::Feet && stuck.entry.y != 0.0f,
          "a place it does not get to is given up for another");

    // (b): back only if nothing else serves
    auto const turned = [&](bool side)
    {
        return next(
            [side](Scene& s)
            {
                // An enemy steps into the way; straight back is the farthest from both
                s.enemies[0].at = {4.4f, 0.0f};
                for (std::size_t i = 0; i < s.ways.size(); ++i)
                    s.ways[i].shut = i != 6 && !(side && i == 3);
            });
    };
    Check(turned(true).entry.y > 5.0f, "b: it turns aside before it turns back");
    Check(turned(false).hasEntry && turned(false).entry.x < 0.0f, "b: ... and back when nothing else is left");

    // (c): it stands until the cast begins, and walks on after it
    Scene waits;
    waits.f.castWantedMs = 1500;
    FS::Result r = waits.Step(begun.state);
    Check(r.state.why == Why::Bar && r.state.stance == Stance::Open, "c: it stands for the cast");
    r = waits.Step(r.state);
    Check(r.state.why == Why::Bar && !r.hasEntry && !r.changed, "c: ... for as long as that waits");
    waits.f.castWantedMs = 0;
    waits.f.casting = true;
    r = waits.Step(r.state);
    Check(!r.hasEntry, "c: ... and under it");
    waits.f.casting = false;
    Check(waits.Step(r.state).state.stance == Stance::Feet, "c: then the walk goes on");

    // Before it: a hide from a cast. Behind it: near cover
    auto const cast = [](Scene& s, std::uint32_t leftMs)
    {
        s.f.mayHide = s.f.exitKnown = true;
        s.f.cast = {7, 5, 2000, leftMs, false, false, true, s.f.nowMs - 100};
        s.f.exit.found = true;
        s.f.exit.at = {0.0f, 3.0f};
        s.f.exit.edge = 3.0f;
    };
    Check(next([&](Scene& s) { cast(s, 700); }).state.stance == Stance::Behind, "a hide goes before the walk");
    Check(!Begins([&](Scene& s) { cast(s, 1500); }), "nor does it begin while a hide is planned");
    Scene near;
    near.f.budget = 6.0f;
    near.f.watched = FS::Watched::Patient;
    near.f.anchorId = 1;
    near.f.mainEnemy = 2;
    near.f.searched = true;
    near.f.here.place.found = true;
    near.f.here.exitYards = 3.0f;
    near.f.mayWalk = false;
    r = near.Step();
    Check(r.state.stance == Stance::Near, "without the walk: near cover as before");
    near.f.mayWalk = true;
    r = near.Step(r.state);
    Check(r.state.stance == Stance::Feet && r.ended == End::Walks, "the walk ends near cover");
    near.f.castWantedMs = 1500;
    r = near.Step(r.state);
    Check(r.state.stance == Stance::Open && !r.hasEntry, "c: near cover does not walk in the cast's place");
    near.f.castWantedMs = 0;
    near.enemies.clear();
    Check(near.Step(r.state).state.stance == Stance::Near, "in calm it has the bot again");

    // The list of enemies
    std::array<FS::Foe, 4> foes{};
    foes[0] = {1, 3.0f, FightPlaceRules::Style::Melee, true, {3.0f, 0.0f}, 5.0f};
    foes[2] = {2, 9.0f, FightPlaceRules::Style::Range, false, {9.0f, 0.0f}};
    std::array<FF::Enemy, 4> enemies{};
    std::array<FightCoverRules::Threat, 4> threats{};
    Check(FS::EnemiesOf(foes, enemies) == 2 && enemies[0].melee && enemies[0].attacks && enemies[0].reach == 5.0f &&
              !enemies[1].melee && !enemies[1].attacks,
          "the walk knows the melee enemy that is after the bot");
    foes[3] = {3, 4.0f, FightPlaceRules::Style::Close, true, {4.0f, 0.0f}, 5.0f};
    bool const close = FS::EnemiesOf(foes, enemies) == 3 && enemies[2].melee;
    foes[3].yards = 9.0f;
    Check(close && FS::EnemiesOf(foes, enemies) == 3 && !enemies[2].melee, "one that fights either way by its reach");
    foes[3] = {};
    Check(FS::ThreatsOf(foes, 0, threats) == 1 && !threats[0].melee, "... which near cover still leaves out");
    Check(!std::strcmp(FS::WordOf(Stance::Feet), "feet") && !std::strcmp(FS::WordOf(End::Walks), "walks") &&
              !std::strcmp(FS::WordOf(End::Went), "cast") && !std::strcmp(FS::WordOf(Why::Bar), "bar") &&
              !std::strcmp(FS::WordOf(Why::Returns), "returns"),
          "the words keep their order");
}

// ---- A floor ----

struct Pillar
{
    Point at;
    float edge = 0.0f;  // the mesh's; the wall lies half a yard inside
    FC::Ring ring;
};

FC::Ring RingAt(Point middle, float radius)
{
    std::vector<FC::Cell> line;
    for (int i = 0; i < 24; ++i)
    {
        float const turn = -SR::TWO_PI * static_cast<float>(i) / 24.0f;
        line.push_back({middle.x + radius * std::cos(turn), middle.y + radius * std::sin(turn), 0.0f});
    }
    return FC::RingOf(line);
}

// The least distance of a point from a straight way, by small steps
float Least(Point p, Point a, Point b)
{
    int const parts = 1 + static_cast<int>(Apart(a, b) / 0.1f);
    float least = Apart(p, a);
    for (int i = 1; i <= parts; ++i)
    {
        float const t = static_cast<float>(i) / static_cast<float>(parts);
        least = std::min(least, Apart(p, {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}));
    }
    return least;
}

struct Floor
{
    float radius = 40.0f;
    std::vector<Pillar> pillars;
    std::vector<FightCoverRules::Circle> shut;

    static float Near(Point p, Point a, Point b) { return SR::SegmentMin(SR::Sub(a, p), SR::Sub(b, p)); }
    bool Sees(Point a, Point b) const
    {
        return std::none_of(pillars.begin(), pillars.end(),
                            [&](Pillar const& pillar) { return Near(pillar.at, a, b) < pillar.edge - 0.5f; });
    }
    bool Carries(Point a, Point b) const
    {
        return Apart(b, {}) <= radius && std::none_of(pillars.begin(), pillars.end(), [&](Pillar const& pillar)
                                                      { return Near(pillar.at, a, b) < pillar.edge; });
    }
    bool Shut(Point a, Point b) const
    {
        return std::any_of(shut.begin(), shut.end(), [&](FightCoverRules::Circle const& circle)
                           { return Apart(a, circle.at) >= circle.radius && Near(circle.at, a, b) < circle.radius; });
    }
    Point Inside(Point p) const
    {
        if (float const off = Apart(p, {}); off > radius)
            p = SR::Scale(p, radius / off);
        for (Pillar const& pillar : pillars)
            if (float const off = Apart(p, pillar.at); off < pillar.edge)
                p = SR::Add(pillar.at, SR::Scale(SR::Sub(p, pillar.at), (pillar.edge + 0.01f) / std::max(0.01f, off)));
        return p;
    }
};

// ---- The search ----

struct Counts
{
    long steps = 0;
    long walked = 0;
    long places = 0;
    long spoiled = 0;
    long back = 0;
    long casts = 0;
};

struct World
{
    static constexpr float STEP = SR::STEP_SECONDS;

    std::mt19937 engine;
    Floor floor;
    Point bot;
    Point patient;
    Point target;
    std::vector<FF::Enemy> enemies;
    std::vector<Point> goals;
    std::vector<FF::Way> ways;
    FS::Facts f;
    FS::State state;
    std::uint32_t attackedMs = 0;
    Point direction;
    std::uint32_t directionMs = 0;
    int casting = 0;
    int held = 0;
    int stuck = 0;
    bool hasPatient = true;
    bool hasTarget = true;
    Counts& counts;

    World(std::uint32_t seed, Counts& sum) : engine(seed), counts(sum)
    {
        floor.radius = In(15.0f, 45.0f);
        for (int i = Below(4); i > 0; --i)
        {
            Pillar pillar{Spot(0.8f), In(2.6f, 5.8f), {}};
            bool const free = std::none_of(floor.pillars.begin(), floor.pillars.end(), [&](Pillar const& other)
                                           { return Apart(other.at, pillar.at) < other.edge + pillar.edge + 3.0f; });
            if (!free)
                continue;
            pillar.ring = RingAt(pillar.at, pillar.edge);
            floor.pillars.push_back(pillar);
        }
        for (int i = Below(3); i > 0; --i)
            floor.shut.push_back({Spot(1.0f), In(3.0f, 8.0f)});
        bot = floor.Inside(Spot(0.9f));
        patient = floor.Inside(Spot(0.9f));
        target = floor.Inside(Spot(0.9f));
        for (int i = 1 + Below(4); i > 0; --i)
        {
            bool const melee = Chance(0.6f);
            enemies.push_back({floor.Inside(Spot(0.9f)), melee ? In(3.0f, 6.0f) : 0.0f, melee, Chance(0.6f)});
            goals.push_back(Spot(0.9f));
        }
        hasPatient = Chance(0.7f);
        hasTarget = !hasPatient || Chance(0.3f);
        f.nowMs = 10000;
        f.steers = f.enemyPlayer = true;
        f.mayWalk = Chance(0.95f);
        f.role = hasPatient ? FightPlaceRules::Role::Healer : FightPlaceRules::Role::Ranged;
        f.speed = Chance(0.2f) ? 3.5f : 7.0f;
        f.feet.patient.reach = Chance(0.3f) ? 20.0f : 40.0f;
        f.feet.target.reach = In(20.0f, 36.0f);
        if (Chance(0.3f))
        {
            f.budget = 6.0f;
            f.watched = FS::Watched::Patient;
            f.anchorId = 1;
            f.mainEnemy = 2;
            f.searched = true;
            f.here.place.found = true;
            f.here.exitYards = 3.0f;
        }
    }

    float In(float low, float high) { return std::uniform_real_distribution<float>(low, high)(engine); }
    int Below(int count) { return std::uniform_int_distribution<int>(0, count - 1)(engine); }
    bool Chance(float share) { return In(0.0f, 1.0f) < share; }
    Point Spot(float share)
    {
        float const angle = In(0.0f, SR::TWO_PI);
        float const off = floor.radius * share * std::sqrt(In(0.0f, 1.0f));
        return {off * std::cos(angle), off * std::sin(angle)};
    }
    Point Toward(Point from, Point to, float speed) const
    {
        float const apart = Apart(from, to);
        float const yards = std::min(apart, speed * STEP);
        return apart < 0.01f ? from : floor.Inside(SR::Add(from, SR::Scale(SR::Sub(to, from), yards / apart)));
    }

    void Others()
    {
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            FF::Enemy& enemy = enemies[i];
            if (Chance(0.02f))
                enemy.attacks = !enemy.attacks;
            if (Chance(0.02f))
                goals[i] = Spot(0.9f);
            bool const there = Apart(enemy.at, bot) < 2.0f;
            if (enemy.melee && enemy.attacks && there)
                continue;
            enemy.at = Toward(enemy.at, enemy.melee && enemy.attacks ? bot : goals[i], 7.0f);
        }
        if (Chance(0.5f))
            patient = Toward(patient, goals[0], 7.0f);
        if (Chance(0.3f))
            target = Toward(target, goals.back(), 7.0f);
    }

    // What the map would say of the way to a place
    FF::Way Look(Point to, bool edge) const
    {
        FF::Way way;
        way.to = to;
        way.floor = floor.Carries(bot, to);
        way.shut = floor.Shut(bot, to);
        way.patientSees = floor.Sees(to, patient);
        way.targetSees = floor.Sees(to, target);
        for (FF::Enemy const& enemy : enemies)
            way.shooters += !enemy.melee && enemy.attacks && floor.Sees(to, enemy.at);
        way.edge = edge;
        return way;
    }

    // Invariants (a) and (d) of one way, without the rule; `spare` more than the rule asks: a place nobody may refuse
    bool Good(Point to, bool spare) const
    {
        float const less = spare ? FF::REACH_SPARE_YARDS + 0.1f : -0.01f;
        float const blade = spare ? FF::BLADE_SPARE_YARDS + 0.1f : -0.1f;
        if (!floor.Carries(bot, to) || floor.Shut(bot, to))
            return false;
        if (hasPatient && (!floor.Sees(to, patient) || Apart(to, patient) > f.feet.patient.reach - less))
            return false;
        if (hasTarget && (!floor.Sees(to, target) || Apart(to, target) > f.feet.target.reach - less))
            return false;
        return std::all_of(enemies.begin(), enemies.end(),
                           [&](FF::Enemy const& enemy)
                           {
                               float const now = Apart(enemy.at, bot);
                               float const least = Least(enemy.at, bot, to);
                               if (!enemy.melee)
                                   return true;
                               if (now <= enemy.reach)
                                   return least >= now - FF::PASS_YARDS - (spare ? -0.1f : 0.1f);
                               return least >= enemy.reach + blade;
                           });
    }

    float Cosine(Point to) const
    {
        float const length = Apart(bot, to);
        return ((to.x - bot.x) * direction.x + (to.y - bot.y) * direction.y) / std::max(0.01f, length);
    }

    void Read()
    {
        f.nowMs += 200;
        f.at = bot;
        f.here.place.at = bot;
        f.feet.patient.known = hasPatient;
        f.feet.patient.at = patient;
        f.feet.target.known = hasTarget;
        f.feet.target.at = target;
        f.ordered = Chance(0.002f);
        f.walksElse = Chance(0.01f);
        f.backSteps = Chance(0.01f);
        f.carried = Chance(0.005f);
        f.feet.needsBar = Chance(0.01f);
        held = held ? held - 1 : Chance(0.005f) ? 15 : 0;
        stuck = stuck ? stuck - 1 : Chance(0.003f) ? 25 : 0;
        f.canMove = !held;
        casting = std::max(0, casting - 1);
        f.casting = casting > 0;
        if (f.casting)
            f.castWantedMs = 0;
        else if (Chance(0.03f))
            f.castWantedMs = 1500;
        f.feet.enemies = enemies;
        f.feet.ways = {};
        if (state.stance == Stance::Feet)
            f.feet.held = Look(state.place.at, false);
        if (!FS::AsksWays(f, state))
            return;
        ways.clear();
        for (Point const to : FF::Fan(bot))
            ways.push_back(Look(to, false));
        for (Pillar const& pillar : floor.pillars)
            if (ways.size() < FF::WAYS_MAX && !pillar.ring.at.empty())
                if (FF::Edge const edge = FF::RoundEdge(pillar.ring, bot, enemies[0].at); edge.found)
                    ways.push_back(Look(edge.to, true));
        f.feet.ways = ways;
    }

    void Step()
    {
        Others();
        Read();
        FS::Result const r = FS::Step(f, state);
        bool const walks = r.state.stance == Stance::Feet;
        bool const walked = state.stance == Stance::Feet;
        Point const place = r.state.place.at;
        bool const attacked =
            std::any_of(enemies.begin(), enemies.end(), [&](FF::Enemy const& enemy)
                        { return enemy.attacks || (enemy.melee && Apart(enemy.at, bot) <= enemy.reach); });
        bool const owned = f.ordered || f.walksElse || f.backSteps || f.carried || held || !f.mayWalk;
        bool const bar = f.castWantedMs || f.casting;
        if (attacked)
            attackedMs = f.nowMs;
        ++counts.steps;
        counts.walked += walks;
        Check(!walks || (r.hasEntry && r.stopsReach), "the walk has its entry and stops the reach");
        Check(!walks || !owned, "no walk beside another owner of the feet");
        Check(!walks || !f.feet.needsBar, "no walk while the patient needs the cast");
        Check(!walks || (attackedMs && f.nowMs - attackedMs <= FF::CALM_MS), "no walk in calm");
        Check(!walks || !bar, "c: no walk while a cast waits or runs");
        Check(!(walked && bar) || !r.hasEntry, "c: nothing else walks in its place");
        Check(!walks || Good(place, false), "a, d: every place walked to serves");
        bool const chosen = walks && (!walked || Apart(place, state.place.at) > 0.0f);
        Check(!(walks && walked) || chosen == r.changed, "a new place is told");
        float const allowed = 2000.0f * state.place.walk / f.speed + static_cast<float>(FF::LATE_MS);
        bool const late = walked && static_cast<float>(f.nowMs - state.placedMs) >= allowed;
        Check(!(walks && walked) || chosen || !late, "no place is walked to for ever");
        Check(!(walked && chosen) || Apart(bot, state.place.at) <= FF::REACHED_YARDS + 0.01f || late ||
                  !Good(state.place.at, false) || r.ended == End::Spoiled,
              "b: a place is kept until it is reached or spoiled");
        Check(!(walked && walks && r.ended == End::Spoiled) || late || !Good(state.place.at, true),
              "b: no good place is called spoiled");
        auto const out = [&](Point to)
        {
            return r.state.feet.failedMs && f.nowMs - r.state.feet.failedMs < FF::FAILED_MS &&
                   Apart(to, r.state.feet.failed) <= FF::FAILED_YARDS + 0.01f;
        };
        auto const open = [&](FF::Way const& way) { return !out(way.to) && Good(way.to, true); };
        bool const may = f.nowMs > r.state.restUntilMs && !owned && !bar && !f.feet.needsBar && attacked;
        if (may && !walks && !f.feet.ways.empty())
            Check(std::none_of(ways.begin(), ways.end(), open), "an attacked bot walks when a place serves");
        if (may && !walks && f.feet.ways.empty())
            Check(false, "the places are asked for when the walk needs them");
        bool const known = directionMs && f.nowMs - directionMs <= FF::KNOWN_MS;
        if (chosen && known && Cosine(place) < FF::BACK_COSINE - 0.01f)
        {
            ++counts.back;
            Check(std::none_of(ways.begin(), ways.end(), [&](FF::Way const& way)
                               { return Cosine(way.to) >= FF::BACK_COSINE + 0.01f && open(way); }),
                  "b: it turns back only if nothing else serves");
        }
        // The order of the enemies is no reason
        std::vector<FF::Enemy> turned(enemies.rbegin(), enemies.rend());
        f.feet.enemies = turned;
        FS::Result const again = FS::Step(f, state);
        f.feet.enemies = enemies;
        Check(again.state.stance == r.state.stance && Apart(again.state.place.at, place) == 0.0f,
              "e: the same place whatever the enemies' order");

        counts.places += chosen;
        counts.spoiled += walked && r.ended == End::Spoiled;
        if (chosen)
            direction = SR::Scale(SR::Sub(place, bot), 1.0f / std::max(0.01f, Apart(bot, place)));
        if (walks)
            directionMs = f.nowMs;
        state = r.state;
        if (r.hasEntry && !stuck)
            bot = Toward(bot, {r.entry.x, r.entry.y}, f.speed);
        else if (f.castWantedMs && !f.casting)
        {
            casting = 7;
            ++counts.casts;
        }
    }
};

Counts Search(std::uint32_t floors, int steps)
{
    Counts counts;
    for (std::uint32_t seed = 1; seed <= floors; ++seed)
    {
        World world(seed, counts);
        for (int i = 0; i < steps; ++i)
            world.Step();
    }
    return counts;
}

void Edges()
{
    FC::Ring const ring = RingAt({}, 5.0f);
    FF::Edge const edge = FF::RoundEdge(ring, {7.0f, 0.0f}, {9.0f, 4.0f});
    Check(edge.found && edge.to.y < -1.0f && Apart(edge.to, {}) > 5.0f && Apart(edge.to, {}) < 6.0f,
          "round an edge it goes away from the enemy");
    Check(!FF::RoundEdge(ring, {5.5f, 0.0f}, {-5.5f, 0.0f}).found, "opposite the enemy there is nothing to gain");
    Check(!FF::RoundEdge(ring, {30.0f, 0.0f}, {33.0f, 0.0f}).found, "a far edge is none");
    Check(!FF::RoundEdge({}, {}, {}).found, "no obstacle, no edge");
}

// Looking at few places finds the same one as looking at all of them
void Looks(int worlds)
{
    std::mt19937 engine(7);
    auto const in = [&engine](float least, float most)
    { return std::uniform_real_distribution<float>(least, most)(engine); };
    long asked = 0;
    long chosen = 0;
    for (int w = 0; w < worlds; ++w)
    {
        std::vector<FF::Enemy> enemies;
        for (int i = 0; i < 3; ++i)
            enemies.push_back({{in(-20, 20), in(-20, 20)}, 5.0f, in(0, 1) < 0.6f, in(0, 1) < 0.7f});
        FF::Facts f;
        f.enemies = enemies;
        f.patient = {true, {in(-30, 30), in(-30, 30)}, 40.0f};
        FF::State state;
        if (in(0, 1) < 0.7f)
        {
            float const angle = in(0.0f, SR::TWO_PI);
            state.direction = {std::cos(angle), std::sin(angle)};
            state.directionMs = 9900;
        }
        std::vector<FF::Way> all;
        for (Point const to : FF::Fan({}))
        {
            FF::Way way;
            way.to = to;
            way.shut = in(0, 1) < 0.1f;
            way.floor = in(0, 1) < 0.8f;
            way.patientSees = in(0, 1) < 0.8f;
            way.targetSees = true;
            way.shooters = static_cast<std::uint8_t>(in(0.0f, 2.99f));
            all.push_back(way);
        }
        int const most = w % 4 ? 12 : 2;
        int looks = 0;
        std::vector<FF::Way> ways = all;
        FF::Facts lazy = f;
        asked += static_cast<long>(FF::Ahead(lazy, ways, state, {}, 10000,
                                             [&](FF::Way& way)
                                             {
                                                 if (looks++ == most)
                                                     return false;
                                                 way = all[static_cast<std::size_t>(&way - ways.data())];
                                                 return true;
                                             }));
        f.ways = all;
        FF::Way const* const right = FF::Choose(f, state, {}, 10000);
        FF::Way const* const found = FF::Choose(lazy, state, {}, 10000);
        if (found)
        {
            ++chosen;
            FF::Way const& real = all[static_cast<std::size_t>(found - ways.data())];
            Check(real.floor && !real.shut && real.patientSees, "a, d: a place chosen was looked at and serves");
        }
        if (most < 12)
            continue;
        Check(!right == !found, "a few looks find a place exactly where there is one");
        if (right && found)
            Check(std::fabs(FF::Worth(f, *right, {}) - 2.0f * (1.0f - FF::TurnCosine(state, {}, right->to, 10000)) -
                            FF::Worth(f, all[static_cast<std::size_t>(found - ways.data())], {}) +
                            2.0f * (1.0f - FF::TurnCosine(state, {}, found->to, 10000))) <= 2.0f * FF::EQUAL_YARDS,
                  "... and the best one");
    }
    if (!quiet)
        std::printf("looks: %ld places looked at in %d choices, %ld found one\n", asked, worlds, chosen);
}

void Skill()
{
    FF::Attack attack;
    Check(!FF::Note(attack, false, 1000) && !FF::Ready(attack, 0, 0, 0, 1000), "no attack, no walk");
    Check(FF::Note(attack, true, 2000) && !FF::Note(attack, true, 2100), "an attack begins once");
    Check(!FF::Note(attack, false, 3000) && !FF::Note(attack, true, 2100 + FF::ATTACK_GAP_MS - 1),
          "a short calm ends no attack");
    Check(FF::Note(attack, true, 2100 + 2 * FF::ATTACK_GAP_MS), "after a long one another begins");
    FF::Attack held{1000, 1000, 1000};
    int thoughts = 0;
    for (std::uint32_t ms = 1100; ms <= 1000 + 2 * FF::ATTACK_LONG_MS; ms += 100)
        thoughts += FF::Note(held, true, ms);
    Check(thoughts == 2 && held.sinceMs == 1000, "a long attack is one, thought over anew from time to time");
    FF::Attack const seen{5000, 5000, 5000};
    Check(FF::Ready(seen, 0, 0, 0, 5000), "full ability begins at once");
    Check(!FF::Ready(seen, 0, 400, 99, 5399) && FF::Ready(seen, 0, 400, 99, 5400), "the best begins once it notices");
    Check(!FF::Ready(seen, 0, 400, 1, 5799) && FF::Ready(seen, 0, 400, 1, 5800), "the lowest Foresight twice as late");
    Check(!FF::Ready(seen, 6000, 0, 0, 6000 + FF::SETTLE_MS - 1) && FF::Ready(seen, 6000, 0, 0, 6000 + FF::SETTLE_MS),
          "no walk begins right after a cast");
}

void Prove(bool full)
{
    Looks(full ? 20000 : 500);
    Skill();
    Forced();
    Edges();
    Counts const counts = Search(full ? 1500 : 60, 200);
    if (!full)
        return;
    std::printf(
        "search: %ld steps, %ld on the walk, %ld places, %ld spoiled, %ld turns back, %ld casts, counterexamples: "
        "%ld\n",
        counts.steps, counts.walked, counts.places, counts.spoiled, counts.back, counts.casts, failed);
    Check(counts.steps >= 100000 && counts.walked > counts.steps / 10 && counts.casts > 100,
          "the search walks, and long enough");
}
}  // namespace

int main()
{
    Prove(true);
    long const good = passed;
    long const bad = failed;
    for (auto const& [what, count] : broken)
        std::printf("broken %ld times: %s\n", count, what.c_str());
    quiet = true;
    int missed = 0;
    for (int m = 1; m <= static_cast<int>(FF::Mutant::WalksAtOnce); ++m)
    {
        FF::mutant = static_cast<FF::Mutant>(m);
        failed = 0;
        broken.clear();
        Prove(false);
        std::printf("mutant %d: %ld failures, first \"%s\"\n", m, failed,
                    broken.empty() ? "" : broken.begin()->first.c_str());
        missed += !failed;
    }
    std::printf("mutants missed: %d\n", missed);
    std::printf("free-feet: %ld passed, %ld failed\n", good, bad);
    return bad || missed ? 1 : 0;
}
