/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// clang++ -std=c++20 -I src/Bot/Battleground -I src/Bot/Battleground/Maps tests/bg-strand-selftest.cpp

#include <cstdio>

#include "SideAssign.h"
#include "StrandRules.h"

using namespace BgSide;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

Strand::Field Round(bool attack)
{
    Strand::Field field;
    field.Attack = attack;
    field.Runs = true;
    field.SecondsLeft = 600;
    std::array<Point, Strand::GATES> const at = {
        {{1000, 100}, {1000, -100}, {800, 100}, {800, -100}, {600, 0}, {400, 0}}};
    for (int i = 0; i < Strand::GATES; ++i)
        field.Gates[i] = {at[i], {at[i].X + 100, at[i].Y}, {at[i].X + 40, at[i].Y}, {at[i].X - 40, at[i].Y}, at[i], 2};

    field.Graveyards = {{{{900, 150}}, {{900, -150}}, {{700, 0}}}};
    field.Parks = {{{{1200, 100}}, {{1200, -100}}, {{950, 200}}, {{950, -200}}}};
    field.Relic = {350, 0};
    return field;
}

SideState Army(int count, Point const& at)
{
    SideState state;
    state.NowMs = 1000;
    for (int i = 0; i < count; ++i)
    {
        Member member;
        member.Id = static_cast<MemberId>(i + 1);
        member.At = at;
        state.Members.push_back(member);
    }

    return state;
}

std::vector<Task> Plan(SideState const& state, Strand::Field const& field, Strand::Rules const& rules = {})
{
    Strand::Gatherings gatherings;
    return Strand::Tasks(state, field, rules, gatherings);
}

Task const* Find(std::vector<Task> const& tasks, TaskKind kind, int place)
{
    for (Task const& task : tasks)
    {
        if (task.Key.Kind == kind && task.Key.Place == place)
            return &task;
    }

    return nullptr;
}

int Hands(std::vector<Task> const& tasks)
{
    int hands = 0;
    for (Task const& task : tasks)
        hands += task.Wanted;

    return hands;
}

void TestAttack()
{
    Strand::Field field = Round(true);
    SideState state = Army(15, {1200, 0});
    field.Parks[0].Waiting = field.Parks[1].Waiting = 2;
    std::vector<Task> tasks = Plan(state, field);
    Task const* const crew = Find(tasks, TaskKind::Crew, Strand::PARK);
    Check(crew && crew->Wanted == 2 && Find(tasks, TaskKind::Crew, Strand::PARK + 1), "both parks get drivers");
    Task const* company = Find(tasks, TaskKind::Escort, 0);
    Check(company && company->Wanted == 7 && Find(tasks, TaskKind::Guard, 1)->Wanted == 4,
          "the others go along, and a few keep the other lane busy");
    Check(!Find(tasks, TaskKind::Take, Strand::GRAVEYARD), "no graveyard is open yet");
    Check(!Find(tasks, TaskKind::CarryBomb, 0), "with engines nobody carries bombs");
    Check(Hands(tasks) == 15, "everybody has something to do");

    tasks = Plan(Army(9, {1200, 0}), field);
    Check(Find(tasks, TaskKind::Guard, 1)->Wanted == 2 && Find(tasks, TaskKind::Escort, 0)->Wanted == 3,
          "of nine only two keep it busy");

    Strand::Rules oneLane;
    oneLane.SecondLaneHands = 0;
    tasks = Plan(state, field, oneLane);
    Check(!Find(tasks, TaskKind::Guard, 1) && Find(tasks, TaskKind::Escort, 0)->Wanted == 11, "or all go on one lane");
    tasks = Plan(state, field);
    company = Find(tasks, TaskKind::Escort, 0);

    Strand::Rules inCompany;
    inCompany.CompanyHands = 8;
    tasks = Plan(state, field, inCompany);
    Check(Find(tasks, TaskKind::Escort, 0)->WaitsAt && Find(tasks, TaskKind::Crew, Strand::PARK)->DriveTo->X == 1100,
          "the company gathers, and the engines wait for it");
    for (int i = 0; i < 3; ++i)
        state.Members[i].At = {1040, 100};

    Check(!Find(Plan(state, field, inCompany), TaskKind::Escort, 0)->WaitsAt, "who is there gets help at once");
    state = Army(15, {1200, 0});
    tasks = Plan(state, field);
    company = Find(tasks, TaskKind::Escort, 0);

    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.Y > 0 ? 3 : 0), 0, 0, 0}; };
    Check(Find(Plan(state, field), TaskKind::Escort, 1), "the lane with fewer defenders");
    state.Members[0].Holds = company->Key;
    Check(Find(Plan(state, field), TaskKind::Escort, 0), "the company does not turn round for a few more");
    state.Members[0].Holds.reset();
    field.Gates[0].State = Strand::GateState::Damaged;
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.Y > 0 ? 1 : 0), 0, 0, 0}; };
    Check(Find(Plan(state, field), TaskKind::Escort, 0), "a damaged gate is gone on with");

    state.Enemies = [](Point const&) { return Crowd(); };
    field.Gates[0].State = Strand::GateState::Broken;
    tasks = Plan(state, field);
    Check(Find(tasks, TaskKind::Take, Strand::GRAVEYARD) && Find(tasks, TaskKind::Take, Strand::GRAVEYARD + 1) &&
              !Find(tasks, TaskKind::Take, Strand::GRAVEYARD + 2),
          "the graveyards behind the first line");
    Check(Find(tasks, TaskKind::Escort, 2), "and on to the second line");
    field.Parks[0].Waiting = field.Parks[1].Waiting = 0;
    Check(Find(Plan(state, field), TaskKind::CarryBomb, 2), "without engines bombs");

    field.Gates[3].State = field.Gates[4].State = field.Gates[5].State = Strand::GateState::Broken;
    tasks = Plan(state, field);
    Check(tasks.size() == 1 && tasks[0].Key.Place == Strand::RELIC && tasks[0].Wanted == 15, "all to the relic");
    Check(Plan(Army(0, {0, 0}), field).empty(), "nobody, nothing");
}

