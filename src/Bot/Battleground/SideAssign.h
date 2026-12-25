/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDEASSIGN_H
#define PLAYERBOTS_SIDEASSIGN_H

#include "SideTypes.h"

// Who takes which task. People fill what they are doing anyway; a bot keeps what it holds, and only an open slot moves
// others, so a goal changes when something happened and not from one pass to the next.
namespace BgSide
{
constexpr float KEEPS_BY = 150.0f;  // yards by which another must be better placed to take over
constexpr float LACKS_ABILITY = 100.0f;
constexpr float UNFIT = 400.0f;
constexpr float NEEDED_ELSEWHERE = 50.0f;
constexpr int NO_TASK = -1;
constexpr int LEAST_AT_ONE_TIME = 3;  // open slots of a group from which on its hands are chosen as one
constexpr float LATE_COUNTS = 0.25f;  // a second later for the whole group against one between its first and its last

namespace Detail
{
inline bool AboutPlace(TaskKind kind)
{
    return kind == TaskKind::Guard || kind == TaskKind::Relieve || kind == TaskKind::Take ||
           kind == TaskKind::HoldAssault;
}

// The same work going on under another name: a taken place is held, then guarded
inline bool Continues(TaskKey const& held, TaskKey const& next)
{
    if (held == next)
        return true;
    if (held.AboutFlag != next.AboutFlag)
        return false;
    if (held.AboutFlag)
    {
        auto const forFlag = [](TaskKind kind)
        { return kind == TaskKind::Take || kind == TaskKind::Escort || kind == TaskKind::Carry; };
        auto const atHome = [](TaskKind kind)
        { return kind == TaskKind::Guard || kind == TaskKind::Relieve || kind == TaskKind::Recover; };
        return held.FlagOf == next.FlagOf &&
               ((forFlag(held.Kind) && forFlag(next.Kind)) || (atHome(held.Kind) && atHome(next.Kind)));
    }
    return held.Place == next.Place && held.Place != NO_PLACE && AboutPlace(held.Kind) && AboutPlace(next.Kind);
}

class Assigner
{
public:
    Assigner(SideState const& state, std::vector<Task> const& tasks)
        : _state(state),
          _tasks(tasks),
          _given(state.Members.size(), NO_TASK),
          _fresh(state.Members.size(), false),
          _filled(tasks.size(), 0)
    {
    }

    std::vector<int> Run()
    {
        PlaceCarriers();
        // Before the people: one who stands beside an engine does not take it from its driver
        PlaceDrivers();
        PlaceHumans();
        KeepHolders();
        FillOpen();
        SwapFresh();
        return std::move(_given);
    }

private:
    bool IsFreeBot(size_t member) const
    {
        return _given[member] == NO_TASK && !_state.Members[member].Human && !_state.Members[member].Led;
    }

    // A player's own bots stay with that player until the player sends them somewhere; to come along they need no order
    static bool Heeds(Member const& member, Task const& task)
    {
        return !member.Human && (!member.Led || (task.Asker != NO_MEMBER && task.Asker == member.Leader &&
                                                 task.Key.Kind != TaskKind::Escort));
    }

    void Give(size_t member, size_t task)
    {
        _given[member] = static_cast<int>(task);
        ++_filled[task];
    }

    void PlaceCarriers()
    {
        for (size_t t = 0; t < _tasks.size(); ++t)
        {
            if (_tasks[t].Key.Kind != TaskKind::Carry)
                continue;
            for (Flag const& flag : _state.Flags)
                for (size_t m = 0; m < _state.Members.size(); ++m)
                    if (flag.CarriedBy == Side::Us && flag.Owner == _tasks[t].Key.FlagOf &&
                        _state.Members[m].Id == flag.Carrier)
                        Give(m, t);
            _filled[t] = std::max<int>(_filled[t], _tasks[t].Wanted);  // nobody can be sent to carry
        }
    }

