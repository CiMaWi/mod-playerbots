/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RAIDWAVES_H
#define _PLAYERBOT_RAIDWAVES_H

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "AssemblyRules.h"

// A raid's seats, asked for in waves (PvE development WPE31, WPE.16). Game-free, for the world thread's assembly
// manager; raid-waves-selftest.cpp compiles it.
//
// - A raid is one request of Kind::Raid with one group. Its slots are the current wave, at most MAX_SLOTS, so the
//   stored needs keep their format; the members of the earlier waves are raid.aboard.
// - A wave asks for the row's seats less the members there are: tanks and healers up to the row's most, then damage.
//   A role that a whole search left open is dry and not asked for again; its seats go to damage dealers.
// - A request with a list (a guild meeting's, WPE32) asks only the listed first, wave after wave, until none of them
//   takes a seat any more. The seats of a role they lack stay open for it. Then everyone is asked, no role dry.
// - The raid gathers once nothing is left to ask for. It ends Failed as soon as a dry role is below the row's least, or
//   the least number can no longer be reached.
// - Gathering, it waits raidGatherSeconds for who is not there. Then they are left out and their seats asked for once
//   more; the second time it goes on without them, or ends LostMember when too few are left.
// - So it takes at most two searches and two gatherings, and the deadline ends each.
namespace AssemblyRules
{
// A raid's deadline where the request names none: the search, bounded as any request's, plus its two gatherings
inline uint32_t RaidSeconds(uint32_t searchSeconds, Tuning const& tuning)
{
    return searchSeconds + 2 * tuning.raidGatherSeconds;
}

// The one role of a spec's mask, which is also the role byte the core stores with a group's member (RoleBit's bits are
// the finder's): a restart reads the seats' roles from it
inline Role RoleOfMask(uint8_t roles)
{
    if (roles & RoleBit(Role::Tank))
        return Role::Tank;
    return roles & RoleBit(Role::Healer) ? Role::Healer : Role::Damage;
}

// Every member, the asker included: those aboard and the current wave's, each once
inline std::vector<RaidMember> RaidCrew(Request const& request)
{
    std::vector<RaidMember> crew = request.raid.aboard;
    for (Slot const& slot : request.slots)
        if (slot.member && std::none_of(crew.begin(), crew.end(),
                                        [&slot](RaidMember const& member) { return member.guid == slot.member; }))
            crew.push_back({slot.member, slot.role});
    return crew;
}

struct RaidCount
{
    uint32_t tanks = 0;
    uint32_t healers = 0;
    uint32_t all = 0;
};

inline RaidCount CountRaid(std::vector<RaidMember> const& crew)
{
    RaidCount count;
    for (RaidMember const& member : crew)
    {
        count.tanks += member.role == Role::Tank;
        count.healers += member.role == Role::Healer;
        ++count.all;
    }
    return count;
}

// The next wave's open slots, tanks before healers before damage dealers; empty: nothing left to ask for. The seats of
// a dry role go to damage dealers, or with `listed` stay open
inline std::vector<Slot> WaveSlots(RaidSeats const& seats, RaidCount const& have, uint8_t dry, bool listed = false)
{
    std::vector<Slot> slots;
    uint32_t room = seats.size > have.all ? seats.size - have.all : 0;
    auto const ask = [&](Role role, uint32_t wanted)
    {
        if (dry & RoleBit(role))
        {
            if (listed)
                room -= std::min(wanted, room);
            return;
        }
        for (wanted = std::min(wanted, room); wanted; --wanted, --room)
            if (slots.size() < MAX_SLOTS)
            {
                Slot slot;
                slot.role = role;
                slot.minLevel = seats.minLevel;
                slot.maxLevel = seats.maxLevel;
                slots.push_back(slot);
            }
    };
    ask(Role::Tank, seats.tanksMax > have.tanks ? seats.tanksMax - have.tanks : 0);
    ask(Role::Healer, seats.healersMax > have.healers ? seats.healersMax - have.healers : 0);
    ask(Role::Damage, room);
    return slots;
}

// It may go as it is: the least number, with the row's least tanks and healers
inline bool RaidGoes(RaidSeats const& seats, RaidCount const& have)
{
    return have.all >= seats.least && have.tanks >= seats.tanksMin && have.healers >= seats.healersMin;
}

// No further wave can make it go: a dry role stays below its least, or nobody is left to reach the least number
inline bool RaidHopeless(RaidSeats const& seats, RaidCount const& have, uint8_t dry)
{
    return ((dry & RoleBit(Role::Tank)) && have.tanks < seats.tanksMin) ||
           ((dry & RoleBit(Role::Healer)) && have.healers < seats.healersMin) ||
           (WaveSlots(seats, have, dry).empty() && !RaidGoes(seats, have));
}

// A new raid request (kind, asker, steps, deadline and raid.seats set): its first wave, then Begin
inline Start BeginRaid(Request& request, Role askerRole, FailedMemory const& memory, uint32_t now, Tuning const& tuning)
{
    RaidSeats const seats = request.raid.seats;
    request.raid = RaidState{};
    request.raid.seats = seats;
    request.raid.aboard = {{request.asker, askerRole}};
    request.slots = WaveSlots(seats, CountRaid(request.raid.aboard), 0);
    return Begin(request, memory, now, tuning);
}

// While it gathers its slots only carry the stored needs, which must name one: members of the raid, as many as fit; an
// open one when the asker is alone
inline void MirrorSlots(Request& request)
{
    request.slots.clear();
    Slot slot;
    slot.role = Role::Damage;
    slot.minLevel = request.raid.seats.minLevel;
    slot.maxLevel = request.raid.seats.maxLevel;
    for (RaidMember const& member : request.raid.aboard)
        if (member.guid != request.asker && request.slots.size() < MAX_SLOTS)
        {
            slot.role = member.role;
            slot.member = member.guid;
            request.slots.push_back(slot);
        }
    if (request.slots.empty())
        request.slots.push_back(slot);
}

// After a restart, before Resume: the seats from the catalogue and the members from the group (the asker included)
inline void RestoreRaid(Request& request, RaidSeats const& seats, std::vector<RaidMember> const& group)
{
    request.raid = RaidState{};
    request.raid.seats = seats;
    // The slots of a gathering raid only mirror its members, and one may have left before this: the group is the truth
    if (request.state == State::Gathering)
    {
        request.raid.aboard = group;
        MirrorSlots(request);
        return;
    }
    // The wave's own members stay its slots'
    for (RaidMember const& member : group)
        if (!IsMember(request, member.guid))
            request.raid.aboard.push_back(member);
}

// The wave's members go aboard; their classes count for the next wave's fit
inline void TakeAboard(Request& request)
{
    request.raid.aboard = RaidCrew(request);
    for (Slot const& slot : request.slots)
        if (slot.member && slot.memberClass)
            request.party.push_back({slot.memberClass, slot.memberSpec, slot.memberHeals});
}

inline void StartGathering(Request& request, uint32_t now, Tuning const& tuning)
{
    TakeAboard(request);
    request.raid.gathered = static_cast<uint32_t>(request.raid.aboard.size());
    request.raid.gatherEnds = std::min(now + tuning.raidGatherSeconds, request.deadline);
    MirrorSlots(request);
    Move(request, State::Gathering);
}

// The next wave is asked for; false when nothing is left to ask for
inline bool StartWave(Request& request, uint32_t now, Tuning const& tuning)
{
    std::vector<Slot> slots =
        WaveSlots(request.raid.seats, CountRaid(RaidCrew(request)), request.raid.dry, !request.only.empty());
    if (slots.empty())
        return false;

    TakeAboard(request);
    request.slots = std::move(slots);
    StartRound(request, now, tuning);
    return true;
}

enum class WaveMove : uint8_t
{
    None,     // the wave goes on
    Asks,     // the next wave is open, from the first step
    Gathers,  // the last wave is in
    Ends      // the request ended (its reason)
};

// A wave that is over (raid.waveOver, set by Advance), once its takers are in the group (a taker that could not join
// is Lost, which starts the wave's round again)
inline WaveMove NextWave(Request& request, uint32_t now, Tuning const& tuning)
{
    if (!InWaves(request.kind) || request.state != State::Assembling || !request.raid.waveOver)
        return WaveMove::None;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        return WaveMove::Ends;
    }

