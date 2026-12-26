/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STRANDRULES_H
#define PLAYERBOTS_STRANDRULES_H

#include <array>
#include <optional>
#include <span>
#include <utility>

#include "SideTasks.h"

// What a side of Strand of the Ancients does in one round, from what every player's map shows. Free of game types
// (tests/bg-strand-selftest.cpp). The attack needs one gate of each line, so it presses one lane with engines and
// their company; the defence stands where the next gate falls.
namespace BgSide::Strand
{
constexpr int GATES = 6;
constexpr int GRAVEYARDS = 3;
constexpr PlaceId GRAVEYARD = GATES;              // the first of three
constexpr PlaceId PARK = GRAVEYARD + GRAVEYARDS;  // the first of the places where engines wait
constexpr int PARKS = 4;
constexpr PlaceId RELIC = PARK + PARKS;

enum class GateState : uint8_t
{
    Whole,
    Damaged,
    Broken
};

struct Gate
{
    Point At;
    Point Outside;              // where the attackers gather
    Point Before;               // where engines and their company stand
    Point Behind;               // where its defenders wait
    std::optional<Point> Guns;  // on its wall
    int GunsLeft = 0;
    GateState State = GateState::Whole;
};

struct Graveyard
{
    Point At;
    bool Ours = false;
};

struct Park
{
    Point At;
    int Waiting = 0;  // of our engines, without a driver
};

// One of ours that is ready and has no driver
struct Engine
{
    Point Spawn;
    Point At;
};

// The two of one park are built 78 yd apart, so each is looked for where it is built, and the park is where the first
// of those stands that wait. One that was left on the way is lost for the plan
inline Park ParkOf(Point const& first, std::span<Engine const> engines)
{
    constexpr float stillThere = 60.0f;
    Park park{first};
    for (Engine const& engine : engines)
        if (Straight(engine.At, engine.Spawn) < stillThere && !park.Waiting++)
            park.At = engine.At;
    return park;
}

struct Field
{
    bool Attack = false;
    bool Runs = false;  // the round, not the time before it
    float SecondsLeft = 0.0f;
    std::array<Gate, GATES> Gates;                 // from the beach inwards: two, two, one, one
    std::array<Graveyard, GRAVEYARDS> Graveyards;  // two behind the first line, one behind the second
    std::array<Park, PARKS> Parks;                 // two on the beach, two behind the first line
    std::vector<Point> TheirEngines;               // with a driver, as the defenders on the walls see them
    Point Relic;
};

struct Rules
{
    int CrewHands = 3;       // sent to the engines of one park at a time
    int GraveyardHands = 3;  // for one that is open; 0: they are left alone
    int BombHands = 6;       // while no engine is there: a gate takes about nine of them
    int Gunners = 2;         // at a gate
    int RelicGuards = 2;     // once the last line but one is down
    float LaneWorth = 3.0f;  // enemies the damaged gate may have more than the other
    float LaneStick = 8.0f;  // and the gate the company is at already
    float OnFootSeconds = 45.0f;
    int CompanyHands = 6;     // at most so many gather before they go to a gate with the engines; 0: each goes at once
    int SecondLaneHands = 4;  // so many keep the other lane busy; 0: nobody
    int HunterShare = 3;      // one in so many of the defenders goes for an engine near a gate
    int SallyHands = 9;       // at most so many gather behind the gate before they go out; 0: each goes at once
    bool SalliesOut = true;   // the guards of a gate meet who shoots at it instead of waiting behind it
    uint32_t CompanyWaitsMs =
        30000;  // from the first one's arrival on, a wave of the spirit guide; then who is there goes
    uint32_t SallyWaitsMs = 60000;
};

// The groups that gather before a gate or have set out from there, from one look at the match to the next
struct Gathering
{
    std::optional<uint32_t> FirstMs;  // the first one came
    std::optional<uint32_t> LeftMs;
    int Fewest = 0;  // of those on the way: with less they are called back and gather again
};

using Gatherings = std::array<Gathering, GATES>;

// The lines of gates from the beach inwards
constexpr std::array<std::pair<int, int>, 4> LINES = {{{0, 1}, {2, 3}, {4, 4}, {5, 5}}};

// The first line that still holds; LINES.size() when the way to the relic is open
inline size_t LineOf(Field const& field)
{
    size_t line = 0;
    while (line < LINES.size() && (field.Gates[LINES[line].first].State == GateState::Broken ||
                                   field.Gates[LINES[line].second].State == GateState::Broken))
        ++line;

    return line;
}

namespace Detail
{
constexpr float WORTH_RELIC = 100.0f;
constexpr float WORTH_GUNS = 80.0f;
constexpr float WORTH_CREW = 75.0f;
constexpr float WORTH_HUNT = 70.0f;
constexpr float WORTH_GRAVEYARD = 60.0f;
constexpr float WORTH_BOMB = 50.0f;
constexpr float WORTH_LANE = 45.0f;
constexpr float WORTH_GATE = 40.0f;
constexpr int SMALL_SIDE = 8;
constexpr float NEAR_GATE = 120.0f;

class Planner
{
public:
    Planner(SideState const& state, Field const& field, Rules const& rules, Gatherings& gatherings)
        : _state(state),
          _field(field),
          _rules(rules),
          _gatherings(gatherings),
          _line(LineOf(field)),
          _hands(static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(),
                                                [](Member const& member) { return !member.Led; })))
    {
    }

