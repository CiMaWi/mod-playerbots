/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Circling (src/Ai/Steering/FightCircleRules.h and the stance Circle of FightStandRules.h; positioning INTERFACE.md
// section 1.18, VP21). Four parts:
// - drawn floors: which closed lines become rings, and that a ring lies outside its obstacle;
// - the begin's conditions and each end as drawn facts;
// - random fact streams against the stance's invariants;
// - a chase on a ring: the rule and SteeringRules::Decide move the bot in 0.2 s steps round a pillar, an equally fast
//   chaser takes the shortest way or feints. The bot knows of it only what it saw, a reaction ago. Printed beside a bot
//   that stands and one that would know the chaser's true place.
// Then wrong rules, each caught.

#define FIGHT_STAND_RULES_MUTANTS
#define FIGHT_CIRCLE_RULES_MUTANTS

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

#include "FightCircleRules.h"
#include "FightStandRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace FC = FightCircleRules;
namespace FS = FightStandRules;
namespace SR = SteeringRules;
using FS::End;
using FS::Stance;
using SR::Point;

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

// ---- Floors ----

// A closed line of `corners` corners; the floor inside it (a border) or outside it (an obstacle), always to the left
void Draw(std::vector<FC::Wall>& walls, Point middle, float radius, int corners, bool border, float gap = 0.0f)
{
    auto const at = [&](int i)
    {
        float const turn = SR::TWO_PI * static_cast<float>(border ? i : -i) / static_cast<float>(corners);
        return FC::Cell{middle.x + radius * std::cos(turn), middle.y + radius * std::sin(turn), 5.0f};
    };
    for (int i = 0; i < corners; ++i)
    {
        FC::Wall wall{at(i), at(i + 1)};
        wall.a.x += gap;
        walls.push_back(wall);
    }
}

std::vector<FC::Ring> Rings(std::vector<FC::Wall> const& walls, std::size_t links = 7)
{
    FC::Search search;
    search.walls = walls;
    for (int step = 0; step < 10000; ++step)
        if (FC::Trace(search, links))
            return search.rings;
    Check(false, "the chaining ends");
    return {};
}

void Floors()
{
    std::vector<FC::Wall> walls;
    Draw(walls, {0.0f, 0.0f}, 40.0f, 60, true);
    Draw(walls, {10.0f, 0.0f}, 5.8f, 12, false, 0.3f);  // a tile's corners a little apart
    Draw(walls, {-15.0f, 0.0f}, 4.2f, 9, false);
    Draw(walls, {0.0f, 20.0f}, 1.5f, 8, false);  // a stone
    Draw(walls, {0.0f, -18.0f}, 9.0f, 20, false);
    Draw(walls, {60.0f, 0.0f}, 5.0f, 14, true);  // a floor of the right size
    // An open line: its end finds nothing
    walls.push_back({{25.0f, 25.0f, 5.0f}, {27.0f, 25.0f, 5.0f}});
    std::mt19937 engine(5);
    std::shuffle(walls.begin(), walls.end(), engine);
    std::vector<FC::Ring> const rings = Rings(walls);
    Check(rings.size() == 2,
          "the two obstacles of 15 to 38 yd become rings, the border, a floor, a stone and a tomb no");
    for (FC::Ring const& ring : rings)
    {
        float const radius = ring.middle.x > 0.0f ? 5.8f : 4.2f;
        bool outside = true;
        for (std::size_t i = 0; i < ring.at.size(); ++i)
        {
            float const off = FC::Yards({ring.at[i].x, ring.at[i].y}, ring.middle) - radius;
            outside = outside && off > 0.0f && off < 0.9f;
            outside = outside && ring.Nearest({ring.at[i].x, ring.at[i].y}) == i;
        }
        Check(outside, "a ring lies half a yard outside its obstacle");
        Check(ring.at.size() < 90, "a ring has fewer than 90 points");
    }
}

FC::Ring RingAt(float radius)
{
    std::vector<FC::Wall> walls;
    Draw(walls, {0.0f, 0.0f}, radius, 24, false);
    std::vector<FC::Ring> const rings = Rings(walls);
    return rings.empty() ? FC::Ring{} : rings.front();
}

// ---- Facts ----

// The bot at the ring's place `bot`, the chaser `share` of the way round from it, in sight
FS::Facts Begins(FC::Ring const& ring, float share = 0.35f)
{
    FS::Facts f;
    f.nowMs = 10000;
    f.steers = f.enemyPlayer = true;
    f.role = FightPlaceRules::Role::Healer;
    f.at = {ring.at[0].x, ring.at[0].y};
    f.speed = 7.0f;
    f.mayCircle = f.ringClear = true;
    f.ring = &ring;
    FC::Cell const at = ring.On(share * ring.round);
    f.chaser.id = 1;
    f.chaser.inSight = f.chaser.after = true;
    f.chaser.at = {at.x, at.y};
    f.chaser.yards = FC::Yards(f.at, f.chaser.at);
    f.chaser.speed = 7.0f;
    f.chaser.reach = 5.0f;
    return f;
}

void Forced()
{
    FC::Ring const ring = RingAt(5.8f);
    auto const begins = [&](std::function<void(FS::Facts&)> const& change, FS::State state = {})
    {
        FS::Facts f = Begins(ring);
        change(f);
        return FS::Step(f, state).state.stance == Stance::Circle;
    };
    Check(begins([](FS::Facts&) {}), "it begins with the chaser a third of the way round");
    Check(begins([](FS::Facts& f) { f.role = FightPlaceRules::Role::Ranged; }), "a ranged bot too");
    Check(!begins([](FS::Facts& f) { f.role = FightPlaceRules::Role::Melee; }), "a melee bot does not");
    Check(!begins([](FS::Facts& f) { f.mayCircle = false; }), "without the key nothing begins");
    Check(!begins([](FS::Facts& f) { f.ring = nullptr; }), "without an obstacle nothing begins");
    Check(!begins([](FS::Facts& f) { f.ringClear = false; }), "a ring out of reach is none");
    Check(!begins([](FS::Facts& f) { f.chaser.after = false; }), "nor for an enemy after another");
    Check(!begins([](FS::Facts& f) { f.chaser.alone = false; }), "nor before two");
    Check(!begins([](FS::Facts& f) { f.chaser.slowed = true; }), "nor before a slowed one");
    Check(!begins([](FS::Facts& f) { f.chaser.speed = 0.0f; }), "nor before a held one");
    Check(!begins([](FS::Facts& f) { f.chaser.faster = true; }), "nor before a faster one");
    Check(!begins([](FS::Facts& f) { f.healsFirst = true; }), "nor while a mate needs a heal");
    Check(!begins([](FS::Facts& f) { f.ownPct = 40.0f; }), "nor while the healer itself does");
    Check(begins(
              [](FS::Facts& f)
              {
                  f.ownPct = 40.0f;
                  f.role = FightPlaceRules::Role::Ranged;
              }),
          "a ranged bot has no heal to give");
    auto const open = [&](float yards)
    {
        return begins(
            [yards](FS::Facts& f)
            {
                f.chaser.at = {f.at.x + yards, f.at.y};
                f.chaser.yards = yards;
            });
    };
    Check(open(14.0f) && !open(9.0f), "from the open the chaser has to be 12 yd off");
    Check(!begins([](FS::Facts& f) { f.casting = true; }), "nor under an own cast");
    Check(!begins([](FS::Facts& f) { f.ordered = true; }), "nor under an order");
    Check(!begins([](FS::Facts& f) { f.chaser.inSight = false; }), "a chaser never seen is not known");
    FS::Facts near = Begins(ring, 0.1f);
    Check(FS::Step(near, {}).state.stance != Stance::Circle, "a tenth of the way round is no lead");
    // Close by across a small obstacle: in its strike, though the way round would do for one out of sight
    FC::Ring const small = RingAt(2.6f);
    FS::Facts strike = Begins(small, 0.27f);
    FS::Result const seen = FS::Step(strike, {});
    Check(strike.chaser.yards < strike.chaser.reach && seen.state.stance != Stance::Circle, "nor in its strike");
    strike.nowMs += 200;
    strike.chaser.looked = strike.chaser.inSight = false;
    FS::Result const unlooked = FS::Step(strike, seen.state);
    Check(unlooked.state.stance != Stance::Circle, "nor in a step that did not look for it");
    Check(unlooked.state.chased.seenMs == seen.state.chased.seenMs && seen.state.chased.seenMs,
          "... which forgets nothing");
    near.circlesAll = true;
    FS::Result const under = FS::Step(near, {});
    Check(under.state.stance == Stance::Circle && under.state.why == FS::Why::Reach, "circleall begins under strikes");

    FS::Facts const f = Begins(ring);
    FS::Result const first = FS::Step(f, {});
    Check(first.hasEntry && first.entry.close && first.stopsReach && first.changed, "its entry is a close within");
    float const before = FC::Yards(f.at, f.chaser.at);
    Check(FC::Yards({first.entry.x, first.entry.y}, f.chaser.at) > before, "it leads away from the chaser");
    // One step later
    auto const next = [&](std::function<void(FS::Facts&)> const& change, std::uint32_t ms = 200)
    {
        FS::Facts later = f;
        later.nowMs += ms;
        change(later);
        return FS::Step(later, first.state);
    };
    auto const ends =
        [&](std::function<void(FS::Facts&)> const& change, End end, char const* what, std::uint32_t ms = 200)
    {
        FS::Result const r = next(change, ms);
        Check(r.ended == end && r.state.stance != Stance::Circle && r.state.circleRestMs && !r.hasEntry, what);
    };
    Check(next([](FS::Facts&) {}).ended == End::None, "it goes on");
    ends([](FS::Facts& l) { l.chaser.slowed = true; }, End::Slowed, "it ends with the slow");
    ends([](FS::Facts& l) { l.chaser.speed = 0.0f; }, End::Held, "... the hold");
    ends([](FS::Facts& l) { l.chaser = {}; }, End::Gone, "... the chaser's death");
    ends([](FS::Facts& l) { l.chaser.alone = false; }, End::Crowd, "... a second chaser");
    ends([](FS::Facts& l) { l.healsFirst = true; }, End::Needed, "... a mate's need");
    ends([](FS::Facts& l) { l.ringShut = true; }, End::Shut, "... shut ground");
    ends([](FS::Facts& l) { l.at.x += 8.0f; }, End::Moved, "... a throw");
    ends([](FS::Facts&) {}, End::Long, "... 20 s", 20000);
    FS::Result const order = next([](FS::Facts& l) { l.ordered = true; });
    Check(order.ended == End::Order && !order.hasEntry && order.state.circleRestMs, "an order ends it");
    FS::Result const fight = next([](FS::Facts& l) { l.enemyPlayer = false; });
    Check(fight.ended == End::Fight && !fight.hasEntry && fight.state.circleRestMs, "... the fight's end");
    // After another: not at the first look
    FS::Facts other = f;
    other.chaser.after = false;
    FS::State state = first.state;
    End ended = End::None;
    std::uint32_t ms = 0;
    for (; ms < 3000 && ended == End::None; ms += 200)
    {
        other.nowMs += 200;
        FS::Result const r = FS::Step(other, state);
        state = r.state;
        ended = r.ended;
    }
    Check(ended == End::Other && ms > 400 && ms < 1200, "it ends when the chaser went after another for a while");
    // Struck twice
    FS::Facts hit = f;
    hit.chaser.yards = 3.0f;
    state = first.state;
    ended = End::None;
    for (ms = 0; ms < 6000 && ended == End::None; ms += 200)
    {
        hit.nowMs += 200;
        FS::Result const r = FS::Step(hit, state);
        state = r.state;
        ended = r.ended;
    }
    Check(ended == End::Struck && ms > 1400 && ms < 2000, "it ends at the second strike");
    // The rest
    hit = f;
    hit.nowMs += ms + 200;
    Check(FS::Step(hit, state).state.stance != Stance::Circle, "none begins soon after one");
    hit.nowMs += FS::AGAIN_MS;
    Check(FS::Step(hit, state).state.stance == Stance::Circle, "... and one later does");
    // What the bot does not see it does not read
    FS::Facts unseen = f;
    unseen.nowMs += 200;
    unseen.chaser.inSight = false;
    FS::Result const a = FS::Step(unseen, first.state);
    unseen.chaser.at = {f.at.x, f.at.y};
    unseen.chaser.yards = 0.0f;
    FS::Result const b = FS::Step(unseen, first.state);
    Check(a.entry.x == b.entry.x && a.entry.y == b.entry.y && a.castMs == b.castMs, "the hidden place is not read");
    // The front: the chaser stands ahead of the walk
    FS::Facts front = f;
    front.nowMs += 200;
    FC::Cell const ahead = ring.On(first.state.turn * 0.3f * ring.round);
    front.chaser.at = {ahead.x, ahead.y};
    front.chaser.yards = FC::Yards(front.at, front.chaser.at);
    Check(FS::Step(front, first.state).state.turn == -first.state.turn, "it turns round when the chaser comes ahead");
    // Casts
    FS::Facts far = Begins(ring, 0.5f);
    FS::Result const opposite = FS::Step(far, {});
    float const strikeMs = (0.5f * ring.round - 5.0f) / 7.0f * 1000.0f;
    Check(opposite.castMs > 1000 && static_cast<float>(opposite.castMs) < strikeMs, "a cast ends before the strike");
    Check(first.castMs < opposite.castMs, "the nearer the chaser, the shorter the cast");
    far.castWantedMs = 1200;
    FS::Result const stands = FS::Step(far, {});
    Check(FC::Yards({stands.entry.x, stands.entry.y}, far.at) < 0.01f, "with time for a cast that waits it stands");
    FS::Facts tight = f;
    tight.castWantedMs = 1500;
    FC::Cell const close = ring.On(0.26f * ring.round);
    tight.chaser.at = {close.x, close.y};
    Check(FC::Yards({FS::Step(tight, {}).entry.x, FS::Step(tight, {}).entry.y}, f.at) > 3.0f, "... without, it runs");
}

// ---- Streams ----

void Streams(std::uint32_t streams)
{
    FC::Ring const ring = RingAt(5.8f);
    std::mt19937 engine(11);
    auto const chance = [&](float share) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(engine) < share; };
    for (std::uint32_t stream = 0; stream < streams; ++stream)
    {
        FS::State state;
        FS::Facts f = Begins(ring);
        std::uint32_t lastEnd = 0;
        std::uint32_t began = 0;
        for (int step = 0; step < 200; ++step)
        {
            f.nowMs += 200;
            f.role = stream % 3 ? FightPlaceRules::Role::Healer : FightPlaceRules::Role::Ranged;
            f.mayCircle = stream % 5 != 0;
            f.circlesAll = stream % 2;
            f.budget = stream % 7 < 3 ? 6.0f : 0.0f;
            FC::Cell const at = ring.On(std::uniform_real_distribution<float>(0.0f, ring.round)(engine));
            f.chaser.inSight = chance(0.4f);
            f.chaser.at = {at.x, at.y};
            f.chaser.yards = FC::Yards(f.at, f.chaser.at);
            f.chaser.slowed = chance(0.02f);
            f.chaser.after = !chance(0.1f);
            f.healsFirst = chance(0.02f);
            f.ordered = chance(0.01f);
            f.casting = chance(0.1f);
            FS::Result const r = FS::Step(f, state);
            bool const circles = r.state.stance == Stance::Circle;
            bool const was = state.stance == Stance::Circle;
            Check(!circles || f.mayCircle || was, "no circle without its key");
            Check(!circles || (!f.ordered && !f.chaser.slowed), "no circle under an order or before a slowed chaser");
            Check(!circles || !(f.healsFirst && f.role == FightPlaceRules::Role::Healer), "none while a heal waits");
            Check(circles == r.hasEntry && circles == r.stopsReach, "Circle has its entry and stops the reach");
            Check(circles || !r.castMs, "only Circle bounds a cast so");
            if (circles && !was)
            {
                Check(!lastEnd || f.nowMs - lastEnd >= FS::AGAIN_MS, "a rest between two");
                began = f.nowMs;
            }
            Check(!circles || f.nowMs - began <= FS::CIRCLE_MAX_MS, "no longer than CIRCLE_MAX_MS");
            if (was && !circles)
                lastEnd = f.nowMs;
            state = r.state;
        }
    }
}

