/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Whole matches in a model, played by the real rules of src/Bot/Battleground/ against today's picker and against
// themselves: Arathi with its roads, waves, eight seconds of capture and a minute until a place turns, and a small
// Warsong with three lanes. Every player is equal and nobody uses control, cover or healing, so a result shows what
// the choice of goals does, and never a chance to win.
// Build: clang++ -std=c++20 -O2 -Wall -Wextra -Werror -I src/Bot/Battleground tests/bg-match-selftest.cpp

#include <array>
#include <cstdio>
#include <random>
#include <string>

#include "SideAim.h"
#include "SideAssign.h"
#include "SideGroups.h"
#include "SideTasks.h"
#include "SightingBoard.h"
#include "WarsongRules.h"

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

constexpr uint32_t SECOND = 1000;
constexpr int WAVE = 30;
constexpr int PASS = 5;
constexpr float KILL = 22.0f;  // seconds one player needs to kill one player
constexpr float HEAL = 0.02f;  // health regained a second out of a fight

// The same numbers on every compiler, unlike the standard's distributions
class Dice
{
public:
    explicit Dice(uint32_t seed) : _engine(seed) {}
    float Share() { return static_cast<float>(_engine() >> 8) / static_cast<float>(1 << 24); }
    int Below(int limit) { return std::min(limit - 1, static_cast<int>(Share() * static_cast<float>(limit))); }
    float Between(float low, float high) { return low + (high - low) * Share(); }

private:
    std::mt19937 _engine;
};

enum class Policy
{
    Today,
    Plan
};

// ---------------------------------------------------------------- Arathi

namespace Arathi
{
constexpr int PLACES = 5;
constexpr int BASE = 5;  // of side 0; side 1 has the next
constexpr int SPOTS = 7;
constexpr int A_SIDE = 15;
constexpr float RIDE = 11.2f;
constexpr int CAPTURE = 8;
constexpr int TURNS = 60;
constexpr float GOAL = 1600.0f;
constexpr int LONGEST = 3600;
constexpr std::array<float, PLACES + 1> INCOME = {0.0f, 10 / 12.0f, 10 / 9.0f, 10 / 6.0f, 10 / 3.0f, 30.0f};
// Stables, Blacksmith, Farm, Lumber Mill, Gold Mine, both bases: the length of the bots' own routes
constexpr float ROADS[SPOTS][SPOTS] = {
    {0, 396, 595, 379, 388, 151, 804}, {396, 0, 258, 384, 429, 547, 467}, {595, 258, 0, 341, 440, 746, 209},
    {379, 384, 341, 0, 813, 501, 536}, {388, 429, 440, 813, 0, 474, 485}, {151, 547, 746, 501, 474, 0, 955},
    {804, 467, 209, 536, 485, 955, 0},
};

struct Player
{
    int Team = 0;
    int From = 0;  // equal to To while it stands at a spot
    int To = 0;
    float Done = 0.0f;  // of the road
    float Health = 1.0f;
    int Role = 0;
    int Goal = NO_TASK;
    int Trips = 0;
    int Turns = 0;
    // The plan's
    std::optional<TaskKey> Holds;
    bool Together = false;
    float Waited = 0.0f;
    int Without = 0;
    Verdict Mind;

    int At() const { return From == To ? From : NO_TASK; }
    float WayTo(int spot) const
    {
        if (From == To)
            return ROADS[From][spot];
        return std::min(Done + ROADS[From][spot], ROADS[From][To] - Done + ROADS[To][spot]);
    }
};

// A spot or a point of a road as a point of the side's map, far from every other
constexpr float APART = 10000.0f;
Point PointOf(Player const& player)
{
    if (player.From == player.To)
        return {APART * static_cast<float>(player.From), 0.0f};
    return {APART * static_cast<float>(SPOTS + player.From * SPOTS + player.To), player.Done};
}

float WayBetween(Point const& from, Point const& to)
{
    int const code = static_cast<int>(std::lround(from.X / APART));
    int const spot = static_cast<int>(std::lround(to.X / APART));
    Player walker;
    walker.From = code < SPOTS ? code : (code - SPOTS) / SPOTS;
    walker.To = code < SPOTS ? code : (code - SPOTS) % SPOTS;
    walker.Done = from.Y;
    return walker.WayTo(spot);
}

struct Totals
{
    int Wins = 0;
    int Trips = 0;
    int Turns = 0;
    int Arrivals = 0;
    int IntoEnemies = 0;
    int Alone = 0;
    int Held = 0;
    int Empty = 0;
    int Deaths = 0;
    int LongestWithout = 0;
    int Seconds = 0;
};

class Match
{
public:
    Match(std::array<Policy, 2> const& policies, uint32_t seed) : _dice(seed), _policies(policies)
    {
        constexpr std::array<int, 3> defenders = {3, 1, 6};
        for (int team = 0; team < 2; ++team)
        {
            _defenders[team] = defenders[_dice.Below(3)];
            for (int i = 0; i < A_SIDE; ++i)
            {
                Player player;
                player.Team = team;
                player.From = player.To = BASE + team;
                player.Role = _dice.Below(10);
                _players.push_back(player);
                _boards[team].Join(static_cast<MemberId>(_players.size()),
                                   TellDelay(static_cast<MemberId>(_players.size())));
            }
        }
        _owner.fill(NO_TASK);
        _assault.fill(NO_TASK);
    }

