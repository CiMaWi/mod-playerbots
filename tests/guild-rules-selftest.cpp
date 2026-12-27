/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the bots' guilds (src/Bot/GuildRules.h, guilds WGU1a): each rule's cases, the invariants over
// random populations, a control per rule (a broken rule must trip a case or an invariant), and the population of 2000
// and 6000 bots over 60 days of running time whose print the first values are judged by.
//
// The invariants, checked in the simulated world against its own facts and never against the rules under test:
// - a charter or guild is only started while the faction has a place for it, by an open guildless bot with two open
//   guildless friends and the money, and no stronger wish that could have asked is left waiting;
// - every charter ends within its life; a guild only ends with at most one member left;
// - a bot is in one guild at most, its guild is of its faction, and no reserved bot is in one or signs for one;
// - a guild has one leader, a member of it, and none stays away for long while another member is active; at most one
//   member in eight is an officer;
// - a bot asked by a guild that said no is not asked again within the week;
// - a change is a move from one guild into another in one step, ten played hours or more after the last;
// - a guild takes nobody far above its target;
// - a guild with enough active members of one level band has a meeting before it, one with too few plans none; every
//   meeting has its end within the longest gap, and none starts before the last one ended;
// - no leader and no member of a raiding guild is replaced at the cap.
// The split of a meeting's attendees into dungeon parties is searched with random attendees and dungeons: nobody is
// in two parties, each party is one tank, one healer and three damage dealers all in its dungeon's band with an asker
// among them, no dungeon's band still holds a party among the leftovers, a split without a party names why, and the
// order of the input changes nothing.
// The raid of a raiding guild's meeting (PvE development WPE32) is searched with random members, raids and saves: the
// guild has a half of the raid's size free for it, nobody counts who is saved elsewhere, a copy it goes on with is held
// by a quarter of the size and has something left, a begun raid goes before a new one, and no pick means none fits.
// Apart from that world, random runs, stops and crashes of a server prove the spans of running time against the time it
// truly ran. Orders get their "every one ends" with the step that adds them.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "GuildRules.h"

namespace
{
using namespace GuildRules;
using TraitRules::BotTraits;
using TraitRules::Interest;
using TraitRules::Trait;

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

// The rules a simulation or the cases run with; a control replaces one
struct Rules
{
    bool (*isReserved)(uint32_t, uint32_t) = IsReserved;
    uint32_t (*places)(uint32_t, uint32_t) = Places;
    uint32_t (*freePlaces)(uint32_t, uint32_t, uint32_t) = FreePlaces;
    float (*wish)(BotTraits const&) = Wish;
    bool (*mayFound)(FounderFacts const&, uint32_t) = MayFound;
    bool (*asksSooner)(FounderFacts const&, FounderFacts const&) = AsksSooner;
    CharterState (*judgeCharter)(uint32_t, uint32_t, uint32_t, uint32_t) = JudgeCharter;
    bool (*signs)(bool, bool, bool, bool, float) = Signs;
    Aim (*aimOf)(BotTraits const&) = AimOf;
    uint32_t (*target)(Aim, uint32_t, uint32_t, uint32_t, uint32_t) = Target;
    float (*worthToGuild)(GuildFacts const&, CandidateFacts const&) = WorthToGuild;
    float (*worthToBot)(GuildFacts const&, CandidateFacts const&) = WorthToBot;
    bool (*mayInvite)(Rank) = MayInvite;
    AskVerdict (*mayAsk)(AskFacts const&) = MayAsk;
    std::optional<std::size_t> (*pickInvite)(std::vector<InviteCandidate> const&) = PickInvite;
    Change (*judgeChange)(ChangeFacts const&) = JudgeChange;
    bool (*mustHandOver)(Rank, uint32_t) = MustHandOver;
    std::vector<Rank> (*assignRanks)(std::vector<MemberFacts> const&, uint32_t) = AssignRanks;
    std::optional<uint32_t> (*pickSuccessor)(std::vector<MemberFacts> const&, uint32_t) = PickSuccessor;
    bool (*leaderGone)(uint32_t) = LeaderGone;
    bool (*guildEnds)(uint32_t, uint32_t) = GuildEnds;
    bool (*kept)(Aim, Rank) = KeptFromReplacement;
    uint32_t (*sinceLook)(uint32_t, uint32_t) = SinceLook;
    RunningSpan (*countSpan)(RunningSpan, uint32_t, bool) = CountSpan;
    bool (*isStoreDue)(RunningSpan const&) = IsStoreDue;
    LevelBand (*fullestBand)(std::vector<uint32_t>) = FullestBand;
    std::optional<Meeting> (*planMeeting)(MeetingFacts const&) = PlanMeeting;
    std::optional<std::size_t> (*pickMeetingPlace)(uint32_t, std::vector<MeetingSpot> const&,
                                                   std::vector<MeetingPlace> const&) = PickMeetingPlace;
    NoticeStep (*judgeNotice)(Meeting const&, uint32_t, bool) = JudgeNotice;
    Attendance (*judgeAttendance)(AttendFacts const&) = JudgeAttendance;
    MeetingSplit (*splitMeeting)(std::vector<Attendee>, std::vector<MeetingDungeon>, uint32_t, uint32_t) = SplitMeeting;
    std::optional<RaidChoice> (*pickRaid)(Aim, std::vector<Raider> const&, std::vector<MeetingRaid> const&) = PickRaid;
};

// ---- The invariants of a meeting's split, written apart from the rule

// Whether the free attendees hold a party for the dungeon
bool HoldsParty(std::vector<Attendee> const& free, MeetingDungeon const& dungeon)
{
    std::array<uint32_t, 3> roles = {};
    for (Attendee const& attendee : free)
        if (attendee.level >= dungeon.askFrom && attendee.level <= dungeon.maxLevel)
            ++roles[static_cast<std::size_t>(attendee.role)];
    return roles[0] >= 1 && roles[1] >= 1 && roles[2] >= 3;
}

// Empty when the split keeps every invariant
std::string SplitViolation(MeetingSplit const& split, std::vector<Attendee> const& attendees,
                           std::vector<MeetingDungeon> const& dungeons)
{
    std::vector<Attendee> free = attendees;
    for (MeetingParty const& party : split.parties)
    {
        auto const dungeon = std::find_if(dungeons.begin(), dungeons.end(),
                                          [&](MeetingDungeon const& d) { return d.id == party.dungeon; });
        if (dungeon == dungeons.end())
            return "a party without a dungeon of the list";
        if (std::find(party.members.begin(), party.members.end(), party.asker) == party.members.end())
            return "the asker is no member";
        std::array<uint32_t, 3> roles = {};
        for (uint32_t const guid : party.members)
        {
            auto const member =
                std::find_if(free.begin(), free.end(), [guid](Attendee const& a) { return a.guid == guid; });
            if (member == free.end())
                return "a member twice, or nobody who attends";
            if (member->level < dungeon->askFrom || member->level > dungeon->maxLevel)
                return "a member outside the band";
            ++roles[static_cast<std::size_t>(member->role)];
            free.erase(member);
        }
        if (roles != std::array<uint32_t, 3>{1, 1, 3})
            return "a party that is not one tank, one healer and three damage dealers";
    }
    for (MeetingDungeon const& dungeon : dungeons)
        if (HoldsParty(free, dungeon))
            return "the leftovers still hold a party";

    if (split.parties.empty() == (split.end == SplitEnd::Formed))
        return "the end does not say whether a party formed";
    if (!split.parties.empty())
        return "";

    std::array<uint32_t, 3> roles = {};
    for (Attendee const& attendee : attendees)
        ++roles[static_cast<std::size_t>(attendee.role)];
    SplitEnd const expected = attendees.size() < 5 ? SplitEnd::TooFew
                              : !roles[0]          ? SplitEnd::NoTank
                              : !roles[1]          ? SplitEnd::NoHealer
                              : roles[2] < 3       ? SplitEnd::NoDamage
                                                   : SplitEnd::NoDungeon;
    return split.end == expected ? "" : "the wrong reason";
}

bool SameSplit(MeetingSplit const& a, MeetingSplit const& b)
{
    return a.end == b.end && a.parties.size() == b.parties.size() &&
           std::equal(a.parties.begin(), a.parties.end(), b.parties.begin(),
                      [](MeetingParty const& x, MeetingParty const& y)
                      { return x.dungeon == y.dungeon && x.members == y.members && x.asker == y.asker; });
}

// Random attendees and dungeons; the first invariant a split breaks
std::string SplitSearch(Rules const& rules)
{
    uint64_t state = 0x5717;
    auto const draw = [&state](uint32_t below) { return static_cast<uint32_t>(TraitRules::NextRandom(state) % below); };
    for (uint32_t run = 0; run < 3000; ++run)
    {
        std::vector<Attendee> attendees;
        uint32_t const count = draw(run % 5 ? 30 : 61);
        uint32_t const spread = 1 + draw(16);
        uint32_t const tanks = draw(30);  // percent, so that some runs have none
        uint32_t const healers = draw(30);
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t const role = draw(100);
            PartyRole const own = role < tanks             ? PartyRole::Tank
                                  : role < tanks + healers ? PartyRole::Healer
                                                           : PartyRole::Damage;
            attendees.push_back({100 + i, own, 15 + draw(spread)});
        }
        std::vector<MeetingDungeon> dungeons;
        for (uint32_t i = 0, total = draw(6); i < total; ++i)
        {
            uint32_t const from = 10 + draw(18);
            dungeons.push_back({1 + i, from, from + draw(12)});
        }

        MeetingSplit const split = rules.splitMeeting(attendees, dungeons, run, 1790000000);
        std::string const wrong = SplitViolation(split, attendees, dungeons);
        if (!wrong.empty())
            return "run " + std::to_string(run) + ": " + wrong;

        std::reverse(attendees.begin(), attendees.end());
        std::reverse(dungeons.begin(), dungeons.end());
        if (!SameSplit(split, rules.splitMeeting(attendees, dungeons, run, 1790000000)))
            return "run " + std::to_string(run) + ": the order of the input changes the split";
    }
    return "";
}

// ---- The cases of each rule

void Set(BotTraits& traits, Trait trait, int value)
{
    traits.Values[static_cast<std::size_t>(trait)] = static_cast<int8_t>(value);
}

BotTraits With(std::vector<std::pair<Trait, int>> const& values, std::vector<Interest> const& interests = {})
{
    BotTraits traits;
    for (auto const& [trait, value] : values)
        Set(traits, trait, value);
    for (std::size_t i = 0; i < interests.size(); ++i)
        traits.Interests[i] = static_cast<uint8_t>(static_cast<uint8_t>(interests[i]) + 1);
    return traits;
}

FounderFacts Founder()
{
    FounderFacts facts;
    facts.guid = 7;
    facts.wish = 0.5f;
    facts.openGuildlessFriends = 2;
    facts.copper = 6000;
    facts.reserveCopper = 5000;
    facts.open = true;
    return facts;
}

AskFacts Ask()
{
    AskFacts facts;
    facts.inviter = Rank::Veteran;
    facts.sameFaction = true;
    facts.open = true;
    return facts;
}

ChangeFacts Mover()
{
    ChangeFacts facts;
    facts.sinceJudged = 10 * HOUR;
    facts.sinceJoined = 10 * HOUR;
    facts.friendsHere = 0;
    facts.friendsThere = 2;
    facts.worthThereToGuild = 1.0f;
    facts.worthThereToBot = 1.0f;
    return facts;
}

// A guild book's spans over a server's runs and stops: one member's absence, or a guild's time with one member
class SpanBook
{
public:
    explicit SpanBook(Rules const& rules) : _rules(rules) {}

    // A look every ten minutes, each writing the row when that is due
    void Run(uint32_t seconds, bool holds)
    {
        for (uint32_t ran = 0; ran < seconds; ran += LOOK)
        {
            _now += LOOK;
            _span = _rules.countSpan(_span, _rules.sinceLook(_lastLook, _now), holds);
            _lastLook = _now;
            if (_rules.isStoreDue(_span))
                _span.stored = _span.seconds;
        }
    }

    // The date goes on; only the row is left. A crash loses what was not written
    void Stop(uint32_t downFor, bool crash)
    {
        if (!crash)
            _span.stored = _span.seconds;
        _span.seconds = _span.stored;
        _lastLook = 0;
        _now += downFor;
    }

    uint32_t Seconds() const { return _span.seconds; }

    static constexpr uint32_t LOOK = HOUR / 6;

private:
    Rules const& _rules;
    RunningSpan _span;
    uint32_t _lastLook = 0;
    uint32_t _now = 1790000000;
};

// ---- The invariants of a meeting's raid, written apart from the rule

// The members in the raid's levels that are saved to `copy`, 0 = to none
uint32_t HeldBy(MeetingRaid const& raid, std::vector<Raider> const& members, uint32_t copy)
{
    uint32_t held = 0;
    for (Raider const& member : members)
    {
        uint32_t own = 0;
        for (RaidSave const& save : raid.saves)
            if (save.guid == member.guid)
                own = save.copy;
        held += member.level >= raid.askFrom && member.level <= raid.maxLevel && own == copy;
    }
    return held;
}

bool IsClearedCopy(MeetingRaid const& raid, uint32_t copy)
{
    return std::any_of(raid.saves.begin(), raid.saves.end(),
                       [copy](RaidSave const& save) { return save.copy == copy && save.cleared; });
}

// The guild may go to the raid in this copy (0: a new one)
bool MayRaid(MeetingRaid const& raid, std::vector<Raider> const& members, uint32_t copy)
{
    uint32_t const unsaved = HeldBy(raid, members, 0);
    if (!copy)
        return unsaved * 2 >= raid.size;
    uint32_t const held = HeldBy(raid, members, copy);
    return !IsClearedCopy(raid, copy) && held * 4 >= raid.size && (unsaved + held) * 2 >= raid.size;
}

std::string RaidSearch(Rules const& rules)
{
    uint64_t state = 32;
    auto const random = [&state](uint32_t below)
    { return static_cast<uint32_t>(TraitRules::NextRandom(state) % below); };
    std::array<uint32_t, 3> seen = {};  // none, a new copy, a begun one
    for (uint32_t run = 0; run < 3000; ++run)
    {
        std::vector<Raider> members;
        for (uint32_t i = 0, count = 5 + random(55); i < count; ++i)
            members.push_back({i + 1, random(4) ? 60 : 50 + random(10)});
        std::vector<MeetingRaid> raids;
        for (uint32_t i = 0, count = random(4); i < count; ++i)
        {
            MeetingRaid raid{100 + i, 1 + random(3), random(2) ? 40u : 20u, 55 + random(6), 60, {}};
            std::array<bool, 3> const cleared = {random(2) == 0, random(2) == 0, random(2) == 0};
            uint32_t const savedOfTen = random(11);
            uint32_t const copies = 1 + random(3);
            for (Raider const& member : members)
                if (random(10) < savedOfTen)
                {
                    uint32_t const copy = random(copies);
                    raid.saves.push_back({member.guid, 10 * (i + 1) + copy, cleared[copy]});
                }
            raids.push_back(raid);
        }

        std::optional<RaidChoice> const choice = rules.pickRaid(Aim::Raiding, members, raids);
        std::string const at = "run " + std::to_string(run) + ": ";
        bool anyNew = false;
        bool anyBegun = false;
        for (std::size_t i = 0; i < raids.size(); ++i)
        {
            anyNew = anyNew || MayRaid(raids[i], members, 0);
            for (uint32_t copy = 0; copy < 3; ++copy)
                anyBegun = anyBegun || MayRaid(raids[i], members, 10 * (static_cast<uint32_t>(i) + 1) + copy);
        }
        ++seen[!choice ? 0 : choice->copy ? 2 : 1];
        if (!choice)
        {
            if (anyNew || anyBegun)
                return at + "a raid the guild may go to is not picked";
            continue;
        }
        if (choice->at >= raids.size() || !MayRaid(raids[choice->at], members, choice->copy))
            return at + "the guild may not go to the picked raid";
        if (anyBegun && !choice->copy)
            return at + "a new raid before the begun one";
        for (MeetingRaid const& raid : raids)
            if (!choice->copy && raid.tier < raids[choice->at].tier && MayRaid(raid, members, 0))
                return at + "a lower tier is left out";
    }
    return *std::min_element(seen.begin(), seen.end()) < 100 ? "the search hardly sees one of the answers" : "";
}

