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
// Groups-2 GR19a adds a seat offered to a person (PersonOffers, PersonSearch): only an elite request offers one, by the
// bots' rules for its step (the guild step: the asker's guild); once per request; no step waits for it; its yes seats
// it while a seat of its role is open and the request lives; and a request decides with persons in reach exactly as
// without them.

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

// 5. An offered bot is held by no purpose: not its own (the caller's look at it), not this one. A
// questing group that plays holds nobody (WS20a, WS.77): kind questing (1) at Ready (2). Every other purpose holds, a
// questing group that asks for itself too (its purpose reopened as a request: elite, or not at Ready)
bool TruthHolds(uint8_t kind, uint8_t state) { return kind != 1 || state != 2; }

bool FreeToOffer(Request const& request, WhoEntry const* entry, std::set<uint32_t> const& heldNow)
{
    return entry && !heldNow.count(entry->guid) && entry->guid != request.asker && !HasMember(request, entry->guid);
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

void AskDetails()
{
    Check(DungeonAskDetail("Deadmines", "tank", true) == "Deadmines", "guild line: the dungeon alone");
    Check(DungeonAskDetail("Deadmines", "tank", false) == "Deadmines, as tank", "whisper and yell keep the role");
    Check(DungeonAskDetail("Deadmines", "", false) == "Deadmines" &&
              DungeonAskDetail("Deadmines", "", true) == "Deadmines",
          "an any seat names no role");
    Check(DungeonAskDetail("", "tank", false).empty() && DungeonAskDetail("", "tank", true).empty(),
          "unknown dungeon: no detail");
}

void Cities()
{
    Check(NearestCity({90.0f, 30.0f, 60.0f}) == 1u, "city: the shortest way");
    Check(NearestCity({-1.0f, 80.0f, -2.0f}) == 1u, "city: no route and capped are no way");
    Check(!NearestCity({}) && !NearestCity({-1.0f, std::numeric_limits<float>::quiet_NaN()}), "city: none reachable");
    Check(NearestCity({50.0f, 50.0f}) == 0u, "city: a tie takes the first");
}

// Planner PX2d: which capitals are worth the city step's walk. Spot 0 is the nearer one and empty, spot 1 has the
// company, so the filtered ways decide where the asker goes
void WorthCities()
{
    std::vector<CitySpot> const spots = {{0, 1519, -8800.0f, 600.0f, 95.0f}, {0, 1537, -4900.0f, -950.0f, 500.0f}};
    std::vector<float> const seconds = {30.0f, 90.0f};
    Tuning const tuning;
    WhoEntry const asker = Who(1, WARRIOR, 20);
    WhoEntry there = Who(2, PALADIN, 20);
    there.mapId = 0;
    there.zoneId = 1537;
    there.x = -4900.0f;
    there.y = -950.0f;
    there.z = 500.0f;

    Request request = MakeRequest({Role::Healer}, 15, 25, Steps({Step::City}), 10000);
    StartStep(request, Step::City, 0, tuning);
    auto const free = [](WhoEntry const&) { return false; };
    auto const busy = [](WhoEntry const&) { return true; };
    auto const nobody = [](uint32_t) { return uint32_t{0}; };
    auto const worth = [&](WhoEntry const& entry, auto const& held)
    {
        WhoSnapshot who;
        who.Add(entry);
        return CitiesWorth(request, asker, who, spots, held, nobody, tuning);
    };
    auto const walk = [&](uint8_t mask)
    {
        std::vector<float> ways;
        for (size_t index = 0; index < spots.size(); ++index)
            ways.push_back(mask & (1u << index) ? seconds[index] : -1.0f);
        return NearestCity(ways);
    };

    WhoSnapshot const none;
    uint8_t const empty = CitiesWorth(request, asker, none, spots, free, nobody, tuning);
    Check(!empty && !walk(empty), "city worth: empty capitals, no walk");
    Check(worth(there, free) == 2u && walk(worth(there, free)) == 1u,
          "city worth: a fitting bot, a walk there although an empty one is nearer");
    Check(!worth(there, busy), "city worth: a held bot is none");
    WhoEntry other = there;
    other.classId = WARRIOR;
    Check(!worth(other, free), "city worth: a wrong role is none");
    other = there;
    other.level = 40;
    Check(!worth(other, free), "city worth: a wrong level is none");
    other = there;
    other.team = 1;
    Check(!worth(other, free), "city worth: the other side is none");

    WhoEntry person = there;
    person.classId = WARRIOR;
    person.person = true;
    person.grouped = true;
    Check(worth(person, free) == 2u, "city worth: a person, a walk");
    person.team = 1;
    Check(!worth(person, free), "city worth: the other side's person is none");

    request.asked.insert(there.guid);
    Check(!worth(there, free), "city worth: an asked bot is none");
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
    Check(StepWord(Step::Earshot) == "earshot" && ParseStep("who") == Step::Who && ParseStep("city") == Step::City &&
              !ParseStep("raid") && !ParseStep(""),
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

    // A list (Request::only): only listed guildmates; an empty one offers as before
    request.step = Step::Guild;
    request.only = {7, 8, 10};
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{7},
          "list: a listed guildmate, not a held one and not a listed stranger");
    request.only = {8, 10};
    Check(Candidates(request, asker, who, friends, held, tuning).empty(), "list: an unlisted guildmate is not offered");
    Check(!RecordOffer(request, {7, 0}), "list: no offer to an unlisted bot is recorded");
    request.only.clear();
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{7},
          "list: an empty one offers as without one");

    // Only a healer is open: a mage fits no open slot, the priest does
    request.slots[0].member = 30;
    request.slots[1] = {Role::Healer, 15, 25};
    request.step = Step::Zone;
    Check(Guids(Candidates(request, asker, who, friends, held, tuning)) == std::set<uint32_t>{17},
          "only bots that fit an open slot");

    // WS20a (WS.77): the holding purposes over every kind and state (the look at the bot, FreshLook)
    {
        bool exact = true;
        for (uint8_t kind = 0; kind < GroupPurposeRules::KIND_WORDS.size(); ++kind)
            for (uint8_t state = 0; state < GroupPurposeRules::STATE_WORDS.size(); ++state)
                exact = exact &&
                        PurposeHolds(static_cast<Kind>(kind), static_cast<State>(state)) == TruthHolds(kind, state);
        Check(exact, "WS20a: PurposeHolds is the truth over every kind and state");
    }

    // Offers: once per round; never the asker, a member or one that could not come
    request.step = Step::Zone;
    Check(RecordOffer(request, {17, 0}) && !RecordOffer(request, {17, 0}), "no second offer in a step");
    Check(!RecordOffer(request, {1, 0}) && !RecordOffer(request, {16, 0}), "no offer to the asker or a member");
    request.offered.clear();
    Check(!RecordOffer(request, {17, 0}), "no second offer in a round");
}

