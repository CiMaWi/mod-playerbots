/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDEORDERS_H
#define PLAYERBOTS_SIDEORDERS_H

#include "SideTypes.h"

// What persons on the side ask of its bots: "two to the stables". An order is a task like any other, filled first and
// by whoever is nearest and fits, so nobody in particular has to hear it. Free of game types
// (tests/bg-side-selftest.cpp).
namespace BgSide
{
enum class OrderKind : uint8_t
{
    Guard,
    Take,
    Help,
    WithMe,
    Free,  // takes this person's order back
    Count
};

struct Order
{
    MemberId From = NO_MEMBER;
    OrderKind Kind = OrderKind::Free;
    bool Leads = false;  // the raid
    PlaceId Place = NO_PLACE;
    Point At;
    int Number = 1;
    std::optional<float> Height = std::nullopt;  // of At; none for a spot of the map's
};

class OrderBook
{
public:
    // The newest of a person replaces the older one. False: there was nothing to take back
    bool Give(Order const& order, uint32_t nowMs)
    {
        bool const hadOne =
            std::erase_if(_standing, [&](Standing const& standing) { return standing.What.From == order.From; }) > 0;
        if (order.Kind == OrderKind::Free)
            return hadOne;

        _standing.push_back({order, nowMs});
        return true;
    }

    // Before the tasks are handed out: drops what is over and puts the rest above everything else
    void Write(SideState const& state, std::vector<Task>& tasks)
    {
        for (Standing& standing : _standing)
        {
            NamePlace(state, standing.What);
            Watch(state, standing);
        }

        std::erase_if(_standing, [&](Standing const& standing) { return IsOver(state, standing); });
        // Between two people the raid's leader wins, else who is nearer to where the bots are wanted
        std::stable_sort(
            _standing.begin(), _standing.end(), [&](Standing const& a, Standing const& b)
            { return a.What.Leads != b.What.Leads ? a.What.Leads : YardsOf(state, a.What) < YardsOf(state, b.What); });

        int free = FreeBots(state) / 2;
        float worth = WORTH_ORDER;
        for (Standing const& standing : _standing)
        {
            Order const& order = standing.What;
            // Their own bots besides: those are nobody else's
            int const most = free + (order.Kind == OrderKind::WithMe ? 0 : OwnBots(state, order.From));
            int const number = std::min({order.Number, most, order.Kind == OrderKind::WithMe ? MOST_WITH_ONE : most});
            if (number < 1)
                continue;

            free = std::min(free, most - number);
            Task& task = TaskFor(state, order, number, tasks);
            task.Wanted = static_cast<uint8_t>(number);
            task.Asker = order.From;
            task.Least = 1;
            task.Worth = worth;
            worth -= 1.0f;
        }

        // The assignment reads the worthiest first
        std::stable_sort(tasks.begin(), tasks.end(), [](Task const& a, Task const& b) { return a.Worth > b.Worth; });
    }

private:
    static constexpr uint32_t LASTS_MS = 180000;
    static constexpr uint32_t HELPS_MS = 30000;  // at least, when no enemy is known there
    static constexpr int MOST_WITH_ONE = 5;
    static constexpr float WORTH_ORDER = 1000.0f;

    struct Standing
    {
        Order What;
        uint32_t SinceMs = 0;
        bool IsSeen = false;
        bool WasOurs = false;  // the place, since the order
    };

    static Member const* PersonOf(SideState const& state, MemberId id)
    {
        auto const it = std::find_if(state.Members.begin(), state.Members.end(),
                                     [&](Member const& member) { return member.Id == id; });
        return it == state.Members.end() ? nullptr : &*it;
    }

    static float YardsOf(SideState const& state, Order const& order)
    {
        Member const* const person = PersonOf(state, order.From);
        return person ? Straight(person->At, order.At) : std::numeric_limits<float>::max();
    }

    // Who gave it named a spot; when one of the map's places is there, that is meant
    static void NamePlace(SideState const& state, Order& order)
    {
        if (order.Place != NO_PLACE || order.Kind == OrderKind::WithMe)
            return;

        float nearest = AT_PLACE;
        for (std::vector<Place> const* const places : {&state.Places, &state.Named})
        {
            for (Place const& place : *places)
            {
                float const yards = Straight(place.At, order.At);
                if (yards > nearest)
                    continue;

                nearest = yards;
                order.Place = place.Id;
            }
        }
    }