// ---- The chase ----

constexpr float SECONDS = 20.0f;
constexpr float STEP = SR::STEP_SECONDS;
constexpr float RUN = 7.0f;
constexpr float STRIKE = 5.0f;
constexpr float CHASE_STOPS = 3.0f;
float reaction = 0.39f;  // of what the bot knows; the live step has it only before the begin
constexpr float CAST_SECONDS = 1.5f;

struct Pillar
{
    float edge = 5.8f;  // the mesh's; the wall lies half a yard inside

    static bool Crosses(Point a, Point b, float radius)
    {
        Point const way = SR::Sub(b, a);
        float const square = std::max(0.0001f, way.x * way.x + way.y * way.y);
        float const t = std::clamp(-(a.x * way.x + a.y * way.y) / square, 0.0f, 1.0f);
        return SR::Length(SR::Add(a, SR::Scale(way, t))) < radius;
    }
    bool Sees(Point a, Point b) const { return !Crosses(a, b, edge - 0.5f); }

    // How far a straight walk goes before the edge
    float Straight(Point from, float angle, float yards) const
    {
        Point const way{std::cos(angle), std::sin(angle)};
        float const along = from.x * way.x + from.y * way.y;
        float const beside = from.x * from.x + from.y * from.y - edge * edge;
        float const root = along * along - beside;
        if (root <= 0.0f || along >= 0.0f)
            return yards;
        return std::clamp(-along - std::sqrt(root), 0.0f, yards);
    }