MeetingFacts Meets(Aim aim, uint32_t members, Meeting last, uint32_t now)
{
    MeetingFacts facts;
    facts.guild = 12;
    facts.aim = aim;
    facts.bandMembers = members;
    facts.last = last;
    facts.now = now;
    return facts;
}

// The cases `rules` gets wrong
std::vector<std::string> CaseFails(Rules const& rules, int& cases)
{
    std::vector<std::string> fails;
    auto const expect = [&](bool ok, char const* what)
    {
        ++cases;
        if (!ok)
            fails.push_back(what);
    };

    // Open or reserved
    uint32_t reserved = 0;
    bool grows = true;
    for (uint32_t guid = 1; guid <= 20000; ++guid)
    {
        bool const at30 = rules.isReserved(guid, 30);
        reserved += at30 ? 1 : 0;
        grows = grows && (!at30 || rules.isReserved(guid, 45));
    }
    expect(reserved > 5700 && reserved < 6300, "reserved: about 30 % of the guids");
    expect(grows, "reserved: a higher percentage keeps the reserved");
    expect(!rules.isReserved(1, 0) && rules.isReserved(1, 100), "reserved: none at 0 %, all at 100 %");

    // Places
    expect(rules.places(999, 50) == 19, "places: rounded down");
    expect(rules.places(49, 50) == 0 && rules.places(1000, 0) == 0, "places: none for few bots or no ratio");
    expect(rules.freePlaces(20, 12, 5) == 3, "places: guilds and charters both hold one");
    expect(rules.freePlaces(10, 12, 5) == 0, "places: fewer places than guilds free none");

    // The founder
    expect(rules.wish(With({{Trait::Drive, 100}})) > 0.0f && rules.wish(With({{Trait::Confidence, 100}})) > 0.0f &&
               rules.wish(With({{Trait::Sociability, 100}})) > 0.0f && rules.wish(With({{Trait::Drive, -100}})) < 0.0f,
           "wish: from drive, confidence and sociability");
    expect(std::fabs(rules.wish(With({{Trait::Drive, 100}, {Trait::Confidence, 100}, {Trait::Sociability, 100}})) -
                     1.0f) < 0.001f,
           "wish: at most 1");
    expect(rules.mayFound(Founder(), CHARTER_LIFE),
           "founder: open, guildless, two friends, 10 silver over its reserve");
    FounderFacts founder = Founder();
    founder.open = false;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not a reserved bot");
    founder = Founder();
    founder.inGuild = true;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not a guild's member");
    founder = Founder();
    founder.promised = true;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not one with a charter");
    founder = Founder();
    founder.openGuildlessFriends = 1;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not with one friend");
    founder = Founder();
    founder.copper = 5999;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not under its reserve");
    founder = Founder();
    founder.wish = 0.1f;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not without the wish");
    founder = Founder();
    founder.sinceLapsedCharter = 6 * DAY;
    expect(!rules.mayFound(founder, CHARTER_LIFE), "founder: not in the week after its lapsed charter");
    expect(rules.mayFound(founder, 6 * DAY) && !rules.mayFound(founder, 6 * DAY + 1),
           "founder: the wait is as long as a charter's life");
    FounderFacts stronger = Founder();
    stronger.guid = 9;
    stronger.wish = 0.6f;
    FounderFacts twin = Founder();
    twin.guid = 8;
    expect(rules.asksSooner(stronger, Founder()) && !rules.asksSooner(Founder(), stronger),
           "founder: the strongest wish first");
    expect(rules.asksSooner(Founder(), twin) && !rules.asksSooner(twin, Founder()), "founder: one order for a tie");

    // The charter
    expect(rules.judgeCharter(8, 9, 7 * DAY - 1, CHARTER_LIFE) == CharterState::Running, "charter: runs for its life");
    expect(rules.judgeCharter(8, 9, 7 * DAY, CHARTER_LIFE) == CharterState::Lapsed, "charter: lapses after seven days");
    expect(rules.judgeCharter(9, 9, DAY, CHARTER_LIFE) == CharterState::Full, "charter: full with nine");
    expect(rules.judgeCharter(9, 9, 14 * DAY - 1, CHARTER_LIFE) == CharterState::Full &&
               rules.judgeCharter(9, 9, 14 * DAY, CHARTER_LIFE) == CharterState::Lapsed,
           "charter: a full one has a second life to be turned in");
    expect(rules.judgeCharter(0, 9, 59, 60) == CharterState::Running &&
               rules.judgeCharter(0, 9, 60, 60) == CharterState::Lapsed,
           "charter: its life is the caller's");
    expect(!GrantLapsed(DAY - 1, CHARTER_LIFE) && GrantLapsed(DAY, CHARTER_LIFE) && !GrantLapsed(59, 60) &&
               GrantLapsed(60, 60),
           "grant: unused for a day, or for a shorter charter's life");
    expect(TakesPlace(CharterStage::Granted) && TakesPlace(CharterStage::Bought) && !TakesPlace(CharterStage::Lapsed),
           "charter: granted and bought ones hold a place");
    expect(rules.signs(true, true, false, false, 0.5f), "signer: an open guildless bot that likes it");
    expect(!rules.signs(true, false, false, false, 0.5f), "signer: not a reserved bot");
    expect(!rules.signs(false, true, false, false, 0.5f) && !rules.signs(true, true, true, false, 0.5f) &&
               !rules.signs(true, true, false, true, 0.5f) && !rules.signs(true, true, false, false, 0.1f),
           "signer: one faction, guildless, one charter, only what it likes");
    expect(JudgeOffer(false, false, true, true, 0.0f) == SignAnswer::OtherSide &&
               JudgeOffer(true, false, true, true, 0.0f) == SignAnswer::Reserved &&
               JudgeOffer(true, true, false, false, 0.1f) == SignAnswer::LowWorth &&
               SignAnswerWord(SignAnswer::LowWorth) == "low_worth" && SignAnswerWord(SignAnswer::Signs) == "signs",
           "signer: its answer names the first reason against");
    expect(OfferedSooner({true, 90.0f}, {false, 1.0f}) && OfferedSooner({false, 1.0f}, {false, 2.0f}) &&
               !OfferedSooner({false, 2.0f}, {true, 90.0f}),
           "offer: friends first, then the nearest");
    expect(MayOffer({true, 100.0f}, false, 100.0f) && !MayOffer({true, 101.0f}, true, 100.0f) &&
               MayOffer({false, 5.0f}, true, 100.0f) && !MayOffer({false, 5.0f}, false, 100.0f),
           "offer: only in sight, a stranger only in a city");

    // At the guild master
    expect(Affords(MasterTask::BuyCharter, 6000, 5000) && !Affords(MasterTask::BuyCharter, 5999, 5000) &&
               !Affords(MasterTask::BuyCharter, 999, 0) && !Affords(MasterTask::BuyCharter, 5000, ~uint64_t(0)),
           "guild master: the charter's 10 silver above the reserve");
    expect(Affords(MasterTask::BuyEmblem, 105000, 5000) && !Affords(MasterTask::BuyEmblem, 104999, 5000),
           "guild master: the emblem's 10 gold above the reserve");
    expect(Affords(MasterTask::TurnIn, 0, 5000), "guild master: a full charter is turned in for nothing");

    // The aim
    expect(rules.aimOf(With({{Trait::Curiosity, 80}, {Trait::Patience, 80}})) == Aim::Questing, "aim: questing");
    expect(rules.aimOf(With({{Trait::Drive, 80}, {Trait::Aggression, 80}, {Trait::Confidence, 60}})) == Aim::Raiding,
           "aim: raiding");
    expect(rules.aimOf(With({{Trait::Thrift, 70}}, {Interest::Crafting, Interest::Trading})) == Aim::Professions,
           "aim: professions");
    expect(
        rules.aimOf(With({{Trait::Sociability, 80}, {Trait::Warmth, 80}, {Trait::Talkativeness, 60}})) == Aim::Social,
        "aim: social");

    // The target
    bool small = true;
    bool low = false;
    bool high = false;
    for (uint32_t guild = 1; guild <= 200; ++guild)
    {
        uint32_t const size = rules.target(Aim::Questing, guild, 30, 30, 40);
        small = small && size >= 20 && size <= 30 && size == rules.target(Aim::Professions, guild, 9, 0, 40) &&
                size == rules.target(Aim::Raiding, guild, 30, 0, 40);
        low = low || size == 20;
        high = high || size == 30;
    }
    expect(small && low && high, "target: 20 to 30, the raiding guild's too while nobody is near the cap");
    expect(rules.target(Aim::Raiding, 1, 30, 30, 40) == 56, "target: 56 for a raid of 40, all near the cap");
    expect(rules.target(Aim::Raiding, 1, 30, 15, 40) > rules.target(Aim::Raiding, 1, 30, 5, 40) &&
               rules.target(Aim::Raiding, 1, 30, 15, 40) < 56,
           "target: rises with the members near the cap");
    expect(rules.target(Aim::Raiding, 1, 30, 30, 10) == rules.target(Aim::Questing, 1, 30, 30, 10),
           "target: a small raid asks for no smaller guild");
    expect(RaidSize(LargestRaid(60)) == 56 && RaidSize(LargestRaid(70)) == 35 && RaidSize(LargestRaid(80)) == 35,
           "target: a raid of 40 at the cap of 60, of 25 above");
    expect(rules.target(Aim::Raiding, 1, 30, 30, LargestRaid(80)) == 35, "target: 35 at the cap of 80");
    expect(rules.target(Aim::Social, 1, 9, 0, 40) == 60, "target: social 60");
    expect(NearCap(55, 60) && !NearCap(54, 60) && LevelsNear(10, 15) && LevelsNear(15, 10) && !LevelsNear(16, 10),
           "levels: near is five apart");

    // What a guild lacks, and how an aim suits a bot
    expect(LacksTank(0, 1) && !LacksTank(1, 8) && LacksTank(1, 9), "lacks: a tank for each eight");
    expect(LacksHealer(0, 1) && !LacksHealer(2, 8) && LacksHealer(2, 9), "lacks: a healer for each four");
    expect(LacksCraft(0, 1) && !LacksCraft(1, 10) && LacksCraft(1, 11), "lacks: a crafter for each ten");
    expect(AimFit(With({{Trait::Curiosity, 100}, {Trait::Patience, 100}}), Aim::Questing) == 1.0f &&
               AimFit(With({}), Aim::Questing) == 0.5f &&
               AimFit(With({{Trait::Curiosity, -100}, {Trait::Patience, -100}}), Aim::Questing) == 0.0f,
           "fit: 0 to 1, a bot without a leaning in the middle");

    // Both worths
    GuildFacts guild;
    guild.members = 20;
    guild.membersNear = 10;
    guild.target = 25;
    GuildFacts nearer = guild;
    nearer.membersNear = 20;
    GuildFacts over = guild;
    over.members = 30;
    over.membersNear = 15;
    GuildFacts farOver = over;
    farOver.members = 60;
    farOver.membersNear = 30;
    CandidateFacts stranger;
    stranger.aimFit = 0.5f;
    CandidateFacts one = stranger;
    one.friendsInside = 1;
    CandidateFacts three = stranger;
    three.friendsInside = 3;
    expect(rules.worthToGuild(guild, one) > rules.worthToGuild(guild, stranger) &&
               rules.worthToGuild(guild, three) > rules.worthToGuild(guild, one),
           "guild's worth: friends inside");
    expect(rules.worthToGuild(nearer, stranger) > rules.worthToGuild(guild, stranger), "guild's worth: near in level");
    expect(GuildWants(rules.worthToGuild(guild, stranger)), "guild's worth: below the target a stranger near passes");
    expect(rules.worthToGuild(over, stranger) < rules.worthToGuild(guild, stranger) &&
               rules.worthToGuild(farOver, stranger) < rules.worthToGuild(over, stranger),
           "guild's worth: each member above the target costs");
    expect(GuildWants(rules.worthToGuild(over, three)), "guild's worth: over the target a friend of three passes");
    expect(!GuildWants(rules.worthToGuild(farOver, three)), "guild's worth: far over the target nobody passes");
    for (Aim aim : {Aim::Raiding, Aim::Professions, Aim::Social})
    {
        GuildFacts asked = guild;
        asked.aim = aim;
        CandidateFacts wanted = stranger;
        wanted.fillsRole = aim == Aim::Raiding;
        wanted.bringsCraft = aim == Aim::Professions;
        wanted.friendsInside = aim == Aim::Social ? 1 : 0;
        float const plain = aim == Aim::Social ? rules.worthToGuild(guild, one) : rules.worthToGuild(asked, stranger);
        expect(rules.worthToGuild(asked, wanted) > plain, "guild's worth: the aim's preference");
    }
    GuildFacts raiding = guild;
    raiding.aim = Aim::Raiding;
    raiding.membersNear = 0;
    CandidateFacts driven = stranger;
    driven.drive = 0.8f;
    CandidateFacts role = stranger;
    role.fillsRole = true;
    expect(rules.worthToGuild(raiding, role) > rules.worthToGuild(raiding, driven) &&
               rules.worthToGuild(raiding, driven) > rules.worthToGuild(raiding, stranger),
           "guild's worth: raiding prefers a missing role, then drive");
    expect(GuildWants(rules.worthToGuild(raiding, stranger)), "guild's worth: raiding welcomes lower levels");
    expect(rules.worthToBot(guild, one) > rules.worthToBot(guild, stranger), "bot's worth: friends inside");
    expect(rules.worthToBot(nearer, stranger) > rules.worthToBot(guild, stranger), "bot's worth: near in level");
    CandidateFacts suited = stranger;
    suited.aimFit = 1.0f;
    expect(rules.worthToBot(guild, suited) > rules.worthToBot(guild, stranger), "bot's worth: the aim suits it");
    CandidateFacts unsuited = stranger;
    unsuited.aimFit = 0.0f;
    GuildFacts distant = guild;
    distant.membersNear = 0;
    expect(!BotWants(rules.worthToBot(distant, unsuited)) && BotWants(rules.worthToBot(guild, three)),
           "bot's worth: a bar strangers can miss and friends pass");

    // Inviting
    expect(rules.mayInvite(Rank::Leader) && rules.mayInvite(Rank::Officer) && rules.mayInvite(Rank::Veteran) &&
               !rules.mayInvite(Rank::Member) && !rules.mayInvite(Rank::Initiate),
           "invite: officers and veterans");
    expect(rules.mayAsk(Ask()) == AskVerdict::Ask, "ask: an open guildless bot of the faction");
    AskFacts ask = Ask();
    ask.inviter = Rank::Member;
    expect(rules.mayAsk(ask) == AskVerdict::NoRight, "ask: not by a plain member");
    ask = Ask();
    ask.invitePending = true;
    expect(rules.mayAsk(ask) == AskVerdict::InvitePending, "ask: one invite at a time");
    ask = Ask();
    ask.sameFaction = false;
    expect(rules.mayAsk(ask) == AskVerdict::OtherFaction, "ask: not the other faction");
    ask = Ask();
    ask.open = false;
    expect(rules.mayAsk(ask) == AskVerdict::Reserved, "ask: not a reserved bot");
    ask = Ask();
    ask.inGuild = true;
    expect(rules.mayAsk(ask) == AskVerdict::InGuild, "ask: not a guild's member");
    ask = Ask();
    ask.promised = true;
    expect(rules.mayAsk(ask) == AskVerdict::Promised, "ask: not a charter's signer");
    ask = Ask();
    ask.sinceRefusal = 7 * DAY - 1;
    expect(rules.mayAsk(ask) == AskVerdict::RefusedLately, "ask: a refusal is remembered for a week");
    ask.sinceRefusal = 7 * DAY;
    expect(rules.mayAsk(ask) == AskVerdict::Ask, "ask: again after the week");
    std::vector<InviteCandidate> const mixed = {{1, InviteSource::Zone, 2.0f},
                                                {2, InviteSource::GroupedWith, 1.5f},
                                                {3, InviteSource::Friend, 0.5f},
                                                {4, InviteSource::Friend, 0.9f},
                                                {5, InviteSource::Friend, -0.1f}};
    expect(rules.pickInvite(mixed) == std::optional<std::size_t>(3), "pick: friends first, the worthiest of them");
    expect(rules.pickInvite({mixed[0], mixed[1]}) == std::optional<std::size_t>(1), "pick: then one it grouped with");
    expect(!rules.pickInvite({mixed[4]}) && !rules.pickInvite({}), "pick: nobody below the bar");

    // Changing
    expect(rules.judgeChange(Mover()) == Change::ForFriends, "change: clearly more friends elsewhere");
    ChangeFacts change = Mover();
    change.friendsThere = 1;
    expect(rules.judgeChange(change) == Change::Stay, "change: not for one friend");
    change = Mover();
    change.friendsHere = 2;
    change.friendsThere = 4;
    expect(rules.judgeChange(change) == Change::Stay, "change: friends here raise the bar");
    change.friendsThere = 5;
    expect(rules.judgeChange(change) == Change::ForFriends, "change: five there against two here");
    change = Mover();
    change.loyalty = 0.5f;
    expect(rules.judgeChange(change) == Change::Stay, "change: loyalty raises the bar");
    change = Mover();
    change.sinceJudged = 10 * HOUR - 1;
    expect(rules.judgeChange(change) == Change::Stay, "change: judged once in ten played hours");
    change = Mover();
    change.sinceJoined = 10 * HOUR - 1;
    expect(rules.judgeChange(change) == Change::Stay, "change: stays ten hours after one");
    change = Mover();
    change.worthThereToGuild = -0.1f;
    expect(rules.judgeChange(change) == Change::Stay, "change: not without the new guild's yes");
    change = Mover();
    change.friendsThere = 0;
    change.nearCap = true;
    change.drive = 0.5f;
    change.aimThere = Aim::Raiding;
    ChangeFacts const raider = change;
    expect(rules.judgeChange(raider) == Change::ForRaiding, "change: a driven bot near the cap for raiding");
    change.nearCap = false;
    expect(rules.judgeChange(change) == Change::Stay, "change: raiding only near the cap");
    change = raider;
    change.drive = 0.2f;
    expect(rules.judgeChange(change) == Change::Stay, "change: raiding only for the driven");
    change = raider;
    change.friendsHere = 3;
    expect(rules.judgeChange(change) == Change::Stay, "change: friends here hold a raider");
    change = raider;
    change.loyalty = 0.9f;
    expect(rules.judgeChange(change) == Change::Stay, "change: loyalty holds a raider");
    change = raider;
    change.aimHere = Aim::Raiding;
    expect(rules.judgeChange(change) == Change::Stay, "change: not from raiding to raiding");
    expect(rules.mustHandOver(Rank::Leader, 2) && !rules.mustHandOver(Rank::Leader, 1) &&
               !rules.mustHandOver(Rank::Officer, 20),
           "change: a leader hands over first");

    // Ranks
    std::vector<MemberFacts> members;
    for (uint32_t i = 0; i < 17; ++i)
        members.push_back({i + 1, (17 - i) * DAY / 2, 0, Rank::Initiate});
    members[1].offlineFor = 4 * DAY;
    std::vector<Rank> const ranks = rules.assignRanks(members, 5);
    expect(ranks.size() == 17 && ranks[4] == Rank::Leader, "ranks: one for each, the leader's kept");
    expect(ranks[0] == Rank::Officer && ranks[2] == Rank::Officer &&
               std::count(ranks.begin(), ranks.end(), Rank::Officer) == 2,
           "ranks: one officer for each eight, the longest-serving active");
    expect(ranks[1] == Rank::Member, "ranks: one away for long is a member");
    expect(ranks[11] == Rank::Veteran && ranks[12] == Rank::Member && ranks[15] == Rank::Member &&
               ranks[16] == Rank::Initiate,
           "ranks: veteran after three days, member after one");

    // The leader and the end
    expect(!rules.leaderGone(14 * DAY - 1) && rules.leaderGone(14 * DAY), "leader: gone after fourteen days");
    std::vector<MemberFacts> heirs = {{1, 30 * DAY, 20 * DAY, Rank::Leader},
                                      {2, 29 * DAY, 5 * DAY, Rank::Officer},
                                      {3, 10 * DAY, 0, Rank::Officer},
                                      {4, 12 * DAY, 0, Rank::Officer},
                                      {5, 28 * DAY, 0, Rank::Veteran}};
    expect(rules.pickSuccessor(heirs, 1) == std::optional<uint32_t>(4),
           "successor: the longest-serving active officer");
    heirs.erase(heirs.begin() + 2, heirs.begin() + 4);
    expect(rules.pickSuccessor(heirs, 1) == std::optional<uint32_t>(5), "successor: a veteran without active officers");
    heirs.pop_back();
    expect(!rules.pickSuccessor(heirs, 1), "successor: nobody active, nobody leads");
    expect(rules.guildEnds(0, 0) && rules.guildEnds(1, 7 * DAY) && !rules.guildEnds(1, 7 * DAY - 1) &&
               !rules.guildEnds(2, 30 * DAY),
           "end: empty, or its leader alone for a charter's life");
    expect(rules.kept(Aim::Raiding, Rank::Initiate) && rules.kept(Aim::Social, Rank::Leader) &&
               !rules.kept(Aim::Social, Rank::Officer) && !rules.kept(Aim::Questing, Rank::Member),
           "replacement: only raiding guilds' members and leaders are kept");

    // Running time. The first look after a start counts nothing, so each run gives one look less than it lasted
    SpanBook leader(rules);
    leader.Run(13 * DAY, true);
    uint32_t const before = leader.Seconds();
    leader.Stop(60 * DAY, false);
    leader.Run(SpanBook::LOOK, true);
    expect(leader.Seconds() == before && before == 13 * DAY - SpanBook::LOOK && !rules.leaderGone(leader.Seconds()),
           "running time: sixty days down add nothing to a leader's absence");
    leader.Run(DAY + SpanBook::LOOK, true);
    expect(rules.leaderGone(leader.Seconds()), "running time: fourteen days of running make a leader gone");
    leader.Run(SpanBook::LOOK, false);
    leader.Stop(DAY, true);
    leader.Run(DAY, true);
    expect(leader.Seconds() < DAY, "running time: back online the absence is over, also after a crash");
    SpanBook alone(rules);
    alone.Run(6 * DAY, true);
    alone.Stop(60 * DAY, false);
    alone.Run(DAY / 2, true);
    expect(!rules.guildEnds(1, alone.Seconds()), "running time: a stopped server ends no guild of one");
    alone.Run(DAY, true);
    expect(rules.guildEnds(1, alone.Seconds()), "running time: seven days of running end a guild of one");
    expect(rules.countSpan({NEVER - 5, 0}, 10, true).seconds == NEVER, "running time: a span does not wrap");

    // Runs, stops and crashes at random, against the time the server truly ran
    uint64_t random = 0x3A;
    bool never = true;
    bool most = true;
    for (uint32_t history = 0; history < 60; ++history)
    {
        SpanBook book(rules);
        uint32_t held = 0;
        uint32_t lost = 0;
        for (uint32_t run = 0; run < 12; ++run)
        {
            bool const holds = TraitRules::NextRandom(random) % 6 != 0;
            uint32_t const looks = 1 + static_cast<uint32_t>(TraitRules::NextRandom(random) % 200);
            book.Run(looks * SpanBook::LOOK, holds);
            held = holds ? held + looks * SpanBook::LOOK : 0;
            lost = holds ? lost + SpanBook::LOOK : 0;
            bool const crash = TraitRules::NextRandom(random) % 3 == 0;
            lost += crash ? HOUR : 0;
            book.Stop(static_cast<uint32_t>(TraitRules::NextRandom(random) % (90 * DAY)), crash);
            never = never && book.Seconds() <= held;
            most = most && book.Seconds() + lost >= held;
        }
    }
    expect(never, "running time: never more than the server ran");
    expect(most, "running time: a crash takes an hour at most");

    // A meeting's split
    std::string const wrong = SplitSearch(rules);
    if (!wrong.empty())
        std::cout << "  split: " << wrong << "\n";
    expect(wrong.empty(), "split: the invariants hold for random attendees");
    auto const five = [](uint32_t first, uint32_t level)
    {
        std::vector<Attendee> attendees;
        for (uint32_t i = 0; i < 5; ++i)
            attendees.push_back({first + i, i < 2 ? static_cast<PartyRole>(i) : PartyRole::Damage, level});
        return attendees;
    };
    std::vector<MeetingDungeon> const oneDungeon = {{7, 15, 25}};
    std::vector<Attendee> ten = five(1, 18);
    for (Attendee const& attendee : five(11, 19))
        ten.push_back(attendee);
    MeetingSplit const two = rules.splitMeeting(ten, oneDungeon, 3, 1790000000);
    expect(two.parties.size() == 2 && two.end == SplitEnd::Formed, "split: ten make two parties");
    std::vector<Attendee> unhealed = five(1, 18);
    unhealed[1].role = PartyRole::Damage;
    expect(rules.splitMeeting(unhealed, oneDungeon, 3, 1790000000).end == SplitEnd::NoHealer,
           "split: without a healer no party, and that is the reason");
    expect(SplitEndWord(SplitEnd::Formed) == "formed" && SplitEndWord(SplitEnd::NoDungeon) == "no_dungeon",
           "split: the reasons have their words");
    // Equal dungeons: the guild and the start pick among them
    std::vector<MeetingDungeon> const equals = {{7, 15, 25}, {8, 15, 25}};
    std::array<bool, 2> picked = {};
    for (uint32_t guild = 1; guild <= 64; ++guild)
    {
        MeetingSplit const split = rules.splitMeeting(five(1, 18), equals, guild, 1790000000);
        if (split.parties.size() == 1)
            picked[split.parties[0].dungeon - 7] = true;
    }
    expect(picked[0] && picked[1], "split: guilds go to different dungeons of one band");

    // Meetings
    LevelBand const band = rules.fullestBand({30, 11, 16, 10, 14, 31, 15, 60});
    expect(band.lowest == 11 && band.members == 4 && IsInBand(band, 16) && !IsInBand(band, 10) && !IsInBand(band, 17),
           "meeting: a band is no more than five levels wide");
    expect(rules.fullestBand({10, 11, 40, 41}).lowest == 40, "meeting: of equal bands the higher");
    expect(!rules.fullestBand({}).members, "meeting: no members, no band");
    uint32_t const now = 1790000000;
    expect(!rules.planMeeting(Meets(Aim::Raiding, 4, {}, now)) && rules.planMeeting(Meets(Aim::Raiding, 5, {}, now)),
           "meeting: five members of one level band");
    Meeting const last = {now - 3 * HOUR, now};
    std::optional<Meeting> const raiders = rules.planMeeting(Meets(Aim::Raiding, 5, last, now));
    std::optional<Meeting> const questers = rules.planMeeting(Meets(Aim::Questing, 5, last, now));
    expect(raiders && raiders->start == now + 10 * HOUR, "meeting: raiders meet ten hours after the last one's end");
    expect(questers && questers->start == now + 30 * HOUR, "meeting: others thirty hours after it");
    expect(raiders && raiders->end == raiders->start + 2 * HOUR + HOUR / 4, "meeting: its end is set with its start");
    expect(!rules.planMeeting(Meets(Aim::Raiding, 5, {now + HOUR, now + 3 * HOUR}, now)) &&
               !rules.planMeeting(Meets(Aim::Raiding, 5, {now - HOUR, now + 1}, now)),
           "meeting: none is planned while one stands");
    std::optional<Meeting> const late = rules.planMeeting(Meets(Aim::Raiding, 5, {now - 9 * DAY, now - 8 * DAY}, now));
    expect(late && late->start == now + HOUR / 2, "meeting: an overdue one is still announced before it starts");
    bool inGap = true;
    std::vector<uint32_t> starts;
    for (uint32_t guild = 1; guild <= 50; ++guild)
    {
        MeetingFacts facts = Meets(Aim::Raiding, 5, {}, now);
        facts.guild = guild;
        std::optional<Meeting> const first = rules.planMeeting(facts);
        inGap = inGap && first && first->start >= now + HOUR / 2 && first->start < now + 10 * HOUR + HOUR / 2;
        starts.push_back(first ? first->start : 0);
    }
    std::sort(starts.begin(), starts.end());
    expect(inGap && starts[39] - starts[9] > 4 * HOUR, "meeting: the first ones are spread over the first gap");
    MeetingFacts shortGap = Meets(Aim::Raiding, 5, {}, now);
    shortGap.raidingGap = 60;
    std::optional<Meeting> const soon = rules.planMeeting(shortGap);
    expect(soon && soon->start < now + 121, "meeting: a short gap makes a short notice");

    // Its raid
    expect(MeetingKindWord(MeetingKind::DungeonRun) == "dungeon_run" && MeetingKindWord(MeetingKind::Raid) == "raid",
           "meeting: the kinds have their words");
    expect(MeetingFrom(now, MeetingKind::Raid).start == now &&
               MeetingFrom(now, MeetingKind::Raid).end == now + 4 * HOUR + HOUR / 4,
           "meeting: a raid's lasts longer");
    std::string const wrongRaid = RaidSearch(rules);
    if (!wrongRaid.empty())
        std::cout << "  raid: " << wrongRaid << "\n";
    expect(wrongRaid.empty(), "raid: the invariants hold for random guilds");
    auto const guildOf = [](uint32_t atCap, uint32_t below)
    {
        std::vector<Raider> members;
        for (uint32_t i = 0; i < atCap + below; ++i)
            members.push_back({i + 1, i < atCap ? 60u : 40u});
        return members;
    };
    auto const saved = [](MeetingRaid raid, uint32_t first, uint32_t count, uint32_t copy, bool cleared)
    {
        for (uint32_t i = 0; i < count; ++i)
            raid.saves.push_back({first + i, copy, cleared});
        return raid;
    };
    auto const picks =
        [&rules](std::vector<Raider> const& members, std::vector<MeetingRaid> const& raids, uint32_t id, uint32_t copy)
    {
        std::optional<RaidChoice> const choice = rules.pickRaid(Aim::Raiding, members, raids);
        return choice && raids[choice->at].id == id && choice->copy == copy;
    };
    MeetingRaid const first{48, 1, 40, 60, 60, {}};
    MeetingRaid const second{50, 2, 40, 60, 60, {}};
    std::vector<Raider> const fortyFive = guildOf(45, 0);
    expect(picks(fortyFive, {first}, 48, 0), "raid: a raiding guild of 45 meets for the open raid");
    expect(!rules.pickRaid(Aim::Questing, fortyFive, {first}) && !rules.pickRaid(Aim::Social, fortyFive, {first}),
           "raid: a guild of another aim does not");
    expect(!rules.pickRaid(Aim::Raiding, fortyFive, {}), "raid: none is open");
    expect(picks(guildOf(20, 30), {first}, 48, 0) && !rules.pickRaid(Aim::Raiding, guildOf(19, 30), {first}),
           "raid: a half of the size at its levels is enough, the others do not count");
    expect(picks(fortyFive, {second, first}, 48, 0), "raid: the lowest tier first, in whatever order they come");
    expect(picks(fortyFive, {first, saved(second, 1, 30, 7, false)}, 50, 7), "raid: the begun one before a new one");
    expect(picks(fortyFive, {saved(first, 1, 40, 7, true), second}, 50, 0) &&
               !rules.pickRaid(Aim::Raiding, fortyFive, {saved(first, 1, 40, 7, true)}),
           "raid: a cleared one is over until the saves end");
    expect(picks(fortyFive, {saved(first, 1, 9, 7, false)}, 48, 0) &&
               picks(fortyFive, {saved(first, 1, 10, 7, false)}, 48, 7),
           "raid: a few members' save with another guild is not the guild's");
    expect(picks(fortyFive, {saved(saved(first, 1, 12, 7, false), 13, 20, 8, false)}, 48, 8),
           "raid: of two begun copies the one more members hold");

    // Who asks for it, and when
    using Guids = std::vector<uint32_t>;
    std::vector<RaidLead> const leads = {{9, Rank::Officer, 0, true}, {3, Rank::Veteran, 0, true},
                                         {5, Rank::Officer, 0, true}, {7, Rank::Leader, 0, true},
                                         {2, Rank::Officer, 4, true}, {1, Rank::Officer, 0, false}};
    expect(RaidAskers(leads, 0) == Guids({7, 5, 9}),
           "raid: the leader asks, else an officer; none that is saved elsewhere or may not go in, no lower rank");
    expect(RaidAskers(leads, 4) == Guids({2}) && RaidAskers(leads, 6).empty(),
           "raid: a begun one is asked for by who holds its save");
    Meeting const evening = MeetingFrom(now, MeetingKind::Raid);
    uint32_t const formsAt = now + MEETING_WAIT - MEETING_FORMS_BEFORE;
    expect(!IsTimeToRaid(evening, now - 1) && IsTimeToRaid(evening, now) && IsTimeToRaid(evening, formsAt - 1) &&
               !IsTimeToRaid(evening, formsAt) && IsTimeToForm(evening, formsAt),
           "raid: asked for from the start until the parties' time");
    expect(!IsTimeToRaid({now, now + 5}, now + 5), "raid: an ended meeting asks for none");

    // Its announcement
    Meeting const standing = {now + HOUR, now + 3 * HOUR};
    expect(rules.judgeNotice(standing, now, false) == NoticeStep::Announce &&
               rules.judgeNotice(standing, now, true) == NoticeStep::Keep &&
               rules.judgeNotice({now - HOUR, now + 1}, now, false) == NoticeStep::Announce,
           "meeting notice: written once, until the end");
    expect(rules.judgeNotice(last, now, true) == NoticeStep::Clear, "meeting notice: gone with the meeting's end");
    expect(rules.judgeNotice(last, now, false) == NoticeStep::Keep &&
               rules.judgeNotice({}, now, false) == NoticeStep::Keep,
           "meeting notice: another message stays");

    // Its place: inns in zones 12 and 40, capitals on both maps
    std::vector<MeetingPlace> const places = {{{0, 1519, 5000.0f, 5000.0f}, true}, {{0, 12, 900.0f, 900.0f}, false},
                                              {{0, 12, 100.0f, 100.0f}, false},    {{0, 40, 0.0f, 0.0f}, false},
                                              {{0, 1537, 500.0f, 500.0f}, true},   {{1, 1657, 0.0f, 0.0f}, true}};
    expect(rules.pickMeetingPlace(1, {{0, 40}, {0, 12, 200.0f, 0.0f}, {0, 12, 0.0f, 200.0f}}, places) ==
               std::optional<std::size_t>(2),
           "meeting place: the nearest inn of the zone most members are in");
    expect(rules.pickMeetingPlace(1, {{0, 12}, {0, 40}}, places) == std::optional<std::size_t>(2) &&
               rules.pickMeetingPlace(1, {{0, 40}, {0, 12}}, places) == std::optional<std::size_t>(2),
           "meeting place: the members' order does not matter");
    expect(rules.pickMeetingPlace(1, {{0, 99, 400.0f, 400.0f}}, places) == std::optional<std::size_t>(4),
           "meeting place: without an inn the nearest capital of the map");
    expect(rules.pickMeetingPlace(3, {{530, 99}}, places) == std::optional<std::size_t>(0) &&
               rules.pickMeetingPlace(4, {}, places) == std::optional<std::size_t>(4),
           "meeting place: else a capital by the guild's id");
    expect(!rules.pickMeetingPlace(1, {{0, 12}}, {}), "meeting place: none without places");

    // Who comes: an average member ten minutes before the start, four minutes away
    AttendFacts member;
    member.meeting = {now + 600, now + 600 + MEETING_WAIT + MEETING_LASTS};
    member.now = now;
    member.walkMinutes = 4.0f;
    auto const attends = [&rules, &member](auto const& change)
    {
        AttendFacts facts = member;
        change(facts);
        return rules.judgeAttendance(facts);
    };
    auto const untilStart = [](AttendFacts& f, int64_t seconds)
    { f.now = static_cast<uint32_t>(f.meeting.start - seconds); };
    expect(attends([](AttendFacts&) {}) == Attendance::Comes, "attend: the average member comes");
    expect(attends([](AttendFacts& f) { f.meeting = {}; }) == Attendance::Silent, "attend: no meeting");
    expect(attends([&](AttendFacts& f) { untilStart(f, 661); }) == Attendance::Silent &&
               attends([&](AttendFacts& f) { untilStart(f, 660); }) == Attendance::Comes,
           "attend: it sets out half its way again and five minutes before the start");
    expect(attends([&](AttendFacts& f) { untilStart(f, 900), f.setOut = true; }) == Attendance::Comes,
           "attend: on the way it does not turn back for being early");
    uint32_t const start = member.meeting.start;
    expect(!IsTimeToCome(member.meeting, start - 1651, std::nullopt, false) &&
               IsTimeToCome(member.meeting, start - 1650, std::nullopt, false) &&
               IsTimeToCome(member.meeting, start - 1650, 40.0f, false),
           "attend: from too far away it is asked when one from the limit sets out");
    Meeting const forming = MeetingFrom(start);
    uint32_t const waitEnds = start + MEETING_WAIT;
    expect(!IsTimeToForm(forming, start) && !IsTimeToForm(forming, waitEnds - MEETING_FORMS_BEFORE - 1) &&
               IsTimeToForm(forming, waitEnds - MEETING_FORMS_BEFORE) && IsTimeToForm(forming, waitEnds - 1) &&
               !IsTimeToForm(forming, waitEnds),
           "the parties form in the last minute of the wait, not before and not after");
    expect(!IsTimeToForm({start, waitEnds - 30}, waitEnds - 20), "an ended meeting forms no party");
    expect(MeetingFrom(start).start == start && MeetingFrom(start).end == member.meeting.end,
           "meeting: the end follows the start");
    expect(attends([&](AttendFacts& f) { untilStart(f, -659); }) == Attendance::Comes &&
               attends([&](AttendFacts& f) { untilStart(f, -660); }) == Attendance::TooLate,
           "attend: not when it would arrive after the wait");
    expect(attends([&](AttendFacts& f) { untilStart(f, -899), f.walkMinutes = 0.0f, f.setOut = true; }) ==
                   Attendance::Comes &&
               attends([&](AttendFacts& f) { untilStart(f, -900), f.walkMinutes = 0.0f, f.setOut = true; }) ==
                   Attendance::Silent,
           "attend: there it waits a quarter of an hour after the start and no longer");
    expect(attends([](AttendFacts& f) { f.walkMinutes = 15.1f; }) == Attendance::TooFar &&
               attends([](AttendFacts& f) { f.walkMinutes = 15.0f; }) == Attendance::Comes &&
               attends([](AttendFacts& f) { f.walkMinutes = std::numeric_limits<float>::quiet_NaN(); }) ==
                   Attendance::TooFar,
           "attend: a quarter of an hour on foot is the farthest");
    expect(attends([](AttendFacts& f) { f.walkMinutes.reset(), f.setOut = true; }) == Attendance::TooFar,
           "attend: another map is too far, also on the way");
    expect(
        attends([](AttendFacts& f) { f.sociability = -0.4f; }) == Attendance::Comes &&
            attends([](AttendFacts& f) { f.sociability = -0.4f, f.walkMinutes = 12.0f; }) == Attendance::NotInclined &&
            attends([](AttendFacts& f) { f.sociability = f.loyalty = -0.4f; }) == Attendance::NotInclined &&
            attends([](AttendFacts& f) { f.sociability = -0.4f, f.loyalty = 0.4f, f.walkMinutes = 15.0f; }) ==
                Attendance::Comes,
        "attend: the withdrawn come from near only, loyalty makes up for it");
    expect(attends([](AttendFacts& f) { f.sociability = f.loyalty = -1.0f, f.setOut = true; }) == Attendance::Comes,
           "attend: on the way it does not change its mind");
    expect(attends([](AttendFacts& f) { f.instance = true, f.walkMinutes.reset(); }) == Attendance::Instance &&
               attends([](AttendFacts& f) { f.grouped = f.instance = f.setOut = true; }) == Attendance::Grouped &&
               attends([](AttendFacts& f) { f.purpose = f.grouped = f.setOut = true; }) == Attendance::Purpose &&
               attends([](AttendFacts& f) { f.sick = f.purpose = f.setOut = true; }) == Attendance::Sick &&
               attends([](AttendFacts& f) { f.dead = f.sick = f.setOut = true; }) == Attendance::Dead,
           "attend: what holds a member back, the first that does, also on the way");
    return fails;
}

