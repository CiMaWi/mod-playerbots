/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of assembly's rules (src/Bot/AssemblyRules.h, groups and guilds WS12a). The six invariants of plan
// section 3.5 are written first, as checks of what any run of the rules may show; table cases and a search over
// generated requests, candidate sets and answer orders (late, repeated, stray and stale answers, lost members,
// arrivals, cancels, the deadline) then look for a counterexample to each:
// 1. every request ends by its deadline;
// 2. a party never exceeds its slots;
// 3. at Gathering every slot's role and level band holds;
// 4. no candidate is offered the same request twice in one step;
// 5. a bot a purpose holds is offered nothing; every purpose holds its members but a questing group that plays
//    (Questing at Ready, WS20a, WS.77), whose member is offered a seat like a lone bot;
// 6. a failed request is not repeated inside its memory.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "AssemblyRules.h"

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
using Planner::WhoEntry;
using Planner::WhoSnapshot;

constexpr uint8_t WARRIOR = 1;
constexpr uint8_t PALADIN = 2;
constexpr uint8_t PRIEST = 5;
constexpr uint8_t DEATH_KNIGHT = 6;
constexpr uint8_t SHAMAN = 7;
constexpr uint8_t MAGE = 8;
constexpr uint8_t DRUID = 11;
constexpr std::array<uint8_t, 10> CLASSES = {1, 2, 3, 4, 5, 6, 7, 8, 9, 11};

// ---- The invariants, written apart from the rules they check ----

// The roles' classes as LfgActions.cpp lists them
bool TruthFits(Role role, uint8_t classId)
{
    if (std::find(CLASSES.begin(), CLASSES.end(), classId) == CLASSES.end())
        return false;
    if (role == Role::Tank)
        return classId == WARRIOR || classId == PALADIN || classId == DEATH_KNIGHT || classId == DRUID;
    if (role == Role::Healer)
        return classId == PALADIN || classId == PRIEST || classId == SHAMAN || classId == DRUID;
    return true;
}

bool IsLive(Request const& request) { return request.state == State::Assembling || request.state == State::Gathering; }

bool HasMember(Request const& request, uint32_t guid)
{
    for (Slot const& slot : request.slots)
        if (slot.member == guid)
            return true;
    return false;
}

// 1. At or after its deadline a request is no longer live once the manager has looked at it; and nothing it reaches
// at or after the deadline is progress (Gathering, Ready, done)
bool EndsByDeadline(Request const& request, uint32_t now) { return now < request.deadline || !IsLive(request); }

bool ProgressAfterDeadline(State before, Request const& request, uint32_t now)
{
    if (now < request.deadline || request.state == before)
        return false;
    return request.state == State::Gathering || request.state == State::Ready ||
           (request.state == State::Ended && request.reason == EndReason::Done);
}

// 2. The party as the group sees it (each bot taken joins, only a loss takes one out) is the slots' members: distinct,
// never the asker, never more than the slots
bool PartyWithinSlots(Request const& request, std::set<uint32_t> const& party)
{
    std::set<uint32_t> members;
    for (Slot const& slot : request.slots)
        if (slot.member && (slot.member == request.asker || !members.insert(slot.member).second))
            return false;
    return members == party && party.size() <= request.slots.size();
}

// What a member gave in its take: its class, level and the roles its spec fills
struct Gave
{
    uint8_t classId = 0;
    uint8_t level = 0;
    uint8_t roles = 0;
};

// A spec's roles as a bit per role number; any role takes a spec that fills one
bool SpecFills(Role role, uint8_t roles)
{
    if (role == Role::Any)
        return roles != 0;
    return ((roles >> static_cast<int>(role)) & 1) != 0;
}

// 3. At Gathering every slot is filled by a member whose class and spec can fill its role and whose level lies in its
// band, as the member gave them in its take
bool SlotsHold(Request const& request, std::map<uint32_t, Gave> const& gave)
{
    if (request.state != State::Gathering)
        return true;
    for (Slot const& slot : request.slots)
    {
        auto const it = gave.find(slot.member);
        if (!slot.member || it == gave.end() || !TruthFits(slot.role, it->second.classId) ||
            !SpecFills(slot.role, it->second.roles) || it->second.level < slot.minLevel ||
            it->second.level > slot.maxLevel)
            return false;
    }
    return true;
}

// 4. Each (step serial, bot) is offered once: the log refuses a second entry
using OfferLog = std::set<std::pair<uint32_t, uint32_t>>;

// 5. An offered bot is held by no purpose: not its own (the who bit or the caller's fresher check), not this one. A
// questing group that plays holds nobody (WS20a, WS.77): kind questing (1) at Ready (2). Every other purpose holds, a
// questing group that asks for itself too (its purpose reopened as a request: elite, or not at Ready)
bool TruthHolds(uint8_t kind, uint8_t state) { return kind != 1 || state != 2; }

bool FreeToOffer(Request const& request, WhoEntry const* entry, std::set<uint32_t> const& heldNow)
{
    return entry && !(entry->purpose && TruthHolds(entry->purposeKind, entry->purposeState)) &&
           !heldNow.count(entry->guid) && entry->guid != request.asker && !HasMember(request, entry->guid);
}

// 6. A request is refused exactly while a failed one (failed, deadline) of the same asker, kind and target lies
// inside the memory
struct Failure
{
    uint32_t asker;
    Kind kind;
    uint32_t target;
    uint32_t at;
};

bool InsideMemory(std::vector<Failure> const& failures, Request const& request, uint32_t now, uint32_t memorySeconds)
{
    for (Failure const& failure : failures)
        if (failure.asker == request.asker && failure.kind == request.kind && failure.target == request.target &&
            now < failure.at + memorySeconds)
            return true;
    return false;
}

bool TruthFailed(EndReason reason) { return reason == EndReason::Failed || reason == EndReason::Deadline; }

// ---- Table cases ----

WhoEntry Who(uint32_t guid, uint8_t classId, uint8_t level)
{
    WhoEntry entry;
    entry.guid = guid;
    entry.zoneId = 99;
    entry.mapId = 1;
    entry.classId = classId;
    entry.level = level;
    return entry;
}

Request MakeRequest(std::vector<Role> const& roles, uint8_t minLevel, uint8_t maxLevel, uint8_t steps,
                    uint32_t deadline)
{
    Request request;
    request.asker = 1;
    request.target = 5;
    for (Role const role : roles)
        request.slots.push_back({role, minLevel, maxLevel});
    request.steps = steps;
    request.deadline = deadline;
    return request;
}

uint8_t Steps(std::vector<Step> const& steps)
{
    uint8_t mask = 0;
    for (Step const step : steps)
        mask |= StepBit(step);
    return mask;
}

std::set<uint32_t> Guids(std::vector<Offer> const& offers)
{
    std::set<uint32_t> guids;
    for (Offer const& offer : offers)
        guids.insert(offer.guid);
    return guids;
}

void PurposeMoves()
{
    Check(GroupPurposeRules::IsLegalMove(State::Gathering, State::Assembling),
          "a lost member: Gathering to Assembling");
    Check(!GroupPurposeRules::IsLegalMove(State::Ready, State::Assembling) &&
              !GroupPurposeRules::IsLegalMove(State::Ready, State::Gathering),
          "Ready only ends");
}

void RolesOfClasses()
{
    Role const roles[] = {Role::Any, Role::Tank, Role::Healer, Role::Damage};
    bool same = true;
    for (Role const role : roles)
        for (uint8_t classId = 0; classId <= 12; ++classId)
            same = same && ClassFits(role, classId) == TruthFits(role, classId);
    Check(same, "class to role as LfgActions lists it");
    Check(ClassFits(Role::Tank, DRUID) && !ClassFits(Role::Tank, MAGE) && !ClassFits(Role::Any, 10), "role samples");
    Slot const slot{Role::Healer, 15, 20};
    uint8_t const healer = RoleBit(Role::Healer);
    Check(SlotTakes(slot, healer, 15) && SlotTakes(slot, healer, 20) && !SlotTakes(slot, healer, 21) &&
              !SlotTakes(slot, healer, 14) && !SlotTakes(slot, ClassRoles(WARRIOR), 18) &&
              !SlotTakes(slot, RoleBit(Role::Damage), 18),
          "a slot's band and role, by the spec's roles");
    bool specs = true;
    for (Role const role : roles)
        for (uint8_t mask = 0; mask < 16; ++mask)
            specs = specs && RolesFit(role, mask) == SpecFills(role, mask & SPEC_ROLES);
    Check(specs && ClassRoles(MAGE) == RoleBit(Role::Damage) && ClassRoles(10) == 0 &&
              ClassRoles(DRUID) == SPEC_ROLES && !RolesFit(Role::Any, 0) && RolesFit(Role::Any, RoleBit(Role::Healer)),
          "roles by spec: any fits a spec of any role, none fits nothing");
    Check(RoleWord(Role::Healer) == "healer" && ParseRole("tank") == Role::Tank && !ParseRole("dps"), "role words");
}