    int Run()
    {
        while (std::max(_score[0], _score[1]) < GOAL && _now < LONGEST)
            Step();
        return _score[0] > _score[1] ? 0 : 1;
    }

    Totals const& Of(int team) const { return _totals[team]; }
    int Seconds() const { return _now; }

private:
    bool Has(int team, int place) const { return _owner[place] == team && _assault[place] == NO_TASK; }
    bool CanTake(int team, int place) const
    {
        return _assault[place] == NO_TASK ? _owner[place] != team : _assault[place] != team;
    }
    int CountAt(int team, int spot) const
    {
        int count = 0;
        for (Player const& player : _players)
            count += player.Team == team && player.Health > 0.0f && player.At() == spot;
        return count;
    }

    void Send(Player& player, int spot)
    {
        if (player.Goal == spot)
            return;
        if (player.From != player.To)
        {
            ++player.Turns;
            float const road = ROADS[player.From][player.To];
            if (player.Done + ROADS[player.From][spot] < road - player.Done + ROADS[player.To][spot])
            {
                std::swap(player.From, player.To);
                player.Done = road - player.Done;
            }
        }
        player.Goal = spot;
        player.Waited = 0.0f;
    }

    // Today's picker: roles and dice, a new choice about every ten seconds
    void PickToday(Player& player)
    {
        if (player.Goal != NO_TASK && _dice.Share() >= 0.1f)
            return;
        int const team = player.Team;
        std::vector<int> goals;
        std::vector<int> threatened;
        for (int place = 0; place < PLACES; ++place)
        {
            if (CanTake(team, place))
                goals.push_back(place);
            if (Has(team, place) || _assault[place] == 1 - team)
                threatened.push_back(place);
        }
        bool const farthest = _dice.Share() < 0.2f;
        if (goals.empty())
        {
            Send(player, BASE + 1 - team);
            return;
        }
        auto const nearer = [&](int a, int b) { return player.WayTo(a) < player.WayTo(b); };
        if (player.Role < _defenders[team] && _dice.Share() < 0.85f && !threatened.empty())
        {
            Send(player, *std::min_element(threatened.begin(), threatened.end(), nearer));
            return;
        }
        std::sort(goals.begin(), goals.end(), nearer);
        if (farthest)
            std::reverse(goals.begin(), goals.end());
        constexpr int choices = 3;
        Send(player, goals[_dice.Below(std::min<int>(choices, static_cast<int>(goals.size())))]);
    }

    SideState StateOf(int team) const
    {
        SideState state;
        state.NowMs = _now * SECOND;
        state.Home = {APART * static_cast<float>(BASE + team), 0.0f};
        state.Way = WayBetween;
        state.Enemies = _boards[team].Known(state.NowMs);
        auto const side = [&](int owner) {
            return owner == NO_TASK ? Side::Nobody : owner == team ? Side::Us : Side::Them;
        };
        for (int id = 0; id < PLACES; ++id)
        {
            Place place;
            place.Id = static_cast<PlaceId>(id);
            place.At = {APART * static_cast<float>(id), 0.0f};
            place.Owner = side(_owner[id]);
            place.Assault = side(_assault[id]);
            place.TurnsAtMs = _turnsAt[id] * SECOND;
            state.Places.push_back(place);
        }
        for (size_t i = 0; i < _players.size(); ++i)
        {
            Player const& player = _players[i];
            if (player.Team != team)
                continue;
            Member member;
            member.Id = static_cast<MemberId>(i + 1);
            member.Alive = player.Health > 0.0f;
            member.At = member.Alive ? PointOf(player) : Point{APART * static_cast<float>(Graveyard(player)), 0.0f};
            member.StandsUpAtMs = (_now / WAVE + 1) * WAVE * SECOND;
            member.Speed = RIDE;
            member.Holds = player.Holds;
            state.Members.push_back(member);
        }
        return state;
    }

    void PassFor(int team)
    {
        SideState const state = StateOf(team);
        int held = 0;
        for (int place = 0; place < PLACES; ++place)
            held += _owner[place] == team && _assault[place] == NO_TASK;
        Aim const aim = AimForPlaces(_score[team], _score[1 - team], GOAL, INCOME, held);
        std::vector<Task> const tasks = ListTasks(state, _rules, aim);
        std::vector<int> const given = AssignTasks(state, tasks);
        for (size_t m = 0; m < given.size(); ++m)
        {
            Player& player = _players[state.Members[m].Id - 1];
            if (given[m] == NO_TASK)
            {
                player.Holds.reset();
                continue;
            }
            Task const& task = tasks[given[m]];
            player.Holds = task.Key;
            player.Together = task.Together;
            if (player.Health > 0.0f)
                Send(player, static_cast<int>(std::lround(task.At.X / APART)));
        }
    }

