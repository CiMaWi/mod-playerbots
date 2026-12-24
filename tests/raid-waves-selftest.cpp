/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of a raid's seats in waves (src/Bot/RaidWaves.h, PvE development WPE31). The invariants first:
// 1. no bot is in two groups, and the request's members are the group's;
// 2. a raid never exceeds its size, nor its row's most tanks and healers;
// 3. tanks and healers first: a wave asks for a damage dealer only when it asks for every tank and healer still wanted;
// 4. every request ends or is Ready by its deadline, after at most two gatherings between restarts;
// 5. a raid at Ready has the least number, the row's least tanks and healers, and everyone there;
// 6. the needs text fits its column and reads back at every state.
// Table cases, then a search over several raids that ask one pool at once: random roles, answers, failed joins, lost
// members, late ones and restarts. The world here keeps its own groups and roles, apart from the rules it checks.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "DungeonCatalogRules.h"
#include "RaidWaves.h"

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

constexpr RaidSeats FORTY = {40, 36, 3, 5, 8, 12, 58, 60};
constexpr RaidSeats TWENTY = {20, 18, 2, 3, 4, 6, 58, 60};

size_t Asked(std::vector<Slot> const& slots, Role role)
{
    return static_cast<size_t>(
        std::count_if(slots.begin(), slots.end(), [role](Slot const& slot) { return slot.role == role; }));
}

void Waves()
{
    std::vector<Slot> const first = WaveSlots(FORTY, {0, 0, 1}, 0);
    Check(first.size() == MAX_SLOTS && Asked(first, Role::Tank) == 5 && Asked(first, Role::Healer) == 7 &&
              first.front().role == Role::Tank && first.front().minLevel == 58 && first.front().maxLevel == 60,
          "the first wave: tanks, then healers, in the row's band");
    std::vector<Slot> const second = WaveSlots(FORTY, {5, 7, 13}, 0);
    Check(second.size() == MAX_SLOTS && Asked(second, Role::Healer) == 5 && Asked(second, Role::Damage) == 7,
          "the second wave: the healers left, then damage");
    Check(WaveSlots(FORTY, {5, 12, 37}, 0).size() == 3 && WaveSlots(FORTY, {5, 12, 40}, 0).empty(),
          "the last wave asks for what is left");
    std::vector<Slot> const dry = WaveSlots(TWENTY, {2, 4, 15}, RoleBit(Role::Tank) | RoleBit(Role::Healer));
    Check(dry.size() == 5 && Asked(dry, Role::Damage) == 5, "the seats of dry roles go to damage");
    Check(WaveSlots(TWENTY, {2, 4, 19}, 0).front().role == Role::Tank && WaveSlots(TWENTY, {2, 4, 19}, 0).size() == 1,
          "one seat left goes to a tank first");

    Check(RaidGoes(FORTY, {3, 8, 36}) && !RaidGoes(FORTY, {3, 8, 35}) && !RaidGoes(FORTY, {2, 12, 40}) &&
              !RaidGoes(FORTY, {5, 7, 40}),
          "a raid goes with nine tenths and the least tanks and healers");
    Check(RaidHopeless(FORTY, {2, 8, 20}, RoleBit(Role::Tank)) && !RaidHopeless(FORTY, {3, 8, 20}, RoleBit(Role::Tank)),
          "too few tanks end it at once");
    Check(RaidHopeless(FORTY, {5, 12, 35}, RoleBit(Role::Damage)) &&
              !RaidHopeless(FORTY, {5, 12, 36}, RoleBit(Role::Damage)),
          "too few in all end it");

    DungeonCatalog::Entry row;
    row.size = 40;
    row.askFrom = 58;
    row.maxLevel = 60;
    row.row.tanksMin = 3;
    row.row.tanksMax = 5;
    row.row.healersMin = 8;
    row.row.healersMax = 12;
    RaidSeats const seats = RaidSeatsOf(row);
    Check(seats.size == 40 && seats.least == 36 && seats.tanksMin == 3 && seats.tanksMax == 5 &&
              seats.healersMin == 8 && seats.healersMax == 12 && seats.minLevel == 58 && seats.maxLevel == 60,
          "the seats of a catalogue row");

    bool read = RoleOfMask(0) == Role::Damage;
    for (Role const role : {Role::Tank, Role::Healer, Role::Damage})
        read = read && RoleOfMask(RoleBit(role)) == role;
    Check(read, "a seat's role reads back from its stored bit, damage without one");
    Tuning const tuning;
    Check(RaidSeconds(3600, tuning) == 3600 + 2 * tuning.raidGatherSeconds,
          "a raid's own deadline covers its search and both gatherings");
}