    request.raid.waveOver = false;
    for (Slot const& slot : request.slots)
        if (!slot.member)
            request.raid.dry |= RoleBit(slot.role);
    if (!request.only.empty())
    {
        if (StartWave(request, now, tuning))
            return WaveMove::Asks;
        // The list is used up; what it lacked says nothing about the others
        request.only.clear();
        request.raid.dry = 0;
    }
    if (RaidHopeless(request.raid.seats, CountRaid(RaidCrew(request)), request.raid.dry))
    {
        End(request, EndReason::Failed);
        return WaveMove::Ends;
    }
    if (StartWave(request, now, tuning))
        return WaveMove::Asks;

    StartGathering(request, now, tuning);
    return WaveMove::Gathers;
}

// A member that cannot come or left the group. One of the current wave leaves its slot open, as Lose; one of an earlier
// wave, or any while the raid gathers, only goes: a later wave, or GatherRaid, asks for its seat. False for a bot that
// is no member, and for the asker, whose leaving ends the purpose
inline bool LoseRaider(Request& request, uint32_t guid, uint32_t now, Tuning const& tuning)
{
    if (!Live(request) || guid == request.asker || !IsMember(request, guid))
        return false;

    std::vector<RaidMember> const crew = RaidCrew(request);
    auto const lost =
        std::find_if(crew.begin(), crew.end(), [guid](RaidMember const& member) { return member.guid == guid; });
    // Its seat may be asked for again: one bot fewer is no proof that the role is still dry
    request.raid.dry &= static_cast<uint8_t>(~RoleBit(lost->role));
    std::erase_if(request.raid.aboard, [guid](RaidMember const& member) { return member.guid == guid; });
    if (request.state == State::Assembling)
    {
        if (!Lose(request, guid, now, tuning))
            request.lost.push_back(guid);
        return true;
    }

    request.lost.push_back(guid);
    MirrorSlots(request);
    return true;
}