    // The front of a group waits for the rest, and nobody enters a fight that is lost for nothing
    bool Holds(Player& player, Crowd const& foes)
    {
        if (_policies[player.Team] != Policy::Plan || !player.Holds || player.Goal == NO_TASK ||
            player.At() == player.Goal)
            return false;

        float const own = player.WayTo(player.Goal) / RIDE;
        std::vector<float> arrivals;
        Force ours;
        for (Player const& other : _players)
        {
            if (other.Team != player.Team || other.Health <= 0.0f)
                continue;
            float const seconds = other.WayTo(player.Goal) / RIDE;
            if (other.Holds == player.Holds)
                arrivals.push_back(seconds);
            if (seconds <= own + ARRIVING_SECONDS && (other.Goal == player.Goal || other.At() == player.Goal))
                ours.Health += other.Health;
        }
        bool const running = player.Goal < PLACES && _assault[player.Goal] != NO_TASK;
        std::optional<float> const turnsIn =
            running ? std::optional<float>(static_cast<float>(_turnsAt[player.Goal] - _now)) : std::nullopt;
        if (player.Together && WaitsForGroup(own, arrivals, player.Waited, turnsIn))
        {
            player.Waited += 1.0f;
            return true;
        }
        if (own > ARRIVING_SECONDS)
            return false;
        Purpose const purpose = running || player.Holds->Kind == TaskKind::Relieve ? Purpose::Delay : Purpose::Fight;
        Answer const answer = Decide(player.Mind, ours, {static_cast<float>(foes.Number)}, purpose, _now * SECOND);
        return answer == Answer::Leave || answer == Answer::Gather;
    }

    void Move(Player& player)
    {
        if (player.From == player.To)
        {
            if (player.Goal == player.From)
                return;
            player.To = player.Goal;
            player.Done = 0.0f;
            ++player.Trips;
        }
        else if (player.To != player.Goal && player.From != player.Goal)
        {
            // Another goal from the road: the way left stays, the ends change
            float const way = player.WayTo(player.Goal);
            player.From = player.To;
            player.To = player.Goal;
            if (player.From == player.To)
                player.From = BASE + player.Team;
            player.Done = std::min(0.0f, ROADS[player.From][player.To] - way);
        }
        else if (player.From == player.Goal)
        {
            player.Done = ROADS[player.From][player.To] - player.Done;
            std::swap(player.From, player.To);
        }
        player.Done += RIDE;
        if (player.Done < ROADS[player.From][player.To])
            return;

        player.From = player.To = player.Goal;
        player.Done = 0.0f;
        if (player.From >= PLACES)
            return;
        Totals& totals = _totals[player.Team];
        ++totals.Arrivals;
        if (!CountAt(1 - player.Team, player.From))
            return;
        ++totals.IntoEnemies;
        constexpr float close = 60.0f;
        int friends = 0;
        for (Player const& other : _players)
            friends += other.Team == player.Team && other.Health > 0.0f && other.To == player.To &&
                       (other.From == other.To || ROADS[other.From][other.To] - other.Done < close);
        totals.Alone += friends == 1;
    }

    void Fight(int place, std::array<std::vector<Player*>, 2>& there)
    {
        std::array<float, 2> damage{};
        for (int team = 0; team < 2; ++team)
            damage[team] = static_cast<float>(there[team].size()) / KILL * _dice.Between(0.6f, 1.4f);
        for (int team = 0; team < 2; ++team)
        {
            float left = damage[1 - team];
            std::stable_sort(there[team].begin(), there[team].end(),
                             [](Player const* a, Player const* b) { return a->Health < b->Health; });
            for (Player* player : there[team])
            {
                float const hit = std::min(left, player->Health);
                player->Health -= hit;
                left -= hit;
                constexpr float dead = 1e-5f;
                if (player->Health <= dead)
                {
                    player->Health = 0.0f;
                    player->Holds.reset();
                    player->Mind = {};
                    ++_totals[team].Deaths;
                    _news[team] = true;
                }
                if (left <= 0.0f)
                    break;
            }
        }
        _capturing[place] = {};
    }

    void Capture(int place, std::array<std::vector<Player*>, 2>& there)
    {
        for (int team = 0; team < 2; ++team)
        {
            bool const takes = !there[team].empty() && CanTake(team, place);
            _capturing[place][team] = takes ? _capturing[place][team] + 1 : 0;
            if (_capturing[place][team] < CAPTURE)
                continue;
            _capturing[place] = {};
            _news = {true, true};
            if (_owner[place] == team)
                _assault[place] = NO_TASK;
            else
            {
                _assault[place] = team;
                _turnsAt[place] = _now + TURNS;
            }
            if (_policies[team] == Policy::Today)
                there[team].front()->Goal = NO_TASK;  // who captured looks for something else at once
        }
    }

    int Graveyard(Player const& player) const
    {
        int nearest = BASE + player.Team;
        float best = std::numeric_limits<float>::max();
        for (int place = 0; place < PLACES; ++place)
            if (Has(player.Team, place) && ROADS[player.To][place] < best)
            {
                best = ROADS[player.To][place];
                nearest = place;
            }
        return nearest;
    }