    // A person counts for the task that fits what they do; nobody hands it to them. Nor are they the bots they ask for.
    // Their own bots that keep a place with them count as hands there and hold no task
    void PlaceHumans()
    {
        for (size_t m = 0; m < _state.Members.size(); ++m)
        {
            Member const& member = _state.Members[m];
            if ((!member.Human && !member.Led) || !member.Alive || _given[m] != NO_TASK)
                continue;
            for (size_t t = 0; t < _tasks.size(); ++t)
            {
                if (_tasks[t].Asker != NO_MEMBER)
                    continue;

                bool const there = !member.Passing && Straight(member.At, _tasks[t].At) <= AT_PLACE;
                bool const onTheWay = member.Heading != NO_PLACE && member.Heading == _tasks[t].Key.Place;
                if (member.Led && !KeepsWithItsPlayer(member, _tasks[t]))
                    continue;

                if (_filled[t] < _tasks[t].Wanted && (there || onTheWay))
                {
                    if (member.Human)
                        Give(m, t);
                    else
                        ++_filled[t];
                    break;
                }
            }
        }
    }

    // The player stays there too, and has not sent this one elsewhere
    bool KeepsWithItsPlayer(Member const& member, Task const& task) const
    {
        TaskKind const kind = task.Key.Kind;
        if (kind != TaskKind::Guard && kind != TaskKind::Relieve && kind != TaskKind::HoldAssault)
            return false;

        if (std::any_of(_tasks.begin(), _tasks.end(),
                        [&](Task const& other) {
                            return other.Asker == member.Leader && other.Key.Kind != TaskKind::Escort &&
                                   member.Holds == other.Key;
                        }))
            return false;

        return std::any_of(_state.Members.begin(), _state.Members.end(),
                           [&](Member const& player) {
                               return player.Id == member.Leader && player.Alive && !player.Passing &&
                                      Straight(player.At, task.At) <= AT_PLACE;
                           });
    }

    // Who drives an engine keeps it: walkers with the same task stand nearer to where the engines wait
    void PlaceDrivers()
    {
        for (size_t m = 0; m < _state.Members.size(); ++m)
        {
            if (!IsFreeBot(m) || !_state.Members[m].Alive || !_state.Members[m].Drives || !_state.Members[m].Holds)
                continue;

            for (size_t t = 0; t < _tasks.size(); ++t)
            {
                if (_tasks[t].Key.Kind == TaskKind::Crew && _tasks[t].Key == *_state.Members[m].Holds &&
                    _filled[t] < _tasks[t].Wanted)
                {
                    Give(m, t);
                    break;
                }
            }
        }
    }

    bool Can(size_t member, size_t task) const
    {
        return (_state.Members[member].Abilities & _tasks[task].Needs) == _tasks[task].Needs;
    }

    bool IsDriver(size_t member) const
    {
        return _given[member] != NO_TASK && _state.Members[member].Drives &&
               _tasks[_given[member]].Key.Kind == TaskKind::Crew;
    }

    float Cost(size_t m, size_t t) const
    {
        Member const& member = _state.Members[m];
        return SecondsTo(_state, member, _tasks[t].At) * member.Speed;
    }

    static float Misfit(Member const& member, Fit const& fit)
    {
        return (fit.Wanted && !(member.Abilities & fit.Wanted) ? LACKS_ABILITY : 0.0f) +
               (member.Abilities & fit.Unwanted ? UNFIT : 0.0f);
    }

    // What the next hand of a task should bring: the first of its fits that no one there has
    Fit Lacking(size_t t) const
    {
        std::vector<bool> used(_state.Members.size(), false);
        for (Fit const& fit : _tasks[t].Fits)
        {
            bool met = false;
            for (size_t m = 0; m < _state.Members.size() && !met; ++m)
                if (!used[m] && _given[m] == static_cast<int>(t) && Misfit(_state.Members[m], fit) <= 0.0f)
                    used[m] = met = true;
            if (!met)
                return fit;
        }
        return {};
    }

