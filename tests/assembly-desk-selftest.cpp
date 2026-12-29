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
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "AssemblyDesk.h"
#include "GroupPurposeRules.h"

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
    tuning.stepSeconds = {0, stepSeconds, stepSeconds, stepSeconds, stepSeconds, stepSeconds, stepSeconds};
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
    std::vector<std::vector<uint32_t>> taken;  // per Taken call
    bool takenLive = true;                     // every Taken call saw a live request
    bool loseTaken = false;                    // the join fails: the first taken bot is lost
    // Gathering (WS12d): who stands at the meeting place. A guid in there stands there; with a mix the search draws
    // each one's presence at random per look (in per mille), and every Ready must follow a look that found all
    std::set<uint32_t> there;
    std::mt19937* mix = nullptr;
    uint32_t presentPerMille = 0;
    bool lastLookAll = false;
    uint32_t readies = 0;
    bool readyWithoutAll = false;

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

    // Dungeons-4 WJ3: the hindrances at the join, each from a second on until another. The lead's is the asker's guid
    enum class Hindrance : uint8_t
    {
        Away,  // between two maps
        Air,   // on a taxi
        Dead   // a lasting one (of the lead: it is offline)
    };
    struct Spell
    {
        uint32_t from = 0;
        uint32_t until = 0;
        Hindrance what = Hindrance::Away;
    };
    bool joining = false;  // the join looks at the hindrances, as the manager's
    std::map<uint32_t, std::vector<Spell>> spells;
    std::map<uint32_t, uint32_t> joinedAt;
    std::map<uint32_t, uint32_t> lostAt;
    std::map<uint32_t, uint32_t> firstWait;
    uint32_t waits = 0;
    bool joinHonest = true;     // joins only with a clear way, or on a flight that waited its whole time
    bool lossHonest = true;     // losses only by a lasting hindrance or after the whole wait
    bool presentWaits = false;  // the party was looked for at its meeting place while a join waited

    bool Has(uint32_t guid, Hindrance what) const
    {
        auto const it = spells.find(guid);
        return it != spells.end() &&
               std::any_of(it->second.begin(), it->second.end(), [this, what](Spell const& spell)
                           { return spell.what == what && spell.from <= now && now < spell.until; });
    }

    bool Clear(uint32_t asker, uint32_t guid) const
    {
        for (uint32_t const who : {asker, guid})
            for (Hindrance const what : {Hindrance::Away, Hindrance::Air, Hindrance::Dead})
                if (Has(who, what))
                    return false;
        return true;
    }

    // AssemblyMgr::Join without the game: the same looks, a join is a mark
    void JoinAll(Request const& request, std::vector<uint32_t> const& guids)
    {
        Request* live = desk.Find(request.asker);
        if (!live)
            return;
        uint32_t const asker = live->asker;
        LeadFacts const lead{!Has(asker, Hindrance::Dead), !Has(asker, Hindrance::Away), true, false,
                             Has(asker, Hindrance::Air)};
        for (uint32_t const guid : guids)
        {
            auto const seat = std::find_if(live->slots.begin(), live->slots.end(),
                                           [guid](Slot const& slot) { return slot.member == guid; });
            if (seat == live->slots.end())
                continue;
            TakerFacts taker;
            taker.known = true;
            taker.inWorld = !Has(guid, Hindrance::Away);
            taker.alive = !Has(guid, Hindrance::Dead);
            taker.inTheAir = Has(guid, Hindrance::Air);
            JoinLook const look = LookAtJoin(*seat, lead, taker, now);
            bool const waited = firstWait.count(guid) && now >= firstWait[guid] + JOIN_WAIT_SECONDS;
            bool const away = Has(asker, Hindrance::Away) || Has(guid, Hindrance::Away);
            bool const dead = Has(asker, Hindrance::Dead) || Has(guid, Hindrance::Dead);
            if (look.step == JoinStep::Wait)
            {
                ++waits;
                firstWait.emplace(guid, now);
            }
            else if (look.step == JoinStep::Join)
            {
                joinHonest = joinHonest && (Clear(asker, guid) || (waited && !away && !dead));
                joinedAt[guid] = now;
            }
            else
            {
                lossHonest = lossHonest && (dead || (waited && away));
                lostAt[guid] = now;
                Lose(*live, guid, now, tuning);
            }
        }
        if (!Live(*live))
            Close(asker, live->reason, live->step);
    }

    void Taken(Request const& request, std::vector<uint32_t> const& guids)
    {
        taken.push_back(guids);
        takenLive = takenLive && Live(request);
        if (joining)
        {
            JoinAll(request, guids);
            return;
        }
        if (loseTaken)
            if (Request* live = desk.Find(request.asker))
                Lose(*live, guids.front(), now, tuning);
    }

    void Withdraw(uint32_t) { ++withdrawals; }
    void StepStarted(Request const&) {}

    // PvE development WPE31: a raid's waves
    uint32_t waves = 0;
    std::vector<size_t> filled;  // the raid's size, per Filled call
    std::vector<uint32_t> leftOut;
    uint32_t regroups = 0;
    void WaveOver(Request const&) { ++waves; }
    void Filled(Request const& request) { filled.push_back(RaidCrew(request).size()); }
    void Regroup(Request const&, std::vector<uint32_t> const& leave)
    {
        ++regroups;
        leftOut.insert(leftOut.end(), leave.begin(), leave.end());
    }

    std::vector<uint32_t> Present(Request const& request)
    {
        presentWaits = presentWaits || AnyJoining(request);
        std::vector<uint32_t> present;
        std::vector<uint32_t> party = {request.asker};
        for (Slot const& slot : request.slots)
            if (slot.member)
                party.push_back(slot.member);
        if (InWaves(request.kind))
        {
            party.clear();
            for (RaidMember const& member : RaidCrew(request))
                party.push_back(member.guid);
        }
        for (uint32_t const guid : party)
            if (mix ? (*mix)() % 1000 < presentPerMille : there.count(guid) > 0)
                present.push_back(guid);
        lastLookAll = present.size() == party.size();
        return present;
    }

    // Dungeons WD5c, WS3b: the purpose as the manager keeps it, when a case gives one (Move, End, HandOver), and the
    // run's deadline a dungeon's hand-over gives it
    GroupPurposeRules::Book* book = nullptr;
    uint32_t runSeconds = 600;
    std::map<uint32_t, uint32_t> handovers;
    std::map<uint32_t, uint32_t> handedAt;

    // GroupPurposeMgr::Move(asker, Ready): a meet ends Done there, and its end finishes the request; a dungeon's or an
    // elite request's purpose stays at Ready
    void Ready(uint32_t asker)
    {
        ++readies;
        readyWithoutAll = readyWithoutAll || !lastLookAll;
        Request const* request = desk.Find(asker);
        bool const ends = !request || GroupPurposeRules::EndsAtReady(request->kind);
        if (book)
            book->Move(asker, State::Ready);
        if (ends)
        {
            if (book)
                book->End(asker, EndReason::Done);
            End(asker, EndReason::Done, 0);
        }
    }
    // The manager's HandOver: the step's offers out, the request out of the desk, the purpose handed over (a dungeon
    // with the run's deadline, an elite party as questing: no deadline)
    void HandOver(uint32_t asker)
    {
        ++withdrawals;
        std::optional<Request> const handed = desk.HandOver(asker);
        if (!handed)
            return;
        ++handovers[asker];
        handedAt[asker] = now;
        if (book)
            book->HandOver(asker, handed->kind == Kind::Dungeon ? now + runSeconds : 0, now);
    }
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
    Check(order.target == 0, "want without a target: none");
    Check(ParseWant("dungeon d50-60 4 0 1 2 3 600 30", order).empty() && order.seconds == 600 && order.target == 30 &&
              order.kind == Kind::Dungeon,
          "want with seconds and a target");
    Check(ParseWant("dungeon d50-60 4 0 1 2 3 600", order).empty() && order.target == 0,
          "a dungeon want without a target: target 0, the earlier one not kept");
    Check(!ParseWant("dungeon d50-60 4 0 1 2 3 600 x", order).empty(), "a non-number target refused");
    Check(!ParseWant("dungeon d50-60 4 0 1 2 3 600 30 1", order).empty(), "a tenth word refused");
    Check(ParseWant("raid - 34 0 1 2 3 7200 48", order).empty() && order.kind == Kind::Raid && order.target == 48 &&
              order.seconds == 7200 && order.needs == "34 d1-1",
          "a raid names its steps and its row, its slots are the row's");
    WantOrder const guilds = RaidWant(48, 0, 1.0f, 2.0f, 3.0f);
    Request guildRaid;
    Check(ParseNeeds(guilds.needs, guildRaid) && guildRaid.steps == (STEP_MASK & ~StepBit(Step::Who)) &&
              guilds.kind == Kind::Raid && guilds.target == 48 && !guilds.seconds,
          "a guild's raid: every step but who, the family's deadline");
    Check(!ParseWant("raid d60-60 34 0 1 2 3 7200 48", order).empty() &&
              !ParseWant("raid - 34 0 1 2 3 7200", order).empty() &&
              !ParseWant("meet - 34 0 1 2 3 7200 48", order).empty(),
          "a raid with slots or without its row, and a - of another kind, are refused");
    Check(ParseWant("meet d60-60 12345 0 1 2 3", order).empty() && order.needs == "12345 d60-60", "all five steps");
    Check(!ParseWant("raids d60-60 1 0 1 2 3", order).empty(), "unknown kind refused");
    Check(!ParseWant("meet d60-60 21 0 1 2 3", order).empty(), "steps out of order refused");
    Check(!ParseWant("meet x60-60 1 0 1 2 3", order).empty(), "unknown role refused");
    Check(!ParseWant("meet d60-60:44 1 0 1 2 3", order).empty(), "a filled slot refused");
    Check(!ParseWant("meet d60-60 1 0 1 2", order).empty(), "missing place refused");
    Check(!ParseWant("meet d60-60 1 0 1 2 3 0", order).empty(), "zero seconds refused");
    Check(!ParseWant("meet d60-60 1 0 1 y 3", order).empty(), "non-number refused");
    // WS3b: a target after the seconds (an elite request's quest)
    Check(ParseWant("elite a10-20 123 1 2 3 4 90 1488", order).empty() && order.kind == Kind::EliteQuest &&
              order.seconds == 90 && order.target == 1488 && order.needs == "123 a10-20",
          "an elite want with seconds and target");
    Check(ParseWant("meet a1-80 34 0 1 2 3 90", order).empty() && order.target == 0, "no target: 0");
    Check(!ParseWant("elite a10-20 123 1 2 3 4 90 x", order).empty() &&
              !ParseWant("elite a10-20 123 1 2 3 4 90 1 2", order).empty(),
          "a non-number target or a word too many refused");
    // WS3b: the planner's elite want, steps friends, guild, earshot; its needs read back as open any-role slots
    WantOrder const elite = EliteWant(1488, 2, 25, 29, 1, 10.0f, 20.0f, 30.0f);
    Request read;
    Check(elite.kind == Kind::EliteQuest && elite.target == 1488 && elite.seconds == 0 && elite.map == 1 &&
              elite.x == 10.0f && elite.needs == "123 a25-29,a25-29" && ParseNeeds(elite.needs, read) &&
              read.slots.size() == 2 && read.slots[1].role == Role::Any && read.slots[1].minLevel == 25 &&
              read.slots[1].maxLevel == 29 &&
              read.steps == (StepBit(Step::Friends) | StepBit(Step::Guild) | StepBit(Step::Earshot)),
          "the planner's elite want: two any-role slots in the band, friends to earshot, the family's deadline");
    Check(EliteWant(7, 1, 0, 0, 0, 0.0f, 0.0f, 0.0f).needs == "123 a1-1" &&
              EliteWant(7, 1, 30, 20, 0, 0.0f, 0.0f, 0.0f).needs == "123 a30-30",
          "the elite band never starts below 1 nor ends below its start");
    // Outdoor-pvp-objectives WOP22
    WantOrder const party = ObjectiveWant(3518, 4, 64, 80, 530, 1.0f, 2.0f, 3.0f);
    Check(party.kind == Kind::Objective && party.target == 3518 && party.needs == "1234 a64-80,a64-80,a64-80,a64-80" &&
              ParseNeeds(party.needs, read) && read.slots.size() == 4,
          "an objective's want: any roles, asked up to the zone");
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
// The step's takes reach the join (Taken) once, at the step's end, only for a live request; a join that fails loses
// the bot and its slot is sought again
void Takes()
{
    Tuning const tuning = ShortTuning(10);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks(desk, memory, tuning);
    uint32_t const now = 1000;
    hooks.now = now;
    Start start = Start::Invalid;
    Request const request = MakeRequest(7, "3 d10-20,d10-20", now, 60, memory, tuning, start);
    desk.Add(request, now);
    hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 3;
    LookAt(desk, 7, now, tuning, 2, hooks);
    Request* live = desk.Find(7);
    uint32_t const serial = live ? live->serial : 0;
    uint8_t const damage = RoleBit(Role::Damage);
    bool const counted = live &&
                         Receive(*live, {100000, serial, true, 8, 15, 1.0f, damage}, now + 1) == Heard::Counted &&
                         Receive(*live, {100001, serial, true, 8, 15, 2.0f, damage}, now + 1) == Heard::Counted;
    Check(counted && hooks.taken.empty(), "takes are only recorded while the step runs");
    hooks.now = now + 1;
    LookAt(desk, 7, now + 1, tuning, 2, hooks);
    live = desk.Find(7);
    Check(hooks.taken.size() == 1 && hooks.taken[0] == std::vector<uint32_t>{100000, 100001} && hooks.takenLive &&
              live && live->state == State::Gathering && desk.Holds(),
          "takes that fill the party end the step early and reach the join once");
    hooks.now = now + 2;
    LookAt(desk, 7, now + 2, tuning, 2, hooks);
    Check(hooks.taken.size() == 1, "no second join for the same takes");

    // A join that fails: the bot is lost, its slot sought again from the first step
    Desk second;
    SimHooks failing(second, memory, tuning);
    failing.now = now;
    failing.loseTaken = true;
    second.Add(MakeRequest(8, "34 d10-20", now, 60, memory, tuning, start), now);
    failing.candidates[8][static_cast<uint8_t>(Step::Earshot)] = 1;
    failing.candidates[8][static_cast<uint8_t>(Step::Zone)] = 1;
    LookAt(second, 8, now, tuning, 2, failing);
    live = second.Find(8);
    bool const took = live && Receive(*live, {failing.nextGuid - 1, live->serial, true, 8, 15, 1.0f, damage},
                                      now + 1) == Heard::Counted;
    failing.now = now + 1;
    LookAt(second, 8, now + 1, tuning, 2, failing);
    live = second.Find(8);
    Check(took && failing.taken.size() == 1 && live && live->state == State::Assembling && OpenSlots(*live) == 1 &&
              live->step == Step::Earshot && live->lost.size() == 1 && second.Holds(),
          "a failed join loses the bot: back to Assembling at the first step");
    Check(live && live->offersMade && failing.steps[8].size() == 2 && !live->offered.empty(),
          "the new round's offers go out in the same look as the failed join");

    // At the deadline no take reaches the join
    Desk third;
    SimHooks late(third, memory, tuning);
    late.now = now;
    third.Add(MakeRequest(9, "3 d10-20", now, 5, memory, tuning, start), now);
    late.candidates[9][static_cast<uint8_t>(Step::Earshot)] = 1;
    LookAt(third, 9, now, tuning, 2, late);
    live = third.Find(9);
    if (live)
        Receive(*live, {late.nextGuid - 1, live->serial, true, 8, 15, 1.0f, damage}, now + 1);
    late.now = now + 5;
    LookAt(third, 9, now + 5, tuning, 2, late);
    Check(late.taken.empty() && !third.Find(9) && late.how[9] == EndReason::Deadline, "no join after the deadline");
}

