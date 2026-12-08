/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the assembly manager's game-free part (src/Bot/AssemblyDesk.h, groups and guilds WS12b). The
// invariant is written first: every live assembly request has exactly one schedule, is ended by its deadline, and
// every end, whoever makes it (the rules' failure, the purpose's deadline pass, a cancel, a second end of the same
// purpose), reaches the memory once. Table cases (the console grammar, the due heap, the `nobody` walk) and a search
// over generated requests, candidate counts, holds and outside ends then look for a counterexample.

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "AssemblyDesk.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

using namespace AssemblyRules;

Tuning ShortTuning(uint32_t stepSeconds)
{
    Tuning tuning;
    tuning.stepSeconds = {0, stepSeconds, stepSeconds, stepSeconds, stepSeconds, stepSeconds};
    tuning.memorySeconds = 100;
    return tuning;
}

// The manager's hooks without the game: candidates per step, an asker the who snapshot shows from a time on, and the
// purpose's end as the manager reaches it (Close -> GroupPurposeMgr::End -> OnPurposeEnded -> Desk::Finish)
struct SimHooks
{
    SimHooks(Desk& onDesk, FailedMemory& onMemory, Tuning const& onTuning)
        : desk(onDesk), memory(onMemory), tuning(onTuning)
    {
    }

    Desk& desk;
    FailedMemory& memory;
    Tuning const& tuning;
    uint32_t now = 0;
    std::map<uint32_t, std::array<uint32_t, LAST_STEP + 1>> candidates;
    std::map<uint32_t, uint32_t> visibleAt;
    std::map<uint32_t, std::vector<std::pair<uint8_t, uint32_t>>> steps;  // (step, offers) per asker
    std::map<uint32_t, uint32_t> finishes;
    std::map<uint32_t, uint32_t> finishedAt;
    std::map<uint32_t, EndReason> how;
    std::map<uint32_t, uint8_t> failedStep;
    uint32_t nextGuid = 100000;
    uint32_t withdrawals = 0;

    bool Resuming(uint32_t) const { return false; }

    bool Offer(Request& request)
    {
        if (now < visibleAt[request.asker])
            return false;

        uint32_t const count = candidates[request.asker][static_cast<uint8_t>(request.step)];
        uint32_t made = 0;
        for (uint32_t index = 0; index < count; ++index)
            made += RecordOffer(request, {nextGuid++, 0});
        OffersMade(request);
        steps[request.asker].push_back({static_cast<uint8_t>(request.step), made});
        return true;
    }

    void Withdraw(uint32_t) { ++withdrawals; }
    void StepStarted(Request const&) {}
    // The manager's Close withdraws the step's offers, then ends the purpose
    void Close(uint32_t asker, EndReason reason, Step step)
    {
        ++withdrawals;
        End(asker, reason, static_cast<uint8_t>(step));
    }

    // OnPurposeEnded: the one end
    void End(uint32_t asker, EndReason reason, uint8_t step)
    {
        if (std::optional<Request> const ended = desk.Finish(asker, reason, step, memory, now, tuning))
        {
            ++finishes[asker];
            finishedAt[asker] = now;
            how[asker] = reason;
            failedStep[asker] = static_cast<uint8_t>(ended->step);
        }
    }
};

Request MakeRequest(uint32_t asker, std::string const& needs, uint32_t now, uint32_t seconds,
                    FailedMemory const& memory, Tuning const& tuning, Start& start)
{
    Request request;
    request.asker = asker;
    request.deadline = now + seconds;
    ParseNeeds(needs, request);
    start = Begin(request, memory, now, tuning);
    return request;
}

void Grammar()
{
    WantOrder order;
    Check(ParseWant("meet d60-60,h58-62 1234 1 -7747.1 -3984.6 9.7", order).empty() &&
              order.needs == "1234 d60-60,h58-62" && order.map == 1 && order.seconds == 0 && order.x < -7747.0f,
          "want without seconds: the family's default");
    Check(ParseWant("meet a1-80 34 0 1 2 3 90", order).empty() && order.seconds == 90 && order.needs == "34 a1-80",
          "want with seconds");
    Check(ParseWant("meet d60-60 12345 0 1 2 3", order) == "the step city is not built yet", "city refused (WS12e)");
    Check(!ParseWant("raid d60-60 1 0 1 2 3", order).empty(), "unknown kind refused");
    Check(!ParseWant("meet d60-60 21 0 1 2 3", order).empty(), "steps out of order refused");
    Check(!ParseWant("meet x60-60 1 0 1 2 3", order).empty(), "unknown role refused");
    Check(!ParseWant("meet d60-60:44 1 0 1 2 3", order).empty(), "a filled slot refused");
    Check(!ParseWant("meet d60-60 1 0 1 2", order).empty(), "missing place refused");
    Check(!ParseWant("meet d60-60 1 0 1 2 3 0", order).empty(), "zero seconds refused");
    Check(!ParseWant("meet d60-60 1 0 1 y 3", order).empty(), "non-number refused");
}