void TestDefence()
{
    Strand::Field field = Round(false);
    SideState state = Army(15, {800, 0});
    std::vector<Task> tasks = Plan(state, field);
    Task const* first = Find(tasks, TaskKind::Guard, 0);
    Task const* second = Find(tasks, TaskKind::Guard, 1);
    Check(first && second && first->Wanted + second->Wanted == 11 && first->Wanted - second->Wanted == 1,
          "the same at both gates while nothing shows");
    Check(Find(tasks, TaskKind::Gunner, 0) && Find(tasks, TaskKind::Gunner, 1), "guns at both");
    field.Gates[0].GunsLeft = 0;
    field.Gates[1].GunsLeft = 1;
    tasks = Plan(state, field);
    Check(!Find(tasks, TaskKind::Gunner, 0) && Find(tasks, TaskKind::Gunner, 1)->Wanted == 1, "nobody for a dead gun");

    field.TheirEngines = {{1060, -110}, {1050, -90}};
    tasks = Plan(state, field);
    second = Find(tasks, TaskKind::Guard, 1);
    Check(!Find(tasks, TaskKind::Guard, 0) && second, "the defence goes where the engines are");
    Task const* const hunt = Find(tasks, TaskKind::HuntEngine, 1);
    Check(hunt && hunt->Wanted == 5 && hunt->At.Y == -90, "a third hunts the one nearest to the gate");
    Check(Hands(tasks) == 15, "everybody has something to do");

    Check(second && second->At.Y == -90 && second->WaitsAt->X == 960, "its guards gather behind it and go out");
    Strand::Rules sally;
    sally.SallyHands = 0;
    sally.SalliesOut = false;
    Check(Find(Plan(state, field, sally), TaskKind::Guard, 1)->At.X == 960, "or wait behind it");
    sally.SalliesOut = true;
    sally.HunterShare = 1;
    tasks = Plan(state, field, sally);
    Check(Find(tasks, TaskKind::HuntEngine, 1)->Wanted == 15, "or everybody goes for the engine");
    sally.HunterShare = 3;
    Check(Find(Plan(state, field, sally), TaskKind::Guard, 1)->At.Y == -90, "or the guards meet it");
    sally.SallyHands = 9;
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X == 1040 ? 8 : 0), 0, 0, 0}; };
    tasks = Plan(state, field, sally);
    Check(Find(tasks, TaskKind::HuntEngine, 1)->WaitsAt && Find(tasks, TaskKind::Guard, 1)->WaitsAt,
          "they gather behind the gate first");
    for (int i = 0; i < 9; ++i)
        state.Members[i].At = field.Gates[1].Behind;

    Check(!Find(Plan(state, field, sally), TaskKind::HuntEngine, 1)->WaitsAt, "and go when enough are there");
    state.Members[0].At = {800, 0};
    Check(Find(Plan(state, field, sally), TaskKind::HuntEngine, 1)->WaitsAt.has_value(), "one more than they");
    state.Enemies = [](Point const&) { return Crowd(); };
    Check(!Find(Plan(state, field, sally), TaskKind::HuntEngine, 1)->WaitsAt, "few when few are seen");
    for (Member& member : state.Members)
        member.At = {800, 0};

    field.TheirEngines.clear();
    field.Gates[1].State = Strand::GateState::Broken;
    tasks = Plan(state, field);
    Check(!Find(tasks, TaskKind::Guard, 0) && Find(tasks, TaskKind::Guard, 2), "a fallen gate moves it a line back");
    field.Gates[3].State = field.Gates[4].State = Strand::GateState::Broken;
    tasks = Plan(state, field);
    Check(Find(tasks, TaskKind::Guard, 5) && Find(tasks, TaskKind::Guard, Strand::RELIC),
          "the last gate and the relic");
    field.Gates[5].State = Strand::GateState::Broken;
    tasks = Plan(state, field);
    Check(tasks.size() == 1 && Find(tasks, TaskKind::Relieve, Strand::RELIC), "then only the relic");
}
// How often the company of gate 0 was sent out or called back while it walked for some minutes, and when it was at the
// gate for the first time; `busy` of them walk to an engine all the while and `falls` of them die on the way at once
struct Walk
{
    int Changes = 0;
    int CallsBack = 0;
    float ThereAfter = 0.0f;
};