    void KeepHolders()
    {
        std::vector<std::vector<size_t>> holders(_tasks.size());
        for (size_t m = 0; m < _state.Members.size(); ++m)
        {
            if (_given[m] != NO_TASK || !_state.Members[m].Holds)
                continue;
            int kept = NO_TASK;
            for (size_t t = 0; t < _tasks.size(); ++t)
            {
                if (_tasks[t].Key.Kind == TaskKind::Carry || !Can(m, t) || !Heeds(_state.Members[m], _tasks[t]))
                    continue;
                if (_tasks[t].Key == *_state.Members[m].Holds)
                {
                    kept = static_cast<int>(t);
                    break;
                }
                if (kept == NO_TASK && Continues(*_state.Members[m].Holds, _tasks[t].Key))
                    kept = static_cast<int>(t);
            }
            if (kept != NO_TASK)
                holders[kept].push_back(m);
        }

        std::vector<size_t> open;
        for (size_t t = 0; t < _tasks.size(); ++t)
            if (_filled[t] + static_cast<int>(holders[t].size()) < _tasks[t].Wanted)
                open.push_back(t);

        for (size_t t = 0; t < _tasks.size(); ++t)
        {
            int const room = std::max(0, _tasks[t].Wanted - _filled[t]);
            std::vector<size_t>& mine = holders[t];
            // Too many hold it: those go who are needed nearby
            if (static_cast<int>(mine.size()) > room)
            {
                std::vector<std::pair<float, size_t>> order;
                for (size_t const m : mine)
                {
                    float elsewhere = open.empty() ? 0.0f : std::numeric_limits<float>::max();
                    for (size_t const other : open)
                        elsewhere = std::min(elsewhere, Cost(m, other));
                    float const misfit =
                        _tasks[t].Fits.empty() ? 0.0f : Misfit(_state.Members[m], _tasks[t].Fits.front());
                    order.emplace_back(Cost(m, t) + misfit - elsewhere, m);
                }
                std::sort(order.begin(), order.end());
                mine.clear();
                for (int i = 0; i < room; ++i)
                    mine.push_back(order[i].second);
            }
            for (size_t const m : mine)
                Give(m, t);
        }
    }

    // The bot of one task (NO_TASK: of those without) that costs least for another
    int Cheapest(size_t task, int from, Fit const& fit, uint16_t asked) const
    {
        int best = NO_TASK;
        float bestCost = std::numeric_limits<float>::max();
        for (size_t m = 0; m < _state.Members.size(); ++m)
        {
            Member const& member = _state.Members[m];
            if (_given[m] != from || !Heeds(member, _tasks[task]) || IsDriver(m) || !Can(m, task))
                continue;
            float const cost = Cost(m, task) + Misfit(member, fit) +
                               (!fit.Wanted && (member.Abilities & asked) ? NEEDED_ELSEWHERE : 0.0f);
            if (cost < bestCost)
            {
                bestCost = cost;
                best = static_cast<int>(m);
            }
        }
        return best;
    }

    // The open slots of a group go to those of the free who arrive closest to each other. Nobody is taken from another
    // task for it, and with too few free the nearest go as ever.
    void FillAtOneTime(size_t t)
    {
        int const open = _tasks[t].Wanted - _filled[t];
        if (!_tasks[t].AtOneTime || open < LEAST_AT_ONE_TIME)
            return;

        std::vector<std::pair<float, size_t>> free;
        for (size_t m = 0; m < _state.Members.size(); ++m)
            if (_given[m] == NO_TASK && Heeds(_state.Members[m], _tasks[t]) && Can(m, t))
                free.emplace_back(SecondsTo(_state, _state.Members[m], _tasks[t].At), m);
        size_t const size = static_cast<size_t>(open);
        if (free.size() <= size)
            return;

        std::sort(free.begin(), free.end());
        Fit const fit = Lacking(t);
        size_t best = 0;
        float bestCost = std::numeric_limits<float>::max();
        for (size_t first = 0; first + size <= free.size(); ++first)
        {
            float const last = free[first + size - 1].first;
            float misfit = std::numeric_limits<float>::max();
            for (size_t i = first; i < first + size; ++i)
                misfit = std::min(misfit, Misfit(_state.Members[free[i].second], fit));
            float const cost = last - free[first].first + LATE_COUNTS * last + misfit / RUN_SPEED;
            if (cost < bestCost)
            {
                bestCost = cost;
                best = first;
            }
        }
        for (size_t i = best; i < best + size; ++i)
        {
            Give(free[i].second, t);
            _fresh[free[i].second] = true;
        }
    }

