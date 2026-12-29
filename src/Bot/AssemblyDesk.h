/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ASSEMBLYDESK_H
#define _PLAYERBOT_ASSEMBLYDESK_H

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "AssemblyRules.h"
#include "RaidWaves.h"

// The assembly manager's game-free part (groups and guilds WS12b, plan section 3.5): the console's request grammar
// and the desk of live requests with its due heap. The world thread's AssemblyMgr owns one desk; the selftest
// assembly-desk-selftest.cpp compiles it.
// - One request per asker. Every request is scheduled once, never later than its deadline (Schedule clamps), so a
//   manager that looks at the due requests ends each by its deadline.
// - A heap entry carries a ticket: a later Schedule or the request's end makes the older entries stale, and Due drops
//   them lazily, so the work of a pass is its due entries.
// - Finish is the one end, whoever ends the purpose: it takes the request out, ends it with the purpose's reason and
//   lets the memory remember a failed one; a second Finish of the same asker finds nothing.
namespace AssemblyRules
{
// The console's want after the bot's name: <kind> <slots> <steps> <map> <x> <y> <z> [<seconds> [<target>]]
struct WantOrder
{
    Kind kind = Kind::Meet;
    std::string needs;  // ParseNeeds' text: "<steps> <slots>"
    uint32_t map = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    uint32_t seconds = 0;  // 0: the family's default deadline
    uint32_t target = 0;   // the kind's target (a dungeon's catalogue id, an elite request's quest id); 0: none
    // An elite request's figures for its candidates (Request::worth, workMinutes); the console gives none
    float worth = 0.0f;
    float workMinutes = 0.0f;
    std::vector<uint32_t> only;  // Request::only
};

// The steps an elite request uses (WS3b): friends, guild and earshot. The worth provider pays a stranger only within
// earshot, so zone and city would offer only to bots that decline
constexpr std::string_view ELITE_STEPS = "123";

// A request for `slots` members of any role in the band minLevel..maxLevel, the meeting place
// the asking bot's position, the family's deadline (WS3b; the planner's executor); a request ParseNeeds reads
inline WantOrder HelpersWant(Kind kind, uint32_t target, std::string_view steps, uint32_t slots, uint8_t minLevel,
                             uint8_t maxLevel, uint32_t map, float x, float y, float z)
{
    WantOrder order;
    order.kind = kind;
    order.target = target;
    order.map = map;
    order.x = x;
    order.y = y;
    order.z = z;
    order.needs = std::string(steps) + ' ';
    uint8_t const low = std::max<uint8_t>(minLevel, 1);
    std::string const slot = std::string(1, ROLE_LETTERS[static_cast<uint8_t>(Role::Any)]) + std::to_string(low) + "-" +
                             std::to_string(std::max(low, maxLevel));
    for (uint32_t index = 0; index < slots && index < MAX_SLOTS; ++index)
        order.needs += (index ? "," : "") + slot;
    return order;
}

inline WantOrder EliteWant(uint32_t quest, uint32_t slots, uint8_t minLevel, uint8_t maxLevel, uint32_t map, float x,
                           float y, float z)
{
    return HelpersWant(Kind::EliteQuest, quest, ELITE_STEPS, slots, minLevel, maxLevel, map, x, y, z);
}

// An objective's request (outdoor-pvp-objectives WOP22), its target the area's zone. The zone hears it too: who comes
// does so by its own wish for the area
constexpr std::string_view OBJECTIVE_STEPS = "1234";

inline WantOrder ObjectiveWant(uint32_t zone, uint32_t slots, uint8_t minLevel, uint8_t maxLevel, uint32_t map, float x,
                               float y, float z)
{
    return HelpersWant(Kind::Objective, zone, OBJECTIVE_STEPS, slots, minLevel, maxLevel, map, x, y, z);
}

// PvE development WPE31: a raid's want names its steps and its catalogue row (the target); the word `-` stands for its
// slots, which are the row's (BeginRaid). Its needs hold one slot that is never asked for, so they read as any other's
constexpr std::string_view RAID_SLOTS_WORD = "-";
constexpr std::string_view RAID_SLOTS_NEEDS = "d1-1";

// A guild's raid (WPE32): every step, the family's deadline
constexpr std::string_view RAID_STEPS = "12345";

inline WantOrder RaidWant(uint32_t raid, uint32_t map, float x, float y, float z)
{
    WantOrder order;
    order.kind = Kind::Raid;
    order.target = raid;
    order.needs = std::string(RAID_STEPS) + ' ' + std::string(RAID_SLOTS_NEEDS);
    order.map = map;
    order.x = x;
    order.y = y;
    order.z = z;
    return order;
}

// Empty on success, else what is wrong
inline std::string ParseWant(std::string_view text, WantOrder& order)
{
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    if (words.size() < 7 || words.size() > 9)
        return "wants <kind> <slots> <steps> <map> <x> <y> <z> [<seconds> [<target>]]";

    std::optional<Kind> const kind = GroupPurposeRules::ParseKind(words[0]);
    if (!kind)
        return "unknown kind " + std::string(words[0]);

    bool const raid = InWaves(*kind);
    if (raid && (words[1] != RAID_SLOTS_WORD || words.size() != 9))
        return "a raid wants - for its slots, its seconds and its catalogue row as target";
    std::string const needs = std::string(words[2]) + " " + std::string(raid ? RAID_SLOTS_NEEDS : words[1]);
    Request probe;
    if (!ParseNeeds(needs, probe))
        return "slots as <role><min>-<max>,.. (roles a t h d) and steps as digits 1 to 6 in order";
    if (std::any_of(probe.slots.begin(), probe.slots.end(), [](Slot const& slot) { return slot.member; }))
        return "slots are open: no member";

    if (!GroupPurposeRules::ParseUint(words[3], order.map) || !GroupPurposeRules::ParseFloat(words[4], order.x) ||
        !GroupPurposeRules::ParseFloat(words[5], order.y) || !GroupPurposeRules::ParseFloat(words[6], order.z))
        return "map and place must be numbers";

    order.seconds = 0;
    if (words.size() >= 8 && (!GroupPurposeRules::ParseUint(words[7], order.seconds) || !order.seconds ||
                              order.seconds > GroupPurposeRules::MAX_DEADLINE_SECONDS))
        return "seconds must be 1 to " + std::to_string(GroupPurposeRules::MAX_DEADLINE_SECONDS);
    order.target = 0;
    if (words.size() == 9 && !GroupPurposeRules::ParseUint(words[8], order.target))
        return "target must be a number";

    order.kind = *kind;
    order.needs = needs;
    return "";
}

class Desk
{
public:
    // A new live request, looked at first at `when`; false when the asker has one or the request is not live
    bool Add(Request const& request, uint32_t when)
    {
        if (!request.asker || !Live(request) || _byAsker.count(request.asker))
            return false;

        _byAsker[request.asker].request = request;
        Schedule(request.asker, when);
        return true;
    }

