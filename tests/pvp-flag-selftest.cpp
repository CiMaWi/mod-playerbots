/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of a bot's PvP flag (src/Ai/World/Pvp/PvpFlagRules.h, WP58) against a small copy of the core's flag:
// the request, the timer of a hostile act and its end after 305 s. Every set of reasons, clear or not, a death, the
// switch, forced ground, a fight, a taxi and the login. Then the bot's own choice (WP59): every fact of the raise and
// of the drop, and the wish kept at login. Build (module root):
//   clang++ -std=c++20 -Wall -Wextra -I src/Ai/World/Pvp tests/pvp-flag-selftest.cpp
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "PvpFlagRules.h"

using namespace WorldPvp;

namespace
{
constexpr uint32_t SECOND = 1000;
constexpr uint32_t TICK_MS = 100;
constexpr uint32_t CORE_TIMER_MS = 305 * SECOND;
constexpr uint8_t ALL_REASONS = 31;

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

struct Row
{
    std::string source;
    uint8_t reasons;
    uint32_t seconds;
    uint32_t ms;
};

// The bot and the core's side of its flag (HandleTogglePvP, UpdatePvP, UpdatePvPFlag)
struct World
{
    FlagState state;
    bool on = true;
    bool forcedGround = false;
    bool alive = true;
    bool enemy = false;
    uint32_t zone = 1;
    bool wish = false;
    bool flagged = false;
    bool timer = false;
    uint32_t timerMs = 0;
    uint32_t nowMs = 0;
    uint32_t requests = 0;
    uint32_t enemyAsks = 0;
    uint32_t unflaggedTicks = 0;  // ticks that began with the wish up and the flag gone
    std::vector<Row> rows;

    // A clock that wraps during the test
    explicit World(uint32_t startMs = 0xFFFFFFFFu - 5 * SECOND) : nowMs(startMs) {}

    void Hit()
    {
        flagged = true;
        timer = true;
        timerMs = nowMs;
    }

    void Taxi()
    {
        if (timer)
            flagged = timer = false;
    }

    void Request(bool up)
    {
        ++requests;
        wish = up;
        if (up)
        {
            flagged = true;
            timer = false;
        }
        else if (!forcedGround && flagged)
        {
            timer = true;
            timerMs = nowMs;
        }
    }

    void Tick()
    {
        nowMs += TICK_MS;
        if (flagged && timer && !forcedGround && nowMs - timerMs >= CORE_TIMER_MS)
            flagged = timer = false;
        unflaggedTicks += wish && !flagged;
        if (!on || FlagRests(state, zone, nowMs))
            return;
        FlagTurn const turn = FlagStep(state, {forcedGround, alive, wish, flagged, timer}, zone, nowMs,
                                       [this]()
                                       {
                                           ++enemyAsks;
                                           return enemy;
                                       });
        if (turn.request != FlagRequest::None)
            Request(turn.request == FlagRequest::Up);
        if (turn.row)
            rows.push_back({turn.row, turn.reasons, turn.seconds, nowMs});
    }

    void Run(uint32_t ms)
    {
        for (uint32_t gone = 0; gone < ms; gone += TICK_MS)
            Tick();
    }

    bool Raise(FlagReason reason) { return RaiseReason(state, reason, on); }
    void Drop(FlagReason reason) { DropReason(state, reason); }
    void RaiseAll(uint8_t reasons)
    {
        for (FlagReasonWord const& row : FLAG_REASON_WORDS)
            if (HasReason(reasons, row.reason))
                Raise(row.reason);
    }