    std::vector<Task> Run()
    {
        if (!_hands)
            return {};

        if (_field.Attack)
            RunAttack();
        else
            RunDefence();

        std::stable_sort(_tasks.begin(), _tasks.end(), [](Task const& a, Task const& b) { return a.Worth > b.Worth; });
        return std::move(_tasks);
    }

private:
    int Foes(Point const& at) const { return _state.Enemies(at).Number; }

    int Free() const
    {
        int free = _hands;
        for (Task const& task : _tasks)
            free -= task.Wanted;

        return std::max(free, 1);
    }

    Task& Add(TaskKind kind, int place, Point const& at, int wanted, float worth)
    {
        Task task;
        task.Key.Kind = kind;
        task.Key.Place = static_cast<PlaceId>(place);
        task.At = at;
        task.Wanted = static_cast<uint8_t>(std::clamp(wanted, 1, _hands));
        task.Least = 1;
        task.Worth = worth;
        task.End = TaskEnd::Turned;
        _tasks.push_back(std::move(task));
        return _tasks.back();
    }

    // A damaged gate is worth going on with; else the lane with fewer defenders
    int LaneGate() const
    {
        auto const [first, second] = LINES[_line];
        auto const against = [&](int gate)
        {
            bool const isUnderWay = std::any_of(
                _state.Members.begin(), _state.Members.end(), [&](Member const& member)
                { return member.Holds && member.Holds->Kind == TaskKind::Escort && member.Holds->Place == gate; });
            return static_cast<float>(Foes(_field.Gates[gate].Before) + Foes(_field.Gates[gate].Behind)) -
                   (_field.Gates[gate].State == GateState::Damaged ? _rules.LaneWorth : 0.0f) -
                   (isUnderWay ? _rules.LaneStick : 0.0f);
        };
        return against(second) < against(first) ? second : first;
    }