// PvE development WPE31: a raid through the looks. `perStep` bots are offered at each earshot step and all take; a look
// a second, for at most `seconds`; the raid is over when the desk has it no more
struct RaidRun
{
    explicit RaidRun(uint32_t perStep, uint32_t seconds) : hooks(desk, memory, tuning), end(now + seconds)
    {
        tuning.raidGatherSeconds = 30;
        hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = perStep;
        Request request;
        request.asker = 7;
        request.kind = Kind::Raid;
        request.target = 48;
        request.steps = StepBit(Step::Earshot);
        request.deadline = end;
        request.raid.seats = {40, 36, 3, 5, 8, 12, 60, 60};
        begun = BeginRaid(request, Role::Damage, memory, now, tuning) == Start::Ok && desk.Add(request, now);
    }

    // Looks until the request is gone or `until` says so; every bot but those in `late` goes to the meeting place
    template <typename Until>
    void Look(Until const& until)
    {
        for (; now <= end && desk.Find(7) && !until(); ++now)
        {
            hooks.now = now;
            Request* request = desk.Find(7);
            // A copy: the last answer changes nothing in the map, but Receive writes the offers
            std::vector<uint32_t> offered;
            for (auto const& [guid, offer] : request->offered)
                offered.push_back(guid);
            for (uint32_t const guid : offered)
                Receive(*request, {guid, request->serial, true, 1, 60, 1.0f, SPEC_ROLES}, now);
            if (!offered.empty())
                desk.Schedule(7, now);
            for (RaidMember const& member : RaidCrew(*request))
                if (!late.count(member.guid))
                    hooks.there.insert(member.guid);
            for (uint32_t const asker : desk.Due(now))
                LookAt(desk, asker, now, tuning, 2, hooks);
            holds = holds && desk.Holds();
        }
    }

