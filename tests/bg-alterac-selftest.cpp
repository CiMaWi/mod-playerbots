/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// What a side of Alterac Valley does (src/Bot/Battleground/Maps/AlteracRules.h).
// g++ -std=c++20 -I src/Bot/Battleground -I src/Bot/Battleground/Maps tests/bg-alterac-selftest.cpp -o /tmp/bg-alterac

#include <cstdio>
#include <optional>

#include "AlteracRules.h"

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

constexpr PlaceId OUR_TOWER = 7;
constexpr PlaceId OUR_GRAVEYARD = 1;
constexpr PlaceId MIDDLE = 3;
constexpr PlaceId FIRST_TOWER = 11;

// Ours along x from 0, theirs from 1000 on
Alterac::Field Opening()
{
    Alterac::Field field;
    field.Left = 600;
    field.Ours = {{OUR_TOWER, {0, 0}, true, false, Side::Us}, {OUR_GRAVEYARD, {200, 0}, false, false, Side::Us}};
    field.Middle = {MIDDLE, {600, 0}};
    for (PlaceId id = FIRST_TOWER; id < Alterac::NODES; ++id)
        field.Theirs.push_back(
            {id, {1000.0f + 100.0f * static_cast<float>(id - FIRST_TOWER), 0}, true, false, Side::Them});

    field.Captain = Point{1050, 50};
    field.Boss = Point{2000, 0};
    field.Rally = {1900, 0};
    field.Mine = {100, 300};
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
        member.Abilities = i % 5 ? ABILITY_BURST : ABILITY_HEALER;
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

int Hands(std::vector<Task> const& tasks)
{
    int hands = 0;
    for (Task const& task : tasks)
        hands += task.Wanted;

    return hands;
}

std::vector<Task> Tasks(SideState const& state, Alterac::Field const& field, Alterac::Rules const& rules = {})
{
    Alterac::Gathering gathering;
    return Alterac::Tasks(state, field, rules, gathering);
}

void TestOpening()
{
    std::vector<Task> const tasks = Tasks(Army(40, {0, 0}), Opening());
    Check(Hands(tasks) == 40, "everybody has something to do at the start");
    Task const* const middle = Find(tasks, TaskKind::Take, MIDDLE);
    Check(middle, "the middle");
    Check(!Find(tasks, TaskKind::Take, Alterac::MINE), "nobody goes into a mine by default");
    Alterac::Rules miners;
    miners.MineHands = 2;
    Check(Find(Tasks(Army(40, {0, 0}), Opening(), miners), TaskKind::Take, Alterac::MINE), "with hands, some do");
    Task const* const captain = Find(tasks, TaskKind::BossGroup, Alterac::CAPTAIN);
    Check(captain && captain->Wanted == 20 && captain->Fits.size() == 4, "half goes for the captain, with healers");
    Check(Find(tasks, TaskKind::Take, FIRST_TOWER) && Find(tasks, TaskKind::Take, FIRST_TOWER + 1) &&
              !Find(tasks, TaskKind::Take, FIRST_TOWER + 2),
          "two of their places at a time");
    Check(!Find(tasks, TaskKind::BossGroup, Alterac::BOSS), "their boss is for later");
    Check(Hands(Tasks(Army(10, {0, 0}), Opening())) == 10, "a small side splits the same way");
    Check(Tasks(Army(0, {0, 0}), Opening()).empty(), "nobody, nothing");

    Alterac::Field graveyardFirst = Opening();
    graveyardFirst.Theirs[0].Tower = false;
    Alterac::Rules towers;
    Check(Find(Tasks(Army(40, {0, 0}), graveyardFirst, towers), TaskKind::Take, FIRST_TOWER),
          "in the order of the way");
    towers.TowersFirst = true;
    Check(Find(Tasks(Army(40, {0, 0}), graveyardFirst, towers), TaskKind::Take, FIRST_TOWER + 1), "or a tower first");
}

void TestTowers()
{
    Alterac::Field field = Opening();
    field.Theirs[0].Assault = Side::Us;
    field.Theirs[0].TurnsAtMs = 200000;
    std::vector<Task> tasks = Tasks(Army(40, {900, 0}), field);
    Task const* const hold = Find(tasks, TaskKind::HoldAssault, FIRST_TOWER);
    Check(hold && hold->Wanted == 6 && hold->EndsAtMs == 200000, "a taken tower is held until it burns");
    Check(Find(tasks, TaskKind::Take, FIRST_TOWER + 2), "the attack goes on behind it");

    field = Opening();
    field.Ours[0].Assault = Side::Them;
    field.Ours[0].TurnsAtMs = 200000;
    tasks = Tasks(Army(40, {900, 0}), field);
    Task const* const back = Find(tasks, TaskKind::Relieve, OUR_TOWER);
    Check(back && back->Wanted == 5, "five ride back for a tower");
    Alterac::Rules asGroup;
    asGroup.RecallsTogether = true;
    std::vector<Task> const grouped = Tasks(Army(40, {900, 0}), field, asGroup);
    Task const* const group = Find(grouped, TaskKind::Relieve, OUR_TOWER);
    Check(back && !back->Together && group && group->Together, "each on his own, or as a group");
    Alterac::Rules riders;
    riders.RecallsRideOn = 2;
    std::vector<Task> const riding = Tasks(Army(40, {900, 0}), field, riders);
    Task const* const rides = Find(riding, TaskKind::Relieve, OUR_TOWER);
    bool const othersFight = std::ranges::all_of(
        riding, [](Task const& task) { return task.Key.Kind == TaskKind::Relieve || !task.RideOn; });
    Check(!back->RideOn && rides && rides->RideOn == 2 && othersFight, "who rides back may pass the fights on the way");
    field.Ours[0].TurnsAtMs = 60000;
    Check(!Find(Tasks(Army(40, {900, 0}), field), TaskKind::Relieve, OUR_TOWER), "not when it burns first");
    field.Ours[0].TurnsAtMs = 200000;
    SideState state = Army(40, {900, 0});
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X < 50 ? 20 : 0), 0, 0, 0}; };
    Check(!Find(Tasks(state, field), TaskKind::Relieve, OUR_TOWER), "not against half their side");
    field.Ours[0].TurnsAtMs = 500;
    Check(!Find(Tasks(Army(40, {0, 0}), field), TaskKind::Relieve, OUR_TOWER), "nor when its time is up");
    field.Ours[0].TurnsAtMs = 200000;
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X < 50 ? 17 : 0), 0, 0, 0}; };
    field.Left = 600;
    Check(!Find(Tasks(state, field), TaskKind::Relieve, OUR_TOWER), "nor against seventeen");
    field.Left = 100;
    Check(Find(Tasks(state, field), TaskKind::Relieve, OUR_TOWER), "unless the match hangs on it");
    state.Enemies = [](Point const&) { return Crowd{}; };
    std::vector<Task> last = Tasks(state, field);
    Task const* all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 20 && all->Least == 5, "then half goes at once, whoever was seen there");
    SideState apart = state;
    for (size_t i = 0; i < 28; ++i)
        apart.Members[i].At = {5000, 0};
    last = Tasks(apart, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 12, "and when half cannot be there in time, as many as can");
    Alterac::Rules few;
    few.LastAll = false;
    last = Tasks(state, field, few);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 5, "without that rule five go");
    field.Theirs[0].Burnt = field.Theirs[1].Burnt = true;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Task const* const boss = Find(last, TaskKind::BossGroup, Alterac::BOSS);
    Check(all && boss && all->Worth > boss->Worth, "and before their boss");
    field.OurCaptain = Point{950, 0};
    field.CaptainCalls = true;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Task const* const captain = Find(last, TaskKind::Relieve, Alterac::OUR_CAPTAIN);
    Check(all && captain && all->Wanted == 10 && captain->Wanted == 10, "two in danger share that half");
    field.OurCaptain.reset();
    Alterac::Node const other = field.Ours[1];
    field.Ours[1] = field.Ours[0];
    field.Ours[1].Id = OUR_GRAVEYARD;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 10, "so do two towers");
    field.Left = 213;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 10, "two attacked at once: the match hangs on them earlier");
    field.Left = 300;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 5, "but not while enough would be left");
    field.Left = 100;
    field.Ours[1].TurnsAtMs = 20000;
    last = Tasks(state, field);
    all = Find(last, TaskKind::Relieve, OUR_TOWER);
    Check(all && all->Wanted == 20 && !Find(last, TaskKind::Relieve, OUR_GRAVEYARD),
          "one that burns before anybody is there takes nobody from the other");
    field.Ours[1] = other;
    field.Left = 200;
    for (bool const calls : {false, true})
    {
        field.OurCaptain = Point{950, 0};
        field.CaptainCalls = calls;
        last = Tasks(state, field);
        all = Find(last, TaskKind::Relieve, OUR_TOWER);
        Check(all && all->Wanted == 5, "our captain's call does not bring the end nearer for a tower");
        Check(static_cast<bool>(Find(last, TaskKind::Relieve, Alterac::OUR_CAPTAIN)) == calls, "but he gets help");
    }
    field.OurCaptain.reset();
    field.CaptainCalls = false;
    field.Left = 100;
    field.Theirs[0].Burnt = field.Theirs[1].Burnt = false;
    field.Ours[0].Burnt = true;
    field.Ours[0].Assault = Side::Nobody;
    field.Ours[0].Owner = Side::Them;
    Check(!Find(Tasks(Army(40, {900, 0}), field), TaskKind::Relieve, OUR_TOWER), "nor for a burnt one");
    field.Ours[1].Owner = Side::Them;
    Check(Find(Tasks(Army(40, {900, 0}), field), TaskKind::Relieve, OUR_GRAVEYARD), "a lost graveyard is taken back");
    field.Middle.Assault = Side::Them;
    Check(Find(Tasks(Army(40, {600, 0}), field), TaskKind::Take, MIDDLE), "the middle is contested");
    field.Middle.Owner = Side::Us;
    field.Middle.TurnsAtMs = 200000;
    Check(Find(Tasks(Army(40, {600, 0}), field), TaskKind::Relieve, MIDDLE), "and won back");

    field = Opening();
    field.Ours[0].Assault = field.Ours[1].Assault = Side::Them;
    field.Ours[0].TurnsAtMs = 200000;
    field.Ours[1].TurnsAtMs = 100000;
    Alterac::Rules rules;
    rules.RecallHands = 12;
    rules.RecallMost = 0.6f;
    tasks = Tasks(Army(40, {500, 0}), field, rules);
    Check(Find(tasks, TaskKind::Relieve, OUR_TOWER) && Find(tasks, TaskKind::Relieve, OUR_GRAVEYARD),
          "two places, two groups");
    rules.RecallsAsOne = true;
    tasks = Tasks(Army(40, {500, 0}), field, rules);
    Task const* const together = Find(tasks, TaskKind::Relieve, OUR_TOWER);
    Check(together && together->Wanted == 12 && !Find(tasks, TaskKind::Relieve, OUR_GRAVEYARD),
          "as one: all of them for the tower first");
    state = Army(40, {500, 0});
    state.Enemies = [](Point const& at) { return Crowd{static_cast<uint8_t>(at.X < 50 ? 20 : 0), 0, 0, 0}; };
    tasks = Tasks(state, field, rules);
    Check(Find(tasks, TaskKind::Relieve, OUR_TOWER) && Find(tasks, TaskKind::Relieve, OUR_TOWER)->Wanted == 21,
          "as one: also against half their side");
    field.Ours[0].Owner = Side::Them;
    field.Ours[0].Assault = Side::Us;
    tasks = Tasks(Army(40, {500, 0}), field, rules);
    Check(Find(tasks, TaskKind::HoldAssault, OUR_TOWER) && Find(tasks, TaskKind::Relieve, OUR_GRAVEYARD),
          "as one: who holds a place on its way back to us stays");
    field.Ours[0] = field.Ours[1];
    field.Ours[0].Id = OUR_TOWER;
    field.Ours[0].Assault = Side::Nobody;
    field.Ours[0].Owner = Side::Them;
    field.Ours[0].TurnsAtMs = 0;
    tasks = Tasks(Army(40, {500, 0}), field, rules);
    Check(Find(tasks, TaskKind::Relieve, OUR_GRAVEYARD) && !Find(tasks, TaskKind::Relieve, OUR_TOWER),
          "as one: before one that is lost already comes one that can still be reached");
}