enum class RaidGather : uint8_t
{
    Waits,
    Asks,   // the seats of those left out are asked for again
    Ready,  // it goes, complete or with at least the least number
    Ends    // the request ended (its reason)
};

struct RaidLook
{
    RaidGather move = RaidGather::Waits;
    std::vector<uint32_t> leave;  // not there when the time was over: the manager takes them out of the group
};

// The world thread's look at a gathering raid: `there` holds the asker and the members at the meeting place now
inline RaidLook GatherRaid(Request& request, std::vector<uint32_t> const& there, uint32_t now, Tuning const& tuning)
{
    RaidLook look;
    if (!InWaves(request.kind) || request.state != State::Gathering)
        return look;
    if (now >= request.deadline)
    {
        End(request, EndReason::Deadline);
        look.move = RaidGather::Ends;
        return look;
    }
    if (!request.raid.gatherEnds)  // after a restart its time starts again
        StartGathering(request, now, tuning);

    auto const isThere = [&there](uint32_t guid) { return std::find(there.begin(), there.end(), guid) != there.end(); };
    bool const askerThere = isThere(request.asker);
    std::vector<uint32_t> missing;
    for (RaidMember const& member : request.raid.aboard)
        if (member.guid != request.asker && !isThere(member.guid))
            missing.push_back(member.guid);
    if ((!askerThere || !missing.empty()) && now < request.raid.gatherEnds)
        return look;

    for (uint32_t const guid : missing)
        LoseRaider(request, guid, now, tuning);
    look.leave = std::move(missing);
    // After a restart it may have begun to gather with too few
    bool const lostSome = request.raid.aboard.size() < request.raid.gathered ||
                          (request.raid.aboard.size() < request.raid.seats.size &&
                           !RaidGoes(request.raid.seats, CountRaid(request.raid.aboard)));
    if (!request.raid.replaced && (lostSome || !askerThere))
    {
        request.raid.replaced = true;
        if (lostSome)
        {
            request.raid.dry = 0;
            Move(request, State::Assembling);
            StartWave(request, now, tuning);
            look.move = RaidGather::Asks;
            return look;
        }
        // Only the asker is late: it gets the second gathering's time
        StartGathering(request, now, tuning);
        return look;
    }

    if (askerThere && RaidGoes(request.raid.seats, CountRaid(request.raid.aboard)))
    {
        request.askerArrived = true;
        Move(request, State::Ready);
        look.move = RaidGather::Ready;
        return look;
    }

    End(request, EndReason::LostMember);
    look.move = RaidGather::Ends;
    return look;
}
}  // namespace AssemblyRules

#endif