void Cities()
{
    Check(NearestCity({90.0f, 30.0f, 60.0f}) == 1u, "city: the shortest way");
    Check(NearestCity({-1.0f, 80.0f, -2.0f}) == 1u, "city: no route and capped are no way");
    Check(!NearestCity({}) && !NearestCity({-1.0f, std::numeric_limits<float>::quiet_NaN()}), "city: none reachable");
    Check(NearestCity({50.0f, 50.0f}) == 0u, "city: a tie takes the first");
}

void StepOrder()
{
    uint8_t const all = Steps({Step::Friends, Step::Guild, Step::Earshot, Step::Zone, Step::City});
    Check(FirstStep(all) == Step::Friends && NextStep(all, Step::Friends) == Step::Guild &&
              NextStep(all, Step::Zone) == Step::City && NextStep(all, Step::City) == Step::None,
          "the steps' order");
    uint8_t const some = Steps({Step::Zone, Step::Guild});
    Check(FirstStep(some) == Step::Guild && NextStep(some, Step::Guild) == Step::Zone &&
              NextStep(some, Step::Zone) == Step::None,
          "a subset runs in the same order");
    Check(
        StepWord(Step::Earshot) == "earshot" && ParseStep("city") == Step::City && !ParseStep("raid") && !ParseStep(""),
        "step words");
    Tuning tuning;
    Request request = MakeRequest({Role::Any}, 1, 80, all, 1000 + 25);
    FailedMemory const memory;
    tuning.stepSeconds = {0, 10, 10, 10, 10, 60};
    Check(Begin(request, memory, 1000, tuning) == Start::Ok && request.step == Step::Friends &&
              request.stepEnds == 1010 && NextCheck(request, 1000) == 1010,
          "a step's time");
    OffersMade(request);
    Advance(request, 1000, tuning);
    Check(request.step == Step::Guild && request.stepEnds == 1010, "an empty step ends at once");
    Advance(request, 1010, tuning);
    Check(request.step == Step::Earshot && request.stepEnds == 1020, "the step after its time");
    Advance(request, 1020, tuning);
    Check(request.step == Step::Zone && request.stepEnds == 1025 && NextCheck(request, 1020) == 1025,
          "a step's time never passes the deadline");
}

void CandidatesTable()
{
    Tuning const tuning;
    WhoSnapshot who;
    WhoEntry asker = Who(1, WARRIOR, 20);
    asker.zoneId = 12;
    asker.mapId = 0;
    asker.guildId = 7;
    who.Add(asker);

    WhoEntry friendFar = Who(2, WARRIOR, 20);  // a friend anywhere
    WhoEntry weakFriend = Who(3, WARRIOR, 20);
    WhoEntry otherSide = Who(4, WARRIOR, 20);
    otherSide.team = 1;
    WhoEntry heldFriend = Who(6, WARRIOR, 20);
    heldFriend.purpose = true;
    WhoEntry guildMate = Who(7, MAGE, 20);
    guildMate.guildId = 7;
    WhoEntry heldGuildMate = Who(8, MAGE, 20);
    heldGuildMate.guildId = 7;
    WhoEntry noGuild = Who(9, MAGE, 20);
    WhoEntry nearStranger = Who(10, MAGE, 20);
    nearStranger.mapId = 0;
    nearStranger.x = 250.0f;
    WhoEntry farStranger = Who(11, MAGE, 20);
    farStranger.mapId = 0;
    farStranger.x = 350.0f;
    WhoEntry otherInstance = Who(12, MAGE, 20);
    otherInstance.mapId = 0;
    otherInstance.instanceId = 5;
    otherInstance.x = 10.0f;
    WhoEntry zoneTooHigh = Who(13, MAGE, 50);
    zoneTooHigh.zoneId = 12;
    WhoEntry zoneNear = Who(14, MAGE, 20);
    zoneNear.zoneId = 12;
    zoneNear.mapId = 0;
    zoneNear.x = 10.0f;
    WhoEntry zoneMember = Who(16, MAGE, 20);
    zoneMember.zoneId = 12;
    WhoEntry zonePriest = Who(17, PRIEST, 20);
    zonePriest.zoneId = 12;
    for (WhoEntry const& entry :
         {friendFar, weakFriend, otherSide, heldFriend, guildMate, heldGuildMate, noGuild, nearStranger, farStranger,
          otherInstance, zoneTooHigh, zoneNear, zoneMember, zonePriest})
        who.Add(entry);
    FriendList const friends = {{4, 90}, {6, 85}, {2, 80}, {5, 70}, {3, 50}};
    auto const held = [](WhoEntry const& entry) { return entry.purpose || entry.guid == 8; };

    uint32_t const now = 1000;
    FailedMemory const memory;
    Request request =
        MakeRequest({Role::Tank, Role::Damage}, 15, 25,
                    Steps({Step::Friends, Step::Guild, Step::Earshot, Step::Zone, Step::City}), now + 600);
    Check(Begin(request, memory, now, tuning) == Start::Ok, "a valid request begins");
    request.slots.push_back({Role::Damage, 15, 25, 16});  // a member already, as after a take

    std::vector<Offer> offers = Candidates(request, asker, who, friends, held, tuning);
    Check(Guids(offers) == std::set<uint32_t>{2}, "friends: online, own side, at the friend score, not held");
    Check(offers.size() == 1 && offers[0].friendship == 80, "a friend's offer carries its friendship");

    request.step = Step::Guild;
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{7},
          "guild: the asker's guild, not held");
    WhoEntry guildless = asker;
    guildless.guildId = 0;
    Check(Candidates(request, guildless, who, friends, held, tuning).empty(), "guild: none without a guild");

    request.step = Step::Earshot;
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{10, 14},
          "earshot: same map and instance within the yell range, strangers too");

    request.step = Step::Zone;
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{14, 17},
          "zone: the asker's zone, level band and class, no member, not the asker");

    request.step = Step::City;
    offers = Candidates(request, asker, who, friends, held, tuning);
    Check(offers.size() == 3 && Guids(offers) == std::set<uint32_t>{10, 14, 17}, "city: earshot and zone, each once");

    // Only a healer is open: a mage fits no open slot, the priest does
    request.slots[0].member = 30;
    request.slots[1] = {Role::Healer, 15, 25};
    request.step = Step::Zone;
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{17},
          "only bots that fit an open slot");

    // WS20a (WS.77), invariant 5 over every live kind and state: a member of a questing group that plays is a
    // candidate; a bot any other purpose holds is not, nor one whose questing group reopened its purpose as a request
    {
        WhoSnapshot roster;
        roster.Add(asker);
        std::set<uint32_t> expected;
        std::set<uint32_t> fresh;  // the caller's fresher check finds a purpose the who bit missed
        uint32_t guid = 200;
        for (uint8_t kind = 0; kind < GroupPurposeRules::KIND_WORDS.size(); ++kind)
            for (uint8_t state = 0; state < 3; ++state)
                for (bool const bit : {false, true})
                {
                    WhoEntry entry = Who(guid, PRIEST, 20);
                    entry.zoneId = 12;
                    entry.purpose = bit;
                    entry.purposeKind = kind;
                    entry.purposeState = state;
                    roster.Add(entry);
                    if (!bit || !TruthHolds(kind, state))
                        expected.insert(guid);
                    ++guid;
                }
        WhoEntry member = Who(guid, PRIEST, 20);  // the request's own member, in a questing group that plays
        member.zoneId = 12;
        member.purpose = true;
        member.purposeKind = static_cast<uint8_t>(Kind::Questing);
        member.purposeState = static_cast<uint8_t>(State::Ready);
        roster.Add(member);
        WhoEntry stale = member;  // the who bit says its group plays; it reopened its purpose since
        stale.guid = guid + 1;
        roster.Add(stale);
        fresh.insert(stale.guid);
        Request healer = MakeRequest({Role::Healer, Role::Healer}, 15, 25, Steps({Step::Zone, Step::City}), now + 600);
        Check(Begin(healer, memory, now, tuning) == Start::Ok, "a healer request begins");
        healer.slots[1].member = member.guid;
        auto const whoHeld = [&fresh](WhoEntry const& entry) { return WhoHeld(entry) || fresh.count(entry.guid) > 0; };
        std::set<uint32_t> const got = Guids(Candidates(healer, asker, roster, {}, whoHeld, tuning));
        Check(got == expected,
              "WS20a: a questing group's member that plays is a candidate; every other purpose, a group that asks for "
              "itself, the request's own member and a purpose only the fresher check sees hold (mutant: every purpose "
              "holds)");
        bool exact = true;
        for (uint8_t kind = 0; kind < GroupPurposeRules::KIND_WORDS.size(); ++kind)
            for (uint8_t state = 0; state < GroupPurposeRules::STATE_WORDS.size(); ++state)
                exact = exact &&
                        PurposeHolds(static_cast<Kind>(kind), static_cast<State>(state)) == TruthHolds(kind, state);
        Check(exact, "WS20a: PurposeHolds is the truth over every kind and state");
        healer.step = Step::City;
        std::vector<Offer> const city = Candidates(healer, asker, roster, {}, whoHeld, tuning);
        Check(city.size() == Guids(city).size() && Guids(city) == expected && !Guids(city).count(member.guid),
              "WS20a: the city step (earshot and zone) offers each candidate once, never the request's own member");
    }

    // Offers: once per round; never the asker, a member or one that could not come
    request.step = Step::Zone;
    Check(RecordOffer(request, {17, 0}) && !RecordOffer(request, {17, 0}), "no second offer in a step");
    Check(!RecordOffer(request, {1, 0}) && !RecordOffer(request, {16, 0}), "no offer to the asker or a member");
    request.offered.clear();
    Check(!RecordOffer(request, {17, 0}), "no second offer in a round");
}