    // A walker's stretch round the pillar: `side` 1 or -1, 0: the shorter one
    Point Toward(Point from, Point to, float yards, float side = 0.0f) const
    {
        for (float left = yards; left > 0.0f; left -= 0.1f)
        {
            Point way = SR::Sub(to, from);
            float const radius = SR::Length(from);
            if (side != 0.0f || Crosses(from, to, edge - 0.01f))
            {
                float const turn = side != 0.0f ? side : (from.x * to.y - from.y * to.x >= 0.0f ? 1.0f : -1.0f);
                // The tangent to the edge on that side
                float const lean = std::asin(std::min(1.0f, edge / std::max(edge, radius)));
                float const inward = std::atan2(-from.y, -from.x);
                way = {std::cos(inward - turn * lean), std::sin(inward - turn * lean)};
            }
            float const length = std::max(0.001f, SR::Length(way));
            from = SR::Add(from, SR::Scale(way, std::min(0.1f, left) / length));
            if (float const now = SR::Length(from); now < edge)
                from = SR::Scale(from, edge / now);
        }
        return from;
    }
};

struct Run
{
    float free = 0.0f;  // seconds out of the chaser's strike
    float circled = 0.0f;
    float first = SECONDS;
    bool began = false;
    int casts = 0;  // of CAST_SECONDS, ended before the first strike
};

