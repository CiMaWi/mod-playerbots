/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// What a side of Isle of Conquest does on foot (src/Bot/Battleground/Maps/IsleRules.h).
// g++ -std=c++20 -I src/Bot/Battleground -I src/Bot/Battleground/Maps tests/bg-isle-selftest.cpp -o /tmp/bg-isle

#include <cstdio>

#include "IsleRules.h"
#include "SideAssign.h"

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

constexpr PlaceId SUPPLY = 0;
constexpr PlaceId DOCKS = 2;
constexpr PlaceId AIR = 3;
constexpr PlaceId WORKSHOP = 4;
constexpr PlaceId THEIR_KEEP = 6;

Isle::Field Opening()
{
    Isle::Field field;
    field.Engines = {{WORKSHOP, {500, 0}}, {DOCKS, {500, 400}}};
    field.Supply = {SUPPLY, {0, -400}};
    field.Air = {AIR, {500, -300}};
    field.OurKeep = {5, {0, 0}, Side::Us};
    field.TheirKeep = {THEIR_KEEP, {1000, 0}, Side::Them};
    field.OurBoss = Point{-50, 0};
    field.TheirBoss = Point{1050, 0};
    field.BeforeTheirGate = {850, 0};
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

Task const* Find(std::vector<Task> const& tasks, TaskKind kind, PlaceId place)
{
    for (Task const& task : tasks)
    {
        if (task.Key.Kind == kind && task.Key.Place == place)
            return &task;
    }

    return nullptr;
}

void TestOpening()
{
    std::vector<Task> const tasks = Isle::Tasks(Army(40, {0, 0}), Opening());
    Task const* const first = Find(tasks, TaskKind::Take, WORKSHOP);
    Check(first && first->Wanted == 23, "most of the side for one engine place");
    Check(Find(tasks, TaskKind::Take, DOCKS) && Find(tasks, TaskKind::Take, SUPPLY) && Find(tasks, TaskKind::Take, AIR),
          "small groups for the others");
    int hands = 0;
    for (Task const& task : tasks)
        hands += task.Wanted;

    Check(hands == 40, "everybody has something to do");
    Check(Isle::Tasks(Army(0, {0, 0}), Opening()).empty(), "nobody, nothing");
}

void TestEngines()
{
    Isle::Field field = Opening();
    field.Engines[0].Owner = Side::Us;
    std::vector<Task> tasks = Isle::Tasks(Army(40, {500, 0}), field);
    Task const* const gate = Find(tasks, TaskKind::Escort, Isle::GATE);
    Check(gate && gate->Wanted > 15 && Straight(gate->At, field.Engines[0].At) < 1, "the company waits for an engine");
    field.Lead = Point{700, 0};
    std::vector<Task> const along = Isle::Tasks(Army(40, {500, 0}), field);
    Check(Straight(Find(along, TaskKind::Escort, Isle::GATE)->At, *field.Lead) < 1, "and goes along with it");
    Check(Find(tasks, TaskKind::Guard, WORKSHOP), "two stay where they come from");
    field.Engines[0].Assault = Side::Them;
    tasks = Isle::Tasks(Army(40, {500, 0}), field);
    Check(Find(tasks, TaskKind::Relieve, WORKSHOP) && !Find(tasks, TaskKind::Escort, Isle::GATE),
          "an engine place under assault is won back first");
    Check(Find(tasks, TaskKind::Relieve, WORKSHOP)->Wanted > 15, "most win back the only one with engines");
    SideState outnumbered = Army(40, {500, 0});
    outnumbered.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.Y < 1 ? 30 : 0), 0, 0, 0}; };
    tasks = Isle::Tasks(outnumbered, field);
    Check(!Find(tasks, TaskKind::Relieve, WORKSHOP) && Find(tasks, TaskKind::Take, DOCKS)->Wanted > 15,
          "against too many most go for the other one");
}