    Tuning tuning = ShortTuning(10);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks;
    uint32_t now = 1000;
    uint32_t end;
    std::set<uint32_t> late;
    bool begun = false;
    bool holds = true;
};

void Raids()
{
    auto const never = [] { return false; };

    RaidRun full(20, 600);
    full.Look(never);
    size_t seated = 0;
    for (std::vector<uint32_t> const& taken : full.hooks.taken)
        seated += taken.size();
    Check(full.begun && full.hooks.waves == 4 && full.hooks.filled == std::vector<size_t>{40} && seated == 39 &&
              full.hooks.readies == 1 && full.hooks.handovers[7] == 1 && !full.hooks.readyWithoutAll && full.holds &&
              full.now < 1060,
          "a raid of 40 fills in four waves, gathers once and is handed over");

    // A last step that seats nobody: no join tells the desk that the wave is over
    RaidRun nobody(0, 600);
    nobody.Look(never);
    Check(nobody.hooks.taken.empty() && nobody.hooks.waves == 1 && nobody.hooks.finishes[7] == 1 &&
              nobody.hooks.how[7] == EndReason::Failed && nobody.holds,
          "a wave that seats nobody ends the raid failed at once");

    // Late members are left out and replaced once
    RaidRun late(20, 600);
    late.Look([&late] { return !late.hooks.filled.empty(); });
    std::vector<RaidMember> const crew = RaidCrew(*late.desk.Find(7));
    for (size_t index = 0; index < 3; ++index)
    {
        late.late.insert(crew[crew.size() - 1 - index].guid);
        late.hooks.there.erase(crew[crew.size() - 1 - index].guid);
    }
    late.Look(never);
    Check(late.hooks.regroups == 1 && late.hooks.leftOut.size() == 3 &&
              std::set<uint32_t>(late.hooks.leftOut.begin(), late.hooks.leftOut.end()) == late.late &&
              late.hooks.filled == std::vector<size_t>{40, 40} && late.hooks.handovers[7] == 1 && late.holds,
          "late members leave and their seats are filled once more");

    // The purpose's end from outside while it seeks (a cancel) takes the request out
    RaidRun cancelled(20, 600);
    cancelled.Look([&cancelled] { return cancelled.hooks.waves == 2; });
    bool const there = cancelled.desk.Find(7) != nullptr;
    cancelled.hooks.Close(7, EndReason::Cancelled, Step::None);
    cancelled.Look(never);
    Check(there && !cancelled.desk.Find(7) && cancelled.hooks.finishes[7] == 1 && cancelled.hooks.filled.empty() &&
              !cancelled.memory.Size(),
          "a cancelled raid is gone and not remembered as failed");

    // WPE36: the asker is between two maps when the first wave is over. The wave waits for its joins
    RaidRun held(20, 600);
    held.hooks.joining = true;
    held.hooks.spells[7] = {{held.now, held.now + 5, SimHooks::Hindrance::Away}};
    uint32_t const back = held.now + 5;
    held.Look([&held] { return held.hooks.waves == 1; });
    Check(held.hooks.waits && held.hooks.joinedAt.size() == MAX_SLOTS && held.now > back && held.hooks.lostAt.empty(),
          "a raid's wave goes aboard only when its last member joined");
    held.Look(never);
    Check(held.hooks.waves == 4 && held.hooks.filled == std::vector<size_t>{40} && held.hooks.joinedAt.size() == 39 &&
              held.hooks.handovers[7] == 1 && !held.hooks.presentWaits && held.holds,
          "and the raid fills as without the wait");

    // Its asker never comes: the second gathering's time ends it
    RaidRun alone(20, 600);
    alone.late.insert(7);
    alone.Look(never);
    Check(alone.hooks.how[7] == EndReason::LostMember && alone.hooks.finishes[7] == 1 && !alone.hooks.readies &&
              alone.holds && alone.memory.Size() == 1,
          "a raid whose asker never comes ends lost_member and is remembered");
}