// ---- The simulated population. Its model, not measured unless it says so:

constexpr uint32_t CAP = 60;
constexpr uint32_t LARGEST_RAID = 40;
constexpr uint32_t SIGNATURES = 9;
// Level by played hours: 1 + 39 * (hours / 55)^0.7 times the bot's pace, so the fastest bot has WGU0's highest level
// (48 at about 55 h), and the cap comes after about 75 to 135 hours
constexpr double LEVEL_AT_55H = 39.0;
constexpr double LEVEL_CURVE = 0.7;
constexpr double PACE_MIN = 0.8;
constexpr double PACE_MAX = 1.2;
// Friends (WGU0's table): a bot tends to 6 to 10 friends and closes the gap by 1/15 an hour, half of it on its own
// asking. Friends are near in level and of the faction; a pair five levels apart fades in fourteen days
constexpr uint32_t FRIENDS_MIN = 6;
constexpr uint32_t FRIENDS_MAX = 10;
constexpr double FRIEND_HOURS = 15.0;
constexpr uint32_t FADE_HOURS = 14 * 24;
constexpr std::size_t KNOWN = 16;    // the last bots it grouped with, one an hour
constexpr uint32_t MONEY_LEVEL = 8;  // from here a bot has the charter's money over its reserve
// Guild life
constexpr uint32_t INVITES_AN_HOUR = HOUR / INVITE_EVERY;