// Every open slot gets a new bot, as Advance would seat it; guids from `next`
void Fill(Request& request, uint32_t& next)
{
    for (Slot& slot : request.slots)
        if (!slot.member)
            slot.member = next++;
    request.raid.waveOver = true;
}

std::vector<uint32_t> Guids(Request const& request, size_t without = 0)
{
    std::vector<uint32_t> guids;
    for (RaidMember const& member : RaidCrew(request))
        guids.push_back(member.guid);
    guids.resize(guids.size() - without);
    return guids;
}

Request Asker(RaidSeats const& seats, uint32_t deadline)
{
    Request request;
    request.asker = 1;
    request.kind = Kind::Raid;
    request.target = 48;
    request.steps = StepBit(Step::Guild) | StepBit(Step::Earshot);
    request.deadline = deadline;
    request.raid.seats = seats;
    return request;
}

Request Gathered(RaidSeats const& seats, uint32_t now, Tuning const& tuning)
{
    Request request = Asker(seats, now + 100000);
    BeginRaid(request, Role::Damage, FailedMemory{}, now, tuning);
    uint32_t next = 2;
    while (request.state == State::Assembling)
    {
        Fill(request, next);
        NextWave(request, now, tuning);
    }
    return request;
}

void Cases()
{
    Tuning const tuning;
    uint32_t const now = 1000;
    Request bare = Asker({}, now + 10);
    Check(BeginRaid(bare, Role::Damage, FailedMemory{}, now, tuning) == Start::Invalid, "no seats, no raid");
    Request noRow = Asker({}, now + 10);
    noRow.slots.push_back({});
    Check(!Validate(noRow, now).empty(), "a raid without its row's seats is refused by its slots' path too");

    // Full waves: 1 + 12 + 12 + 12 + 3
    Request request = Asker(FORTY, now + 100000);
    Check(BeginRaid(request, Role::Damage, FailedMemory{}, now, tuning) == Start::Ok, "a raid begins");
    Check(NextWave(request, now, tuning) == WaveMove::None, "an open wave goes on");
    uint32_t next = 2;
    int waves = 0;
    WaveMove move = WaveMove::Asks;
    while (move == WaveMove::Asks)
    {
        ++waves;
        Fill(request, next);
        move = NextWave(request, now, tuning);
    }
    Check(
        waves == 4 && move == WaveMove::Gathers && request.state == State::Gathering && RaidCrew(request).size() == 40,
        "forty seats fill in four waves and gather once");

    // Advance never gathers or ends a raid itself
    Request wave = Asker(TWENTY, now + 100000);
    BeginRaid(wave, Role::Damage, FailedMemory{}, now, tuning);
    wave.offersMade = true;
    Advance(wave, now, tuning);
    Check(wave.step == Step::Earshot && !wave.raid.waveOver, "an unanswered step goes to the next");
    wave.offersMade = true;
    Advance(wave, now, tuning);
    Check(wave.state == State::Assembling && wave.raid.waveOver, "the last step ends the wave, not the request");
    Check(NextWave(wave, now, tuning) == WaveMove::Ends && wave.reason == EndReason::Failed,
          "no tank found: the raid does not go");

    // A list (WPE32): the listed are asked first, no farther than the guild step; no role is dry by it
    Request listed = Asker(TWENTY, now + 100000);
    listed.only = {2, 3};
    BeginRaid(listed, Role::Damage, FailedMemory{}, now, tuning);
    Check(listed.step == Step::Guild && Offerable(listed, 2) && !Offerable(listed, 4),
          "the first wave asks only the listed");
    listed.offersMade = true;
    Advance(listed, now, tuning);
    Check(listed.raid.waveOver && listed.step == Step::Guild, "a listed wave asks no farther than the guild");
    Check(NextWave(listed, now, tuning) == WaveMove::Asks && !listed.raid.dry && Offerable(listed, 4) &&
              Asked(listed.slots, Role::Tank) == TWENTY.tanksMax && listed.step == Step::Guild,
          "none of the listed took a seat: the next wave asks everyone, tanks again too");
    listed.offersMade = true;
    Advance(listed, now, tuning);
    Check(listed.step == Step::Earshot && !listed.raid.waveOver, "without the list the wave goes on to the next step");

    // A guild's meeting: 3 tanks (2 to 4), 6 healers (5 to 10) and 35 damage dealers (11 to 45) came, all willing. They
    // have their seats before anybody else is asked, and the seats of the roles they lack stay open
    auto const roleOf = [](uint32_t guid) { return guid <= 4 ? Role::Tank : guid <= 10 ? Role::Healer : Role::Damage; };
    Request meeting = Asker(FORTY, now + 100000);
    for (uint32_t guid = 2; guid <= 45; ++guid)
        meeting.only.push_back(guid);
    BeginRaid(meeting, Role::Tank, FailedMemory{}, now, tuning);
    int listedWaves = 0;
    while (!meeting.only.empty() && listedWaves < 20)
    {
        ++listedWaves;
        for (Slot& slot : meeting.slots)
            for (uint32_t guid = 2; guid <= 45 && !slot.member; ++guid)
                if (roleOf(guid) == slot.role && Offerable(meeting, guid))
                    slot.member = guid;
        meeting.raid.waveOver = true;
        NextWave(meeting, now, tuning);
    }
    RaidCount const seated = CountRaid(RaidCrew(meeting));
    Check(seated.tanks == 4 && seated.healers == 6 && seated.all == 33,
          "who came is seated before anybody else is asked: " + std::to_string(seated.all) + " of 33");
    Check(meeting.state == State::Assembling && Offerable(meeting, 99) && !meeting.raid.dry &&
              Asked(meeting.slots, Role::Tank) == 1 && Asked(meeting.slots, Role::Healer) == 6 &&
              meeting.slots.size() == 7,
          "then everyone is asked for the roles they lack");

    // The missing are replaced once, then left out
    Request late = Gathered(TWENTY, now, tuning);
    uint32_t const bound = late.raid.gatherEnds;
    Check(GatherRaid(late, Guids(late, 2), bound - 1, tuning).move == RaidGather::Waits, "it waits for the late ones");
    RaidLook const look = GatherRaid(late, Guids(late, 2), bound, tuning);
    Check(look.move == RaidGather::Asks && look.leave.size() == 2 && late.state == State::Assembling &&
              OpenSlots(late) == 2 && !Offerable(late, look.leave.front()),
          "the late ones leave for good and their seats are asked for");
    next = 100;
    Fill(late, next);
    Check(NextWave(late, bound, tuning) == WaveMove::Gathers, "the replacements are in");
    Request few = late;
    RaidLook const last = GatherRaid(late, Guids(late, 2), late.raid.gatherEnds, tuning);
    Check(last.move == RaidGather::Ready && last.leave.size() == 2 && HandsOver(late) && RaidCrew(late).size() == 18,
          "the second time it goes without them");
    Check(GatherRaid(few, Guids(few, 3), few.raid.gatherEnds, tuning).move == RaidGather::Ends &&
              few.reason == EndReason::LostMember,
          "below the least number it ends");

    // The asker is late: once more, then the end
    Request lead = Gathered(TWENTY, now, tuning);
    std::vector<uint32_t> others = Guids(lead);
    others.erase(others.begin());
    Check(GatherRaid(lead, others, lead.raid.gatherEnds, tuning).move == RaidGather::Waits &&
              lead.state == State::Gathering && RaidCrew(lead).size() == 20,
          "a late asker gets a second gathering");
    Check(GatherRaid(lead, others, lead.raid.gatherEnds, tuning).move == RaidGather::Ends, "then the raid ends");

    // A lost tank of an earlier wave is asked for again though its role was dry
    Request tank = Asker(TWENTY, now + 100000);
    BeginRaid(tank, Role::Damage, FailedMemory{}, now, tuning);
    next = 2;
    Fill(tank, next);
    tank.slots[0].member = 0;
    Check(NextWave(tank, now, tuning) == WaveMove::Asks && Asked(tank.slots, Role::Tank) == 0, "the tanks are dry");
    uint32_t const gone = tank.raid.aboard[1].guid;
    Check(LoseRaider(tank, gone, now, tuning) && !LoseRaider(tank, gone, now, tuning) &&
              !LoseRaider(tank, 1, now, tuning),
          "a member goes once, the asker never");
    Fill(tank, next);
    Check(NextWave(tank, now, tuning) == WaveMove::Asks && Asked(tank.slots, Role::Tank) == 1 && tank.slots.size() == 1,
          "the lost tank's seat is asked for");

    // After a restart a member leaves before the asker's login gives the raid its seats and members back
    auto const restarted = [&](uint32_t left)
    {
        Request const before = Gathered(TWENTY, now, tuning);
        Request loaded = Asker({}, before.deadline);
        ParseNeeds(FormatNeeds(before), loaded);
        loaded.state = State::Gathering;
        std::vector<RaidMember> group = before.raid.aboard;
        for (uint32_t index = 0; index < left; ++index)
        {
            LoseRaider(loaded, group[1].guid, now, tuning);
            group.erase(group.begin() + 1);
        }
        RestoreRaid(loaded, TWENTY, group);
        Resume(loaded, now, tuning);
        return loaded;
    };
    Request one = restarted(1);
    Check(one.state == State::Gathering && RaidCrew(one).size() == 19 &&
              GatherRaid(one, Guids(one), now, tuning).move == RaidGather::Ready,
          "a raid that lost one before its restore gathers on and goes");
    Request three = restarted(3);
    Check(three.state == State::Gathering && GatherRaid(three, Guids(three), now, tuning).move == RaidGather::Asks &&
              OpenSlots(three) == 3 && three.slots[0].minLevel == TWENTY.minLevel,
          "one below the least number asks for its open seats once, in the row's band");
}