    void Look()
    {
        for (int team = 0; team < 2; ++team)
            for (size_t i = 0; i < _players.size(); ++i)
            {
                Player const& player = _players[i];
                if (player.Team != team || player.Health <= 0.0f || player.At() == NO_TASK)
                    continue;
                std::vector<SeenEnemy> seen;
                for (size_t e = 0; e < _players.size(); ++e)
                    if (_players[e].Team != team && _players[e].At() == player.At())
                    {
                        if (_players[e].Health > 0.0f)
                            seen.push_back({e + 1, PointOf(_players[e])});
                        else
                            _boards[team].Fell(static_cast<MemberId>(i + 1), e + 1, _now * SECOND);
                    }
                _boards[team].See(static_cast<MemberId>(i + 1), seen, _now * SECOND);
            }
    }

    void Step()
    {
        ++_now;
        Look();
        for (int team = 0; team < 2; ++team)
        {
            if (_policies[team] == Policy::Plan)
            {
                if (_now % PASS == 1 || _news[team])
                    PassFor(team);
                _news[team] = false;
                continue;
            }
            for (Player& player : _players)
                if (player.Team == team && player.Health > 0.0f &&
                    (player.At() == NO_TASK || !CountAt(1 - team, player.At())))
                    PickToday(player);
        }

        std::array<std::function<Crowd(Point const&)>, 2> known;
        for (int team = 0; team < 2; ++team)
            if (_policies[team] == Policy::Plan)
                known[team] = _boards[team].Known(_now * SECOND);
        for (Player& player : _players)
        {
            if (player.Health <= 0.0f || player.Goal == NO_TASK)
                continue;
            Crowd const foes =
                known[player.Team] ? known[player.Team]({APART * static_cast<float>(player.Goal), 0.0f}) : Crowd();
            if (!Holds(player, foes))
                Move(player);
        }

        for (int place = 0; place < PLACES; ++place)
        {
            std::array<std::vector<Player*>, 2> there;
            for (Player& player : _players)
                if (player.Health > 0.0f && player.At() == place)
                    there[player.Team].push_back(&player);
            if (!there[0].empty() && !there[1].empty())
                Fight(place, there);
            else
                Capture(place, there);
            if (_assault[place] != NO_TASK && _now >= _turnsAt[place])
            {
                _owner[place] = _assault[place];
                _assault[place] = NO_TASK;
                _news = {true, true};
            }
            for (int team = 0; team < 2; ++team)
                if (Has(team, place))
                {
                    ++_totals[team].Held;
                    _totals[team].Empty += there[team].empty();
                }
        }

        for (Player& player : _players)
        {
            if (player.Health <= 0.0f)
            {
                if (_now % WAVE)
                    continue;
                player.From = player.To = Graveyard(player);
                player.Done = 0.0f;
                player.Health = 1.0f;
                player.Goal = NO_TASK;
                _news[player.Team] = true;
                continue;
            }
            if (player.At() != NO_TASK && !CountAt(1 - player.Team, player.At()))
                player.Health = std::min(1.0f, player.Health + HEAL);
            player.Without = player.Holds ? 0 : player.Without + 1;
            Totals& totals = _totals[player.Team];
            totals.LongestWithout = std::max(totals.LongestWithout, player.Without);
        }
        for (int team = 0; team < 2; ++team)
        {
            size_t held = 0;
            for (int place = 0; place < PLACES; ++place)
                held += Has(team, place);
            _score[team] += INCOME[held];
        }
        if (std::max(_score[0], _score[1]) >= GOAL || _now >= LONGEST)
            for (Player const& player : _players)
            {
                _totals[player.Team].Trips += player.Trips;
                _totals[player.Team].Turns += player.Turns;
            }
    }

    Dice _dice;
    std::array<Policy, 2> _policies;
    MapRules _rules;
    std::vector<Player> _players;
    std::array<SightingBoard, 2> _boards;
    std::array<int, 2> _defenders{};
    std::array<int, PLACES> _owner{};
    std::array<int, PLACES> _assault{};
    std::array<int, PLACES> _turnsAt{};
    std::array<std::array<int, 2>, PLACES> _capturing{};
    std::array<float, 2> _score{};
    std::array<bool, 2> _news{};
    std::array<Totals, 2> _totals;
    int _now = 0;
};

Totals Play(Policy ours, Policy theirs, int matches)
{
    Totals sum;
    for (int i = 0; i < matches; ++i)
    {
        int const team = i % 2;
        Match match(team ? std::array{theirs, ours} : std::array{ours, theirs}, static_cast<uint32_t>(i));
        sum.Wins += match.Run() == team;
        Totals const& one = match.Of(team);
        sum.Trips += one.Trips;
        sum.Turns += one.Turns;
        sum.Arrivals += one.Arrivals;
        sum.IntoEnemies += one.IntoEnemies;
        sum.Alone += one.Alone;
        sum.Held += one.Held;
        sum.Empty += one.Empty;
        sum.Deaths += one.Deaths;
        sum.Seconds += match.Seconds();
        sum.LongestWithout = std::max(sum.LongestWithout, one.LongestWithout);
    }
    return sum;
}

float Share(int part, int whole) { return static_cast<float>(part) / static_cast<float>(std::max(whole, 1)); }

void Print(char const* name, Totals const& totals, int matches)
{
    std::printf(
        "Arathi %-15s wins %3.0f %%, goal changed per trip %.2f, held place with nobody %4.1f %%, alone into enemies "
        "%4.1f %%, deaths %.0f, %.1f min, longest without a task %d s\n",
        name, 100 * Share(totals.Wins, matches), Share(totals.Turns, totals.Trips),
        100 * Share(totals.Empty, totals.Held), 100 * Share(totals.Alone, totals.IntoEnemies),
        Share(totals.Deaths, matches), Share(totals.Seconds, 60 * matches), totals.LongestWithout);
}

void Test()
{
    constexpr int matches = 80;
    Totals const today = Play(Policy::Today, Policy::Today, matches);
    Totals const plan = Play(Policy::Plan, Policy::Today, matches);
    Totals const even = Play(Policy::Plan, Policy::Plan, matches);
    Print("today v today", today, matches);
    Print("plan v today", plan, matches);
    Print("plan v plan", even, matches);
    Check(Share(plan.Empty, plan.Held) <= 0.07f, "held places are seldom empty");
    Check(Share(plan.Turns, plan.Trips) <= 1.5f, "goals seldom change on the way");
    Check(Share(plan.Alone, plan.IntoEnemies) < Share(today.Alone, today.IntoEnemies), "fewer walk alone into enemies");
    Check(even.LongestWithout <= 10 && plan.LongestWithout <= 10, "nobody is without a task for more than ten seconds");
}
}  // namespace Arathi