// A hold (the asker not seen yet) uses none of the step's time: it starts with the offers; the round's asked bots
// stay asked
void HoldRestarts()
{
    Tuning const tuning = ShortTuning(10);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks(desk, memory, tuning);
    uint32_t const now = 1000;
    hooks.now = now;
    Start start = Start::Invalid;
    desk.Add(MakeRequest(7, "34 d10-20", now, 120, memory, tuning, start), now);
    hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
    hooks.candidates[7][static_cast<uint8_t>(Step::Zone)] = 1;
    hooks.visibleAt[7] = now + 15;
    Request* live = desk.Find(7);
    if (live)
        live->asked.insert(77);
    LookAt(desk, 7, now, tuning, 2, hooks);
    live = desk.Find(7);
    Check(live && live->held && !live->offersMade && live->stepEnds == now + 10, "a hold makes no offers");
    hooks.now = now + 15;
    LookAt(desk, 7, now + 15, tuning, 2, hooks);
    live = desk.Find(7);
    Check(live && !live->held && live->offersMade && live->step == Step::Earshot && live->stepEnds == now + 25 &&
              live->asked.count(77) && live->offered.size() == 2 && desk.Holds(),
          "after a hold the step's time starts with its offers, the asked stay asked");
    hooks.now = now + 24;
    LookAt(desk, 7, now + 24, tuning, 2, hooks);
    live = desk.Find(7);
    Check(live && live->step == Step::Earshot, "the step waits its full time after the hold");
    hooks.now = now + 25;
    LookAt(desk, 7, now + 25, tuning, 2, hooks);
    live = desk.Find(7);
    Check(live && live->step == Step::Zone, "then the next step");
}

// The step city (WS12e): the offers wait for the asker's arrival, far longer than the step's seconds; the step's time
// starts then. An asker that never arrives ends by the request's deadline
void CityWaitsForArrival()
{
    Tuning const tuning = ShortTuning(10);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks(desk, memory, tuning);
    uint32_t const now = 1000;
    Start start = Start::Invalid;
    desk.Add(MakeRequest(7, "5 d10-20", now, 120, memory, tuning, start), now);
    hooks.candidates[7][static_cast<uint8_t>(Step::City)] = 1;
    hooks.visibleAt[7] = now + 60;
    bool kept = true;
    for (uint32_t t = now; t < now + 60; t += 2)
    {
        hooks.now = t;
        LookAt(desk, 7, t, tuning, 2, hooks);
        Request const* held = desk.Find(7);
        kept = kept && held && held->step == Step::City && held->held && !held->offersMade;
    }
    Check(kept, "city: held past the step's seconds until the arrival");
    hooks.now = now + 60;
    LookAt(desk, 7, now + 60, tuning, 2, hooks);
    Request const* live = desk.Find(7);
    Check(live && live->offersMade && live->offered.size() == 1 && live->stepEnds == now + 70 && desk.Holds(),
          "city: the step's time starts at the arrival");

    desk.Add(MakeRequest(8, "5 d10-20", now, 120, memory, tuning, start), now);
    hooks.visibleAt[8] = now + 10000;
    for (uint32_t t = now; t <= now + 120 && desk.Find(8); t += 2)
    {
        hooks.now = t;
        LookAt(desk, 8, t, tuning, 2, hooks);
    }
    Check(!desk.Find(8) && hooks.how[8] == EndReason::Deadline && hooks.finishedAt[8] <= now + 120,
          "city: no arrival ends by the deadline");
}

// Dungeons-4 WJ30: the last call passed over (the hooks have no candidate there) ends the request in the same look
void LastCallPassedOver()
{
    Tuning const tuning = ShortTuning(10);
    FailedMemory memory;
    Desk desk;
    SimHooks hooks(desk, memory, tuning);
    uint32_t const now = 1000;
    Start start = Start::Invalid;
    desk.Add(MakeRequest(7, "6 d10-20", now, 120, memory, tuning, start), now);
    hooks.now = now;
    LookAt(desk, 7, now, tuning, 2, hooks);
    Check(start == Start::Ok && !desk.Find(7) && hooks.how[7] == EndReason::Failed &&
              hooks.failedStep[7] == static_cast<uint8_t>(Step::Who),
          "who: a passed-over last call ends the request at once");
}

// A filled request on its own desk: asker 7, two damage slots taken by 100000 and 100001 at now + 1
Desk FilledDesk(SimHooks& hooks, uint32_t now, uint32_t seconds)
{
    Desk desk;
    Start start = Start::Invalid;
    desk.Add(MakeRequest(7, "3 d10-20,d10-20", now, seconds, hooks.memory, hooks.tuning, start), now);
    return desk;
}

void TakeAll(Desk& desk, SimHooks& hooks, uint32_t now)
{
    uint8_t const damage = RoleBit(Role::Damage);
    hooks.now = now;
    LookAt(desk, 7, now, hooks.tuning, 2, hooks);
    if (Request* live = desk.Find(7))
        for (auto const& [guid, offered] : live->offered)
            Receive(*live, {guid, live->serial, true, 8, 15, 1.0f, damage}, now);
    hooks.now = now + 1;
    LookAt(desk, 7, now + 1, hooks.tuning, 2, hooks);
}

