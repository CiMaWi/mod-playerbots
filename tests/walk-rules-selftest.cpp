/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The walk's record (src/Mgr/Move/WalkRules.h). Two invariants over generated walks of every kind, with fights, breath,
// jumps, gaps between looks, pushes and new orders among them: a bot that never gets STEP_YARDS further is stalled at
// the first look at which its own walking time reaches its limit, so within the limit plus the time the clock stood;
// a bot that keeps getting on is never stalled. Then hand-made cases, then wrong rules, each caught. The yards of a way
// with a jump are read through the door's own rules (BotMotionRules.h), one of which is wrong once too.

#define BOT_MOTION_RULES_MUTANTS
#define WALK_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <random>

#include "LastOrderRules.h"
#include "WalkRules.h"

namespace
{
namespace WR = WalkRules;
using BotMotionRules::End;
using WR::Kind;
using WR::Result;
using WR::Who;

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

// A walk as its owner reads it: `walked` is the walk's own time, counted here apart from the rule
struct Walker
{
    WR::WalkRecord record;
    WR::Seen seen;
    std::uint32_t now;
    std::uint32_t walked = 0;
    bool ran = false;

    explicit Walker(Kind kind, float left = 200.0f, std::uint32_t start = 1000) : now(start)
    {
        seen.goal.place = {100.0f, 100.0f, 0.0f};
        seen.left = left;
        seen.launch = 1;
        seen.end = End::Runs;
        seen.moved = 10.0f;
        seen.ordered = 40.0f;
        record = WR::Begin(seen.goal, kind, now);
        Look(0);
    }

    Result Look(std::uint32_t ms)
    {
        now += ms;
        bool const own = seen.who == Who::Walk && !seen.jumping;
        if (own && ran)
            walked += std::min(ms, WR::GAP_MS);
        ran = own;
        return WR::Look(record, seen, now);
    }