    static Place const* PlaceOf(SideState const& state, PlaceId id)
    {
        for (std::vector<Place> const* const places : {&state.Places, &state.Named})
        {
            for (Place const& place : *places)
            {
                if (place.Id == id)
                    return &place;
            }
        }

        return nullptr;
    }

    // What was asked for is there already: then it is to stay so
    static void Watch(SideState const& state, Standing& standing)
    {
        Place const* const place = PlaceOf(state, standing.What.Place);
        bool const isOurs = place && place->Owner == Side::Us && place->Assault != Side::Them;
        if (!standing.IsSeen && isOurs && standing.What.Kind == OrderKind::Take)
            standing.What.Kind = OrderKind::Guard;

        standing.IsSeen = true;
        standing.WasOurs |= isOurs;
    }

    static bool IsOver(SideState const& state, Standing const& standing)
    {
        uint32_t const age = state.NowMs - standing.SinceMs;
        if (age >= LASTS_MS || !PersonOf(state, standing.What.From))
            return true;

        Place const* const place = PlaceOf(state, standing.What.Place);
        switch (standing.What.Kind)
        {
            case OrderKind::Take:
                return place && place->Owner == Side::Us && place->Assault != Side::Them;
            case OrderKind::Help:
                return age >= HELPS_MS && !state.Enemies(standing.What.At).Number;
            case OrderKind::Guard:
                return standing.WasOurs && place && place->Owner == Side::Them;
            default:
                return false;
        }
    }

    static int OwnBots(SideState const& state, MemberId person)
    {
        return static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(), [&](Member const& member)
                                              { return member.Led && member.Leader == person; }));
    }

    // A carrier never drops the flag for an order
    static int FreeBots(SideState const& state)
    {
        return static_cast<int>(
            std::count_if(state.Members.begin(), state.Members.end(),
                          [&](Member const& member)
                          {
                              return !member.Human && !member.Led &&
                                     std::none_of(state.Flags.begin(), state.Flags.end(), [&](Flag const& flag)
                                                  { return flag.CarriedBy == Side::Us && flag.Carrier == member.Id; });
                          }));
    }

    static TaskKind KindOf(OrderKind kind)
    {
        switch (kind)
        {
            case OrderKind::Take:
                return TaskKind::Take;
            case OrderKind::Help:
                return TaskKind::Relieve;
            case OrderKind::WithMe:
                return TaskKind::Escort;
            default:
                return TaskKind::Guard;
        }
    }

    // A task of the order's own: what the plan itself wanted there beyond it keeps its worth
    static Task& TaskFor(SideState const& state, Order const& order, int number, std::vector<Task>& tasks)
    {
        TaskKey key;
        key.Kind = KindOf(order.Kind);
        key.Place = order.Place;
        key.OrderedBy = order.Kind == OrderKind::WithMe || order.Place == NO_PLACE ? order.From : NO_MEMBER;
        Task task;
        auto const it = std::find_if(tasks.begin(), tasks.end(), [&](Task const& other) { return other.Key == key; });
        if (it != tasks.end())
        {
            if (it->Wanted <= number)
                return *it;

            task = *it;
            it->Wanted -= static_cast<uint8_t>(number);
            it->Least = std::min(it->Least, it->Wanted);
            key.OrderedBy = order.From;
        }

        task.Key = key;
        Member const* const person = PersonOf(state, order.From);
        task.At = order.Kind == OrderKind::WithMe && person ? person->At : order.At;
        task.Height = order.Kind == OrderKind::WithMe ? std::nullopt : order.Height;
        task.End = TaskEnd::PlaceLost;
        tasks.push_back(std::move(task));
        return tasks.back();
    }

    std::vector<Standing> _standing;
};

// What a player's own bot does while nobody orders it: it goes with that player, as if asked to come
inline Task WithItsPlayer(Member const& player)
{
    Task task;
    task.Key.Kind = TaskKind::Escort;
    task.Key.OrderedBy = task.Asker = player.Id;
    task.At = player.At;
    task.Wanted = task.Least = 1;
    task.End = TaskEnd::Turned;
    return task;
}
}  // namespace BgSide

#endif