void Heap()
{
    Tuning const tuning = ShortTuning(5);
    FailedMemory memory;
    Desk desk;
    Start start = Start::Invalid;
    Request const a = MakeRequest(1, "1234 d10-20", 100, 50, memory, tuning, start);
    Check(start == Start::Ok && a.step == Step::Friends && a.serial == 1, "a request begins at its first step");
    Check(desk.Add(a, 100) && !desk.Add(a, 100), "one request per asker");
    Check(desk.Holds(), "invariant after the add");

    desk.Schedule(1, 110);
    desk.Schedule(1, 120);
    Check(desk.Entries() == 3 && desk.Holds(), "older entries go stale, one current");
    Check(desk.Due(115).empty(), "a stale entry is not due");
    std::vector<uint32_t> due = desk.Due(120);
    Check(due.size() == 1 && due[0] == 1 && desk.Entries() == 0, "due at the current entry, once");
    Check(!desk.Holds() && desk.Holds(false), "a due request is the caller's until it schedules it");
    desk.Schedule(1, 1000);
    due = desk.Due(150);
    Check(due.size() == 1, "a schedule never lies beyond the deadline");
    desk.Schedule(1, 150);

    std::optional<Request> const cancelled = desk.Finish(1, EndReason::Cancelled, 0, memory, 140, tuning);
    Check(cancelled && cancelled->state == State::Ended && cancelled->reason == EndReason::Cancelled &&
              cancelled->step == Step::None,
          "a cancel ends the request");
    Check(!desk.Finish(1, EndReason::Deadline, 0, memory, 141, tuning), "an end of an end finds nothing");
    Check(!memory.Blocks(1, Kind::Meet, 0, 141), "a cancel is not remembered");
    Check(desk.Due(200).empty() && desk.Size() == 0 && desk.Holds(), "an ended request's entries are dropped");

    Request const b = MakeRequest(2, "34 a1-80", 200, 30, memory, tuning, start);
    desk.Add(b, 200);
    std::optional<Request> const lost = desk.Finish(2, EndReason::Failed, 4, memory, 210, tuning);
    Check(lost && lost->step == Step::Zone && memory.Blocks(2, Kind::Meet, 0, 300) &&
              !memory.Blocks(2, Kind::Meet, 0, 310),
          "a failed end keeps its step and is remembered for the memory's time");
    MakeRequest(2, "34 a1-80", 220, 30, memory, tuning, start);
    Check(start == Start::RecentlyFailed, "a second request inside the memory is refused");
}

// The scenario `nobody`: one candidate per step, nobody answers; each step waits its time, then failed at zone
void Nobody()
{
    Tuning const tuning = ShortTuning(3);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks{desk, memory, tuning};
    hooks.candidates[7] = {0, 1, 1, 1, 1, 0};
    Start start = Start::Invalid;
    Request const request = MakeRequest(7, "1234 d60-60", 1000, 60, memory, tuning, start);
    desk.Add(request, 1000);
    for (uint32_t now = 1000; now <= 1060 && desk.Size(); ++now)
    {
        hooks.now = now;
        for (uint32_t const asker : desk.Due(now))
            LookAt(desk, asker, now, tuning, 2, hooks);
    }

    std::vector<std::pair<uint8_t, uint32_t>> const want = {{1, 1}, {2, 1}, {3, 1}, {4, 1}};
    Check(hooks.steps[7] == want, "nobody: friends, guild, earshot, zone in order, one offer each");
    Check(hooks.how[7] == EndReason::Failed && hooks.failedStep[7] == 4 && hooks.finishedAt[7] == 1012,
          "nobody: failed at zone after four step times");
    Check(GroupPurposeRules::EndCode(EndReason::Failed, 4) == 1026, "the end row's amount: failed at zone");
    Check(hooks.withdrawals == 4, "every step's offers withdrawn at its end");
    MakeRequest(7, "1234 d60-60", 1013, 60, memory, tuning, start);
    Check(start == Start::RecentlyFailed, "nobody: the second request is refused by the memory");

    // Empty steps end at once: the next step's offers in the same look
    hooks.candidates[8] = {0, 0, 0, 2, 0, 0};
    desk.Add(MakeRequest(8, "1234 d60-60", 2000, 60, memory, tuning, start), 2000);
    hooks.now = 2000;
    for (uint32_t const asker : desk.Due(2000))
        LookAt(desk, asker, 2000, tuning, 2, hooks);
    std::vector<std::pair<uint8_t, uint32_t>> const empty = {{1, 0}, {2, 0}, {3, 2}};
    Check(hooks.steps[8] == empty && desk.Find(8)->step == Step::Earshot && desk.Holds(),
          "empty steps pass in one look, every step a row");

    // All steps empty: failed at once
    hooks.candidates[9] = {0, 0, 0, 0, 0, 0};
    desk.Add(MakeRequest(9, "24 d60-60", 2000, 60, memory, tuning, start), 2000);
    for (uint32_t const asker : desk.Due(2000))
        LookAt(desk, asker, 2000, tuning, 2, hooks);
    Check(hooks.how[9] == EndReason::Failed && hooks.failedStep[9] == 4 && hooks.finishedAt[9] == 2000,
          "no candidate anywhere: failed at the last step at once");
}

