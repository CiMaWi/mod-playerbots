/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ISLERULES_H
#define PLAYERBOTS_ISLERULES_H

#include <algorithm>
#include <array>
#include <span>

#include "SideTasks.h"

// What a side of Isle of Conquest does on foot, from what every player's map shows. Free of game types
// (tests/bg-isle-selftest.cpp). A keep opens only to engines, so most of the side goes for one place that gives them
// and stays with them; one that is let in goes for the banner and the commander.
namespace BgSide::Isle
{
// The core's ICNodePointType come first
constexpr PlaceId NODES = 7;
constexpr PlaceId BOSS = 7;
constexpr PlaceId GATE = 8;       // before their gate, where our engines stand
constexpr PlaceId OUR_KEEP = 9;   // before our commander
constexpr PlaceId OUR_WALL = 10;  // the guns that look at their engines
constexpr PlaceId THEIR_ENGINE = 11;

// A portal out of a keep: where it is taken, and the yards on foot from where it leads to the places in PORTAL_GOALS
constexpr std::array<Point, 5> PORTAL_GOALS = {Point{1269.5f, -400.8f}, Point{251.0f, -1159.3f}, Point{726.4f, -360.2f},
                                               Point{807.8f, -1000.1f}, Point{776.2f, -804.3f}};
struct WayOut
{
    Point At;
    std::array<float, PORTAL_GOALS.size()> Yards = {};
};

// The one with the shortest way to the goal, which is seldom the nearest one: two lead out at the side of the keep and
// round it. Yards are the walking mesh's; for a goal elsewhere the place nearest to it stands
inline size_t BestWayOut(std::span<WayOut const> ways, Point const& from, Point const& goal)
{
    auto const place = std::ranges::min_element(PORTAL_GOALS, {}, [&](Point const& at) { return Straight(at, goal); });
    size_t const number = static_cast<size_t>(place - PORTAL_GOALS.begin());
    auto const best = std::ranges::min_element(
        ways, {}, [&](WayOut const& way) { return Straight(from, way.At) + way.Yards[number]; });
    return static_cast<size_t>(best - ways.begin());
}

struct Node
{
    PlaceId Id = NO_PLACE;
    Point At;
    Side Owner = Side::Nobody;    // who had it before the assault that runs
    Side Assault = Side::Nobody;  // whose time is running here
    uint32_t TurnsAtMs = 0;
    Point Park = {};  // where its engines stand
    int Waiting = 0;  // of our engines there, without a driver
};

struct Field
{
    std::vector<Node> Engines;  // the places that give engines, the one we want most first
    Node Supply;                // the one that makes engines hit harder, on our own side
    Node Air;                   // the hangar
    Node TheirKeep;
    Node OurKeep;
    std::optional<Point> TheirBoss;
    std::optional<Point> OurBoss;
    Point BeforeTheirGate;
    std::optional<Point> Lead;       // of our engines with a driver the one nearest to their gate
    std::optional<Point> Guns;       // of ours nearest to an enemy engine that stands before our keep
    std::optional<Point> TheirLead;  // of their engines with a driver the one nearest to our gate
    bool TheirsIsOpen = false;
    uint32_t TheirsOpenForMs = 0;
    bool OursIsOpen = false;
};

struct Rules
{
    int SupplyHands = 2;
    int AirHands = 5;
    int SecondHands = 10;     // for the other place with engines, until the first is ours
    float SecondFoes = 0.0f;  // so many enemies there for one of them and they leave it; 0: never
    int HoldHands = 8;        // until a place turns
    int QuietGuards = 2;      // at an engine place of ours
    int CrewHands = 4;        // sent to waiting engines of one place at a time
    int Gunners = 3;
    int Hunters = 6;  // go for their engine on its way to our gate or before it; 0: nobody
    int WatchHands = 4;         // at our keep, once a gate is broken
    int Healers = 4;            // with those who go for the commander
    float BossShare = 0.4f;     // of the side, before their open gate, then it goes in
    bool PlaceOnTheWay = true;  // when that hangs and no place near the way is ours, some take one first
};

namespace Detail
{
constexpr float WORTH_KEEP = 85.0f;
constexpr float WORTH_PLACE_ON_THE_WAY = 78.0f;
constexpr float WORTH_BOSS = 75.0f;
constexpr float WORTH_HOLD = 65.0f;
constexpr float WORTH_FIRST = 60.0f;
constexpr float WORTH_BACK = 58.0f;
constexpr float WORTH_HUNT = 57.5f;
constexpr float WORTH_GUNS = 57.0f;
constexpr float WORTH_CREW = 56.0f;
constexpr float WORTH_GUARD = 55.0f;
constexpr float WORTH_SUPPLY = 52.0f;
constexpr float WORTH_SECOND = 45.0f;
constexpr float WORTH_AIR = 42.0f;
constexpr float WORTH_GATE = 40.0f;
constexpr float NEAR_GATE = 100.0f;

class Planner
{
public:
    Planner(SideState const& state, Field const& field, Rules const& rules)
        : _state(state),
          _field(field),
          _rules(rules),
          _hands(static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(),
                                                [](Member const& member) { return !member.Led; })))
    {
    }