// WE6: a seat is offered to a bot whose spec role fills it, not to every bot of a class that could
void SpecOffers()
{
    Tuning const tuning;
    FriendList const friends;
    auto const held = [](WhoEntry const&) { return false; };
    WhoEntry const asker = Who(1, MAGE, 20);
    constexpr uint8_t TANK = RoleBit(Role::Tank);
    constexpr uint8_t HEAL = RoleBit(Role::Healer);
    constexpr uint8_t DAMAGE = RoleBit(Role::Damage);
    constexpr std::array<Role, 4> SEATS = {Role::Any, Role::Tank, Role::Healer, Role::Damage};
    constexpr std::array<uint8_t, 3> SPECS = {TANK, HEAL, DAMAGE};

    // 1. The invariant: over every class, spec role, set of open seats (1 to 3, as a mask of the four seat roles in
    // order, repeats allowed up to the count), candidate level and snapshot step, an offer goes exactly to a
    // candidate whose spec role fills an open seat of its level
    size_t combinations = 0;
    size_t wrong = 0;
    for (uint8_t classId = 0; classId <= 11; ++classId)
        for (uint8_t const spec : SPECS)
            for (size_t first = 0; first < SEATS.size(); ++first)
                for (size_t count = 1; count <= 3; ++count)
                    for (uint8_t level : {10, 20, 30})
                        for (Step const step : {Step::Earshot, Step::Zone, Step::City})
                        {
                            std::vector<Role> seats;
                            for (size_t i = 0; i < count; ++i)
                                seats.push_back(SEATS[(first + i) % SEATS.size()]);
                            Request request = MakeRequest(seats, 15, 25, Steps({step}), 1600);
                            request.step = step;
                            WhoEntry candidate = Who(2, classId, level);
                            candidate.roles = spec;
                            WhoSnapshot who;
                            who.Add(asker);
                            who.Add(candidate);
                            bool const offered = !Candidates(request, asker, who, friends, held, tuning).empty();
                            bool const fills = level >= 15 && level <= 25 &&
                                               std::any_of(seats.begin(), seats.end(),
                                                           [&](Role seat) { return RolesFit(seat, spec); });
                            ++combinations;
                            if (offered != fills)
                                ++wrong;
                        }
    Check(wrong == 0, "no offer to a candidate whose spec role fills no open seat, and none lost (" +
                          std::to_string(combinations) + " combinations, " + std::to_string(wrong) + " wrong)");

    auto const offeredTo = [&](Request const& request, std::vector<WhoEntry> const& entries)
    {
        WhoSnapshot who;
        who.Add(asker);
        for (WhoEntry const& entry : entries)
            who.Add(entry);
        return Guids(Candidates(request, asker, who, friends, held, tuning));
    };
    auto const spec = [](uint32_t guid, uint8_t classId, uint8_t roles)
    {
        WhoEntry entry = Who(guid, classId, 20);
        entry.roles = roles;
        return entry;
    };
    std::vector<WhoEntry> const crowd = {spec(10, WARRIOR, TANK),  spec(11, PRIEST, HEAL),  spec(12, PALADIN, DAMAGE),
                                         spec(13, PRIEST, DAMAGE), spec(14, DRUID, DAMAGE), spec(15, DRUID, TANK),
                                         spec(16, DRUID, HEAL),    spec(17, MAGE, DAMAGE)};

    // 2. Tank and healer seats: the prot warrior, the holy priest, the bear and the restoration druid, not the
    // retribution paladin, the shadow priest, the cat druid or the mage
    Request request = MakeRequest({Role::Tank, Role::Healer}, 15, 25, Steps({Step::Zone}), 1600);
    request.step = Step::Zone;
    Check(offeredTo(request, crowd) == std::set<uint32_t>{10, 11, 15, 16},
          "tank and healer seats go to tank and healer specs");

    // 3. A damage seat takes the damage specs of hybrids and not the tank or the healer; an Any seat takes every spec
    request = MakeRequest({Role::Damage}, 15, 25, Steps({Step::Zone}), 1600);
    request.step = Step::Zone;
    Check(offeredTo(request, crowd) == std::set<uint32_t>{12, 13, 14, 17}, "a damage seat goes to damage specs only");
    request = MakeRequest({Role::Any}, 15, 25, Steps({Step::Zone}), 1600);
    request.step = Step::Zone;
    Check(offeredTo(request, crowd).size() == crowd.size(), "an Any seat goes to every spec");

    // 4. An entry without its spec's role goes by its class
    std::vector<WhoEntry> const unknown = {Who(20, PALADIN, 20), Who(21, MAGE, 20)};
    request = MakeRequest({Role::Tank}, 15, 25, Steps({Step::Zone}), 1600);
    request.step = Step::Zone;
    Check(offeredTo(request, unknown) == std::set<uint32_t>{20},
          "unknown spec: the class decides (a paladin may tank)");

    // 5. A seat a take filled is not open
    request = MakeRequest({Role::Tank, Role::Healer}, 15, 25, Steps({Step::Zone}), 1600);
    request.step = Step::Zone;
    request.slots[0].member = 30;
    Check(offeredTo(request, crowd) == std::set<uint32_t>{11, 16}, "a filled tank seat offers no tank");
}

