/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WINTERGRASPRULES_H
#define PLAYERBOTS_WINTERGRASPRULES_H

#include <numeric>
#include <optional>
#include <utility>

#include "SideTasks.h"
#include "WintergraspWays.h"

// What a side of Wintergrasp's war does, from what every player's map shows. Free of game types
// (tests/bg-wintergrasp-selftest.cpp). The relic lies behind three closed lines that only engines open. Engines are
// built at workshops, by those who have earned the rank for it, so the war begins there; then the attackers keep
// company with their engines and the defenders stop them.
namespace BgSide::Wintergrasp
{
constexpr int WORKSHOPS = 4;         // those that change hands: north-east, north-west, south-east, south-west
constexpr int LINES = 3;             // the front gate, the inner wall, the door before the relic
constexpr int TOWERS = 3;            // the attackers', in the south
constexpr PlaceId KEEP = WORKSHOPS;  // where the defenders build
constexpr PlaceId LINE = KEEP + 1;
constexpr PlaceId RELIC = LINE + LINES;
constexpr PlaceId TOWER = RELIC + 1;

struct Workshop
{
    Point At;       // its banner
    Point Builder;  // who builds the engines
    Side Owner = Side::Nobody;
};

struct Line
{
    Point At;
    Point Before;  // where engines stand
    Point Muster;  // where an attack on it gathers, out of its guns' reach
    Point Behind;  // where its defenders wait
    Point Guns;    // on its walls
    int GunsLeft = 0;
    bool Broken = false;
};

struct Tower
{
    Point At;
    bool Broken = false;
    bool Damaged = false;  // everyone's map shows it
};

struct Field
{
    bool Attack = false;
    std::array<Workshop, WORKSHOPS> Workshops;
    Point KeepBuilder;
    std::array<Line, LINES> Lines;
    std::array<Tower, TOWERS> Towers;
    Point Relic;
    int EnginesLeft = 0;              // that we may still build
    std::optional<Point> Lead;        // of our engines with a driver the one nearest to the relic
    std::vector<Point> TheirEngines;  // with a driver, as far as one of us sees them
};

struct Rules
{
    int CrewHands = 6;        // sent to build at a time
    int EnginesTogether = 3;  // of the attackers, that go on from the muster
    int Company = 6;          // that goes on with them
    int Busy = 18;            // enemies at the workshops that leave the gate open
    int QuietGuards = 2;      // at a workshop of ours
    int FarHands = 8;         // for a workshop that is not the nearest to take
    int Gunners = 4;
    int KeepWatch = 4;     // behind the front gate while no enemy shows there
    int RelicGuards = 3;   // once only the last door holds
    int TowerCrews = 2;    // engines the defenders send against the southern towers
    int Healers = 3;       // with the engines
    int TowerWatch = 4;    // at the southern tower that is the next goal of their engines
    int TowerHunters = 6;  // for a southern tower that an engine shoots at or drives to
};

// Where the attackers' gathering for one line stands
struct Gathering
{
    int Line = 0;
    uint32_t SinceMs = 0;          // the first of the engines came to the muster
    uint32_t SetOutMs = 0;         // they went on
    std::vector<MemberId> SetOut;  // those engines
};

// What the attackers remember from one plan to the next
struct Memory
{
    Gathering Muster;