void TestKeeps()
{
    Isle::Field field = Opening();
    field.Engines[0].Assault = Side::Us;
    std::vector<Task> const held = Isle::Tasks(Army(40, {500, 0}), field);
    Task const* const company = Find(held, TaskKind::Escort, Isle::GATE);
    Check(company && Straight(company->At, field.Engines[0].At) < 1, "nobody idles while the first engines come");
    field.Engines[0].Assault = Side::Nobody;
    field.Engines[0].Owner = Side::Us;
    field.TheirsIsOpen = true;
    std::vector<Task> tasks = Isle::Tasks(Army(40, {500, 0}), field);
    Check(Find(tasks, TaskKind::BossGroup, Isle::GATE), "the side gathers before the open gate");
    tasks = Isle::Tasks(Army(20, {850, 0}), field);
    Check(Find(tasks, TaskKind::BossGroup, THEIR_KEEP), "gathered, it goes for the banner");
    field.TheirKeep.Assault = Side::Us;
    tasks = Isle::Tasks(Army(20, {850, 0}), field);
    Check(Find(tasks, TaskKind::BossGroup, Isle::BOSS), "then for the commander");
    Check(!Find(tasks, TaskKind::Guard, Isle::OUR_KEEP), "our keep is whole");
    field.OursIsOpen = true;
    Task const* watch = nullptr;
    tasks = Isle::Tasks(Army(40, {500, 0}), field);
    watch = Find(tasks, TaskKind::Guard, Isle::OUR_KEEP);
    Check(watch && watch->Wanted == 4, "a broken gate gets a watch");
    SideState state = Army(40, {500, 0});
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X < 0 ? 12 : 0), 0, 0, 0}; };
    tasks = Isle::Tasks(state, field);
    watch = Find(tasks, TaskKind::Relieve, Isle::OUR_KEEP);
    Check(watch && watch->Wanted == 14, "with enemies inside more go home than there are of them");
}

void TestCrews()
{
    Isle::Field field = Opening();
    field.Engines[0].Owner = Side::Us;
    field.Engines[0].Park = {500, -50};
    SideState state = Army(40, {500, 0});
    Check(!Find(Isle::Tasks(state, field), TaskKind::Crew, WORKSHOP), "no engine, no crew");
    field.Engines[0].Waiting = 5;
    std::vector<Task> tasks = Isle::Tasks(state, field);
    Task const* crew = Find(tasks, TaskKind::Crew, WORKSHOP);
    Check(crew && crew->Wanted == 4 && Straight(crew->At, field.Engines[0].Park) < 1, "four go to the engines");
    for (int i = 0; i < 4; ++i)
    {
        state.Members[i].Drives = true;
        state.Members[i].Holds = crew->Key;
    }

    field.Engines[0].Waiting = 1;
    tasks = Isle::Tasks(state, field);
    crew = Find(tasks, TaskKind::Crew, WORKSHOP);
    Check(crew && crew->Wanted == 5, "who drives keeps the task, one more goes");
    field.TheirsIsOpen = true;
    Check(!Find(Isle::Tasks(state, field), TaskKind::Crew, WORKSHOP), "with their gate open nobody needs them");
}

// Before the open gate the dead must not come back from our own keep for ever
void TestPlaceOnTheWay()
{
    Isle::Field field = Opening();
    field.TheirsIsOpen = true;
    SideState state = Army(36, {0, 0});
    state.Enemies = [](Point const& at) {
        return Crowd{static_cast<uint8_t>(at.Y > 1 ? 12 : at.Y < -1 ? 3 : 8), 0, 0, 0};
    };
    std::vector<Task> tasks = Isle::Tasks(state, field);
    Check(Find(tasks, TaskKind::Take, AIR)->Worth < Find(tasks, TaskKind::BossGroup, Isle::GATE)->Worth,
          "right after the gate falls all go for it together");
    field.TheirsOpenForMs = 200 * 1000;
    tasks = Isle::Tasks(state, field);
    Task const* const group = Find(tasks, TaskKind::BossGroup, Isle::GATE);
    Task const* place = Find(tasks, TaskKind::Take, AIR);
    Check(group && place && place->Worth > group->Worth && place->Wanted == 9,
          "some take the place with the fewest foes");
    Check(Find(tasks, TaskKind::Take, WORKSHOP)->Worth < group->Worth, "and only that one");

    // The group on its way sees the first enemy there, and nobody sees the other places
    int seen = 1;
    SideState going = Army(36, {0, 0});
    for (size_t i = 0; i < 9; ++i)
        going.Members[i].Holds = {.Kind = TaskKind::Take, .Place = DOCKS};

    going.Enemies = [&](Point const& at) { return Crowd{static_cast<uint8_t>(at.Y > 1 ? seen : 0), 0, 0, 0}; };
    tasks = Isle::Tasks(going, field);
    Check(Find(tasks, TaskKind::Take, DOCKS)->Worth > Find(tasks, TaskKind::Take, AIR)->Worth,
          "one enemy at the place they go for does not turn them back");
    seen = 12;
    tasks = Isle::Tasks(going, field);
    Check(Find(tasks, TaskKind::Take, AIR)->Worth > Find(tasks, TaskKind::Take, DOCKS)->Worth, "many do");

    for (int const count : {1, 3})
    {
        tasks = Isle::Tasks(Army(count, {0, 0}), field);
        bool const isRight = std::ranges::all_of(
            tasks, [&](Task const& task) { return task.Least && task.Least <= task.Wanted && task.Wanted <= count; });
        Check(!tasks.empty() && isRight, "a very small side gets tasks it can fill");
    }

    field.Engines[1].Assault = Side::Us;
    tasks = Isle::Tasks(state, field);
    place = Find(tasks, TaskKind::HoldAssault, DOCKS);
    Check(place && place->Worth > Find(tasks, TaskKind::BossGroup, Isle::GATE)->Worth, "one that turns to us is held");
    Check(Find(tasks, TaskKind::Take, AIR)->Worth < place->Worth, "and no second one is wanted");

    field.Engines[1] = {DOCKS, {500, 400}, Side::Us};
    tasks = Isle::Tasks(state, field);
    Check(Find(tasks, TaskKind::Take, AIR)->Worth < Find(tasks, TaskKind::BossGroup, Isle::GATE)->Worth,
          "with a place of ours all go for the commander");
    field.Engines[1].Owner = Side::Them;
    tasks = Isle::Tasks(Army(36, {850, 0}), field);
    Task const* const inside = Find(tasks, TaskKind::BossGroup, THEIR_KEEP);
    Check(inside && Find(tasks, TaskKind::Take, WORKSHOP)->Worth < inside->Worth,
          "enough before the gate go in at once");
    Isle::Rules former;
    former.PlaceOnTheWay = false;
    tasks = Isle::Tasks(Army(36, {0, 0}), field, former);
    Check(Find(tasks, TaskKind::Take, WORKSHOP)->Worth < Find(tasks, TaskKind::BossGroup, Isle::GATE)->Worth,
          "the rule can be left out");
}

