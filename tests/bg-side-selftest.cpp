/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the rules of a battleground's side (src/Bot/Battleground/):
//  1. SightingBoard: an enemy counts once, after the delay for the side and at once for who sees it, and is forgotten.
//  2. SideTasks: written states, each with the task list worked out beforehand; no more hands than members, every task
//     with an end.
//  3. SideAssign: over a written sequence no goal changes without an event; people fill what they do; a side without
//     the wanted abilities still fills every task; the time a pass takes.
//  4. SideGroups: who waits for whom; in, hold up, gather or leave.
//  5. SideAim: places needed, the worth of a flag, the last minutes, reinforcements.
// Build: clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I src/Bot/Battleground tests/bg-side-selftest.cpp

#include <array>
#include <chrono>
#include <cstdio>
#include <string>

#include "PersonWatch.h"
#include "SideAim.h"
#include "SideAssign.h"
#include "SideCalls.h"
#include "SideCompany.h"
#include "SideGroups.h"
#include "SideLosses.h"
#include "SideMuster.h"
#include "SideOrders.h"
#include "SideTasks.h"
#include "SightingBoard.h"

namespace
{
using namespace BgSide;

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

void CheckText(std::string const& got, std::string const& expected, std::string const& what)
{
    Check(got == expected, what + "\n  got      " + got + "\n  expected " + expected);
}

// ---------------------------------------------------------------- sightings

void TestBoard()
{
    constexpr uint32_t delay = 3000;
    constexpr Point here = {100.0f, 100.0f};
    constexpr Point there = {400.0f, 100.0f};
    constexpr uint64_t enemy = 77;
    SightingBoard board;
    board.Join(1, delay);
    board.Join(2, delay);

    board.See(1, {{enemy, here, true}}, 1000);
    Check(board.Known(1000, AT_PLACE, 1)(here).Number == 1, "who sees it knows at once");
    Check(board.Known(3999)(here).Number == 0, "the side does not before the delay");
    Check(board.Known(3999, AT_PLACE, 2)(here).Number == 0, "nor does another member");
    Check(board.Known(4000)(here).Number == 1, "after it the side does");
    board.See(2, {{enemy, here, true}}, 4000);
    Crowd const crowd = board.Known(8000)(here);
    Check(crowd.Number == 1 && crowd.Healers == 1, "two who see the same enemy count it once");
    Check(crowd.FirstMs == 1000 && crowd.LastMs == 4000, "first and last sight of both");
    Check(board.Known(4000 + SIGHTING_AGE_MS)(here).Number == 1, "still known at its age");
    Check(board.Known(4001 + SIGHTING_AGE_MS)(here).Number == 0, "forgotten after it");

    SightingBoard rider;
    rider.Join(1, delay);
    rider.See(1, {{enemy, here}}, 0);
    rider.See(1, {{enemy, here}}, 5000);
    rider.See(1, {{enemy, there}}, 6000);
    Check(rider.Known(7000)(here).Number == 1 && rider.Known(7000)(there).Number == 0, "news of a move takes its time");
    Check(rider.Known(9000)(here).Number == 0 && rider.Known(9000)(there).Number == 1, "then the new point holds");
    for (uint32_t second = 7; second < 30; ++second)
        rider.See(1, {{enemy, {400.0f + 14.0f * second, 100.0f}}}, second * 1000);
    Crowd const riding = rider.Known(29000, 5 * AT_PLACE)({400.0f + 14.0f * 29, 100.0f});
    Check(riding.Number == 1, "one who rides on in sight is told again and again");

    rider.Fell(1, enemy, 29000);
    Check(rider.Known(29000, 5 * AT_PLACE)({806.0f, 100.0f}).Number == 0, "a dead enemy is gone");
    rider.See(9, {{enemy, here}}, 30000);
    Check(rider.Known(60000)(here).Number == 0, "who has not joined writes nothing");

    SightingBoard pair;
    pair.Join(1, delay);
    pair.Join(2, delay);
    for (MemberId const member : {1u, 2u})
        for (uint32_t const at : {0u, 5000u})
            pair.See(member, {{enemy, here}}, at);
    pair.Fell(1, enemy, 5500);
    Check(pair.Known(6000)(here).Number == 0, "one who saw it die is enough");
    pair.See(2, {{enemy, here}}, 60000);
    Check(pair.Known(63000)(here).Number == 1, "back from the graveyard it counts again");

    SightingBoard moved;
    moved.Join(1, delay);
    moved.Join(2, delay);
    for (uint32_t second = 0; second < 5; ++second)
        moved.See(1, {{enemy, here}}, second * 1000);
    moved.See(2, {{enemy, there}}, 5000);
    moved.See(2, {{enemy, there}}, 8000);
    moved.See(1, {{enemy, there}}, 8500);
    Check(moved.Known(8500)(there).Number == 1 && moved.Known(8500)(here).Number == 0,
          "a new sight by another does not bring the old point back");
    Check(moved.Known(8499)(there).Number == 1, "a clock a little behind loses nothing");

    // Only what the caller reports as seen gets in: one who hides among others does not
    SightingBoard stealth;
    stealth.Join(1, delay);
    stealth.See(1, {{enemy, here}}, 0);
    Check(stealth.Known(delay)(here).Number == 1, "of two at a place the one in stealth is not counted");

    bool inRange = true;
    for (MemberId member = 1; member < 500; ++member)
        inRange &=
            TellDelay(member) >= TELL_DELAY_LEAST_MS && TellDelay(member) <= TELL_DELAY_LEAST_MS + TELL_DELAY_SPREAD_MS;
    Check(inRange && TellDelay(1) != TellDelay(2), "each member's delay lies between two and four seconds");
}

// ---------------------------------------------------------------- tasks

enum : PlaceId
{
    ST,
    BS,
    FA,
    LM,
    GM
};
char const* const PLACE_NAMES[] = {"ST", "BS", "FA", "LM", "GM"};
constexpr Point AT[] = {{1167.0f, 1200.0f}, {977.0f, 1046.0f}, {806.0f, 874.0f}, {856.0f, 1149.0f}, {1147.0f, 848.0f}};
constexpr Point BASE = {1310.0f, 1310.0f};
constexpr Point OUR_FLAG = {1540.0f, 1481.0f};
constexpr Point THEIR_FLAG = {916.0f, 1434.0f};
constexpr Point MIDDLE = {1227.0f, 1476.0f};
constexpr Point EYE_FLAG = {980.0f, 1010.0f};
constexpr float RIDE = 11.2f;
constexpr float ROAD = 1.3f;  // a way is longer than the straight line
constexpr uint32_t NOW = 100000;
constexpr uint32_t SECOND = 1000;

char const* Name(TaskKind kind)
{
    constexpr std::array<char const*, static_cast<size_t>(TaskKind::Count)> names = {
        "Guard",   "Relieve", "Take",   "Hold",       "Carry",     "Escort",   "Recover",
        "Reserve", "Crew",    "Gunner", "HuntEngine", "CarryBomb", "BossGroup"};
    return names[static_cast<size_t>(kind)];
}

struct Board
{
    SideState State;
    MapRules Rules;
    Aim Goal;
    std::vector<std::pair<Point, uint8_t>> Foes;
    bool HasPlaces = true;

    explicit Board(bool places = true) : HasPlaces(places)
    {
        State.NowMs = NOW;
        State.Home = BASE;
        State.Way = [](Point const& a, Point const& b) { return ROAD * Straight(a, b); };
        State.Enemies = [this](Point const& at)
        {
            Crowd crowd;
            for (auto const& [where, number] : Foes)
                if (Straight(where, at) <= AT_PLACE)
                    crowd.Number += number;
            return crowd;
        };
        if (places)
            for (PlaceId id = ST; id <= GM; ++id)
            {
                Place place;
                place.Id = id;
                place.At = AT[id];
                State.Places.push_back(place);
            }
        else
        {
            State.Home = OUR_FLAG;
            Rules.Middle = MIDDLE;
            State.Flags = {{Side::Us, FlagState::Home, OUR_FLAG}, {Side::Them, FlagState::Home, THEIR_FLAG}};
        }
    }
    Board(Board const&) = delete;

    Board& Own(std::initializer_list<PlaceId> places)
    {
        for (PlaceId const id : places)
            State.Places[id].Owner = Side::Us;
        return *this;
    }

    Board& Put(int number, Point const& at)
    {
        for (int i = 0; i < number; ++i)
        {
            Member member;
            member.Id = static_cast<MemberId>(State.Members.size() + 1);
            member.At = at;
            member.Speed = HasPlaces ? RIDE : RUN_SPEED;
            State.Members.push_back(member);
        }
        return *this;
    }

    Board& Foe(int number, Point const& at)
    {
        Foes.emplace_back(at, static_cast<uint8_t>(number));
        return *this;
    }

    Board& Assault(PlaceId id, Side by, uint32_t seconds)
    {
        State.Places[id].Assault = by;
        State.Places[id].TurnsAtMs = NOW + seconds * SECOND;
        return *this;
    }

