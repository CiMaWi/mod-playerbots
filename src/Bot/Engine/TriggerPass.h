/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRIGGERPASS_H
#define PLAYERBOTS_TRIGGERPASS_H

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// Logic cost LG14: the trigger pass of Engine::ProcessTriggers, header-only and free of the player so
// engine-push-selftest checks the code the engine runs. One pass over a list of trigger nodes:
// - the check: every node in node order; a node without a trigger asks for it (each pass until it has one); a chat
//   command node is skipped while no chat command is pending; a trigger that already fired under an earlier node is
//   not checked again, one that did not fire is (under every node that has it);
// - the pushes: every node whose trigger fired pushes its handlers with that event, in NODE order (a trigger under
//   several nodes pushes under each of them, at each node's place), never in the order the triggers fired;
// - the resets: Reset() of every node's trigger in node order, chat command nodes skipped while none is pending.
// Kept between passes: the nodes that are no chat command (the walk while none is pending: the skipped nodes did
// nothing) and the nodes whose trigger overrides Reset() (the only Reset() calls that do something: the base one is
// empty), made again once a node got its trigger. The fired triggers go into a reused vector instead of a map.
namespace TriggerPass
{
// The nodes one list's pass walks; its owner clears them whenever the list changes
struct Lists
{
    bool made = false;
    std::size_t size = 0;
    // The nodes that are not chat commands (nodes still without a trigger included), in node order
    std::vector<std::uint32_t> plain;
    // The nodes whose trigger overrides Reset(), in node order
    std::vector<std::uint32_t> resets;

    void Clear()
    {
        made = false;
        size = 0;
        plain.clear();
        resets.clear();
    }
};

template <class TriggerType, class EventType>
using Fired = std::vector<std::pair<TriggerType, EventType>>;

// The event a trigger fired with in this pass, or null
template <class TriggerType, class EventType>
EventType const* FiredEvent(Fired<TriggerType, EventType> const& fired, TriggerType trigger)
{
    for (std::pair<TriggerType, EventType> const& entry : fired)
    {
        if (entry.first == trigger)
            return &entry.second;
    }
    return nullptr;
}

template <class Ops>
void Make(Ops& ops, Lists& lists)
{
    std::size_t const count = ops.Count();
    lists.plain.clear();
    lists.resets.clear();
    for (std::size_t index = 0; index < count; ++index)
    {
        typename Ops::TriggerType const trigger = ops.HasNode(index) ? ops.TriggerOf(index) : nullptr;
        if (!trigger || !ops.IsChat(index))
            lists.plain.push_back(static_cast<std::uint32_t>(index));
        if (trigger && ops.OverridesReset(trigger))
            lists.resets.push_back(static_cast<std::uint32_t>(index));
    }
    lists.made = true;
    lists.size = count;
}

// Ops gives the list and the trigger calls:
//   TriggerType, EventType; std::size_t Count(); bool HasNode(i); TriggerType TriggerOf(i) (null: none yet);
//   TriggerType Resolve(i) (asks the context for the node's trigger and sets it, null when there is none);
//   bool IsChat(i) (the node's chat command flag); bool OverridesReset(trigger);
//   bool Check(i, trigger, EventType& event) (the interval and minimal tests, the check and what follows a fire:
//   true when it fired); void Push(i, EventType const& event); void Reset(trigger)
template <class Ops>
void Run(Ops& ops, Lists& lists, Fired<typename Ops::TriggerType, typename Ops::EventType>& fired, bool skipChat)
{
    using TriggerType = typename Ops::TriggerType;
    using EventType = typename Ops::EventType;

    std::size_t const count = ops.Count();
    if (lists.made && lists.size != count)
        lists.Clear();

    fired.clear();
    bool resolved = false;
    auto const checkNode = [&](std::size_t index)
    {
        if (!ops.HasNode(index))
            return;

        TriggerType trigger = ops.TriggerOf(index);
        if (!trigger)
        {
            trigger = ops.Resolve(index);
            resolved = resolved || trigger != nullptr;
        }

        if (!trigger)
            return;

        if (skipChat && ops.IsChat(index))
            return;

        if (FiredEvent(fired, trigger))
            return;

        EventType event;
        if (ops.Check(index, trigger, event))
            fired.emplace_back(trigger, std::move(event));
    };

    if (skipChat && lists.made)
    {
        for (std::uint32_t const index : lists.plain)
            checkNode(index);
    }
    else
    {
        for (std::size_t index = 0; index < count; ++index)
            checkNode(index);
    }

    if (!lists.made || resolved)
        Make(ops, lists);

    if (!fired.empty())
    {
        // Node order. While no chat command is pending no chat command trigger fired (each node of such a trigger
        // was skipped above), so the walk without them pushes the same
        auto const pushNode = [&](std::size_t index)
        {
            if (!ops.HasNode(index))
                return;

            TriggerType const trigger = ops.TriggerOf(index);
            if (!trigger)
                return;

            if (EventType const* event = FiredEvent(fired, trigger))
                ops.Push(index, *event);
        };

        if (skipChat)
        {
            for (std::uint32_t const index : lists.plain)
                pushNode(index);
        }
        else
        {
            for (std::size_t index = 0; index < count; ++index)
                pushNode(index);
        }
    }

    // One call per node, as before (twice for a trigger under two nodes); only the overriding ones do something
    for (std::uint32_t const index : lists.resets)
    {
        if (skipChat && ops.IsChat(index))
            continue;

        ops.Reset(ops.TriggerOf(index));
    }
}
}  // namespace TriggerPass

#endif