    // Looks every `ms` for `total`
    Result For(std::uint32_t total, std::uint32_t ms = 500)
    {
        Result result = record.result;
        for (std::uint32_t at = 0; at < total; at += ms)
            result = Look(ms);
        return result;
    }
};

// Who else has the bot, jumps and gaps: whatever stops the walk's own time
std::uint32_t Disturb(Walker& walker, std::mt19937& random)
{
    constexpr Who OTHERS[] = {Who::Combat, Who::Rest,  Who::Control, Who::Loot,
                              Who::Giver,  Who::Layer, Who::Breath,  Who::Other};
    std::uint32_t const roll = random() % 100;
    walker.seen.who = roll < 12 ? OTHERS[random() % std::size(OTHERS)] : Who::Walk;
    walker.seen.jumping = roll >= 12 && roll < 17;
    std::uint32_t ms = 100 + random() % 900;
    if (roll >= 98)
        ms = 5000 + random() % 60000;
    return ms;
}

// A bot that never gets further: to and fro below the step, away on a longer way or after a creature, pushed back, its
// order given anew
void Never(std::uint32_t seed)
{
    std::mt19937 random(seed);
    Walker walker(static_cast<Kind>(seed % 3), 200.0f, seed * 977u - 40000u);
    std::uint32_t const limit = WR::LimitMs(walker.record.kind);
    float floor = 200.0f;
    for (int i = 0; i < 2000; ++i)
    {
        std::uint32_t const ms = Disturb(walker, random);
        walker.seen.pushed = false;
        std::uint32_t const roll = random() % 100;
        if (roll < 2 && !walker.seen.jumping)
        {
            // The push moves all of it: where the bot is and what it has to beat
            float const added = 100.0f + static_cast<float>(random() % 50);
            floor += added;
            walker.seen.left = walker.record.last + added;
            walker.seen.pushed = true;
        }
        else if (roll < 12)
            walker.seen.left = floor + static_cast<float>(random() % 100);
        else
            walker.seen.left = floor - static_cast<float>(random() % 49) / 10.0f;
        if (random() % 10 == 0)
            ++walker.seen.launch;
        Result const result = walker.Look(ms);
        Result const expected = walker.walked >= limit ? Result::Stalled : Result::UnderWay;
        Check(result == expected, "a bot that never gets further ends at its limit of its own time, and not before");
        if (result != Result::UnderWay || result != expected)
            return;
    }
    Check(false, "the walk ended at all");
}

// A bot that keeps getting on: STEP_YARDS in every half of its limit, in small steps, with everything else among them
void GetsOn(std::uint32_t seed)
{
    std::mt19937 random(seed);
    Kind const kind = static_cast<Kind>(seed % 3);
    Walker walker(kind, 100000.0f, seed * 977u - 40000u);
    float const rate = (WR::STEP_YARDS + 0.5f) / (static_cast<float>(WR::LimitMs(kind)) / 2.0f);
    float way = 100000.0f;
    for (int i = 0; i < 1000; ++i)
    {
        std::uint32_t ms = Disturb(walker, random);
        walker.seen.pushed = random() % 20 == 0 && !walker.seen.jumping;
        if (walker.seen.pushed)
        {
            // Seen at once: the push takes none of the bot's own walking
            ms = 1;
            way += 30.0f + static_cast<float>(random() % 100);
        }
        else if (walker.seen.who == Who::Walk && !walker.seen.jumping && walker.ran)
            way -= rate * static_cast<float>(std::min(ms, WR::GAP_MS));
        walker.seen.left = way;
        if (random() % 10 == 0)
            ++walker.seen.launch;
        Result const result = walker.Look(ms);
        Check(result == Result::UnderWay, "a bot that keeps getting on is never given up");
        if (result != Result::UnderWay)
            return;
    }
}

// What else a walk meets: a halt that keeps its order, and water that it leaves
struct Course
{
    std::uint32_t haltFromMs = 0;
    std::uint32_t haltMs = 0;
    float water = 0.0f;  // it swims up to here
};

// A loot walk of 90 yards at 7 yd/s, with a take-off at 30, a landing at 34 and 5 yards from its end to the goal. Its
// owner reads it as WalkWatch does
struct JumpedWalk
{
    Result result = Result::UnderWay;
    float first = 0.0f;
    float last = 0.0f;
    bool rose = false;  // the yards left were more than at the look before
    bool off = false;   // ... or not those that the bot had before it
};

JumpedWalk WalkOverJump(std::uint32_t start, Course const& course = {})
{
    namespace BM = BotMotionRules;
    constexpr float RUN = 7.0f;
    constexpr float SWIM = 4.7f;
    constexpr float TAKE_OFF = 30.0f;
    constexpr float LANDING = 34.0f;
    constexpr float WAY = 90.0f;
    constexpr float BEYOND = 5.0f;
    constexpr std::uint32_t STEP_MS = 100;
    auto const msOf = [](float yards, float speed) { return static_cast<std::uint32_t>(yards / speed * 1000.0f); };

    BM::Order order;
    order.owner = BM::Owner::Action;
    order.place = {WAY + BEYOND, 0.0f, 0.0f};
    std::array<BM::Place, 4> const way{{{0.0f}, {TAKE_OFF}, {LANDING}, {WAY}}};
    BM::Launch const launch{7, 0, start, way.back()};
    BM::MoveRecord record;
    BM::Note(record, order, "move to loot", BM::Answer::Made, BM::Look{}, launch);

    WR::Seen seen;
    seen.goal.place = order.place;
    seen.launch = record.launch;
    seen.ordered = WAY + BEYOND;
    WR::WalkRecord walk = WR::Begin(seen.goal, Kind::Loot, start);
    JumpedWalk run;
    float at = 0.0f;
    for (std::uint32_t ms = 0; at < WAY && run.result == Result::UnderWay; ms += STEP_MS)
    {
        bool const halted = ms - course.haltFromMs < course.haltMs;
        float const speed = at < course.water ? SWIM : RUN;
        float const pieceEnd = at < TAKE_OFF ? TAKE_OFF : at < LANDING ? LANDING : WAY;
        BM::Look look;
        look.arc = at >= TAKE_OFF && at < LANDING;
        look.slot = 7;
        look.controlled = look.arc ? 8 : 0;
        look.running = look.arc ? 8 : 7;
        look.splineRuns = !halted;
        look.walks = !halted;
        look.leftMs = halted ? 0 : msOf(pieceEnd - at, speed);
        look.splineEnd = {pieceEnd, 0.0f, 0.0f};
        look.velocity = speed;
        look.beyond = halted ? 0.0f : BM::YardsBeyond(way, look.splineEnd);
        look.place = {at, 0.0f, 0.0f};
        BM::Settle(record, look);
        BM::Moves now;
        now.runs = BM::Runs(record, look);
        now.yards = BM::LeftYards(look);
        Check(now.runs, "the order runs on over its jump");

        if (!halted)
            seen.left = WR::YardsLeft(now, BEYOND);
        seen.end = record.end;
        seen.moved = at;
        seen.jumping = look.arc;
        if (!ms)
            run.first = seen.left;
        else if (seen.left > run.last + 0.1f)
            run.rose = true;
        run.off = run.off || (!halted && std::fabs(seen.left - (WAY + BEYOND - at)) > 0.1f);
        run.last = seen.left;
        run.result = WR::Look(walk, seen, start + ms);
        if (!halted)
            at += STEP_MS / 1000.0f * speed;
    }
    return run;
}

void WaysWithJump()
{
    for (std::uint32_t const start : {1000u, 0xFFFFF000u})
    {
        JumpedWalk const good = WalkOverJump(start);
        Check(std::fabs(good.first - 95.0f) < 0.1f, "a way with a jump counts whole, and the rest beyond it");
        Check(!good.rose && good.last < 6.0f, "its yards only fall, over the landing too");
        Check(good.result == Result::UnderWay, "a walk that jumped is not stalled");
        Check(!good.off, "... and are at each look those that the bot has before it");
        JumpedWalk const halted = WalkOverJump(start, {.haltFromMs = 2000, .haltMs = 3000});
        Check(!halted.off && !halted.rose && halted.result == Result::UnderWay, "a halt takes no yards off the way");
        JumpedWalk const swum = WalkOverJump(start, {.water = 20.0f});
        Check(!swum.off && !swum.rose && swum.result == Result::UnderWay,
              "out of the water the way is as long as in it");
        BotMotionRules::mutant = BotMotionRules::Mutant::FirstPieceIsWay;
        JumpedWalk const bad = WalkOverJump(start);
        BotMotionRules::mutant = BotMotionRules::Mutant::None;
        Check(bad.rose && bad.result == Result::Stalled,
              "a walk of which only the present piece is read is stalled at its landing");
    }
}

void Cases()
{
    WaysWithJump();
    {
        Walker walker(Kind::Trip);
        Check(walker.For(89500) == Result::UnderWay, "a trip that stands is under way before 90 s");
        Check(walker.For(500) == Result::Stalled, "and stalled at 90 s");
        walker.seen.left = 0.0f;
        Check(walker.Look(500) == Result::Stalled, "a result stays");
    }
    {
        Walker walk(Kind::Walk);
        Walker loot(Kind::Loot);
        Check(walk.For(30000) == Result::Stalled && loot.For(5000) == Result::Stalled, "30 s for a walk, 5 s for loot");
    }
    {
        // A way that first leads away from the goal: its length falls all the time
        Walker walker(Kind::Walk, 300.0f);
        for (int i = 0; i < 100; ++i)
        {
            walker.seen.left -= 3.0f;
            walker.Look(1000);
        }
        Check(walker.record.result == Result::UnderWay, "a detour gets on by the yards of its way");
        // The bot's own longer way does not raise the number
        walker.seen.left += 100.0f;
        walker.seen.launch = 2;
        walker.Look(1000);
        for (int i = 0; i < 35; ++i)
        {
            walker.seen.left -= 2.0f;
            walker.Look(1000);
        }
        Check(walker.record.result == Result::Stalled, "a longer way of the bot's own does not raise the number");
    }
    {
        Walker walker(Kind::Walk);
        for (int i = 0; i < 100 && walker.record.result == Result::UnderWay; ++i)
        {
            walker.seen.left = i % 2 ? 200.0f : 180.0f;
            walker.Look(1000);
        }
        Check(walker.record.result == Result::Stalled && walker.walked == 31000, "to and fro counts once");
    }
    {
        Walker walker(Kind::Walk);
        for (int i = 0; i < 4; ++i)
        {
            walker.For(10000);
            walker.seen.left -= 1.0f;
        }
        Check(walker.record.result == Result::Stalled, "a yard now and then is no getting on");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.left = 196.0f;
        walker.For(20000);
        walker.seen.pushed = true;
        walker.seen.left = 246.0f;
        walker.Look(500);
        walker.seen.pushed = false;
        walker.seen.left = 245.0f;
        walker.Look(500);
        Check(walker.For(29000) == Result::UnderWay, "the yards gained before a push stay gained");
    }
    {
        Walker walker(Kind::Walk);
        walker.For(20000);
        walker.seen.pushed = true;
        walker.seen.left = 260.0f;
        walker.Look(500);
        walker.seen.pushed = false;
        walker.seen.left = 254.0f;
        walker.Look(500);
        Check(walker.For(29000) == Result::UnderWay, "after a push the way back counts");
    }
    {
        Walker walker(Kind::Walk);
        walker.For(20000);
        walker.seen.who = Who::Combat;
        Check(walker.For(120000) == Result::UnderWay, "the clock stands in a fight");
        walker.seen.who = Who::Walk;
        Check(walker.For(10000) == Result::UnderWay, "it goes on where it stood");
        Check(walker.For(1000) == Result::Stalled, "and ends at the walk's own 30 s");
    }
    {
        // A creature that walks away: the same goal, more and more yards
        Walker walker(Kind::Walk);
        walker.seen.goal.guid = 7;
        walker.record = WR::Begin(walker.seen.goal, Kind::Walk, walker.now);
        for (int i = 0; i < 60; ++i)
        {
            walker.seen.goal.place.x += 7.0f;
            walker.seen.left += 3.0f;
            ++walker.seen.launch;
            walker.Look(1000);
        }
        Check(walker.record.result == Result::Stalled, "a chase that never gets nearer ends");
    }
    {
        Walker walker(Kind::Trip, 40.0f);
        for (int i = 0; i < 100; ++i)
        {
            walker.seen.goal.place.x += 40.0f;
            walker.seen.left = 40.0f;
            ++walker.seen.launch;
            walker.For(2000);
        }
        Check(walker.record.result == Result::UnderWay, "each waypoint run through begins a new count");
    }
    {
        Walker walker(Kind::Loot);
        walker.For(4500);
        walker.seen.jumping = true;
        Check(walker.For(3000) == Result::UnderWay, "a jump is no stall");
        walker.seen.jumping = false;
        walker.seen.left -= 8.0f;
        Check(walker.For(5000) == Result::UnderWay, "the yards count at the landing");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.who = Who::Breath;
        Check(walker.For(120000) == Result::UnderWay, "the clock stands while the bot fills its breath");
    }
    {
        Walker walker(Kind::Walk);
        Check(walker.Look(3600000) == Result::UnderWay, "a long gap between looks is not the walk's time");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.end = End::EndedShort;
        walker.seen.moved = 0.0f;
        Check(walker.Look(100) == Result::UnderWay, "one order that moved nothing is a strike");
        Check(walker.Look(100) == Result::UnderWay, "and only one, however often it is seen");
        walker.seen.launch = 2;
        Check(walker.Look(100) == Result::UnderWay, "an order within 0.6 s is that order again");
        walker.seen.launch = 3;
        Check(walker.Look(1000) == Result::NoWay, "the second is no way");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.end = End::EndedShort;
        walker.seen.moved = 0.0f;
        walker.Look(100);
        walker.seen.who = Who::Control;
        walker.Look(1000);
        walker.seen.who = Who::Walk;
        walker.seen.launch = 2;
        Check(walker.Look(1000) == Result::UnderWay, "somebody else's turn starts the strikes anew");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.moved = 0.0f;
        walker.seen.end = End::Replaced;
        walker.Look(1000);
        walker.seen.launch = 2;
        walker.seen.end = End::Stopped;
        Check(walker.Look(1000) == Result::UnderWay, "only an order that ended by itself is a strike");
        walker.seen.launch = 3;
        walker.seen.end = End::EndedShort;
        walker.seen.ordered = 2.0f;
        walker.Look(1000);
        walker.seen.launch = 4;
        Check(walker.Look(1000) == Result::UnderWay, "an order for the place the bot stands on is no strike");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.end = End::EndedShort;
        walker.seen.moved = 0.0f;
        walker.Look(1000);
        walker.seen.launch = 2;
        walker.seen.end = End::Arrived;
        walker.seen.moved = 30.0f;
        walker.Look(1000);
        walker.seen.launch = 3;
        walker.seen.end = End::EndedShort;
        walker.seen.moved = 0.0f;
        Check(walker.Look(1000) == Result::UnderWay, "an order that moved the bot starts the strikes anew");
    }
    {
        Walker walker(Kind::Walk);
        std::uint64_t const creatures[] = {11, 12};
        walker.record.given = 5;
        Check(!WR::IsOf({9, 0}, WR::OrderOf(walker.record)), "a block of another launch is not this walk's");
        Check(!WR::IsOf({}, {}) && !WR::IsOf({9, 0}, {}), "a walk without an order has no block");
        Check(WR::IsOf({5, 0}, WR::OrderOf(walker.record)),
              "a block of its launch is, also when no look saw the order");
        walker.For(30000);
        WR::Block(walker.record, creatures, 2);
        Check(walker.Look(500) == Result::Blocked && walker.record.blockers == 2 && walker.record.by[1] == 12,
              "the block wins over the clock");
        walker.seen.goal.place.x = 300.0f;
        Check(walker.Look(500) == Result::UnderWay && !walker.record.given, "another goal: not its order any more");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.goal.guid = 21;
        walker.Look(500);
        walker.record.given = 5;
        Check(WR::IsOf({6, 21}, WR::OrderOf(walker.record)), "an attack on the walk's own goal creature is its order");
        Check(!WR::IsOf({6, 22}, WR::OrderOf(walker.record)), "an attack on another creature is not");
    }
    {
        Walker walker(Kind::Trip);
        walker.record.given = 5;
        walker.seen.goal.place.x = 300.0f;
        walker.Look(500);
        Check(WR::IsOf({5, 0}, WR::OrderOf(walker.record)),
              "a trip's order that runs through its waypoint stays its own");
    }
    {
        BotMotionRules::MoveRecord record;
        record.launch = 5;
        record.asked.target = 21;
        auto const last = [&record](BotMotionRules::Owner owner)
        {
            record.asked.owner = owner;
            return WR::LastOrder(record);
        };
        Check(last(BotMotionRules::Owner::Action).launch == 5 && last(BotMotionRules::Owner::Action).goal == 21,
              "an action's order is a walk's");
        Check(WR::IsOf(last(BotMotionRules::Owner::Glide), {5, 0}), "a glide's launch is heard by who launched it");
        Check(!last(BotMotionRules::Owner::Layer).launch && !last(BotMotionRules::Owner::Layer).goal &&
                  !last(BotMotionRules::Owner::Engine).launch && !last(BotMotionRules::Owner::Test).launch &&
                  !last(BotMotionRules::Owner::None).launch,
              "the layer's, the engine's and a test's orders are no walk's");
    }
    {
        BotMotionRules::Moves now;
        now.record.asked.after = 7;
        now.runs = now.own = true;
        Check(WR::WalksAfter(0, now) == 7, "a walk up a unit's trail is a walk after it");
        Check(WR::WalksAfter(9, now) == 9, "the core's follow says whom the bot walks after");
        now.runs = false;
        Check(!WR::WalksAfter(0, now), "a trail walk that is over is no walk after the unit");
        now.runs = true;
        now.own = false;
        Check(!WR::WalksAfter(0, now), "a vehicle's order is no walk of the bot");
        // The next order of another kind has no unit
        now.own = true;
        BotMotionRules::Order place;
        place.owner = BotMotionRules::Owner::Action;
        BotMotionRules::Note(now.record, place, {}, BotMotionRules::Answer::Made, BotMotionRules::Look{},
                             BotMotionRules::Launch{8, 1, 1000, {}});
        Check(!WR::WalksAfter(0, now), "the next order is no walk after the last one's unit");
    }
    {
        Walker walker(Kind::Walk);
        walker.seen.reached = true;
        Check(walker.Look(500) == Result::Arrived, "reached is arrived");
    }
}

void Prove(std::uint32_t walks)
{
    Cases();
    for (std::uint32_t seed = 1; seed <= walks; ++seed)
    {
        Never(seed);
        GetsOn(seed);
    }
}

// One name for each wrong rule, in the enum's order
constexpr char const* MUTANTS[] = {"any gain counts",
                                   "the mark follows every small gain",
                                   "the gain is against the last look",
                                   "a longer way of the bot's own raises the number",
                                   "a push does not raise the number",
                                   "a new launch begins the count anew",
                                   "no order is the last one again",
                                   "one order is struck at each look",
                                   "any end is a strike",
                                   "no strikes",
                                   "the clock runs while somebody else has the bot",
                                   "the clock runs while the bot fills its breath",
                                   "the clock runs in a jump",
                                   "a gap counts as walking",
                                   "a waypoint keeps the count",
                                   "a creature that walks is another goal",
                                   "the news of any launch blocks",
                                   "an attack on the goal creature is somebody else's",
                                   "a trip loses its order at a waypoint",
                                   "a walk up a unit's trail is nobody's"};
static_assert(std::size(MUTANTS) + 1 == static_cast<std::size_t>(WR::Mutant::Count), "a name for each wrong rule");
}  // namespace

int main()
{
    Prove(3000);
    long const good = passed;
    long const bad = failed;
    quiet = true;
    int missed = 0;
    for (std::size_t m = 0; m < std::size(MUTANTS); ++m)
    {
        WR::mutant = static_cast<WR::Mutant>(m + 1);
        failed = 0;
        Cases();
        long const hand = failed;
        failed = 0;
        for (std::uint32_t seed = 1; seed <= 100; ++seed)
        {
            Never(seed);
            GetsOn(seed);
        }
        std::printf("mutant \"%s\": %s (%ld hand-made, %ld in the walks)\n", MUTANTS[m], hand ? "caught" : "NOT caught",
                    hand, failed);
        missed += !hand;
    }
    std::printf("mutants missed: %d\n", missed);
    std::printf("walk-rules: %ld passed, %ld failed\n", good, bad);
    return bad || missed ? 1 : 0;
}