    void FillOpen()
    {
        for (size_t t = 0; t < _tasks.size(); ++t)
        {
            uint16_t asked = 0;  // by the open tasks that come after this one
            for (size_t later = t + 1; later < _tasks.size(); ++later)
                if (_filled[later] < _tasks[later].Wanted)
                    for (Fit const& fit : _tasks[later].Fits)
                        asked |= fit.Wanted;
            FillAtOneTime(t);
            while (_filled[t] < _tasks[t].Wanted)
            {
                Fit const fit = Lacking(t);
                int best = Cheapest(t, NO_TASK, fit, asked);
                // Nobody is free: the least worthy task gives one up
                for (size_t from = _tasks.size(); best == NO_TASK && from-- > t + 1;)
                    if (_tasks[from].Worth < _tasks[t].Worth && _tasks[from].Key.Kind != TaskKind::Carry)
                        best = Cheapest(t, static_cast<int>(from), fit, asked);
                if (best == NO_TASK)
                    break;
                if (_given[best] != NO_TASK)
                    --_filled[_given[best]];
                Give(best, t);
                _fresh[best] = true;
            }
        }

        // More hands than slots (a person does something of their own): they join the last task that takes any number
        for (size_t m = 0; m < _state.Members.size(); ++m)
            for (size_t t = _tasks.size(); t-- > 0 && IsFreeBot(m);)
                if (_tasks[t].Key.Kind != TaskKind::Carry && Can(m, t))
                    Give(m, t);
    }

    float Fitted(size_t m, size_t t) const
    {
        Fit const fit = _tasks[t].Fits.empty() ? Fit() : _tasks[t].Fits.front();
        return Cost(m, t) + Misfit(_state.Members[m], fit);
    }

    // Someone new on a task may be far away while a holder of another task stands close by: they trade, if it is
    // clearly better for both together
    void SwapFresh()
    {
        for (size_t m = 0; m < _state.Members.size(); ++m)
        {
            // One of a group that was chosen as one stays in it
            if (!_fresh[m] || _tasks[_given[m]].AtOneTime)
                continue;
            size_t const mine = _given[m];
            int best = NO_TASK;
            float bestGain = KEEPS_BY;
            for (size_t other = 0; other < _state.Members.size(); ++other)
            {
                Member const& holder = _state.Members[other];
                if (_fresh[other] || holder.Human || holder.Led || _given[other] == NO_TASK || !holder.Alive ||
                    IsDriver(other))
                    continue;
                size_t const theirs = _given[other];
                if (theirs == mine || _tasks[theirs].Key.Kind == TaskKind::Carry ||
                    _tasks[theirs].Worth >= _tasks[mine].Worth || !Can(m, theirs) || !Can(other, mine) ||
                    !Heeds(_state.Members[m], _tasks[theirs]))
                    continue;
                float const gain = Fitted(m, mine) + Fitted(other, theirs) - Fitted(other, mine) - Fitted(m, theirs);
                if (gain > bestGain)
                {
                    bestGain = gain;
                    best = static_cast<int>(other);
                }
            }
            if (best == NO_TASK)
                continue;
            std::swap(_given[m], _given[best]);
            _fresh[best] = true;
        }
    }

    SideState const& _state;
    std::vector<Task> const& _tasks;
    std::vector<int> _given;
    std::vector<bool> _fresh;  // took its task in this pass
    std::vector<int> _filled;
};
}  // namespace Detail

// For each member the index of its task, or NO_TASK. A person's index says what they are counted for, not what they
// were told.
inline std::vector<int> AssignTasks(SideState const& state, std::vector<Task> const& tasks)
{
    return Detail::Assigner(state, tasks).Run();
}
}  // namespace BgSide

#endif