// Who drives keeps the engine, whatever others with the same task do near where the engines wait
void TestDriversKeep()
{
    for (int const walkers : {1, 3})
    {
        Isle::Field field = Opening();
        field.Engines[0].Owner = Side::Us;
        field.Engines[0].Park = {500, -50};
        field.Engines[0].Waiting = walkers == 3 ? 1 : 0;
        SideState state = Army(40, {500, -50});
        TaskKey key;
        key.Kind = TaskKind::Crew;
        key.Place = WORKSHOP;
        for (int i = 0; i < 3 + walkers; ++i)
            state.Members[i].Holds = key;

        for (int i = 0; i < 3; ++i)
        {
            state.Members[i].Drives = true;
            state.Members[i].At = {820, 0};
        }

        std::vector<Task> const tasks = Isle::Tasks(state, field);
        std::vector<int> const given = AssignTasks(state, tasks);
        int kept = 0;
        for (int i = 0; i < 3; ++i)
            kept += given[i] != NO_TASK && tasks[given[i]].Key == key;

        Check(kept == 3, "three drivers at the gate stay drivers");
    }
}

void TestGunners()
{
    Isle::Field field = Opening();
    field.Guns = Point{-10, 30};
    SideState const state = Army(40, {0, 0});
    std::vector<Task> tasks = Isle::Tasks(state, field);
    Task const* const wall = Find(tasks, TaskKind::Guard, Isle::OUR_WALL);
    Check(wall && wall->Wanted == 3, "three man the guns while an engine stands before the gate");
    field.OursIsOpen = true;
    tasks = Isle::Tasks(state, field);
    Check(!Find(tasks, TaskKind::Guard, Isle::OUR_WALL), "a broken gate is defended below");
}

void TestHunters()
{
    Isle::Field field = Opening();
    field.TheirLead = Point{-10, 30};
    SideState const state = Army(40, {0, 0});
    std::vector<Task> tasks = Isle::Tasks(state, field);
    Task const* const hunt = Find(tasks, TaskKind::HuntEngine, Isle::THEIR_ENGINE);
    Check(hunt && hunt->Wanted == 6, "six go for their first engine");
    SideState guarded = state;
    guarded.Enemies = [](Point const&) { return Crowd{7, 0, 0, 0}; };
    Check(!Find(Isle::Tasks(guarded, field), TaskKind::HuntEngine, Isle::THEIR_ENGINE),
          "not against more than they are");
    field.OursIsOpen = true;
    Check(!Find(Isle::Tasks(state, field), TaskKind::HuntEngine, Isle::THEIR_ENGINE), "not once our gate fell");
}

void TestWayOut()
{
    std::vector<Isle::WayOut> const ways = {{{100, 0}, {900, 500, 600, 650, 350}},
                                            {{0, 50}, {1000, 430, 750, 650, 490}}};
    Check(Isle::BestWayOut(ways, {0, 0}, {776, -804}) == 0, "the far portal, when it leads out towards the goal");
    Check(Isle::BestWayOut(ways, {0, 0}, {251, -1159}) == 1, "the near one for a place on its side");
    Check(Isle::BestWayOut(ways, {0, 0}, {1091, -764}) == 0, "before their gate as to the place nearest to it");
}
}  // namespace

int main()
{
    TestWayOut();
    TestHunters();
    TestGunners();
    TestDriversKeep();
    TestPlaceOnTheWay();
    TestCrews();
    TestOpening();
    TestEngines();
    TestKeeps();
    std::printf("bg-isle selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