// ---------------------------------------------------------------- Warsong

namespace Warsong
{
constexpr int A_SIDE = 10;
constexpr int LANES = 3;
constexpr float FIELD = 608.0f;  // from flag to flag
constexpr float ROOM = 60.0f;
constexpr float LANES_END = 200.0f;  // between a room and the open field: tunnel, ramp and graveyard jump
constexpr float GRAVEYARD = 100.0f;  // from the own flag
constexpr float MIDDLE = 210.0f;     // where our middle group waits: before the own lanes
constexpr float REACH = 30.0f;
constexpr float SIGHT = 60.0f;
constexpr float TOUCH = 5.0f;
constexpr float LANE_APART = 1000.0f;
constexpr int LIES = 10;
constexpr int AWAY = 23;
constexpr int LIMIT = 25 * 60;
constexpr int LATE = 6 * 60;
constexpr int TO_WIN = 3;

struct Player
{
    int Team = 0;
    float X = 0.0f;
    int Lane = 1;
    float Health = 1.0f;
    bool Defends = false;  // today's role
    int Role = 0;          // and lane
    float GoalX = 0.0f;
    int GoalLane = 1;
    std::optional<TaskKey> Holds;
    bool Together = false;
    float Waited = 0.0f;
    int Without = 0;
    Verdict Mind;
};

struct Flag
{
    FlagState State = FlagState::Home;
    float X = 0.0f;
    int Lane = 1;
    int Carrier = NO_TASK;
    int Until = 0;
};

struct Totals
{
    int Wins = 0;
    int Draws = 0;
    int Captures = 0;
    int Against = 0;
    int Entries = 0;  // into the room of their carrier, against somebody
    int Alone = 0;
    int LongestWithout = 0;
};

float StandOf(int team) { return team ? FIELD : 0.0f; }
bool InRoom(float x) { return x < ROOM || x > FIELD - ROOM; }
bool IsOpen(float x) { return InRoom(x) || (x > LANES_END && x < FIELD - LANES_END); }
// Side by side in sight on the field, apart in the lanes, together in a room
Point PointOf(float x, int lane)
{
    constexpr float field = 50.0f;
    return {x, InRoom(x) ? LANE_APART : LANE_APART + (IsOpen(x) ? field : LANE_APART) * static_cast<float>(lane - 1)};
}
float WayBetween(Point const& from, Point const& to) { return std::abs(from.X - to.X); }

class Match
{
public:
    Match(std::array<Policy, 2> const& policies, uint32_t seed) : _dice(seed), _policies(policies)
    {
        for (int team = 0; team < 2; ++team)
        {
            _flags[team].X = StandOf(team);
            _laneDice[team] = static_cast<uint32_t>(_dice.Below(1 << 20));
            for (int i = 0; i < A_SIDE; ++i)
            {
                Player player;
                player.Team = team;
                player.X = StandOf(team);
                player.Defends = i < 3;
                player.Role = player.Lane = _dice.Below(LANES);
                _players.push_back(player);
                MemberId const id = static_cast<MemberId>(_players.size());
                _boards[team].Join(id, TellDelay(id));
            }
        }
    }

    void Run()
    {
        while (std::max(_score[0], _score[1]) < TO_WIN && _now < LIMIT)
            Step();
    }

    // The side that captured last wins a tie
    int Winner() const { return _score[0] == _score[1] ? _last : _score[0] > _score[1] ? 0 : 1; }
    int Score(int team) const { return _score[team]; }
    Totals const& Of(int team) const { return _totals[team]; }

private:
    static bool Near(Player const& a, Player const& b, float within)
    {
        return Straight(PointOf(a.X, a.Lane), PointOf(b.X, b.Lane)) <= within;
    }
    int IndexOf(Player const& player) const { return static_cast<int>(&player - _players.data()); }
    bool Carries(Player const& player) const { return _flags[1 - player.Team].Carrier == IndexOf(player); }