// A search: requests of random steps, candidates, holds and deadlines; the purpose's own deadline pass and cancels
// end some from outside, sometimes twice
void Search()
{
    std::mt19937 rng(20261208);
    uint32_t requests = 0;
    for (uint32_t round = 0; round < 200; ++round)
    {
        Tuning const tuning = ShortTuning(1 + rng() % 6);
        FailedMemory memory;
        Desk desk;
        SimHooks hooks{desk, memory, tuning};
        std::map<uint32_t, uint32_t> deadline;
        std::map<uint32_t, std::vector<uint8_t>> stepList;
        bool holds = true;
        for (uint32_t now = 0; now < 200; ++now)
        {
            hooks.now = now;
            if (rng() % 3 == 0)
            {
                uint32_t const asker = 1 + rng() % 40;
                std::string digits;
                std::vector<uint8_t> list;
                for (uint8_t step = 1; step <= 4; ++step)
                    if (rng() % 2)
                    {
                        digits += static_cast<char>('0' + step);
                        list.push_back(step);
                    }
                if (digits.empty())
                {
                    digits = "3";
                    list = {3};
                }
                Start start = Start::Invalid;
                Request const request =
                    MakeRequest(asker, digits + " a1-80,d10-20", now, 5 + rng() % 60, memory, tuning, start);
                if (start == Start::Ok && desk.Add(request, now))
                {
                    ++requests;
                    hooks.finishes[asker] = 0;
                    hooks.steps[asker].clear();
                    deadline[asker] = request.deadline;
                    stepList[asker] = list;
                    for (uint8_t step = 1; step <= LAST_STEP; ++step)
                        hooks.candidates[asker][step] = rng() % 3;
                    hooks.visibleAt[asker] = now + (rng() % 4 == 0 ? rng() % 20 : 0);
                }
            }

            // GroupPurposeMgr's pass runs first: due purposes end at their deadline; now and then a cancel or a
            // second end of the same purpose
            for (Request const* live : desk.All())
                if (live->deadline <= now)
                    hooks.End(live->asker, EndReason::Deadline, 0);
            if (rng() % 10 == 0 && desk.Size())
            {
                uint32_t const asker = desk.All()[rng() % desk.Size()]->asker;
                hooks.End(asker, EndReason::Cancelled, 0);
                hooks.End(asker, EndReason::Cancelled, 0);
            }

            for (uint32_t const asker : desk.Due(now))
                LookAt(desk, asker, now, tuning, 2, hooks);
            holds = holds && desk.Holds();
        }

        Check(holds, "the desk's invariant after every pass (round " + std::to_string(round) + ")");
        for (auto const& [asker, when] : deadline)
        {
            if (hooks.finishes[asker] == 0 && when >= 200)
                continue;  // still live at the search's end
            Check(hooks.finishes[asker] == 1, "every request ends once (asker " + std::to_string(asker) + ")");
            Check(hooks.finishedAt[asker] <= when, "every request ends by its deadline");
            EndReason const reason = hooks.how[asker];
            Check(memory.Blocks(asker, Kind::Meet, 0, hooks.finishedAt[asker]) == CountsAsFailed(reason) ||
                      desk.Find(asker),
                  "a failed or deadline end is remembered, another is not");

            std::vector<uint8_t> seen;
            for (auto const& entry : hooks.steps[asker])
                seen.push_back(entry.first);
            Check(
                std::is_sorted(seen.begin(), seen.end()) && std::adjacent_find(seen.begin(), seen.end()) == seen.end(),
                "steps in order, each once");
            if (reason == EndReason::Failed)
                Check(seen == stepList[asker] && hooks.failedStep[asker] == stepList[asker].back(),
                      "a failed request walked every step and failed at its last");
        }
    }

    Check(requests > 1000, "the search made enough requests");
}
}  // namespace

int main()
{
    Grammar();
    Heap();
    Nobody();
    Search();
    std::cout << "assembly-desk: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