    std::vector<Task> Tasks() const { return ListTasks(State, Rules, Goal); }
};

std::string Text(std::vector<Task> const& tasks)
{
    std::string text;
    for (Task const& task : tasks)
    {
        if (!text.empty())
            text += ", ";
        text += Name(task.Key.Kind);
        if (task.Key.AboutFlag)
            text += task.Key.FlagOf == Side::Us ? " ours" : " flag";
        else if (task.Key.Place != NO_PLACE)
            text += std::string(" ") + PLACE_NAMES[task.Key.Place];
        text += " " + std::to_string(task.Wanted);
    }
    return text;
}

void CheckState(Board const& board, std::string const& expected, std::string const& what)
{
    std::vector<Task> const tasks = board.Tasks();
    CheckText(Text(tasks), expected, what);
    size_t wanted = 0;
    bool ends = true;
    for (Task const& task : tasks)
    {
        wanted += task.Wanted;
        ends &= task.End != TaskEnd::Time || task.EndsAtMs > board.State.NowMs;
    }
    Check(wanted <= board.State.Members.size(), what + ": no more hands than members");
    Check(ends, what + ": every task ends");
}

void TestPlaces()
{
    {
        Board board;
        board.Put(15, BASE);
        CheckState(board, "Take ST 8, Take BS 7", "the start: two groups to the two nearest");
    }
    {
        Board board;
        board.Own({ST}).Put(3, AT[ST]).Put(12, AT[BS]);
        CheckState(board, "Guard ST 3, Take BS 6, Take LM 6", "the only place has three guards");
    }
    {
        Board board;
        board.Rules.Groups = 1;
        board.Own({ST, BS}).Put(2, AT[ST]).Put(13, AT[BS]).Foe(4, AT[LM]);
        CheckState(board, "Guard ST 2, Guard BS 2, Take LM 11", "the nearest place, whoever is known there");
        board.Rules.FoeYards = 40.0f;
        CheckState(board, "Guard ST 2, Guard BS 2, Take FA 11", "a little further where nobody is known");
        for (size_t i = 2; i < 15; ++i)
            board.State.Members[i].Holds = TaskKey{TaskKind::Take, LM};
        CheckState(board, "Guard ST 2, Guard BS 2, Take LM 11", "but who is under way does not turn for four");
    }
    {
        Board board;
        board.Own({ST, BS}).Put(2, AT[ST]).Put(13, AT[BS]);
        CheckState(board, "Guard ST 2, Guard BS 2, Take LM 6, Take FA 5", "two at each quiet place, the rest on");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]).Foe(3, AT[LM]);
        CheckState(board, "Relieve LM 4, Guard ST 2, Guard BS 2, Take FA 7", "three seen: relief in time makes four");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]).Foe(6, AT[LM]);
        CheckState(board, "Relieve LM 9, Guard ST 2, Guard BS 2, Reserve 2",
                   "too late for the guards: seven come who are enough alone");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]).Foe(10, AT[LM]);
        CheckState(board, "Guard ST 2, Guard BS 2, Guard LM 2, Take FA 5, Take GM 4",
                   "more than it is worth: let go, and take elsewhere");
        board.Rules.Yields = 3;
        CheckState(board, "Guard ST 2, Guard BS 2, Take FA 6, Take GM 5", "nobody is sent into it");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]).Foe(3, AT[LM]);
        board.Rules.Reliefs = 2;
        CheckState(board, "Guard ST 2, Guard BS 2, Guard LM 2, Take FA 5, Take GM 4", "no help while it stands");
        board.Assault(LM, Side::Them, 40);
        CheckState(board, "Relieve LM 4, Guard ST 2, Guard BS 2, Take FA 7", "help once it changes hands");
        board.Rules.Reliefs = 3;
        CheckState(board, "Guard ST 2, Guard BS 2, Take LM 6, Take FA 5", "or none then");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(13, AT[BS]).Assault(LM, Side::Them, 40);
        CheckState(board, "Relieve LM 4, Guard ST 2, Guard BS 2, Take FA 7", "lost with nobody left: won back at once");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(13, AT[BS]).Assault(LM, Side::Them, 5);
        CheckState(board, "Guard ST 2, Guard BS 2, Take LM 6, Take FA 5", "its minute runs out first: taken anew");
    }
    {
        Board board;
        board.Own({ST}).Put(3, AT[ST]).Put(7, AT[BS]).Put(5, AT[ST]).Assault(BS, Side::Us, 50);
        for (size_t m = 3; m < 10; ++m)
            board.State.Members[m].Holds = TaskKey{TaskKind::Take, BS};
        CheckState(board, "Guard ST 3, Hold BS 7, Take LM 5", "who made the assault holds it for its minute");
    }
    {
        Board board;
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]);
        board.Goal = {AimKind::KeepLead, 3};
        board.Rules.GoesOn = true;
        CheckState(board, "Guard ST 2, Guard BS 2, Guard LM 2, Take FA 5, Take GM 4", "or on to the next place");
        board.Rules.GoesOn = false;
        CheckState(board, "Guard ST 2, Guard BS 2, Guard LM 2, Reserve 9", "enough places and ahead: a reserve");
        Check(Straight(board.Tasks().back().At, AT[BS]) < 1.0f || Straight(board.Tasks().back().At, AT[LM]) < 1.0f,
              "the reserve waits in the middle of what is held");
    }
    {
        Board board;
        board.Own({ST}).Put(4, AT[ST]);
        CheckState(board, "Guard ST 1, Take BS 3", "a side of four: one guard, the rest together");
    }
    {
        Board board;
        board.Own({ST}).Put(15, AT[ST]).Foe(6, AT[BS]);
        CheckState(board, "Guard ST 3, Take BS 7, Take LM 5", "a guarded goal gets one more than its guards");
    }
}

void TestLosses()
{
    {
        Board board;
        board.Own({ST}).Put(3, AT[ST]).Put(3, AT[BS]).Put(9, AT[ST]).Assault(BS, Side::Us, 50).Foe(14, AT[BS]);
        for (size_t m = 3; m < 6; ++m)
            board.State.Members[m].Holds = TaskKey{TaskKind::Take, BS};
        CheckState(board, "Guard ST 3, Hold BS 3, Take LM 5, Take GM 4", "an assault that is lost draws nobody else");
    }
    {
        Board board;
        board.Put(15, BASE);
        Task boss;
        boss.Key.Kind = TaskKind::BossGroup;
        boss.At = MIDDLE;
        boss.Wanted = 10;
        boss.Worth = 90.0f;
        boss.End = TaskEnd::Turned;
        board.State.Extra.push_back(boss);
        CheckState(board, "BossGroup 10, Take ST 5", "a map's own task comes first by its worth");
    }
    {
        Board board(false);
        board.Put(8, MIDDLE);
        board.State.Members[0].Led = true;
        board.State.Flags[1] = {Side::Them, FlagState::Carried, MIDDLE, Side::Us, 1};
        CheckState(board, "Carry flag 1, Escort flag 2, Guard ours 3, Reserve 2",
                   "a carrier whom a player leads still makes the side eight");
    }
}