enum class Bot
{
    Stands,
    Circles,
    Casts,  // circles, and wants a cast of CAST_SECONDS whenever it may
    Knows   // the chaser's true place in every step
};

Run Chase(FC::Ring const& ring, Pillar const& pillar, Point bot, Point chaser, bool feints, Bot how, bool all,
          unsigned seed)
{
    Run run;
    std::mt19937 engine(seed);
    struct Look
    {
        bool sees;
        Point at;
        float yards;
    };
    std::vector<Look> looks;
    SR::Memory memory{};
    FS::State state;
    float facing = 0.0f;
    float turnAt = 0.0f;
    float turn = 1.0f;
    float casting = 0.0f;
    int const lag = static_cast<int>(std::lround(reaction / STEP));
    // The bot saw the chaser go where it is
    looks.push_back({true, chaser, FC::Yards(bot, chaser)});
    for (int t = 0; t < static_cast<int>(SECONDS / STEP); ++t)
    {
        float const now = static_cast<float>(t) * STEP;
        Look const& look = looks[static_cast<std::size_t>(std::max(0, t - lag))];
        FS::Facts f = Begins(ring);
        f.nowMs = 10000 + static_cast<std::uint32_t>(t) * 200;
        f.at = bot;
        f.circlesAll = all;
        f.mayCircle = how != Bot::Stands && t >= lag;
        f.chaser.inSight = look.sees;
        f.chaser.at = look.at;
        f.chaser.yards = look.yards;
        if (how == Bot::Knows)
        {
            f.chaser.inSight = true;
            f.chaser.at = chaser;
            f.chaser.yards = pillar.Sees(bot, chaser) ? FC::Yards(bot, chaser) : 100.0f;
        }
        f.castWantedMs = how == Bot::Casts ? static_cast<std::uint32_t>(CAST_SECONDS * 1000.0f) : 0;
        f.casting = casting > 0.0f;
        FS::Result const r = FS::Step(f, state);
        state = r.state;
        // The cast gate: a bot that stands, with the time for it
        bool const stands = r.hasEntry && FC::Yards({r.entry.x, r.entry.y}, bot) <= r.entry.range;
        if (casting > 0.0f)
        {
            casting -= STEP;
            run.casts += casting <= 0.001f && run.first >= SECONDS;
            casting = casting <= 0.001f ? 0.0f : casting;
        }
        else if (how == Bot::Casts && stands && r.castMs >= static_cast<std::uint32_t>(CAST_SECONDS * 1000.0f))
            casting = CAST_SECONDS;
        run.began = run.began || state.stance == Stance::Circle;
        run.circled += state.stance == Stance::Circle ? STEP : 0.0f;
        if (r.hasEntry && casting <= 0.0f)
        {
            SR::Entry entry = r.entry;
            entry.rank = Steering::RankValue(Steering::Rank::StandHide);
            SR::Input in;
            in.bot.x = bot.x;
            in.bot.y = bot.y;
            in.bot.speed = RUN;
            in.bot.facing = facing;
            in.entries = &entry;
            in.entryCount = 1;
            in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
            in.memory = memory;
            in.nowMs = f.nowMs;
            auto const ground = [&](float angle, float yards)
            {
                float const free = pillar.Straight(bot, angle, yards);
                return SR::GroundAnswer{SR::Ground::Floor, free, bot.x + free * std::cos(angle),
                                        bot.y + free * std::sin(angle), 5.0f};
            };
            SR::Output const out = SR::Decide(in, ground);
            memory = out.memory;
            if (out.decision.move == SR::Move::Go)
            {
                facing = out.decision.angle;
                float const yards = pillar.Straight(bot, facing, std::min(RUN * STEP, out.decision.yards));
                bot = SR::Add(bot, {yards * std::cos(facing), yards * std::sin(facing)});
            }
        }
        bool sees = pillar.Sees(bot, chaser);
        if (FC::Yards(bot, chaser) > CHASE_STOPS || !sees)
        {
            if (now >= turnAt)
            {
                turnAt = now + std::uniform_real_distribution<float>(1.5f, 4.0f)(engine);
                turn = -turn;
            }
            chaser = pillar.Toward(chaser, bot, RUN * STEP, feints && !sees ? turn : 0.0f);
        }
        sees = pillar.Sees(bot, chaser);
        looks.push_back({sees, chaser, FC::Yards(bot, chaser)});
        if (sees && FC::Yards(bot, chaser) <= STRIKE)
            run.first = std::min(run.first, now);
        else
            run.free += STEP;
    }
    return run;
}