constexpr uint32_t ZONE_BOTS = 8;        // a recruiter sees in its zone
constexpr uint32_t TOWN_BOTS = 4;        // a founder meets in an hour
constexpr double FRIEND_IN_REACH = 0.3;  // of a founder, in an hour
constexpr double AWAY_A_DAY = 0.01;      // a bot goes offline for 1 to 20 days
constexpr uint32_t AWAY_DAYS = 20;
// A guild may pass its target by what the soft cost allows at most (the best worth of 2 less the bar, over the cost)
constexpr uint32_t MOST_OVER = 10;

constexpr std::array<uint8_t, 5> ALLIANCE = {1, 3, 4, 7, 11};
constexpr std::array<uint8_t, 5> HORDE = {2, 5, 6, 8, 10};
constexpr std::array<uint8_t, 9> CLASSES = {1, 2, 3, 4, 5, 7, 8, 9, 11};
constexpr std::size_t CRAFTS = 11;

struct World
{
    uint64_t seed = 1;
    uint32_t bots = 2000;
    uint32_t days = 60;
    uint32_t botsPerGuild = DEFAULT_BOTS_PER_GUILD;
    uint32_t reservedPercent = DEFAULT_RESERVED_PERCENT;
    uint32_t fillPerHour = 30;   // new level 1 bots while the roster fills, as WGU0's worlds grew
    uint32_t streamPerHour = 3;  // at its ceiling, each replacing one at the cap
    double awayADay = AWAY_A_DAY;
    uint32_t shrinkDay = 0;  // on it, two bots in three that lead no guild leave for good (0: never)
    bool stopAtFirst = false;
};

struct Friend
{
    uint32_t slot;
    uint32_t met;
};

struct Known
{
    uint32_t slot = 0;
    uint32_t guid = 0;
};

constexpr int NONE = -1;

struct Bot
{
    uint32_t guid = 0;
    uint32_t faction = 0;
    BotTraits traits;
    std::array<float, AIM_COUNT> fits{};
    float wish = 0.0f;
    bool alive = false;
    bool reservedByRule = false;  // what the rules under test say
    bool reserved = false;        // the truth the invariants use
    bool tank = false;
    bool healer = false;
    std::array<uint8_t, 2> crafts{};
    double pace = 1.0;
    uint32_t friendsWanted = 0;
    uint32_t played = 0;
    uint32_t level = 1;
    uint32_t awayUntil = 0;
    uint32_t awaySince = 0;
    int guild = NONE;
    int charter = NONE;
    Rank rank = Rank::Initiate;
    uint32_t joinedAt = 0;
    uint32_t joinedPlayed = 0;
    uint32_t judgedPlayed = 0;
    std::optional<uint32_t> changedPlayed;
    std::optional<uint32_t> lapsedAt;
    std::vector<Friend> friends;
    std::array<Known, KNOWN> known{};
    std::size_t knownNext = 0;
    bool everInGuild = false;
};

struct Guild
{
    uint32_t id = 0;
    bool living = false;
    uint32_t faction = 0;
    Aim aim = Aim::Questing;
    std::vector<uint32_t> members;  // slots
    uint32_t leader = 0;            // slot
    std::array<uint32_t, CAP + 1> levels{};
    uint32_t tanks = 0;
    uint32_t healers = 0;
    std::array<uint32_t, CRAFTS> crafters{};
    std::optional<uint32_t> aloneSince;
    std::unordered_map<uint32_t, uint32_t> refusals;  // guid, hour
    Meeting meeting;
};

struct Charter
{
    bool running = false;
    uint32_t founder = 0;
    uint32_t faction = 0;
    uint32_t since = 0;
    std::vector<uint32_t> signers;
};

struct Row
{
    uint32_t day = 0;
    uint32_t places = 0;
    uint32_t guilds = 0;
    uint32_t charters = 0;
    std::array<uint32_t, AIM_COUNT> aims{};
    std::array<uint32_t, AIM_COUNT> aimMembers{};
    std::array<uint32_t, AIM_COUNT> aimLargest{};
    std::array<uint32_t, AIM_COUNT> aimSmallest{};
    std::array<uint32_t, AIM_COUNT> aimTargets{};
    uint32_t bots = 0;
    uint32_t reserved = 0;
    uint32_t openGuildless = 0;
    std::array<uint32_t, 4> openGuildlessBands{};  // levels 1-9, 10-29, 30-59, the cap
    std::array<uint32_t, 4> openBands{};
    uint32_t capRaiding = 0;
    uint32_t capLeaders = 0;
    uint32_t capReplaceable = 0;
    // Since the last row
    uint32_t replaced = 0;
    uint32_t unreplaced = 0;  // the stream found nobody
    uint32_t joins = 0;
    uint32_t firstJoins = 0;
    uint64_t firstJoinHours = 0;
    uint32_t changesFriends = 0;
    uint32_t changesRaiding = 0;
    uint64_t memberHours = 0;
    uint32_t founded = 0;
    uint32_t lapsed = 0;
    uint32_t ended = 0;
    uint32_t handovers = 0;
    std::array<uint32_t, AIM_COUNT> meetings{};
    std::array<uint32_t, AIM_COUNT> meetingBands{};  // the members their level bands held
};

class Simulation
{
public:
    Simulation(World const& world, Rules const& rules) : _world(world), _rules(rules), _random(world.seed)
    {
        _bots.resize(world.bots);
    }

    void Run()
    {
        for (_hour = 1; _hour <= _world.days * 24; ++_hour)
        {
            if (_world.shrinkDay && _hour == _world.shrinkDay * 24)
                Shrink();
            Live();
            SortByLevel();
            MakeFriends();
            RunCharters();
            StartCharters();
            Invites();
            Changes();
            Stream();
            if (_hour % 24 == 0)
                Daily();
            Meetings();
            Audit();
            if (_world.stopAtFirst && !_violations.empty())
                return;
            if (_hour % (10 * 24) == 0)
                CloseRow();
        }
    }