void TestFlags()
{
    {
        Board board(false);
        board.Put(10, OUR_FLAG);
        CheckState(board, "Guard ours 3, Take flag 3, Reserve 4", "both flags home: three, three and the middle");
    }
    {
        Board board(false);
        board.Put(2, OUR_FLAG).Put(8, MIDDLE);
        board.State.Flags[1] = {Side::Them, FlagState::Carried, MIDDLE, Side::Us, 3};
        CheckState(board, "Carry flag 1, Escort flag 2, Guard ours 3, Reserve 4", "we carry, ours is home");
        Check(board.Tasks().front().Tools && !board.Tasks().back().Tools, "only the carrier uses its means");
        board.Rules.RestEscorts = true;
        CheckState(board, "Carry flag 1, Escort flag 6, Guard ours 3", "by the other rule the rest goes with it");
        board.Rules.MeetGuards = 1;
        CheckState(board, "Carry flag 1, Escort flag 8, Guard ours 1", "and two of the guards come to meet it");
        board.Foes.emplace_back(OUR_FLAG, 1);
        Check(board.Tasks().back().Wanted == 3, "but not with an enemy near our flag");
    }
    {
        Board board(false);
        board.Put(2, OUR_FLAG).Put(8, MIDDLE);
        board.State.Flags[0] = {Side::Us, FlagState::Carried, MIDDLE, Side::Them};
        CheckState(board, "Recover ours 7, Take flag 3", "they carry: the middle and the home guards hunt together");
        board.Rules.Trades = true;
        CheckState(board, "Recover ours 4, Take flag 6", "by the other rule four hunt and the rest goes for theirs");
        board.Rules.Hunters = 2;
        CheckState(board, "Recover ours 2, Take flag 8", "or two, by its number");
    }
    {
        Board board(false);
        board.Put(10, MIDDLE);
        board.State.Flags[0] = {Side::Us, FlagState::Carried, THEIR_FLAG, Side::Them};
        board.State.Flags[1] = {Side::Them, FlagState::Carried, OUR_FLAG, Side::Us, 3};
        CheckState(board, "Carry flag 1, Escort flag 2, Recover ours 7", "both out: three stay, seven go together");
        Check(board.Tasks().back().Together, "and the seven are one group");
    }
    {
        Board board(false);
        board.Put(10, MIDDLE);
        board.State.Flags[0] = {Side::Us, FlagState::Dropped, MIDDLE, Side::Nobody, NO_MEMBER, NOW + 10 * SECOND};
        CheckState(board, "Recover ours 2, Take flag 3, Reserve 5", "ours lies there: two stand on it");
        board.Rules.FallenHands = 4;
        CheckState(board, "Recover ours 4, Take flag 3, Reserve 3", "or four, by its number");
    }
    {
        Board board(false);
        board.Put(3, OUR_FLAG).Put(3, THEIR_FLAG).Put(4, MIDDLE);
        for (size_t m = 3; m < 6; ++m)
            board.State.Members[m].Holds = TaskKey{TaskKind::Take, NO_PLACE, Side::Them, true};
        CheckState(board, "Guard ours 3, Take flag 7", "the field is ours: the middle goes along");
        board.Foe(3, MIDDLE);
        CheckState(board, "Guard ours 3, Take flag 3, Reserve 4", "it is not: the middle holds it");
        board.Foe(3, THEIR_FLAG);
        CheckState(board, "Guard ours 3, Take flag 4, Reserve 3", "three defend their flag: four go");
    }
    {
        Board board(false);
        board.Put(10, OUR_FLAG);
        board.Goal = {AimKind::MustScore, 0};
        CheckState(board, "Guard ours 1, Take flag 9", "it must score: all but one go");
    }
    for (int const hands : {1, 2})
    {
        Board board(false);
        board.Put(hands, OUR_FLAG);
        CheckState(board, hands == 1 ? "Take flag 1" : "Take flag 2", "one or two go for the flag");
        board.Foe(1, OUR_FLAG);
        CheckState(board, hands == 1 ? "Take flag 1" : "Relieve ours 1, Take flag 1",
                   "with an enemy at ours one of two stays");
    }
    {
        Board board(false);
        board.Put(3, OUR_FLAG);
        CheckState(board, "Guard ours 1, Take flag 2", "of three one stays at home");
    }
    {
        Board board(false);
        board.Put(10, OUR_FLAG);
        board.Goal = {AimKind::KeepLead, 0};
        CheckState(board, "Guard ours 4, Take flag 3, Reserve 3", "it must not lose the flag: four at home");
    }
    {
        Board board(false);
        board.Put(3, OUR_FLAG).Put(7, MIDDLE);
        board.State.Flags[0].State = board.State.Flags[1].State = FlagState::Away;
        CheckState(board, "Guard ours 3, Reserve 7", "after a capture the guards stay at the stand");
    }
    // Eye: heads count, no assault; a flag without a side in the middle
    auto const eye = [](Board& board)
    {
        board.State.Places.pop_back();
        board.State.Flags = {{Side::Nobody, FlagState::Home, EYE_FLAG}};
        board.Rules.AssaultSeconds = 0.0f;
        board.Rules.PlacesForFlag = 2;
    };
    {
        Board board;
        eye(board);
        board.Own({ST}).Put(3, AT[ST]).Put(12, AT[BS]);
        CheckState(board, "Guard ST 3, Take BS 6, Take LM 6", "one tower: towers before the flag");
    }
    {
        Board board;
        eye(board);
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]);
        CheckState(board, "Guard ST 2, Guard BS 2, Guard LM 2, Take flag 3, Take FA 6", "three towers: the flag too");
    }
    {
        Board board;
        eye(board);
        board.Own({ST, BS, LM}).Put(2, AT[ST]).Put(11, AT[BS]).Put(2, AT[LM]).Foe(3, AT[LM]);
        CheckState(board, "Relieve LM 4, Guard ST 2, Guard BS 2, Take flag 3, Take FA 4", "a tower is relieved too");
    }
    {
        Board board;
        eye(board);
        board.Own({ST, BS}).Put(2, AT[ST]).Put(13, AT[BS]);
        board.State.Flags[0] = {Side::Nobody, FlagState::Carried, AT[LM], Side::Them};
        CheckState(board, "Guard ST 2, Guard BS 2, Recover flag 4, Take LM 7", "they carry it: one group after them");
        board.Rules.Middle = EYE_FLAG;
        board.Rules.MiddleHands = 5;
        CheckState(board, "Guard ST 2, Guard BS 2, Recover flag 5, Take LM 6", "the middle's hands go after it");
        board.State.Flags[0] = {Side::Nobody, FlagState::Away, EYE_FLAG};
        CheckState(board, "Guard ST 2, Guard BS 2, Take flag 5, Take LM 6", "they wait where it comes back");
        board.State.Flags[0] = {Side::Nobody, FlagState::Carried, AT[ST], Side::Us, 1};
        CheckState(board, "Carry flag 1, Escort flag 2, Guard ST 2, Guard BS 2, Take flag 8",
                   "ours is on its way: they wait for the next");
    }
    {
        Board board;
        eye(board);
        board.Rules.PlacesForFlag = 4;
        board.Rules.Groups = 2;
        board.Own({ST, BS, LM}).Put(15, AT[BS]);
        std::string const asReserve = Text(board.Tasks());
        board.Rules.RestForFlag = true;
        std::string const forFlag = Text(board.Tasks());
        Check(asReserve.find("Reserve") != std::string::npos, "three towers: some have nothing to do: " + asReserve);
        Check(forFlag.find("Take flag") != std::string::npos && forFlag.find("Reserve") == std::string::npos,
              "with the rule they go for the flag: " + forFlag);
        board.State.Flags[0] = {Side::Nobody, FlagState::Carried, AT[FA], Side::Them};
        Check(Text(board.Tasks()).find("Recover flag") != std::string::npos, "or after its carrier");
        board.State.Flags[0] = {Side::Nobody, FlagState::Carried, AT[ST], Side::Us, 1};
        Check(Text(board.Tasks()).find("Reserve") == std::string::npos, "or beside ours");
    }
    {
        Board board;
        eye(board);
        board.Rules.PlacesForFlag = 4;
        board.Rules.QuietGuards = 1;
        board.Rules.GoesOn = true;
        board.Rules.RestForFlag = true;
        board.Own({ST, BS, FA, LM}).Put(15, AT[BS]);
        board.State.Flags[0] = {Side::Nobody, FlagState::Carried, EYE_FLAG, Side::Them};
        CheckState(board, "Guard ST 1, Guard BS 1, Guard FA 1, Guard LM 1, Recover flag 11", "without a limit all go");
        board.Rules.MostForFlag = 5;
        CheckState(board, "Guard ST 1, Guard BS 1, Guard FA 1, Guard LM 1, Recover flag 9, Reserve 2",
                   "with one the others stay near the towers");
        board.Rules.MostForFlag = 3;
        CheckState(board, "Guard ST 1, Guard BS 1, Guard FA 1, Guard LM 1, Recover flag 7, Reserve 4",
                   "a limit below a group's size still sends that many");
    }
    {
        // Eleven bots and four persons who stand idle at the base
        Board board;
        eye(board);
        board.Rules.PlacesForFlag = 4;
        board.Rules.QuietGuards = 1;
        board.Rules.GoesOn = true;
        board.Own({ST, BS, FA}).Put(1, AT[ST]).Put(9, AT[BS]).Put(1, AT[FA]).Put(4, BASE);
        for (size_t i = 11; i < 15; ++i)
            board.State.Members[i].Human = true;
        auto const sentToTower = [&](bool restForFlag)
        {
            board.Rules.RestForFlag = restForFlag;
            std::vector<Task> const tasks = board.Tasks();
            std::vector<int> const given = AssignTasks(board.State, tasks);
            return std::count_if(given.begin(), given.end(),
                                 [&](int task) { return task != NO_TASK && tasks[task].Key.Place == LM; });
        };
        for (Flag const& flag : {Flag{Side::Nobody, FlagState::Home, EYE_FLAG},
                                 Flag{Side::Nobody, FlagState::Dropped, EYE_FLAG},
                                 Flag{Side::Nobody, FlagState::Carried, AT[ST], Side::Us, 4}})
        {
            board.State.Flags[0] = flag;
            auto const without = sentToTower(false);
            auto const with = sentToTower(true);
            Check(without > 0 && with == without, "idle persons take no bot from the tower for the flag: " +
                                                      std::to_string(with) + " of " + std::to_string(without));
        }
    }
    {
        auto const guardOf = [&](bool headsCount)
        {
            Board board;
            if (headsCount)
                eye(board);
            board.Own({ST}).Put(3, AT[ST]).Put(12, AT[BS]);
            std::vector<Task> const tasks = board.Tasks();
            auto const guard =
                std::ranges::find(tasks, TaskKind::Guard, [](Task const& task) { return task.Key.Kind; });
            return guard == tasks.end() || guard->Fits.empty() ? Fit() : guard->Fits.front();
        };
        Check(guardOf(true).Wanted == ABILITY_STURDY, "Eye: who hides does not count at a tower");
        Check(guardOf(false).Wanted & ABILITY_STEALTH, "where a place is captured a hidden guard is good");
    }
}

