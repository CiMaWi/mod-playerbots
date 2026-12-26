/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Warsong's own situations, each with its opposite (src/Bot/Battleground/Maps/WarsongRules.h).
// g++ -std=c++20 -I src/Bot/Battleground -I src/Bot/Battleground/Maps tests/bg-warsong-selftest.cpp -o /tmp/bg-warsong
// && /tmp/bg-warsong

#include <array>
#include <cstdio>

#include "SideMuster.h"
#include "WarsongRules.h"

using namespace BgSide;

namespace
{
constexpr Point OUR_STAND = {1539.0f, 1481.0f};
constexpr Point THEIR_STAND = {916.0f, 1434.0f};
constexpr Point FIELD = {1227.0f, 1476.0f};
constexpr std::array<Point, 2> SPOTS = {Point{1529.0f, 1456.0f}, Point{1496.0f, 1467.0f}};
constexpr uint32_t MINUTE_MS = 60000;
constexpr uint32_t PRESS_FROM_MS = 8 * MINUTE_MS;
constexpr size_t TEN = 10;
constexpr Aim EVEN;
constexpr Aim MUST = {AimKind::MustScore, 0};
constexpr Aim LEAD = {AimKind::KeepLead, 0};

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

struct Scene
{
    SideState State;
    Flag Ours;
    Flag Theirs;
    CarrierSpot Spot;
    std::vector<Point> Foes;

    // Our carrier at `carrier` with this many friends beside it
    explicit Scene(Point const& carrier, int friends)
    {
        State.NowMs = 10 * MINUTE_MS;
        State.Home = OUR_STAND;
        for (int i = 0; i <= friends; ++i)
        {
            Member member;
            member.Id = static_cast<MemberId>(i + 1);
            member.At = carrier;
            State.Members.push_back(member);
        }
        Ours = {Side::Us, FlagState::Carried, THEIR_STAND, Side::Them, NO_MEMBER, 0, {}};
        Theirs = {Side::Them, FlagState::Carried, carrier, Side::Us, 1, 0, {}};
        auto const count = [this](float within)
        {
            return [this, within](Point const& point)
            {
                Crowd crowd;
                for (Point const& foe : Foes)
                    crowd.Number += Straight(foe, point) <= within;
                return crowd;
            };
        };
        State.Enemies = count(AT_PLACE);
        State.EnemiesClose = count(CLOSE);
    }

    Scene(Scene const&) = delete;
    Scene& operator=(Scene const&) = delete;

    void Stand(Point const& at)
    {
        Theirs.At = at;
        for (Member& member : State.Members)
            member.At = at;
    }