// Dungeons-4 WJ30: the step `who` opens only where an open role has fewer than 8 bots that fit on the server
void LastCall()
{
    Tuning const tuning;
    FailedMemory const memory;
    uint32_t const now = 1000;
    WhoEntry asker = Who(1, PRIEST, 20);
    asker.roles = RoleBit(Role::Healer);
    auto const roster = [&asker](uint32_t healers)
    {
        WhoSnapshot who;
        who.Add(asker);
        for (uint32_t index = 0; index < healers; ++index)
        {
            WhoEntry healer = Who(100 + index, PRIEST, 20);
            healer.roles = RoleBit(Role::Healer);
            healer.instanceId = 3;  // in a dungeon: counted and asked
            who.Add(healer);
        }
        for (uint32_t index = 0; index < 50; ++index)
            who.Add(Who(200 + index, MAGE, 20));
        for (uint32_t index = 0; index < 3; ++index)
        {
            WhoEntry other = Who(300 + index, PRIEST, 20);
            other.roles = RoleBit(Role::Healer);
            other.team = 1;
            who.Add(other);
        }
        WhoEntry person = Who(400, PRIEST, 20);  // beside the asker, in its zone
        person.person = true;
        person.zoneId = asker.zoneId;
        who.Add(person);
        return who;
    };
    auto const free = [](WhoEntry const&) { return false; };
    Request request = MakeRequest({Role::Healer, Role::Damage}, 15, 25, Steps({Step::Who}), now + 600);
    request.kind = Kind::Dungeon;
    Check(Begin(request, memory, now, tuning) == Start::Ok && request.step == Step::Who, "who: a request begins");
    auto const offered = [&](uint32_t healers, auto const& held)
    { return Candidates(request, asker, roster(healers), {}, held, tuning); };

    std::vector<Offer> const open = offered(7, free);
    Check(open.size() == 57 && Guids(open).count(100) && Guids(open).count(200) && !Guids(open).count(400) &&
              !Guids(open).count(300),
          "who: seven fitting healers open the step, for both slots and no person");
    Check(offered(8, free).empty(), "who: eight fitting healers do not open it");
    auto const one = [](WhoEntry const& entry) { return entry.guid == 100; };
    Check(offered(7, one).size() == 56, "who: a held bot is counted, not asked");
    request.asked.insert(101);
    Check(!Guids(offered(7, free)).count(101), "who: a bot an earlier step asked this round is not asked again");
    request.asked.clear();
    request.slots[0].member = 30;
    Check(offered(7, free).empty(), "who: a filled healer's slot: the damage slot's 50 bots keep it shut");

    Request wait = MakeRequest({Role::Any}, 15, 25, Steps({Step::Zone, Step::Who}), now + 600);
    wait.kind = Kind::Dungeon;
    Begin(wait, memory, now, tuning);
    RecordOffer(wait, {400, 0, true});
    PersonsAsked(wait, now, tuning);
    OffersMade(wait);
    Advance(wait, now, tuning);
    bool const last = wait.step == Step::Who && wait.state == State::Assembling;
    OffersMade(wait);
    Advance(wait, now, tuning);
    Check(last && wait.state == State::Assembling && wait.stepEnds == now + tuning.personSeconds,
          "who: a person asked at the zone keeps its wait past a passed-over last call");
}