// ---------------------------------------------------------------- assignment

// One pass; writes what each member holds now
std::vector<int> Pass(Board& board, std::vector<Task>& tasks)
{
    tasks = board.Tasks();
    std::vector<int> const given = AssignTasks(board.State, tasks);
    for (size_t m = 0; m < given.size(); ++m)
        board.State.Members[m].Holds =
            given[m] == NO_TASK ? std::optional<TaskKey>() : std::optional<TaskKey>(tasks[given[m]].Key);
    return given;
}

int CountAt(Board const& board, PlaceId place, bool bots)
{
    int count = 0;
    for (Member const& member : board.State.Members)
        count += member.Holds && member.Holds->Place == place && member.Human != bots;
    return count;
}

void Walk(Board& board, std::vector<Task> const& tasks, std::vector<int> const& given, float seconds)
{
    for (size_t m = 0; m < given.size(); ++m)
    {
        Member& member = board.State.Members[m];
        if (given[m] == NO_TASK || !member.Alive || member.Human)
            continue;
        Point const& to = tasks[given[m]].At;
        float const way = Straight(member.At, to);
        float const step = std::min(way, seconds * member.Speed / ROAD);
        if (way > 0.0f)
        {
            member.At.X += (to.X - member.At.X) * step / way;
            member.At.Y += (to.Y - member.At.Y) * step / way;
        }
    }
    board.State.NowMs += static_cast<uint32_t>(seconds * SECOND);
}

// Eye: four persons stand idle; the tasks stay as they are from pass to pass, wherever that is
void TestIdlePersons()
{
    for (Point const& at : {BASE, AT[ST], AT[BS], AT[FA], EYE_FLAG})
        for (int const middle : {9, 11})
        {
            Board board;
            board.State.Places.pop_back();
            board.State.Flags = {{Side::Nobody, FlagState::Dropped, EYE_FLAG}};
            board.Rules.AssaultSeconds = 0.0f;
            board.Rules.PlacesForFlag = 4;
            board.Rules.QuietGuards = 1;
            board.Rules.GoesOn = true;
            board.Rules.RestForFlag = true;
            board.Own({ST, BS, FA}).Put(4, at).Put(1, AT[ST]).Put(middle, AT[BS]).Put(1, AT[FA]);
            for (size_t i = 0; i < 4; ++i)
                board.State.Members[i].Human = true;

            std::string first;
            for (int pass = 0; pass < 4; ++pass)
            {
                std::vector<Task> tasks;
                Pass(board, tasks);
                std::string const text = Text(tasks) + "; to the tower " + std::to_string(CountAt(board, LM, true));
                if (!pass)
                    first = text;
                Check(text == first, "idle persons change no task: " + text + ", first " + first);
            }
            Check(CountAt(board, LM, true) >= 4, "and cost the tower's group none of its bots: " + first);
        }

    // Who carries the flag has a task, also as a person on the way: as many go along as with a bot
    for (int const middle : {9, 11, 13})
    {
        std::string texts[2];
        for (bool const person : {false, true})
        {
            Board board;
            board.State.Places.pop_back();
            board.State.Flags = {{Side::Nobody, FlagState::Carried, {EYE_FLAG.X, EYE_FLAG.Y + 60.0f}, Side::Us, 1}};
            board.Rules.AssaultSeconds = 0.0f;
            board.Rules.PlacesForFlag = 4;
            board.Rules.QuietGuards = 1;
            board.Rules.GoesOn = true;
            board.Rules.RestForFlag = true;
            board.Own({ST, BS, FA}).Put(1, board.State.Flags[0].At);
            board.Put(1, AT[ST]).Put(middle, AT[BS]).Put(1, AT[FA]);
            board.State.Members[0].Human = board.State.Members[0].Passing = person;
            std::vector<Task> tasks;
            Pass(board, tasks);
            texts[person] = Text(tasks);
        }
        Check(texts[0] == texts[1], "a person who carries: " + texts[1] + ", a bot: " + texts[0]);
    }
}

// Eleven attack the last tower against six; what happens to the goal as they fall
void TestLostAttacks()
{
    auto const begin = [](Board& board)
    {
        board.State.Places.pop_back();
        board.Rules.Groups = 1;
        board.Own({ST, BS}).Put(2, AT[ST]).Put(2, AT[BS]).Put(11, AT[LM]).Foe(6, AT[LM]);
        for (size_t i = 4; i < 15; ++i)
            board.State.Members[i].Holds = TaskKey{TaskKind::Take, LM};
    };
    auto const fall = [](Board& board, size_t from, size_t to)
    {
        for (size_t i = from; i < to; ++i)
            board.State.Members[i].Alive = false;
    };
    {
        Board board;
        begin(board);
        LostAttacks losses;
        Check(losses.Listen(board.State).empty(), "nobody has fallen");
        fall(board, 4, 8);
        Check(losses.Listen(board.State).empty(), "four of eleven: it goes on");
        fall(board, 8, 10);
        Check(losses.Listen(board.State) == std::vector<PlaceId>{LM}, "six of eleven, five left against six: lost");
        board.State.Closed = {LM};
        Check(Text(board.Tasks()).find("Take LM") == std::string::npos, "no group goes there");
        board.Rules.Groups = 2;
        CheckState(board, "Guard ST 2, Guard BS 2, Take FA 11", "but all to the other");
        std::string const open = [&]
        {
            board.State.Closed.clear();
            return Text(board.Tasks());
        }();
        board.State.Closed = {FA, LM};
        Check(Text(board.Tasks()) == open, "with no other goal it is as if none were closed");
        board.State.NowMs += 29 * SECOND;
        Check(losses.Listen(board.State) == std::vector<PlaceId>{LM}, "for one wave");
        board.State.NowMs += SECOND;
        Check(losses.Listen(board.State).empty(), "then it is open again");
    }
    {
        Board board;
        begin(board);
        board.Foes = {{AT[LM], 2}};
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 10);
        Check(losses.Listen(board.State).empty(), "five left against two win it");
    }
    {
        Board board;
        begin(board);
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 8);
        losses.Listen(board.State);
        board.State.NowMs += 31 * SECOND;
        fall(board, 8, 10);
        Check(losses.Listen(board.State).empty(), "who fell a wave ago does not count");
    }
    {
        Board board;
        begin(board);
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 10);
        Check(!losses.Listen(board.State).empty(), "lost");
        board.State.NowMs += 5 * SECOND;
        board.Own({LM});
        Check(losses.Listen(board.State).empty(), "a place that is ours is not closed");
    }
    {
        Board board;
        begin(board);
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 10);
        board.Assault(LM, Side::Us, 60);
        Check(losses.Listen(board.State).empty(), "their flag is ours for now: it has not failed");
        board.Assault(LM, Side::Nobody, 0);
        Check(losses.Listen(board.State).empty(), "and those who fell for it do not count later");
    }
    {
        Board board;
        begin(board);
        for (size_t i = 4; i < 15; ++i)
            board.State.Members[i].At = AT[ST];
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 10);
        Check(losses.Listen(board.State).empty(), "who falls far from it does not count");
    }
    {
        Board board;
        begin(board);
        board.Foes.clear();
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 10);
        Check(losses.Listen(board.State).empty(), "nor where no defender is known");
    }
    {
        // Four fall, stand up and fall again: seven are left, and only with both times it is half of them
        Board board;
        begin(board);
        board.Foes = {{AT[LM], 8}};
        LostAttacks losses;
        losses.Listen(board.State);
        fall(board, 4, 8);
        Check(losses.Listen(board.State).empty(), "four of eleven are not half");
        board.State.NowMs += 10 * SECOND;
        for (size_t i = 4; i < 8; ++i)
            board.State.Members[i].Alive = true;
        losses.Listen(board.State);
        board.State.NowMs += 10 * SECOND;
        fall(board, 4, 8);
        Check(losses.Listen(board.State) == std::vector<PlaceId>{LM}, "who falls twice counts twice");
    }
}

