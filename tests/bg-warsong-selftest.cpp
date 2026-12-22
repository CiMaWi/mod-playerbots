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

#include "WarsongRules.h"

using namespace BgSide;

namespace
{
constexpr Point OUR_STAND = {1539.0f, 1481.0f};
constexpr Point THEIR_STAND = {916.0f, 1434.0f};
constexpr Point FIELD = {1227.0f, 1476.0f};
constexpr std::array<Point, 3> SPOTS = {Point{1529.0f, 1456.0f}, Point{1540.0f, 1476.0f}, Point{1496.0f, 1467.0f}};
constexpr uint32_t MINUTE_MS = 60000;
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
    int Foes = 0;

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
        State.Enemies = [this](Point const&)
        {
            Crowd crowd;
            crowd.Number = static_cast<uint8_t>(Foes);
            return crowd;
        };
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
}

void TestSpots()
{
    Scene scene(SPOTS[0], 2);
    scene.Foes = 4;
    Check(Same(scene.Goal(), SPOTS[0]), "just arrived: no hopping");
    scene.State.NowMs += SPOT_LEAST_MS;
    scene.Foes = 3;
    Check(Same(scene.Goal(), SPOTS[0]), "three against three: stay");
    scene.Foes = 4;
    Check(Same(scene.Goal(), SPOTS[1]), "found by more than they can bear: the next spot");
    Check(Same(scene.Goal(), SPOTS[1]), "on the way it keeps its choice");
    scene.Theirs.At = SPOTS[1];
    for (Member& member : scene.State.Members)
        member.At = SPOTS[1];
    scene.Goal();
    scene.State.NowMs += SPOT_LEAST_MS;
    scene.Goal();
    scene.Theirs.At = SPOTS[2];
    for (Member& member : scene.State.Members)
        member.At = SPOTS[2];
    scene.Goal();
    scene.State.NowMs += SPOT_LEAST_MS;
    Check(Same(scene.Goal(), SPOTS[0]), "after the third the first again");
}

void TestNumbers()
{
    MapRules const base;
    auto const escorts = [&](std::optional<uint32_t> bothOut, Aim const& aim)
    { return WarsongRulesFor(base, bothOut, aim).Escorts; };
    Check(escorts({}, EVEN) == base.Escorts && escorts({}, MUST) == base.Escorts, "one flag out: as always");
    Check(escorts(MINUTE_MS, EVEN) == 2, "both out: three stay together with the flag");
    Check(escorts(PRESS_FROM_MS - 1, EVEN) == 2 && escorts(PRESS_FROM_MS, EVEN) == 1,
          "before the danger grows the others go");
    Check(escorts(MINUTE_MS, MUST) == 1, "must score: everybody but one goes");
    Check(escorts(MINUTE_MS, LEAD) == 4 && escorts(PRESS_FROM_MS, LEAD) == 4, "a lead to keep: five with the flag");
    Check(RoomPurpose(MINUTE_MS, EVEN) == Purpose::Room && RoomPurpose({}, MUST) == Purpose::Room,
          "with time left one more than the defenders");
    Check(RoomPurpose(PRESS_FROM_MS, EVEN) == Purpose::Fight, "late even is enough");
}

// Both flags out, ten alive: the numbers as tasks
void TestTasks()
{
    auto const wanted = [](std::optional<uint32_t> bothOut, Aim const& aim, TaskKind kind)
    {
        Scene scene(SPOTS[0], 9);
        scene.Theirs.CarryTo = scene.Goal();
        scene.State.Flags = {scene.Ours, scene.Theirs};
        MapRules rules;
        rules.Middle = FIELD;
        for (Task const& task : ListTasks(scene.State, WarsongRulesFor(rules, bothOut, aim), aim))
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
}
}  // namespace

int main()
{
    TestCapture();
    TestSpots();
    TestNumbers();
    TestTasks();
    std::printf("bg-warsong selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