// Gathering (WS12d): a filled request is looked at every GATHER_LOOK_SECONDS for who stands at the meeting place;
// all there is Ready, which ends a meet Done; the deadline ends one that never gathers
void Gathering()
{
    Tuning const tuning = ShortTuning(10);
    FailedMemory memory;
    uint32_t const now = 1000;
    Desk placeholder;
    SimHooks hooks(placeholder, memory, tuning);
    Desk desk = FilledDesk(hooks, now, 60);
    SimHooks gather(desk, memory, tuning);
    gather.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
    TakeAll(desk, gather, now);
    Request* live = desk.Find(7);
    Check(live && live->state == State::Gathering && desk.Holds() && desk.Due(now + 2).empty() &&
              desk.Due(now + 3) == std::vector<uint32_t>{7},
          "a filled request is looked at GATHER_LOOK_SECONDS later");
    gather.there = {7, 100000};
    gather.now = now + 3;
    LookAt(desk, 7, now + 3, tuning, 2, gather);
    gather.there = {7, 100001};
    gather.now = now + 5;
    desk.Due(now + 5);
    LookAt(desk, 7, now + 5, tuning, 2, gather);
    live = desk.Find(7);
    Check(live && live->state == State::Gathering && gather.readies == 0 && desk.Holds() && desk.Due(now + 6).empty() &&
              desk.Due(now + 7) == std::vector<uint32_t>{7},
          "one that came and went again: still gathering, the next look two seconds on");
    gather.there = {7, 100000, 100001};
    gather.now = now + 7;
    LookAt(desk, 7, now + 7, tuning, 2, gather);
    Check(!desk.Find(7) && gather.readies == 1 && gather.finishes[7] == 1 && gather.how[7] == EndReason::Done &&
              !memory.Blocks(7, Kind::Meet, 0, now + 8) && desk.Holds(),
          "all there: Ready, the meet ends done once and is not remembered as failed");

    // Ready did not reach the purpose (no purpose to move): the ended request still reaches Finish through Close
    Desk lone = FilledDesk(hooks, now, 60);
    SimHooks noPurpose(lone, memory, tuning);
    noPurpose.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
    TakeAll(lone, noPurpose, now);
    struct NoReady : SimHooks
    {
        using SimHooks::SimHooks;
        void Ready(uint32_t) { ++readies; }
    } stub(lone, memory, tuning);
    stub.there = {7, 100000, 100001};
    stub.now = now + 3;
    LookAt(lone, 7, now + 3, tuning, 2, stub);
    Check(!lone.Find(7) && stub.readies == 1 && stub.finishes[7] == 1 && stub.how[7] == EndReason::Done,
          "a request ended at Ready reaches Desk::Finish once without the purpose's end");
    Check(!lone.Finish(7, EndReason::Done, 0, memory, now + 4, tuning), "a second Finish finds nothing");

    // A dungeon (dungeons WD5c): all there is Ready, and the request is handed over, not ended: no Finish, nothing
    // remembered, nothing scheduled; the purpose lives on at Ready with no needs and the run's deadline
    {
        FailedMemory runMemory;
        SimHooks maker(placeholder, runMemory, tuning);
        Desk run = FilledDesk(maker, now, 60);
        run.Find(7)->kind = Kind::Dungeon;
        GroupPurposeRules::Book book;
        GroupPurposeRules::Purpose purpose;
        purpose.asker = 7;
        purpose.group = 30;
        purpose.kind = Kind::Dungeon;
        purpose.state = State::Gathering;  // the manager's join moved it there (not modelled here)
        purpose.deadline = now + 60;
        purpose.needs = "3 d10-20,d10-20";
        purpose.step = 3;
        Check(book.Set(purpose, now) == GroupPurposeRules::Book::Result::Ok, "a dungeon purpose set");
        SimHooks handing(run, runMemory, tuning);
        handing.book = &book;
        handing.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
        TakeAll(run, handing, now);
        Check(run.Find(7) && run.Find(7)->state == State::Gathering && book.ByAsker(7)->state == State::Gathering,
              "a dungeon request gathers like a meet");
        handing.there = {7, 100000, 100001};
        handing.now = now + 3;
        LookAt(run, 7, now + 3, tuning, 2, handing);
        GroupPurposeRules::Purpose const* kept = book.ByAsker(7);
        Check(!run.Find(7) && handing.readies == 1 && handing.handovers[7] == 1 && handing.finishes[7] == 0 &&
                  !runMemory.Blocks(7, Kind::Dungeon, 0, now + 4) && run.Holds() && run.Due(now + 100).empty(),
              "a dungeon at Ready: handed over once, not ended, not remembered, nothing scheduled");
        Check(kept && kept->state == State::Ready && kept->needs.empty() && kept->step == 0 &&
                  kept->deadline == now + 3 + handing.runSeconds && book.Due(now + 60).empty() && book.Holds(),
              "its purpose lives on at Ready: no needs, the run's deadline, not due at the old one");
        Check(!run.HandOver(7), "a second hand-over finds nothing");

        // Ready through Advance: a step over with nobody placed and everyone already there hands over too (the
        // purpose moves to Ready first)
        Desk late = FilledDesk(maker, now, 60);
        late.Find(7)->kind = Kind::Dungeon;
        GroupPurposeRules::Book lateBook;
        Check(lateBook.Set(purpose, now) == GroupPurposeRules::Book::Result::Ok, "a second dungeon purpose set");
        SimHooks advancing(late, runMemory, tuning);
        advancing.book = &lateBook;
        advancing.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
        TakeAll(late, advancing, now);
        Request* filled = late.Find(7);
        Check(filled && filled->state == State::Gathering, "the second request is filled");
        if (filled)
        {
            filled->state = State::Assembling;
            filled->askerArrived = true;
            for (Slot& slot : filled->slots)
                slot.arrived = true;
            filled->offered.clear();
            filled->offersMade = true;
            filled->stepEnds = now + 2;
        }
        advancing.now = now + 2;
        LookAt(late, 7, now + 2, tuning, 2, advancing);
        Check(!late.Find(7) && advancing.readies == 1 && advancing.handovers[7] == 1 && advancing.finishes[7] == 0 &&
                  lateBook.ByAsker(7) && lateBook.ByAsker(7)->state == State::Ready &&
                  lateBook.ByAsker(7)->needs.empty() && late.Holds(),
              "Ready through Advance: Ready first, then handed over");
    }

    // WS3b: a questing group's purpose reopened as an elite request: all there is Ready, and the request is handed
    // over, not ended: no Finish, nothing remembered, nothing scheduled; the purpose quests on at Ready with no needs
    // and no deadline, its group kept, and the group's own members are never the request's to lose
    {
        FailedMemory eliteMemory;
        SimHooks maker(placeholder, eliteMemory, tuning);
        Desk elite = FilledDesk(maker, now, 60);
        elite.Find(7)->kind = Kind::EliteQuest;
        GroupPurposeRules::Book book;
        GroupPurposeRules::Purpose questing;
        questing.asker = 7;
        questing.group = 30;
        questing.kind = Kind::Questing;
        questing.state = State::Ready;
        Check(book.Set(questing, now) == GroupPurposeRules::Book::Result::Ok, "a questing group's purpose");
        GroupPurposeRules::Purpose request;
        request.kind = Kind::EliteQuest;
        request.deadline = now + 60;
        request.needs = "3 d10-20,d10-20";
        request.step = 3;
        Check(book.Reopen(7, request, now) && book.ByAsker(7)->state == State::Assembling, "it reopens as the request");
        SimHooks handing(elite, eliteMemory, tuning);
        handing.book = &book;
        handing.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
        handing.now = now;
        LookAt(elite, 7, now, tuning, 2, handing);
        Request* asking = elite.Find(7);
        Check(asking && !Lose(*asking, 555, now, tuning) && OpenSlots(*asking) == 2,
              "a member the group had before is not the request's to lose");
        for (auto const& [guid, offered] : asking->offered)
            Receive(*asking, {guid, asking->serial, true, 8, 15, 1.0f, RoleBit(Role::Damage)}, now);
        handing.now = now + 1;
        LookAt(elite, 7, now + 1, tuning, 2, handing);
        book.Move(7, State::Gathering);  // the manager's join moves it (not modelled here)
        Check(elite.Find(7) && elite.Find(7)->state == State::Gathering, "the elite request gathers like a meet");
        handing.there = {7, 100000, 100001};
        handing.now = now + 4;
        LookAt(elite, 7, now + 4, tuning, 2, handing);
        GroupPurposeRules::Purpose const* kept = book.ByAsker(7);
        Check(!elite.Find(7) && handing.readies == 1 && handing.handovers[7] == 1 && handing.finishes[7] == 0 &&
                  !eliteMemory.Blocks(7, Kind::EliteQuest, 0, now + 5) && elite.Holds() && elite.Due(now + 100).empty(),
              "an elite request at Ready: handed over once, not ended, not remembered, nothing scheduled");
        Check(kept && kept->kind == Kind::Questing && kept->state == State::Ready && kept->needs.empty() &&
                  kept->step == 0 && kept->deadline == 0 && kept->group == 30 && book.Holds(),
              "its purpose quests on at Ready: no needs, no deadline, still its group's");
        Check(!elite.HandOver(7), "a second hand-over finds nothing");

        // Ready through Advance: a step over with nobody placed and everyone already there hands over too (the
        // purpose moves to Ready first)
        Desk late = FilledDesk(maker, now, 60);
        late.Find(7)->kind = Kind::EliteQuest;
        GroupPurposeRules::Book lateBook;
        GroupPurposeRules::Purpose lone;
        lone.asker = 7;
        lone.kind = Kind::EliteQuest;
        lone.deadline = now + 60;
        lone.needs = request.needs;
        Check(lateBook.Set(lone, now) == GroupPurposeRules::Book::Result::Ok && lateBook.AttachGroup(7, 31) &&
                  lateBook.Move(7, State::Gathering),
              "a lone asker's elite purpose with the group assembly made");
        SimHooks advancing(late, eliteMemory, tuning);
        advancing.book = &lateBook;
        advancing.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
        TakeAll(late, advancing, now);
        Request* filled = late.Find(7);
        Check(filled && filled->state == State::Gathering, "the second request is filled");
        if (filled)
        {
            filled->state = State::Assembling;
            filled->askerArrived = true;
            for (Slot& slot : filled->slots)
                slot.arrived = true;
            filled->offered.clear();
            filled->offersMade = true;
            filled->stepEnds = now + 2;
        }
        advancing.now = now + 2;
        LookAt(late, 7, now + 2, tuning, 2, advancing);
        Check(!late.Find(7) && advancing.readies == 1 && advancing.handovers[7] == 1 && advancing.finishes[7] == 0 &&
                  lateBook.ByAsker(7) && lateBook.ByAsker(7)->kind == Kind::Questing &&
                  lateBook.ByAsker(7)->state == State::Ready && lateBook.ByAsker(7)->needs.empty() && late.Holds(),
              "Ready through Advance: Ready first, then handed over as questing");
    }

    // Never all there: the deadline ends it through the look
    Desk never = FilledDesk(hooks, now, 9);
    SimHooks absent(never, memory, tuning);
    absent.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
    TakeAll(never, absent, now);
    for (uint32_t at = now + 2; at <= now + 9; ++at)
    {
        absent.now = at;
        absent.there = {7};
        for (uint32_t const asker : never.Due(at))
            LookAt(never, asker, at, tuning, 2, absent);
    }
    Check(!never.Find(7) && absent.readies == 0 && absent.finishes[7] == 1 && absent.how[7] == EndReason::Deadline &&
              absent.finishedAt[7] == now + 9,
          "a party that never gathers ends at its deadline");
}