    void Look()
    {
        for (Player const& player : _players)
        {
            if (player.Health <= 0.0f)
                continue;
            std::vector<SeenEnemy> seen;
            for (Player const& other : _players)
                if (other.Team != player.Team && Near(player, other, SIGHT))
                {
                    uint64_t const enemy = static_cast<uint64_t>(IndexOf(other)) + 1;
                    if (other.Health > 0.0f)
                        seen.push_back({enemy, PointOf(other.X, other.Lane)});
                    else
                        _boards[player.Team].Fell(static_cast<MemberId>(IndexOf(player) + 1), enemy, _now * SECOND);
                }
            _boards[player.Team].See(static_cast<MemberId>(IndexOf(player) + 1), seen, _now * SECOND);
        }
    }

    void PickToday(Player& player)
    {
        Flag const& ours = _flags[player.Team];
        Flag const& theirs = _flags[1 - player.Team];
        player.GoalLane = ours.State == FlagState::Carried ? ours.Lane : player.Role;
        if (Carries(player))
            player.GoalX = StandOf(player.Team);
        else if (ours.State == FlagState::Carried && (player.Defends || theirs.State == FlagState::Carried))
            player.GoalX = ours.X;
        else
            player.GoalX = player.Defends ? StandOf(player.Team) : theirs.X;
    }

    std::optional<uint32_t> BothOutMs() const
    {
        return _bothOutSince ? std::optional<uint32_t>((_now - _bothOutSince) * SECOND) : std::nullopt;
    }

    // Each side its own: two sides that change lanes in step would always meet
    int LaneFor(int team, TaskKind kind, int turn) const
    {
        constexpr uint32_t mixer = 2654435761u;
        constexpr uint32_t highBits = 16;
        uint32_t const mixed =
            (_laneDice[team] + static_cast<uint32_t>(turn * int(TaskKind::Count) + int(kind))) * mixer;
        return static_cast<int>((mixed >> highBits) % LANES);
    }

    void PassFor(int team)
    {
        SideState state;
        state.NowMs = _now * SECOND;
        state.Home = PointOf(StandOf(team), 1);
        state.Way = WayBetween;
        state.Enemies = _boards[team].Known(state.NowMs, ROOM);
        _rules.Middle = {std::abs(StandOf(team) - MIDDLE), LANE_APART};
        for (int owner : {team, 1 - team})
        {
            Flag const& flag = _flags[owner];
            BgSide::Flag seen;
            seen.Owner = owner == team ? Side::Us : Side::Them;
            seen.State = flag.State;
            seen.At = PointOf(flag.X, flag.Lane);
            if (flag.State == FlagState::Carried)
            {
                seen.CarriedBy = owner == team ? Side::Them : Side::Us;
                seen.Carrier = owner == team ? NO_MEMBER : static_cast<MemberId>(flag.Carrier + 1);
            }
            seen.ReturnsAtMs = flag.Until * SECOND;
            state.Flags.push_back(seen);
        }
        for (Player const& player : _players)
        {
            if (player.Team != team)
                continue;
            Member member;
            member.Id = static_cast<MemberId>(IndexOf(player) + 1);
            member.Alive = player.Health > 0.0f;
            member.At = PointOf(member.Alive ? player.X : std::abs(StandOf(team) - GRAVEYARD), player.Lane);
            member.StandsUpAtMs = (_now / WAVE + 1) * WAVE * SECOND;
            member.Holds = player.Holds;
            state.Members.push_back(member);
        }
        Side const last = _last == NO_TASK ? Side::Nobody : _last == team ? Side::Us : Side::Them;
        Aim const aim = AimForCaptures(static_cast<uint8_t>(_score[team]), static_cast<uint8_t>(_score[1 - team]), last,
                                       (LIMIT - _now) * SECOND, LATE * SECOND);
        _rooms[team] = RoomPurpose(_rules, BothOutMs(), aim);
        std::vector<Task> const tasks =
            ListTasks(state, WarsongRulesFor(_rules, BothOutMs(), aim, state.Members.size()), aim);
        std::vector<int> const given = AssignTasks(state, tasks);
        for (size_t m = 0; m < given.size(); ++m)
        {
            Player& player = _players[state.Members[m].Id - 1];
            if (given[m] == NO_TASK)
            {
                player.Holds.reset();
                continue;
            }
            Task const& task = tasks[given[m]];
            if (player.Holds != task.Key)
            {
                player.Waited = 0.0f;
                player.Mind = {};
            }
            player.Holds = task.Key;
            player.Together = task.Together;
            player.GoalX = task.Key.Kind == TaskKind::Carry ? StandOf(team) : task.At.X;
            // One lane for a task; another after a while
            constexpr int laneSeconds = 90;
            Flag const& about = _flags[task.Key.FlagOf == Side::Us ? team : 1 - team];
            bool const onTheWay = task.Key.AboutFlag && about.State == FlagState::Carried && !InRoom(about.X);
            player.GoalLane = onTheWay ? about.Lane : LaneFor(team, task.Key.Kind, _now / laneSeconds);
        }
    }

    // The middle group and the hunters close with an enemy they see on the field
    int LaneOf(Player const& player) const
    {
        bool const closes = player.Holds && (player.Holds->Kind == TaskKind::Reserve ||
                                             (player.Holds->Kind == TaskKind::Recover && !HuntsInRoom(player)));
        if (closes && !InRoom(player.X))
            for (Player const& other : _players)
                if (other.Team != player.Team && other.Health > 0.0f && Near(player, other, SIGHT))
                    return other.Lane;
        return player.GoalLane;
    }