void TestBoss()
{
    Alterac::Field field = Opening();
    field.Middle.Owner = Side::Us;
    field.MineIsOurs = true;
    field.Theirs[0].Burnt = field.Theirs[1].Burnt = true;
    std::vector<Task> tasks = Tasks(Army(40, {1200, 0}), field);
    Task const* boss = Find(tasks, TaskKind::BossGroup, Alterac::BOSS);
    Check(boss && Straight(boss->At, field.Rally) < 1, "with two towers burnt the side gathers before him");
    Check(boss && boss->Wanted == 40 && !Find(tasks, TaskKind::BossGroup, Alterac::CAPTAIN), "all of it");
    field.Rally = {1969, 0};
    SideState half = Army(40, {1200, 0});
    for (int i = 0; i < 10; ++i)
        half.Members[i].At = field.Rally;
    tasks = Tasks(half, field);
    boss = Find(tasks, TaskKind::BossGroup, Alterac::BOSS);
    Check(boss && Straight(boss->At, field.Rally) < 1, "ten at the rally point are no attack yet");
    half.Members[0].At = *field.Boss;
    tasks = Tasks(half, field);
    boss = Find(tasks, TaskKind::BossGroup, Alterac::BOSS);
    Check(boss && Straight(boss->At, *field.Boss) < 1, "in the fight they go on");
    tasks = Tasks(Army(20, {1900, 0}), field);
    boss = Find(tasks, TaskKind::BossGroup, Alterac::BOSS);
    Check(boss && Straight(boss->At, *field.Boss) < 1, "gathered, it goes in");
    field.Boss.reset();
    Check(!Find(Tasks(Army(40, {1200, 0}), field), TaskKind::BossGroup, Alterac::BOSS), "he is dead");
}
void TestFirm()
{
    Alterac::Field field = Opening();
    field.Captain.reset();
    field.Theirs[0].Assault = Side::Us;
    field.Theirs[0].TurnsAtMs = 200000;
    Alterac::Rules rules;
    rules.Window = 1;
    std::vector<Task> tasks = Tasks(Army(40, {1000, 0}), field, rules);
    Check(Find(tasks, TaskKind::Take, FIRST_TOWER + 1), "without the rule they go on at once");
    rules.FirmYards = 50.0f;
    tasks = Tasks(Army(40, {1000, 0}), field, rules);
    Task const* const held = Find(tasks, TaskKind::HoldAssault, FIRST_TOWER);
    Check(!Find(tasks, TaskKind::Take, FIRST_TOWER + 1), "firm: nobody goes far on before the place has turned");
    Check(held && held->Wanted > 30 && Hands(tasks) == 40, "firm: all who are free stay there");
    rules.FirmYards = 150.0f;
    tasks = Tasks(Army(40, {1000, 0}), field, rules);
    Check(Find(tasks, TaskKind::Take, FIRST_TOWER + 1), "firm: a place close by is taken meanwhile");
}
void TestCaptain()
{
    Alterac::Field field = Opening();
    field.CaptainRally = {1050, 150};
    Alterac::Rules thirteen;
    thirteen.CaptainHands = 13;
    auto const goal = [&](SideState const& state)
    {
        std::vector<Task> const tasks = Tasks(state, field, thirteen);
        Task const* const captain = Find(tasks, TaskKind::BossGroup, Alterac::CAPTAIN);
        return captain ? std::optional<Point>(captain->At) : std::nullopt;
    };
    auto const waits = [&](SideState const& state)
    { return goal(state) && Straight(*goal(state), field.CaptainRally) < 1.0f; };
    auto const goesIn = [&](SideState const& state)
    { return goal(state) && Straight(*goal(state), *field.Captain) < 1.0f; };

    Check(waits(Army(40, {0, 0})), "captain: they gather before his house");
    SideState few = Army(40, {0, 0});
    TaskKey key;
    key.Kind = TaskKind::BossGroup;
    key.Place = Alterac::CAPTAIN;
    for (int i = 0; i < 13; ++i)
        few.Members[i].Holds = key;

    for (int i = 0; i < 5; ++i)
        few.Members[i].At = field.CaptainRally;

    Check(waits(few), "captain: five wait for one more");
    for (int i = 20; i < 30; ++i)
        few.Members[i].At = field.CaptainRally;

    Check(waits(few), "captain: who is there for the tower does not count");
    few.Members[5].At = field.CaptainRally;
    Check(goesIn(few), "captain: six of his group go in");
    for (int i = 0; i < 3; ++i)
        few.Members[i].At = {0, 0};

    few.Members[5].At = *field.Captain;
    Check(goesIn(few), "captain: once inside, three fight on");

    // Four of the group wait on while the others have something better to do
    SideState stuck = Army(40, {0, 0});
    for (int i = 0; i < 4; ++i)
    {
        stuck.Members[i].Holds = key;
        stuck.Members[i].At = field.CaptainRally;
    }

    Alterac::Gathering gathering;
    auto const at = [&](uint32_t ms) -> std::optional<Point>
    {
        stuck.NowMs = ms;
        std::vector<Task> const tasks = Alterac::Tasks(stuck, field, {}, gathering);
        Task const* const captain = Find(tasks, TaskKind::BossGroup, Alterac::CAPTAIN);
        return captain ? std::optional<Point>(captain->At) : std::nullopt;
    };
    Check(Straight(*at(1000), field.CaptainRally) < 1.0f, "captain: four wait");
    Check(Straight(*at(92000), *field.Captain) < 1.0f, "captain: half of them go in after three waves");
    stuck.Members[0].At = *field.Captain;
    at(93000);
    stuck.Members[0].At = field.CaptainRally;
    Check(Straight(*at(94000), *field.Captain) < 1.0f, "captain: and are not called back");
    stuck.Members[0].At = stuck.Members[1].At = {0, 0};
    gathering = {};
    at(100000);
    Check(!at(191000) && !at(300000), "captain: with two the task goes for a while");
    Check(at(400000).has_value(), "captain: later they try again");

    SideState riding = Army(40, {0, 0});
    riding.Members[39].Human = true;
    riding.Members[39].At = field.CaptainRally;
    Alterac::Gathering alone;
    Alterac::Tasks(riding, field, {}, alone);
    Check(!alone.FirstMs, "captain: a person there does not start their wait");

    SideState persons = Army(40, {0, 0});
    for (int i = 0; i < 27; ++i)
        persons.Members[i].Human = true;

    Check(goal(persons).has_value(), "captain: thirteen beside the persons are a group");
    persons.Members[27].Human = true;
    Check(!goal(persons), "captain: with fewer nobody waits for persons");

    Alterac::Gathering left;
    left.WentIn = true;
    Alterac::Tasks(Army(0, {0, 0}), field, {}, left);
    Check(!left.WentIn, "captain: with nobody left the next group gathers again");
}