    std::vector<Task> Run()
    {
        if (!_hands)
            return {};

        KeepOurs();
        bool haveEngines = false;
        for (Node const& node : _field.Engines)
            haveEngines |= node.Owner == Side::Us && node.Assault != Side::Them;

        for (size_t i = 0; i < _field.Engines.size(); ++i)
            AddEngines(_field.Engines[i], i == 0, haveEngines);

        AddCrews();
        AddSmall(_field.Supply, _rules.SupplyHands, WORTH_SUPPLY);
        AddSmall(_field.Air, _rules.AirHands, WORTH_AIR);
        if (_field.TheirsIsOpen)
            GoIn();
        else if (haveEngines || std::ranges::any_of(_field.Engines, ComesToUs))
            Add(TaskKind::Escort, GATE, CompanyAt(), Free(), 1, WORTH_GATE);

        return std::move(_tasks);
    }

private:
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

    int Foes(Point const& at) const { return _state.Enemies(at).Number; }

    Task& Add(TaskKind kind, PlaceId place, Point const& at, int wanted, int least, float worth)
    {
        Task task;
        task.Key.Kind = kind;
        task.Key.Place = place;
        task.At = at;
        task.Wanted = static_cast<uint8_t>(std::clamp(wanted, 1, _hands));
        task.Least = static_cast<uint8_t>(std::clamp<int>(least, 1, task.Wanted));
        task.Worth = worth;
        task.End = TaskEnd::Turned;
        _tasks.push_back(std::move(task));
        return _tasks.back();
    }

    void KeepOurs()
    {
        // The time to stop engines is before the gate falls
        if (_field.Guns && !_field.OursIsOpen)
            Add(TaskKind::Guard, OUR_WALL, *_field.Guns, Share(_rules.Gunners), 1, WORTH_GUNS);

        // More than a few with it, and the group would only fall there
        int const hunters = Share(_rules.Hunters);
        if (_field.TheirLead && !_field.OursIsOpen && hunters && Foes(*_field.TheirLead) <= hunters)
        {
            Task& hunt = Add(TaskKind::HuntEngine, THEIR_ENGINE, *_field.TheirLead, hunters, 1, WORTH_HUNT);
            hunt.Together = true;
        }

        // Whole gates keep both sides out
        if (!_field.OurBoss || !_field.OursIsOpen)
            return;

        int const foes = std::max(Foes(*_field.OurBoss), Foes(_field.OurKeep.At));
        int const watch = Share(_rules.WatchHands);
        // Whoever stands before our commander ends the match, so half the side may go home for him
        int const wanted = std::clamp(foes + 2, watch, std::max(_hands / 2, watch));
        Task& task = Add(foes ? TaskKind::Relieve : TaskKind::Guard, OUR_KEEP, *_field.OurBoss, wanted, 1, WORTH_KEEP);
        task.End = TaskEnd::Relieved;
        if (_field.OurKeep.Owner != Side::Us || _field.OurKeep.Assault == Side::Them)
            Add(TaskKind::Relieve, _field.OurKeep.Id, _field.OurKeep.At, watch, 1, WORTH_KEEP);
    }

