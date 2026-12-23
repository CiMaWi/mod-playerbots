/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDECALLS_H
#define PLAYERBOTS_SIDECALLS_H

#include <unordered_map>

#include "SideTypes.h"

// What a member tells its side: enemies at a place of ours, that they are too many, that they are gone, where our flag
// is being carried, that a place is left alone. Only who is there and sees it calls, once; what the map shows every
// player needs no call. Free of game types (tests/bg-side-selftest.cpp).
namespace BgSide
{
enum class CallKind : uint8_t
{
    Coming,
    Help,
    Clear,
    Carrier,
    Leaving,
    Count
};

struct Call
{
    CallKind Kind = CallKind::Coming;
    Point At;
    uint8_t Number = 0;  // enemies
    MemberId By = NO_MEMBER;
};

class CallBook
{
public:
    // After the pass handed out its tasks: a member's Holds is what it did before, `next` what it does now
    std::vector<Call> Listen(SideState const& state, std::vector<std::optional<TaskKey>> const& next)
    {
        std::vector<Call> calls;
        for (std::vector<Place> const* const places : {&state.Places, &state.Named})
        {
            for (Place const& place : *places)
            {
                TaskKey guard;
                guard.Kind = TaskKind::Guard;
                guard.Place = place.Id;
                About(state, next, place.Id, place.At, place.Owner == Side::Us, place.Assault == Side::Them, guard,
                      calls);
            }
        }

        for (Flag const& flag : state.Flags)
        {
            if (flag.Owner == Side::Us)
            {
                TaskKey const guard = {TaskKind::Guard, NO_PLACE, Side::Us, true};
                About(state, next, OUR_FLAG, flag.At, flag.State == FlagState::Home, false, guard, calls);
            }

            if (flag.State == FlagState::Carried && flag.CarriedBy == Side::Them)
                AboutCarrier(state, flag, calls);
        }

        return calls;
    }

private:
    static constexpr int OUR_FLAG = -1;
    static constexpr int CARRIER = -2;
    static constexpr uint32_t ANY_MS = 4000;  // between two calls of a side
    static constexpr uint32_t QUIET_MS = 15000;
    static constexpr uint32_t CARRIER_MS = 30000;
    static constexpr uint32_t CLEAR_MS = 8000;
    static constexpr int MANY_MORE = 2;
    static constexpr float GUARD_OUT = 80.0f;  // so far from our flag a guard who meets them still speaks for it

    struct Spot
    {
        uint32_t CalledMs = 0;
        uint32_t FoesMs = 0;
        int Number = 0;
        Point SeenAt;         // where they were then
        bool Called = false;  // ever
        bool Alarmed = false;
        bool AskedForHelp = false;
    };

    // The nearest bot of ours that stands there
    static MemberId Watcher(SideState const& state, Point const& at)
    {
        MemberId watcher = NO_MEMBER;
        float nearest = AT_PLACE;
        for (Member const& member : state.Members)
        {
            float const yards = Straight(member.At, at);
            if (member.Alive && !member.Human && yards < nearest)
            {
                nearest = yards;
                watcher = member.Id;
            }
        }

        return watcher;
    }

    bool MayCall(Spot const& spot, uint32_t nowMs, uint32_t quietMs) const
    {
        return (!spot.Called || nowMs - spot.CalledMs >= quietMs) && (!_called || nowMs - _calledMs >= ANY_MS);
    }

    void Say(Spot& spot, uint32_t nowMs, Call const& call, std::vector<Call>& calls)
    {
        spot.Called = true;
        spot.CalledMs = nowMs;
        _called = true;
        _calledMs = nowMs;
        calls.push_back(call);
    }

    void About(SideState const& state, std::vector<std::optional<TaskKey>> const& next, int key, Point const& at,
               bool isOurs, bool turns, TaskKey const& guard, std::vector<Call>& calls)
    {
        if (!isOurs)
        {
            _spots.erase(key);
            return;
        }

        Spot& spot = _spots[key];
        MemberId by = Watcher(state, at);
        int foes = state.Enemies(at).Number;
        Point seenAt = at;
        // Who guards our flag goes to meet them: they are called from there, not only once they are at the stand
        if (key == OUR_FLAG)
        {
            for (Member const& member : state.Members)
            {
                if (!member.Alive || member.Human || member.Holds != guard || Straight(member.At, at) > GUARD_OUT)
                    continue;

                int const met = state.Enemies(member.At).Number;
                if (met <= foes)
                    continue;

                foes = met;
                by = member.Id;
                seenAt = member.At;
            }
        }

        if (foes)
        {
            spot.FoesMs = state.NowMs;
            spot.SeenAt = seenAt;
        }
        else if (spot.Alarmed && state.Enemies(spot.SeenAt).Number)
        {
            spot.FoesMs = state.NowMs;  // the guard who met them is gone, they are not
        }

        if (by == NO_MEMBER || !MayCall(spot, state.NowMs, QUIET_MS))
            return;

        if (foes)
        {
            int const friends =
                static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(), [&](Member const& member)
                                               { return member.Alive && Straight(member.At, seenAt) <= AT_PLACE; }));
            bool const needsHelp = foes > friends;
            bool const isNews = !spot.Alarmed || (needsHelp && !spot.AskedForHelp) || foes >= spot.Number + MANY_MORE;
            if (!isNews)
                return;

            spot.Alarmed = true;
            spot.AskedForHelp = needsHelp;
            spot.Number = foes;
            Say(spot, state.NowMs, {needsHelp ? CallKind::Help : CallKind::Coming, at, static_cast<uint8_t>(foes), by},
                calls);
            return;
        }

        if (spot.Alarmed)
        {
            if (turns || state.NowMs - spot.FoesMs < CLEAR_MS)
                return;

            spot.Alarmed = false;
            spot.AskedForHelp = false;
            Say(spot, state.NowMs, {CallKind::Clear, at, 0, by}, calls);
            return;
        }

        MemberId left = NO_MEMBER;
        for (size_t i = 0; i < state.Members.size(); ++i)
        {
            if (next[i] == guard)
                return;

            Member const& member = state.Members[i];
            bool const staysBy = next[i] && next[i]->Place == guard.Place && next[i]->AboutFlag == guard.AboutFlag;
            if (member.Alive && !member.Human && member.Holds == guard && !staysBy &&
                Straight(member.At, at) <= AT_PLACE)
                left = member.Id;
        }

        if (left != NO_MEMBER)
            Say(spot, state.NowMs, {CallKind::Leaving, at, 0, left}, calls);
    }

    void AboutCarrier(SideState const& state, Flag const& flag, std::vector<Call>& calls)
    {
        Spot& spot = _spots[CARRIER];
        MemberId const by = Watcher(state, flag.At);
        int const foes = state.Enemies(flag.At).Number;
        if (by != NO_MEMBER && foes && MayCall(spot, state.NowMs, CARRIER_MS))
            Say(spot, state.NowMs, {CallKind::Carrier, flag.At, static_cast<uint8_t>(foes), by}, calls);
    }

    std::unordered_map<int, Spot> _spots;
    uint32_t _calledMs = 0;
    bool _called = false;
};
}  // namespace BgSide

#endif