struct Mean
{
    float free = 0.0f;
    float circled = 0.0f;
    float first = 0.0f;
    float casts = 0.0f;
    int began = 0;
};

// `share`: the chaser this share of the way round (each in LEAD_SHARE .. 1 - LEAD_SHARE when 0); `open` > 0: so many
// yards straight out from the bot
Mean Chases(float radius, float open, bool feints, Bot how, bool all = false, int runs = 200)
{
    FC::Ring const ring = RingAt(radius);
    Pillar const pillar{radius};
    std::mt19937 engine(3);
    Mean mean;
    for (int i = 0; i < runs; ++i)
    {
        float const own = std::uniform_real_distribution<float>(0.0f, ring.round)(engine);
        float const share = std::uniform_real_distribution<float>(0.27f, 0.73f)(engine);
        FC::Cell const bot = ring.On(own);
        FC::Cell const across = ring.On(own + share * ring.round);
        Point at{across.x, across.y};
        if (open > 0.0f)
        {
            float const lean = std::atan2(bot.y, bot.x) + std::uniform_real_distribution<float>(-1.2f, 1.2f)(engine);
            at = SR::Add({bot.x, bot.y}, {open * std::cos(lean), open * std::sin(lean)});
        }
        Run const run = Chase(ring, pillar, {bot.x, bot.y}, at, feints, how, all, engine());
        mean.free += run.free / static_cast<float>(runs);
        mean.circled += run.circled / static_cast<float>(runs);
        mean.first += run.first / static_cast<float>(runs);
        mean.casts += static_cast<float>(run.casts) / static_cast<float>(runs);
        mean.began += run.began;
    }
    return mean;
}

