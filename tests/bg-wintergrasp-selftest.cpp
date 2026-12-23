/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// clang++ -std=c++20 -I src/Bot/Battleground -I src/Bot/Battleground/Maps tests/bg-wintergrasp-selftest.cpp

#include <cstdio>

#include "SideAssign.h"
#include "WintergraspRules.h"
#include "WintergraspWays.h"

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

// The attackers hold the south, as at the start
Wintergrasp::Field War(bool attack)
{
    Wintergrasp::Field field;
    field.Attack = attack;
    std::array<Point, Wintergrasp::WORKSHOPS> const at = {{{4949, 2432}, {4949, 3342}, {4398, 2356}, {4391, 3304}}};
    for (int i = 0; i < Wintergrasp::WORKSHOPS; ++i)
        field.Workshops[i] = {at[i], {at[i].X, at[i].Y + 30}, (i < 2) == attack ? Side::Them : Side::Us};

    std::array<float, Wintergrasp::LINES> const x = {5163, 5279, 5397};
    for (int i = 0; i < Wintergrasp::LINES; ++i)
        field.Lines[i] = {{x[i], 2841},      {x[i] - 45, 2841}, {4903, 2900},
                          {x[i] + 25, 2841}, {x[i], 2820},      i < 2 ? 2 : 0};

    field.Towers = {{{{4557, 3624}}, {{4398, 2822}}, {{4459, 1944}}}};
    field.KeepBuilder = {5392, 2708};
    field.Relic = {5440, 2841};
    field.EnginesLeft = 8;
    return field;
}

SideState Army(int count, Point const& at)
{
    SideState state;
    state.NowMs = 1000;
    state.Home = at;
    for (int i = 0; i < count; ++i)
    {
        Member member;
        member.Id = static_cast<MemberId>(i + 1);
        member.At = at;
        state.Members.push_back(member);
    }

    return state;
}

Task const* Find(std::vector<Task> const& tasks, TaskKind kind, int place)
{
    auto const it =
        std::ranges::find_if(tasks, [&](Task const& task) { return task.Key.Kind == kind && task.Key.Place == place; });
    return it == tasks.end() ? nullptr : &*it;
}

int Doing(SideState const& state, std::vector<Task> const& tasks, TaskKind kind)
{
    int count = 0;
    for (int const given : AssignTasks(state, tasks))
        count += given != NO_TASK && tasks[given].Key.Kind == kind;
    return count;
}

void Hold(SideState& state, size_t member, TaskKind kind, int place)
{
    TaskKey key;
    key.Kind = kind;
    key.Place = static_cast<PlaceId>(place);
    state.Members[member].Holds = key;
}

void TestAttackStart()
{
    SideState const state = Army(40, {5101, 2186});
    std::vector<Task> const tasks = Wintergrasp::Tasks(state, War(true));
    Task const* const nearest = Find(tasks, TaskKind::Take, 0);
    Task const* const farther = Find(tasks, TaskKind::Take, 1);
    Check(nearest && farther && nearest->Wanted > 2 * farther->Wanted, "most go for the workshop beside the start");
    Check(!Doing(state, tasks, TaskKind::Crew), "nobody builds without the rank");
    Check(Find(tasks, TaskKind::Guard, 2) && Find(tasks, TaskKind::Guard, 3), "our workshops are not left alone");
    Check(!Find(tasks, TaskKind::Escort, Wintergrasp::LINE), "no engine, no way to the gate");
}