    // Most of the side for the first, until one of them is ours
    void AddEngines(Node const& node, bool isFirst, bool haveEngines)
    {
        if (node.Assault == Side::Us)
        {
            Hold(node);
            return;
        }

        bool const isOurs = node.Owner == Side::Us;
        if (isOurs && node.Assault != Side::Them)
        {
            Add(TaskKind::Guard, node.Id, node.At,
                std::max(Share(_rules.QuietGuards), std::min(Foes(node.At) + 1, _hands / 4)), 1, WORTH_GUARD);
            return;
        }

        int const helpers = Share(_rules.SupplyHands) + Share(_rules.AirHands) + Share(_rules.SecondHands);
        int const most = std::max(_hands - helpers, 1);
        if (isOurs)
        {
            int const hands = std::max(Share(_rules.HoldHands), Foes(node.At) + 1);
            if (hands <= std::max(haveEngines ? _hands / 3 : most, 1))
            {
                // The only one is worth what the first was
                int const wanted = isFirst && !haveEngines ? most : hands;
                Add(TaskKind::Relieve, node.Id, node.At, wanted, 1, WORTH_BACK).EndsAtMs = node.TurnsAtMs;
            }
            else
                _isFirstLost = isFirst;

            return;
        }

        bool const takesMost = (isFirst || _isFirstLost) && !haveEngines;
        if (!takesMost && _rules.SecondFoes > 0.0f &&
            static_cast<float>(Foes(node.At)) > _rules.SecondFoes * static_cast<float>(Share(_rules.SecondHands)))
            return;

        Task& task = Add(TaskKind::Take, node.Id, node.At, takesMost ? most : Share(_rules.SecondHands), 1,
                         takesMost ? WORTH_FIRST : WORTH_SECOND);
        task.End = TaskEnd::Assaulted;
        task.Together = true;
    }

    static bool ComesToUs(Node const& node) { return node.Assault == Side::Us; }

    // Before their gate nobody lives long alone, and an engine alone neither: they go at the engine's pace, and wait
    // where it is built
    Point CompanyAt() const
    {
        if (_field.Lead)
            return *_field.Lead;

        for (Node const& node : _field.Engines)
        {
            if (node.Owner == Side::Us && node.Assault != Side::Them)
                return node.Waiting ? node.Park : node.At;
        }

        for (Node const& node : _field.Engines)
        {
            if (ComesToUs(node))
                return node.At;
        }

        return _field.BeforeTheirGate;
    }