    // An engine that was on its way to the southern towers when it was last seen
    std::optional<Point> Raider;
    uint32_t RaiderMs = 0;
};

namespace Detail
{
constexpr float WORTH_RELIC = 100.0f;
constexpr float WORTH_CREW = 80.0f;
constexpr float WORTH_HUNT = 75.0f;
constexpr float WORTH_GUNS = 70.0f;
constexpr float WORTH_TAKE = 60.0f;
constexpr float WORTH_GUARD = 55.0f;
constexpr float WORTH_FAR = 50.0f;
constexpr float WORTH_LINE = 40.0f;
constexpr float NEAR_LINE = 150.0f;
constexpr float NEAR_MUSTER = 60.0f;
constexpr float NEAR_TOWER = 200.0f;
constexpr float RAID = 600.0f;  // an engine this near to a tower is on its way there

// On the way from the muster to where engines stand. One that comes to the muster from the side passes nearer to the
// goal than the muster is
inline bool IsPast(Point const& at, Point const& muster, Point const& goal)
{
    constexpr float part = 0.6f;
    return Straight(at, goal) < part * Straight(muster, goal);
}

class Planner
{
public:
    Planner(SideState const& state, Field const& field, Rules const& rules, Memory& memory)
        : _state(state),
          _field(field),
          _rules(rules),
          _memory(memory),
          _line(std::ranges::find_if(field.Lines, [](Line const& line) { return !line.Broken; }) - field.Lines.begin()),
          _hands(static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(),
                                                [](Member const& member) { return !member.Led; })))
    {
    }

    std::vector<Task> Run()
    {
        if (!_hands)
            return {};

        // Every hand counts at the relic: one cast ends the war
        if (_line == LINES)
        {
            Add(_field.Attack ? TaskKind::Take : TaskKind::Relieve, RELIC, _field.Relic, _hands, WORTH_RELIC);
            return std::move(_tasks);
        }

        if (_field.Attack)
            RunAttack();
        else
            RunDefence();

        EmployTheRest();
        std::stable_sort(_tasks.begin(), _tasks.end(), [](Task const& a, Task const& b) { return a.Worth > b.Worth; });
        return std::move(_tasks);
    }

private:
    int Foes(Point const& at) const { return _state.Enemies(at).Number; }

    // Numbers are for forty a side
    int Share(int hands) const
    {
        constexpr int full = 40;
        return hands ? std::max(1, (hands * _hands + full / 2) / full) : 0;
    }

    int Free() const
    {
        int free = _hands;
        for (Task const& task : _tasks)
            free -= task.Wanted;

        return std::max(free, 1);
    }