void TestSequence()
{
    Board board;
    board.Put(15, BASE);
    constexpr uint16_t abilities[] = {ABILITY_HEALER, ABILITY_STEALTH | ABILITY_CONTROLS, ABILITY_RANGED,
                                      ABILITY_STURDY, ABILITY_BURST | ABILITY_RANGED};
    for (size_t m = 0; m < board.State.Members.size(); ++m)
        board.State.Members[m].Abilities = abilities[m % std::size(abilities)];

    std::vector<Task> tasks;
    int unexplained = 0;
    int without = 0;
    auto const own = [&](PlaceId id, Side owner)
    {
        board.State.Places[id].Owner = owner;
        board.State.Places[id].Assault = Side::Nobody;
    };
    auto const assault = [&](PlaceId id, Side by)
    {
        board.State.Places[id].Assault = by;
        board.State.Places[id].TurnsAtMs = board.State.NowMs + 60 * SECOND;
    };
    auto const die = [&](size_t m)
    {
        Member& member = board.State.Members[m];
        member.Alive = false;
        member.At = AT[ST];
        member.StandsUpAtMs = board.State.NowMs + 20 * SECOND;
        member.Holds.reset();
    };
    auto const rise = [&]()
    {
        for (Member& member : board.State.Members)
            member.Alive = true;
    };
    std::vector<std::function<void()>> const events = {
        [&] {},
        [&] { assault(ST, Side::Us); },
        [&] { assault(BS, Side::Us); },
        [&] { board.Foe(2, AT[BS]); },
        [&] { board.Foes.clear(); },
        [&] { own(ST, Side::Us); },
        [&] { own(BS, Side::Us); },
        [&] { board.Foe(3, AT[LM]); },
        [&] { die(2); },
        [&] { die(5); },
        [&] { assault(LM, Side::Us); },
        [&] { rise(); },
        [&] { board.Foes.clear(); },
        [&] { board.Foe(4, AT[BS]); },
        [&] { die(7); },
        [&] { assault(BS, Side::Them); },
        [&] { own(LM, Side::Us); },
        [&] { rise(); },
        [&] { board.Foes.clear(); },
        [&] { own(BS, Side::Us); },
        [&] { assault(GM, Side::Us); },
        [&] { board.Foe(5, AT[ST]); },
        [&] { die(0); },
        [&] { die(1); },
        [&] { assault(ST, Side::Them); },
        [&] { board.Foes.clear(); },
        [&] { rise(); },
        [&] { own(ST, Side::Us); },
        [&] { own(GM, Side::Us); },
        [&] { board.Goal = {AimKind::KeepLead, 3}; },
        [&] { board.Foe(8, AT[GM]); },
        [&] { die(9); },
        [&] { own(GM, Side::Them); },
        [&] { board.Foes.clear(); },
        [&] { rise(); },
        [&] { board.Foe(3, AT[BS]); },
        [&] { board.Foes.clear(); },
        [&] { board.Goal = {AimKind::Even, 4}; },
        [&] { assault(FA, Side::Us); },
        [&] { own(FA, Side::Us); },
    };
    for (size_t event = 0; event < events.size(); ++event)
    {
        events[event]();
        Pass(board, tasks);
        for (Member const& member : board.State.Members)
            without += !member.Holds;
        // Three more passes in which nothing happens
        for (int quiet = 0; quiet < 3; ++quiet)
        {
            std::vector<int> given = AssignTasks(board.State, tasks);
            Walk(board, tasks, given, 5.0f);
            std::vector<Member> const before = board.State.Members;
            Pass(board, tasks);
            for (size_t m = 0; m < before.size(); ++m)
                if (before[m].Holds != board.State.Members[m].Holds)
                {
                    ++unexplained;
                    std::printf("  event %zu quiet %d member %zu: %s\n", event, quiet, m, Text(tasks).c_str());
                }
        }
    }
    Check(events.size() == 40, "forty events");
    Check(unexplained == 0, "no goal changes without an event: " + std::to_string(unexplained));
    Check(without == 0, "nobody is without a task: " + std::to_string(without));
}

// Nothing happens but the way to the goals: a relief that was sent is not called back and sent again
void TestStill()
{
    Board board(false);
    board.Goal = {AimKind::MustScore, 0};
    board.Put(1, OUR_FLAG).Put(1, {1486.0f, 1487.0f}).Put(4, {1396.0f, 1477.0f}).Put(4, {1236.0f, 1480.0f});
    board.Foe(4, OUR_FLAG);
    std::vector<Task> tasks;
    Pass(board, tasks);
    int changes = 0;
    for (int pass = 0; pass < 24; ++pass)
    {
        Walk(board, tasks, AssignTasks(board.State, tasks), 5.0f);
        std::vector<Member> const before = board.State.Members;
        Pass(board, tasks);
        for (size_t m = 0; m < before.size(); ++m)
            changes += before[m].Holds != board.State.Members[m].Holds;
    }
    Check(changes == 0, "a relief goes through: " + std::to_string(changes) + " changes");
}

void TestPeople()
{
    std::vector<Task> tasks;
    Board board;
    board.Own({ST, BS}).Put(2, AT[ST]).Put(12, AT[BS]).Put(1, AT[BS]);
    Member& human = board.State.Members.back();
    human.Human = true;
    Pass(board, tasks);
    Check(CountAt(board, BS, true) == 1 && CountAt(board, BS, false) == 1, "a person at a place is one of its two");
    human.At = MIDDLE;
    Pass(board, tasks);
    Check(CountAt(board, BS, true) == 2 && !human.Holds, "when they leave a bot steps in, and nobody orders them");
    human.Heading = LM;
    Pass(board, tasks);
    Check(human.Holds && human.Holds->Place == LM, "riding to a goal counts for it");
    human.Heading = NO_PLACE;
    human.At = AT[BS];

    board.State.Members[5].Led = true;
    Pass(board, tasks);
    int hands = 0;
    for (Task const& task : tasks)
        hands += task.Wanted;
    Check(!board.State.Members[5].Holds && hands == 14, "a bot its player leads is left out");

    // The one who carries keeps carrying, whoever it is
    Board flags(false);
    flags.Put(10, MIDDLE);
    flags.State.Flags[1] = {Side::Them, FlagState::Carried, MIDDLE, Side::Us, 10};
    flags.State.Members.back().Human = true;
    Pass(flags, tasks);
    Check(flags.State.Members.back().Holds && flags.State.Members.back().Holds->Kind == TaskKind::Carry,
          "a person who carries has that task");
    int escorts = 0;
    for (Member const& member : flags.State.Members)
        escorts += member.Holds && member.Holds->Kind == TaskKind::Escort;
    Check(escorts == 2, "and two bots stay with them");
}

void TestAbilities()
{
    std::vector<Task> tasks;
    Board board(false);
    board.Put(10, OUR_FLAG);
    std::vector<Member>& members = board.State.Members;
    members[0].Abilities = ABILITY_HEALER | ABILITY_QUICK;
    members[4].Abilities = ABILITY_STURDY;
    members[6].Abilities = ABILITY_STEALTH;
    members[7].Abilities = ABILITY_RANGED;
    members[8].Abilities = ABILITY_CONTROLS;
    Pass(board, tasks);
    auto const holds = [&](size_t m) { return members[m].Holds->Kind; };
    Check(holds(6) == TaskKind::Guard && holds(7) == TaskKind::Guard, "stealth and range guard");
    Check(holds(4) == TaskKind::Take && holds(0) == TaskKind::Take && holds(8) == TaskKind::Take,
          "sturdy, healer and control go for the flag");

    Board plain(false);
    plain.Put(10, OUR_FLAG);
    std::vector<int> const given = Pass(plain, tasks);
    std::vector<int> filled(tasks.size(), 0);
    for (int const task : given)
        ++filled[task];
    bool all = true;
    for (size_t t = 0; t < tasks.size(); ++t)
        all &= filled[t] == tasks[t].Wanted;
    Check(all, "without any wanted ability every task is filled all the same");
}