void Simulate(bool prints)
{
    auto const free = [&](char const* what, float radius, float open, bool feints, Bot how, bool all = false)
    {
        Mean const mean = Chases(radius, open, feints, how, all);
        if (prints)
            std::printf(
                "%-34s radius %.1f %s: free %4.1f of %.0f s, struck first after %4.1f s, circled %4.1f s, %.1f casts, "
                "%d of 200 began\n",
                what, static_cast<double>(radius), feints ? "feints  " : "shortest", static_cast<double>(mean.free),
                static_cast<double>(SECONDS), static_cast<double>(mean.first), static_cast<double>(mean.circled),
                static_cast<double>(mean.casts), mean.began);
        return mean.free;
    };
    float const stands = free("stands, across", 5.8f, 0.0f, false, Bot::Stands);
    float const circles = free("circles, across", 5.8f, 0.0f, false, Bot::Circles);
    float const feints = free("circles, across", 5.8f, 0.0f, true, Bot::Circles);
    float const feinted = free("stands, across", 5.8f, 0.0f, true, Bot::Stands);
    Check(circles >= stands + 8.0f, "circling gains 8 s of 20 against a chaser that takes the shortest way");
    // The bot knows the chaser only from where it saw it: one that turns round out of sight meets it at once. Circling
    // must cost nothing there; what it would gain with the true place is printed below
    Check(feints >= feinted - 0.5f, "... and loses nothing against one that feints");
    if (!prints)
        return;
    free("circles and casts, across", 5.8f, 0.0f, false, Bot::Casts);
    free("knows the true place, across", 5.8f, 0.0f, false, Bot::Knows);
    free("knows the true place, across", 5.8f, 0.0f, true, Bot::Knows);
    reaction = 0.0f;
    std::printf("without a reaction in what it sees, as the live step\n");
    free("circles, across", 5.8f, 0.0f, false, Bot::Circles);
    free("circles, across", 5.8f, 0.0f, true, Bot::Circles);
    free("circles and casts, across", 5.8f, 0.0f, false, Bot::Casts);
    free("circles, across", 4.2f, 0.0f, false, Bot::Circles);
    free("circles, across", 4.2f, 0.0f, true, Bot::Circles);
    reaction = 0.39f;
    std::printf("with it\n");
    free("circles, across", 4.2f, 0.0f, false, Bot::Circles);
    free("circles, across", 4.2f, 0.0f, true, Bot::Circles);
    for (float const open : {4.0f, 8.0f, 12.0f, 16.0f, 20.0f})
    {
        std::printf("the chaser %.0f yd off in the open\n", static_cast<double>(open));
        free("stands", 5.8f, open, false, Bot::Stands);
        free("circle", 5.8f, open, false, Bot::Circles);
        free("circleall", 5.8f, open, false, Bot::Circles, true);
        free("circleall", 5.8f, open, true, Bot::Circles, true);
    }
}

void Prove(bool prints)
{
    Floors();
    Forced();
    Streams(prints ? 1000 : 60);
    Simulate(prints);
}
}  // namespace

int main()
{
    Prove(true);
    long const good = passed;
    long const bad = failed;
    quiet = true;
    int missed = 0;
    auto const caught = [&](char const* name, int number)
    {
        failed = 0;
        Prove(false);
        std::printf("mutant %s %d: %ld failures\n", name, number, failed);
        missed += !failed;
    };
    for (int m = 1; m <= static_cast<int>(FC::Mutant::CastsUnderBlade); ++m)
    {
        FC::mutant = static_cast<FC::Mutant>(m);
        caught("of the walk", m);
    }
    FC::mutant = FC::Mutant::None;
    for (int m = static_cast<int>(FS::Mutant::CirclesSlowed); m <= static_cast<int>(FS::Mutant::CirclesOn); ++m)
    {
        FS::mutant = static_cast<FS::Mutant>(m);
        caught("of the stance", m);
    }
    std::printf("mutants missed: %d\n", missed);
    std::printf("fight-circle: %ld passed, %ld failed\n", good, bad);
    return bad || missed ? 1 : 0;
}