// Gathering against losses (WS12d): random presence per look, a member that cannot come now and then (the world
// thread's Lose, then a look at once); every request ends once, by its deadline, and Ready follows a look that found
// everyone
void GatherSearch()
{
    std::mt19937 rng(20261209);
    uint32_t gathered = 0;
    uint32_t lost = 0;
    uint32_t ready = 0;
    uint32_t handed = 0;
    bool holds = true;
    bool once = true;
    bool inTime = true;
    bool honest = true;
    for (uint32_t round = 0; round < 400; ++round)
    {
        Tuning const tuning = ShortTuning(1 + rng() % 4);
        FailedMemory memory;
        Desk desk;
        SimHooks hooks{desk, memory, tuning};
        hooks.mix = &rng;
        hooks.presentPerMille = 300 + rng() % 700;
        uint32_t const deadline = 10 + rng() % 50;
        // Dungeons WD5c, WS3b: every other round a dungeon or an elite request, which Ready hands over instead of
        // ending
        Kind const kind = round % 2 == 0 ? Kind::Meet : (round % 4 == 1 ? Kind::Dungeon : Kind::EliteQuest);
        bool const handing = kind != Kind::Meet;
        Start start = Start::Invalid;
        Request request = MakeRequest(7, "34 d10-20,d10-20", 0, deadline, memory, tuning, start);
        request.kind = kind;
        desk.Add(request, 0);
        hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 1 + rng() % 3;
        hooks.candidates[7][static_cast<uint8_t>(Step::Zone)] = 1 + rng() % 3;
        uint8_t const damage = RoleBit(Role::Damage);
        for (uint32_t now = 0; now <= deadline + 2; ++now)
        {
            hooks.now = now;
            if (Request* live = desk.Find(7))
            {
                if (live->state == State::Assembling && live->offersMade)
                    for (auto const& [guid, offered] : live->offered)
                        if (!offered.answered && rng() % 3 == 0)
                            Receive(*live, {guid, live->serial, true, 8, 15, 1.0f, damage}, now);
                if (live->state == State::Gathering)
                {
                    ++gathered;
                    if (rng() % 12 == 0)
                    {
                        // The member's trip failed: cannot_come, its slot sought again in a look at once
                        uint32_t const member = live->slots[rng() % live->slots.size()].member;
                        if (Lose(*live, member, now, tuning))
                        {
                            ++lost;
                            if (!Live(*live))
                                hooks.Close(7, live->reason, live->step);
                            else
                                LookAt(desk, 7, now, tuning, 2, hooks);
                        }
                    }
                }
            }
            // GroupPurposeMgr's pass first: a due purpose ends at its deadline
            if (Request const* live = desk.Find(7))
                if (live->deadline <= now)
                    hooks.End(7, EndReason::Deadline, 0);
            for (uint32_t const asker : desk.Due(now))
                LookAt(desk, asker, now, tuning, 2, hooks);
            holds = holds && desk.Holds();
        }
        ready += hooks.readies;
        handed += hooks.handovers[7];
        bool const readied = hooks.readies == 1;
        once = once && hooks.finishes[7] + hooks.handovers[7] == 1 && hooks.readies <= 1;
        inTime = inTime && (hooks.handovers[7] ? hooks.handedAt[7] : hooks.finishedAt[7]) <= deadline;
        if (handing)
            honest = honest && !hooks.readyWithoutAll && (hooks.handovers[7] == 1) == readied &&
                     (!readied || !memory.Blocks(7, kind, 0, deadline + 3));
        else
            honest =
                honest && !hooks.readyWithoutAll && !hooks.handovers[7] && (hooks.how[7] == EndReason::Done) == readied;
    }

    Check(holds, "gather search: the desk's invariant after every pass");
    Check(once, "gather search: every request ends or is handed over once, Ready at most once");
    Check(inTime, "gather search: every request ends or is handed over by its deadline");
    Check(honest,
          "gather search: a meet done and a dungeon or an elite request handed over only through Ready, Ready only "
          "after a look that found everyone, a handed one not remembered");
    Check(gathered > 1000 && lost > 50 && ready > 50 && handed > 20,
          "gather search: gathering, losses, readies and hand-overs exercised (" + std::to_string(gathered) + " " +
              std::to_string(lost) + " " + std::to_string(ready) + " " + std::to_string(handed) + ")");
}