    std::vector<Row> const& Rows() const { return _rows; }
    std::unordered_map<std::string, uint32_t> const& Violations() const { return _violations; }
    // Mean friends of bots by played hours, over the first three days, when WGU0's worlds were read: hours 0-5, 5-10,
    // ... 45-50
    std::array<double, 10> FriendsByHours() const
    {
        std::array<double, 10> means{};
        for (std::size_t i = 0; i < means.size(); ++i)
            means[i] = _friendBots[i] ? static_cast<double>(_friendSum[i]) / static_cast<double>(_friendBots[i]) : 0.0;
        return means;
    }

private:
    double Uniform() { return TraitRules::Uniform(_random); }
    uint32_t Below(uint32_t count) { return static_cast<uint32_t>(TraitRules::NextRandom(_random) % count); }
    void Violate(char const* what) { ++_violations[what]; }

    bool Away(Bot const& bot) const { return bot.awayUntil > _hour; }

    void Create(uint32_t slot)
    {
        Bot bot;
        bot.guid = ++_lastGuid;
        bot.alive = true;
        bot.faction = Below(2);
        uint8_t const race = bot.faction ? HORDE[Below(5)] : ALLIANCE[Below(5)];
        uint8_t const cls = CLASSES[Below(9)];
        // The guid is the trait seed; mixed with the world's seed, so each world has other bots
        bot.traits = TraitRules::Roll(bot.guid ^ static_cast<uint32_t>(_world.seed << 20), 1, race, cls);
        for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
            bot.fits[aim] = AimFit(bot.traits, static_cast<Aim>(aim));
        bot.wish = _rules.wish(bot.traits);
        bot.reservedByRule = _rules.isReserved(bot.guid, _world.reservedPercent);
        bot.reserved = IsReserved(bot.guid, _world.reservedPercent);
        double const role = Uniform();
        bot.tank = role < 0.12;
        bot.healer = !bot.tank && role < 0.32;
        bot.crafts = {static_cast<uint8_t>(Below(CRAFTS)), static_cast<uint8_t>(Below(CRAFTS))};
        bot.pace = PACE_MIN + (PACE_MAX - PACE_MIN) * Uniform();
        bot.friendsWanted = FRIENDS_MIN + Below(FRIENDS_MAX - FRIENDS_MIN + 1);
        bot.level = LevelOf(bot);
        _bots[slot] = std::move(bot);
    }

    static uint32_t LevelOf(Bot const& bot)
    {
        double const level = 1.0 + LEVEL_AT_55H * std::pow(bot.played / 55.0, LEVEL_CURVE) * bot.pace;
        return std::min(static_cast<uint32_t>(level), CAP);
    }

    void Unfriend(uint32_t from, uint32_t slot)
    {
        std::vector<Friend>& friends = _bots[from].friends;
        std::erase_if(friends, [slot](Friend const& entry) { return entry.slot == slot; });
    }

    // Deleted: out of its guild, its charter, its friends' lists
    void Delete(uint32_t slot)
    {
        Bot& bot = _bots[slot];
        if (bot.guild != NONE)
        {
            if (_guilds[bot.guild].leader == slot)
                HandOver(_guilds[bot.guild]);
            Leave(slot);
        }
        if (bot.charter != NONE)
        {
            Charter& charter = _charters[bot.charter];
            if (charter.founder == slot)
                EndCharter(charter);
            else
                std::erase(charter.signers, slot);
        }
        for (Friend const& entry : bot.friends)
            Unfriend(entry.slot, slot);
        bot = Bot();
    }

    void Shrink()
    {
        for (uint32_t slot = 0; slot < _bots.size(); ++slot)
            if (_bots[slot].alive && !(_bots[slot].guild != NONE && _bots[slot].rank == Rank::Leader) && Below(3))
                Delete(slot);
    }

    void Live()
    {
        for (Bot& bot : _bots)
        {
            if (!bot.alive)
                continue;

            if (Away(bot))
                continue;

            if (Uniform() < _world.awayADay / 24.0)
            {
                bot.awaySince = _hour;
                bot.awayUntil = _hour + 24 * (1 + Below(AWAY_DAYS));
                continue;
            }

            ++bot.played;
            if (bot.level == CAP)
                continue;

            uint32_t const level = LevelOf(bot);
            if (bot.guild != NONE)
            {
                --_guilds[bot.guild].levels[bot.level];
                ++_guilds[bot.guild].levels[level];
            }
            bot.level = level;
        }
    }

    // The slots of each faction's bots online, by level, with each level's first index
    void SortByLevel()
    {
        for (uint32_t faction = 0; faction < 2; ++faction)
        {
            std::array<uint32_t, CAP + 2>& first = _firstOfLevel[faction];
            first.fill(0);
            for (Bot const& bot : _bots)
                if (bot.alive && bot.faction == faction && !Away(bot))
                    ++first[bot.level + 1];
            for (std::size_t level = 1; level < first.size(); ++level)
                first[level] += first[level - 1];
            _byLevel[faction].resize(first[CAP + 1]);
            std::array<uint32_t, CAP + 2> next = first;
            for (uint32_t slot = 0; slot < _bots.size(); ++slot)
                if (_bots[slot].alive && _bots[slot].faction == faction && !Away(_bots[slot]))
                    _byLevel[faction][next[_bots[slot].level]++] = slot;
        }
    }

    // Some bot of the faction near the level, still the one it was when sorted
    std::optional<uint32_t> SomeNear(uint32_t faction, uint32_t level)
    {
        uint32_t const from = _firstOfLevel[faction][level > NEAR_LEVELS ? level - NEAR_LEVELS : 0];
        uint32_t const to = _firstOfLevel[faction][std::min(level + NEAR_LEVELS, CAP) + 1];
        if (from == to)
            return std::nullopt;

        uint32_t const slot = _byLevel[faction][from + Below(to - from)];
        return _bots[slot].alive ? std::optional<uint32_t>(slot) : std::nullopt;
    }

    void MakeFriends()
    {
        for (uint32_t slot = 0; slot < _bots.size(); ++slot)
        {
            Bot& bot = _bots[slot];
            if (!bot.alive || Away(bot))
                continue;

            if (std::optional<uint32_t> const met = SomeNear(bot.faction, bot.level); met && *met != slot)
            {
                bot.known[bot.knownNext] = {*met, _bots[*met].guid};
                bot.knownNext = (bot.knownNext + 1) % KNOWN;
            }

            double const gap = static_cast<double>(bot.friendsWanted) - static_cast<double>(bot.friends.size());
            if (gap <= 0.0 || Uniform() >= gap / FRIEND_HOURS / 2.0)
                continue;

            for (int attempt = 0; attempt < 8; ++attempt)
            {
                std::optional<uint32_t> const other = SomeNear(bot.faction, bot.level);
                if (!other || *other == slot)
                    continue;

                Bot& partner = _bots[*other];
                double const partnerGap =
                    static_cast<double>(partner.friendsWanted) - static_cast<double>(partner.friends.size());
                bool const already = std::any_of(bot.friends.begin(), bot.friends.end(),
                                                 [&other](Friend const& entry) { return entry.slot == *other; });
                if (already || Uniform() >= partnerGap / static_cast<double>(FRIENDS_MAX))
                    continue;

                bot.friends.push_back({*other, _hour});
                partner.friends.push_back({slot, _hour});
                break;
            }
        }
    }

    // ---- Guild facts

    static uint32_t MembersNear(Guild const& guild, uint32_t level)
    {
        uint32_t members = 0;
        for (uint32_t i = level > NEAR_LEVELS ? level - NEAR_LEVELS : 0; i <= std::min(level + NEAR_LEVELS, CAP); ++i)
            members += guild.levels[i];
        return members;
    }

    uint32_t TargetOf(Guild const& guild) const
    {
        uint32_t nearCap = 0;
        for (uint32_t level = 1; level <= CAP; ++level)
            if (NearCap(level, CAP))
                nearCap += guild.levels[level];
        return _rules.target(guild.aim, guild.id, static_cast<uint32_t>(guild.members.size()), nearCap, LARGEST_RAID);
    }

    uint32_t FriendsIn(Bot const& bot, int guild) const
    {
        return static_cast<uint32_t>(std::count_if(bot.friends.begin(), bot.friends.end(), [&](Friend const& entry)
                                                   { return _bots[entry.slot].guild == guild; }));
    }

    GuildFacts FactsOf(Guild const& guild, Bot const& bot) const
    {
        return {guild.aim, static_cast<uint32_t>(guild.members.size()), MembersNear(guild, bot.level), TargetOf(guild)};
    }

    CandidateFacts CandidateOf(Guild const& guild, int index, Bot const& bot) const
    {
        uint32_t const members = static_cast<uint32_t>(guild.members.size());
        CandidateFacts facts;
        facts.friendsInside = FriendsIn(bot, index);
        facts.drive = TraitRules::Unit(bot.traits, Trait::Drive);
        facts.aimFit = bot.fits[static_cast<std::size_t>(guild.aim)];
        facts.fillsRole =
            (bot.tank && LacksTank(guild.tanks, members)) || (bot.healer && LacksHealer(guild.healers, members));
        facts.bringsCraft =
            LacksCraft(guild.crafters[bot.crafts[0]], members) || LacksCraft(guild.crafters[bot.crafts[1]], members);
        return facts;
    }

    std::vector<MemberFacts> MembersOf(Guild const& guild) const
    {
        std::vector<MemberFacts> facts;
        for (uint32_t slot : guild.members)
        {
            Bot const& bot = _bots[slot];
            facts.push_back(
                {bot.guid, (_hour - bot.joinedAt) * HOUR, Away(bot) ? (_hour - bot.awaySince) * HOUR : 0, bot.rank});
        }
        return facts;
    }

    void Join(uint32_t slot, int index)
    {
        Guild& guild = _guilds[index];
        Bot& bot = _bots[slot];
        if (guild.members.size() > TargetOf(guild) + MOST_OVER)
            Violate("a guild took a member far above its target");
        guild.members.push_back(slot);
        ++guild.levels[bot.level];
        guild.tanks += bot.tank ? 1 : 0;
        guild.healers += bot.healer ? 1 : 0;
        for (uint8_t craft : bot.crafts)
            ++guild.crafters[craft];
        guild.aloneSince = guild.members.size() == 1 ? std::optional<uint32_t>(_hour) : std::nullopt;
        bot.guild = index;
        bot.rank = Rank::Initiate;
        bot.joinedAt = _hour;
        bot.joinedPlayed = bot.played;
        bot.judgedPlayed = bot.played;
        ++_row.joins;
        if (!bot.everInGuild)
        {
            bot.everInGuild = true;
            ++_row.firstJoins;
            _row.firstJoinHours += bot.played;
        }
    }

    void Leave(uint32_t slot)
    {
        Bot& bot = _bots[slot];
        Guild& guild = _guilds[bot.guild];
        std::erase(guild.members, slot);
        --guild.levels[bot.level];
        guild.tanks -= bot.tank ? 1 : 0;
        guild.healers -= bot.healer ? 1 : 0;
        for (uint8_t craft : bot.crafts)
            --guild.crafters[craft];
        if (guild.members.size() == 1)
            guild.aloneSince = _hour;
        bot.guild = NONE;
        bot.rank = Rank::Initiate;
        EndIfOver(guild);
    }

    void EndIfOver(Guild& guild)
    {
        uint32_t const members = static_cast<uint32_t>(guild.members.size());
        if (!guild.living || !_rules.guildEnds(members, guild.aloneSince ? (_hour - *guild.aloneSince) * HOUR : 0))
            return;

        if (members > 1)
            Violate("a guild ended with members left");
        guild.living = false;
        ++_row.ended;
        std::vector<uint32_t> const left = guild.members;
        for (uint32_t slot : left)
            Leave(slot);
    }

    bool HandOver(Guild& guild)
    {
        std::optional<uint32_t> const heir = _rules.pickSuccessor(MembersOf(guild), _bots[guild.leader].guid);
        if (!heir)
            return false;

        for (uint32_t slot : guild.members)
            if (_bots[slot].guid == *heir)
            {
                _bots[guild.leader].rank = Rank::Member;
                guild.leader = slot;
                _bots[slot].rank = Rank::Leader;
                ++_row.handovers;
                return true;
            }
        return false;
    }

    // ---- Charters

    uint32_t Living(uint32_t faction) const
    {
        return static_cast<uint32_t>(std::count_if(_guilds.begin(), _guilds.end(), [faction](Guild const& guild)
                                                   { return guild.living && guild.faction == faction; }));
    }

    uint32_t Running(uint32_t faction) const
    {
        return static_cast<uint32_t>(std::count_if(_charters.begin(), _charters.end(), [faction](Charter const& charter)
                                                   { return charter.running && charter.faction == faction; }));
    }

    uint32_t BotsOf(uint32_t faction) const
    {
        return static_cast<uint32_t>(std::count_if(
            _bots.begin(), _bots.end(), [faction](Bot const& bot) { return bot.alive && bot.faction == faction; }));
    }

    uint32_t OpenGuildlessFriends(Bot const& bot, bool truth) const
    {
        return static_cast<uint32_t>(std::count_if(bot.friends.begin(), bot.friends.end(),
                                                   [&](Friend const& entry)
                                                   {
                                                       Bot const& other = _bots[entry.slot];
                                                       return other.guild == NONE &&
                                                              !(truth ? other.reserved : other.reservedByRule);
                                                   }));
    }

    FounderFacts FounderOf(uint32_t slot) const
    {
        Bot const& bot = _bots[slot];
        FounderFacts facts;
        facts.guid = bot.guid;
        facts.wish = bot.wish;
        facts.openGuildlessFriends = OpenGuildlessFriends(bot, false);
        facts.copper = bot.level >= MONEY_LEVEL ? FOUNDER_COPPER : 0;
        facts.sinceLapsedCharter = bot.lapsedAt ? (_hour - *bot.lapsedAt) * HOUR : NEVER;
        facts.open = !bot.reservedByRule;
        facts.inGuild = bot.guild != NONE;
        facts.promised = bot.charter != NONE;
        return facts;
    }

    void StartCharters()
    {
        for (uint32_t faction = 0; faction < 2; ++faction)
        {
            uint32_t const truePlaces = BotsOf(faction) / _world.botsPerGuild;
            uint32_t const places = _rules.places(BotsOf(faction), _world.botsPerGuild);
            uint32_t free = _rules.freePlaces(places, Living(faction), Running(faction));
            if (!free)
                continue;

            std::vector<std::pair<FounderFacts, uint32_t>> wishing;
            for (uint32_t slot = 0; slot < _bots.size(); ++slot)
            {
                Bot const& bot = _bots[slot];
                if (!bot.alive || bot.faction != faction || Away(bot))
                    continue;

                FounderFacts const facts = FounderOf(slot);
                if (_rules.mayFound(facts, CHARTER_LIFE))
                    wishing.push_back({facts, slot});
            }
            std::sort(wishing.begin(), wishing.end(),
                      [this](auto const& a, auto const& b) { return _rules.asksSooner(a.first, b.first); });
            for (std::size_t i = 0; i < wishing.size() && free; ++i, --free)
            {
                uint32_t const slot = wishing[i].second;
                Bot& bot = _bots[slot];
                if (bot.reserved || bot.guild != NONE || bot.charter != NONE || bot.level < MONEY_LEVEL ||
                    OpenGuildlessFriends(bot, true) < 2)
                    Violate("a charter by a bot that may not found");
                for (std::size_t j = i + 1; j < wishing.size(); ++j)
                    if (wishing[j].first.wish > wishing[i].first.wish)
                        Violate("a stronger wish was left waiting");

                _charters.push_back({true, slot, faction, _hour, {}});
                bot.charter = static_cast<int>(_charters.size()) - 1;
                if (Living(faction) + Running(faction) > truePlaces)
                    Violate("more guilds and charters than places");
            }
        }
    }