// WJ14: the look at the bot itself decides whether it is held, not the who entry's purpose at the last refresh
void FreshLook()
{
    Tuning const tuning;
    FailedMemory const memory;
    uint32_t const now = 1000;
    WhoEntry const asker = Who(1, WARRIOR, 20);
    WhoSnapshot roster;
    roster.Add(asker);
    for (uint32_t const guid : {2u, 3u, 4u})
    {
        WhoEntry entry = Who(guid, PRIEST, 20);
        entry.zoneId = asker.zoneId;
        entry.purpose = guid == 2;  // 2 has left its group since the refresh, 3 has joined one since
        roster.Add(entry);
    }
    std::map<uint32_t, bool> const looks{{2, false}, {3, true}};  // 4 is not to be found
    auto const held = [&looks](WhoEntry const& entry)
    {
        auto const look = looks.find(entry.guid);
        return HeldAtOffer(look == looks.end() ? std::nullopt : std::optional<bool>(look->second));
    };
    Request request = MakeRequest({Role::Healer}, 15, 25, Steps({Step::Zone}), now + 600);
    Check(Begin(request, memory, now, tuning) == Start::Ok, "WJ14: a healer request begins");
    Check(Guids(Candidates(request, asker, roster, {}, held, tuning)) == std::set<uint32_t>{2},
          "WJ14: held by the entry and free now is offered; free by the entry and held now, or not found, is not "
          "(mutant: the entry's hold first)");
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

// Planner-7 PX2b: an answer is not a seat. Two takers of one slot are both counted; at the step's end only the nearer
// one holds a slot of the gathering party and is told to join, the other stands in none, so nothing ends what it does
void OneSeat()
{
    Tuning const tuning;
    FailedMemory const memory;
    uint32_t const now = 1000;
    Request request = MakeRequest({Role::Damage}, 10, 30, Steps({Step::Zone}), now + 100);
    Begin(request, memory, now, tuning);
    RecordOffer(request, {20, 0});
    RecordOffer(request, {21, 0});
    OffersMade(request);
    Heard const far = Receive(request, {20, request.serial, true, MAGE, 20, 400.0f, ClassRoles(MAGE)}, now);
    bool const unseated = request.state == State::Assembling && request.slots.front().member == 0;
    Heard const near = Receive(request, {21, request.serial, true, MAGE, 20, 40.0f, ClassRoles(MAGE)}, now);
    Change const change = Advance(request, now, tuning);
    Check(far == Heard::Counted && near == Heard::Counted && unseated, "PX2b: a take alone seats nobody");
    Check(request.state == State::Gathering && change.taken == std::vector<uint32_t>{21} &&
              request.slots.front().member == 21,
          "PX2b: of two takers of one slot the nearer is seated, the other holds nothing");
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

    // Dungeons-4 WJ30: digit 6 goes out and in; a request saved with five steps ends at the city
    Request six = MakeRequest({Role::Healer}, 15, 25, STEP_MASK, 2000);
    Check(FormatNeeds(six) == "123456 h15-25" && ParseNeeds("123456 h15-25", parsed) && parsed.steps == STEP_MASK,
          "the needs text carries the last call's digit");
    Check(ParseNeeds("12345 h15-25", parsed) && NextStep(parsed.steps, Step::City) == Step::None,
          "five saved steps end at the city");

    Request longest = MakeRequest(std::vector<Role>(MAX_SLOTS, Role::Healer), 100, 255, STEP_MASK, 2000);
    for (Slot& slot : longest.slots)
        slot.member = 4000000000u + static_cast<uint32_t>(&slot - longest.slots.data());
    std::string const longText = FormatNeeds(longest);
    Check(longText.size() <= NEEDS_LENGTH && ParseNeeds(longText, parsed) && FormatNeeds(parsed) == longText,
          "the longest request fits " + std::to_string(NEEDS_LENGTH) + " characters (" +
              std::to_string(longText.size()) + ")");

    std::string const bad[] = {"",         "12",     " t1-2",     "7 t1-2",  "21 t1-2",  "11 t1-2",         "1 x1-2",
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
    for (uint8_t step = 1; step <= LAST_STEP; ++step)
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
            if (_rng.Chance(300))
                heldNow.insert(entry.guid);
        auto const held = [&heldNow](WhoEntry const& entry) { return heldNow.count(entry.guid) > 0; };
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

// Groups-2 GR6: the `asked` row's amount carries the open roles above the seconds (mutant: the mask of every slot, the
// filled ones too)
void AskedRows()
{
    std::vector<Slot> slots(4);
    slots[0].role = Role::Tank;
    slots[1].role = Role::Healer;
    slots[2].role = Role::Damage;
    slots[3].role = Role::Damage;
    uint8_t const all = OpenRoleMask(slots);
    int64_t const amount = AskedAmount(60, all);
    Check(all == 14 && AskedRoles(amount) == 14 && AskedSeconds(amount) == 60 && amount == 14 * 65536 + 60,
          "asked row: tank, healer, two damage open: mask 14 and the seconds 60 decode back from one amount");
    slots[1].member = 77;
    uint8_t const without = OpenRoleMask(slots);
    Check(without == 10 && AskedRoles(AskedAmount(30, without)) == 10 && AskedSeconds(AskedAmount(30, without)) == 30,
          "asked row: a filled slot's role is left out of the mask (mutant: every slot's role)");
    std::vector<Slot> any(2);
    Check(OpenRoleMask(any) == RoleBit(Role::Any) && OpenRoleMask(any) == 1 && OpenRoleMask({}) == 0 &&
              AskedAmount(45, 0) == 45 && AskedRoles(45) == 0,
          "asked row: an any slot sets the any bit, no slot gives 0, a mask of 0 leaves the seconds alone");
    Check(AskedSeconds(AskedAmount(70000, 2)) == 65535 && AskedRoles(AskedAmount(70000, 2)) == 2 &&
              AskedSeconds(AskedAmount(-5, 2)) == 0 && AskedRoles(AskedAmount(-5, 2)) == 2,
          "asked row: seconds past 65535 clamp to it, below 0 to 0, and never spill into the mask");
}

// ---- Groups-2 GR19a: a seat offered to a person ----

// The truth of a person's offer, written apart from the rules: only an elite request offers persons; the asker's
// side, not in a group, not held by a purpose (TruthHolds), not offered in this request, not the asker or a member;
// an open slot takes it by its talents' roles (by its class's when it spent none) and level; and the step reaches it
// as it reaches a bot (a whisper to one known at the friend score, a shout, the zone, the city: both; the guild step
// the asker's own guild)
bool TruthPersonOffered(Request const& request, WhoEntry const& asker, WhoEntry const& person, uint32_t score,
                        Tuning const& tuning)
{
    if ((request.kind != Kind::EliteQuest && request.kind != Kind::Dungeon) || request.state != State::Assembling ||
        person.team != asker.team || person.grouped || person.purpose || request.persons.count(person.guid) ||
        person.guid == request.asker || HasMember(request, person.guid))
        return false;
    bool slot = false;
    for (Slot const& open : request.slots)
        if (!open.member && person.level >= open.minLevel && person.level <= open.maxLevel &&
            (person.roles ? SpecFills(open.role, person.roles) : TruthFits(open.role, person.classId)))
            slot = true;
    if (!slot)
        return false;
    float const dx = person.x - asker.x;
    float const dy = person.y - asker.y;
    float const dz = person.z - asker.z;
    bool const shout = person.mapId == asker.mapId && person.instanceId == asker.instanceId &&
                       std::sqrt(dx * dx + dy * dy + dz * dz) <= 300.0f;
    bool const zone = person.zoneId == asker.zoneId;
    switch (request.step)
    {
        case Step::Friends:
            return score >= tuning.friendScore;
        case Step::Guild:
            return asker.guildId && person.guildId == asker.guildId;
        case Step::Earshot:
            return shout;
        case Step::Zone:
            return zone;
        case Step::City:
            return shout || zone;
        case Step::Who:  // dungeons-4 WJ30: never a person
        case Step::None:
            break;
    }
    return false;
}

std::vector<std::pair<uint32_t, uint32_t>> BotOffers(std::vector<Offer> const& offers)
{
    std::vector<std::pair<uint32_t, uint32_t>> bots;
    for (Offer const& offer : offers)
        if (!offer.person)
            bots.push_back({offer.guid, offer.friendship});
    return bots;
}

std::set<uint32_t> PersonGuids(std::vector<Offer> const& offers)
{
    std::set<uint32_t> guids;
    for (Offer const& offer : offers)
        if (offer.person)
            guids.insert(offer.guid);
    return guids;
}

WhoEntry Person(uint32_t guid, uint8_t classId, uint8_t level)
{
    WhoEntry entry = Who(guid, classId, level);
    entry.person = true;
    return entry;
}

void PersonOffers()
{
    Tuning const tuning;
    uint32_t const now = 1000;
    FailedMemory const memory;
    WhoEntry asker = Who(1, WARRIOR, 20);
    asker.zoneId = 12;
    asker.mapId = 0;
    asker.guildId = 7;
    WhoEntry zoneBot = Who(14, MAGE, 20);
    zoneBot.zoneId = 12;
    zoneBot.mapId = 0;
    zoneBot.x = 10.0f;
    WhoSnapshot bots;
    bots.Add(asker);
    bots.Add(zoneBot);

    WhoEntry known = Person(50, PRIEST, 20);  // far away, known at 80
    WhoEntry weak = Person(51, PRIEST, 20);   // known at 40, below the friend score
    WhoEntry guild = Person(52, PRIEST, 20);  // in the asker's guild: offered at the guild step
    guild.guildId = 7;
    WhoEntry otherGuild = Person(61, PRIEST, 20);  // another guild's: the guild step passes it by
    otherGuild.guildId = 8;
    WhoEntry shout = Person(53, MAGE, 20);  // within a shout, in another zone, known at 70
    shout.mapId = 0;
    shout.zoneId = 98;
    shout.x = 250.0f;
    WhoEntry zone = Person(54, MAGE, 20);
    zone.zoneId = 12;
    zone.mapId = 2;
    WhoEntry grouped = zone;
    grouped.guid = 55;
    grouped.grouped = true;
    WhoEntry held = zone;
    held.guid = 56;
    held.purpose = true;
    WhoEntry otherSide = zone;
    otherSide.guid = 57;
    otherSide.team = 1;
    WhoEntry tooHigh = zone;
    tooHigh.guid = 58;
    tooHigh.level = 50;
    WhoEntry healer = Person(59, PALADIN, 20);  // its talents heal; neither open slot heals
    healer.zoneId = 12;
    healer.roles = RoleBit(Role::Healer);
    WhoEntry untalented = Person(60, PALADIN, 20);  // no talents: its class may tank
    untalented.zoneId = 12;
    WhoSnapshot who = bots;
    for (WhoEntry const& entry :
         {known, weak, guild, shout, zone, grouped, held, otherSide, tooHigh, healer, untalented, otherGuild})
        who.Add(entry);
    std::map<uint32_t, uint32_t> const scores = {{50, 80}, {51, 40}, {53, 70}};
    auto const knows = [&scores](uint32_t guid)
    {
        auto const it = scores.find(guid);
        return it == scores.end() ? uint32_t{0} : it->second;
    };
    auto const whoHeld = [](WhoEntry const& entry) { return entry.purpose; };

    Check(who.entries.size() == 2 && who.persons.size() == 12 && !who.Find(54) && who.InZone(12).size() == 2 &&
              who.Find(14),
          "GR19a: a person goes to the persons list, never to entries, Find or InZone (the bots' paths)");
    WhoSnapshot again = who;
    again.Add(zone);
    Check(again.persons.size() == 12, "GR19a: a person listed is not added again");

    Request elite = MakeRequest({Role::Tank, Role::Damage}, 15, 25,
                                Steps({Step::Friends, Step::Guild, Step::Earshot, Step::Zone, Step::City}), now + 600);
    elite.kind = Kind::EliteQuest;
    Check(Begin(elite, memory, now, tuning) == Start::Ok, "GR19a: an elite request begins");
    std::map<Step, std::set<uint32_t>> const expected = {{Step::Friends, {50, 53}},
                                                         {Step::Guild, {52}},
                                                         {Step::Earshot, {53}},
                                                         {Step::Zone, {54, 60}},
                                                         {Step::City, {53, 54, 60}}};
    for (auto const& [step, persons] : expected)
    {
        elite.step = step;
        std::vector<Offer> const offers = Candidates(elite, asker, who, {}, whoHeld, knows, tuning);
        Check(PersonGuids(offers) == persons,
              "GR19a: the " + std::string(StepWord(step)) +
                  " step offers the persons it reaches as it reaches a bot (not grouped, held, the other side, "
                  "beyond the band or of a role no open slot takes)");
        Check(BotOffers(offers) == BotOffers(Candidates(elite, asker, bots, {}, whoHeld, knows, tuning)),
              "GR19a: the " + std::string(StepWord(step)) + " step's bot offers are those without persons");
        bool botsFirst = true;
        for (size_t index = 1; index < offers.size(); ++index)
            botsFirst = botsFirst && (offers[index - 1].person <= offers[index].person);
        Check(botsFirst, "GR19a: the bots' offers come before the persons'");
        for (Offer const& offer : offers)
            if (offer.person)
                Check(offer.friendship == (knows(offer.guid) >= tuning.friendScore ? knows(offer.guid) : 0),
                      "GR19a: a person's friendship is its acquaintance score at the friend score, else 0");
    }
    elite.step = Step::Zone;
    elite.only = {14, 54};
    std::vector<Offer> const listed = Candidates(elite, asker, who, {}, whoHeld, knows, tuning);
    Check(BotOffers(listed) == std::vector<std::pair<uint32_t, uint32_t>>{{14, 0}} &&
              PersonGuids(listed) == std::set<uint32_t>{54},
          "list: bots and persons alike are offered only when listed");
    elite.only.clear();

    elite.step = Step::Friends;
    Check(PersonGuids(Candidates(elite, asker, who, {}, whoHeld, tuning)).empty(),
          "GR19a: without the acquaintance scores the friends step reaches no person");

    for (uint8_t kind = 0; kind < GroupPurposeRules::KIND_WORDS.size(); ++kind)
    {
        Request other = elite;
        other.kind = static_cast<Kind>(kind);
        bool none = true;
        for (auto const& [step, persons] : expected)
        {
            other.step = step;
            none = none && PersonGuids(Candidates(other, asker, who, {}, whoHeld, knows, tuning)).empty();
        }
        bool const offers = other.kind == Kind::EliteQuest || other.kind == Kind::Dungeon;
        Check(none == !offers && OffersPersons(other.kind) == offers,
              "GR19a, GC11: only an elite and a dungeon request offer a person; a meet, questing or company request "
              "none (" +
                  std::string(GroupPurposeRules::KindWord(other.kind)) + ")");
    }

    Request dungeon = MakeRequest({Role::Any, Role::Tank, Role::Healer}, 15, 25, Steps({Step::Zone}), now + 600);
    dungeon.kind = Kind::Dungeon;
    Check(Begin(dungeon, memory, now, tuning) == Start::Ok, "GC11: a dungeon request begins");
    Check(SeatFor(dungeon, RoleBit(Role::Tank), 20) == 1 && SeatFor(dungeon, RoleBit(Role::Healer), 20) == 2 &&
              SeatFor(dungeon, RoleBit(Role::Damage), 20) == 0 &&
              SeatFor(dungeon, RoleBit(Role::Tank), 40) == dungeon.slots.size(),
          "GC11: a person is asked for the seat of its role, else the any seat; out of the band for none");
    dungeon.slots[0].member = 90;
    Check(SeatFor(dungeon, RoleBit(Role::Damage), 20) == dungeon.slots.size() &&
              !PersonGuids(Candidates(dungeon, asker, who, {}, whoHeld, knows, tuning)).count(54),
          "GC11: a person without a free role is never asked (54 is a mage, no open slot takes it)");
    dungeon.slots[0].member = 0;
    Check(PersonGuids(Candidates(dungeon, asker, who, {}, whoHeld, knows, tuning)).count(54) == 1 &&
              RecordOffer(dungeon, {54, 0, true}) &&
              !PersonGuids(Candidates(dungeon, asker, who, {}, whoHeld, knows, tuning)).count(54),
          "GC11: a dungeon request asks a person once");

    // The record: once per request (a new round keeps it), never in offered or asked
    elite.step = Step::Zone;
    uint32_t const ends = elite.stepEnds;
    uint32_t const nextCheck = NextCheck(elite, now);
    Check(RecordOffer(elite, {54, 0, true}) && elite.persons.count(54) && !elite.offered.count(54) &&
              !elite.asked.count(54) && !RecordOffer(elite, {54, 0, true}),
          "GR19a: a person's offer is recorded once, in persons only");
    Check(elite.stepEnds == ends && elite.deadline == now + 600 && NextCheck(elite, now) == nextCheck,
          "GR19a: a person's offer leaves the step's end and the deadline as they were");
    Check(!Guids(Candidates(elite, asker, who, {}, whoHeld, knows, tuning)).count(54),
          "GR19a: a person offered is no candidate again in the request");
    StartRound(elite, now, tuning);
    elite.step = Step::Zone;
    Check(!RecordOffer(elite, {54, 0, true}) && elite.persons.count(54),
          "GR19a: a new round does not offer the person again");
    Check(Receive(elite, {54, elite.serial, true, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now) == Heard::NotOffered,
          "GR19a: no planner answer counts for a person");

    // A step never waits for a person: with only a person offered it is over at once; with a bot, at the bot's answer
    elite.offersMade = false;
    OffersMade(elite);
    Check(StepOver(elite, now), "GR19a: a step whose only offer went to a person does not wait for it");
    Check(RecordOffer(elite, {14, 0}) && !StepOver(elite, now) &&
              Receive(elite, {14, elite.serial, false, MAGE, 20, 1.0f, ClassRoles(MAGE)}, now) == Heard::Counted &&
              StepOver(elite, now),
          "GR19a: the step ends when its bots have answered, the person's offer open");

    // The person's yes: a seat of its role while the request lives, else no_offer, full or over
    Request seats = MakeRequest({Role::Any, Role::Tank}, 15, 25, Steps({Step::Zone}), now + 600);
    seats.kind = Kind::EliteQuest;
    Begin(seats, memory, now, tuning);
    RecordOffer(seats, {60, 0, true});
    RecordOffer(seats, {54, 0, true});
    RecordOffer(seats, {61, 0, true});
    Check(TakeSeat(seats, {99, 0, true, MAGE, 20}, now) == SeatTake::NoOffer,
          "GR19a: a person never offered the request takes no seat (no_offer)");
    Check(TakeSeat(seats, {60, 0, true, WARRIOR, 20, 0.0f, 0}, now) == SeatTake::Seated &&
              seats.slots[1].member == 60 && !seats.slots[0].member && seats.slots[1].memberClass == WARRIOR &&
              seats.slots[1].memberLevel == 20,
          "GR19a: a warrior's yes takes the tank slot before the any slot (by its class's roles, no talents)");
    Check(TakeSeat(seats, {60, 0, true, WARRIOR, 20}, now) == SeatTake::NoOffer && !seats.persons.count(60),
          "GR19a: a seated person's second yes is no_offer");
    Check(TakeSeat(seats, {54, 0, true, MAGE, 30}, now) == SeatTake::Full && !seats.slots[0].member,
          "GR19a: a yes beyond every open slot's band is full");
    Check(TakeSeat(seats, {54, 0, true, MAGE, 20}, now) == SeatTake::Seated && seats.slots[0].member == 54,
          "GR19a: a mage's yes takes the any slot");
    Check(TakeSeat(seats, {61, 0, true, MAGE, 20}, now) == SeatTake::Full, "GR19a: a late yes at a full party is full");
    OffersMade(seats);
    Check(StepOver(seats, now) && Advance(seats, now, tuning).taken.empty() && seats.state == State::Gathering,
          "GR19a: the person's seat filling the last slot ends the step: the party gathers");
    Check(TakeSeat(seats, {61, 0, true, MAGE, 20}, now) == SeatTake::Full, "GR19a: a yes at Gathering is full");
    Request late = MakeRequest({Role::Damage}, 15, 25, Steps({Step::Zone}), now + 600);
    late.kind = Kind::EliteQuest;
    Begin(late, memory, now, tuning);
    RecordOffer(late, {54, 0, true});
    Check(TakeSeat(late, {54, 0, true, MAGE, 20}, now + 600) == SeatTake::Over && !late.slots[0].member,
          "GR19a: a yes at the deadline is over");
    Check(TakeSeat(late, {54, 0, true, PALADIN, 20, 0.0f, RoleBit(Role::Healer)}, now) == SeatTake::Full,
          "GR19a: a yes by talents that fill no open role is full (a healer at a damage slot)");
    End(late, EndReason::Cancelled);
    Check(late.persons.empty() && TakeSeat(late, {54, 0, true, MAGE, 20}, now) == SeatTake::Over,
          "GR19a: an ended request forgets its persons; a yes then is over");

    // GR19b: a last step that is over while a person's offer is open waits for that yes until personSeconds after the
    // latest person offer (never past the deadline), then fails; without a person's offer it fails at once
    Request wait = MakeRequest({Role::Any}, 15, 25, Steps({Step::Earshot}), now + 600);
    wait.kind = Kind::EliteQuest;
    Begin(wait, memory, now, tuning);
    RecordOffer(wait, {54, 0, true});
    PersonsAsked(wait, now, tuning);
    OffersMade(wait);
    Request alone = wait;
    alone.persons.clear();
    alone.personUntil = 0;
    Advance(alone, now, tuning);
    Check(alone.state == State::Ended && alone.reason == EndReason::Failed,
          "GR19b: a last step without a person's offer fails at its end");
    Advance(wait, now, tuning);
    Check(wait.state == State::Assembling && wait.personUntil == now + tuning.personSeconds &&
              NextCheck(wait, now) == wait.personUntil,
          "GR19b: a last step with a person's offer open waits for the yes until personSeconds");
    Advance(wait, now + 1, tuning);
    Check(wait.state == State::Assembling && TakeSeat(wait, {54, 0, true, MAGE, 20}, now + 1) == SeatTake::Seated,
          "GR19b: the person's yes while the request waits takes the seat");
    Check(Advance(wait, now + 1, tuning).taken.empty() && wait.state == State::Gathering,
          "GR19b: the person's seat filling the last slot gathers the party");
    Request lapse = MakeRequest({Role::Any}, 15, 25, Steps({Step::Earshot}), now + 30);
    lapse.kind = Kind::EliteQuest;
    Begin(lapse, memory, now, tuning);
    RecordOffer(lapse, {54, 0, true});
    PersonsAsked(lapse, now, tuning);
    OffersMade(lapse);
    Advance(lapse, now, tuning);
    Check(lapse.state == State::Assembling && lapse.personUntil == std::min(now + tuning.personSeconds, now + 30),
          "GR19b: the wait for a person ends at the deadline at the latest");
    Advance(lapse, lapse.personUntil, tuning);
    Check(!Live(lapse) && lapse.persons.empty(),
          "GR19b: no yes by the wait's end: the request ends, its persons forgotten");
    Check(SeatWord(SeatTake::Seated) == "seated" && SeatWord(SeatTake::Full) == "full" &&
              SeatWord(SeatTake::Over) == "over" && SeatWord(SeatTake::NoOffer) == "no_offer",
          "GR19a: the seat words");
}

// GR19a's search: each generated request runs twice, over the who data with persons and over the same bots without
// them, every bot answering both alike and no person answering. The two must decide alike at every look (requests
// without a person in reach decide exactly as before: the persons change no bot's offer, no step's end, no seat); the
// persons offered must be exactly the truth's; no person is offered twice in a request, sits in offered, or outlives
// its request's end; and no person reaches the bots' index
void PersonSearch()
{
    int compared = 0;
    int personOffers = 0;
    int lastCallOffers = 0;
    int diverged = 0;
    int wrongSet = 0;
    int twice = 0;
    int waited = 0;
    int indexed = 0;
    int kept = 0;
    int holds = 0;
    int unheld = 0;
    std::string first;
    for (int index = 0; index < CASES; ++index)
    {
        uint64_t const seed = SEED ^ (static_cast<uint64_t>(index + 1) * 0x2545F4914F6CDD1Dull);
        Rng rng{seed ? seed : 1};
        World world = MakeWorld(rng);
        WhoSnapshot withPersons = world.who;
        std::map<uint32_t, uint32_t> scores;
        uint32_t const count = rng.Range(0, 6);
        for (uint32_t i = 0; i < count; ++i)
        {
            WhoEntry person;
            person.guid = 5000 + i;
            person.person = true;
            person.zoneId = rng.Range(12, 14);
            person.mapId = rng.Chance(800) ? 0 : 1;
            person.instanceId = rng.Chance(850) ? 0 : 3;
            person.x = static_cast<float>(rng.Range(0, 1200)) - 600.0f;
            person.y = static_cast<float>(rng.Range(0, 1200)) - 600.0f;
            person.guildId = std::array<uint32_t, 3>{0, 7, 8}[rng.Below(3)];
            person.level = static_cast<uint8_t>(rng.Range(10, 30));
            person.classId = CLASSES[rng.Below(CLASSES.size())];
            person.team = rng.Chance(750) ? 0 : 1;
            person.purpose = rng.Chance(200);
            person.grouped = rng.Chance(200);
            person.roles = std::array<uint8_t, 4>{0, RoleBit(Role::Tank), RoleBit(Role::Healer),
                                                  RoleBit(Role::Damage)}[rng.Below(4)];
            withPersons.Add(person);
            scores[person.guid] = rng.Chance(500) ? rng.Range(0, 150) : 0;
        }
        for (WhoEntry const& person : withPersons.persons)
        {
            bool inZone = false;
            for (uint32_t const at : withPersons.InZone(person.zoneId))
                inZone = inZone || withPersons.entries[at].guid == person.guid;
            if (withPersons.Find(person.guid) || inZone || withPersons.entries.size() != world.who.entries.size())
                ++indexed;
        }
        auto const knows = [&scores](uint32_t guid)
        {
            auto const it = scores.find(guid);
            return it == scores.end() ? uint32_t{0} : it->second;
        };
        auto const held = [](WhoEntry const& entry) { return entry.purpose; };
        Tuning const tuning = MakeTuning(rng);
        uint32_t now = 1000;
        Request a = GenerateRequest(rng, now);
        a.kind =
            rng.Chance(600) ? Kind::EliteQuest : static_cast<Kind>(rng.Below(GroupPurposeRules::KIND_WORDS.size()));
        FailedMemory const memory;
        if (Begin(a, memory, now, tuning) != Start::Ok)
            continue;
        Request b = a;
        std::map<uint32_t, int> offeredPersons;
        auto const fault = [&](int& counter, std::string const& what)
        {
            ++counter;
            if (first.empty())
                first = "case " + std::to_string(index) + ": " + what;
        };
        for (int turn = 0; turn < 16 && Live(a); ++turn)
        {
            if (a.state == State::Assembling && !a.offersMade)
            {
                std::vector<Offer> const offersA =
                    Candidates(a, world.asker, withPersons, world.friends, held, knows, tuning);
                std::vector<Offer> const offersB =
                    Candidates(b, world.asker, world.who, world.friends, held, knows, tuning);
                if (BotOffers(offersA) != BotOffers(offersB) || PersonGuids(offersB).size())
                    fault(diverged, "the bots' offers differ with persons");
                std::set<uint32_t> want;
                for (WhoEntry const& person : withPersons.persons)
                    if (TruthPersonOffered(a, world.asker, person, knows(person.guid), tuning))
                        want.insert(person.guid);
                if (PersonGuids(offersA) != want)
                    fault(wrongSet, "the persons offered at " + std::string(StepWord(a.step)) + " are not the truth's");
                for (Offer const& offer : offersA)
                {
                    // Dungeons-4 WJ30: the last call asks no person and nobody an earlier step asked this round
                    if (a.step == Step::Who)
                    {
                        ++lastCallOffers;
                        if (offer.person || a.asked.count(offer.guid) || a.persons.count(offer.guid))
                            fault(wrongSet, "the last call offers a person or a bot asked before");
                    }
                    if (offer.person &&
                        offer.friendship != (knows(offer.guid) >= tuning.friendScore ? knows(offer.guid) : 0))
                        fault(wrongSet, "a person's friendship is not its acquaintance score");
                    if (RecordOffer(a, offer) && offer.person)
                    {
                        ++personOffers;
                        PersonsAsked(a, now, tuning);
                        if (++offeredPersons[offer.guid] > 1)
                            fault(twice, "a person offered twice in a request");
                    }
                }
                for (Offer const& offer : offersB)
                    RecordOffer(b, offer);
                OffersMade(a);
                OffersMade(b);
                std::vector<uint32_t> guids;
                for (auto const& [guid, offered] : a.offered)
                {
                    guids.push_back(guid);
                    if (a.persons.count(guid))
                        fault(waited, "a person in offered");
                }
                std::sort(guids.begin(), guids.end());
                for (uint32_t const guid : guids)
                {
                    WhoEntry const* entry = world.who.Find(guid);
                    if (!entry || !rng.Chance(700))
                        continue;
                    Answer const answer{guid,
                                        a.serial,
                                        rng.Chance(500),
                                        entry->classId,
                                        entry->level,
                                        static_cast<float>(rng.Below(500)),
                                        ClassRoles(entry->classId)};
                    uint32_t const at = now + rng.Below(4);
                    if (Receive(a, answer, at) != Receive(b, answer, at))
                        fault(diverged, "an answer heard differently");
                }
            }
            if (StepOver(a, now) != StepOver(b, now))
                fault(diverged, "the step's end differs");
            if (!StepOver(a, now))
                now = std::min(a.stepEnds, a.deadline);
            bool const personOpen = !a.persons.empty() && now < std::min(a.personUntil, a.deadline);
            Advance(a, now, tuning);
            Change const change = Advance(b, now, tuning);
            // GR19b: where the request without persons fails at its last step, the one with a person's offer open
            // waits for the yes until personSeconds after that offer, then fails without one; else they stay alike
            if (b.state == State::Ended && b.reason == EndReason::Failed)
            {
                if (personOpen != (Live(a) && a.state == State::Assembling))
                    fault(unheld, personOpen ? "a person's open offer did not hold the request"
                                             : "a request waited without a person's open offer");
                if (personOpen)
                {
                    if (NextCheck(a, now) != std::min(a.personUntil, a.deadline))
                        fault(unheld, "the wait for a person is not looked at its end");
                    Advance(a, std::min(a.personUntil, a.deadline), tuning);
                    if (Live(a))
                        fault(unheld, "the wait for a person does not end");
                    ++holds;
                    break;
                }
            }
            if (a.state == State::Gathering && rng.Chance(400) && !change.taken.empty())
            {
                Lose(a, change.taken.front(), now, tuning);
                Lose(b, change.taken.front(), now, tuning);
            }
            ++compared;
            std::vector<uint32_t> membersA;
            std::vector<uint32_t> membersB;
            for (Slot const& slot : a.slots)
                membersA.push_back(slot.member);
            for (Slot const& slot : b.slots)
                membersB.push_back(slot.member);
            if (a.state != b.state || a.reason != b.reason || a.step != b.step || a.serial != b.serial ||
                a.stepEnds != b.stepEnds || a.deadline != b.deadline || membersA != membersB || a.asked != b.asked ||
                NextCheck(a, now) != NextCheck(b, now))
                fault(diverged, "the requests decided differently at " + std::to_string(now));
            if (a.state == State::Gathering)
                break;
        }
        if (!Live(a) && !a.persons.empty())
            fault(kept, "an ended request kept its persons");
    }
    std::cout << "GR19a search: " << compared << " looks compared, " << personOffers << " person offers; diverged "
              << diverged << ", wrong sets " << wrongSet << ", twice " << twice << ", waited " << waited << ", indexed "
              << indexed << ", kept " << kept << ", held " << holds << ", unheld " << unheld
              << (first.empty() ? "" : "; first: " + first) << "\n";
    Check(diverged == 0, "GR19a: requests decide alike with and without persons in reach");
    Check(wrongSet == 0, "GR19a: the persons offered are exactly the truth's, with their acquaintance scores");
    Check(twice == 0 && waited == 0 && kept == 0,
          "GR19a: a person is offered once per request, never waited for, forgotten at the end");
    Check(indexed == 0, "GR19a: no person reaches the bots' index (entries, Find, InZone)");
    Check(unheld == 0 && holds > 0, "GR19b: a person's open offer holds a failing request until personSeconds");
    Check(compared > 1000 && personOffers > 100, "GR19a: the search compares looks and offers persons");
    Check(lastCallOffers > 0, "who: the search opens the last call");
}

void Search()
{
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
}
}  // namespace

// Dungeons-4 WJ3: every combination of what a join can find. Only between two maps and in the air pass by themselves;
// a wait starts with the first passing hindrance, is not renewed by a second, and ends at its bound
void JoinLooks()
{
    bool only = true;
    bool clean = true;
    bool person = true;
    for (uint32_t bits = 0; bits < (1u << 13); ++bits)
    {
        auto const bit = [bits](uint32_t at) { return (bits >> at & 1) != 0; };
        LeadFacts const lead{bit(0), bit(1), bit(2), bit(3), bit(4)};
        TakerFacts taker{false, bit(5), bit(6), bit(7), bit(8), bit(9), bit(10), bit(11), bit(12)};
        bool const leadLasting = !lead.known || (lead.inWorld && (!lead.ownGroup || lead.instanced));
        bool const leadPassing = !leadLasting && (!lead.inWorld || lead.inTheAir);
        bool const takerLasting =
            !taker.known ||
            (taker.inWorld && (!taker.alive || taker.grouped || taker.held || taker.instanced || taker.otherSide));
        bool const takerPassing = !takerLasting && (!taker.inWorld || taker.inTheAir);
        bool const lasting = leadLasting || (!leadPassing && takerLasting);
        bool const passing = !lasting && (leadPassing || takerPassing);
        JoinStep const want = lasting ? JoinStep::Lose : passing ? JoinStep::Wait : JoinStep::Join;
        Slot slot;
        slot.member = 5;
        JoinLook const look = LookAtJoin(slot, lead, taker, 100);
        only = only && look.step == want && look.why.empty() == (want == JoinStep::Join);
        clean = clean && slot.joinUntil == (want == JoinStep::Wait ? 100 + JOIN_WAIT_SECONDS : 0);

        // A person's seat never waits, and its flight or its asker's is no refusal
        taker.person = true;
        Slot seat;
        seat.member = 5;
        bool const refused = leadLasting || takerLasting || !lead.inWorld || !taker.inWorld;
        person = person && !Joining(seat) &&
                 LookAtJoin(seat, lead, taker, 100).step == (refused ? JoinStep::Lose : JoinStep::Join) &&
                 !seat.joinUntil;
    }
    Check(only, "a join waits for a passing hindrance only, a lasting one loses the taker");
    Check(clean, "only a waiting join has an end of its wait");
    Check(person, "a person sits down at once or not at all");

    LeadFacts const lead{true, true, true, false, false};
    TakerFacts away{false, true, false, true, false, false, false, false, false};
    TakerFacts air = away;
    air.inWorld = true;
    air.inTheAir = true;
    Slot slot;
    slot.member = 5;
    Check(LookAtJoin(slot, lead, away, 100).step == JoinStep::Wait &&
              LookAtJoin(slot, lead, air, 129).step == JoinStep::Wait && slot.joinUntil == 130,
          "a second hindrance does not renew the wait");
    Slot flying = slot;
    Check(LookAtJoin(slot, lead, away, 130).step == JoinStep::Lose, "the wait ends at its bound");
    Check(LookAtJoin(flying, lead, air, 130).step == JoinStep::Join && !flying.joinUntil,
          "a flight holds a join up for the wait at most");
}

int main()
{
    PurposeMoves();
    RolesOfClasses();
    AskDetails();
    Cities();
    WorthCities();
    StepOrder();
    CandidatesTable();
    FreshLook();
    LastCall();
    SpecOffers();
    Answers();
    OneSeat();
    BestFits();
    SpecTakes();
    FitPicks();
    FitSearch();
    RequestMoves();
    Memory();
    Needs();
    AskedRows();
    JoinLooks();
    PersonOffers();
    Search();
    PersonSearch();

    std::cout << "assembly-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