// Dungeons-4 WJ3: the asker is between two maps in the second the last taker says yes
void HeldJoin()
{
    Tuning const tuning = ShortTuning(10);
    uint8_t const damage = RoleBit(Role::Damage);
    uint32_t const now = 1000;
    // How long the hindrance lasts, whose it is (0: the asker's, 1: the second taker's), its kind
    auto const run = [&](uint32_t seconds, uint32_t whose, SimHooks::Hindrance what, SimHooks& hooks, Desk& desk)
    {
        hooks.joining = true;
        hooks.now = now;
        Start start = Start::Invalid;
        desk.Add(MakeRequest(7, "3 d10-20,d10-20", now, 100, hooks.memory, tuning, start), now);
        hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 2;
        LookAt(desk, 7, now, tuning, 2, hooks);
        Request* live = desk.Find(7);
        for (uint32_t const guid : {100000u, 100001u})
            Receive(*live, {guid, live->serial, true, 8, 15, 1.0f, damage}, now + 1);
        hooks.spells[whose ? 100001 : 7] = {{now + 1, now + 1 + seconds, what}};
        desk.Schedule(7, now + 1);
        // No candidate is left for a second round
        hooks.candidates[7] = {};
    };
    auto const pass = [&](uint32_t until, SimHooks& hooks, Desk& desk)
    {
        for (uint32_t at = hooks.now + 1; at <= until; ++at)
        {
            hooks.now = at;
            for (uint32_t const asker : desk.Due(at))
                LookAt(desk, asker, at, tuning, 2, hooks);
        }
    };

    FailedMemory memory;
    {
        Desk desk;
        SimHooks hooks(desk, memory, tuning);
        run(5, 0, SimHooks::Hindrance::Away, hooks, desk);
        pass(now + 5, hooks, desk);
        Request const* live = desk.Find(7);
        Check(live && live->state == State::Gathering && JoiningOf(*live).size() == 2 && hooks.joinedAt.empty() &&
                  hooks.lostAt.empty() && FormatNeeds(*live) == "3 d10-20,d10-20",
              "held join: the takes keep their slots, nobody has joined and nothing is saved of them");
        pass(now + 8, hooks, desk);
        live = desk.Find(7);
        Check(live && hooks.joinedAt[100000] == now + 6 && hooks.joinedAt[100001] == now + 6 && !AnyJoining(*live) &&
                  FormatNeeds(*live) == "3 d10-20:100001,d10-20:100000" && !hooks.presentWaits,
              "held join: the same two join in the second the asker is back, and only then the party gathers");
    }
    {
        Desk desk;
        SimHooks hooks(desk, memory, tuning);
        run(5, 1, SimHooks::Hindrance::Away, hooks, desk);
        pass(now + 8, hooks, desk);
        Check(hooks.joinedAt[100000] == now + 1 && hooks.joinedAt[100001] == now + 6 && hooks.lostAt.empty(),
              "held join: a taker's own hindrance holds up that taker alone");
    }
    {
        Desk desk;
        SimHooks hooks(desk, memory, tuning);
        run(60, 0, SimHooks::Hindrance::Away, hooks, desk);
        pass(now + 31, hooks, desk);
        Check(hooks.lostAt[100000] == now + 31 && hooks.lostAt[100001] == now + 31 && hooks.joinedAt.empty() &&
                  hooks.how[7] == EndReason::Failed,
              "held join: after the whole wait the takers are lost, as without one");
    }
    {
        Desk desk;
        SimHooks hooks(desk, memory, tuning);
        run(60, 1, SimHooks::Hindrance::Air, hooks, desk);
        pass(now + 32, hooks, desk);
        Check(hooks.joinedAt[100001] == now + 31 && hooks.lostAt.empty(),
              "held join: a flight longer than the wait costs nobody its seat");
    }
    {
        Desk desk;
        SimHooks hooks(desk, memory, tuning);
        run(5, 0, SimHooks::Hindrance::Dead, hooks, desk);
        pass(now + 1, hooks, desk);
        Check(hooks.lostAt.size() == 2 && !hooks.waits, "held join: a lasting hindrance loses the takers at once");
    }
}

// Dungeons-4 WJ3: takes, hindrances and their ends in any order. No taker is lost to a passing hindrance before its
// whole wait, none joins during one, a waiting one joins in the first clear second, the party neither gathers nor is
// saved with one that waits, and every request ends once, by its deadline
void JoinSearch()
{
    using Hindrance = SimHooks::Hindrance;
    std::mt19937 rng(20261225);
    uint32_t joins = 0;
    uint32_t late = 0;
    uint32_t losses = 0;
    uint32_t waits = 0;
    uint32_t readies = 0;
    bool holds = true;
    bool ends = true;
    bool joinHonest = true;
    bool lossHonest = true;
    bool prompt = true;
    bool saved = true;
    bool gathers = true;
    for (uint32_t round = 0; round < 2000; ++round)
    {
        Tuning const tuning = ShortTuning(1 + rng() % 6);
        FailedMemory memory;
        Desk desk;
        SimHooks hooks{desk, memory, tuning};
        hooks.joining = true;
        hooks.mix = &rng;
        hooks.presentPerMille = 500 + rng() % 500;
        uint32_t const deadline = 10 + rng() % 90;
        auto const spell = [&rng](uint32_t from)
        {
            uint32_t const kind = rng() % 10;
            return SimHooks::Spell{from, from + 1 + (rng() % 4 ? rng() % 12 : rng() % 60),
                                   kind < 6   ? Hindrance::Away
                                   : kind < 9 ? Hindrance::Air
                                              : Hindrance::Dead};
        };
        for (uint32_t count = rng() % 4; count; --count)
            hooks.spells[7].push_back(spell(rng() % deadline));
        Start start = Start::Invalid;
        desk.Add(MakeRequest(7, "34 d10-20,d10-20,d10-20", 0, deadline, memory, tuning, start), 0);
        hooks.candidates[7][static_cast<uint8_t>(Step::Earshot)] = 1 + rng() % 4;
        hooks.candidates[7][static_cast<uint8_t>(Step::Zone)] = 1 + rng() % 4;
        for (uint32_t now = 0; now <= deadline + 2; ++now)
        {
            hooks.now = now;
            if (Request* live = desk.Find(7))
            {
                if (live->state == State::Assembling && live->offersMade)
                    for (auto const& [guid, offered] : live->offered)
                        if (!offered.answered && rng() % 3 == 0)
                        {
                            if (rng() % 3 == 0)
                                hooks.spells[guid].push_back(spell(now + rng() % 4));
                            Receive(*live, {guid, live->serial, rng() % 6 != 0, 8, 15, 1.0f, RoleBit(Role::Damage)},
                                    now);
                            if (rng() % 2)
                                desk.Schedule(7, now);
                        }
                // A member or a waiting one leaves meanwhile (the world thread's LoseMember)
                uint32_t const member = live->slots[rng() % live->slots.size()].member;
                if (member && rng() % 40 == 0 && Lose(*live, member, now, tuning))
                {
                    if (!Live(*live))
                        hooks.Close(7, live->reason, live->step);
                    else
                        LookAt(desk, 7, now, tuning, 2, hooks);
                }
            }
            if (Request const* live = desk.Find(7))
                if (live->deadline <= now)
                    hooks.End(7, EndReason::Deadline, 0);
            for (uint32_t const asker : desk.Due(now))
                LookAt(desk, asker, now, tuning, 2, hooks);
            holds = holds && desk.Holds();
            if (Request const* live = desk.Find(7))
                for (uint32_t const guid : JoiningOf(*live))
                {
                    prompt = prompt && !hooks.Clear(7, guid);
                    saved = saved && FormatNeeds(*live).find(std::to_string(guid)) == std::string::npos;
                }
        }
        for (auto const& [guid, at] : hooks.joinedAt)
            late += hooks.firstWait.count(guid) ? 1 : 0;
        joins += hooks.joinedAt.size();
        losses += hooks.lostAt.size();
        waits += hooks.waits;
        readies += hooks.readies;
        ends = ends && hooks.finishes[7] == 1 && hooks.finishedAt[7] <= deadline;
        joinHonest = joinHonest && hooks.joinHonest;
        lossHonest = lossHonest && hooks.lossHonest;
        gathers = gathers && !hooks.presentWaits && !hooks.readyWithoutAll;
    }

    Check(holds, "join search: the desk's invariant after every pass");
    Check(ends, "join search: every request ends once, by its deadline");
    Check(joinHonest, "join search: no join during a passing hindrance");
    Check(lossHonest, "join search: no taker is lost to a passing hindrance before its whole wait");
    Check(prompt, "join search: a waiting join is made in the first clear second");
    Check(saved, "join search: a waiting member is not saved");
    Check(gathers, "join search: a party gathers only when everyone joined");
    Check(joins > 1000 && late > 200 && losses > 100 && waits > 2000 && readies > 100,
          "join search: joins, late joins, losses, waits and readies exercised (" + std::to_string(joins) + " " +
              std::to_string(late) + " " + std::to_string(losses) + " " + std::to_string(waits) + " " +
              std::to_string(readies) + ")");
}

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