// Near the end half the side goes for one tower: only those who come in time, and of those who are free
void TestLastTower()
{
    Alterac::Field field = Opening();
    field.Left = 100;
    field.Ours[0].Assault = Side::Them;
    field.Ours[0].TurnsAtMs = 200000;
    auto const hands = [&](SideState const& state)
    {
        std::vector<Task> const tasks = Tasks(state, field);
        Task const* const task = Find(tasks, TaskKind::Relieve, OUR_TOWER);
        return task ? static_cast<int>(task->Wanted) : 0;
    };

    SideState state = Army(40, {900, 0});
    for (size_t i = 5; i < state.Members.size(); ++i)
        state.Members[i].At = {3000, 0};

    Check(hands(state) == 5, "the last tower: when half would come too late the five who are near enough go");
    state.Members[4].At = {3000, 0};
    Check(!hands(state), "the last tower: nobody when even those come too late");

    state = Army(40, {900, 0});
    for (size_t i = 0; i < 30; ++i)
        state.Members[i].Led = true;

    Check(hands(state) == 5, "the last tower: half of those who follow nobody");
    Check(hands(Army(5, {900, 0})) == 2, "the last tower: two of five");
    Check(hands(Army(1, {900, 0})) == 1, "the last tower: one alone goes too");
}