    Point Goal() { return CarryTo(State, Ours, Theirs, SPOTS, Spot); }
};

bool Same(Point const& a, Point const& b) { return Straight(a, b) < 0.5f; }

void TestCapture()
{
    Scene scene(FIELD, 2);
    Check(Same(scene.Goal(), SPOTS[0]), "our flag is out: the carrier hides");
    scene.Ours.State = FlagState::Home;
    Check(Same(scene.Goal(), OUR_STAND), "our flag is home: the carrier brings theirs in");

    Scene dropped(SPOTS[0], 2);
    dropped.Ours.State = FlagState::Dropped;
    dropped.Ours.At = FIELD;
    dropped.Ours.ReturnsAtMs = dropped.State.NowMs + 9000;
    Check(Same(dropped.Goal(), SPOTS[0]), "it lies for nine seconds more: the carrier stays hidden");
    dropped.State.Members[2].At = FIELD;
    Check(Same(dropped.Goal(), OUR_STAND), "one of ours stands at it: go to the stand");
    dropped.State.Members[2].Alive = false;
    Check(Same(dropped.Goal(), SPOTS[0]), "the dead return nothing");
    dropped.Ours.ReturnsAtMs = dropped.State.NowMs + 5000;
    Check(Same(dropped.Goal(), OUR_STAND), "home by the time the carrier is there: go");

    Scene away(SPOTS[0], 2);
    away.Ours.State = FlagState::Away;
    Check(Same(away.Goal(), SPOTS[0]), "a flag that is not back yet is not at home");
}

void TestSpots()
{
    Scene scene(SPOTS[0], 2);
    scene.Foes.assign(4, SPOTS[0]);
    Check(Same(scene.Goal(), SPOTS[0]), "just arrived: no hopping");
    scene.State.NowMs += SPOT_LEAST_MS;
    scene.Foes.assign(3, SPOTS[0]);
    Check(Same(scene.Goal(), SPOTS[0]), "three against three: stay");
    scene.State.Members[2].Alive = false;
    scene.Foes.assign(3, SPOTS[0]);
    Check(Same(scene.Goal(), SPOTS[1]), "one of them is dead: too many, the other spot");
    Check(Same(scene.Goal(), SPOTS[1]), "on the way it keeps its choice");
    scene.Stand(SPOTS[1]);
    scene.Goal();
    scene.State.NowMs += 5 * SPOT_LEAST_MS;
    Check(Same(scene.Goal(), SPOTS[1]), "they stay where they were: it does not walk back into them");
    scene.Foes.assign(3, SPOTS[1]);
    Check(Same(scene.Goal(), SPOTS[0]), "they came after it: back to the first");
    scene.Stand(SPOTS[0]);
    scene.Foes.assign(3, SPOTS[0]);
    Check(Same(scene.Goal(), SPOTS[0]), "its time at a spot begins there");

    Scene both(SPOTS[0], 2);
    both.Goal();
    both.State.NowMs += SPOT_LEAST_MS;
    both.Foes.assign(4, SPOTS[0]);
    both.Foes.insert(both.Foes.end(), 6, SPOTS[1]);
    Check(Same(both.Goal(), SPOTS[0]), "more of them wait at the other: stay");

    // From the stand back to the spot: the time there begins anew
    Scene again(SPOTS[0], 2);
    again.Goal();
    again.State.NowMs += SPOT_LEAST_MS;
    again.Stand(OUR_STAND);
    again.Goal();
    again.Stand(SPOTS[0]);
    again.Foes.assign(4, SPOTS[0]);
    Check(Same(again.Goal(), SPOTS[0]), "back from the stand it does not leave at once");
}

void TestNumbers()
{
    MapRules const base;
    auto const escorts = [&](std::optional<uint32_t> bothOut, Aim const& aim)
    { return WarsongRulesFor(base, bothOut, aim, TEN).Escorts; };
    Check(escorts({}, EVEN) == base.Escorts && escorts({}, MUST) == base.Escorts, "one flag out: as always");
    Check(escorts(MINUTE_MS, EVEN) == 2, "both out: three stay together with the flag");
    Check(escorts(PRESS_FROM_MS - 1, EVEN) == 2 && escorts(PRESS_FROM_MS, EVEN) == 1,
          "before the danger grows the others go");
    Check(escorts(MINUTE_MS, MUST) == 1, "must score: everybody but one goes");
    Check(escorts(MINUTE_MS, LEAD) == 4 && escorts(PRESS_FROM_MS, LEAD) == 4, "a lead to keep: five with the flag");
    Check(
        RoomPurpose(MapRules(), MINUTE_MS, EVEN) == Purpose::Room && RoomPurpose(MapRules(), {}, MUST) == Purpose::Room,
        "with time left one more than the defenders");
    Check(WarsongRulesFor(base, MINUTE_MS, LEAD, 5).Escorts == base.Escorts, "five a side cannot spare four");
    Check(RoomPurpose(MapRules(), MINUTE_MS, MUST) == Purpose::Fight, "who must score goes in when even");
    Check(RoomPurpose(MapRules(), PRESS_FROM_MS, EVEN) == Purpose::Fight, "late even is enough");
}

// Both flags out, ten alive: the numbers as tasks
void TestTasks()
{
    auto const wanted =
        [](std::optional<uint32_t> bothOut, Aim const& aim, TaskKind kind, FlagState ours = FlagState::Carried)
    {
        Scene scene(SPOTS[0], 9);
        scene.Ours.State = ours;
        if (ours == FlagState::Dropped)
            scene.Ours.ReturnsAtMs = scene.State.NowMs + 9000;
        scene.Theirs.CarryTo = scene.Goal();
        scene.State.Flags = {scene.Ours, scene.Theirs};
        MapRules rules;
        rules.Middle = FIELD;
        for (Task const& task : ListTasks(scene.State, WarsongRulesFor(rules, bothOut, aim, TEN), aim))
            if (task.Key.Kind == kind)
                return Same(task.At, kind == TaskKind::Carry ? SPOTS[0] : task.At) ? int(task.Wanted) : -1;
        return 0;
    };
    Check(wanted(MINUTE_MS, EVEN, TaskKind::Carry) == 1 && wanted(MINUTE_MS, EVEN, TaskKind::Escort) == 2 &&
              wanted(MINUTE_MS, EVEN, TaskKind::Recover) == 7,
          "three with the flag, seven together");
    Check(wanted(PRESS_FROM_MS, EVEN, TaskKind::Recover) == 8, "eight go when it presses");
    Check(wanted(MINUTE_MS, LEAD, TaskKind::Escort) == 4 && wanted(MINUTE_MS, LEAD, TaskKind::Recover) == 5,
          "five and five with a lead");
    for (Aim const& aim : {EVEN, MUST, LEAD})
        Check(
            wanted(MINUTE_MS, aim, TaskKind::Recover, FlagState::Dropped) == wanted(MINUTE_MS, aim, TaskKind::Recover),
            "our flag falls: the hunters stay on it");
    Check(wanted({}, EVEN, TaskKind::Recover, FlagState::Dropped) == 2, "with one flag out two are enough for it");
}

void TestChase()
{
    auto const turns = [](int enemies, int mates, float own, float enemy, float home, bool before = false)
    { return Turns({enemies, mates, own, enemy, home, true}, before); };
    Check(turns(1, 0, 90, 100, 300), "alone with one behind it turns");
    Check(!turns(2, 0, 90, 100, 300) && !turns(1, 1, 90, 100, 300), "not on two, not with a mate there");
    Check(!turns(1, 0, 90, 100, 50), "nearly there it runs");
    Check(!turns(1, 0, 40, 60, 300) && !turns(1, 0, 60, 100, 300), "nor when it would lose");
    Check(turns(1, 0, 40, 60, 300, true) && !turns(1, 0, 20, 60, 300, true), "it ends the fight unless it is losing");
    Check(!Turns({1, 0, 90, 100, 300, false}, false), "one who is after somebody else is no pursuer");
}

void TestCompany()
{
    constexpr uint32_t most = 15000;
    auto const waits = [](int with, int behind, int hunters, float home, uint32_t waited)
    { return WaitsForCompany({with, behind, hunters, home, waited}, most); };
    Check(waits(0, 3, 0, 500, 0) && waits(1, 1, 0, 500, 14000), "the carrier waits for two");
    Check(!waits(2, 3, 0, 500, 0), "with two beside it, it goes");
    Check(!waits(0, 1, 0, 500, 0), "one alone is not worth the wait");
    Check(!waits(0, 3, 1, 500, 0), "it runs from whoever is after it");
    Check(!waits(0, 3, 0, 100, 0) && !waits(0, 3, 0, 500, most), "not when nearly there, not for ever");
    Check(!WaitsForCompany({0, 3, 0, 500, 0}, 0), "the rule is off");

    WaitClock clock;
    clock.Wait(1000);
    Check(clock.WaitedMs(5000) == 4000, "four seconds at the first stop");
    clock.Wait(5000);
    clock.GoOn();
    Check(clock.WaitedMs(9000) == 4000, "a fight does not count");
    clock.Wait(20000);
    Check(clock.WaitedMs(23000) == 7000, "a second stop on the same trip adds up");
    clock.Wait(23000);
    clock.Start();
    Check(clock.WaitedMs(90000) == 0, "the next trip starts at nought");
}

void TestMeeting()
{
    auto const turns = [](int ours, int theirs, uint8_t margin, bool before = false, bool fights = false)
    { return GivesWay({ours, theirs, fights}, margin, before); };
    auto const crowds = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X > 100 ? 4 : 1)}; };
    Check(BackTo({0, 0}, 3, {{30, 0}, {-90, 0}, {-60, 0}}, crowds)->X == -60, "back to the nearest out of the meeting");
    Check(!BackTo({60, 0}, 3, {{120, 0}, {70, 0}}, crowds), "not to people who stand among more");
    Check(MayTurn(1, false) && MayTurn(2, true) && !MayTurn(2, false), "twice, and the second time to its end");
    Check(!BackTo({0, 0}, 3, {{-300, 0}}, crowds), "nor across the whole map");
    Check(turns(1, 2, 1) && turns(3, 5, 2), "it turns back before more than it can take on");
    Check(!turns(2, 2, 1) && !turns(3, 4, 2), "even, or fewer than the margin, it goes on");
    Check(turns(3, 4, 2, true) && !turns(4, 4, 2, true), "once back it stays until they are as many");
    Check(!turns(1, 5, 1, true, true), "who fights already fights on");
    Check(!turns(1, 5, 0), "the rule is off");
}