void TestCrews()
{
    SideState state = Army(40, {4949, 2440});
    Wintergrasp::Field field = War(true);
    field.Workshops[0].Owner = Side::Us;
    for (size_t i = 10; i < 13; ++i)
        state.Members[i].Abilities = ABILITY_BUILDS;

    std::vector<Task> tasks = Wintergrasp::Tasks(state, field);
    Task const* const crew = Find(tasks, TaskKind::Crew, 0);
    Check(crew && crew->Wanted == 3 && crew->DriveTo && crew->DriveTo->X == field.Lines[0].Before.X,
          "three have the rank and build at the workshop next to the relic");
    std::vector<int> const given = AssignTasks(state, tasks);
    int fitting = 0;
    for (size_t i = 10; i < 13; ++i)
        fitting += given[i] != NO_TASK && tasks[given[i]].Key.Kind == TaskKind::Crew;
    Check(fitting == 3 && Doing(state, tasks, TaskKind::Crew) == 3, "only those with the rank build");

    field.EnginesLeft = 1;
    Check(Find(Wintergrasp::Tasks(state, field), TaskKind::Crew, 0)->Wanted == 1, "no more than the workshops give");

    field.EnginesLeft = 0;
    state.Members[10].Drives = true;
    Hold(state, 10, TaskKind::Crew, 0);
    field.Lead = Point{5080, 2780};
    tasks = Wintergrasp::Tasks(state, field);
    Task const* const company = Find(tasks, TaskKind::Escort, Wintergrasp::LINE);
    Check(Find(tasks, TaskKind::Crew, 0)->Wanted == 1 && AssignTasks(state, tasks)[10] != NO_TASK &&
              tasks[AssignTasks(state, tasks)[10]].Key.Kind == TaskKind::Crew,
          "a driver keeps the engine");
    SideState visited = state;
    visited.Members[20].Human = true;
    visited.Members[20].At = Find(tasks, TaskKind::Crew, 0)->At;
    std::vector<int> const beside = AssignTasks(visited, tasks);
    Check(beside[10] != NO_TASK && tasks[beside[10]].Key.Kind == TaskKind::Crew,
          "a driver keeps the engine when a person stands beside the builder");
    Check(company && company->At.X < 5080 && company->At.X > 5030 && company->Wanted >= 15,
          "the rest goes behind the engines");
    for (Wintergrasp::Workshop& workshop : field.Workshops)
        workshop.Owner = Side::Them;
    Check(Doing(state, Wintergrasp::Tasks(state, field), TaskKind::Crew) == 1,
          "a driver keeps the engine when the last workshop falls");
    field.Workshops[0].Owner = Side::Us;
    field.Lines[0].Broken = true;
    Check(Find(Wintergrasp::Tasks(state, field), TaskKind::Crew, 0)->DriveTo->X == field.Lines[1].Before.X,
          "the next line once the gate is down");
}

// Engines and their company go to the gate together
void TestMuster()
{
    Wintergrasp::Field field = War(true);
    field.Workshops[0].Owner = Side::Us;
    Point const muster = field.Lines[0].Muster;
    SideState state = Army(40, {4949, 2432});
    for (int i = 0; i < 6; ++i)
        state.Members[i].Abilities |= ABILITY_BUILDS;

    auto const drive = [&](int member)
    {
        state.Members[member].Drives = true;
        state.Members[member].Holds = TaskKey{TaskKind::Crew, 0};
        state.Members[member].At = muster;
    };
    auto const waits = [&]
    {
        auto const tasks = Wintergrasp::Tasks(state, field);
        bool const gathers = Find(tasks, TaskKind::Escort, Wintergrasp::LINE)->At.X == muster.X;
        bool const holds = Find(tasks, TaskKind::Crew, 0)->WaitsAt.has_value();
        Check(gathers == holds, "engines and company gather at the same time");
        return holds;
    };
    for (int i = 10; i < 16; ++i)
        state.Members[i].At = muster;

    drive(0);
    drive(1);
    field.Lead = muster;
    Check(waits(), "two engines wait for a third");
    drive(2);
    Check(!waits(), "three go with their company");
    state.Members[10].At = state.Home;
    Check(waits(), "not without it");
    state.Enemies = [&](Point const& at) { return at.Y > 3300 && at.X > 4900 ? Crowd{25} : Crowd(); };
    Check(!waits(), "nor do they wait while most of the enemy are elsewhere");
    Check(!Find(Wintergrasp::Tasks(state, field), TaskKind::Take, 1), "who are left alone there");
    state.Enemies = [](Point const&) { return Crowd(); };
    for (int i = 3; i < 6; ++i)
        drive(i);
    Check(!waits(), "but many engines need no company");
    for (int i = 3; i < 6; ++i)
    {
        state.Members[i].Drives = false;
        state.Members[i].Holds.reset();
        state.Members[i].At = state.Home;
    }
    state.Members[10].At = field.Lines[0].Before;
    Check(!waits(), "those who are at the gate already count");
    state.Members[10].At = muster;
    field.Lead = muster;
    state.Members[2].Drives = false;
    state.Members[2].Holds.reset();
    field.EnginesLeft = 0;
    Check(!waits(), "nobody waits for an engine that cannot be built");
}