    bool GoesToTheirRoom(Player const& player) const
    {
        return player.Holds && (player.Holds->Kind == TaskKind::Recover || player.Holds->Kind == TaskKind::Take) &&
               std::abs(player.GoalX - StandOf(1 - player.Team)) < ROOM;
    }

    bool HuntsInRoom(Player const& player) const
    {
        return GoesToTheirRoom(player) && player.Holds->Kind == TaskKind::Recover;
    }

    bool Holds(Player& player)
    {
        if (_policies[player.Team] != Policy::Plan || !player.Holds || Carries(player))
            return false;
        float const own = std::abs(player.GoalX - player.X) / RUN_SPEED;
        std::vector<float> arrivals;
        Force ours;
        for (Player const& other : _players)
        {
            if (other.Team != player.Team || other.Health <= 0.0f || other.Holds != player.Holds)
                continue;
            float const seconds = std::abs(player.GoalX - other.X) / RUN_SPEED;
            arrivals.push_back(seconds);
            if (seconds <= own + ARRIVING_SECONDS)
                ours.Health += other.Health;
        }
        if (player.Together && WaitsForGroup(own, arrivals, player.Waited, {}))
        {
            player.Waited += 1.0f;
            return true;
        }
        // The door of the room, or the last seconds to the goal
        bool const room = GoesToTheirRoom(player);
        float const doorstep = (room ? ROOM + REACH : 0.0f) + ARRIVING_SECONDS * RUN_SPEED;
        if (!player.Together || own * RUN_SPEED > doorstep || (room && InRoom(player.X)))
            return false;
        Crowd const foes = _boards[player.Team].Known(_now * SECOND, ROOM)(PointOf(player.GoalX, 1));
        // Behind a door nobody can count: expect who defends there
        float const expected = room ? std::max<float>(foes.Number, _rules.HomeGuards) : foes.Number;
        Answer const answer =
            Decide(player.Mind, ours, {expected}, room ? _rooms[player.Team] : Purpose::Fight, _now * SECOND);
        return answer == Answer::Leave || answer == Answer::Gather;
    }

    void Move(Player& player)
    {
        bool const wasIn = InRoom(player.X);
        if (IsOpen(player.X))
            player.Lane = LaneOf(player);
        float const way = player.GoalX - player.X;
        player.X += std::clamp(way, -RUN_SPEED, RUN_SPEED);
        if (Carries(player))
        {
            _flags[1 - player.Team].X = player.X;
            _flags[1 - player.Team].Lane = player.Lane;
        }
        if (wasIn || !InRoom(player.X) || !HuntsInRoom(player))
            return;

        int foes = 0;
        int friends = 0;
        for (Player const& other : _players)
        {
            if (other.Health <= 0.0f)
                continue;
            float const fromFlag = std::abs(other.X - StandOf(1 - player.Team));
            foes += other.Team != player.Team && fromFlag < ROOM;
            friends += other.Team == player.Team && fromFlag < ROOM + ARRIVING_SECONDS * RUN_SPEED;
        }
        Totals& totals = _totals[player.Team];
        totals.Entries += foes > 0;
        totals.Alone += foes > 0 && friends == 1;
    }

    void Drop(Player const& player)
    {
        Flag& flag = _flags[1 - player.Team];
        flag.State = FlagState::Dropped;
        flag.Carrier = NO_TASK;
        flag.Until = _now + LIES;
        _news = {true, true};
    }

    void Fight()
    {
        std::vector<float> hits(_players.size(), 0.0f);
        for (Player const& player : _players)
        {
            if (player.Health <= 0.0f)
                continue;
            Player const* target = nullptr;
            for (Player const& other : _players)
                if (other.Team != player.Team && other.Health > 0.0f && Near(player, other, REACH) &&
                    (!target || (Carries(other) && !Carries(*target)) ||
                     (Carries(other) == Carries(*target) && other.Health < target->Health)))
                    target = &other;
            if (target)
                hits[IndexOf(*target)] += _dice.Between(0.6f, 1.4f) / KILL;
        }
        for (size_t i = 0; i < _players.size(); ++i)
        {
            Player& player = _players[i];
            if (player.Health <= 0.0f)
                continue;
            if (hits[i] <= 0.0f)
                player.Health = std::min(1.0f, player.Health + HEAL);
            else if (player.Health <= hits[i])
            {
                player.Health = 0.0f;
                player.Holds.reset();
                player.Mind = {};
                _news[player.Team] = true;
                if (Carries(player))
                    Drop(player);
            }
            else
                player.Health -= hits[i];
        }
    }