void TestMusterKeeps()
{
    Point const at = {300.0f, 0.0f};
    Point const goal = {900.0f, 0.0f};
    std::vector<Muster::Goer> goers;
    for (MemberId id = 1; id <= 7; ++id)
        goers.push_back({id, {500.0f, 0.0f}, true, goal});
    goers[6].At = {400.0f, 0.0f};
    auto const waiting = [&](Muster& muster, int keeps, uint32_t nowMs)
    { return muster.Waiting(goers, at, 5, 20000, nowMs, keeps); };
    Muster loose;
    Check(waiting(loose, 0, 1000).empty(), "without the rule one alone behind the others goes on");
    Muster close;
    Check(waiting(close, 3, 1000) == std::vector<MemberId>({7}), "with it that one turns back");
    for (size_t i = 0; i < 4; ++i)
        goers[i].Alive = false;
    Check(waiting(close, 3, 6000).size() == 3, "two who are left of a group turn back, too");
    goers[4].At = goers[5].At = {800.0f, 0.0f};
    Check(waiting(close, 3, 11000) == std::vector<MemberId>({7}), "unless they are nearly there");

    // Two held up long enough go as two, and are not called back at once
    for (Muster::Goer& goer : goers)
        goer = {goer.Id, {100.0f, 0.0f}, true, goal};
    goers[0].At = goers[1].At = at;
    Muster few;
    waiting(few, 3, 1000);
    Check(waiting(few, 3, 61000).size() == 5, "after a long wait two go");
    goers[0].At = goers[1].At = {500.0f, 0.0f};
    Check(waiting(few, 3, 66000).size() == 5, "and go on");
}

void TestHangs()
{
    constexpr Spot ledge = {{1057.1f, 1393.1f}, 339.5f};
    constexpr Spot landing = {{1075.2f, 1398.6f}, 323.7f};
    Check(HangsBetween(ledge, landing, {{1070.95f, 1397.33f}, 331.07f}), "a jump broken off half way hangs");
    Check(!HangsBetween(ledge, landing, ledge) && !HangsBetween(ledge, landing, landing), "at its ends nobody does");
    Check(!HangsBetween(ledge, landing, {{1066.0f, 1410.0f}, 331.0f}), "nor beside its way");
    Check(!HangsBetween(ledge, landing, {{1066.0f, 1396.0f}, 317.0f}), "nor on the ground below");
}
}  // namespace

int main()
{
    TestCapture();
    TestSpots();
    TestNumbers();
    TestTasks();
    TestChase();
    TestCompany();
    TestMeeting();
    TestMusterKeeps();
    TestHangs();
    std::printf("bg-warsong selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