Walk WalkOf(int count, int busy, int people, int foes, int falls = 0)
{
    constexpr float pass = 5.0f;
    constexpr float seconds = 300.0f;
    Strand::Field const field = Round(true);
    SideState state = Army(count, {1200, 0});
    state.Enemies = [&](Point const& at) { return Crowd{static_cast<uint8_t>(at.X == 1040 ? foes : 0), 0, 0, 0}; };
    Strand::Gatherings gatherings;
    Walk walk;
    bool waited = true;
    for (float at = 0.0f; at < seconds; at += pass)
    {
        state.NowMs += static_cast<uint32_t>(pass * SECOND_MS);
        std::vector<Task> const tasks = Strand::Tasks(state, field, {}, gatherings);
        Task const& company = *Find(tasks, TaskKind::Escort, 0);
        bool const waits = company.WaitsAt.has_value();
        walk.Changes += waits != waited;
        walk.CallsBack += waits && !waited;
        waited = waits;
        Point const goal = company.WaitsAt.value_or(company.At);
        for (int i = 0; i < count; ++i)
        {
            Member& member = state.Members[i];
            if (i < busy)
            {
                member.Holds = TaskKey{TaskKind::Crew, Strand::PARK};
                continue;
            }

            if (i < busy + people)
            {
                member.Human = true;
                continue;
            }

            member.Holds = company.Key;
            float const yards = Straight(member.At, goal);
            float const step = std::min(pass * RUN_SPEED, yards);
            if (yards > 0.0f)
                member.At = {member.At.X + (goal.X - member.At.X) * step / yards,
                             member.At.Y + (goal.Y - member.At.Y) * step / yards};

            if (!walk.ThereAfter && Straight(member.At, company.At) < 1.0f)
                walk.ThereAfter = at + pass;
        }

        if (walk.ThereAfter && falls)
        {
            for (int i = count - falls; i < count; ++i)
                state.Members[i].Alive = false;

            falls = 0;
        }
    }

    return walk;
}