    std::string Rows() const
    {
        std::string text;
        for (Row const& row : rows)
            text += (text.empty() ? "" : " ") + row.source + ":" + std::to_string(row.reasons);
        return text;
    }
};

std::string Rows(uint8_t up, uint8_t down)
{
    return "up:" + std::to_string(up) + " wanted_down:" + std::to_string(down) + " down:" + std::to_string(down);
}

// Every set of reasons raises the wish in one update, holds it while one is left, and lets it go by the same rule
void TestReasonSets()
{
    for (uint8_t reasons = 1; reasons <= ALL_REASONS; ++reasons)
    {
        std::string const name = FlagReasonsText(reasons);
        for (FlagReasonWord const& last : FLAG_REASON_WORDS)
        {
            if (!HasReason(reasons, last.reason))
                continue;
            World world;
            world.enemy = true;
            world.RaiseAll(reasons);
            world.Tick();
            Check(world.wish && world.flagged && !world.timer && world.requests == 1, name + ": up in one update");
            world.Run(20 * SECOND);
            Check(world.requests == 1 && world.enemyAsks == 0, name + ": held without a second request or a search");
            for (FlagReasonWord const& row : FLAG_REASON_WORDS)
                if (row.reason != last.reason)
                    world.Drop(row.reason);
            world.Run(20 * SECOND);
            Check(world.wish && world.state.phase == FlagPhase::Held, name + ": " + last.word + " alone holds it");
            world.Drop(last.reason);
            world.Run(60 * SECOND);
            bool const test = last.reason == FlagReason::Test;
            Check(world.wish != test && world.flagged, name + ": beside an enemy the wish stays, but for test");
            world.enemy = false;
            world.Run(12 * SECOND);
            Check(!world.wish && world.Rows() == Rows(reasons, FlagBit(last.reason)),
                  name + ": gone once clear, rows " + world.Rows());
        }
    }
}

// The way down: 10 s clear, broken by an enemy in between, then the core's timer
void TestClear()
{
    World world;
    world.Raise(FlagReason::Willing);
    world.Tick();
    world.Drop(FlagReason::Willing);
    world.Run(8 * SECOND);
    Check(world.wish, "8 s clear are not enough");
    world.enemy = true;
    world.Run(2 * SECOND);
    world.enemy = false;
    world.Run(9 * SECOND);
    Check(world.wish, "an enemy in between starts the 10 s again");
    world.Run(3 * SECOND);
    Check(!world.wish && world.flagged && world.timer, "after 10 s clear the wish goes and the core's timer runs");
    Check(world.rows.back().source == "down" && world.rows.back().seconds >= 19 && world.rows.back().seconds <= 22,
          "the down row has the seconds since the last reason went");
    uint32_t const downMs = world.rows.back().ms;
    uint32_t const requests = world.requests;
    while (world.nowMs - downMs < 300 * SECOND)
        world.Tick();
    Check(world.flagged, "flagged 300 s after the wish went");
    world.Run(6 * SECOND);
    Check(!world.flagged && world.requests == requests, "unflagged after 305 s, no request in between");
    Check(world.enemyAsks <= 25, "the search runs once a second and only on the way down");
}

// A reason that comes back on the way down keeps the wish
void TestBack()
{
    World world;
    world.enemy = true;
    world.Raise(FlagReason::Order);
    world.Tick();
    world.Drop(FlagReason::Order);
    world.Run(30 * SECOND);
    world.Raise(FlagReason::Company);
    world.enemy = false;
    world.Run(60 * SECOND);
    Check(world.wish && world.requests == 1 && world.Rows() == "up:4 wanted_down:4 up:2", "a reason that comes back");
    World quick;
    quick.Raise(FlagReason::Order);
    quick.Drop(FlagReason::Order);
    quick.Run(5 * SECOND);
    Check(!quick.requests && quick.rows.empty(), "raised and dropped before an update: nothing is sent");
    quick.Drop(FlagReason::Test);
    Check(!quick.state.skipsWait, "a reason that does not hold is not dropped");
    World test;
    test.enemy = true;
    test.Raise(FlagReason::Test);
    test.Tick();
    test.Drop(FlagReason::Test);
    test.Raise(FlagReason::Order);
    test.Drop(FlagReason::Order);
    test.Run(30 * SECOND);
    Check(test.wish, "only a test that goes last skips the wait");
}

void TestDeath()
{
    for (bool const heldAtDeath : {false, true})
    {
        World world;
        world.enemy = true;
        world.Raise(FlagReason::Willing);
        world.Tick();
        if (!heldAtDeath)
        {
            world.Drop(FlagReason::Willing);
            world.Run(30 * SECOND);
        }
        world.alive = false;
        world.Run(SECOND);
        Check(world.wish == heldAtDeath, "a death lowers a wish without a reason, not one with a reason");
        world.Drop(FlagReason::Willing);
        world.Run(2 * TICK_MS);
        Check(!world.wish && world.Rows() == Rows(1, 1), "dead beside its enemy: the wish goes at once");
    }
}

// A fight takes the flag 305 s after the last hit; the owner sends the wish again, also on the way down
void TestFight()
{
    for (bool const lowering : {false, true})
    {
        World world;
        world.enemy = true;
        world.Raise(FlagReason::Willing);
        world.Tick();
        if (lowering)
            world.Drop(FlagReason::Willing);
        world.Run(SECOND);
        uint32_t const before = world.requests;
        world.Hit();
        world.Run(320 * SECOND);
        Check(world.flagged && !world.timer && !world.unflaggedTicks && world.requests == before + 1,
              "one hit: still flagged after 320 s by one request");
        for (int i = 0; i < 60; ++i)
        {
            world.Hit();
            world.Run(500);
        }
        Check(world.requests <= before + 12, "30 s of hits: a request every 3 s at most");
        world.Hit();
        world.Taxi();
        world.Run(4 * SECOND);
        Check(world.flagged && world.unflaggedTicks <= 31, "the flag a taxi took is back within 3 s");
    }
    World world;
    world.Hit();
    world.Run(310 * SECOND);
    Check(!world.flagged && !world.requests && world.rows.empty(), "flagged by its own hit, no wish: left to the core");
}

void TestGround()
{
    World world;
    world.forcedGround = true;
    world.flagged = true;
    world.Raise(FlagReason::Objective);
    world.Run(30 * SECOND);
    Check(!world.requests && world.rows.empty(), "forced ground: nothing sent for a reason");
    world.forcedGround = false;
    world.Run(SECOND);
    Check(world.wish && world.requests == 1, "off the forced ground the reason raises the wish");
    world.Drop(FlagReason::Objective);
    world.Run(5 * SECOND);
    world.forcedGround = true;
    world.alive = false;
    world.Run(60 * SECOND);
    Check(world.wish && world.requests == 1, "forced ground: nothing lowered, dead or alive");
    world.alive = true;
    world.forcedGround = false;
    world.Run(9 * SECOND);
    Check(world.wish, "the 10 s start again off the forced ground");
    world.Run(3 * SECOND);
    Check(!world.wish, "and then the wish goes");
}

void TestSwitch()
{
    World world;
    world.on = false;
    world.wish = world.flagged = true;
    for (FlagReasonWord const& row : FLAG_REASON_WORDS)
        Check(!world.Raise(row.reason), std::string("switch off: no reason ") + row.word);
    world.Run(120 * SECOND);
    Check(!world.state.reasons && !world.requests && world.rows.empty() && world.wish, "switch off: a wish stays");
    world.on = true;
    world.Run(15 * SECOND);
    Check(!world.wish && world.Rows() == "wanted_down:0 down:0", "switched on: a wish without a reason goes");
    Check(RealmSetsFlag(false, true) && RealmSetsFlag(false, false) && RealmSetsFlag(true, false) &&
              !RealmSetsFlag(true, true),
          "the realm type sets the flag, but not a persistent bot's with the switch on");
    Check(RealmTakesWish(false, true) && !RealmTakesWish(false, false) && !RealmTakesWish(true, true) &&
              !RealmTakesWish(true, false),
          "the saved wish goes with the switch off, a persistent bot's alone");
}

// A wish without a reason: from the last session, or set by something else later
void TestUnasked()
{
    World login;
    login.wish = login.flagged = true;
    login.Tick();
    Check(login.Rows() == "wanted_down:0", "login: the restored wish is seen at the first update");
    login.enemy = true;
    login.Run(60 * SECOND);
    Check(login.wish, "and stays beside an enemy");
    login.enemy = false;
    login.Run(12 * SECOND);
    Check(!login.wish && login.Rows() == "wanted_down:0 down:0", "and goes once clear");

    World kept;
    kept.wish = kept.flagged = true;
    kept.Raise(FlagReason::Willing);
    kept.Run(60 * SECOND);
    Check(kept.wish && !kept.requests && kept.Rows() == "up:1", "login with a reason: the restored wish is kept");

    World later;
    later.Run(5 * SECOND);
    later.Request(true);
    later.Run(50 * SECOND);
    Check(later.rows.empty(), "a wish set later is not seen before the minute");
    later.Run(10 * SECOND);
    Check(later.Rows() == "wanted_down:0", "but at the minute");

    World moved;
    moved.Run(5 * SECOND);
    moved.Request(true);
    moved.zone = 2;
    moved.Tick();
    Check(moved.Rows() == "wanted_down:0", "or at a new zone");

    World idle;
    idle.Run(600 * SECOND);
    Check(!idle.requests && !idle.enemyAsks && idle.rows.empty(), "a bot with nothing to do asks nothing");

    World tested;
    tested.enemy = true;
    tested.Raise(FlagReason::Test);
    tested.Tick();
    tested.Drop(FlagReason::Test);
    tested.Run(SECOND);
    Check(!tested.wish, "a test's reason goes at once");
    tested.Request(true);
    tested.Run(90 * SECOND);
    Check(tested.wish && tested.state.phase == FlagPhase::Lowering, "a wish found after a test waits like any other");

    World taken;
    taken.enemy = true;
    taken.Raise(FlagReason::Order);
    taken.Tick();
    taken.Request(false);
    taken.Tick();
    Check(taken.wish && taken.requests == 3, "a wish something else took is sent again while a reason holds");
    taken.Drop(FlagReason::Order);
    taken.Tick();
    taken.Request(false);
    taken.Run(5 * SECOND);
    Check(!taken.wish && taken.state.phase == FlagPhase::Idle && taken.requests == 4, "and left on the way down");
}

// The raise: of all sets of its yes-or-no facts exactly one raises the flag, and then only above the line by the margin
void TestRaise()
{
    constexpr int SETS = 1 << 8;
    constexpr int WANTED = 1 | 4;  // it sets out and is alive, and nothing else holds
    for (int bits = 0; bits < SETS; ++bits)
    {
        RaiseFacts facts;
        facts.setsOut = bits & 1;
        facts.afterDanger = bits & 2;
        facts.alive = bits & 4;
        facts.inCombat = bits & 8;
        facts.enemyInView = bits & 16;
        facts.prohibitedZone = bits & 32;
        facts.company = bits & 64;
        facts.groupGoal = bits & 128;
        facts.value = 80.0;
        facts.line = 60.0;
        Check(RaisesWilling(facts) == (bits == WANTED), "raise: facts " + std::to_string(bits));
    }
    RaiseFacts facts;
    facts.setsOut = true;
    int raised = 0;
    for (double const margin : {0.0, 10.0, 40.0, 100.0})
        for (double const line : {0.0, 20.0, 60.0, 100.0})
            for (int value = 0; value <= 100; ++value)
            {
                facts.value = value;
                facts.line = line;
                facts.margin = margin;
                bool const raises = RaisesWilling(facts);
                raised += raises;
                std::string const where =
                    std::to_string(value) + " over " + std::to_string(line) + " by " + std::to_string(margin);
                Check(raises == (value > line + margin), "raise: " + where);
                DropFacts drop;
                drop.value = facts.value;
                drop.line = facts.line;
                Check(!raises || !DropsWilling(drop), "raise: not taken back at once, " + where);
                Check(!raises || line < 100.0, "raise: never with the line at the scale's top");
            }
    Check(raised > 0, "raise: some values raise the flag");
}

// The drop: each fact alone takes the choice back, and so does a value below the line; at the line it stays
void TestDrop()
{
    for (int bits = 0; bits < 8; ++bits)
        for (double const value : {59.99, 60.0, 60.01, 100.0})
        {
            DropFacts facts;
            facts.leavesFight = bits & 1;
            facts.killedByPlayer = bits & 2;
            facts.company = bits & 4;
            facts.value = value;
            facts.line = 60.0;
            Check(DropsWilling(facts) == (bits != 0 || value < 60.0),
                  "drop: facts " + std::to_string(bits) + " value " + std::to_string(value));
        }
    // Taken back beside its enemy the flag stays up, and the row says so
    World world;
    world.Raise(FlagReason::Willing);
    world.Run(SECOND);
    world.enemy = true;
    world.Drop(FlagReason::Willing);
    world.Run(120 * SECOND);
    Check(world.wish && world.flagged && world.Rows() == "up:1 wanted_down:1",
          "drop: beside its enemy the flag stays up, rows " + world.Rows());
}

// The wish the core restored at login is the bot's choice only with its own value back and above its line
void TestLoginWish()
{
    for (int bits = 0; bits < 4; ++bits)
        for (double const value : {0.0, 59.0, 60.0, 61.0})
        {
            bool const wish = bits & 1;
            bool const restored = bits & 2;
            Check(KeepsWish(wish, restored, value, 60.0) == (bits == 3 && value > 60.0),
                  "login wish: facts " + std::to_string(bits) + " value " + std::to_string(value));
        }
}

// The amount of a row: both numbers come back whole
void TestNumbers()
{
    constexpr int64_t MASK = (1 << FLAG_NUMBER_BITS) - 1;
    bool whole = true;
    for (int value = 0; value <= 1000; value += 7)
        for (int line = 0; line <= 1000; line += 11)
        {
            int64_t const packed = FlagNumbers(value + 0.3, line + 0.3);
            whole = whole && (packed & MASK) == value && (packed >> FLAG_NUMBER_BITS) == line;
        }
    Check(whole, "numbers: value and line packed and read back");
    int64_t const outside = FlagNumbers(-5.0, 5000.0);
    Check((outside & MASK) == 0 && (outside >> FLAG_NUMBER_BITS) == MASK, "numbers: outside the bits, cut");
}

void TestChose()
{
    bool right = true;
    for (uint8_t reasons = 0; reasons <= ALL_REASONS; ++reasons)
        for (bool const atObjective : {false, true})
            right = right &&
                    ChoseToFight(reasons, atObjective) == (HasReason(reasons, FlagReason::Willing) ||
                                                           (HasReason(reasons, FlagReason::Objective) && atObjective));
    Check(right, "chose: its own mood, or an objective only while it is there for it");
}

void TestWords()
{
    Check(FlagReasonsText(0) == "none" && FlagReasonsText(5) == "willing,order" &&
              FlagReasonsText(ALL_REASONS) == "willing,company,order,objective,test",
          "the reasons' words");
}
}  // namespace

int main()
{
    TestReasonSets();
    TestClear();
    TestBack();
    TestDeath();
    TestFight();
    TestGround();
    TestSwitch();
    TestUnasked();
    TestRaise();
    TestDrop();
    TestLoginWish();
    TestNumbers();
    TestChose();
    TestWords();
    std::printf("pvp-flag: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