// Plays the attack without a fight, second by second; the second in which the first engine stands before the line that
// is next
int SecondsToLine(int line, int bots, int rankedBots, int persons, int rankedPersons, int enginesLeft)
{
    constexpr int longest = 900;
    constexpr float rides = 14.0f;
    constexpr float drives = 7.0f;  // the slowest engines
    constexpr float stands = 12.0f;
    Wintergrasp::Field field = War(true);
    field.EnginesLeft = enginesLeft;
    for (int broken = 0; broken < line; ++broken)
        field.Lines[broken].Broken = true;

    SideState state = Army(bots + persons, {5101, 2186});
    for (int i = 0; i < bots + persons; ++i)
    {
        Member& member = state.Members[i];
        member.Human = member.Passing = i >= bots;
        member.Speed = rides;
        if (i < rankedBots || (i >= bots && i < bots + rankedPersons))
            member.Abilities |= ABILITY_BUILDS;
    }

    Wintergrasp::Memory memory;
    for (int second = 0; second < longest; ++second)
    {
        state.NowMs += 1000;
        field.Lead.reset();
        for (Member const& member : state.Members)
            if (member.Drives && (!field.Lead || Straight(member.At, field.Relic) < Straight(*field.Lead, field.Relic)))
                field.Lead = member.At;

        std::vector<Task> const tasks = Wintergrasp::Tasks(state, field, memory);
        std::vector<int> const given = AssignTasks(state, tasks);
        for (size_t i = 0; i < state.Members.size(); ++i)
        {
            Member& member = state.Members[i];
            if (member.Human)
                continue;

            if (given[i] == NO_TASK)
            {
                member.Holds.reset();
                continue;
            }

            Task const& task = tasks[given[i]];
            member.Holds = task.Key;
            bool const holds = task.WaitsAt && !Wintergrasp::Detail::IsPast(member.At, *task.WaitsAt, *task.DriveTo);
            Point const to = !member.Drives ? task.At : holds ? *task.WaitsAt : *task.DriveTo;
            float const yards = Straight(member.At, to);
            if (yards > stands)
            {
                float const part = std::min(1.0f, (member.Drives ? drives : rides) / yards);
                member.At = {member.At.X + (to.X - member.At.X) * part, member.At.Y + (to.Y - member.At.Y) * part};
            }
            else if (member.Drives && !holds)
                return second;
            else if (!member.Drives && task.Key.Kind == TaskKind::Crew && field.EnginesLeft > 0)
            {
                member.Drives = true;
                --field.EnginesLeft;
            }
        }
    }

    return longest;
}

// The way to the other northern workshop leads past the enemy's gate
void TestBuildsWhereTheWayIsShort()
{
    Wintergrasp::Field field = War(true);
    field.EnginesLeft = 8;
    field.Workshops[1].Owner = Side::Us;
    SideState state = Army(40, {5101, 2186});
    for (Member& member : state.Members)
        member.Abilities |= ABILITY_BUILDS;

    std::vector<Task> const tasks = Wintergrasp::Tasks(state, field);
    Check(std::ranges::any_of(tasks,
                              [](Task const& task) { return task.Key.Kind == TaskKind::Crew && task.Key.Place == 2; }),
          "engines are built where no crew passes the gate");
}

void TestThreeWorkshopsAreEnough()
{
    Wintergrasp::Field field = War(true);
    field.EnginesLeft = 8;
    SideState state = Army(40, {5101, 2186});
    for (Member& member : state.Members)
        member.Abilities |= ABILITY_BUILDS;

    auto const takes = [&]
    {
        return std::ranges::any_of(Wintergrasp::Tasks(state, field),
                                   [](Task const& task) { return task.Key.Kind == TaskKind::Take; });
    };
    Check(takes(), "a siege from two workshops wins a third");
    std::vector<Task> const start = Wintergrasp::Tasks(state, field);
    int const hands = Find(start, TaskKind::Take, 0)->Wanted;
    Check(hands > 20 && !Find(start, TaskKind::Take, 1) && !Find(start, TaskKind::Escort, Wintergrasp::LINE),
          "until an engine drives they win it together");
    field.Workshops[0].Owner = Side::Us;
    Check(!takes(), "with three all go to the gate");
}