    void EndCharter(Charter& charter)
    {
        charter.running = false;
        _bots[charter.founder].charter = NONE;
        for (uint32_t slot : charter.signers)
            _bots[slot].charter = NONE;
    }

    // The guild a charter would be, as a signer sees it
    void Offer(Charter& charter, int index, uint32_t slot)
    {
        Bot& bot = _bots[slot];
        if (slot == charter.founder || !bot.alive || Away(bot))
            return;

        GuildFacts guild;
        guild.aim = _rules.aimOf(_bots[charter.founder].traits);
        CandidateFacts candidate;
        candidate.aimFit = bot.fits[static_cast<std::size_t>(guild.aim)];
        auto const count = [&](uint32_t member)
        {
            ++guild.members;
            guild.membersNear += LevelsNear(_bots[member].level, bot.level) ? 1 : 0;
            candidate.friendsInside += std::any_of(bot.friends.begin(), bot.friends.end(),
                                                   [member](Friend const& entry) { return entry.slot == member; })
                                           ? 1
                                           : 0;
        };
        count(charter.founder);
        for (uint32_t member : charter.signers)
            count(member);

        if (!_rules.signs(bot.faction == charter.faction, !bot.reservedByRule, bot.guild != NONE, bot.charter != NONE,
                          _rules.worthToBot(guild, candidate)))
            return;

        if (bot.reserved || bot.faction != charter.faction || bot.guild != NONE || bot.charter != NONE)
            Violate("a signature by a bot that may not sign");
        charter.signers.push_back(slot);
        bot.charter = index;
    }

    void RunCharters()
    {
        for (std::size_t i = 0; i < _charters.size(); ++i)
        {
            Charter& charter = _charters[i];
            if (!charter.running)
                continue;

            Bot& founder = _bots[charter.founder];
            if (!Away(founder))
            {
                for (Friend const& entry : founder.friends)
                    if (charter.signers.size() < SIGNATURES && Uniform() < FRIEND_IN_REACH)
                        Offer(charter, static_cast<int>(i), entry.slot);
                for (uint32_t met = 0; met < TOWN_BOTS && charter.signers.size() < SIGNATURES; ++met)
                    if (std::optional<uint32_t> const slot = SomeNear(charter.faction, founder.level))
                        Offer(charter, static_cast<int>(i), *slot);
            }

            CharterState const state = _rules.judgeCharter(static_cast<uint32_t>(charter.signers.size()), SIGNATURES,
                                                           (_hour - charter.since) * HOUR, CHARTER_LIFE);
            if (state == CharterState::Lapsed)
            {
                founder.lapsedAt = _hour;
                ++_row.lapsed;
                EndCharter(charter);
            }
            else if (state == CharterState::Full)
            {
                EndCharter(charter);
                Guild guild;
                guild.id = static_cast<uint32_t>(_guilds.size()) + 1;
                guild.living = true;
                guild.faction = charter.faction;
                guild.aim = _rules.aimOf(founder.traits);
                guild.leader = charter.founder;
                _guilds.push_back(std::move(guild));
                int const index = static_cast<int>(_guilds.size()) - 1;
                Join(charter.founder, index);
                founder.rank = Rank::Leader;
                for (uint32_t slot : charter.signers)
                    Join(slot, index);
                ++_row.founded;
            }
        }
    }

    // ---- Inviting and changing

    void Invites()
    {
        for (std::size_t i = 0; i < _guilds.size(); ++i)
        {
            if (!_guilds[i].living)
                continue;

            std::vector<uint32_t> inviters;
            for (uint32_t slot : _guilds[i].members)
                if (_rules.mayInvite(_bots[slot].rank) && !Away(_bots[slot]))
                    inviters.push_back(slot);
            for (uint32_t invite = 0; invite < INVITES_AN_HOUR && !inviters.empty(); ++invite)
                Invite(static_cast<int>(i), inviters[Below(static_cast<uint32_t>(inviters.size()))]);
        }
    }

    void Invite(int index, uint32_t inviterSlot)
    {
        Guild& guild = _guilds[index];
        Bot const& inviter = _bots[inviterSlot];
        std::vector<InviteCandidate> candidates;
        std::vector<uint32_t> slots;
        auto const consider = [&](uint32_t slot, InviteSource source)
        {
            Bot const& bot = _bots[slot];
            if (!bot.alive || Away(bot) || slot == inviterSlot)
                return;

            AskFacts facts;
            facts.inviter = inviter.rank;
            facts.sameFaction = bot.faction == guild.faction;
            facts.open = !bot.reservedByRule;
            facts.inGuild = bot.guild != NONE;
            facts.promised = bot.charter != NONE;
            auto const refusal = guild.refusals.find(bot.guid);
            facts.sinceRefusal = refusal == guild.refusals.end() ? NEVER : (_hour - refusal->second) * HOUR;
            if (_rules.mayAsk(facts) != AskVerdict::Ask)
                return;

            candidates.push_back(
                {bot.guid, source, _rules.worthToGuild(FactsOf(guild, bot), CandidateOf(guild, index, bot))});
            slots.push_back(slot);
        };
        for (Friend const& entry : inviter.friends)
            consider(entry.slot, InviteSource::Friend);
        for (Known const& known : inviter.known)
            if (known.guid && _bots[known.slot].guid == known.guid)
                consider(known.slot, InviteSource::GroupedWith);
        for (uint32_t i = 0; i < ZONE_BOTS; ++i)
        {
            // A zone holds bots of about one level; now and then a bot of any level passes through, of either faction
            if (Below(4))
            {
                if (std::optional<uint32_t> const slot = SomeNear(guild.faction, inviter.level))
                    consider(*slot, InviteSource::Zone);
            }
            else
                consider(Below(static_cast<uint32_t>(_bots.size())), InviteSource::Zone);
        }

        std::optional<std::size_t> const pick = _rules.pickInvite(candidates);
        if (!pick)
            return;

        uint32_t const slot = slots[*pick];
        Bot& bot = _bots[slot];
        if (auto const refusal = guild.refusals.find(bot.guid);
            refusal != guild.refusals.end() && _hour - refusal->second < 7 * 24)
            Violate("a bot was asked again within the week");
        if (BotWants(_rules.worthToBot(FactsOf(guild, bot), CandidateOf(guild, index, bot))))
            Join(slot, index);
        else
            guild.refusals[bot.guid] = _hour;
    }

    void Changes()
    {
        for (uint32_t slot = 0; slot < _bots.size(); ++slot)
        {
            Bot& bot = _bots[slot];
            if (!bot.alive || bot.guild == NONE || Away(bot) || bot.played - bot.judgedPlayed < 10)
                continue;

            // Its friends' guilds, and some raiding guild of its faction it heard of
            std::vector<int> offers;
            for (Friend const& entry : bot.friends)
            {
                int const guild = _bots[entry.slot].guild;
                if (guild != NONE && guild != bot.guild &&
                    std::find(offers.begin(), offers.end(), guild) == offers.end())
                    offers.push_back(guild);
            }
            for (int attempt = 0; attempt < 4; ++attempt)
            {
                int const guild = static_cast<int>(Below(static_cast<uint32_t>(_guilds.size())));
                if (_guilds[guild].living && _guilds[guild].aim == Aim::Raiding && guild != bot.guild &&
                    _guilds[guild].faction == bot.faction)
                {
                    offers.push_back(guild);
                    break;
                }
            }

            std::stable_sort(offers.begin(), offers.end(),
                             [&](int a, int b) { return FriendsIn(bot, a) > FriendsIn(bot, b); });
            uint32_t const judged = bot.judgedPlayed;
            bot.judgedPlayed = bot.played;
            for (int index : offers)
                if (Consider(slot, index, judged))
                    break;
        }
    }

    bool Consider(uint32_t slot, int index, uint32_t judged)
    {
        Bot& bot = _bots[slot];
        Guild& here = _guilds[bot.guild];
        Guild const& there = _guilds[index];
        CandidateFacts const candidate = CandidateOf(there, index, bot);
        GuildFacts const guild = FactsOf(there, bot);
        ChangeFacts facts;
        facts.sinceJudged = (bot.played - judged) * HOUR;
        facts.sinceJoined = (bot.played - bot.joinedPlayed) * HOUR;
        facts.loyalty = TraitRules::Unit(bot.traits, Trait::Loyalty);
        facts.drive = candidate.drive;
        facts.nearCap = NearCap(bot.level, CAP);
        facts.friendsHere = FriendsIn(bot, bot.guild);
        facts.friendsThere = candidate.friendsInside;
        facts.aimHere = here.aim;
        facts.aimThere = there.aim;
        facts.worthThereToGuild = _rules.worthToGuild(guild, candidate);
        facts.worthThereToBot = _rules.worthToBot(guild, candidate);
        Change const change = _rules.judgeChange(facts);
        if (change == Change::Stay)
            return false;

        if (_rules.mustHandOver(bot.rank, static_cast<uint32_t>(here.members.size())) && !HandOver(here))
            return false;

        if (!GuildWants(facts.worthThereToGuild))
            Violate("a change without the new guild's yes");
        if (bot.played - bot.joinedPlayed < 10 || (bot.changedPlayed && bot.played - *bot.changedPlayed < 10))
            Violate("a change within ten played hours of the last");
        Leave(slot);
        Join(slot, index);
        bot.changedPlayed = bot.played;
        ++(change == Change::ForRaiding ? _row.changesRaiding : _row.changesFriends);
        return true;
    }

    // ---- The stream, the day, the audit

    bool AtCap(Bot const& bot) const { return bot.alive && bot.level == CAP; }

    // The faction of the new bot is free, as the level 1 stream's
    void Stream()
    {
        if (_created < _bots.size())
        {
            for (uint32_t i = 0; i < _world.fillPerHour && _created < _bots.size(); ++i)
                Create(_created++);
            return;
        }

        std::vector<uint32_t> replaceable;
        for (uint32_t slot = 0; slot < _bots.size(); ++slot)
            if (AtCap(_bots[slot]) &&
                (_bots[slot].guild == NONE || !_rules.kept(_guilds[_bots[slot].guild].aim, _bots[slot].rank)))
                replaceable.push_back(slot);

        for (uint32_t i = 0; i < _world.streamPerHour; ++i)
        {
            if (replaceable.empty())
            {
                ++_row.unreplaced;
                continue;
            }
            uint32_t const pick = Below(static_cast<uint32_t>(replaceable.size()));
            uint32_t const slot = replaceable[pick];
            replaceable[pick] = replaceable.back();
            replaceable.pop_back();
            Bot const& bot = _bots[slot];
            if (bot.guild != NONE && (_guilds[bot.guild].aim == Aim::Raiding || _guilds[bot.guild].leader == slot))
            {
                // An earlier pick of this hour can have made it a leader
                if (_rules.kept(_guilds[bot.guild].aim, bot.rank))
                    continue;
                Violate("a leader or a raiding guild's member was replaced");
            }
            Delete(slot);
            Create(slot);
            ++_row.replaced;
        }
    }

    void Daily()
    {
        for (Guild& guild : _guilds)
        {
            if (!guild.living)
                continue;

            EndIfOver(guild);
            if (!guild.living || guild.members.empty())
                continue;

            Bot const& leader = _bots[guild.leader];
            if (_rules.leaderGone(Away(leader) ? (_hour - leader.awaySince) * HOUR : 0))
                HandOver(guild);
            if (Bot const& stays = _bots[guild.leader]; Away(stays) && _hour - stays.awaySince > 15 * 24)
                for (uint32_t slot : guild.members)
                    if (slot != guild.leader && !Away(_bots[slot]))
                    {
                        Violate("a leader away for long still leads");
                        break;
                    }
            std::vector<Rank> const ranks = _rules.assignRanks(MembersOf(guild), _bots[guild.leader].guid);
            for (std::size_t i = 0; i < ranks.size(); ++i)
                _bots[guild.members[i]].rank = ranks[i];
            if (static_cast<std::size_t>(std::count(ranks.begin(), ranks.end(), Rank::Officer)) * 8 > ranks.size())
                Violate("more officers than one in eight");
            std::erase_if(guild.refusals, [this](auto const& entry) { return _hour - entry.second >= 7 * 24; });
        }

        // Friends that no longer level together drift apart
        for (uint32_t slot = 0; slot < _bots.size(); ++slot)
        {
            Bot& bot = _bots[slot];
            for (std::size_t i = 0; i < bot.friends.size();)
            {
                Friend& entry = bot.friends[i];
                Bot const& other = _bots[entry.slot];
                if (!Away(bot) && !Away(other) && LevelsNear(bot.level, other.level))
                    entry.met = _hour;
                if (_hour - entry.met >= FADE_HOURS)
                {
                    Unfriend(entry.slot, slot);
                    bot.friends.erase(bot.friends.begin() + static_cast<std::ptrdiff_t>(i));
                }
                else
                    ++i;
            }
            if (bot.alive && bot.played < 50 && _hour <= 72)
            {
                _friendSum[bot.played / 5] += bot.friends.size();
                ++_friendBots[bot.played / 5];
            }
        }
    }

    // Every guild is asked every hour, also while its meeting stands
    void Meetings()
    {
        uint32_t const now = _hour * HOUR;
        for (Guild& guild : _guilds)
        {
            if (!guild.living)
                continue;

            std::vector<uint32_t> levels;
            std::array<uint32_t, CAP + 1> active{};
            for (uint32_t slot : guild.members)
                if (Bot const& bot = _bots[slot]; !Away(bot) || _hour - bot.awaySince < 3 * 24)
                {
                    levels.push_back(bot.level);
                    ++active[bot.level];
                }
            uint32_t fullest = 0;
            for (std::size_t lowest = 0; lowest + 5 < active.size(); ++lowest)
                fullest =
                    std::max(fullest, std::accumulate(active.begin() + static_cast<std::ptrdiff_t>(lowest),
                                                      active.begin() + static_cast<std::ptrdiff_t>(lowest) + 6, 0u));

            MeetingFacts facts;
            facts.guild = guild.id;
            facts.aim = guild.aim;
            facts.bandMembers = _rules.fullestBand(levels).members;
            facts.last = guild.meeting;
            facts.now = now;
            std::optional<Meeting> const next = _rules.planMeeting(facts);
            if (!next)
            {
                if (fullest >= 5 && guild.meeting.end <= now)
                    Violate("a guild with enough members plans no meeting");
                continue;
            }

            if (fullest < 5)
                Violate("a meeting with too few members of one level band");
            if (next->start < guild.meeting.end || next->start < now)
                Violate("a meeting before the last one's end");
            if (next->end <= next->start || next->end > now + 2 * DAY)
                Violate("a meeting without its end");
            guild.meeting = *next;
            ++_row.meetings[static_cast<std::size_t>(guild.aim)];
            _row.meetingBands[static_cast<std::size_t>(guild.aim)] += fullest;
        }
    }

    void Audit()
    {
        std::vector<uint8_t> seen(_bots.size(), 0);
        for (std::size_t i = 0; i < _guilds.size(); ++i)
        {
            Guild const& guild = _guilds[i];
            if (!guild.living)
                continue;

            if (guild.members.empty())
            {
                Violate("an empty guild lives on");
                continue;
            }
            _row.memberHours += guild.members.size();
            if (guild.members.size() == 1 && guild.aloneSince && _hour - *guild.aloneSince > 8 * 24)
                Violate("a leader alone for more than a charter's life");
            uint32_t leaders = 0;
            for (uint32_t slot : guild.members)
            {
                Bot const& bot = _bots[slot];
                if (seen[slot]++ || bot.guild != static_cast<int>(i))
                    Violate("a bot in two guilds");
                if (bot.reserved)
                    Violate("a reserved bot in a guild");
                if (bot.faction != guild.faction)
                    Violate("a guild of two factions");
                leaders += bot.rank == Rank::Leader ? 1 : 0;
            }
            if (leaders != 1 || _bots[guild.leader].guild != static_cast<int>(i) ||
                _bots[guild.leader].rank != Rank::Leader)
                Violate("a guild without its one leader");
        }
        for (Charter const& charter : _charters)
            if (charter.running && _hour - charter.since > 7 * 24)
                Violate("a charter outlived its life");
        for (Bot const& bot : _bots)
            if (bot.alive && bot.charter != NONE && (!_charters[bot.charter].running || bot.guild != NONE))
                Violate("a bot bound to an ended charter");
    }