void TestCost()
{
    Board board;
    board.State.Places.clear();
    for (PlaceId id = 0; id < 25; ++id)
    {
        Place place;
        place.Id = id;
        place.At = {300.0f * (id % 5), 300.0f * (id / 5)};
        place.Owner = id % 3 ? Side::Them : Side::Us;
        board.State.Places.push_back(place);
    }
    for (int i = 0; i < 40; ++i)
        board.Put(1, {37.0f * (i % 11), 91.0f * (i % 7)});
    std::vector<Task> tasks;
    constexpr int rounds = 200;
    double best = std::numeric_limits<double>::max();
    for (int i = 0; i < rounds; ++i)
    {
        auto const start = std::chrono::steady_clock::now();
        Pass(board, tasks);
        best =
            std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::printf("a pass with 40 members and 25 places: %.3f ms\n", best);
    Check(best < 0.5, "a pass takes less than half a millisecond");
}

// ---------------------------------------------------------------- groups

void TestTogether()
{
    auto const lineUp = [](float gap)
    {
        std::vector<float> arrivals;
        for (int i = 0; i < 5; ++i)
            arrivals.push_back(20.0f + gap * i);
        return arrivals;
    };
    Check(!WaitsForGroup(20.0f, lineUp(1.0f), 0.0f, {}), "close behind each other: go");
    Check(WaitsForGroup(20.0f, lineUp(3.0f), 0.0f, {}), "twelve seconds from first to last: the front waits");
    Check(!WaitsForGroup(32.0f, lineUp(3.0f), 0.0f, {}), "the last does not");
    Check(WaitsForGroup(20.0f, lineUp(5.0f), 0.0f, {}) && WaitsForGroup(20.0f, lineUp(8.0f), 0.0f, {}) &&
              WaitsForGroup(28.0f, lineUp(8.0f), 0.0f, {}),
          "gaps of five and eight seconds: wait");
    Check(!WaitsForGroup(20.0f, {20.0f, 60.0f}, 0.0f, {}), "who comes with the next wave is not waited for");
    Check(!WaitsForGroup(20.0f, lineUp(5.0f), WAVE_SECONDS, {}), "never longer than a wave");
    Check(!WaitsForGroup(20.0f, lineUp(5.0f), 0.0f, 35.0f), "never when the place turns before");
    Check(WaitsForGroup(20.0f, lineUp(5.0f), 0.0f, 50.0f), "with time left it waits");
}

void TestVerdict()
{
    auto const ask = [](Force const& ours, Force const& theirs, Purpose purpose)
    {
        Verdict verdict;
        return Decide(verdict, ours, theirs, purpose, 0);
    };
    Check(ask({5.0f}, {3.0f}, Purpose::Fight) == Answer::GoIn, "five together against three go in");
    Check(ask({1.0f}, {3.0f}, Purpose::Fight) == Answer::Leave, "the first of a long line does not");
    Check(ask({2.0f}, {3.0f}, Purpose::Delay) == Answer::HoldUp, "two guards against three hold up, help on its way");
    Check(ask({2.0f}, {3.0f}, Purpose::Fight) == Answer::Leave, "with nothing to gain they leave");
    Check(ask({2.5f}, {2.5f}, Purpose::Fight) == Answer::GoIn, "even: go in");
    Check(ask({4.0f, 1.0f}, {4.0f}, Purpose::Room) == Answer::Gather, "the room: even with a healer waits");
    Check(ask({5.0f}, {4.0f}, Purpose::Room) == Answer::GoIn, "one more than its defenders goes in");
    Check(ask({3.0f}, {3.0f}, Purpose::Room) == Answer::Gather, "even numbers gather first");
    Check(ask({4.0f, 1.0f}, {4.4f}, Purpose::Fight) == Answer::GoIn, "a healer counts for more than one");
    Check(ask({1.0f}, {}, Purpose::Room) == Answer::GoIn, "nobody there: in");

    // Enemies who come in and out of sight every second
    Verdict verdict;
    uint32_t lastChange = 0;
    bool steady = true;
    Answer before = Decide(verdict, {3.0f}, {3.0f}, Purpose::Fight, 0);
    for (uint32_t second = 1; second < 120; ++second)
    {
        Force const seen = {second % 2 ? 5.0f : 2.0f};
        Answer const now = Decide(verdict, {3.0f}, seen, Purpose::Fight, second * SECOND);
        if (now == before)
            continue;
        steady &= second - lastChange >= 5;
        lastChange = second;
        before = now;
    }
    Check(steady, "the answer changes at most once in five seconds");

    Verdict edge;
    Decide(edge, {3.0f}, {3.0f}, Purpose::Fight, 0);
    Check(Decide(edge, {2.5f}, {3.0f}, Purpose::Fight, 6000) == Answer::GoIn, "a little behind is no reason to turn");
    Check(Decide(edge, {2.0f}, {3.0f}, Purpose::Fight, 12000) == Answer::Leave, "clearly behind is");
    Check(Decide(edge, {2.5f}, {3.0f}, Purpose::Fight, 18000) == Answer::Leave, "and it takes even numbers to return");
}

// ---------------------------------------------------------------- aim

void TestAim()
{
    constexpr std::array<float, 6> arathi = {0.0f, 10 / 12.0f, 10 / 9.0f, 10 / 6.0f, 10 / 3.0f, 30.0f};
    constexpr float goal = 1600.0f;
    struct Row
    {
        float Ours;
        float Theirs;
        int Needed;
    };
    for (Row const& row : {Row{0, 400, 3}, Row{400, 800, 4}, Row{800, 1200, 4}, Row{1000, 1300, 4}, Row{1200, 1400, 4},
                           Row{1500, 1500, 3}})
        Check(PlacesNeeded(row.Ours, row.Theirs, goal, arathi) == row.Needed,
              "Arathi at " + std::to_string(row.Ours) + " to " + std::to_string(row.Theirs));
    Check(PlacesNeeded(0, 1599, goal, arathi) == 5, "hopeless: all of them");
    Check(AimForPlaces(1500, 1000, goal, arathi, 2).Kind == AimKind::KeepLead, "far ahead two places are enough");
    Check(AimForPlaces(400, 800, goal, arathi, 3).Kind == AimKind::Even, "behind three are not");

    constexpr std::array<float, 5> towers = {0.0f, 0.5f, 1.0f, 2.5f, 5.0f};
    constexpr std::array<float, 5> flags = {0.0f, 75.0f, 85.0f, 100.0f, 500.0f};
    auto const tenths = [&](size_t held) { return std::lround(10.0f * FlagsPerPlace(held, towers, flags)); };
    Check(tenths(1) == 4 && tenths(2) == 11 && tenths(3) == 15, "Eye: one tower more is worth 0.4, 1.1, 1.5 flags");

    constexpr uint32_t late = 6 * 60 * SECOND;
    auto const kind = [&](uint8_t ours, uint8_t theirs, Side last)
    { return AimForCaptures(ours, theirs, last, late, late).Kind; };
    Check(kind(2, 1, Side::Them) == AimKind::KeepLead, "late with a lead: keep it");
    Check(kind(1, 1, Side::Us) == AimKind::KeepLead, "a tie we would win: keep it");
    Check(kind(1, 1, Side::Them) == AimKind::MustScore, "a tie we would lose: score");
    Check(kind(0, 0, Side::Nobody) == AimKind::MustScore, "no capture at all: score");
    Check(kind(0, 2, Side::Them) == AimKind::MustScore, "behind: score");
    Check(AimForCaptures(0, 2, Side::Them, late + 1, late).Kind == AimKind::Even, "before that the map is played");

    Check(AimForLosses(300, 300, 10, 20).Kind == AimKind::KeepLead, "they bleed faster: hold");
    Check(AimForLosses(200, 400, 10, 10).Kind == AimKind::Trade, "we run out first: trade");
    Check(AimForLosses(300, 300, 10, 10).Kind == AimKind::Even, "even");
}
void TestCompany()
{
    Point const goal = {1000, 0};
    std::vector<Company::Goer> goers;
    for (MemberId id = 1; id <= 6; ++id)
        goers.push_back({id, {static_cast<float>(id), 0}, goal});
    Company company;
    Check(company.Waiting(goers, 6, 1000).empty(), "company: a full group sets out at once");
    for (Company::Goer& goer : goers)
        goer.At.X = 500;
    goers.push_back({7, {0, 0}, goal});
    goers.push_back({8, {300, 0}, goal});
    auto waiting = company.Waiting(goers, 6, 2000);
    Check(waiting.size() == 2 && waiting.contains(7) && waiting.contains(8), "company: two who stand up later wait");
    goers.back().At.X = 10;
    Check(company.Waiting(goers, 6, 3000).empty(), "company: and go once all who are behind stand together");
    goers.push_back({9, {0, 0}, goal});
    goers.push_back({10, {200, 0}, goal});
    Check(company.Waiting(goers, 6, 4000).size() == 2, "company: the next ones wait in their turn");
    waiting = company.Waiting(goers, 6, 4000 + COMPANY_PATIENCE);
    Check(waiting.empty(), "company: not for ever");
    goers = {{1, {900, 0}, goal}, {2, {0, 0}, goal}, {3, {300, 0}, goal}};
    waiting = company.Waiting(goers, 6, 90000);
    Check(!waiting.contains(1), "company: who is there stays");
    company.Waiting({}, 6, 91000);
    Check(company.Waiting({{2, {0, 0}, goal}, {3, {300, 0}, goal}}, 6, 92000).size() == 2,
          "company: who fell waits again");
}

void TestMuster()
{
    Point const at = {300.0f, 0.0f};
    Point const goal = {900.0f, 0.0f};
    std::vector<Muster::Goer> goers;
    for (MemberId id = 1; id <= 5; ++id)
        goers.push_back({id, {100.0f, 0.0f}, true, goal});
    Muster muster;
    auto const waiting = [&](uint32_t nowMs) { return muster.Waiting(goers, at, 4, 20 * SECOND, nowMs).size(); };
    Check(waiting(NOW) == 5, "all are on their way to the point");
    for (size_t i = 0; i < 3; ++i)
        goers[i].At = at;
    Check(waiting(NOW + SECOND) == 5, "three of four are there: they wait");
    Check(waiting(NOW + 22 * SECOND) == 2, "after twenty seconds the three set out, two still come");
    goers[0].Alive = false;
    goers[1].At = goers[2].At = {500.0f, 0.0f};
    Check(waiting(NOW + 25 * SECOND) == 4, "one of the three fell: the other two turn back");
    goers[1].At = goers[2].At = {800.0f, 0.0f};
    Check(waiting(NOW + 26 * SECOND) == 2, "unless they are nearly there");
    goers[0] = {1, at, true, goal};
    goers[3].At = goers[4].At = at;
    Check(waiting(NOW + 40 * SECOND) == 3, "who fell waits for the next ones");
    goers.push_back({6, at, true, goal});
    Check(waiting(NOW + 41 * SECOND) == 0, "four are there: they go at once");
    goers.assign(3, {7, {400.0f, 0.0f}, true, goal});
    goers[1].Id = 8;
    goers[2].Id = 9;
    Check(waiting(NOW + 42 * SECOND) == 0, "three who are past the point go on");
    goers.assign(2, {8, at, true, goal});
    goers[1].Id = 9;
    Check(waiting(NOW + 43 * SECOND) == 0, "two are all there are: they go");

    // One muster for two goals: who hunts a carrier close by goes on
    Muster mixed;
    goers = {{1, {260.0f, 0.0f}, true, {200.0f, 0.0f}}, {2, at, true, goal}, {3, {100.0f, 0.0f}, true, goal}};
    std::vector<MemberId> const stay = mixed.Waiting(goers, at, 5, 20 * SECOND, NOW);
    Check(stay == std::vector<MemberId>({2, 3}), "each is near to its own goal");

    // Two came, five are held up elsewhere
    Muster held;
    goers.clear();
    for (MemberId id = 1; id <= 7; ++id)
        goers.push_back({id, id <= 2 ? at : Point{100.0f, 0.0f}, true, goal});
    auto const left = [&](uint32_t nowMs) { return held.Waiting(goers, at, 5, 20 * SECOND, nowMs).size(); };
    left(NOW);
    Check(left(NOW + 40 * SECOND) == 7, "two wait for the others");
    Check(left(NOW + 60 * SECOND) == 5, "but not for ever");
    goers[0].At = goers[1].At = {400.0f, 0.0f};
    Check(left(NOW + 65 * SECOND) == 5, "and do not turn back then");
}

}  // namespace