    // Who drives keeps that task; with their gate open nobody needs an engine
    void AddCrews()
    {
        if (_field.TheirsIsOpen)
            return;

        for (Node const& node : _field.Engines)
        {
            TaskKey key;
            key.Kind = TaskKind::Crew;
            key.Place = node.Id;
            int const drivers =
                static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(), [&](Member const& member)
                                               { return member.Alive && member.Drives && member.Holds == key; }));
            if (int const hands = drivers + std::min(node.Waiting, Share(_rules.CrewHands)))
                Add(TaskKind::Crew, node.Id, node.Park, hands, 1, WORTH_CREW);
        }
    }

    void Hold(Node const& node)
    {
        int const usual = Share(_rules.HoldHands);
        Add(TaskKind::HoldAssault, node.Id, node.At, std::clamp(Foes(node.At) + 1, usual, 2 * usual), 1, WORTH_HOLD)
            .EndsAtMs = node.TurnsAtMs;
    }

    void AddSmall(Node const& node, int hands, float worth)
    {
        if (!hands)
            return;

        if (node.Assault == Side::Us)
            Add(TaskKind::HoldAssault, node.Id, node.At, Share(hands), 1, worth).EndsAtMs = node.TurnsAtMs;
        else if (node.Owner != Side::Us || node.Assault == Side::Them)
            Add(TaskKind::Take, node.Id, node.At, Share(hands), 1, worth);
    }

    // The dead come back at the nearest place of ours. With none on the way they return from our own keep one by one,
    // and before the gate there are never enough to go in
    void TakePlaceOnTheWay()
    {
        std::vector<Node const*> nodes = {&_field.Air};
        for (Node const& node : _field.Engines)
            nodes.push_back(&node);

        if (std::ranges::any_of(
                nodes, [](Node const* node) { return node->Owner == Side::Us && node->Assault != Side::Them; }))
            return;

        auto const holders = [&](Node const* node)
        {
            return std::ranges::count_if(
                _state.Members, [&](Member const& member)
                { return member.Alive && !member.Led && member.Holds && member.Holds->Place == node->Id; });
        };
        // Nobody sees the watch of a place far off, so the first enemy at theirs must not send them to the next one
        constexpr int clearlyFewer = 5;
        Node const* const held = *std::ranges::max_element(nodes, {}, holders);
        Task* best = nullptr;
        int bestFoes = 0;
        Point at;
        for (Node const* node : nodes)
        {
            auto const task =
                std::ranges::find_if(_tasks, [&](Task const& other) { return other.Key.Place == node->Id; });
            if (task == _tasks.end())
                continue;

            // One whose time runs for us needs only to be held
            int const foes = ComesToUs(*node)                ? -1 - clearlyFewer
                             : node == held && holders(node) ? Foes(node->At) - clearlyFewer
                                                             : Foes(node->At);
            if (!best || foes < bestFoes)
            {
                best = &*task;
                bestFoes = foes;
                at = node->At;
            }
        }

        if (!best)
            return;

        int const usual = Share(_rules.SecondHands);
        best->Wanted = static_cast<uint8_t>(std::clamp(Foes(at) + 2, usual, std::max(usual, _hands / 2)));
        best->Worth = WORTH_PLACE_ON_THE_WAY;
    }

    void GoIn()
    {
        int const needed = std::max(1, static_cast<int>(static_cast<float>(_hands) * _rules.BossShare));
        auto const countNear = [&](Point const& at, float yards)
        {
            return static_cast<int>(std::count_if(_state.Members.begin(), _state.Members.end(),
                                                  [&](Member const& member)
                                                  { return member.Alive && Straight(member.At, at) <= yards; }));
        };
        int const inside = countNear(_field.TheirKeep.At, NEAR_GATE);
        int const gathered = countNear(_field.BeforeTheirGate, NEAR_GATE) + inside;
        bool const goesIn = gathered >= needed || 2 * inside >= needed;
        // A side that sets off together is there sooner, and a detour would only cost it the start
        constexpr uint32_t hangsAfterMs = 150 * 1000;
        if (!goesIn && _rules.PlaceOnTheWay && _field.TheirsOpenForMs >= hangsAfterMs)
            TakePlaceOnTheWay();

        // The banner inside gives the graveyard there: then the dead come back beside their commander
        bool const bannerFirst =
            _field.TheirKeep.Owner != Side::Us && _field.TheirKeep.Assault != Side::Us && inside < needed;
        Point const at = !goesIn || !_field.TheirBoss ? _field.BeforeTheirGate
                         : bannerFirst                ? _field.TheirKeep.At
                                                      : *_field.TheirBoss;
        PlaceId const place = !goesIn || !_field.TheirBoss ? GATE : bannerFirst ? _field.TheirKeep.Id : BOSS;
        Task& task = Add(TaskKind::BossGroup, place, at, _hands, 1, WORTH_BOSS);
        task.Together = true;
        task.Fits.push_back({ABILITY_STURDY, ABILITY_HEALER});
        task.Fits.insert(task.Fits.end(), Share(_rules.Healers), Fit{ABILITY_HEALER, 0});
    }

    SideState const& _state;
    Field const& _field;
    Rules const& _rules;
    int const _hands;
    bool _isFirstLost = false;  // to more than we can send back
    std::vector<Task> _tasks;
};
}  // namespace Detail

inline std::vector<Task> Tasks(SideState const& state, Field const& field, Rules const& rules = {})
{
    return Detail::Planner(state, field, rules).Run();
}
}  // namespace BgSide::Isle

#endif