    void CloseRow()
    {
        Row& row = _row;
        row.day = _hour / 24;
        for (uint32_t faction = 0; faction < 2; ++faction)
        {
            row.places += Places(BotsOf(faction), _world.botsPerGuild);
            row.guilds += Living(faction);
            row.charters += Running(faction);
        }
        for (Guild const& guild : _guilds)
            if (guild.living)
            {
                std::size_t const aim = static_cast<std::size_t>(guild.aim);
                uint32_t const members = static_cast<uint32_t>(guild.members.size());
                row.aimSmallest[aim] = row.aims[aim] ? std::min(row.aimSmallest[aim], members) : members;
                row.aimLargest[aim] = std::max(row.aimLargest[aim], members);
                row.aimMembers[aim] += members;
                row.aimTargets[aim] += TargetOf(guild);
                ++row.aims[aim];
            }
        for (Bot const& bot : _bots)
        {
            if (!bot.alive)
                continue;

            ++row.bots;
            std::size_t const band = bot.level < 10 ? 0 : bot.level < 30 ? 1 : bot.level < CAP ? 2 : 3;
            if (bot.reserved)
                ++row.reserved;
            else
            {
                ++row.openBands[band];
                if (bot.guild == NONE)
                {
                    ++row.openGuildless;
                    ++row.openGuildlessBands[band];
                }
            }
            if (AtCap(bot))
            {
                if (bot.guild != NONE && _guilds[bot.guild].aim == Aim::Raiding)
                    ++row.capRaiding;
                else if (bot.guild != NONE && bot.rank == Rank::Leader)
                    ++row.capLeaders;
                else
                    ++row.capReplaceable;
            }
        }
        _rows.push_back(row);
        _row = Row();
    }

    World _world;
    Rules _rules;
    uint64_t _random;
    uint32_t _hour = 0;
    uint32_t _lastGuid = 0;
    uint32_t _created = 0;  // slots filled
    std::vector<Bot> _bots;
    std::vector<Guild> _guilds;
    std::vector<Charter> _charters;
    std::array<std::vector<uint32_t>, 2> _byLevel;
    std::array<std::array<uint32_t, CAP + 2>, 2> _firstOfLevel{};
    std::array<uint64_t, 10> _friendSum{};
    std::array<uint64_t, 10> _friendBots{};
    std::unordered_map<std::string, uint32_t> _violations;
    Row _row;
    std::vector<Row> _rows;
};

// ---- The aims' scales

void AimScales()
{
    std::array<double, AIM_COUNT> sum{};
    std::array<double, AIM_COUNT> squares{};
    std::array<double, AIM_COUNT> products{};
    std::array<uint32_t, AIM_COUNT> aims{};
    double wishes = 0.0;
    double wishSquares = 0.0;
    uint32_t wishing = 0;
    uint32_t const bots = 60000;
    for (uint32_t guid = 1; guid <= bots; ++guid)
    {
        uint64_t state = guid;
        std::array<uint8_t, 5> const& races = guid % 2 ? HORDE : ALLIANCE;
        uint8_t const race = races[TraitRules::NextRandom(state) % 5];
        BotTraits const traits = TraitRules::Roll(guid, 1, race, CLASSES[TraitRules::NextRandom(state) % 9]);
        double const wish = Wish(traits);
        if (wish < WISH_BAR)
            continue;

        ++wishing;
        wishes += wish;
        wishSquares += wish * wish;
        ++aims[static_cast<std::size_t>(AimOf(traits))];
        for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
        {
            double const score = RawAimScore(traits, static_cast<Aim>(aim));
            sum[aim] += score;
            squares[aim] += score * score;
            products[aim] += score * wish;
        }
    }
    double const meanWish = wishes / wishing;
    double const wishVariance = wishSquares / wishing - meanWish * meanWish;
    std::cout << "Wishing to found: " << 100.0 * wishing / bots << " % of the bots. Their aims (questing, raiding,"
              << " professions, social):\n";
    for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
    {
        AimScale const& scale = AIM_SCALES[aim];
        double const mean = sum[aim] / wishing;
        double const perWish = (products[aim] / wishing - mean * meanWish) / wishVariance;
        double const base = mean - perWish * meanWish;
        double const spread = std::sqrt(squares[aim] / wishing - mean * mean - perWish * perWish * wishVariance);
        std::cout << "  base " << base << ", per wish " << perWish << ", spread " << spread << ", chosen by "
                  << 100.0 * aims[aim] / wishing << " %\n";
        Check(std::fabs(base - scale.base) < 0.03 && std::fabs(perWish - scale.perWish) < 0.06 &&
                  std::fabs(spread - scale.spread) < 0.03,
              "the aim's scale is the wishing bots'");
        Check(aims[aim] * 100 > wishing * 15, "every aim is chosen by some founders");
    }
}

// ---- Random populations and the controls

std::string Describe(std::unordered_map<std::string, uint32_t> const& violations)
{
    std::string text;
    for (auto const& [what, count] : violations)
        text += (text.empty() ? "" : "; ") + what + " x" + std::to_string(count);
    return text;
}

// The share of all bots that would come, by the way there
void Attenders()
{
    std::array<uint32_t, 4> come{};
    std::array<double, 4> const ways = {0.0, 5.0, 10.0, 15.0};
    uint32_t const bots = 60000;
    for (uint32_t guid = 1; guid <= bots; ++guid)
    {
        uint64_t state = guid;
        uint8_t const race = (guid % 2 ? HORDE : ALLIANCE)[TraitRules::NextRandom(state) % 5];
        BotTraits const traits = TraitRules::Roll(guid, 1, race, CLASSES[TraitRules::NextRandom(state) % 9]);
        for (std::size_t i = 0; i < ways.size(); ++i)
            come[i] += IsInclined(Unit(traits, Trait::Sociability), Unit(traits, Trait::Loyalty), ways[i]);
    }
    std::cout << "\nOf all bots inclined to come to a meeting:";
    for (std::size_t i = 0; i < ways.size(); ++i)
        std::cout << " " << 100.0 * come[i] / bots << " % from " << ways[i] << " min;";
    std::cout << "\n";
    Check(come[0] * 10 >= bots * 7 && come[3] * 10 >= bots * 3 && come[3] < come[0],
          "attend: most come from next door, a good part from the farthest");
}

void RandomWorlds()
{
    uint64_t state = 0xB07;
    for (uint32_t run = 0; run < 12; ++run)
    {
        World world;
        world.seed = 100 + run;
        world.bots = 200 + static_cast<uint32_t>(TraitRules::NextRandom(state) % 800);
        world.fillPerHour = world.bots / 40;
        world.days = 25;
        world.botsPerGuild = 15 + static_cast<uint32_t>(TraitRules::NextRandom(state) % 70);
        world.reservedPercent = static_cast<uint32_t>(TraitRules::NextRandom(state) % 70);
        world.streamPerHour = static_cast<uint32_t>(TraitRules::NextRandom(state) % 15);
        world.awayADay = 0.05 * TraitRules::Uniform(state);
        world.shrinkDay = run % 3 == 2 ? 10 : 0;
        Simulation simulation(world, Rules());
        simulation.Run();
        Check(simulation.Violations().empty(),
              "random world " + std::to_string(run) + ": " + Describe(simulation.Violations()));
    }
}

using Draw = std::optional<std::size_t> (*)(std::vector<PoolName> const&, NameTaste const&, uint32_t,
                                            std::set<std::string> const&);

std::optional<std::size_t> SoundDraw(std::vector<PoolName> const& pool, NameTaste const& founder, uint32_t roll,
                                     std::set<std::string> const& taken)
{
    return DrawName(pool, founder, roll, [&](std::string const& name) { return !taken.count(name); });
}

// What a draw does wrong over random pools, each used up name by name
std::string DrawFault(Draw draw)
{
    uint64_t state = 0x6A3E;
    auto const below = [&](uint32_t n) { return static_cast<uint32_t>(TraitRules::NextRandom(state) % n); };
    for (uint32_t run = 0; run < 300; ++run)
    {
        std::vector<PoolName> pool;
        uint32_t const size = below(60);
        for (uint32_t i = 0; i < size; ++i)
        {
            std::string_view const side = below(3) ? SIDE_WORDS[below(2)] : "";
            std::string_view const aim = below(3) ? AIM_WORDS[below(AIM_COUNT)] : "";
            std::string_view const tone = below(3) ? TONE_WORDS[below(2)] : "";
            pool.push_back(*ReadPoolName("n" + std::to_string(i), side, aim, tone));
        }

        NameTaste founder;
        founder.side = below(2);
        if (below(8))
        {
            founder.aim = static_cast<Aim>(below(AIM_COUNT));
            founder.tone = static_cast<Tone>(below(2));
        }

        auto const anyone = [](PoolName const& n) { return !n.side && !n.aim && !n.tone; };
        auto const suits = [&](PoolName const& n)
        {
            return !anyone(n) && (!n.side || *n.side == founder.side) && (!n.aim || n.aim == founder.aim) &&
                   (!n.tone || n.tone == founder.tone);
        };
        std::set<std::string> taken;
        while (true)
        {
            bool own = false;
            bool any = false;
            for (PoolName const& entry : pool)
                if (!taken.count(entry.name))
                {
                    own = own || suits(entry);
                    any = any || anyone(entry);
                }

            std::optional<std::size_t> const drawn = draw(pool, founder, below(1000), taken);
            if (!drawn)
            {
                if (own || any)
                    return "no name while one is free";
                break;
            }

            PoolName const& name = pool[*drawn];
            if (taken.count(name.name))
                return "a taken name";
            if (name.side && *name.side != founder.side)
                return "a name of the other side";
            if (own ? !suits(name) : !anyone(name))
                return "a name of the wrong tier";
            taken.insert(name.name);
        }
    }
    return {};
}

void NameDraws()
{
    std::string const fault = DrawFault(SoundDraw);
    Check(fault.empty(), "the name draw: " + fault);
    Check(!ReadPoolName("x", "neutral", "", "") && !ReadPoolName("x", "", "fishing", "") &&
              !ReadPoolName("x", "", "", "grim"),
          "a row with an unknown word is no name");

    // Controls: a draw that takes any free name, and one that gives a taken name
    Check(!DrawFault(
               [](std::vector<PoolName> const& pool, NameTaste const&, uint32_t roll,
                  std::set<std::string> const& taken) -> std::optional<std::size_t>
               {
                   for (std::size_t i = 0; i < pool.size(); ++i)
                       if (!taken.count(pool[(roll + i) % pool.size()].name))
                           return (roll + i) % pool.size();
                   return std::nullopt;
               })
               .empty(),
          "control: a draw blind to the founder is caught");
    Check(!DrawFault([](std::vector<PoolName> const& pool, NameTaste const& founder, uint32_t roll,
                        std::set<std::string> const&)
                     { return DrawName(pool, founder, roll, [](std::string const&) { return true; }); })
               .empty(),
          "control: a draw that gives a taken name is caught");
}

struct Control
{
    char const* name;
    void (*breaks)(Rules&);
    bool livesOut;  // the simulated world must notice it too, not only a case
};

