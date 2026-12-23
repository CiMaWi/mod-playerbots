/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONCOMPANYRULES_H
#define _PLAYERBOT_DUNGEONCOMPANYRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "CompanyRules.h"
#include "DungeonWishRules.h"
#include "GroupPurposeRules.h"

// A dungeon party with a person (groups-3 GC8, plan section 3.3 to 3.8, decisions GC.4 to GC.10): the party holds the
// purpose Dungeon with a bot as its asker, the person leads the group, and nothing starts, retries or ends early
// without the person's word or own step. Every rule asks for the person first: a party of bots alone gets
// GroupPurposeRules' answer. Game-free; the clocks come in as facts. dungeon-company-rules-selftest.cpp checks it
namespace DungeonCompanyRules
{
using CompanyRules::Who;
using GroupPurposeRules::EndReason;
using GroupPurposeRules::Kind;
using GroupPurposeRules::Purpose;
using GroupPurposeRules::State;

constexpr uint32_t SAY_SECONDS = 20;            // a wait for the person is said after this
constexpr uint32_t READY_SECONDS = 20;          // a person who stands beside the tank this long is ready
constexpr uint32_t ASK_LEAVE_SECONDS = 5 * 60;  // the person out this long: the party asks whether to leave
constexpr uint32_t ASK_LEAVE_WIPES = 2;         // wipes at one place after which a bot says it would go
constexpr float AHEAD_YARDS = 20.0f;            // the person this far from the entry walks ahead

struct Member
{
    uint32_t guid = 0;
    Who who = Who::RandomBot;
    bool leader = false;
    bool online = true;
    bool alive = true;
    bool tank = false;
    bool goes = true;    // a bot: Judge's answer for this dungeon
    float worth = 0.0f;  // a bot: the dungeon's worth to it (DungeonWish::JoinerWorth)
    uint8_t roles = 0;   // the role bits its spec fills (WhoEntry::roles), a person's too
};
using Party = std::vector<Member>;

inline bool WithPerson(Party const& party)
{
    return std::any_of(party.begin(), party.end(), [](Member const& member) { return member.who == Who::Person; });
}

// The person the rules mean: the leader; while it is offline the online person of the lowest guid; 0 without a person
inline uint32_t UserOf(Party const& party)
{
    auto const rank = [](Member const& member) { return member.online ? (member.leader ? 0 : 1) : 2; };
    Member const* user = nullptr;
    for (Member const& member : party)
        if (member.who == Who::Person &&
            (!user || rank(member) < rank(*user) || (rank(member) == rank(*user) && member.guid < user->guid)))
            user = &member;

    return user ? user->guid : 0;
}

// The bot that asks for the party: of those that go, the one with the greatest worth, ties by guid; 0 for none
inline uint32_t AskerOf(Party const& party)
{
    Member const* asker = nullptr;
    for (Member const& member : party)
        if (member.who == Who::RandomBot && member.goes &&
            (!asker || member.worth > asker->worth || (member.worth == asker->worth && member.guid < asker->guid)))
            asker = &member;

    return asker ? asker->guid : 0;
}

enum class Event : uint8_t
{
    Asked,      // the company goes to a dungeon (walked in, named, agreed)
    Changed,    // a member joined or left, or a bot's answer changed
    PersonLeft  // a person left the group
};

enum class Move : uint8_t
{
    None,
    Reopen,  // the company's purpose becomes the dungeon's, `asker` its asker (Book::Reopen)
    Reseat,  // the dungeon purpose passes to `asker`
    End      // the dungeon purpose ends `reason`; CompanyRules::Step then makes a company where a person stays
};

struct Outcome
{
    Move move = Move::None;
    uint32_t asker = 0;
    EndReason reason = EndReason::None;
    uint32_t leadTo = 0;  // the person the group's lead passes to, 0: it stays
};

// One change against the purpose the group holds (nullptr: none), `after` the party once it happened. Everything
// else about a company is CompanyRules::Step's, asked after this one
inline Outcome Transition(Purpose const* held, Event event, Party const& after)
{
    Outcome outcome;
    bool const withPerson = WithPerson(after);
    if (!held || (!withPerson && event != Event::PersonLeft))
        return outcome;

    uint32_t const asker = AskerOf(after);
    if (held->kind == Kind::Company)
    {
        if (event != Event::Asked || !withPerson || !asker)
            return outcome;
        outcome.move = Move::Reopen;
        outcome.asker = asker;
    }
    else if (held->kind == Kind::Dungeon)
    {
        // Bots the person left behind go on as a party of bots, for which they need a tank
        bool const goesOn = withPerson || std::any_of(after.begin(), after.end(), [](Member const& member)
                                                      { return member.who == Who::RandomBot && member.tank; });
        if (!asker || !goesOn)
        {
            outcome.move = Move::End;
            outcome.reason = EndReason::LostMember;
            return outcome;
        }
        bool const stays =
            std::any_of(after.begin(), after.end(), [held](Member const& member)
                        { return member.guid == held->asker && member.who == Who::RandomBot && member.goes; });
        if (!stays)
        {
            outcome.move = Move::Reseat;
            outcome.asker = asker;
        }
    }
    else
        return outcome;

    CompanyRules::Roster roster;
    for (Member const& member : after)
        roster.push_back({member.guid, member.who, member.leader});
    outcome.leadTo = CompanyRules::LeadTo(roster);
    return outcome;
}

// A company member's answer to the dungeon. One that does not go says the reason and stays outside, in the group
enum class Answer : uint8_t
{
    Goes,
    Level,    // outside the band the dungeon is asked for
    NoWay,    // no way there on foot
    NotThere  // not in the catalogue, its tier closed, no driver knows it, or the bot is locked out
};
constexpr std::array<std::string_view, 4> ANSWER_WORDS = {"", "level", "no_way", "not_there"};

// dungeon: the catalogue's facts for the member (nullptr: not in it). The finder is no way for a member of a company:
// it walks, or names the finder (dungeon->finder) with its answer
inline Answer Judge(DungeonWish::Dungeon const* dungeon, uint8_t level, bool lockedOut,
                    DungeonWish::Tuning const& tuning)
{
    if (!dungeon)
        return Answer::NotThere;

    switch (DungeonWish::Check(*dungeon, level, lockedOut, tuning))
    {
        case DungeonWish::Refusal::None:
            break;
        case DungeonWish::Refusal::Band:
            return Answer::Level;
        case DungeonWish::Refusal::NoWay:
            return Answer::NoWay;
        case DungeonWish::Refusal::Tier:
        case DungeonWish::Refusal::Unoffered:
        case DungeonWish::Refusal::Lockout:
            return Answer::NotThere;
    }

    return std::isfinite(dungeon->walkMinutes) && dungeon->walkMinutes >= 0.0f ? Answer::Goes : Answer::NoWay;
}

// Groups-3 GC10: the company's answer to a dungeon the person names, by its bots' answers (guid, answer): it goes with
// one willing bot (Set). With none it stays a company, and the bot the person spoke to says its own reason, the first
// one's when that bot does not judge
inline CompanyRules::AimReply CompanyReply(std::vector<std::pair<uint32_t, Answer>> const& answers, uint32_t asked)
{
    using CompanyRules::AimReply;
    Answer reason = answers.empty() ? Answer::NotThere : answers.front().second;
    for (auto const& [guid, answer] : answers)
    {
        if (answer == Answer::Goes)
            return AimReply::Set;
        if (guid == asked)
            reason = answer;
    }
    return reason == Answer::Level ? AimReply::Level : reason == Answer::NoWay ? AimReply::NoWay : AimReply::NotThere;
}

// Groups-3 GC10: the seats a named dungeon still asks for: the party's (DungeonWish::PartyRequestOf) with the person in
// its own role. A bot that stays outside fills no role but keeps its place in the group, and a member whose role has no
// seat left does the same, so the group's room bounds the seats: tank, healer, then damage
inline std::vector<AssemblyRules::Slot> OpenSeats(Party const& party, uint8_t minLevel, uint8_t maxLevel)
{
    if (party.size() >= DungeonWish::PARTY_SIZE)
        return {};

    std::vector<uint8_t> seated;
    for (Member const& member : party)
    {
        if (member.who == Who::RandomBot && !member.goes)
            continue;
        seated.push_back(member.roles);
        if (!DungeonWish::PartyRequestOf(seated, minLevel, maxLevel))
            seated.pop_back();
    }
    std::optional<AssemblyRules::Request> const request = DungeonWish::PartyRequestOf(seated, minLevel, maxLevel);
    if (!request)
        return {};
    std::vector<AssemblyRules::Slot> seats = request->slots;
    seats.resize(std::min(seats.size(), DungeonWish::PARTY_SIZE - party.size()));
    return seats;
}

struct Entry
{
    bool withPerson = false;
    Kind kind = Kind::Meet;
    State state = State::Assembling;
    uint8_t step = 0;
    uint32_t dungeonMap = 0;  // 0: the purpose names no catalogue dungeon
    uint32_t botMap = 0;
    bool personInside = false;  // a person stands on the dungeon's map
    bool goes = false;          // the member's own answer (Judge)
    bool ending = false;        // the run ended or the party leaves (AtEnd)
    bool byFinder = false;      // the dungeon finder took the group to this dungeon
};

// Whether a member goes in: after a person, at every step up to the run's end, so a late or returning bot does too
inline bool GoesInWithPerson(Entry const& entry)
{
    if (!entry.withPerson)
        return GroupPurposeRules::GoesIn(entry.kind, entry.state, entry.step, entry.dungeonMap, entry.botMap);

    return entry.kind == Kind::Dungeon && entry.state == State::Ready && entry.dungeonMap &&
           entry.botMap != entry.dungeonMap && entry.personInside && entry.goes && !entry.ending;
}

// Whether a member walks to the meeting place and waits there (GroupPurposeRules::StillMeeting). With a person those
// that go do so until it is inside (groups-3 GC10): the party may be Ready with open seats, before anybody walked there
inline bool MeetsWithPerson(Entry const& entry)
{
    if (!entry.withPerson)
        return GroupPurposeRules::StillMeeting(entry.kind, entry.state, entry.step);
    if (!entry.goes || entry.ending || GoesInWithPerson(entry))
        return false;

    return entry.state == State::Gathering ||
           (entry.kind == Kind::Dungeon && entry.state == State::Ready &&
            entry.step <= GroupPurposeRules::SET_OUT_STEP && entry.botMap != entry.dungeonMap);
}

// The state a member's plan reads: one that goes in or meets gathers, one that stays outside has nothing to gather for
inline State PlannedState(Entry const& entry)
{
    if (GoesInWithPerson(entry) || MeetsWithPerson(entry))
        return State::Gathering;

    return entry.state == State::Gathering ? State::Ready : entry.state;
}

// Groups-3 GC10: a dungeon a company's person named still seeks its open seats
inline bool SeeksSeats(Purpose const& purpose)
{
    return purpose.kind == Kind::Dungeon && purpose.origin == Kind::Company &&
           (purpose.state == State::Assembling || purpose.state == State::Gathering);
}

// Groups-3 GC10: a company's person may name a dungeon again until somebody of its party went in
inline bool NamesAgain(Purpose const& purpose, bool personInside, bool ending)
{
    return SeeksSeats(purpose) ||
           (purpose.kind == Kind::Dungeon && purpose.origin == Kind::Company && purpose.state == State::Ready &&
            purpose.step <= GroupPurposeRules::SET_OUT_STEP && !personInside && !ending);
}

// How a member that goes in gets there (GroupPurposeRules::WayInOf). finder: the catalogue names the finder for its
// faction, which no company's member goes by (Judge); one of a bots' party that a person joined stands at the meeting
// place. Groups-3 GC12: a group the finder took there (Entry::byFinder) goes by its teleport, wherever the dungeon is
inline GroupPurposeRules::WayIn WayInOf(Entry const& entry, bool finder)
{
    if (!GoesInWithPerson(entry))
        return GroupPurposeRules::WayIn::None;

    return finder || entry.byFinder ? GroupPurposeRules::WayIn::Finder : GroupPurposeRules::WayIn::Walk;
}

struct Place
{
    GroupPurposeRules::MemberPlace at;
    bool person = false;
    bool online = true;
    bool goes = true;
};

// Every online member that goes, the person included, stands in one instance of the dungeon
inline bool AllIn(bool withPerson, uint32_t group, uint32_t dungeonMap, std::vector<Place> const& places)
{
    std::vector<GroupPurposeRules::MemberPlace> asked;
    bool person = false;
    bool bot = false;
    for (Place const& place : places)
    {
        if (withPerson && (!place.online || (!place.person && !place.goes)))
            continue;
        asked.push_back(place.at);
        if (withPerson)
            asked.back().bot = true;  // AllInside refuses a person; here it is one more member
        person = person || place.person;
        bot = bot || !place.person;
    }
    return (!withPerson || (person && bot)) && GroupPurposeRules::AllInside(group, dungeonMap, asked);
}

// The bound on a set-out party's entry. With a person it counts from the person's own entry (personInAt, 0: not in),
// before which nobody may go in and only the purpose's deadline ends the wait
inline bool EntryBoundEnds(bool withPerson, uint8_t step, uint32_t setOutAt, uint32_t personInAt, uint32_t now,
                           uint32_t boundSeconds)
{
    if (!withPerson)
        return GroupPurposeRules::EntryBoundPassed(step, setOutAt, now, boundSeconds);

    return personInAt && GroupPurposeRules::EntryBoundPassed(step, std::max(setOutAt, personInAt), now, boundSeconds);
}

// What the person said, kept with the purpose: who goes first, and whether the run goes
enum class Lead : uint8_t
{
    Unsaid,
    User,
    Bot
};

enum class Run : uint8_t
{
    Unsaid,
    Go,
    Hold
};

struct Word
{
    Lead lead = Lead::Unsaid;
    Run run = Run::Unsaid;
};

enum class Heard : uint8_t
{
    IllLead,
    YouLead,
    Go,
    Hold,
    ReadyCheck,  // the person's ready check, answered ready by everyone
    Wipe         // all died: the retry needs a new word
};

inline Word After(Word word, Heard heard)
{
    switch (heard)
    {
        case Heard::IllLead:
            word.lead = Lead::User;
            break;
        case Heard::YouLead:
            word.lead = Lead::Bot;
            break;
        case Heard::Go:
        case Heard::ReadyCheck:
            word.run = Run::Go;
            break;
        case Heard::Hold:
            word.run = Run::Hold;
            break;
        case Heard::Wipe:
            word.run = Run::Unsaid;
            break;
    }
    return word;
}

// Who goes first: a living tank bot, unless the person tanks or said "I'll lead"; the person without such a bot.
// current: the one that goes first now, kept among tank bots. 0 in a party of bots: the driver's own election
inline uint32_t WayLeader(Party const& party, Lead lead, uint32_t current)
{
    uint32_t const user = UserOf(party);
    if (!user || lead == Lead::User)
        return user;

    uint32_t tank = 0;
    for (Member const& member : party)
    {
        if (member.who == Who::Person)
        {
            if (member.guid == user && member.tank && lead == Lead::Unsaid)
                return user;
            continue;
        }
        if (!member.tank || !member.online || !member.alive || !member.goes)
            continue;
        if (!tank || member.guid == current || (tank != current && member.guid < tank))
            tank = member.guid;
    }
    return tank ? tank : user;
}

struct StartFacts
{
    bool withPerson = false;
    bool allIn = false;  // AllIn's answer, for a retry too; a party of bots: ALL_IN_STEP
    Run run = Run::Unsaid;
    bool userInside = false;
    float userYards = 0.0f;  // the person's distance from where the party waits (the entry)
    bool userFights = false;
};

enum class Start : uint8_t
{
    No,
    Bots,  // a party of bots starts once all are in
    Word,
    Ahead  // the person walked ahead or fights
};

// Whether the run starts, or starts again after a wipe
inline Start MayStart(StartFacts const& facts)
{
    if (!facts.allIn)
        return Start::No;
    if (!facts.withPerson)
        return Start::Bots;
    if (facts.run == Run::Go)
        return Start::Word;

    bool const ahead = facts.userInside && (facts.userFights || facts.userYards > AHEAD_YARDS);
    return facts.run == Run::Unsaid && ahead ? Start::Ahead : Start::No;
}

enum class Wait : uint8_t
{
    None,
    LoggedOut,  // the person logged out: up to the leave bound, then AtEnd walks the party out
    Dead,       // the person is raised or runs back
    Outside,    // the person comes in
    Members,    // bots on their way in: up to the entry bound, then the party goes on without them
    StartWord,  // the person's word, ready check or own step (MayStart)
    Held,       // the person said to hold
    Away,       // the person is out of reach, at peace
    Rest        // the person is low: until it has recovered, or stood READY_SECONDS beside the tank
};

struct Scene
{
    bool withPerson = false;
    bool started = false;  // the run goes, not before its first start nor after a wipe
    bool userLeads = false;
    Run run = Run::Unsaid;
    bool botsIn = false;  // every bot that goes is inside and alive
    bool userOnline = true;
    bool userAlive = true;
    bool userInside = false;
    bool userFights = false;
    bool userNear = false;  // in reach of the party
    bool userLow = false;   // low on health or mana
    bool userEats = false;
    uint32_t besideSeconds = 0;  // how long the person stands beside the tank, 0: it does not
    uint32_t waited = 0;         // since this wait began
    bool said = false;           // this wait was said
    uint32_t leaveSeconds = 0;   // Playerbots.Assembly.DungeonLeaveSeconds
    uint32_t entrySeconds = 0;   // Playerbots.Assembly.DungeonEntrySeconds
};

struct Waiting
{
    Wait what = Wait::None;
    bool say = false;        // it is said now, once per wait
    bool help = false;       // no wait: the person fights out of reach, the party comes
    uint32_t endsAfter = 0;  // the bound in seconds (Rest: of besideSeconds); 0: only the person's act ends it
};

inline Waiting WaitsFor(Scene const& scene)
{
    Waiting waiting;
    if (!scene.withPerson)
        return waiting;

    auto const on = [&scene, &waiting](Wait what, uint32_t endsAfter = 0)
    {
        waiting.what = what;
        waiting.endsAfter = endsAfter;
        // The word for the start is asked at once; the person beside the party has nothing to be told
        waiting.say = !scene.said && (what == Wait::StartWord || scene.waited >= SAY_SECONDS);
        return waiting;
    };
    if (!scene.userOnline)
        return scene.waited < scene.leaveSeconds ? on(Wait::LoggedOut, scene.leaveSeconds) : waiting;
    if (!scene.userAlive)
        return on(Wait::Dead);
    if (!scene.userInside)
        return on(Wait::Outside);
    if (scene.userFights)
    {
        waiting.help = !scene.userNear;
        return waiting;
    }
    if (!scene.botsIn && scene.waited < scene.entrySeconds)
        return on(Wait::Members, scene.entrySeconds);
    if (scene.run == Run::Hold)
        return on(Wait::Held);
    if (!scene.started)
        return on(Wait::StartWord);
    // Behind a person that goes first the party follows
    if (scene.userLeads)
        return waiting;
    if (!scene.userNear)
        return on(Wait::Away);
    if (scene.userLow)
    {
        if (scene.userEats || !scene.besideSeconds)
            return on(Wait::Rest);
        if (scene.besideSeconds < READY_SECONDS)
            return on(Wait::Rest, READY_SECONDS);
    }
    return waiting;
}

struct EndFacts
{
    bool withPerson = false;
    EndReason driverEnd = EndReason::None;  // the driver's run end: Done or Failed
    bool lastBossDown = false;              // the wing's last boss in the catalogue
    bool userLeads = false;
    bool userOnline = true;
    bool userAlive = true;
    bool userInside = false;
    uint32_t awaySeconds = 0;   // since the person logged out, or else since it left the dungeon
    bool leaveWord = false;     // the person said to leave
    uint32_t wipesHere = 0;     // wipes at one place
    bool botInside = false;     // a bot member still stands in the dungeon
    uint32_t leavingSince = 0;  // when the way out began (a party of bots: its run's end), 0: not yet
    uint32_t now = 0;
    uint32_t leaveSeconds = 0;  // Playerbots.Assembly.DungeonLeaveSeconds
};

enum class Finish : uint8_t
{
    None,
    AskLeave,  // the party says it would go; the person decides
    Follow,    // the run is done: the party stays with the person
    WalkOut,   // the bots take the way out
    End        // the purpose ends `reason`
};

struct Ending
{
    Finish what = Finish::None;
    EndReason reason = EndReason::None;
};

inline Ending AtEnd(EndFacts const& facts)
{
    uint32_t const since = facts.leavingSince ? facts.leavingSince : facts.now;
    bool const walkedOut = GroupPurposeRules::EndsHeldRun(facts.botInside, since, facts.now, facts.leaveSeconds);
    if (!facts.withPerson)
        return facts.driverEnd != EndReason::None && walkedOut ? Ending{Finish::End, facts.driverEnd} : Ending{};

    // A run the person led has no driver's end; a failed one goes on with the person's word
    bool const done = facts.driverEnd == EndReason::Done || (facts.userLeads && facts.lastBossDown);
    // Out and dead is a ghost on its way back
    bool const out = facts.userOnline && facts.userAlive && !facts.userInside;
    bool const leaves = facts.userOnline ? facts.leaveWord || (done && out) : facts.awaySeconds >= facts.leaveSeconds;
    if (leaves)
    {
        EndReason const reason = done ? EndReason::Done : EndReason::Cancelled;
        return {walkedOut ? Finish::End : Finish::WalkOut, reason};
    }
    if (!facts.userOnline)
        return {};
    if (done)
        return {Finish::Follow, EndReason::None};
    if ((out && facts.awaySeconds >= ASK_LEAVE_SECONDS) || facts.wipesHere >= ASK_LEAVE_WIPES)
        return {Finish::AskLeave, EndReason::None};

    return {};
}
}  // namespace DungeonCompanyRules

#endif