// ---------------------------------------------------------------- calls

std::string Said(std::vector<Call> const& calls)
{
    constexpr std::array<char const*, static_cast<size_t>(CallKind::Count)> names = {"coming", "help", "clear",
                                                                                     "carrier", "leaving"};
    std::string said;
    for (Call const& call : calls)
        said += (said.empty() ? "" : ", ") + std::string(names[static_cast<size_t>(call.Kind)]) + " " +
                std::to_string(call.Number) + " by " + std::to_string(call.By);

    return said;
}

void TestCalls()
{
    TaskKey guard;
    guard.Kind = TaskKind::Guard;
    guard.Place = FA;
    {
        Board board;
        board.Own({FA, ST}).Put(2, AT[FA]).Put(3, BASE);
        CallBook book;
        std::vector<std::optional<TaskKey>> next(5);
        next[0] = next[1] = board.State.Members[0].Holds = board.State.Members[1].Holds = guard;
        auto const listen = [&](uint32_t seconds)
        {
            board.State.NowMs = NOW + seconds * SECOND;
            return Said(book.Listen(board.State, next));
        };
        Check(listen(0).empty(), "nothing to tell");
        board.Foe(1, AT[FA]);
        board.Foe(3, AT[ST]);
        Check(listen(1) == "coming 1 by 1", "the nearest tells of one, nobody of the place where nobody is");
        Check(listen(5).empty() && listen(20).empty(), "once for one event");
        board.Foe(3, AT[FA]);
        Check(listen(21) == "help 4 by 1", "they are too many");
        board.Foes.clear();
        for (Place& place : board.State.Places)
            place.Assault = place.Id == FA ? Side::Them : place.Assault;
        Check(listen(38).empty(), "a place that turns is not clear");
        for (Place& place : board.State.Places)
            place.Assault = place.Id == FA ? Side::Nobody : place.Assault;
        Check(listen(40) == "clear 0 by 1", "and gone, once it is safe");
        next[0] = next[1] = TaskKey();
        Check(listen(60) == "leaving 0 by 2", "the last guard tells that it leaves");
    }
    {
        Board board;
        board.Own({FA}).Put(1, AT[FA]).Foe(2, AT[FA]);
        board.State.Members[0].Human = true;
        CallBook book;
        Check(book.Listen(board.State, {std::nullopt}).empty(), "nobody speaks for a person");
    }
    {
        Board board(false);
        board.Put(1, MIDDLE);
        board.State.Flags[0] = {Side::Us, FlagState::Carried, MIDDLE, Side::Them};
        CallBook book;
        Check(book.Listen(board.State, {std::nullopt}).empty(), "a carrier nobody saw is not called");
        board.Foe(1, MIDDLE);
        Check(Said(book.Listen(board.State, {std::nullopt})) == "carrier 1 by 1", "one that is seen is");
        board.State.NowMs += 20 * SECOND;
        Check(book.Listen(board.State, {std::nullopt}).empty(), "not twice in half a minute");
    }
    {
        // Two met five 90 yd before our flag: nobody is at the stand
        TaskKey const ours = {TaskKind::Guard, NO_PLACE, Side::Us, true};
        Point const before = {BASE.X + 90.0f, BASE.Y};
        Board board(false);
        board.Put(2, before).Foe(5, before);
        board.State.Flags[0] = {Side::Us, FlagState::Home, BASE};
        CallBook book;
        Check(Said(book.Listen(board.State, {std::nullopt, std::nullopt})) == "help 5 by 1",
              "who meets them before our flag calls, whatever its task");
        board.Put(1, BASE);
        board.State.Members[0].Alive = board.State.Members[1].Alive = false;
        std::vector<std::optional<TaskKey>> const next = {ours, ours, ours};
        board.State.NowMs += 20 * SECOND;
        Check(book.Listen(board.State, next).empty(), "not clear while they stand where the dead met them");
        board.Foes.clear();
        board.State.NowMs += 20 * SECOND;
        Check(Said(book.Listen(board.State, next)) == "clear 0 by 3", "clear once they are gone");
        board.State.Members[0].Alive = board.State.Members[1].Alive = true;
        CallBook far;
        for (Member& member : board.State.Members)
            member.At.X = BASE.X + 120.0f;
        board.Foes.clear();
        board.Foe(5, board.State.Members[0].At);
        Check(far.Listen(board.State, next).empty(), "but not from the middle of the field");
    }
}

// ---------------------------------------------------------------- a person's track

void TestPersonWatch()
{
    Board board;
    PersonWatch person;
    auto const walk = [&](Point const& from, Point const& step, int seconds, uint32_t startMs, bool fights = false)
    {
        for (int i = 0; i <= seconds; ++i)
            person.See({from.X + step.X * static_cast<float>(i), from.Y + step.Y * static_cast<float>(i)}, true, fights,
                       startMs + static_cast<uint32_t>(i) * SECOND);
    };
    Point const start = {AT[ST].X + 100, AT[ST].Y};
    walk(start, {0, 0}, 6, NOW);
    Check(person.Heading(board.State.Places) == NO_PLACE && !person.WorksAt(AT[ST]),
          "who stands idle does nothing yet");
    walk(start, {-7, 0}, 3, NOW + 60 * SECOND);
    Check(person.Heading(board.State.Places) == NO_PLACE, "three seconds say nothing");
    walk(start, {-7, 0}, 5, NOW + 120 * SECOND);
    Check(person.Heading(board.State.Places) == ST, "five seconds towards the stables do");
    walk(AT[ST], {1, 0}, 2, NOW + 180 * SECOND);
    Check(!person.WorksAt(AT[ST]), "passing by is no guard");
    walk(AT[ST], {1, 0}, 5, NOW + 240 * SECOND);
    Check(person.WorksAt(AT[ST]), "staying is");
    walk({AT[ST].X - 17, AT[ST].Y}, {7, 0}, 5, NOW + 270 * SECOND);
    Check(!person.WorksAt(AT[ST]), "nor is running through on foot");
    walk(AT[BS], {0, 0}, 0, NOW + 300 * SECOND, true);
    Check(person.WorksAt(AT[BS]), "so is fighting there");
    walk({AT[BS].X - 35, AT[BS].Y}, {7, 0}, 5, NOW + 320 * SECOND, true);
    Check(!person.WorksAt(AT[BS]), "nor is running through in one");
    walk({AT[BS].X - 70, AT[BS].Y}, {14, 0}, 5, NOW + 330 * SECOND, true);
    Check(!person.WorksAt(AT[BS]), "riding past in a fight is not");
    person.See(AT[BS], false, false, NOW + 336 * SECOND);
    Check(!person.WorksAt(AT[BS]), "the dead do nothing");
}

// ---------------------------------------------------------------- orders of a person