    void RunAttack()
    {
        // Every hand counts at the relic: one cast ends the round
        if (_line == LINES.size())
        {
            Add(TaskKind::Take, RELIC, _field.Relic, _hands, WORTH_RELIC).Together = true;
            return;
        }

        int const gate = LaneGate();
        Gate const& goal = _field.Gates[gate];
        for (int number = 0; number < GATES; ++number)
        {
            if (number != gate)
                _gatherings[number] = {};
        }

        std::optional<Point> const gathers =
            GathersAt(gate, goal.Outside, goal.Before, IsLate() ? 0 : _rules.CompanyHands, _rules.CompanyWaitsMs);
        int const engines = AddCrews(gathers.value_or(goal.Before));
        if (_line > 0 && !IsLate() && _rules.GraveyardHands)
            for (int number = 0; number < GRAVEYARDS; ++number)
                if (!_field.Graveyards[number].Ours && (number < GRAVEYARDS - 1 || _line > 1))
                    Add(TaskKind::Take, GRAVEYARD + number, _field.Graveyards[number].At,
                        std::max(_rules.GraveyardHands, Foes(_field.Graveyards[number].At) + 1), WORTH_GRAVEYARD);

        if (!engines || IsLate())
            Add(TaskKind::CarryBomb, gate, _field.Gates[gate].Before, IsLate() ? Free() : _rules.BombHands, WORTH_BOMB);

        auto const [first, second] = LINES[_line];
        if (_rules.SecondLaneHands && first != second && _hands > SMALL_SIDE)
        {
            int const other = gate == first ? second : first;
            // Of a side with few bots only its share: the engines need company more
            constexpr int fullSide = 15;
            int const bots =
                static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(),
                                               [](Member const& member) { return !member.Human && !member.Led; }));
            int const hands = std::min(_rules.SecondLaneHands, bots * _rules.SecondLaneHands / fullSide);
            if (hands)
                Add(TaskKind::Guard, other, _field.Gates[other].Before, hands, WORTH_LANE);
        }

        Task& company = Add(TaskKind::Escort, gate, goal.Before, Free(), WORTH_GATE);
        company.Together = true;
        company.WaitsAt = gathers;
    }

    // Engines that would not reach the gate in time are left
    bool IsLate() const { return _field.Runs && _field.SecondsLeft < _rules.OnFootSeconds; }

    // Drivers keep theirs
    int AddCrews(Point const& before)
    {
        int all = 0;
        for (int number = 0; number < PARKS; ++number)
        {
            TaskKey key;
            key.Kind = TaskKind::Crew;
            key.Place = static_cast<PlaceId>(PARK + number);
            int const drivers =
                static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(), [&](Member const& member)
                                               { return member.Alive && member.Drives && member.Holds == key; }));
            int const waiting = IsLate() ? 0 : std::min(_field.Parks[number].Waiting, _rules.CrewHands);
            if (int const hands = drivers + waiting)
                Add(TaskKind::Crew, PARK + number, _field.Parks[number].At, hands, WORTH_CREW).DriveTo = before;

            all += drivers + waiting;
        }

        return all;
    }

    // Who goes alone falls alone: they gather until they are one more than those seen before the gate, `most` at the
    // most, or have waited long enough. Once they set out they go on, until only one or two are left of them
    std::optional<Point> GathersAt(int gate, Point const& from, Point const& goal, int most, uint32_t longestMs) const
    {
        constexpr int few = 3;
        constexpr float around = 40.0f;
        constexpr float passed = 10.0f;      // this much nearer to the goal than the place is: on the way
        constexpr uint32_t setsOut = 10000;  // it takes them so long to get there
        int const hands = Group(gate, [](Member const& member) { return !member.Human; });
        if (!most || !hands)
            return std::nullopt;

        float const closer = Straight(from, goal) - passed;
        int const onTheWay = Group(gate, [&](Member const& member) { return Straight(member.At, goal) < closer; });
        Gathering& gathering = _gatherings[gate];
        if (onTheWay >= (gathering.LeftMs ? gathering.Fewest : std::min(few, hands)) ||
            (gathering.LeftMs && _state.NowMs - *gathering.LeftMs < setsOut))
        {
            if (!gathering.LeftMs)
                gathering = {.FirstMs = std::nullopt, .LeftMs = _state.NowMs, .Fewest = std::min(few, hands)};
            return std::nullopt;
        }

        gathering.LeftMs.reset();
        int const here = Group(gate, [&](Member const& member) { return Straight(member.At, from) < around; });
        if (!here)
        {
            gathering.FirstMs.reset();
            return from;
        }

        if (!gathering.FirstMs)
            gathering.FirstMs = _state.NowMs;

        int const foes = Foes(_field.Gates[gate].Before);
        if (here < std::min({most, hands, std::max(foes + 1, few)}) && _state.NowMs - *gathering.FirstMs < longestMs)
            return from;

        gathering = {.FirstMs = std::nullopt, .LeftMs = _state.NowMs, .Fewest = std::min(few, here)};
        return std::nullopt;
    }

    // Those of ours on foot who go to this gate or have nothing to do yet; who walks to an engine, a graveyard or a gun
    // does not come
    template <class Test>
    int Group(int gate, Test const& test) const
    {
        auto const comes = [&](Member const& member)
        {
            if (!member.Holds || member.Holds->Kind == TaskKind::Reserve)
                return true;

            TaskKind const kind = member.Holds->Kind;
            return member.Holds->Place == gate && (kind == TaskKind::Escort || kind == TaskKind::CarryBomb ||
                                                   kind == TaskKind::Guard || kind == TaskKind::HuntEngine);
        };
        return static_cast<int>(
            std::count_if(_state.Members.begin(), _state.Members.end(), [&](Member const& member)
                          { return member.Alive && !member.Led && !member.Drives && comes(member) && test(member); }));
    }

    void RunDefence()
    {
        if (_line == LINES.size())
        {
            Add(TaskKind::Relieve, RELIC, _field.Relic, _hands, WORTH_RELIC);
            return;
        }

        // A second look at the line behind: the relic falls to one who slips through
        if (_line + 1 == LINES.size())
            Add(TaskKind::Guard, RELIC, _field.Relic, _rules.RelicGuards, WORTH_GRAVEYARD);

        auto const [first, second] = LINES[_line];
        std::array<int, 2> const gates = {first, second};
        int const count = first == second ? 1 : 2;
        std::array<int, 2> danger = {};
        std::array<Point, 2> stands = {_field.Gates[first].Behind, _field.Gates[second].Behind};
        std::array<std::optional<Point>, 2> waits;
        for (int i = 0; i < count; ++i)
        {
            Gate const& gate = _field.Gates[gates[i]];
            danger[i] = Foes(gate.Before) + (gate.State == GateState::Damaged ? 1 : 0);
            Point const* nearest = nullptr;
            for (Point const& engine : _field.TheirEngines)
            {
                if (Straight(engine, gate.At) > NEAR_GATE)
                    continue;

                danger[i] += ENGINE_DANGER;
                if (!nearest || Straight(engine, gate.At) < Straight(*nearest, gate.At))
                    nearest = &engine;
            }

            if (gate.Guns && gate.GunsLeft && _rules.Gunners)
                Add(TaskKind::Gunner, gates[i], *gate.Guns, std::min(_rules.Gunners, gate.GunsLeft), WORTH_GUNS);

            if (!danger[i])
            {
                _gatherings[gates[i]] = {};
                continue;
            }

            Point const meets = nearest ? *nearest : gate.Before;
            // A gate that will not hold for long does not let them wait
            std::optional<Point> const gathers =
                GathersAt(gates[i], gate.Behind, meets, gate.State == GateState::Damaged ? 0 : _rules.SallyHands,
                          _rules.SallyWaitsMs);
            if (nearest)
                Add(TaskKind::HuntEngine, gates[i], meets, std::max(_hands / _rules.HunterShare, 2), WORTH_HUNT)
                    .WaitsAt = gathers;

            if (_rules.SalliesOut)
            {
                stands[i] = meets;
                waits[i] = gathers;
            }
        }

        // Before anything shows both gates get the same, later each by what comes there
        int const free = Free();
        int const all = danger[0] + danger[1];
        for (int i = 0; i < count; ++i)
        {
            int const share = count == 1 ? free : all ? free * danger[i] / all : (free + 1 - i) / 2;
            if (share)
                Add(TaskKind::Guard, gates[i], stands[i], share, WORTH_GATE).WaitsAt = waits[i];
        }
    }

    static constexpr int ENGINE_DANGER = 4;

    SideState const& _state;
    Field const& _field;
    Rules const& _rules;
    Gatherings& _gatherings;
    size_t const _line;
    int const _hands;
    std::vector<Task> _tasks;
};
}  // namespace Detail

// Whether a defender on foot goes to take the fuse out of a laid charge: after the moment it takes to notice it, while
// it can still be done before the charge goes off, and unless enough others are nearer to it
inline bool TakesFuse(float yards, float seenSeconds, int nearer)
{
    constexpr float fuse = 10.0f;
    constexpr float notices = 1.0f;
    constexpr float cast = 2.0f;
    constexpr float reach = 4.0f;
    constexpr int enough = 2;
    float const arrives = std::max(yards - reach, 0.0f) / RUN_SPEED;
    return nearer < enough && seenSeconds >= notices && seenSeconds + arrives + cast < fuse;
}

inline std::vector<Task> Tasks(SideState const& state, Field const& field, Rules const& rules, Gatherings& gatherings)
{
    return Detail::Planner(state, field, rules, gatherings).Run();
}
}  // namespace BgSide::Strand

#endif