void TestNobodyWaitsForEver()
{
    constexpr int soon = 600;
    for (int line = 0; line < Wintergrasp::LINES; ++line)
    {
        bool allCome = true;
        for (int const bots : {1, 2, 3, 5, 8, 12, 20, 30, 40})
            for (int const ranked : {1, 2, 4, 40})
                for (int const engines : {1, 2, 3, 8})
                    allCome &= SecondsToLine(line, bots, std::min(bots, ranked), 0, 0, engines) < soon;

        Check(allCome, "a side of any size comes to every line");
        Check(SecondsToLine(line, 10, 1, 1, 1, 8) < soon && SecondsToLine(line, 20, 4, 20, 0, 8) < soon &&
                  SecondsToLine(line, 30, 2, 20, 0, 8) < soon && SecondsToLine(line, 10, 10, 30, 0, 4) < soon,
              "nobody waits for persons who do something else");
    }
}

// A lone engine at a southern tower is hunted
void TestTowers()
{
    Wintergrasp::Field field = War(true);
    SideState state = Army(40, {4949, 2432});
    constexpr int middle = Wintergrasp::TOWER + 1;
    auto const find = [&](TaskKind kind, int place = middle)
    {
        static std::vector<Task> tasks;
        tasks = Wintergrasp::Tasks(state, field);
        return Find(tasks, kind, place);
    };
    Check(find(TaskKind::Guard) && find(TaskKind::Guard)->Wanted == 4, "the tower they come to first is watched");
    Check(!find(TaskKind::Guard, middle + 1), "the others are not");
    field.Towers[2].Damaged = true;
    Check(find(TaskKind::Guard, middle + 1) && !find(TaskKind::Guard), "unless they shoot at another one");
    field.Towers[2].Damaged = false;
    field.TheirEngines = {{4420, 2780}};
    Check(find(TaskKind::HuntEngine) && find(TaskKind::HuntEngine)->Wanted == 6, "the engine there is hunted");
    field.TheirEngines = {{4850, 2850}};
    Check(find(TaskKind::HuntEngine) && Straight(find(TaskKind::HuntEngine)->At, field.Towers[1].At) < 1.0f,
          "one on its way is met at the tower");

    Wintergrasp::Memory memory;
    Wintergrasp::Tasks(state, field, memory);
    field.TheirEngines.clear();
    state.NowMs += 30000;
    std::vector<Task> tasks = Wintergrasp::Tasks(state, field, memory);
    Check(Find(tasks, TaskKind::HuntEngine, middle), "one out of sight is not forgotten at once");
    field.Towers[1].Broken = true;
    tasks = Wintergrasp::Tasks(state, field, memory);
    Check(!Find(tasks, TaskKind::HuntEngine, middle) && Find(tasks, TaskKind::HuntEngine, middle - 1),
          "after a broken one the next is kept");
}

void TestRank()
{
    SideState state = Army(40, {4949, 2440});
    Wintergrasp::Field field = War(true);
    for (Wintergrasp::Workshop& workshop : field.Workshops)
        workshop.Owner = Side::Us;

    Task const* company = nullptr;
    std::vector<Task> tasks = Wintergrasp::Tasks(state, field);
    company = Find(tasks, TaskKind::Escort, Wintergrasp::LINE);
    Check(company && company->At.X == field.Lines[0].Before.X, "without a rank they look for a fight");
    state.Members[3].Abilities = ABILITY_BUILDS;
    tasks = Wintergrasp::Tasks(state, field);
    company = Find(tasks, TaskKind::Escort, Wintergrasp::LINE);
    Check(company && company->At.X == field.Lines[0].Muster.X, "they ride ahead to where the engines will gather");
}

