/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTGROUPEVENTS_H
#define _PLAYERBOT_QUESTGROUPEVENTS_H

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "QuestGroupRules.h"

// What happened to a questing group that each member writes a row for (WS13b, WS17c): its held stop over, a wait for
// away members, the move on after one. The board keeps one list per group and one cursor per member. Standard library
// only, so tests/quest-group-rules-selftest.cpp runs it
namespace Planner
{
namespace QuestGroupRules
{
enum class EventKind : std::uint8_t
{
    StopOver,  // node: the stop, value: StopEnd's code
    Wait,      // node: the stop waited at, value: the members waited for
    Move       // the plan left the members waited for out
};

struct GroupEvent
{
    std::uint32_t sequence{0};  // from 1 on, in the group's order
    EventKind kind{EventKind::StopOver};
    std::uint32_t node{0};
    std::uint32_t value{0};
    std::vector<std::uint64_t> skips;  // the members that write no row for it (away then)
};

// What a member writes at a take: every stop over since its last one, its newest wait and whether the group moved on
struct EventRows
{
    std::vector<std::pair<std::uint32_t, StopEnd>> stopsOver;  // node and why, oldest first
    std::uint32_t wait{0};
    std::uint32_t waitNode{0};
    bool moved{false};
};

class GroupEvents
{
public:
    // Members read the list at each take of a plan; one that takes none for this many events loses the oldest
    static constexpr std::size_t KEPT = 32;

    std::uint32_t Last() const { return _last; }
    std::size_t Size() const { return _events.size(); }

    // The held stop is over. After a wait (Waited) the next plan leaves the away members out: they write neither that
    // wait nor the move
    void StopOver(std::uint32_t node, StopEnd why, std::vector<std::uint64_t> const& away)
    {
        if (why == StopEnd::Waited)
        {
            Skip(EventKind::Wait, away);
            Skip(EventKind::Move, away);
            for (std::uint64_t const member : away)
                AddTo(_leftOut, member);
        }
        Add(EventKind::StopOver, node, static_cast<std::uint32_t>(why), away);
    }

    // A wait begins: a member away in it writes no wait row, also none of an older wait it has not written yet
    void Wait(std::uint32_t node, std::uint32_t count, std::vector<std::uint64_t> const& away)
    {
        Skip(EventKind::Wait, away);
        Add(EventKind::Wait, node, count, away);
    }

    void Move() { Add(EventKind::Move, 0, 0, std::exchange(_leftOut, {})); }

    // A member's first write: what happened before it came is not its row
    void Came(std::uint64_t member)
    {
        for (EventKind const kind : {EventKind::StopOver, EventKind::Wait, EventKind::Move})
            Skip(kind, {member});
    }

    // A member gone: one that joins again starts clean
    void Gone(std::uint64_t member)
    {
        for (GroupEvent& event : _events)
            std::erase(event.skips, member);
        std::erase(_leftOut, member);
    }

    // The member's rows of the events after `from` up to `to` (Last() as the plan it takes was published)
    EventRows Rows(std::uint64_t member, std::uint32_t from, std::uint32_t to) const
    {
        EventRows rows;
        for (GroupEvent const& event : _events)
        {
            if (event.sequence <= from || event.sequence > to || Holds(event.skips, member))
                continue;
            if (event.kind == EventKind::StopOver)
                rows.stopsOver.emplace_back(event.node, static_cast<StopEnd>(event.value));
            else if (event.kind == EventKind::Wait)
            {
                rows.wait = event.value;
                rows.waitNode = event.node;
            }
            else
                rows.moved = true;
        }
        return rows;
    }

private:
    static bool Holds(std::vector<std::uint64_t> const& members, std::uint64_t member)
    {
        return std::find(members.begin(), members.end(), member) != members.end();
    }
    static void AddTo(std::vector<std::uint64_t>& members, std::uint64_t member)
    {
        if (!Holds(members, member))
            members.push_back(member);
    }

    void Skip(EventKind kind, std::vector<std::uint64_t> const& members)
    {
        for (GroupEvent& event : _events)
            if (event.kind == kind)
                for (std::uint64_t const member : members)
                    AddTo(event.skips, member);
    }

    void Add(EventKind kind, std::uint32_t node, std::uint32_t value, std::vector<std::uint64_t> skips)
    {
        _events.push_back({++_last, kind, node, value, std::move(skips)});
        if (_events.size() <= KEPT)
            return;
        // The oldest that is not the newest of its kind goes: with three kinds there is always one
        auto const newer = [this](GroupEvent const& old)
        {
            return std::any_of(_events.begin(), _events.end(), [&old](GroupEvent const& event)
                               { return event.kind == old.kind && event.sequence > old.sequence; });
        };
        _events.erase(std::find_if(_events.begin(), _events.end(), newer));
    }

    std::vector<GroupEvent> _events;
    std::vector<std::uint64_t> _leftOut;  // the members the next move leaves out
    std::uint32_t _last{0};
};
}  // namespace QuestGroupRules
}  // namespace Planner

#endif