void TestOrders()
{
    Board board;
    board.Own({FA, ST}).Put(8, AT[FA]).Put(4, AT[LM]).Put(2, BASE);
    Member& person = board.State.Members[12];
    Member& leader = board.State.Members[13];
    person.Human = leader.Human = true;
    OrderBook book;
    // How many work at a place after an order: the plan's own tasks and the orders above them
    auto const at = [&](PlaceId place, MemberId by = NO_MEMBER)
    {
        std::vector<Task> tasks = ListTasks(board.State, board.Rules, board.Goal);
        book.Write(board.State, tasks);
        std::vector<int> const given = AssignTasks(board.State, tasks);
        int count = 0;
        for (size_t i = 0; i < given.size(); ++i)
        {
            if (given[i] != NO_TASK && tasks[given[i]].Key.Place == place && tasks[given[i]].Key.OrderedBy == by)
                ++count;
        }

        return count;
    };
    auto const order = [&](Member const& from, OrderKind kind, PlaceId place, int number, bool leads = false)
    {
        Point const spot = place == NO_PLACE ? from.At : AT[place];
        return book.Give({from.Id, kind, leads, place, spot, number}, board.State.NowMs);
    };
    Check(!order(person, OrderKind::Free, NO_PLACE, 0), "nothing to take back");
    order(person, OrderKind::Guard, ST, 5);
    Check(at(ST) == 5, "five to the stables");
    order(person, OrderKind::Guard, ST, 3);
    Check(at(ST) == 3, "the newer order replaces the older one");
    book.Give({person.Id, OrderKind::Guard, false, NO_PLACE, AT[ST], 4}, board.State.NowMs);
    Check(at(ST) == 4, "an order for a spot means the place that is there");
    order(person, OrderKind::Guard, ST, 12);
    Check(at(ST) == 6, "half of the bots at most");
    order(leader, OrderKind::WithMe, NO_PLACE, 9, true);
    Check(at(NO_PLACE, leader.Id) == 5, "the leader first, and five at most come along");
    Check(order(leader, OrderKind::Free, NO_PLACE, 0) && at(NO_PLACE, leader.Id) == 0, "and are let go");
    board.State.NowMs += 181 * SECOND;
    Check(at(ST) < 6, "an order ends after three minutes");
    person.At = AT[FA];
    order(person, OrderKind::Guard, FA, 1);
    Check(at(FA, person.Id) == 1, "one bot beside the person, also where the plan wants more");
    order(person, OrderKind::Free, NO_PLACE, 0);
    order(person, OrderKind::Take, GM, 4);
    Check(at(GM) >= 4, "four take the mine");
    board.Own({GM});
    int const guards = at(GM);
    order(person, OrderKind::Free, NO_PLACE, 0);
    Check(guards == at(GM), "taken, it is over");
    order(person, OrderKind::Help, FA, 4);
    board.State.NowMs += 31 * SECOND;
    std::vector<Task> tasks;
    book.Write(board.State, tasks);
    Check(tasks.empty(), "no help where nobody attacks");
    order(person, OrderKind::Guard, ST, 2);
    board.State.Members.erase(board.State.Members.begin() + 12);
    book.Write(board.State, tasks);
    Check(tasks.empty(), "who left asks for nothing");
}

// Who asks is no hand of their order, nor is another person near; a player's own bots go where that player says
void TestOrderHands()
{
    // The bots that the ordered task got, and of these the own ones of member 13
    struct Hands
    {
        int All = 0;
        int Own = 0;
    };
    auto const given = [](Board& board, OrderBook& book)
    {
        std::vector<Task> tasks = ListTasks(board.State, board.Rules, board.Goal);
        book.Write(board.State, tasks);
        std::vector<int> const result = AssignTasks(board.State, tasks);
        Hands hands;
        for (size_t i = 0; i < result.size(); ++i)
        {
            if (result[i] == NO_TASK || tasks[result[i]].Asker == NO_MEMBER || board.State.Members[i].Human)
                continue;

            ++hands.All;
            hands.Own += board.State.Members[i].Led;
        }
        return hands;
    };
    auto const fill = [](Board& board)
    {
        board.Own({FA, ST}).Put(8, AT[FA]).Put(4, AT[LM]).Put(2, BASE);
        for (size_t i = 10; i < 14; ++i)
            board.State.Members[i].Human = true;
    };
    {
        Board board;
        fill(board);
        OrderBook book;
        Member& person = board.State.Members[12];
        person.Heading = GM;
        book.Give({person.Id, OrderKind::Take, false, GM, AT[GM], 1}, board.State.NowMs);
        Check(given(board, book).All == 1, "one to the mine while the person rides there themselves");
        book.Give({person.Id, OrderKind::Take, false, GM, AT[GM], 2}, board.State.NowMs);
        Check(given(board, book).All == 2, "two, when two are asked for");
        person.Heading = NO_PLACE;
        for (size_t i = 10; i < 14; ++i)
            board.State.Members[i].At = AT[LM];
        book.Give({person.Id, OrderKind::WithMe, false, NO_PLACE, person.At, 3}, board.State.NowMs);
        Check(given(board, book).All == 3, "three come along, whoever else stands by");
    }
    {
        Board board;
        fill(board);
        OrderBook book;
        MemberId const person = board.State.Members[12].Id;
        for (size_t i = 0; i < 8; ++i)
        {
            board.State.Members[i].Led = true;
            board.State.Members[i].Leader = person;
        }
        for (size_t i = 8; i < 10; ++i)
            board.State.Members[i].Human = true;
        Check(given(board, book).All == 0, "without an order they take no task");
        book.Give({person, OrderKind::Guard, false, ST, AT[ST], 2}, board.State.NowMs);
        Hands const hands = given(board, book);
        Check(hands.All == 2 && hands.Own == 2, "two of the player's own bots go where the player says");
        book.Give({board.State.Members[13].Id, OrderKind::Guard, false, FA, AT[FA], 2}, board.State.NowMs);
        Check(given(board, book).Own == 2, "and not where another person says");
        Check(WithItsPlayer(board.State.Members[12]).Key.OrderedBy == person, "the rest stay with the player");
    }
    {
        // A person with three own bots at a quiet place: nobody else has to stand there
        Board board;
        fill(board);
        Member& person = board.State.Members[12];
        person.At = AT[ST];
        for (size_t i = 0; i < 3; ++i)
        {
            board.State.Members[i].Led = true;
            board.State.Members[i].Leader = person.Id;
            board.State.Members[i].At = AT[ST];
        }
        std::vector<Task> const tasks = ListTasks(board.State, board.Rules, board.Goal);
        std::vector<int> const result = AssignTasks(board.State, tasks);
        int sent = 0;
        for (size_t i = 0; i < result.size(); ++i)
            sent += result[i] != NO_TASK && !board.State.Members[i].Human && tasks[result[i]].Key.Place == ST;
        Check(!sent, "their own bots count where they stand");

        auto const wanted = [&]
        {
            std::vector<int> const passing = AssignTasks(board.State, tasks);
            return std::ranges::count_if(passing,
                                         [&](int task) { return task != NO_TASK && tasks[task].Key.Place == ST; });
        };
        person.Passing = true;
        for (Task const& task : tasks)
            if (task.Key.Place == ST)
                Check(wanted() == task.Wanted, "riding past with own bots sends no guard away");
        person.Passing = false;

        std::vector<Task> asked = tasks;
        asked.push_back(WithItsPlayer(person));
        for (Member& member : board.State.Members)
            if (member.Led)
                member.Holds = asked.back().Key;
        std::vector<int> const company = AssignTasks(board.State, asked);
        for (size_t i = 0; i < company.size(); ++i)
            sent += company[i] != NO_TASK && !board.State.Members[i].Human && asked[company[i]].Key.Place == ST;
        Check(!sent, "nor does another guard come when the player asks for company");
        OrderBook book;
        book.Give({person.Id, OrderKind::WithMe, false, NO_PLACE, person.At, 3}, board.State.NowMs);
        Hands const hands = given(board, book);
        Check(hands.All == 3 && !hands.Own, "those asked to come along come besides the own bots");
    }
    {
        Board board;
        fill(board);
        OrderBook book;
        MemberId const person = board.State.Members[12].Id;
        book.Give({person, OrderKind::Take, false, ST, AT[ST], 3}, board.State.NowMs);
        Check(given(board, book).All == 3, "to take what is ours is to guard it");
        for (Place& place : board.State.Places)
            if (place.Id == ST)
                place.Owner = Side::Them;
        Check(given(board, book).All == 0, "and the place lost ends the guard");
        book.Give({person, OrderKind::Guard, false, ST, AT[ST], 3}, board.State.NowMs);
        Check(given(board, book).All == 3, "a guard asked for a place of theirs stands");
    }
}

int main()
{
    TestBoard();
    TestPlaces();
    TestLosses();
    TestFlags();
    TestIdlePersons();
    TestLostAttacks();
    TestSequence();
    TestStill();
    TestPeople();
    TestAbilities();
    TestCost();
    TestTogether();
    TestVerdict();
    TestAim();
    TestCompany();
    TestMuster();
    TestCalls();
    TestPersonWatch();
    TestOrders();
    TestOrderHands();
    std::printf("bg-side selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
