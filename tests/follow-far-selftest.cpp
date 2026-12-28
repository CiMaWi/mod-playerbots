/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the far follow read from the list of whereabouts (map chunks MC35,
// src/Ai/World/Rpg/FollowRules.h: FrameOf, Decide, AfterSearch): a follower whose moving master is read one world tick
// late (the list's entry) makes the same choices (near, trip, ask again, wait, stand, the instance's wait) as one
// reading it live, each at most a tick later, and a master that logs out (its entry gone) ends the follow and its trip.
// A small model of the follower (FollowFarStep's frame and view; trips move it at its speed) runs each master's path
// twice. Build (Git Bash, module root):
//   clang-cl /nologo /std:c++20 /EHsc /W4 /WX /Od /I src/Ai/World/Rpg tests/follow-far-selftest.cpp
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "FollowRules.h"

using namespace FollowFar;

namespace
{
constexpr std::uint32_t TICK_MS = 50;      // a world tick on a loaded lab: the list's age
constexpr float BOT_YARDS_PER_S = 8.0f;    // a follower on a trip or behind the generator
constexpr float RUN_YARDS_PER_S = 7.0f;    // a running master
constexpr float FLY_YARDS_PER_S = 30.0f;   // a taxi flight
constexpr std::uint32_t CROSS_MS = 10000;  // a follower's trip to another continent: it arrives at its end
constexpr std::uint32_t MAP_A = 1;
constexpr std::uint32_t MAP_B = 0;
constexpr std::uint32_t DUNGEON = 36;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// What one check of the follower came to: a Frame other than Go, or Decide's act (a search answered by AfterSearch)
enum class Out : std::uint8_t
{
    End,
    Hold,
    Instance,
    Stand,
    Near,
    Begin,
    Step,
    Reask,
    Wait
};

char const* Word(Out out)
{
    static char const* const words[] = {"end", "hold", "instance", "stand", "near", "begin", "step", "reask", "wait"};
    return words[static_cast<int>(out)];
}

struct Follower
{
    Spot at{MAP_A, 0.0f, 0.0f, 0.0f, true};
    bool held = false;
    Spot dest;
    std::uint32_t tripMs = 0;  // when the held trip began (a trip to another map arrives after CROSS_MS)
    std::uint32_t searchMs = 0;
};

void MoveToward(Spot& at, Spot const& to, float yards)
{
    float const apart = Apart(at, to);
    if (apart <= yards || apart >= ELSEWHERE_YARDS)
    {
        if (apart < ELSEWHERE_YARDS)
            at = to;
        return;
    }
    at.x += (to.x - at.x) * yards / apart;
    at.y += (to.y - at.y) * yards / apart;
}

// FollowFarStep's decision path on the model (no floor test, no aboard rules: those read the same fields either way)
Out Observe(Follower& bot, Seen const& master, std::uint32_t now, std::function<bool(Spot const&)> const& refused)
{
    Framed const frame = FrameOf(master, bot.at.map, 0, false);
    switch (frame.frame)
    {
        case Frame::End:
            bot.held = false;
            return Out::End;
        case Frame::Hold:
            return Out::Hold;
        case Frame::Instance:
            bot.held = false;
            return Out::Instance;
        case Frame::Stand:
            return Out::Stand;
        case Frame::Go:
            break;
    }
    View view;
    view.held = bot.held;
    view.onFoot = bot.held && bot.dest.map == bot.at.map;
    view.flight = frame.flight;
    view.riding = master.vessel != 0;
    view.refused = refused(frame.goal);
    view.searchDue = now - bot.searchMs >= SEARCH_MS;
    view.straight = frame.elsewhere ? ELSEWHERE_YARDS : Apart(bot.at, frame.goal);
    view.moved = bot.held ? Apart(bot.dest, frame.goal) : 0.0f;
    Act act = Decide(view);
    if (act == Act::Search)
    {
        bot.searchMs = now;
        act = AfterSearch(bot.held, view.straight < BOUND_YARDS);
    }
    float const step = BOT_YARDS_PER_S * TICK_MS / 1000.0f;
    switch (act)
    {
        case Act::Near:
            bot.held = false;
            if (Apart(bot.at, frame.goal) > 3.0f)
                MoveToward(bot.at, frame.goal, step);
            return Out::Near;
        case Act::Stand:
            return Out::Stand;
        case Act::Wait:
            return Out::Wait;
        case Act::Begin:
        case Act::Reask:
            bot.held = true;
            bot.dest = frame.goal;
            bot.tripMs = now;
            return act == Act::Begin ? Out::Begin : Out::Reask;
        case Act::Step:
        case Act::Search:
            if (bot.dest.map != bot.at.map)
            {
                if (now - bot.tripMs >= CROSS_MS)
                    bot.at = bot.dest;  // arrived on the other continent at the trip's end
            }
            else
                MoveToward(bot.at, bot.dest, step);
            return Out::Step;
    }
    return Out::Step;
}

using Path = std::function<Seen(std::uint32_t ms)>;

struct Run
{
    std::vector<Out> outs;             // one per tick
    std::vector<Out> changes;          // the outs with repeats folded
    std::vector<std::uint32_t> ticks;  // the tick of each change
    bool heldAtEnd = false;
};

// The follower's checks over the path; lagTicks: how old the master's reading is (0 live, 1 the list's entry)
Run Simulate(Path const& path, std::uint32_t ms, std::uint32_t lagTicks,
             std::function<bool(Spot const&)> const& refused)
{
    Run run;
    Follower bot;
    bot.searchMs = 0;
    std::uint32_t const start = SEARCH_MS;  // the first search is due at once
    for (std::uint32_t tick = 0; tick * TICK_MS < ms; ++tick)
    {
        std::uint32_t const now = start + tick * TICK_MS;
        std::uint32_t const readMs = tick >= lagTicks ? (tick - lagTicks) * TICK_MS : 0;
        Out const out = Observe(bot, path(readMs), now, refused);
        run.outs.push_back(out);
        if (run.changes.empty() || run.changes.back() != out)
        {
            run.changes.push_back(out);
            run.ticks.push_back(tick);
        }
    }
    run.heldAtEnd = bot.held;
    return run;
}

std::string Line(Run const& run)
{
    std::string line;
    for (std::size_t i = 0; i < run.changes.size(); ++i)
        line += std::string(i ? " " : "") + Word(run.changes[i]) + "@" + std::to_string(run.ticks[i]);
    return line;
}

bool Has(Run const& run, Out out)
{
    for (Out const o : run.changes)
        if (o == out)
            return true;
    return false;
}

// Live and one tick late: the same choices in the same order, each at most one tick apart
void Compare(std::string const& name, Path const& path, std::uint32_t ms,
             std::function<bool(Spot const&)> const& refused, std::vector<Out> const& needed)
{
    Run const live = Simulate(path, ms, 0, refused);
    Run const late = Simulate(path, ms, 1, refused);
    bool same = live.changes == late.changes;
    std::uint32_t worst = 0;
    if (same)
        for (std::size_t i = 0; i < live.ticks.size(); ++i)
        {
            std::uint32_t const gap =
                live.ticks[i] > late.ticks[i] ? live.ticks[i] - late.ticks[i] : late.ticks[i] - live.ticks[i];
            worst = gap > worst ? gap : worst;
        }
    Check(same, name + ": the same choices live and a tick late\n  live " + Line(live) + "\n  late " + Line(late));
    Check(!same || worst <= 1, name + ": each choice at most a tick later (" + std::to_string(worst) + ")");
    for (Out const out : needed)
        Check(Has(live, out), name + ": shows " + Word(out) + " (" + Line(live) + ")");
    std::printf("%s: %s\n", name.c_str(), Line(live).c_str());
}

Seen Standing(std::uint32_t map, float x, float y)
{
    Seen seen;
    seen.known = true;
    seen.inWorld = true;
    seen.alive = true;
    seen.at = {map, x, y, 0.0f, true};
    return seen;
}

bool NoneRefused(Spot const&) { return false; }
}  // namespace

int main()
{
    // A master put 700 yd off that runs on 20 s and stops: the trip, asked again as it runs, then the generator
    Compare("run-away",
            [](std::uint32_t ms)
            {
                float const run = std::min(ms, 20000u) / 1000.0f * RUN_YARDS_PER_S;
                return Standing(MAP_A, 700.0f + run, 0.0f);
            },
            200000, NoneRefused, {Out::Begin, Out::Step, Out::Reask, Out::Near});

    // A master 50 yd off that takes a taxi to a point 900 yd off (30 s), then stands there: the bot stands while the
    // flight's end is not known (the first tick), takes a trip to the flight's end, and joins it after it landed
    Compare("flight",
            [](std::uint32_t ms)
            {
                Seen seen = Standing(MAP_A, 50.0f, 0.0f);
                if (ms < 30000)
                {
                    seen.flying = true;
                    seen.at.x = 50.0f + ms / 1000.0f * FLY_YARDS_PER_S;
                    if (ms >= TICK_MS)
                        seen.flightEnd = {MAP_A, 950.0f, 0.0f, 0.0f, true};
                }
                else
                    seen.at.x = 950.0f;
                return seen;
            },
            180000, NoneRefused, {Out::Stand, Out::Begin, Out::Step, Out::Near});

    // A master 300 yd off that rides a car on to 2300 yd (40 s) and steps off there: no trip to the car in its tunnel,
    // one trip to where the master stands afterwards (pathing-2 PB46c, the tram's followers)
    Compare("ride",
            [](std::uint32_t ms)
            {
                Seen seen = Standing(MAP_A, 300.0f + std::min(ms, 40000u) / 1000.0f * 50.0f, 0.0f);
                seen.vessel = ms < 40000 ? 1 : 0;
                return seen;
            },
            400000, NoneRefused, {Out::Stand, Out::Begin, Out::Step, Out::Near});

    // A master teleported to another continent (out of the world for three ticks, then there): the bot holds while
    // it is under way, takes a trip there and joins it on arrival
    Compare("continent",
            [](std::uint32_t ms)
            {
                Seen seen = Standing(MAP_B, 300.0f, 300.0f);
                if (ms < 3 * TICK_MS)
                {
                    seen.at = {MAP_A, 0.0f, 0.0f, 0.0f, true};
                    seen.inWorld = false;
                    seen.teleporting = true;
                }
                return seen;
            },
            60000, NoneRefused, {Out::Hold, Out::Begin, Out::Step, Out::Near});

    // A master that walks 300 yd off and enters an instance after 5 s: the trip ends and the bot waits
    Compare("instance",
            [](std::uint32_t ms)
            {
                Seen seen = Standing(MAP_A, 300.0f, 0.0f);
                if (ms >= 5000)
                {
                    seen.at = {DUNGEON, 10.0f, 10.0f, 0.0f, true};
                    seen.instance = 7;
                    seen.instanced = true;
                }
                return seen;
            },
            20000, NoneRefused, {Out::Begin, Out::Instance});

    // A master 300 yd off on a spot the record of failed attempts refuses: the bot waits, no trip
    Compare(
        "refused", [](std::uint32_t) { return Standing(MAP_A, 300.0f, 0.0f); }, 10000,
        [](Spot const& goal) { return goal.x > 250.0f; }, {Out::Wait});

    // A master 400 yd off that logs out after 5 s (its entry gone): the follow ends and the trip with it
    std::function<Seen(std::uint32_t)> const loggedOut = [](std::uint32_t ms)
    { return ms < 5000 ? Standing(MAP_A, 400.0f, 0.0f) : Seen{}; };
    Compare("logout", loggedOut, 10000, NoneRefused, {Out::Begin, Out::Step, Out::End});
    for (std::uint32_t lag : {0u, 1u})
    {
        Run const run = Simulate(loggedOut, 10000, lag, NoneRefused);
        Check(run.changes.back() == Out::End && !run.heldAtEnd,
              "logout: the last check ends the follow and no trip stays held (lag " + std::to_string(lag) + ")");
    }

    // FrameOf alone
    Check(FrameOf(Seen{}, MAP_A, 0, false).frame == Frame::End, "an unknown master ends the follow");
    Seen far = Standing(MAP_B, 1.0f, 1.0f);
    Check(FrameOf(far, MAP_A, 0, true).frame == Frame::Instance, "a bot in an instance waits for a master elsewhere");
    far.teleporting = true;
    Check(FrameOf(far, MAP_A, 0, false).frame == Frame::Hold, "a master being teleported elsewhere: nothing decided");
    Seen near = Standing(MAP_A, 1.0f, 1.0f);
    near.teleporting = true;
    Check(FrameOf(near, MAP_A, 0, false).frame == Frame::Go, "a near teleport on the bot's map is followed as ever");
    Seen other = Standing(MAP_A, 1.0f, 1.0f);
    other.instance = 3;
    Check(FrameOf(other, MAP_A, 0, false).elsewhere, "the same map id in another instance is elsewhere");
    Check(Apart({MAP_A, 0.0f, 0.0f, 0.0f, true}, {MAP_B, 0.0f, 0.0f, 0.0f, true}) == ELSEWHERE_YARDS,
          "spots on two maps lie beyond every bound");

    // The jump after the master (jump-movement JM14)
    JumpView jump;
    jump.straight = 10.0f;
    Check(AsksJump(jump), "a master that stands near is jumped after");
    for (bool JumpView::* why : {&JumpView::elsewhere, &JumpView::flight, &JumpView::riding, &JumpView::aboard,
                                 &JumpView::airborne, &JumpView::masterOff})
    {
        JumpView no = jump;
        no.*why = true;
        Check(!AsksJump(no), "no jump while the master or the bot does not stand on a floor of the map");
    }
    jump.straight = JUMP_YARDS + 1.0f;
    Check(!AsksJump(jump), "beyond the near move's reach no jump is asked");
    Memo memo;
    Spot const from{MAP_A, 0.0f, 0.0f, 20.0f, true};
    Spot const to{MAP_A, 8.0f, 0.0f, 0.0f, true};
    Check(!JumpTried(memo, from, to), "the first ask from a spot");
    memo.jumpFrom = from;
    memo.jumpTo = to;
    Check(JumpTried(memo, from, to), "no second try from the same spot");
    Check(!JumpTried(memo, {MAP_A, 5.0f, 0.0f, 20.0f, true}, to), "the bot moved: asked again");
    Check(!JumpTried(memo, from, {MAP_A, 8.0f, 0.0f, 10.0f, true}), "the master moved in height: asked again");

    std::printf("follow-far: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