    void Touch()
    {
        for (int owner = 0; owner < 2; ++owner)
        {
            Flag& flag = _flags[owner];
            if ((flag.State == FlagState::Dropped || flag.State == FlagState::Away) && _now >= flag.Until)
                GoHome(owner);
            if (flag.State != FlagState::Home && flag.State != FlagState::Dropped)
                continue;
            for (Player const& player : _players)
            {
                if (player.Health <= 0.0f || std::abs(player.X - flag.X) > TOUCH ||
                    (!InRoom(flag.X) && player.Lane != flag.Lane))
                    continue;
                if (player.Team == owner && flag.State == FlagState::Dropped)
                {
                    GoHome(owner);
                    break;
                }
                if (player.Team != owner)
                {
                    flag.State = FlagState::Carried;
                    flag.Carrier = IndexOf(player);
                    _news = {true, true};
                    break;
                }
            }
        }
        for (int team = 0; team < 2; ++team)
        {
            Flag const& taken = _flags[1 - team];
            if (taken.State != FlagState::Carried || _flags[team].State != FlagState::Home ||
                std::abs(taken.X - StandOf(team)) > TOUCH)
                continue;
            ++_score[team];
            _last = team;
            for (int owner = 0; owner < 2; ++owner)
            {
                GoHome(owner);
                _flags[owner].State = FlagState::Away;
                _flags[owner].Until = _now + AWAY;
            }
            return;
        }
    }

    void GoHome(int owner)
    {
        _flags[owner] = {};
        _flags[owner].X = StandOf(owner);
        _news = {true, true};
    }

    void Step()
    {
        ++_now;
        Look();
        for (int team = 0; team < 2; ++team)
        {
            if (_policies[team] == Policy::Plan && (_now % PASS == 1 || _news[team]))
                PassFor(team);
            _news[team] = false;
        }
        for (Player& player : _players)
        {
            if (player.Health <= 0.0f)
                continue;
            if (_policies[player.Team] == Policy::Today)
                PickToday(player);
            bool const fights =
                std::any_of(_players.begin(), _players.end(), [&](Player const& other)
                            { return other.Team != player.Team && other.Health > 0.0f && Near(player, other, REACH); });
            if ((!fights || Carries(player)) && !Holds(player))
                Move(player);
        }
        Fight();
        Touch();
        if (std::any_of(_flags.begin(), _flags.end(), [](Flag const& flag)
                        { return flag.State == FlagState::Home || flag.State == FlagState::Away; }))
            _bothOutSince = 0;
        else if (!_bothOutSince)
            _bothOutSince = _now;
        for (Player& player : _players)
        {
            if (player.Health <= 0.0f)
            {
                if (_now % WAVE)
                    continue;
                player.X = std::abs(StandOf(player.Team) - GRAVEYARD);
                player.Lane = _dice.Below(LANES);
                player.Health = 1.0f;
                _news[player.Team] = true;
                continue;
            }
            player.Without = player.Holds ? 0 : player.Without + 1;
            _totals[player.Team].LongestWithout = std::max(_totals[player.Team].LongestWithout, player.Without);
        }
    }

    Dice _dice;
    std::array<Policy, 2> _policies;
    MapRules _rules;
    std::vector<Player> _players;
    std::array<SightingBoard, 2> _boards;
    std::array<Flag, 2> _flags;
    std::array<int, 2> _score{};
    std::array<bool, 2> _news{};
    std::array<Totals, 2> _totals;
    std::array<Purpose, 2> _rooms = {Purpose::Room, Purpose::Room};
    int _bothOutSince = 0;
    std::array<uint32_t, 2> _laneDice{};
    int _last = NO_TASK;
    int _now = 0;
};

Totals Play(Policy ours, Policy theirs, int matches)
{
    Totals sum;
    for (int i = 0; i < matches; ++i)
    {
        int const team = i % 2;
        Match match(team ? std::array{theirs, ours} : std::array{ours, theirs}, static_cast<uint32_t>(i));
        match.Run();
        Totals const& one = match.Of(team);
        sum.Wins += match.Winner() == team;
        sum.Draws += match.Winner() == NO_TASK;
        sum.Captures += match.Score(team);
        sum.Against += match.Score(1 - team);
        sum.Entries += one.Entries;
        sum.Alone += one.Alone;
        sum.LongestWithout = std::max(sum.LongestWithout, one.LongestWithout);
    }
    return sum;
}

void Test()
{
    constexpr int matches = 80;
    auto const print = [](char const* name, Totals const& totals)
    {
        std::printf(
            "Warsong %-14s wins %3.0f %% (no winner %.0f %%), captures %.1f to %.1f, into their carrier's room %d, "
            "alone %d, longest without a task %d s\n",
            name, 100.0f * totals.Wins / matches, 100.0f * totals.Draws / matches,
            static_cast<float>(totals.Captures) / matches, static_cast<float>(totals.Against) / matches, totals.Entries,
            totals.Alone, totals.LongestWithout);
    };
    Totals const plan = Play(Policy::Plan, Policy::Today, matches);
    Totals const even = Play(Policy::Plan, Policy::Plan, matches);
    print("plan v today", plan);
    print("plan v plan", even);
    Check(plan.Entries > 0 && even.Entries > 0, "the room of their carrier is attacked");
    // One whose group is six seconds behind counts as alone
    constexpr int oneIn = 10;
    Check((plan.Alone + even.Alone) * oneIn <= plan.Entries + even.Entries, "hardly anybody goes into the room alone");
    Check(plan.LongestWithout <= 10 && even.LongestWithout <= 10, "nobody is without a task for long");
}
}  // namespace Warsong
}  // namespace

int main()
{
    Arathi::Test();
    Warsong::Test();
    std::printf("bg-match selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