void TestOurCaptain()
{
    Alterac::Field field = Opening();
    field.OurCaptain = {150, 0};
    Alterac::Rules rules;
    rules.CaptainGuards = 10;
    auto const saves = [&](Point const& from)
    { return Find(Tasks(Army(40, from), field, rules), TaskKind::Relieve, Alterac::OUR_CAPTAIN) != nullptr; };
    Check(!saves({200, 0}), "our captain: while he is left alone nobody goes to him");
    field.CaptainCalls = true;
    Check(saves({200, 0}), "our captain: some ride back when he calls");
    Check(!saves({3000, 0}), "our captain: too far away to come in time");
    rules.CaptainGuards = 0;
    Check(!saves({200, 0}), "our captain: without the rule nobody goes");
    field.Left = 100;
    std::vector<Task> const tasks = Tasks(Army(40, {200, 0}), field, rules);
    Task const* const last = Find(tasks, TaskKind::Relieve, Alterac::OUR_CAPTAIN);
    Check(last && last->Wanted == 10, "our captain: with few reinforcements left a quarter goes to look");
    SideState seen = Army(40, {200, 0});
    seen.Enemies = [](Point const&) { return Crowd{1, 0, 0, 0}; };
    std::vector<Task> const one = Tasks(seen, field, rules);
    Check(Find(one, TaskKind::Relieve, Alterac::OUR_CAPTAIN)->Wanted == 5, "our captain: not for one enemy");
    seen.Enemies = [](Point const&) { return Crowd{15, 0, 0, 0}; };
    std::vector<Task> const many = Tasks(seen, field, rules);
    Check(Find(many, TaskKind::Relieve, Alterac::OUR_CAPTAIN)->Wanted == 16, "our captain: one more than they are");
    rules.LastAll = false;
    Check(!saves({200, 0}), "our captain: also only by its rule");
}
}  // namespace

int main()
{
    TestOpening();
    TestFirm();
    TestCaptain();
    TestOurCaptain();
    TestLastTower();
    TestTowers();
    TestBoss();
    std::printf("bg-alterac selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