    // Nobody waits: who is left goes where a workshop is to be won, else where most go
    void EmployTheRest()
    {
        int rest = _hands;
        for (Task const& task : _tasks)
            rest -= task.Wanted;

        if (rest <= 0 || _tasks.empty())
            return;

        auto const most = std::ranges::max_element(
            _tasks, {}, [](Task const& task) { return std::pair(task.Key.Kind == TaskKind::Take, task.Wanted); });
        if (!most->Needs)
            most->Wanted = static_cast<uint8_t>(most->Wanted + rest);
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

    // The workshops of one owner, those nearest to a point first
    std::vector<int> WorkshopsOf(bool ours, Point const& from) const
    {
        std::vector<int> numbers;
        for (int number = 0; number < WORKSHOPS; ++number)
            if ((_field.Workshops[number].Owner == Side::Us) == ours)
                numbers.push_back(number);

        std::ranges::stable_sort(numbers, {}, [&](int number) { return Straight(_field.Workshops[number].At, from); });
        return numbers;
    }

    bool DrivesFor(Member const& member, int place) const
    {
        return member.Alive && member.Drives && member.Holds && member.Holds->Kind == TaskKind::Crew &&
               member.Holds->Place == place;
    }

    // Those who may have an engine built and have none. A person may never do it
    int Builders(bool onlyBots) const
    {
        return static_cast<int>(std::ranges::count_if(_state.Members,
                                                      [&](Member const& member)
                                                      {
                                                          return member.Alive && !member.Led && !member.Drives &&
                                                                 !(onlyBots && member.Human) &&
                                                                 (member.Abilities & ABILITY_BUILDS);
                                                      }));
    }

    // The engines that this many of ours can still have built at a time
    int Buildable(int builders) const
    {
        return std::clamp(std::min(builders, _field.EnginesLeft), 0, Share(_rules.CrewHands));
    }

    // Engines are faster than those on foot, and one that comes alone is lost at the gate: they and their company
    // gather before it, but not for long, and who has set out is not called back
    bool Gathers()
    {
        constexpr uint32_t patience = 75000;
        constexpr uint32_t lost = 60000;  // one that is not past by then stands somewhere
        Gathering& muster = _memory.Muster;
        if (muster.Line != static_cast<int>(_line))
        {
            muster = {};
            muster.Line = static_cast<int>(_line);
        }

        Line const& line = _field.Lines[_line];
        auto const isUnderWay = [&](Member const& member)
        {
            return member.Alive && member.Drives &&
                   std::ranges::find(muster.SetOut, member.Id) != muster.SetOut.end() &&
                   !IsPast(member.At, line.Muster, line.Before);
        };
        if (_state.NowMs - muster.SetOutMs < lost && std::ranges::any_of(_state.Members, isUnderWay))
            return false;

        muster.SetOut.clear();
        float const musterYards = Straight(line.Muster, line.Before);
        int engines = 0;
        int company = 0;
        int bots = 0;
        int drivers = 0;
        std::vector<MemberId> gathered;
        for (Member const& member : _state.Members)
        {
            if (!member.Alive)
                continue;

            bots += !member.Human && !member.Led;
            drivers += !member.Human && member.Drives;
            if (Straight(member.At, line.Muster) < NEAR_MUSTER || Straight(member.At, line.Before) < musterYards)
            {
                ++(member.Drives ? engines : company);
                if (member.Drives && !member.Human)
                    gathered.push_back(member.Id);
            }
        }

        if (!engines)
        {
            muster.SinceMs = 0;
            return true;
        }

        if (!muster.SinceMs)
            muster.SinceMs = std::max(_state.NowMs, 1u);

        // Many are strong enough alone, few hold the gate while most fight elsewhere, and none stands still to be
        // broken
        int elsewhere = 0;
        for (Workshop const& workshop : _field.Workshops)
            elsewhere += Foes(workshop.At);

        constexpr int full = 40;
        int const together = std::min(_rules.EnginesTogether, drivers + Buildable(Builders(true)));
        bool const areStrong = company >= _rules.Company * bots / full || engines >= 2 * _rules.EnginesTogether ||
                               elsewhere >= Share(_rules.Busy);
        if ((engines < together || !areStrong) && Foes(line.Muster) <= company &&
            _state.NowMs - muster.SinceMs < patience)
            return true;

        muster.SinceMs = 0;
        muster.SetOutMs = _state.NowMs;
        muster.SetOut = std::move(gathered);
        return false;
    }

    // Drivers keep theirs; the next engines are built at one place. The number of those that drive
    int AddCrews(int buildsAt, int most, Point const& goal)
    {
        std::array<int, KEEP + 1> drivers = {};
        for (int place = 0; place <= KEEP; ++place)
            drivers[place] = static_cast<int>(
                std::ranges::count_if(_state.Members, [&](Member const& member) { return DrivesFor(member, place); }));

        int const all = std::accumulate(drivers.begin(), drivers.end(), 0);
        int const builders = std::clamp(most - all, 0, Buildable(Builders(false)));
        for (int place = 0; place <= KEEP; ++place)
        {
            int const hands = drivers[place] + (place == buildsAt ? builders : 0);
            if (!hands)
                continue;

            Point const& builder = place == KEEP ? _field.KeepBuilder : _field.Workshops[place].Builder;
            Task& crew = Add(TaskKind::Crew, place, builder, hands, WORTH_CREW);
            crew.Needs = ABILITY_BUILDS;
            crew.DriveTo = goal;
            if (_field.Attack && _gathers)
                crew.WaitsAt = _field.Lines[_line].Muster;
        }

        return all;
    }

    // Of the towers that stand, the nearest to a point
    std::optional<int> TowerNear(Point const& at) const
    {
        std::optional<int> nearest;
        for (int number = 0; number < TOWERS; ++number)
            if (!_field.Towers[number].Broken &&
                (!nearest || Straight(at, _field.Towers[number].At) < Straight(at, _field.Towers[*nearest].At)))
                nearest = number;

        return nearest;
    }

    // Without the southern towers the attackers lose a third of their time, and one lone engine breaks them all. It is
    // faster than who comes from the north, so they ride to the tower as soon as it is seen on its way
    void KeepTowers()
    {
        constexpr uint32_t remembered = 45000;
        std::optional<int> raided;
        float yards = RAID;
        bool isSeen = false;
        for (Point const& engine : _field.TheirEngines)
            if (std::optional<int> const tower = TowerNear(engine);
                tower && Straight(engine, _field.Towers[*tower].At) < yards)
            {
                yards = Straight(engine, _field.Towers[*tower].At);
                raided = tower;
                _memory.Raider = engine;
                _memory.RaiderMs = _state.NowMs;
                isSeen = true;
            }

        if (!isSeen && _memory.Raider && _state.NowMs - _memory.RaiderMs < remembered)
            raided = TowerNear(*_memory.Raider);

        if (raided)
            Add(TaskKind::HuntEngine, TOWER + *raided,
                isSeen && yards < NEAR_TOWER ? *_memory.Raider : _field.Towers[*raided].At, Share(_rules.TowerHunters),
                WORTH_HUNT);

        // The next one that they drive to is watched from the start: who is called from a fight comes too late. A
        // person may choose another one
        std::optional<int> next = TowerNear(_field.KeepBuilder);
        for (int number = 0; number < TOWERS; ++number)
            if (_field.Towers[number].Damaged && !_field.Towers[number].Broken)
                next = number;

        if (next && next != raided)
            Add(TaskKind::Guard, TOWER + *next, _field.Towers[*next].At, raided ? 1 : Share(_rules.TowerWatch),
                WORTH_HUNT);
    }

    void RunAttack()
    {
        KeepTowers();
        Line const& line = _field.Lines[_line];
        std::vector<int> const ours = WorkshopsOf(true, _field.Relic);
        // Engines are built where the way of a crew and that of its engine are the shortest together
        auto const wayOver = [&](int number)
        {
            StopId const at = NearestStop(_field.Workshops[number].At);
            return WayYards(false)[NearestStop(_state.Home)][at] + WayYards(true)[at][GATE];
        };
        int const buildsAt = ours.empty() ? NOWHERE : *std::ranges::min_element(ours, {}, wayOver);
        _gathers = Gathers();
        int const engines = AddCrews(buildsAt, _hands, line.Before);
        // More engines than three workshops give have no crews. Before that nobody waits for the first engine: all win
        // the next workshop together
        constexpr size_t enough = 3;
        bool const areEnough = ours.size() >= enough;
        bool const canBuild = _field.EnginesLeft && Builders(true) && buildsAt != NOWHERE;
        bool const isSiege = engines || (canBuild && areEnough);
        for (int const number : ours)
            Add(TaskKind::Guard, number, _field.Workshops[number].At,
                std::max(Share(_rules.QuietGuards), Foes(_field.Workshops[number].At)), WORTH_GUARD);

        // The one next to our start first; its fights also earn the rank to build
        std::vector<int> const theirs = WorkshopsOf(false, _state.Home);
        for (size_t i = 0; i < theirs.size(); ++i)
        {
            Workshop const& workshop = _field.Workshops[theirs[i]];
            int const foes = Foes(workshop.At);
            int const hands = std::max(Share(_rules.FarHands), foes + 1);
            // Whom most of the enemy hold off there, they do not hold off at the gate
            if (isSiege && (foes > Free() / 2 || areEnough))
                continue;

            if (i && !isSiege && !canBuild)
                Add(TaskKind::Take, theirs[i], workshop.At, hands, WORTH_FAR);
            else if (!i)
                Add(TaskKind::Take, theirs[i], workshop.At, isSiege ? std::max(hands, Free() / 2) : Free() * 2 / 3,
                    WORTH_TAKE)
                    .Together = true;
        }

        // Without an engine a closed line is no goal: the rest waits for the next one, or goes to earn the rank
        if (!isSiege && !theirs.empty())
            return;

        // Behind the engines: who stands before them stops their shots
        constexpr float behind = 15.0f;
        bool const isAtWork = _field.Lead && IsPast(*_field.Lead, line.Muster, line.Before);
        Point const at = isSiege && !isAtWork && _gathers ? line.Muster
                         : engines && _field.Lead         ? Point{_field.Lead->X - behind, _field.Lead->Y}
                                                          : line.Before;
        Task& company = Add(TaskKind::Escort, LINE + static_cast<int>(_line), at, Free(), WORTH_LINE);
        company.Fits.assign(_rules.Healers, {ABILITY_HEALER, 0});
    }

    void RunDefence()
    {
        Line const& line = _field.Lines[_line];
        if (std::optional<int> const tower = TowerNear(_field.KeepBuilder))
            AddCrews(KEEP, Share(_rules.TowerCrews), _field.Towers[*tower].At);

        if (_line + 1 == LINES)
            Add(TaskKind::Guard, RELIC, _field.Relic, Share(_rules.RelicGuards), WORTH_GUARD);

        int danger = Foes(line.Before) + Foes(line.Behind);
        Point const* nearest = nullptr;
        for (Point const& engine : _field.TheirEngines)
        {
            danger += Straight(engine, line.At) < NEAR_LINE ? ENGINE_DANGER : 0;
            if (!nearest || Straight(engine, line.At) < Straight(*nearest, line.At))
                nearest = &engine;
        }

        if (nearest)
            Add(TaskKind::HuntEngine, LINE + static_cast<int>(_line), *nearest, std::max(_hands / 3, 2), WORTH_HUNT);

        if (danger && line.GunsLeft)
            Add(TaskKind::Gunner, LINE + static_cast<int>(_line), line.Guns,
                std::min(Share(_rules.Gunners), line.GunsLeft), WORTH_GUNS);

        // While nobody is at the gate the war is about the workshops their engines come from
        int const watch = danger ? std::max(danger, _hands / 3) : Share(_rules.KeepWatch);
        Add(TaskKind::Guard, LINE + static_cast<int>(_line), line.Behind, watch, danger ? WORTH_GUARD : WORTH_LINE);
        std::vector<int> const ours = WorkshopsOf(true, _field.Relic);
        std::vector<int> const theirs = WorkshopsOf(false, _field.Relic);
        for (int const number : ours)
        {
            int const foes = Foes(_field.Workshops[number].At);
            Add(foes ? TaskKind::Relieve : TaskKind::Guard, number, _field.Workshops[number].At,
                std::max(Share(_rules.QuietGuards), foes + 1), WORTH_GUARD);
        }

        if (!theirs.empty())
            Add(TaskKind::Take, theirs.front(), _field.Workshops[theirs.front()].At, Free(), WORTH_LINE).Together =
                true;
    }

    static constexpr int ENGINE_DANGER = 4;
    static constexpr int NOWHERE = -1;

    SideState const& _state;
    Field const& _field;
    Rules const& _rules;
    Memory& _memory;
    bool _gathers = false;
    std::ptrdiff_t const _line;
    int const _hands;
    std::vector<Task> _tasks;
};
}  // namespace Detail

inline std::vector<Task> Tasks(SideState const& state, Field const& field, Memory& memory, Rules const& rules = {})
{
    return Detail::Planner(state, field, rules, memory).Run();
}

// Of the moment alone
inline std::vector<Task> Tasks(SideState const& state, Field const& field, Rules const& rules = {})
{
    Memory memory;
    return Tasks(state, field, memory, rules);
}
}  // namespace BgSide::Wintergrasp

#endif