void TestDefence()
{
    SideState state = Army(40, {5345, 2842});
    Wintergrasp::Field field = War(false);
    std::vector<Task> tasks = Wintergrasp::Tasks(state, field);
    Check(Find(tasks, TaskKind::Guard, Wintergrasp::LINE)->Wanted == 4, "a watch at the quiet gate");
    Check(Find(tasks, TaskKind::Take, 2) || Find(tasks, TaskKind::Take, 3), "the others go where engines come from");
    Check(!Find(tasks, TaskKind::Gunner, Wintergrasp::LINE), "no gunner without an enemy");

    field.TheirEngines = {{5100, 2841}, {4700, 2800}};
    state.Enemies = [&](Point const& at)
    {
        Crowd crowd;
        crowd.Number = Straight(at, field.Lines[0].Before) < 1 ? 10 : 0;
        return crowd;
    };
    tasks = Wintergrasp::Tasks(state, field);
    Task const* const hunt = Find(tasks, TaskKind::HuntEngine, Wintergrasp::LINE);
    Check(hunt && hunt->At.X == 5100 && hunt->Wanted == 13, "the engine at the gate is hunted");
    Check(Find(tasks, TaskKind::Gunner, Wintergrasp::LINE)->Wanted == 2, "both guns are manned");
    Check(Find(tasks, TaskKind::Guard, Wintergrasp::LINE)->Wanted >= 13, "and the gate is held");

    state.Members[0].Abilities = ABILITY_BUILDS;
    tasks = Wintergrasp::Tasks(state, field);
    Task const* const crew = Find(tasks, TaskKind::Crew, Wintergrasp::KEEP);
    Check(crew && crew->DriveTo && crew->DriveTo->X < 4600, "an engine of the keep goes against a tower");
    for (Wintergrasp::Tower& tower : field.Towers)
        tower.Broken = true;
    Check(!Find(Wintergrasp::Tasks(state, field), TaskKind::Crew, Wintergrasp::KEEP), "until all of them are down");
}

void TestRelic()
{
    for (bool const attack : {true, false})
    {
        SideState const state = Army(30, {5300, 2841});
        Wintergrasp::Field field = War(attack);
        for (Wintergrasp::Line& line : field.Lines)
            line.Broken = true;
        std::vector<Task> const tasks = Wintergrasp::Tasks(state, field);
        Check(tasks.size() == 1 && tasks[0].Key.Place == Wintergrasp::RELIC && tasks[0].Wanted == 30,
              "everybody to the relic once the way is open");
    }
}

// Whoever follows the stops arrives, from everywhere to everywhere, and is never sent to search far
void TestWays()
{
    using namespace Wintergrasp;
    std::vector<Point> places = {{5440, 2841}, {5392, 2708}, {5352, 2841}, {5234, 2841}, {5100, 2300}, {4315, 2408}};
    for (Stop const& stop : WAY_STOPS)
        places.push_back(stop.At);
    for (Way const& way : WAYS)
    {
        Point const& from = WAY_STOPS[way.From].At;
        Point const& to = WAY_STOPS[way.To].At;
        places.push_back({(from.X + to.X) / 2, (from.Y + to.Y) / 2});
    }

    bool allArrive = true;
    bool allNear = true;
    bool allDry = true;
    for (bool const dry : {false, true})
        for (Point const& from : places)
            for (Point const& to : places)
            {
                constexpr int most = 200;
                constexpr float stride = 60.0f;
                constexpr float farthest = 480.0f;
                Point at = from;
                FarWalk walk;
                int steps = 0;
                for (; steps < most && Straight(at, to) > stride; ++steps)
                {
                    std::optional<Stop> const next = walk.Next(at, to, dry);
                    allDry &= !dry || !next ||
                              (next->At.X != WAY_STOPS[RIVER].At.X && next->At.X != WAY_STOPS[RIVER_WEST].At.X);
                    Point const& goal = next ? next->At : to;
                    float const yards = Straight(at, goal);
                    allNear = allNear && yards <= farthest;
                    float const part = std::min(1.0f, stride / yards);
                    at = {at.X + (goal.X - at.X) * part, at.Y + (goal.Y - at.Y) * part};
                }
                allArrive = allArrive && steps < most;
            }
    Check(allArrive, "the stops lead from everywhere to everywhere");
    Check(allNear, "what is searched for is near enough");
    Check(allDry, "no engine is sent into the river");
    Check(!FarWalk().Next({4949, 2432}, {4990, 2540}, false), "a near place needs no stop");

    FarWalk walk;
    std::optional<Stop> const first = walk.Next({4391, 3304}, {4949, 2432}, false);
    walk.Lose();
    std::optional<Stop> const second = walk.Next({4391, 3304}, {4949, 2432}, false);
    Check(first && second && first->At.X != second->At.X, "a stop without a way is given up for another");
}
}  // namespace

int main()
{
    TestAttackStart();
    TestCrews();
    TestMuster();
    TestThreeWorkshopsAreEnough();
    TestNobodyWaitsForEver();
    TestBuildsWhereTheWayIsShort();
    TestTowers();
    TestRank();
    TestDefence();
    TestRelic();
    TestWays();
    std::printf("bg-wintergrasp selftest: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