    Request* Find(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        return it == _byAsker.end() ? nullptr : &it->second.request;
    }

    Request const* Find(uint32_t asker) const
    {
        auto const it = _byAsker.find(asker);
        return it == _byAsker.end() ? nullptr : &it->second.request;
    }

    // The asker's next look, at the latest at its deadline; its older entries go stale
    void Schedule(uint32_t asker, uint32_t when)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end())
            return;

        Held& held = it->second;
        held.when = std::min(when, held.request.deadline);
        held.ticket = ++_tickets;
        _heap.push_back({held.when, asker, held.ticket});
        std::push_heap(_heap.begin(), _heap.end(), Later);
    }

    // The askers whose look has come (when <= now), each once, earliest first; a returned asker is not scheduled
    // until the caller schedules it again
    std::vector<uint32_t> Due(uint32_t now)
    {
        std::vector<uint32_t> due;
        while (!_heap.empty() && _heap.front().when <= now)
        {
            std::pop_heap(_heap.begin(), _heap.end(), Later);
            Entry const entry = _heap.back();
            _heap.pop_back();

            auto const it = _byAsker.find(entry.asker);
            if (it == _byAsker.end() || it->second.ticket != entry.ticket)
                continue;

            it->second.ticket = 0;
            due.push_back(entry.asker);
        }

        return due;
    }

    // The one end of a request: out of the desk, ended with the purpose's reason (the step kept for Failed), and
    // remembered when it failed. Nothing when the asker has none (an end of an end)
    std::optional<Request> Finish(uint32_t asker, EndReason reason, uint8_t step, FailedMemory& memory, uint32_t now,
                                  Tuning const& tuning)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || reason == EndReason::None)
            return std::nullopt;

        Request ended = std::move(it->second.request);
        _byAsker.erase(it);
        End(ended, reason);
        if (reason == EndReason::Failed)
            ended.step = step <= LAST_STEP ? static_cast<Step>(step) : Step::None;
        memory.Remember(ended, now, tuning);
        return ended;
    }

    // A request handed over at Ready (HandsOver, dungeons WD5c, WS3b): out of the desk without an end and not
    // remembered; its purpose goes on. Nothing when the asker has none or its request does not hand over
    std::optional<Request> HandOver(uint32_t asker)
    {
        auto const it = _byAsker.find(asker);
        if (it == _byAsker.end() || !HandsOver(it->second.request))
            return std::nullopt;

        Request handed = std::move(it->second.request);
        _byAsker.erase(it);
        return handed;
    }

    size_t Size() const { return _byAsker.size(); }
    // Heap entries, stale ones included
    size_t Entries() const { return _heap.size(); }

    // Every live request, in asker order
    std::vector<Request const*> All() const
    {
        std::vector<Request const*> all;
        all.reserve(_byAsker.size());
        for (auto const& entry : _byAsker)
            all.push_back(&entry.second.request);

        std::sort(all.begin(), all.end(), [](Request const* a, Request const* b) { return a->asker < b->asker; });
        return all;
    }

    // The desk's invariant: every request live, keyed by its asker, scheduled no later than its deadline, with one
    // heap entry that carries its ticket (a request just returned by Due is the caller's until it schedules it)
    bool Holds(bool allScheduled = true) const
    {
        std::unordered_map<uint32_t, uint32_t> current;
        for (Entry const& entry : _heap)
        {
            auto const it = _byAsker.find(entry.asker);
            if (it != _byAsker.end() && it->second.ticket == entry.ticket)
                ++current[entry.asker];
        }

        for (auto const& [asker, held] : _byAsker)
        {
            if (held.request.asker != asker || !Live(held.request) || held.when > held.request.deadline)
                return false;
            auto const it = current.find(asker);
            size_t const entries = it == current.end() ? 0 : it->second;
            if (entries > 1 || (allScheduled && entries != 1) || (held.ticket && entries != 1))
                return false;
        }

        return true;
    }