void TestGathering()
{
    for (int count = 1; count <= 15; ++count)
    {
        Walk const walk = WalkOf(count, 0, 0, 8);
        Check(walk.Changes == 1 && walk.ThereAfter > 0.0f, "they gather once and go, however few");
    }

    Walk walk = WalkOf(15, 10, 0, 5);
    Check(walk.Changes == 1 && walk.ThereAfter < 60.0f, "they do not wait for those who do something else");
    walk = WalkOf(10, 0, 8, 5);
    Check(walk.Changes == 1 && walk.ThereAfter < 60.0f, "nor for people");
    walk = WalkOf(15, 0, 0, 8, 13);
    Check(walk.CallsBack == 1 && walk.Changes == 3, "two who are left turn back once, and go again");
    walk = WalkOf(15, 0, 0, 8, 12);
    Check(!walk.CallsBack, "three who are left go on");

    // One is there, the others are held up: after a while whoever is there goes
    Strand::Field const field = Round(true);
    SideState state = Army(12, {1300, 0});
    state.Enemies = [](Point const&) { return Crowd{8, 0, 0, 0}; };
    state.Members[0].At = field.Gates[0].Outside;
    Strand::Gatherings gatherings;
    auto const waits = [&](uint32_t nowMs)
    {
        state.NowMs = nowMs;
        return Find(Strand::Tasks(state, field, {}, gatherings), TaskKind::Escort, 0)->WaitsAt.has_value();
    };
    Check(waits(1000) && waits(30000) && !waits(31000), "nobody waits for longer than a wave");

    // An attack that ended long ago does not count for the next one
    Strand::Field held = Round(false);
    state.Members[0].At = held.Gates[0].Behind;
    held.TheirEngines = {{1060, 110}};
    gatherings = {};
    auto const holds = [&](uint32_t nowMs)
    {
        state.NowMs = nowMs;
        return Find(Strand::Tasks(state, held, {}, gatherings), TaskKind::HuntEngine, 0)->WaitsAt.has_value();
    };
    Check(holds(1000), "one behind the gate waits for more");
    state.Enemies = [](Point const&) { return Crowd(); };
    held.TheirEngines.clear();
    Strand::Tasks(state, held, {}, gatherings);
    held.TheirEngines = {{1060, 110}};
    state.Enemies = [](Point const&) { return Crowd{8, 0, 0, 0}; };
    Check(holds(100000) && !holds(160000), "and anew at the next attack");
}

void TestParks()
{
    Point const first = {1500, 0};
    Point const second = {1500, 78};
    std::vector<Strand::Engine> engines = {{first, first}, {second, second}};
    Strand::Park park = Strand::ParkOf(first, engines);
    Check(park.Waiting == 2 && park.At.Y == first.Y, "both engines of a park wait, 78 yd from each other");
    engines.erase(engines.begin());
    park = Strand::ParkOf(first, engines);
    Check(park.Waiting == 1 && park.At.Y == second.Y, "with the first gone the crew goes to the second");
    engines[0].At = {1400, 78};
    park = Strand::ParkOf(first, engines);
    Check(!park.Waiting && park.At.Y == first.Y, "one left on the way is not waited for");
}

void TestFuse()
{
    Check(!Strand::TakesFuse(5, 0, 0), "nobody knows of a charge the moment it is laid");
    Check(Strand::TakesFuse(5, 1, 0) && Strand::TakesFuse(5, 1, 1), "two of those who see it go");
    Check(!Strand::TakesFuse(5, 1, 2), "the others go on with their own work");
    Check(Strand::TakesFuse(45, 1, 0) && !Strand::TakesFuse(60, 1, 0), "who is too far away would be too late");
    Check(Strand::TakesFuse(3, 7.5f, 0) && !Strand::TakesFuse(3, 8, 0), "nobody begins when it is about to go off");
}
}  // namespace

int main()
{
    TestAttack();
    TestDefence();
    TestGathering();
    TestFuse();
    TestParks();
    std::printf("bg-strand selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