void Answers()
{
    Tuning tuning;
    tuning.stepSeconds = {0, 10, 10, 10, 10, 60};
    FailedMemory const memory;
    uint32_t const now = 1000;
    Request request = MakeRequest({Role::Tank, Role::Damage}, 10, 30, Steps({Step::Friends, Step::Zone}), now + 100);
    Begin(request, memory, now, tuning);
    uint32_t const serial = request.serial;
    RecordOffer(request, {20, 0});
    RecordOffer(request, {21, 0});
    RecordOffer(request, {22, 0});
    OffersMade(request);
    Check(Receive(request, {23, serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 1) == Heard::NotOffered,
          "never offered");
    Check(Receive(request, {20, serial - 1, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 1) == Heard::OtherStep,
          "an older step");
    Check(Receive(request, {20, serial, false, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 1) == Heard::Counted,
          "an answer counts");
    Check(Receive(request, {20, serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 2) == Heard::Again,
          "the first answer stands");
    Check(!StepOver(request, now + 2), "the step waits for the others");
    Check(Receive(request, {21, serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 10) == Heard::Late,
          "after the step's time");
    Change change = Advance(request, now + 10, tuning);
    Check(change.taken.empty() && request.step == Step::Zone && request.serial == serial + 1,
          "a late take counts as declined; the next step");
    Check(Receive(request, {22, serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 11) == Heard::OtherStep,
          "a late answer");
    Cancel(request);
    Check(request.state == State::Ended && request.reason == EndReason::Cancelled, "cancelled");
    Check(Receive(request, {22, request.serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 12) == Heard::Closed,
          "after the end");
}

Change Close(Request& request, std::vector<Answer> const& answers, uint32_t now, Tuning const& tuning)
{
    for (Answer answer : answers)
    {
        RecordOffer(request, {answer.guid, answer.guid >= 100 ? 90u : 0u});
        answer.serial = request.serial;
        Receive(request, answer, now);
    }
    OffersMade(request);
    return Advance(request, now, tuning);
}

void BestFits()
{
    Tuning const tuning;
    FailedMemory const memory;
    uint32_t const now = 1000;
    uint8_t const steps = Steps({Step::Zone});

    // A paladin can tank or deal damage, a mage only damage: neither order of priority strands the tank slot
    for (int order = 0; order < 2; ++order)
        for (int slots = 0; slots < 2; ++slots)
        {
            std::vector<Role> roles = {Role::Tank, Role::Damage};
            if (slots)
                std::swap(roles[0], roles[1]);
            Request request = MakeRequest(roles, 10, 30, steps, now + 100);
            Begin(request, memory, now, tuning);
            float const paladinWay = order ? 10.0f : 50.0f;
            Close(request,
                  {{30, 0, true, PALADIN, 20, paladinWay, ClassRoles(PALADIN)},
                   {31, 0, true, MAGE, 20, 30.0f, ClassRoles(MAGE)}},
                  now, tuning);
            bool placed = request.state == State::Gathering;
            for (Slot const& slot : request.slots)
                placed = placed && slot.member == (slot.role == Role::Tank ? 30u : 31u);
            Check(placed,
                  "no role is stranded (order " + std::to_string(order) + ", slots " + std::to_string(slots) + ")");
        }

    // Friendship first, then the shorter way, then the lower guid
    Request request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Change change = Close(
        request, {{40, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, {120, 0, true, MAGE, 20, 500.0f, ClassRoles(MAGE)}},
        now, tuning);
    Check(change.taken == std::vector<uint32_t>{120} && change.passedOver == std::vector<uint32_t>{40},
          "a friend before a nearer stranger");
    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    change = Close(request,
                   {{41, 0, true, MAGE, 20, 9.0f, ClassRoles(MAGE)}, {42, 0, true, MAGE, 20, 3.0f, ClassRoles(MAGE)}},
                   now, tuning);
    Check(change.taken == std::vector<uint32_t>{42}, "the shorter way");
    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    change = Close(request,
                   {{44, 0, true, MAGE, 20, 3.0f, ClassRoles(MAGE)}, {43, 0, true, MAGE, 20, 3.0f, ClassRoles(MAGE)}},
                   now, tuning);
    Check(change.taken == std::vector<uint32_t>{43}, "the lower guid last");

    // A taker that fits no open slot (its level left the band) is refused
    request = MakeRequest({Role::Damage}, 10, 20, steps, now + 100);
    Begin(request, memory, now, tuning);
    change = Close(request, {{45, 0, true, MAGE, 21, 1.0f, ClassRoles(MAGE)}}, now, tuning);
    Check(change.taken.empty() && request.state == State::Ended && request.reason == EndReason::Failed &&
              request.step == Step::Zone,
          "a taker out of band is refused; no step left fails at the last step");
}

// The slots are matched by the roles the takes' specs fill (Answer::roles), not by class: an arms warrior fits a tank
// slot by its class only
void SpecTakes()
{
    Tuning const tuning;
    FailedMemory const memory;
    uint32_t const now = 1000;
    uint8_t const steps = Steps({Step::Zone});
    uint8_t const arms = RoleBit(Role::Damage);
    uint8_t const protection = RoleBit(Role::Tank);

    // The arms warrior is a friend (guid 100 and up): it ranks first, and still is not seated in the tank slot
    Request request = MakeRequest({Role::Tank, Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Change change = Close(
        request, {{130, 0, true, WARRIOR, 20, 1.0f, arms}, {31, 0, true, WARRIOR, 20, 30.0f, protection}}, now, tuning);
    bool placed = request.state == State::Gathering && change.taken.size() == 2;
    for (Slot const& slot : request.slots)
        placed = placed && slot.member == (slot.role == Role::Tank ? 31u : 130u);
    Check(placed, "the tank slot goes to the protection warrior, the damage slot to the arms one");

    request = MakeRequest({Role::Tank}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    change = Close(request, {{132, 0, true, WARRIOR, 20, 1.0f, arms}}, now, tuning);
    Check(change.taken.empty() && request.state == State::Ended && request.reason == EndReason::Failed,
          "an arms warrior's take fills no tank slot");

    request = MakeRequest({Role::Any}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    change = Close(request, {{133, 0, true, WARRIOR, 20, 1.0f, 0}}, now, tuning);
    Check(change.taken.empty(), "a take without a spec's role fills nothing");
}

// ---- Groups and guilds WS17d (WS.47, WS.51): friends first, then the best fit, read again after each seat ----

// A take with its spec: `spec` is the main talent tab plus one, `roles` what the spec fills
Answer Taking(uint32_t guid, uint8_t classId, uint8_t spec, bool heals, uint8_t roles, float way = 5.0f)
{
    return {guid, 0, true, classId, 20, way, roles, spec, heals};
}

constexpr uint8_t DAMAGE = RoleBit(Role::Damage);
constexpr uint8_t HEALING = RoleBit(Role::Healer);
constexpr uint8_t TANKING = RoleBit(Role::Tank);

// Who a step seats (the takes in the given order), as sorted guids
std::vector<uint32_t> Seated(std::vector<Role> const& slots, std::vector<Planner::QuestGroupRules::Seat> const& party,
                             std::vector<Answer> const& answers, Tuning const& tuning)
{
    FailedMemory const memory;
    uint32_t const now = 1000;
    Request request = MakeRequest(slots, 10, 30, Steps({Step::Zone}), now + 100);
    request.party = party;
    Begin(request, memory, now, tuning);
    Change change = Close(request, answers, now, tuning);
    std::sort(change.taken.begin(), change.taken.end());
    return change.taken;
}

std::string Names(std::vector<uint32_t> const& guids, std::map<uint32_t, std::string> const& names)
{
    std::string text;
    for (uint32_t const guid : guids)
        text += (text.empty() ? "" : ", ") + names.at(guid);
    return text;
}

// Every order of the same takes seats the same party (up to five takes)
bool SameInEveryOrder(std::vector<Role> const& slots, std::vector<Planner::QuestGroupRules::Seat> const& party,
                      std::vector<Answer> answers, Tuning const& tuning)
{
    std::sort(answers.begin(), answers.end(), [](Answer const& a, Answer const& b) { return a.guid < b.guid; });
    std::vector<uint32_t> const first = Seated(slots, party, answers, tuning);
    do
    {
        if (Seated(slots, party, answers, tuning) != first)
            return false;
    } while (std::next_permutation(answers.begin(), answers.end(),
                                   [](Answer const& a, Answer const& b) { return a.guid < b.guid; }));
    return true;
}

void FitPicks()
{
    using Planner::QuestGroupRules::Seat;
    Tuning const tuning;
    Seat const warriorArms{WARRIOR, 1, false};
    Seat const warriorProt{WARRIOR, 3, false};
    std::map<uint32_t, std::string> const names{{10, "priest"},        {11, "warrior"},     {12, "mage"},
                                                {13, "druid"},         {14, "holy priest"}, {15, "fury"},
                                                {16, "holy priest 2"}, {130, "friend"}};
    Answer const priest = Taking(10, PRIEST, 2, true, HEALING);
    Answer const warrior = Taking(11, WARRIOR, 1, false, DAMAGE);
    Answer const mage = Taking(12, MAGE, 1, false, DAMAGE);

    // A lone warrior asks: a priest, a second warrior and a mage
    for (size_t slots = 1; slots <= 3; ++slots)
    {
        std::vector<Role> const roles(slots, Role::Any);
        std::vector<uint32_t> const picks = Seated(roles, {warriorArms}, {warrior, mage, priest}, tuning);
        std::printf("fit: asked by warrior, %zu open: priest=+10 warrior=-5 mage=+5 -> picks %s\n", slots,
                    Names(picks, names).c_str());
        Check(picks.size() == slots, "every open slot is seated");
        if (slots == 1)
            Check(picks == std::vector<uint32_t>{10}, "one seat: the priest");
        if (slots == 2)
            Check(picks == std::vector<uint32_t>{10, 12}, "two seats: the priest and the mage, not the second warrior");
    }

    // A full set of one class: only another class fills the gap
    {
        std::vector<uint32_t> const picks = Seated({Role::Any}, {warriorArms, warriorArms, warriorProt},
                                                   {warrior, Taking(15, WARRIOR, 2, false, DAMAGE), mage}, tuning);
        std::printf("fit: three warriors, one open: arms=-5 fury=0 mage=+5 -> picks %s\n", Names(picks, names).c_str());
        Check(picks == std::vector<uint32_t>{12}, "three warriors ask the mage");
    }

    // Two healers: a second healer of the class present in the same spec -5, a druid a class not in the group +5
    {
        std::vector<uint32_t> const picks =
            Seated({Role::Any}, {warriorArms, {PRIEST, 2, true}},
                   {Taking(14, PRIEST, 2, true, HEALING), Taking(13, DRUID, 3, true, HEALING), warrior}, tuning);
        std::printf("fit: warrior and holy priest, one open: holy priest=-5 druid=+5 warrior=-5 -> picks %s\n",
                    Names(picks, names).c_str());
        Check(picks == std::vector<uint32_t>{13}, "the second healer is the druid, not a second holy priest");
    }

    // A friend against a better fit: the friend (guid 100 and up) first, whatever the fit
    {
        std::vector<uint32_t> const picks =
            Seated({Role::Any}, {warriorArms}, {Taking(130, WARRIOR, 1, false, DAMAGE), priest}, tuning);
        std::printf("fit: a friend warrior (-5) against a stranger priest (+10), one open -> picks %s\n",
                    Names(picks, names).c_str());
        Check(picks == std::vector<uint32_t>{130}, "a friend before a better fit");
        Check(Seated({Role::Any, Role::Any}, {warriorArms}, {Taking(130, WARRIOR, 1, false, DAMAGE), priest, mage},
                     tuning) == std::vector<uint32_t>{10, 130},
              "the friend first, then the best fit of the others");
    }

    // The fit is read again after each seat: two holy priests ask a warrior with a mage, two open
    {
        std::vector<uint32_t> const picks =
            Seated({Role::Any, Role::Any}, {warriorArms},
                   {Taking(14, PRIEST, 2, true, HEALING), Taking(16, PRIEST, 2, true, HEALING), mage}, tuning);
        std::printf(
            "fit: warrior asks two holy priests and a mage, two open: after the first priest the second is -5 "
            "-> picks %s\n",
            Names(picks, names).c_str());
        Check(picks == std::vector<uint32_t>{12, 14},
              "the second seat reads the fit again: the mage before a second priest");
    }

    // The role slots decide first: a tank slot takes the protection warrior, whatever the fit of the others
    {
        std::vector<uint32_t> const picks =
            Seated({Role::Tank}, {warriorArms},
                   {Taking(11, WARRIOR, 1, false, DAMAGE), priest, Taking(17, WARRIOR, 3, false, TANKING)}, tuning);
        Check(picks == std::vector<uint32_t>{17}, "a tank slot takes the tank, not the better fit");
    }

    // Any order of the takes seats the same party
    std::vector<Answer> const crowd{warrior, mage, priest, Taking(13, DRUID, 3, true, HEALING, 2.0f),
                                    Taking(130, WARRIOR, 3, false, DAMAGE | TANKING, 1.0f)};
    Check(SameInEveryOrder({Role::Any, Role::Any, Role::Any}, {warriorArms}, crowd, tuning),
          "the same takes in any order seat the same party");
    Check(SameInEveryOrder({Role::Any, Role::Damage}, {}, crowd, tuning), "and with no party known");
    std::printf("fit: every order of five takes seats the same party\n");

    // A group of any classes still forms: the fit only ranks
    Check(Seated({Role::Any, Role::Any, Role::Any}, {warriorArms},
                 {warrior, Taking(15, WARRIOR, 2, false, DAMAGE), Taking(18, WARRIOR, 1, false, DAMAGE)}, tuning)
                  .size() == 3,
          "three warriors fill three seats for a warrior: the fit ranks, it requires nothing");
}

// A generated search: random parties, slots and takes; the same takes shuffled seat the same party, no seat is
// no more are seated than there are slots
void FitSearch()
{
    using Planner::QuestGroupRules::Seat;
    std::mt19937 random{20261215};
    auto const draw = [&random](uint32_t low, uint32_t high)
    { return std::uniform_int_distribution<uint32_t>(low, high)(random); };
    Tuning tuning;
    int runs = 0;
    int broken = 0;
    int fitted = 0;
    for (int run = 0; run < 3000; ++run)
    {
        tuning.fit.FitHealer = draw(0, 50);
        tuning.fit.FitNewClass = draw(0, 50);
        tuning.fit.FitSameSpec = draw(0, 50);
        std::vector<Seat> party;
        for (uint32_t i = draw(0, 3); i > 0; --i)
            party.push_back({CLASSES[draw(0, 9)], static_cast<uint8_t>(draw(0, 3)), draw(0, 3) == 0});
        std::vector<Role> slots;
        for (uint32_t i = draw(1, 4); i > 0; --i)
            slots.push_back(draw(0, 3) ? Role::Any : (draw(0, 1) ? Role::Healer : Role::Damage));
        std::vector<Answer> answers;
        for (uint32_t i = draw(1, 7); i > 0; --i)
        {
            uint8_t const classId = CLASSES[draw(0, 9)];
            bool const heals = TruthFits(Role::Healer, classId) && draw(0, 2) == 0;
            uint32_t const guid = 20 + i * 3 + (draw(0, 5) == 0 ? 100 : 0);
            answers.push_back(Taking(guid, classId, static_cast<uint8_t>(draw(0, 3)), heals, heals ? HEALING : DAMAGE,
                                     static_cast<float>(draw(0, 4))));
        }
        std::vector<uint32_t> const first = Seated(slots, party, answers, tuning);
        std::shuffle(answers.begin(), answers.end(), random);
        std::vector<uint32_t> const again = Seated(slots, party, answers, tuning);
        ++runs;
        fitted += !first.empty();
        bool const bad = first != again || first.size() > slots.size();
        broken += bad;
    }
    std::printf("fit search: %d runs, %d seated someone, %d broken\n", runs, fitted, broken);
    Check(broken == 0, "the shuffled takes seat the same party, never more than the slots");
    Check(fitted > runs / 2, "the fit search seats parties");
}

void RequestMoves()
{
    Tuning tuning;
    tuning.stepSeconds = {0, 10, 10, 10, 10, 60};
    FailedMemory const memory;
    uint32_t const now = 1000;
    uint8_t const steps = Steps({Step::Friends, Step::Zone});
    Request request = MakeRequest({Role::Damage, Role::Damage}, 10, 30, steps, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Ok && request.state == State::Assembling &&
              request.step == Step::Friends,
          "a request begins at its first step");
    for (uint32_t const guid : {50u, 51u, 52u})
        RecordOffer(request, {guid, 0});
    OffersMade(request);
    Receive(request, {50, request.serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now + 1);
    Check(!StepOver(request, now + 1), "a step waits while takes leave slots open and offers are unanswered");
    Receive(request, {51, request.serial, true, MAGE, 20, 2.0f, ClassRoles(MAGE)}, now + 2);
    Check(StepOver(request, now + 2), "takes that fill every open slot end the step at once");
    Change change = Advance(request, now + 2, tuning);
    Check(change.taken.size() == 2 && request.state == State::Gathering &&
              NextCheck(request, now + 2) == now + 2 + GATHER_LOOK_SECONDS &&
              NextCheck(request, request.deadline - 1) == request.deadline,
          "every slot filled: Gathering, looked at every GATHER_LOOK_SECONDS until the deadline");
    Check(Arrive(request, 50, now + 3) && request.state == State::Gathering, "one arrived");
    uint32_t const serial = request.serial;
    Check(Lose(request, 51, now + 4, tuning) && request.state == State::Assembling && request.step == Step::Friends &&
              request.serial == serial + 1 && !HasMember(request, 51) && HasMember(request, 50),
          "a lost member: back to Assembling, sought from the first step");
    Check(!RecordOffer(request, {51, 0}), "one that could not come is not offered again");
    Check(!Lose(request, 99, now + 4, tuning), "a non-member is not lost");
    Close(request, {{52, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}}, now + 5, tuning);
    Check(request.state == State::Gathering, "the slot filled again");
    Arrive(request, 52, now + 6);
    Check(request.state == State::Gathering, "not all there without the asker");
    Arrive(request, 1, now + 7);
    Check(request.state == State::Ended && request.reason == EndReason::Done, "all there: a meet is done");

    // The world thread's look (WS12d): who stands at the meeting place is counted again from nothing every time
    request = MakeRequest({Role::Damage, Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Close(request, {{60, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, {61, 0, true, MAGE, 20, 2.0f, ClassRoles(MAGE)}},
          now + 1, tuning);
    Check(request.state == State::Gathering && !Gather(request, {1, 60}, now + 2) && request.state == State::Gathering,
          "two of three there: gathering");
    Check(!Gather(request, {1, 61}, now + 4) && request.state == State::Gathering &&
              std::none_of(request.slots.begin(), request.slots.end(),
                           [](Slot const& slot) { return slot.member == 60 && slot.arrived; }),
          "one that came and went again does not count");
    Request late = request;
    Check(!Gather(late, {1, 60, 61}, now + 100) && late.state == State::Ended && late.reason == EndReason::Deadline,
          "all there at the deadline: it ends Deadline, not done");
    Check(
        Lose(request, 61, now + 5, tuning) && !Gather(request, {1, 60}, now + 6) && request.state == State::Assembling,
        "a lost member: back to Assembling, which is not gathered");
    Close(request, {{62, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}}, now + 7, tuning);
    Check(request.state == State::Gathering && !Gather(request, {1, 60, 61}, now + 8),
          "the lost bot standing there does not count for its old slot");
    Check(
        Gather(request, {77, 62, 1, 60}, now + 9) && request.state == State::Ended && request.reason == EndReason::Done,
        "all there, a passer-by beside them: a meet is done");
    Check(AtMeeting(15.0f, 0.0f, 0.0f) && AtMeeting(8.0f, 8.0f, 8.0f) && !AtMeeting(9.0f, 9.0f, 9.0f) &&
              !AtMeeting(0.0f, 0.0f, 15.5f) && !AtMeeting(std::nanf(""), 0.0f, 0.0f) && MEET_YARDS == 15.0f,
          "the meeting radius is 15 yards in 3D");

    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Close(request, {{53, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}}, now + 1, tuning);
    Check(request.state == State::Gathering && NextCheck(request, now + 99) == now + 100,
          "gathering until the deadline");
    Advance(request, now + 99, tuning);
    Check(request.state == State::Gathering, "live before the deadline");
    Advance(request, now + 100, tuning);
    Check(request.state == State::Ended && request.reason == EndReason::Deadline && request.step == Step::None,
          "the deadline ends it");

    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Close(request, {{54, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}}, now + 1, tuning);
    Check(Lose(request, 54, now + 100, tuning) && request.reason == EndReason::Deadline,
          "a loss at the deadline ends it");
    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Close(request, {{55, 0, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}}, now + 1, tuning);
    Check(!Arrive(request, 55, now + 100) && request.reason == EndReason::Deadline, "no arrival after the deadline");

    request = MakeRequest({Role::Damage}, 10, 30, steps, now + 100);
    Check(Begin(request, memory, now + 100, tuning) == Start::Invalid, "a deadline must lie after now");
    request = MakeRequest({}, 10, 30, steps, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Invalid, "a request has a slot");
    request = MakeRequest({Role::Damage}, 31, 30, steps, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Invalid, "a band runs low to high");
    request = MakeRequest({Role::Damage}, 10, 30, 0, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Invalid, "a request has a step");
    request = MakeRequest({Role::Damage}, 10, 30, 1, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Invalid, "no step none");
    request = MakeRequest(std::vector<Role>(MAX_SLOTS + 1, Role::Any), 10, 30, steps, now + 100);
    Check(Begin(request, memory, now, tuning) == Start::Invalid, "at most MAX_SLOTS slots");

    // After a restart: an Assembling request starts its current step again in a new round, a Gathering one goes on
    request = MakeRequest({Role::Damage, Role::Damage}, 10, 30, steps, now + 100);
    Begin(request, memory, now, tuning);
    Advance(request, now + 10, tuning);
    Check(request.step == Step::Zone, "in the zone step");
    Request reloaded = MakeRequest({}, 0, 0, 0, request.deadline);
    Check(ParseNeeds(FormatNeeds(request), reloaded), "its needs reload");
    reloaded.step = request.step;
    Resume(reloaded, now + 20, tuning);
    Check(reloaded.state == State::Assembling && reloaded.step == Step::Zone && reloaded.stepEnds == now + 30 &&
              reloaded.offered.empty(),
          "a resumed request starts its current step again");
    reloaded.state = State::Gathering;
    Resume(reloaded, now + 21, tuning);
    Check(reloaded.state == State::Assembling && reloaded.step == Step::Friends,
          "a stored Gathering with an open slot seeks it again");
    Check(Cancel(reloaded) && !Cancel(reloaded), "a cancel ends once");
}

void Memory()
{
    Tuning tuning;
    tuning.memorySeconds = 300;
    FailedMemory memory;
    uint32_t const now = 1000;
    Request ended = MakeRequest({Role::Damage}, 10, 30, Steps({Step::Zone}), now + 100);
    ended.state = State::Ended;
    ended.reason = EndReason::Failed;
    memory.Remember(ended, now, tuning);
    Check(memory.Blocks(1, Kind::Meet, 5, now) && memory.Blocks(1, Kind::Meet, 5, now + 299),
          "a failed request is remembered");
    Check(!memory.Blocks(1, Kind::Meet, 5, now + 300), "allowed at expiry");
    Check(!memory.Blocks(1, Kind::Meet, 6, now) && !memory.Blocks(2, Kind::Meet, 5, now), "by asker and target");
    Request again = MakeRequest({Role::Damage}, 10, 30, Steps({Step::Zone}), now + 500);
    Check(Begin(again, memory, now + 10, tuning) == Start::RecentlyFailed, "a new request inside the memory");
    Check(Begin(again, memory, now + 300, tuning) == Start::Ok, "a new request after it");
    ended.reason = EndReason::Deadline;
    ended.target = 6;
    memory.Remember(ended, now, tuning);
    ended.reason = EndReason::Cancelled;
    ended.target = 7;
    memory.Remember(ended, now, tuning);
    ended.reason = EndReason::Done;
    ended.target = 8;
    memory.Remember(ended, now, tuning);
    Check(memory.Blocks(1, Kind::Meet, 6, now) && !memory.Blocks(1, Kind::Meet, 7, now) &&
              !memory.Blocks(1, Kind::Meet, 8, now),
          "failed and deadline count, cancelled and done do not");
    std::vector<uint32_t> listed;
    bool untilRight = true;
    memory.ForEach(Kind::Meet, now,
                   [&](uint32_t asker, uint32_t target, uint32_t until)
                   {
                       listed.push_back(asker * 100 + target);
                       untilRight = untilRight && until == now + 300;
                   });
    Check(listed == std::vector<uint32_t>{105, 106} && untilRight, "the kind's live blocks listed with their end");
    uint32_t others = 0;
    memory.ForEach(Kind::Dungeon, now, [&others](uint32_t, uint32_t, uint32_t) { ++others; });
    memory.ForEach(Kind::Meet, now + 300, [&others](uint32_t, uint32_t, uint32_t) { ++others; });
    Check(others == 0, "another kind's blocks and expired ones are not listed");
    Check(memory.Size() == 2 && memory.Prune(now + 299) == 0 && memory.Prune(now + 300) == 2 && memory.Size() == 0,
          "expired entries drop");
}

void Needs()
{
    Request request = MakeRequest({Role::Tank, Role::Healer, Role::Damage, Role::Any}, 15, 20,
                                  Steps({Step::Friends, Step::Guild, Step::Zone}), 2000);
    request.slots[0].member = 4021;
    request.slots[3].minLevel = 1;
    request.slots[3].maxLevel = 255;
    std::string const text = FormatNeeds(request);
    Check(text == "124 t15-20:4021,h15-20,d15-20,a1-255", "the needs text: " + text);
    Request parsed;
    Check(ParseNeeds(text, parsed) && parsed.steps == request.steps && parsed.slots.size() == 4 &&
              parsed.slots[0].member == 4021 && parsed.slots[0].role == Role::Tank && parsed.slots[3].maxLevel == 255 &&
              FormatNeeds(parsed) == text,
          "the needs text round trip");

    Request longest = MakeRequest(std::vector<Role>(MAX_SLOTS, Role::Healer), 100, 255,
                                  Steps({Step::Friends, Step::Guild, Step::Earshot, Step::Zone, Step::City}), 2000);
    for (Slot& slot : longest.slots)
        slot.member = 4000000000u + static_cast<uint32_t>(&slot - longest.slots.data());
    std::string const longText = FormatNeeds(longest);
    Check(longText.size() <= NEEDS_LENGTH && ParseNeeds(longText, parsed) && FormatNeeds(parsed) == longText,
          "the longest request fits " + std::to_string(NEEDS_LENGTH) + " characters (" +
              std::to_string(longText.size()) + ")");

    std::string const bad[] = {"",         "12",     " t1-2",     "6 t1-2",  "21 t1-2",  "11 t1-2",         "1 x1-2",
                               "1 t0-2",   "1 t5-2", "1 t1-256",  "1 t1-2,", "1 t1-2:0", "1 t1-2:7,d1-2:7", "1 t-2",
                               "1 t1-2:x", "1 t1",   "1 t1-2:4-5"};
    for (std::string const& text : bad)
        Check(!ParseNeeds(text, parsed), "bad needs refused: '" + text + "'");
    std::string tooMany = "1 ";
    for (size_t i = 0; i <= MAX_SLOTS; ++i)
        tooMany += i ? ",d1-2" : "d1-2";
    Check(!ParseNeeds(tooMany, parsed), "too many slots refused");
}

// ---- The search ----

std::string Hex(uint64_t value)
{
    std::ostringstream text;
    text << "0x" << std::hex << value;
    return text.str();
}

constexpr uint64_t SEED = 0x5EED12A0C0FFEEull;
constexpr int CASES = 1500;

struct Rng
{
    uint64_t state;

    uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<uint32_t>(state >> 32);
    }

    uint32_t Below(uint32_t bound) { return bound ? Next() % bound : 0; }
    uint32_t Range(uint32_t low, uint32_t high) { return low + Below(high - low + 1); }
    bool Chance(uint32_t perMille) { return Below(1000) < perMille; }
};

struct Invariant
{
    char const* name = "";
    int held = 0;
    int broken = 0;
    std::string first = "";
};

std::array<Invariant, 7> invariants = {{{"every request ends by its deadline"},
                                        {"a party never exceeds its slots"},
                                        {"at Gathering every slot's role and level band holds"},
                                        {"no candidate is offered the same request twice in one step"},
                                        {"a bot a purpose holds is offered nothing"},
                                        {"a failed request is not repeated inside its memory"},
                                        {"Ready only with the asker and every member at the meeting place now"}}};

int questingOffered = 0;  // WS20a: how often the search offered a questing group's member that plays

struct World
{
    WhoSnapshot who;
    WhoEntry asker;
    FriendList friends;
    std::map<uint32_t, uint8_t> gaveLevel;  // the level a bot gives in its answer (a few levelled since the refresh)
};

World MakeWorld(Rng& rng)
{
    World world;
    world.asker.guid = 1;
    world.asker.zoneId = 12;
    world.asker.guildId = rng.Chance(700) ? 7 : 0;
    world.asker.level = 20;
    world.asker.classId = CLASSES[rng.Below(CLASSES.size())];
    world.who.Add(world.asker);
    uint32_t const count = rng.Range(5, 60);
    for (uint32_t i = 0; i < count; ++i)
    {
        WhoEntry entry;
        entry.guid = 100 + i;
        entry.zoneId = rng.Range(12, 14);
        entry.mapId = rng.Chance(800) ? 0 : 1;
        entry.instanceId = rng.Chance(850) ? 0 : 3;
        entry.x = static_cast<float>(rng.Range(0, 1200)) - 600.0f;
        entry.y = static_cast<float>(rng.Range(0, 1200)) - 600.0f;
        entry.guildId = std::array<uint32_t, 3>{0, 7, 8}[rng.Below(3)];
        entry.level = static_cast<uint8_t>(rng.Range(10, 30));
        entry.classId = CLASSES[rng.Below(CLASSES.size())];
        entry.team = rng.Chance(750) ? 0 : 1;
        entry.purpose = rng.Chance(250);
        entry.purposeKind = static_cast<uint8_t>(rng.Below(GroupPurposeRules::KIND_WORDS.size()));
        entry.purposeState = static_cast<uint8_t>(rng.Below(3));
        world.who.Add(entry);
        world.gaveLevel[entry.guid] = static_cast<uint8_t>(entry.level + (rng.Chance(100) ? 6 : 0));
    }
    std::set<uint32_t> partners;
    uint32_t const friends = rng.Below(10);
    for (uint32_t i = 0; i < friends; ++i)
    {
        uint32_t const partner = rng.Chance(850) ? 100 + rng.Below(count) : 900 + i;  // 900+: offline
        if (partners.insert(partner).second)
            world.friends.push_back({partner, rng.Range(0, 150)});
    }
    std::sort(world.friends.begin(), world.friends.end(),
              [](auto const& a, auto const& b) { return a.second > b.second; });
    return world;
}

Tuning MakeTuning(Rng& rng)
{
    Tuning tuning;
    for (uint8_t step = 1; step < LAST_STEP; ++step)
        tuning.stepSeconds[step] = rng.Range(0, 30);
    tuning.stepSeconds[static_cast<uint8_t>(Step::City)] = rng.Range(0, 90);
    tuning.memorySeconds = rng.Range(30, 400);
    return tuning;
}

Request GenerateRequest(Rng& rng, uint32_t now)
{
    Request request;
    request.asker = 1;
    request.kind = Kind::Meet;
    request.target = rng.Range(1, 2);
    uint32_t const slots = rng.Range(1, 5);
    for (uint32_t i = 0; i < slots; ++i)
    {
        uint8_t const low = static_cast<uint8_t>(rng.Range(8, 28));
        request.slots.push_back({static_cast<Role>(rng.Below(4)), low, static_cast<uint8_t>(low + rng.Below(8))});
    }
    while (!request.steps)
        for (uint8_t step = 1; step <= LAST_STEP; ++step)
            if (rng.Chance(600))
                request.steps |= StepBit(static_cast<Step>(step));
    request.deadline = now + rng.Range(5, 240);
    return request;
}

struct Pending
{
    uint32_t at;
    Answer answer;
};

class CaseRun
{
public:
    CaseRun(int index, uint64_t seed) : _index(index), _seed(seed), _rng{seed}
    {
        _world = MakeWorld(_rng);
        _tuning = MakeTuning(_rng);
    }

    void Run()
    {
        uint32_t now = 1000;
        uint32_t const requests = _rng.Range(1, 4);
        for (uint32_t n = 0; n < requests; ++n)
        {
            if (n)
                now += _rng.Below(_tuning.memorySeconds + _tuning.memorySeconds / 2);
            if (_rng.Chance(300))
                _memory.Prune(now);
            _request = GenerateRequest(_rng, now);
            bool const inside = InsideMemory(_failures, _request, now, _tuning.memorySeconds);
            Start const start = Begin(_request, _memory, now, _tuning);
            if (inside)
                _exercised[5] = true;
            if ((start == Start::RecentlyFailed) != inside)
                Broken(5, now, inside ? "a request inside the memory began" : "a request outside the memory refused");
            if (start == Start::Invalid)
                Broken(0, now, "a generated request was invalid");
            if (start != Start::Ok)
                continue;

            _exercised[0] = true;
            now = RunRequest(now);
            if (TruthFailed(_request.reason))
                _failures.push_back({_request.asker, _request.kind, _request.target, now});
            _memory.Remember(_request, now, _tuning);
        }

        for (size_t i = 0; i < invariants.size(); ++i)
            if (_exercised[i] && !_brokenHere[i])
                ++invariants[i].held;
    }

private:
    void Broken(size_t invariant, uint32_t now, std::string const& what)
    {
        _brokenHere[invariant] = true;
        Invariant& entry = invariants[invariant];
        if (entry.broken++)
            return;
        std::ostringstream text;
        text << "case " << _index << " (seed " << Hex(_seed) << ") at " << now << ", request " << FormatNeeds(_request)
             << " deadline " << _request.deadline << ": " << what;
        entry.first = text.str();
    }

    // Runs the request second by second as the manager would, until it ended and every answer sent has arrived;
    // returns the time it ended
    uint32_t RunRequest(uint32_t now)
    {
        _pending.clear();
        _offerLog.clear();
        _validTakes.clear();
        _party.clear();
        _gave.clear();
        _offeredSerial = 0;
        _cityOffersAt = 0;
        _before = _request.state;
        uint32_t endedAt = 0;
        uint32_t const deadline = _request.deadline;
        for (uint32_t t = now; t <= deadline + 15 && (IsLive(_request) || !_pending.empty()); ++t)
        {
            Answers(t);
            Events(t);
            Manager(t);
            if (!EndsByDeadline(_request, t))
                Broken(0, t, "live after the manager's look at the deadline");
            if (!endedAt && !IsLive(_request))
                endedAt = t;
        }

        if (IsLive(_request) || endedAt > deadline)
            Broken(0, endedAt, "not ended by its deadline");
        return endedAt ? endedAt : deadline;
    }

    void After(uint32_t now)
    {
        if (ProgressAfterDeadline(_before, _request, now))
            Broken(0, now, "progress at or after the deadline");
        if (!IsLive(_request) && (_before == State::Assembling || _before == State::Gathering) &&
            _request.state != State::Ended && _request.state != State::Ready)
            Broken(0, now, "left the live states without an end");
        if (!PartyWithinSlots(_request, _party))
            Broken(1, now, "the party left its slots");
        if (_request.state == State::Gathering)
        {
            _exercised[2] = true;
            if (!SlotsHold(_request, _gave))
                Broken(2, now, "a slot's role or band does not hold");
        }
        _before = _request.state;
    }

    void Answers(uint32_t now)
    {
        std::vector<Pending> due;
        for (size_t i = 0; i < _pending.size();)
            if (_pending[i].at <= now)
            {
                due.push_back(_pending[i]);
                _pending[i] = _pending.back();
                _pending.pop_back();
            }
            else
                ++i;
        for (size_t i = due.size(); i > 1; --i)
            std::swap(due[i - 1], due[_rng.Below(static_cast<uint32_t>(i))]);

        for (Pending const& pending : due)
        {
            Answer const& answer = pending.answer;
            bool const inTime = IsLive(_request) && _request.state == State::Assembling &&
                                answer.serial == _request.serial && now < _request.stepEnds &&
                                _offerLog.count({answer.serial, answer.guid});
            State const state = _request.state;
            Heard const heard = Receive(_request, answer, now);
            if (heard == Heard::Counted && !inTime)
                Broken(1, now, "an answer counted outside its step or time");
            if (heard == Heard::Counted && answer.take)
                _validTakes.insert({answer.serial, answer.guid});
            if (_request.state != state)
                Broken(0, now, "an answer moved the request");
            After(now);
            if (StepOver(_request, now))
                AdvanceNow(now);
        }
    }

    void Events(uint32_t now)
    {
        if (!IsLive(_request))
            return;
        std::vector<uint32_t> members;
        for (Slot const& slot : _request.slots)
            if (slot.member)
                members.push_back(slot.member);
        if (!members.empty() && _rng.Chance(25))
        {
            uint32_t const member = members[_rng.Below(static_cast<uint32_t>(members.size()))];
            if (Lose(_request, member, now, _tuning))
                _party.erase(member);
            After(now);
        }
        if (_rng.Chance(10))
        {
            uint32_t const guid = 100 + _rng.Below(80);
            bool const member = std::count(members.begin(), members.end(), guid) > 0;
            bool const gone = Lose(_request, guid, now, _tuning);
            if (gone != member)
                Broken(1, now, "a loss that does not match membership");
            if (gone)
                _party.erase(guid);
            After(now);
        }
        // The world thread's look (WS12d): a random part of the party stands at the meeting place now; one that came
        // and went again does not count, so Ready needs everyone in this look
        if (_request.state == State::Gathering && _rng.Chance(300))
        {
            std::vector<uint32_t> present;
            size_t party = 1;
            for (Slot const& slot : _request.slots)
                if (slot.member)
                {
                    ++party;
                    if (_rng.Chance(700))
                        present.push_back(slot.member);
                }
            if (_rng.Chance(700))
                present.push_back(_request.asker);
            uint32_t const passer = 100 + _rng.Below(80);  // a passer-by is no member
            if (_rng.Chance(50) && passer != _request.asker && !HasMember(_request, passer))
                present.push_back(passer);
            size_t const members = std::count_if(present.begin(), present.end(), [this](uint32_t guid)
                                                 { return guid == _request.asker || HasMember(_request, guid); });
            bool const all = members == party && party == _request.slots.size() + 1;
            bool const ready = Gather(_request, present, now);
            _exercised[6] = true;
            if (now < _request.deadline && ready != all)
                Broken(6, now, all ? "all there and not ready" : "ready without all there");
            if (ready && !(_request.state == State::Ended && _request.reason == EndReason::Done))
                Broken(6, now, "a meet that is ready did not end done");
            After(now);
        }
        if (_rng.Chance(2))
        {
            Cancel(_request);
            After(now);
        }
    }

    void Manager(uint32_t now)
    {
        // As the manager (WS12e): a city step is held until the asker arrives, and only the deadline ends it before
        if (IsLive(_request) && now >= NextCheck(_request, now) && !AwaitsArrival(now))
            AdvanceNow(now);
        for (int guard = 0; guard < 20 && IsLive(_request); ++guard)
        {
            if (_request.state == State::Assembling && _request.serial != _offeredSerial)
            {
                _offeredSerial = _request.serial;
                if (_request.step == Step::City)
                    _cityOffersAt = now + _rng.Below(2 * _tuning.stepSeconds[static_cast<uint8_t>(Step::City)] + 1);
                else
                    MakeOffers(now);
            }
            if (_cityOffersAt && now >= _cityOffersAt && _request.serial == _offeredSerial &&
                _request.step == Step::City && !_request.offersMade)
            {
                _cityOffersAt = 0;
                RestartStepTime(_request, now, _tuning);
                MakeOffers(now);
            }
            if (AwaitsArrival(now) || !StepOver(_request, now))
                break;
            AdvanceNow(now);
        }
    }

    bool AwaitsArrival(uint32_t now) const
    {
        return _request.state == State::Assembling && _request.step == Step::City && !_request.offersMade &&
               _request.serial == _offeredSerial && now < _request.deadline;
    }

    void AdvanceNow(uint32_t now)
    {
        uint32_t const serial = _request.serial;
        size_t const open = OpenSlots(_request);
        std::set<uint32_t> before;
        for (Slot const& slot : _request.slots)
            if (slot.member)
                before.insert(slot.member);
        Change const change = Advance(_request, now, _tuning);
        if (change.taken.size() > open)
            Broken(1, now, "more taken than open slots");
        for (uint32_t const guid : change.taken)
        {
            _exercised[1] = true;
            if (!_validTakes.count({serial, guid}) || before.count(guid))
                Broken(1, now, "taken without a take in time to an offer of the step");
            if (!_party.insert(guid).second)
                Broken(1, now, "a member taken again");
        }
        After(now);
    }

    void MakeOffers(uint32_t now)
    {
        std::set<uint32_t> heldNow;
        for (WhoEntry const& entry : _world.who.entries)
            if (_rng.Chance(100))
                heldNow.insert(entry.guid);
        auto const held = [&heldNow](WhoEntry const& entry) { return WhoHeld(entry) || heldNow.count(entry.guid) > 0; };
        auto const nobodyHeld = [](WhoEntry const&) { return false; };

        for (Offer const& offer : Candidates(_request, _world.asker, _world.who, _world.friends, nobodyHeld, _tuning))
            if (!FreeToOffer(_request, _world.who.Find(offer.guid), heldNow))
                _exercised[4] = true;

        std::vector<Offer> const offers = Candidates(_request, _world.asker, _world.who, _world.friends, held, _tuning);
        uint32_t const stepSeconds = _tuning.stepSeconds[static_cast<uint8_t>(_request.step)];
        for (Offer const& offer : offers)
        {
            WhoEntry const* entry = _world.who.Find(offer.guid);
            if (!FreeToOffer(_request, entry, heldNow))
                Broken(4, now, "offered a held bot " + std::to_string(offer.guid));
            if (entry && entry->purpose)
                ++questingOffered;  // WS20a: a questing group's member that plays
            if (!RecordOffer(_request, offer))
                continue;
            _exercised[3] = true;
            if (!_offerLog.insert({_request.serial, offer.guid}).second)
                Broken(3, now, "offered twice in a step: " + std::to_string(offer.guid));
            if (_rng.Chance(200) && RecordOffer(_request, offer))
                Broken(3, now, "a second offer recorded: " + std::to_string(offer.guid));
            if (!entry || !_rng.Chance(850))
                continue;
            // Its spec: one of the roles its class can fill
            std::vector<uint8_t> specs;
            for (Role const role : {Role::Tank, Role::Healer, Role::Damage})
                if (ClassRoles(entry->classId) & RoleBit(role))
                    specs.push_back(RoleBit(role));
            Answer answer{offer.guid,
                          _request.serial,
                          _rng.Chance(450),
                          entry->classId,
                          _world.gaveLevel[offer.guid],
                          static_cast<float>(_rng.Below(500)),
                          specs.empty() ? uint8_t{0} : specs[_rng.Below(static_cast<uint32_t>(specs.size()))]};
            _gave[offer.guid] = {answer.classId, answer.level, answer.roles};
            _pending.push_back({now + _rng.Below(stepSeconds + 8), answer});
            if (_rng.Chance(100))
                _pending.push_back({now + _rng.Below(stepSeconds + 8), answer});
        }
        OffersMade(_request);

        // Stray answers: from a bot never offered in this step, and to an older step
        if (_rng.Chance(300))
        {
            uint32_t const stranger = 100 + _rng.Below(60);
            if (!_offerLog.count({_request.serial, stranger}))
                _pending.push_back(
                    {now + _rng.Below(5), {stranger, _request.serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}});
        }
        if (_rng.Chance(300) && !_offerLog.empty())
        {
            auto it = _offerLog.begin();
            std::advance(it, _rng.Below(static_cast<uint32_t>(_offerLog.size())));
            if (it->first != _request.serial)
                _pending.push_back(
                    {now + _rng.Below(5), {it->second, it->first, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}});
        }
    }

    int _index;
    uint64_t _seed;
    Rng _rng;
    World _world;
    Tuning _tuning;
    FailedMemory _memory;
    std::vector<Failure> _failures;
    Request _request;
    std::vector<Pending> _pending;
    OfferLog _offerLog;
    std::set<std::pair<uint32_t, uint32_t>> _validTakes;
    std::set<uint32_t> _party;
    std::map<uint32_t, Gave> _gave;
    uint32_t _offeredSerial = 0;
    uint32_t _cityOffersAt = 0;
    State _before = State::Assembling;
    std::array<bool, 7> _exercised{};
    std::array<bool, 7> _brokenHere{};
};

void Search()
{
    questingOffered = 0;
    for (int index = 0; index < CASES; ++index)
    {
        uint64_t const seed = SEED ^ (static_cast<uint64_t>(index + 1) * 0x9E3779B97F4A7C15ull);
        CaseRun(index, seed ? seed : 1).Run();
    }

    for (size_t i = 0; i < invariants.size(); ++i)
    {
        Invariant const& entry = invariants[i];
        std::cout << "invariant " << i + 1 << " (" << entry.name << "): held over " << entry.held << " generated cases";
        if (entry.broken)
            std::cout << ", broken in " << entry.broken << "; first: " << entry.first;
        std::cout << "\n";
        Check(!entry.broken, std::string("invariant ") + entry.name + " (search seed " + Hex(SEED) + ")");
        Check(entry.held > 0, std::string("invariant ") + entry.name + " exercised by the search");
    }
    std::cout << "WS20a: questing members that play offered " << questingOffered << " times\n";
    Check(questingOffered > 0, "WS20a: the search offers questing members that play (mutant: every purpose holds)");
}
}  // namespace

int main()
{
    PurposeMoves();
    RolesOfClasses();
    Cities();
    StepOrder();
    CandidatesTable();
    SpecOffers();
    Answers();
    BestFits();
    SpecTakes();
    FitPicks();
    FitSearch();
    RequestMoves();
    Memory();
    Needs();
    Search();

    std::cout << "assembly-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