private:
    struct Entry
    {
        uint32_t when = 0;
        uint32_t asker = 0;
        uint64_t ticket = 0;
    };
    struct Held
    {
        Request request;
        uint64_t ticket = 0;  // the current heap entry's; 0 while the caller holds it (returned by Due)
        uint32_t when = 0;
    };

    // A min-heap on when, then ticket (the earlier schedule first)
    static bool Later(Entry const& a, Entry const& b)
    {
        return a.when != b.when ? a.when > b.when : a.ticket > b.ticket;
    }

    std::unordered_map<uint32_t, Held> _byAsker;
    std::vector<Entry> _heap;
    uint64_t _tickets = 0;
};

// One look at a due asker, the manager's pass (and the selftest's): a step without its offers makes them (a hold when
// the asker cannot be seen yet, which uses none of the step's time: it starts with the offers); a step with offers
// waits for its time; an empty step ends at once, so the next one's offers come in the same look. The hooks:
// Resuming(asker) a loaded request starts its step again; Offer(request) the step's offers, false for a hold;
// Taken(request, taken) the ended step's new members of a live request, for the world thread's join (it may Lose one,
// or let one wait, LookAtJoin: it is handed over again at every look, and the party gathers only when all joined);
// Withdraw(asker) the ended step's offers out; StepStarted(request) a new step to save; Close(asker, reason, step) a
// request the rules ended, which must reach Desk::Finish (the request is gone after it); Present(request) the asker and
// members within the meeting radius now (a Gathering request, every GATHER_LOOK_SECONDS); Ready(asker) all stood there:
// the purpose moves to Ready (a meet ends Done there, and its end finishes the request); HandOver(asker) a request at
// Ready whose kind goes on (HandsOver, dungeons WD5c, WS3b), which must reach Desk::HandOver: the purpose lives on
// without it. A raid (InWaves, RaidWaves.h) has three more: WaveOver(request) a wave that ended, its takers joined;
// Filled(request) the last one, the raid gathers; Regroup(request, leave) a gathering raid whose late members go, and
// which may seek again. Every way out schedules the request again, ends it or hands it over
template <typename Hooks>
void LookAt(Desk& desk, uint32_t asker, uint32_t now, Tuning const& tuning, uint32_t holdSeconds, Hooks& hooks)
{
    for (uint8_t turn = 0; turn <= LAST_STEP + 1; ++turn)
    {
        Request* request = desk.Find(asker);
        if (!request)
            return;

        // Dungeons-4 WJ3: the joins a passing hindrance held up, before anything else of the request goes on
        if (turn == 0 && now < request->deadline && AnyJoining(*request))
        {
            uint32_t const serial = request->serial;
            hooks.Taken(*request, JoiningOf(*request));
            request = desk.Find(asker);
            if (!request)
                return;
            if (request->serial != serial)
            {
                // One was lost: a new round, its offers in this look
                hooks.Withdraw(asker);
                hooks.StepStarted(*request);
            }
            else if (request->state == State::Gathering)
            {
                desk.Schedule(asker, NextCheck(*request, now));
                return;
            }
        }

        // Gathering (WS12d): who stands at the meeting place now; the deadline still ends it through Advance
        if (now < request->deadline && request->state == State::Gathering)
        {
            bool ready = false;
            if (InWaves(request->kind))
            {
                RaidLook const look = GatherRaid(*request, hooks.Present(*request), now, tuning);
                if (look.move == RaidGather::Ends)
                {
                    hooks.Close(asker, request->reason, request->step);
                    return;
                }
                if (look.move == RaidGather::Asks || !look.leave.empty())
                {
                    hooks.Regroup(*request, look.leave);
                    if (!desk.Find(asker))
                        return;
                }
                // The first offers of the search for the replacements go out at the next pass
                if (look.move == RaidGather::Asks)
                {
                    desk.Schedule(asker, now);
                    return;
                }
                ready = look.move == RaidGather::Ready;
            }
            else
                ready = Gather(*request, hooks.Present(*request), now);
            if (ready)
            {
                hooks.Ready(asker);
                request = desk.Find(asker);
                if (!request)
                    return;
                if (HandsOver(*request))
                {
                    hooks.HandOver(asker);
                    return;
                }
                if (!Live(*request))
                {
                    hooks.Close(asker, request->reason, request->step);
                    return;
                }
            }
            desk.Schedule(asker, NextCheck(*request, now));
            return;
        }

        if (now < request->deadline && request->state == State::Assembling && !request->raid.waveOver &&
            (hooks.Resuming(asker) || !request->offersMade))
        {
            if (!hooks.Offer(*request))
            {
                request->held = true;
                desk.Schedule(asker, now + (AnyJoining(*request) ? JOIN_LOOK_SECONDS : holdSeconds));
                return;
            }
            if (request->held)
                RestartStepTime(*request, now, tuning);
            if (!request->offered.empty())
            {
                desk.Schedule(asker, NextCheck(*request, now));
                return;
            }
        }

        uint32_t const serial = request->serial;
        // A raid's wave that is over already waits for its last joins only
        Change const change = request->raid.waveOver ? Change{} : Advance(*request, now, tuning);
        if (HandsOver(*request))
        {
            // Ready through Advance: its step placed nobody (a slot it fills is not arrived yet) and everyone stood
            // there. The purpose moves to Ready as at a look, then the request is handed over
            hooks.Ready(asker);
            if (desk.Find(asker))
                hooks.HandOver(asker);
            return;
        }
        if (!Live(*request))
        {
            hooks.Close(asker, request->reason, request->step);
            return;
        }
        // Groups-2 GR19b: a person's seat (TakeSeat) may fill the last slot: the party gathers with no new taker
        if (!change.taken.empty() || request->state == State::Gathering)
        {
            hooks.Taken(*request, change.taken);
            request = desk.Find(asker);
            if (!request)
                return;
        }
        // WPE31: a raid's wave is over and its takers joined (a join that failed started the wave's round again)
        if (request->raid.waveOver)
        {
            // WPE36: nobody goes aboard before it is in the group; the wait is as long as one join's at most
            if (now < request->deadline && AnyJoining(*request))
            {
                hooks.Withdraw(asker);
                desk.Schedule(asker, std::min(now + JOIN_LOOK_SECONDS, request->deadline));
                return;
            }
            hooks.WaveOver(*request);
            hooks.Withdraw(asker);
            WaveMove const move = NextWave(*request, now, tuning);
            if (move == WaveMove::Ends)
            {
                hooks.Close(asker, request->reason, request->step);
                return;
            }
            if (move == WaveMove::Gathers)
                hooks.Filled(*request);
            else
                hooks.StepStarted(*request);
            // The next wave's offers, or the first look at who is there, at the next pass: a pass stays one wave long
            desk.Schedule(asker, now);
            return;
        }
        if (request->serial != serial || request->state != State::Assembling)
            hooks.Withdraw(asker);
        // A join that failed may have started a new round (Lose): its offers go out in this look too
        if (!change.stepStarted && request->serial == serial)
        {
            desk.Schedule(asker, NextCheck(*request, now));
            return;
        }

        hooks.StepStarted(*request);
    }

    if (Request const* request = desk.Find(asker))
        desk.Schedule(asker, NextCheck(*request, now));
}
}  // namespace AssemblyRules

#endif