// An `Assembly` row's id carries the request's kind above its own id (dungeons WD5c, WS3b); a meet's ids stay
void RowIds()
{
    Check(RowId(Kind::Meet, 3) == 3 && RowId(Kind::Dungeon, 0) == 512 && RowId(Kind::Dungeon, 5) == 517 &&
              RowId(Kind::EliteQuest, 0) == 768 && RowId(Kind::EliteQuest, 2) == 770,
          "row ids: id + 256 x kind");
    Check(HANDED_OVER_CODE == GroupPurposeRules::HANDED_OVER_SLOT &&
              GroupPurposeRules::END_WORDS[GroupPurposeRules::HANDED_OVER_SLOT].empty(),
          "the hand-over's end code is no purpose end reason's");
}

// Groups and guilds WS20b (WS.80) invariant 4: the one memory of elite asks. ForEach(EliteQuest) lists exactly the
// blocks Blocks says hold, by asker and quest with their end; an expired block is left out; only failed and deadline
// ends are remembered, so a request handed over, done or cancelled blocks nobody; another kind's block is not listed
void EliteMemory()
{
    Tuning tuning;
    tuning.memorySeconds = 60;
    FailedMemory memory;
    uint32_t const now = 1000;
    auto const end = [&memory, &tuning](uint32_t asker, Kind kind, uint32_t quest, EndReason reason, uint32_t at)
    {
        Request request;
        request.asker = asker;
        request.kind = kind;
        request.target = quest;
        request.state = State::Ended;
        request.reason = reason;
        memory.Remember(request, at, tuning);
    };
    end(1, Kind::EliteQuest, 176, EndReason::Failed, now);
    end(2, Kind::EliteQuest, 176, EndReason::Deadline, now - 30);
    end(3, Kind::EliteQuest, 176, EndReason::Done, now);
    end(4, Kind::EliteQuest, 176, EndReason::Cancelled, now);
    end(5, Kind::Dungeon, 176, EndReason::Failed, now);
    end(6, Kind::EliteQuest, 177, EndReason::Failed, now - 90);  // expired at now
    auto const listed = [&memory](uint32_t at)
    {
        std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> blocks;
        memory.ForEach(Kind::EliteQuest, at, [&blocks](uint32_t asker, uint32_t quest, uint32_t until)
                       { blocks.emplace_back(asker, quest, until); });
        std::sort(blocks.begin(), blocks.end());
        return blocks;
    };
    using Block = std::tuple<uint32_t, uint32_t, uint32_t>;
    std::vector<Block> const atNow = listed(now);
    bool agrees = true;
    for (uint32_t asker = 1; asker <= 6; ++asker)
        for (uint32_t quest : {176u, 177u})
        {
            bool const inList = std::any_of(atNow.begin(), atNow.end(), [asker, quest](Block const& block)
                                            { return std::get<0>(block) == asker && std::get<1>(block) == quest; });
            agrees = agrees && inList == memory.Blocks(asker, Kind::EliteQuest, quest, now);
        }
    Check(agrees && atNow == std::vector<Block>{{1, 176, now + 60}, {2, 176, now + 30}},
          "elite memory (WS20b): ForEach lists exactly the holding blocks, a failed and a deadline end; done, "
          "cancelled, expired and another kind's are not listed");
    Check(listed(now + 30) == std::vector<Block>{{1, 176, now + 60}} && listed(now + 60).empty() &&
              !memory.Blocks(1, Kind::EliteQuest, 176, now + 60),
          "elite memory (WS20b): a block ends at its time and is listed no more");
}

// Dungeons-4 WJ2: a party handed over that never got in is remembered as a request ending in the desk is
void HandedOverMemory()
{
    Tuning const tuning;
    Request request;
    request.asker = 7;
    request.kind = Kind::Dungeon;
    request.target = 5;

    Desk held;
    FailedMemory heldMemory;
    held.Add(request, 100);
    Check(held.Finish(7, EndReason::NeverIn, 0, heldMemory, 100, tuning).has_value(), "never in: ends in the desk");

    Desk handed;
    FailedMemory handedMemory;
    handed.Add(request, 100);
    if (Request* live = handed.Find(7))
        live->state = State::Ready;  // HandsOver takes no other
    Check(handed.HandOver(7) && !handed.Finish(7, EndReason::NeverIn, 0, handedMemory, 100, tuning),
          "handed over: the end finds no request");
    if (NeverGotIn(Kind::Dungeon, EndReason::NeverIn, GroupPurposeRules::SET_OUT_STEP, false))
        handedMemory.Remember(7, request.kind, request.target, 100, tuning);
    for (FailedMemory const* memory : {&heldMemory, &handedMemory})
        Check(memory->Blocks(7, Kind::Dungeon, 5, 1899) && !memory->Blocks(7, Kind::Dungeon, 5, 1900) &&
                  !memory->Blocks(7, Kind::Dungeon, 6, 101),
              "never in: blocked for that dungeon alone, for 1,800 s");

    using GroupPurposeRules::ALL_IN_STEP;
    using GroupPurposeRules::RUN_STEP;
    using GroupPurposeRules::SET_OUT_STEP;
    Check(NeverGotIn(Kind::Dungeon, EndReason::Failed, SET_OUT_STEP, false) &&
              NeverGotIn(Kind::Dungeon, EndReason::Deadline, SET_OUT_STEP, false),
          "a failed set-out and a deadline with nobody in count");
    Check(!NeverGotIn(Kind::Dungeon, EndReason::Deadline, RUN_STEP, false) &&
              !NeverGotIn(Kind::Dungeon, EndReason::Deadline, SET_OUT_STEP, true) &&
              !NeverGotIn(Kind::Dungeon, EndReason::Failed, RUN_STEP, false) &&
              !NeverGotIn(Kind::Dungeon, EndReason::Deadline, ALL_IN_STEP, true),
          "a party whose run started, or partly in at its deadline, leaves no memory");
    Check(NeverGotIn(Kind::Dungeon, EndReason::Failed, ALL_IN_STEP, false) &&
              NeverGotIn(Kind::Dungeon, EndReason::NeverIn, ALL_IN_STEP, false),
          "all in with every start refused counts");
    Check(!NeverGotIn(Kind::Dungeon, EndReason::Done, SET_OUT_STEP, false) &&
              !NeverGotIn(Kind::Questing, EndReason::Deadline, 0, false),
          "a done end and another kind leave none");
}
}  // namespace

int main()
{
    RowIds();
    Grammar();
    Heap();
    Nobody();
    Takes();
    HoldRestarts();
    Raids();
    CityWaitsForArrival();
    LastCallPassedOver();
    Gathering();
    Search();
    GatherSearch();
    HeldJoin();
    JoinSearch();
    EliteMemory();
    HandedOverMemory();
    std::cout << "assembly-desk: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