constexpr Control CONTROLS[] = {
    {"nobody is reserved", [](Rules& r) { r.isReserved = [](uint32_t, uint32_t) { return false; }; }, true},
    {"two places too many",
     [](Rules& r) { r.places = [](uint32_t bots, uint32_t per) { return Places(bots, per) + 2; }; }, true},
    {"charters hold no place", [](Rules& r)
     { r.freePlaces = [](uint32_t places, uint32_t living, uint32_t) { return FreePlaces(places, living, 0); }; },
     true},
    {"no sociability in the wish",
     [](Rules& r) { r.wish = [](BotTraits const& traits) { return TraitRules::Unit(traits, Trait::Drive); }; }, false},
    {"founders without friends",
     [](Rules& r)
     {
         r.mayFound = [](FounderFacts const& facts, uint32_t life)
         {
             FounderFacts friendly = facts;
             friendly.openGuildlessFriends = 5;
             return MayFound(friendly, life);
         };
     },
     true},
    {"the weakest wish first", [](Rules& r)
     { r.asksSooner = [](FounderFacts const& a, FounderFacts const& b) { return AsksSooner(b, a); }; }, true},
    {"charters without end",
     [](Rules& r)
     {
         r.judgeCharter = [](uint32_t signatures, uint32_t needed, uint32_t, uint32_t life)
         { return JudgeCharter(signatures, needed, 0, life); };
         // Nobody signs, so every charter runs to its end
         r.signs = [](bool, bool, bool, bool, float) { return false; };
     },
     true},
    {"full charters without end",
     [](Rules& r)
     {
         r.judgeCharter = [](uint32_t signatures, uint32_t needed, uint32_t age, uint32_t life)
         { return signatures >= needed ? CharterState::Full : JudgeCharter(signatures, needed, age, life); };
     },
     false},
    {"reserved bots sign",
     [](Rules& r)
     {
         r.signs = [](bool faction, bool, bool guild, bool promised, float worth)
         { return Signs(faction, true, guild, promised, worth); };
     },
     true},
    {"one aim for all", [](Rules& r) { r.aimOf = [](BotTraits const&) { return Aim::Social; }; }, false},
    {"one target for all", [](Rules& r) { r.target = [](Aim, uint32_t, uint32_t, uint32_t, uint32_t) { return 25u; }; },
     false},
    {"no cost above the target",
     [](Rules& r)
     {
         r.worthToGuild = [](GuildFacts const& guild, CandidateFacts const& bot)
         {
             GuildFacts endless = guild;
             endless.target = guild.members + 1;
             return WorthToGuild(endless, bot);
         };
     },
     true},
    {"friends count nothing to the bot",
     [](Rules& r)
     {
         r.worthToBot = [](GuildFacts const& guild, CandidateFacts const& bot)
         {
             CandidateFacts alone = bot;
             alone.friendsInside = 0;
             return WorthToBot(guild, alone);
         };
     },
     false},
    {"everyone invites", [](Rules& r) { r.mayInvite = [](Rank) { return true; }; }, false},
    {"the other faction is asked",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.sameFaction = true;
             return MayAsk(f);
         };
     },
     true},
    {"reserved bots are asked",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.open = true;
             return MayAsk(f);
         };
     },
     true},
    {"guild members are asked",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.inGuild = false;
             return MayAsk(f);
         };
     },
     true},
    {"signers are asked",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.promised = false;
             return MayAsk(f);
         };
     },
     true},
    {"refusals are forgotten",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.sinceRefusal = NEVER;
             return MayAsk(f);
         };
     },
     true},
    {"two invites at a time",
     [](Rules& r)
     {
         r.mayAsk = [](AskFacts const& facts)
         {
             AskFacts f = facts;
             f.invitePending = false;
             return MayAsk(f);
         };
     },
     false},
    {"strangers are asked first",
     [](Rules& r)
     {
         r.pickInvite = [](std::vector<InviteCandidate> const& candidates)
         { return candidates.empty() ? std::nullopt : std::optional<std::size_t>(candidates.size() - 1); };
     },
     false},
    {"changes at any time",
     [](Rules& r)
     {
         r.judgeChange = [](ChangeFacts const& facts)
         {
             ChangeFacts f = facts;
             f.sinceJudged = f.sinceJoined = CHANGE_SPAN;
             return JudgeChange(f);
         };
     },
     false},
    {"changes without a yes",
     [](Rules& r)
     {
         r.judgeChange = [](ChangeFacts const& facts)
         {
             ChangeFacts f = facts;
             f.worthThereToGuild = 1.0f;
             return JudgeChange(f);
         };
     },
     false},
    {"loyalty holds nobody",
     [](Rules& r)
     {
         r.judgeChange = [](ChangeFacts const& facts)
         {
             ChangeFacts f = facts;
             f.loyalty = 0.0f;
             return JudgeChange(f);
         };
     },
     false},
    {"leaders just leave", [](Rules& r) { r.mustHandOver = [](Rank, uint32_t) { return false; }; }, true},
    {"officers without a limit",
     [](Rules& r)
     {
         r.assignRanks = [](std::vector<MemberFacts> const& members, uint32_t leader)
         {
             std::vector<Rank> ranks = AssignRanks(members, leader);
             std::replace(ranks.begin(), ranks.end(), Rank::Member, Rank::Officer);
             return ranks;
         };
     },
     true},
    {"the first member inherits",
     [](Rules& r)
     {
         r.pickSuccessor = [](std::vector<MemberFacts> const& members, uint32_t)
         { return members.empty() ? std::nullopt : std::optional<uint32_t>(members.front().guid); };
     },
     true},
    {"leaders never go", [](Rules& r) { r.leaderGone = [](uint32_t) { return false; }; }, true},
    {"guilds never end", [](Rules& r) { r.guildEnds = [](uint32_t, uint32_t) { return false; }; }, true},
    {"guilds of a few end", [](Rules& r) { r.guildEnds = [](uint32_t members, uint32_t) { return members < 12; }; },
     true},
    {"nobody is kept at the cap", [](Rules& r) { r.kept = [](Aim, Rank) { return false; }; }, true},
    {"the time down counts", [](Rules& r)
     { r.sinceLook = [](uint32_t last, uint32_t now) { return last ? SinceLook(last, now) : 30 * DAY; }; }, false},
    {"back online the absence goes on", [](Rules& r)
     { r.countSpan = [](RunningSpan span, uint32_t elapsed, bool) { return CountSpan(span, elapsed, true); }; }, false},
    {"spans are not written", [](Rules& r) { r.isStoreDue = [](RunningSpan const&) { return false; }; }, false},
    {"all levels are one band",
     [](Rules& r)
     {
         r.fullestBand = [](std::vector<uint32_t> levels)
         { return LevelBand{1, static_cast<uint32_t>(levels.size())}; };
     },
     true},
    {"four are enough to meet",
     [](Rules& r)
     {
         r.planMeeting = [](MeetingFacts const& facts)
         {
             MeetingFacts f = facts;
             ++f.bandMembers;
             return PlanMeeting(f);
         };
     },
     true},
    {"meetings over each other",
     [](Rules& r)
     {
         r.planMeeting = [](MeetingFacts const& facts)
         {
             MeetingFacts f = facts;
             f.last = {};
             return PlanMeeting(f);
         };
     },
     true},
    {"meetings without an end",
     [](Rules& r)
     {
         r.planMeeting = [](MeetingFacts const& facts)
         {
             std::optional<Meeting> meeting = PlanMeeting(facts);
             if (meeting)
                 meeting->end = NEVER;
             return meeting;
         };
     },
     true},
    {"everyone meets as raiders do",
     [](Rules& r)
     {
         r.planMeeting = [](MeetingFacts const& facts)
         {
             MeetingFacts f = facts;
             f.aim = Aim::Raiding;
             return PlanMeeting(f);
         };
     },
     false},
    {"an old notice stays",
     [](Rules& r)
     {
         r.judgeNotice = [](Meeting const& meeting, uint32_t now, bool shown)
         { return IsStanding(meeting, now) && !shown ? NoticeStep::Announce : NoticeStep::Keep; };
     },
     false},
    {"a purpose does not hold a member",
     [](Rules& r)
     {
         r.judgeAttendance = [](AttendFacts const& facts)
         {
             AttendFacts f = facts;
             f.purpose = f.grouped = false;
             return JudgeAttendance(f);
         };
     },
     false},
    {"members turn back for being early",
     [](Rules& r)
     {
         r.judgeAttendance = [](AttendFacts const& facts)
         {
             AttendFacts f = facts;
             f.setOut = false;
             return JudgeAttendance(f);
         };
     },
     false},
    {"everyone likes to come",
     [](Rules& r)
     {
         r.judgeAttendance = [](AttendFacts const& facts)
         {
             AttendFacts f = facts;
             f.sociability = f.loyalty = 1.0f;
             return JudgeAttendance(f);
         };
     },
     false},
    {"one party a meeting",
     [](Rules& r)
     {
         r.splitMeeting =
             [](std::vector<Attendee> attendees, std::vector<MeetingDungeon> dungeons, uint32_t guild, uint32_t start)
         {
             MeetingSplit split = SplitMeeting(std::move(attendees), std::move(dungeons), guild, start);
             if (split.parties.size() > 1)
                 split.parties.resize(1);
             return split;
         };
     },
     false},
    {"nobody is too high",
     [](Rules& r)
     {
         r.splitMeeting =
             [](std::vector<Attendee> attendees, std::vector<MeetingDungeon> dungeons, uint32_t guild, uint32_t start)
         {
             for (MeetingDungeon& dungeon : dungeons)
                 dungeon.maxLevel += 5;
             return SplitMeeting(std::move(attendees), std::move(dungeons), guild, start);
         };
     },
     false},
    {"every guild raids",
     [](Rules& r)
     {
         r.pickRaid = [](Aim, std::vector<Raider> const& members, std::vector<MeetingRaid> const& raids)
         { return PickRaid(Aim::Raiding, members, raids); };
     },
     false},
    {"saves do not count",
     [](Rules& r)
     {
         r.pickRaid = [](Aim aim, std::vector<Raider> const& members, std::vector<MeetingRaid> const& raids)
         {
             std::vector<MeetingRaid> unsaved = raids;
             for (MeetingRaid& raid : unsaved)
                 raid.saves.clear();
             return PickRaid(aim, members, unsaved);
         };
     },
     false},
    {"a cleared raid is gone to again",
     [](Rules& r)
     {
         r.pickRaid = [](Aim aim, std::vector<Raider> const& members, std::vector<MeetingRaid> const& raids)
         {
             std::vector<MeetingRaid> begun = raids;
             for (MeetingRaid& raid : begun)
                 for (RaidSave& save : raid.saves)
                     save.cleared = false;
             return PickRaid(aim, members, begun);
         };
     },
     false},
    {"any place will do",
     [](Rules& r)
     {
         r.pickMeetingPlace = [](uint32_t, std::vector<MeetingSpot> const&, std::vector<MeetingPlace> const& places)
         { return places.empty() ? std::nullopt : std::optional<std::size_t>(0); };
     },
     false},
};

void Controls()
{
    // Small and restless, so every rule has work: leaders go away, the shrinking leaves guilds of one
    World world;
    world.seed = 5;
    world.bots = 600;
    world.fillPerHour = 15;
    world.days = 40;
    world.botsPerGuild = 30;
    world.streamPerHour = 8;
    world.awayADay = 0.05;
    world.shrinkDay = 14;
    world.stopAtFirst = true;
    Simulation sound(world, Rules());
    sound.Run();
    Check(sound.Violations().empty(), "the controls' world is sound: " + Describe(sound.Violations()));

    std::cout << "\nControls, each with one rule broken:\n";
    for (Control const& control : CONTROLS)
    {
        Rules rules;
        control.breaks(rules);
        int cases = 0;
        std::vector<std::string> const fails = CaseFails(rules, cases);
        Simulation simulation(world, rules);
        simulation.Run();
        std::string const seen = Describe(simulation.Violations());
        std::cout << "  " << control.name << ": " << fails.size()
                  << " cases, the world: " << (seen.empty() ? "nothing" : seen) << "\n";
        Check(!fails.empty(), std::string("a case refuses: ") + control.name);
        if (control.livesOut)
            Check(!seen.empty(), std::string("the world's invariants refuse: ") + control.name);
    }
}

// ---- The population of the exit

double Percent(uint64_t part, uint64_t whole)
{
    return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0;
}

// `planned`: at the inflow the population is planned for; else only the invariants and friends are checked
void Population(uint32_t bots, uint32_t fillPerHour, uint32_t streamPerHour, uint64_t seed, bool planned, bool print)
{
    World world;
    world.seed = seed;
    world.bots = bots;
    world.fillPerHour = fillPerHour;
    world.streamPerHour = streamPerHour;
    Simulation simulation(world, Rules());
    simulation.Run();
    std::string const name = std::to_string(bots) + " bots, seed " + std::to_string(seed) + ": ";
    Check(simulation.Violations().empty(), name + Describe(simulation.Violations()));

    std::vector<Row> const& rows = simulation.Rows();
    if (print)
    {
        std::cout << "\n"
                  << bots << " bots, one guild per " << world.botsPerGuild << ", " << world.reservedPercent
                  << " % reserved, " << fillPerHour << " new an hour until full, then " << streamPerHour << ", seed "
                  << seed << "\n"
                  << "Guildless = share of all bots; open = open bots without a guild, of the open ones.\n"
                  << " day places guilds charters | guildless reserved open | open by level 1-9 10-29 30-59 cap |"
                  << " changes/member/day friends raiding | joins/day first join after | founded lapsed ended handed\n";
        for (Row const& row : rows)
        {
            double const memberDays = static_cast<double>(row.memberHours) / 24.0;
            std::cout << std::setw(4) << row.day << std::setw(7) << row.places << std::setw(7) << row.guilds
                      << std::setw(9) << row.charters << " |" << std::setw(8)
                      << Percent(row.openGuildless + row.reserved, row.bots) << " %" << std::setw(7)
                      << Percent(row.reserved, row.bots) << " %" << std::setw(6)
                      << Percent(row.openGuildless, row.bots - row.reserved) << " % |   ";
            for (std::size_t band = 0; band < 4; ++band)
                std::cout << std::setw(6) << Percent(row.openGuildlessBands[band], row.openBands[band]) << " %";
            std::cout << " |" << std::setprecision(4) << std::setw(11)
                      << (row.changesFriends + row.changesRaiding) / memberDays << std::setprecision(1) << std::setw(9)
                      << row.changesFriends << std::setw(8) << row.changesRaiding << " |" << std::setw(9)
                      << row.joins / 10.0 << std::setw(8)
                      << (row.firstJoins ? static_cast<double>(row.firstJoinHours) / row.firstJoins : 0.0) << " h |"
                      << std::setw(5) << row.founded << std::setw(6) << row.lapsed << std::setw(6) << row.ended
                      << std::setw(6) << row.handovers << "\n";
        }
        std::cout
            << "Sizes by aim: guilds x mean size (smallest-largest, mean target)\n"
            << " day          questing                  raiding               professions                social\n";
        for (Row const& row : rows)
        {
            std::cout << std::setw(4) << row.day;
            for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
            {
                double const guilds = std::max<uint32_t>(row.aims[aim], 1);
                std::cout << std::setw(5) << row.aims[aim] << " x " << std::setw(4) << row.aimMembers[aim] / guilds
                          << " (" << row.aimSmallest[aim] << "-" << row.aimLargest[aim] << ", "
                          << row.aimTargets[aim] / guilds << ")";
            }
            std::cout << "\n";
        }
        std::cout << "Meetings a guild and week by aim (members of their level bands)\n";
        for (Row const& row : rows)
        {
            std::cout << std::setw(4) << row.day;
            for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
                std::cout << std::setw(8) << row.meetings[aim] * 0.7 / std::max<uint32_t>(row.aims[aim], 1) << " ("
                          << static_cast<double>(row.meetingBands[aim]) / std::max<uint32_t>(row.meetings[aim], 1)
                          << ")";
            std::cout << "\n";
        }
        std::cout << "At the cap: kept as a raiding guild's member, kept as a leader, replaceable now | replaced a day,"
                  << " new bots a day without one to replace\n";
        for (Row const& row : rows)
            std::cout << std::setw(4) << row.day << std::setw(7) << row.capRaiding << std::setw(6) << row.capLeaders
                      << std::setw(6) << row.capReplaceable << " |" << std::setw(8) << row.replaced / 10.0
                      << std::setw(8) << row.unreplaced / 10.0 << "\n";
    }

    std::array<double, 10> const wgu0 = {0.85, 2.75, 4.3, 5.3, 6.3, 7.0, 7.55, 7.65, 7.85, 7.85};
    std::array<double, 10> const friends = simulation.FriendsByHours();
    double off = 0.0;
    for (std::size_t i = 0; i < friends.size(); ++i)
        off = std::max(off, std::fabs(friends[i] - wgu0[i]));
    if (print)
    {
        std::cout << "Friends per bot by played hours (0-5, 5-10, ... 45-50), WGU0's in brackets:";
        for (std::size_t i = 0; i < friends.size(); ++i)
            std::cout << " " << friends[i] << " (" << wgu0[i] << ")";
        std::cout << "\n";
    }
    Check(off < 1.0, name + "friends grow as WGU0 measured");

    // Stable: from the twentieth day on the places are used, every aim lives, the sizes hold and few change
    for (Row const& row : rows)
    {
        if (row.day < 20 || !planned)
            continue;

        std::string const at = name + "day " + std::to_string(row.day) + ": ";
        Check(row.guilds * 10 >= row.places * 9 && row.guilds * 10 <= row.places * 11,
              at + "the places are used, give or take one in ten");
        Check(row.ended * 10 <= row.guilds, at + "at most one guild in ten ends in ten days");
        Check((row.changesFriends + row.changesRaiding) * 24.0 / static_cast<double>(row.memberHours) < 0.05,
              at + "at most one member in twenty changes in a day");
        for (std::size_t aim = 0; aim < AIM_COUNT; ++aim)
            Check(row.aims[aim] > 0, at + "every aim has a guild");
        Check(row.replaced > 0, at + "the stream still finds bots to replace");
    }
}

// What the raiding guilds' protection costs the stream: the same world with only the leaders kept
void WithoutProtection(uint32_t bots, uint32_t fillPerHour, uint32_t streamPerHour)
{
    World world;
    world.bots = bots;
    world.fillPerHour = fillPerHour;
    world.streamPerHour = streamPerHour;
    Rules rules;
    rules.kept = [](Aim, Rank rank) { return rank == Rank::Leader; };
    Simulation simulation(world, rules);
    simulation.Run();
    std::cout << bots << " bots, " << streamPerHour
              << " an hour, raiding members not kept: replaced a day by tens of days:";
    for (Row const& row : simulation.Rows())
        std::cout << " " << row.replaced / 10.0;
    std::cout << "\n";
}

void Leftovers()
{
    std::vector<bool> const bots = {true, true, true};
    Check(DisbandsAtLoad(false, true, bots), "a seeded guild of random bots goes");
    Check(DisbandsAtLoad(false, true, {true}), "a random bot's guild of one goes");
    Check(!DisbandsAtLoad(true, true, bots), "a guild in the book stays");
    Check(!DisbandsAtLoad(false, false, bots), "a guild led by a person stays");
    Check(!DisbandsAtLoad(false, true, {true, false, true}), "a bot-led guild with a person in it stays");
    Check(!DisbandsAtLoad(false, true, {false}), "a guild whose only member is no random bot stays");
    Check(!DisbandsAtLoad(false, false, {false, false}), "a guild of persons stays");
}
}  // namespace

int main()
{
    std::cout << std::fixed << std::setprecision(2);
    int cases = 0;
    std::vector<std::string> const fails = CaseFails(Rules(), cases);
    passed += cases - static_cast<int>(fails.size());
    for (std::string const& what : fails)
        Check(false, what);

    Leftovers();
    AimScales();
    Attenders();
    RandomWorlds();
    NameDraws();
    Controls();
    std::cout << std::setprecision(1);
    // The inflow at the ceiling as global progression plans it (GP.21: about one an hour per 650 bots)
    Population(2000, 30, 3, 1, true, true);
    Population(2000, 30, 3, 2, true, false);
    Population(6000, 60, 9, 1, true, true);
    // The test worlds' inflow kept up at the ceiling: more than the bots that reach the cap
    std::cout << "\nThe inflow of the test worlds at the ceiling:\n";
    Population(2000, 30, 30, 1, false, true);
    WithoutProtection(2000, 30, 30);
    std::cout << "guild-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