// ---- The search ----

struct Bot
{
    Role role = Role::Damage;
    uint32_t group = 0;  // the raid's asker; the world's truth
    bool late = false;
};

uint32_t restarts = 0;
uint32_t readies = 0;
uint32_t fullReadies = 0;
uint32_t replacedRaids = 0;
std::map<EndReason, uint32_t> ends;
std::set<std::string> faults;

void Case(uint32_t seed)
{
    std::mt19937 rng(seed);
    auto const roll = [&rng](uint32_t below) { return static_cast<uint32_t>(rng() % below); };
    auto const fault = [seed](bool ok, std::string const& what)
    {
        if (!ok && faults.insert(what).second)
            std::cout << "seed " << seed << ": " << what << "\n";
        return ok;
    };

    Tuning tuning;
    tuning.raidGatherSeconds = 60 + roll(300);
    uint32_t const pool = 20 + roll(140);
    uint32_t const tankShare = 3 + roll(18);
    uint32_t const healerShare = 8 + roll(25);
    uint32_t const takeShare = 40 + roll(61);
    uint32_t const lateShare = roll(4) ? 0 : roll(15);
    uint32_t const lossShare = roll(3) ? 0 : roll(8);
    bool const restarting = !roll(4);
    std::map<uint32_t, Bot> bots;
    Planner::WhoSnapshot who;
    for (uint32_t guid = 1; guid <= pool; ++guid)
    {
        uint32_t const share = roll(100);
        Role const role = share < tankShare                 ? Role::Tank
                          : share < tankShare + healerShare ? Role::Healer
                                                            : Role::Damage;
        bots[guid] = {role, 0, roll(100) < lateShare};
        Planner::WhoEntry entry;
        entry.guid = guid;
        entry.classId = CLASS_DRUID;
        entry.level = static_cast<uint8_t>(57 + roll(4));
        entry.roles = RoleBit(role);
        entry.guildId = roll(2);
        who.entries.push_back(entry);
    }

    FailedMemory const memory;
    std::map<uint32_t, Request> raids;
    std::map<uint32_t, int> gatherings;
    uint32_t now = 1000;
    uint32_t const askers = 1 + roll(3);
    for (uint32_t asker = 1; asker <= askers; ++asker)
    {
        Request request = Asker(roll(2) ? FORTY : TWENTY, now + 600 + roll(4000));
        request.asker = asker;
        bots[asker].group = asker;
        fault(BeginRaid(request, bots[asker].role, memory, now, tuning) == Start::Ok, "a raid begins");
        raids[asker] = request;
    }

    auto const release = [&bots](uint32_t asker)
    {
        for (auto& [guid, bot] : bots)
            if (bot.group == asker)
                bot.group = 0;
    };
    auto const checkWave = [&](Request const& request)
    {
        uint32_t tanks = 0;
        uint32_t healers = 0;
        for (auto const& [guid, bot] : bots)
            if (bot.group == request.asker)
            {
                tanks += bot.role == Role::Tank;
                healers += bot.role == Role::Healer;
            }
        // A new wave in which damage is asked for holds every tank and healer seat that is not dry
        size_t const open = OpenSlots(request);
        size_t openTanks = 0;
        size_t openHealers = 0;
        for (Slot const& slot : request.slots)
        {
            openTanks += !slot.member && slot.role == Role::Tank;
            openHealers += !slot.member && slot.role == Role::Healer;
        }
        if (open > openTanks + openHealers)
        {
            RaidSeats const& seats = request.raid.seats;
            fault((request.raid.dry & RoleBit(Role::Tank)) || tanks + openTanks >= seats.tanksMax,
                  "3: damage before a tank");
            fault((request.raid.dry & RoleBit(Role::Healer)) || healers + openHealers >= seats.healersMax,
                  "3: damage before a healer");
        }
    };

    for (int turn = 0; turn < 100000 && !raids.empty(); ++turn)
    {
        now += 1 + roll(10);
        // The offers of two raids may name one bot
        for (auto it = raids.begin(); it != raids.end();)
        {
            Request& request = it->second;
            uint32_t const asker = it->first;
            bool over = false;

            if (request.state == State::Assembling)
            {
                if (!request.offersMade)
                {
                    // The snapshot may be stale: now and then a held bot is offered a seat too
                    bool const stale = !roll(10);
                    for (Offer const& offer : Candidates(
                             request, who.entries[asker - 1], who, {}, [&](Planner::WhoEntry const& entry)
                             { return !stale && bots[entry.guid].group != 0; }, tuning))
                    {
                        fault(bots[offer.guid].group != asker, "1: a member is offered its own raid");
                        RecordOffer(request, offer);
                    }
                    OffersMade(request);
                }
                std::vector<uint32_t> offered;
                for (auto const& entry : request.offered)
                    offered.push_back(entry.first);
                std::sort(offered.begin(), offered.end());
                for (uint32_t const guid : offered)
                    if (roll(3))
                    {
                        Answer answer;
                        answer.guid = guid;
                        answer.serial = request.serial;
                        answer.take = roll(100) < takeShare;
                        answer.classId = CLASS_DRUID;
                        answer.level = who.entries[guid - 1].level;
                        answer.roles = RoleBit(bots[guid].role);
                        Receive(request, answer, now);
                    }
                Change const change = Advance(request, now, tuning);
                for (uint32_t const guid : change.taken)
                {
                    // The world decides the join: a bot in a group, or now and then any, cannot
                    if (bots[guid].group || !roll(50))
                        LoseRaider(request, guid, now, tuning);
                    else
                        bots[guid].group = asker;
                }
                WaveMove const move = NextWave(request, now, tuning);
                if (move == WaveMove::Gathers)
                    ++gatherings[asker];
                if (move == WaveMove::Asks)
                    checkWave(request);
            }
            else if (request.state == State::Gathering)
            {
                std::vector<uint32_t> there;
                for (auto const& [guid, bot] : bots)
                    if (bot.group == asker && !(bot.late && guid != asker))
                        there.push_back(guid);
                uint32_t const boundBefore = request.raid.gatherEnds;
                RaidLook const look = GatherRaid(request, there, now, tuning);
                for (uint32_t const guid : look.leave)
                {
                    fault(bots[guid].group == asker && bots[guid].late, "only a member that is not there leaves");
                    bots[guid].group = 0;
                }
                if (look.move == RaidGather::Asks)
                    ++replacedRaids;
                fault(!boundBefore || look.leave.empty() || now >= boundBefore, "nobody leaves before the bound");
                if (look.move == RaidGather::Ready)
                {
                    uint32_t tanks = 0;
                    uint32_t healers = 0;
                    uint32_t all = 0;
                    for (auto const& [guid, bot] : bots)
                        if (bot.group == asker)
                        {
                            tanks += bot.role == Role::Tank;
                            healers += bot.role == Role::Healer;
                            ++all;
                            fault(guid == asker || !bot.late, "5: a ready raid's member is not there");
                        }
                    RaidSeats const& seats = request.raid.seats;
                    fault(all >= seats.least && tanks >= seats.tanksMin && healers >= seats.healersMin,
                          "5: ready below the least");
                    fault(HandsOver(request), "a ready raid is handed over");
                    ++readies;
                    fullReadies += all == seats.size;
                    over = true;
                }
            }

            // A member leaves, or the raid is cancelled
            if (Live(request) && roll(100) < lossShare)
            {
                std::vector<RaidMember> const crew = RaidCrew(request);
                uint32_t const guid = crew[roll(static_cast<uint32_t>(crew.size()))].guid;
                if (guid != asker)
                {
                    fault(LoseRaider(request, guid, now, tuning), "a member can be lost");
                    bots[guid].group = 0;
                }
                else if (!roll(20))
                    Cancel(request);
            }

            // 1, 2: the request's members are the group's
            if (Live(request) || over)
            {
                std::set<uint32_t> group;
                uint32_t tanks = 0;
                uint32_t healers = 0;
                for (auto const& [guid, bot] : bots)
                    if (bot.group == asker)
                    {
                        group.insert(guid);
                        tanks += bot.role == Role::Tank;
                        healers += bot.role == Role::Healer;
                    }
                std::set<uint32_t> crew;
                for (RaidMember const& member : RaidCrew(request))
                {
                    fault(crew.insert(member.guid).second, "1: a member twice");
                    fault(member.role == bots[member.guid].role, "a member's role is its seat's");
                }
                fault(crew == group, "1: the request's members are not the group's");
                RaidSeats const& seats = request.raid.seats;
                fault(group.size() <= seats.size, "2: above the size");
                fault(tanks <= seats.tanksMax && healers <= seats.healersMax, "2: above the row's most of a role");
                fault(now < request.deadline, "4: alive at the deadline");
                fault(request.slots.size() <= MAX_SLOTS, "a wave above its slots");

                std::string const needs = FormatNeeds(request);
                Request loaded = Asker({}, request.deadline);
                bool const reads = ParseNeeds(needs, loaded) && FormatNeeds(loaded) == needs;
                fault(reads, "6: the needs do not read back: " + needs);
                if (Live(request) && reads && restarting && !roll(40))
                {
                    // A restart: only the purpose's columns and the group are left
                    loaded.asker = asker;
                    loaded.state = request.state;
                    loaded.step = request.step;
                    std::vector<RaidMember> members;
                    for (uint32_t const guid : group)
                        members.push_back({guid, bots[guid].role});
                    RestoreRaid(loaded, seats, members);
                    Resume(loaded, now, tuning);
                    request = loaded;
                    gatherings[asker] = 0;
                    ++restarts;
                }
            }
            fault(gatherings[asker] <= 2, "4: more than two gatherings");

            if (!Live(request) || over)
            {
                if (!over)
                    ++ends[request.reason];
                // A raid that is ready keeps its members, so the others can never have them
                if (!over)
                    release(asker);
                it = raids.erase(it);
            }
            else
                ++it;
        }
    }
    fault(raids.empty(), "4: a request that never ended");
}

void Search()
{
    constexpr uint32_t CASES = 2000;
    for (uint32_t seed = 1; seed <= CASES; ++seed)
        Case(seed);
    std::cout << "search: " << readies << " ready (" << fullReadies << " full), " << replacedRaids << " replaced, "
              << restarts << " restarts";
    for (auto const& [reason, count] : ends)
        std::cout << ", " << GroupPurposeRules::EndWord(reason) << " " << count;
    std::cout << "\n";
    Check(faults.empty(), "the search finds no counterexample");
    Check(readies > 100 && fullReadies > 100 && readies > fullReadies && replacedRaids > 50 && restarts > 100 &&
              ends[EndReason::Failed] > 100 && ends[EndReason::Deadline] > 0 && ends[EndReason::LostMember] > 0 &&
              ends[EndReason::Cancelled] > 0,
          "the search reaches every way a raid goes");
}
}  // namespace

int main()
{
    Waves();
    Cases();
    Search();
    std::cout << "raid-waves: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
