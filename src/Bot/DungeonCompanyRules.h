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
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_set>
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
constexpr uint32_t RECOVER_SECONDS = 10 * 60;   // a bot missing this long after a wipe: the party asks whether to leave
constexpr float AHEAD_YARDS = 20.0f;            // the person this far from the entry walks ahead
constexpr float NEAR_YARDS = 25.0f;             // the person within this of a bot is in reach (the driver's spread)
constexpr float BESIDE_YARDS = 10.0f;           // the person standing within this of the tank is beside it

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
    bool waits = false;  // a bot told to "wait here": neither awaited nor alive for the party (groups-4 GD2a)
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

// GC17: the raises persons were offered. A person of a dungeon party is offered one per death: declined, it is left in
// peace and comes back as it likes. Everything of ours that raises a member asks this one memory. Any thread
class RaiseOffers
{
public:
    // An offer reached the person, whoever made it
    void Offered(uint64_t person)
    {
        std::lock_guard<std::mutex> const guard(_lock);
        _had.insert(person);
    }
    // The person died: a new death, a new offer
    void Died(uint64_t person)
    {
        std::lock_guard<std::mutex> const guard(_lock);
        _had.erase(person);
    }
    // Whether the dead member is offered nothing more; withPerson: its group is a dungeon party with a person
    bool Spent(uint64_t member, bool withPerson) const
    {
        if (!withPerson)
            return false;
        std::lock_guard<std::mutex> const guard(_lock);
        return _had.count(member) != 0;
    }

private:
    mutable std::mutex _lock;
    std::unordered_set<uint64_t> _had;
};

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
    bool leads = true;          // the member leads its group, or has none
    bool leaderIn = false;      // a raid's leader stood inside (PvE development WPE34)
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
// place. Groups-3 GC12: a group the finder took there (Entry::byFinder) goes by its teleport, wherever the dungeon is.
// PvE development WPE34: a raid's members wait behind their leader
inline GroupPurposeRules::WayIn WayInOf(Entry const& entry, bool finder)
{
    if (!GoesInWithPerson(entry))
        return GroupPurposeRules::WayIn::None;

    if (!entry.withPerson)
        return GroupPurposeRules::WayInOf(entry.kind, entry.state, entry.step, entry.dungeonMap, entry.botMap,
                                          finder || entry.byFinder, entry.leads, entry.leaderIn);

    return finder || entry.byFinder ? GroupPurposeRules::WayIn::Finder : GroupPurposeRules::WayIn::Walk;
}

struct Place
{
    GroupPurposeRules::MemberPlace at;
    bool person = false;
    bool online = true;
    bool goes = true;
    bool waits = false;  // Member::waits
};

// Every online member that goes, the person included, stands alive in one instance of the dungeon; byPlace: or lies
// there. A person's party asks nothing of a bot that waits: it goes in without it
inline bool AllIn(bool withPerson, uint32_t group, uint32_t dungeonMap, std::vector<Place> const& places,
                  bool byPlace = false)
{
    std::vector<GroupPurposeRules::MemberPlace> asked;
    bool person = false;
    bool bot = false;
    for (Place const& place : places)
    {
        if (withPerson && (!place.online || (!place.person && !place.goes)))
            continue;
        if (withPerson && place.waits)
        {
            bot = true;
            continue;
        }
        asked.push_back(place.at);
        if (withPerson)
            asked.back().bot = true;  // AllInside refuses a person; here it is one more member
        person = person || place.person;
        bot = bot || !place.person;
    }
    return (!withPerson || (person && bot)) && GroupPurposeRules::AllInside(group, dungeonMap, asked, byPlace);
}

// The bound on a set-out party's entry. With a person it counts from the person's own entry (personInAt, 0: not in),
// before which nobody may go in and only the purpose's deadline ends the wait; all in, such a party waits for the
// person's word without a bound
inline bool EntryBoundEnds(bool withPerson, uint8_t step, uint32_t setOutAt, uint32_t personInAt, uint32_t now,
                           uint32_t boundSeconds)
{
    if (!withPerson)
        return GroupPurposeRules::EntryBoundPassed(step, setOutAt, now, boundSeconds);

    return personInAt && step == GroupPurposeRules::SET_OUT_STEP &&
           GroupPurposeRules::EntryBoundPassed(step, std::max(setOutAt, personInAt), now, boundSeconds);
}

// Dungeons-4 WJ1b: what the once-a-second look does with a party that set out and whose run has not begun
enum class EntryMove : uint8_t
{
    None,
    AllIn,    // SET_OUT_STEP to ALL_IN_STEP: every member stands alive inside
    StepOut,  // back: a member is outside again and has to get in
    Bound     // the entry bound passed
};

struct EntryLook
{
    bool withPerson = false;
    uint8_t step = 0;
    bool allIn = false;      // AllIn
    bool allPlaced = false;  // AllIn by place
    bool mayStart = true;    // the driver may start runs (no server stop is prepared)
    bool ending = false;     // the purpose's end is held already: its members walk out
    uint32_t personInAt = 0;
    uint32_t now = 0;
    uint32_t boundSeconds = 0;
};

// setOutAt: the party's clock. It stands at now while an all-in party waits for what is not its own: the person's
// word, or starts held for a server stop. A party gets the whole bound after either
inline EntryMove EntryMoveOf(EntryLook const& look, uint32_t& setOutAt)
{
    bool const waitsInside = look.step == GroupPurposeRules::ALL_IN_STEP;
    if (waitsInside && look.ending)
        return EntryMove::None;
    if (waitsInside && (look.withPerson || !look.mayStart))
        setOutAt = look.now;
    if (!waitsInside && look.allIn)
        return EntryMove::AllIn;
    if (EntryBoundEnds(look.withPerson, look.step, setOutAt, look.personInAt, look.now, look.boundSeconds))
        return EntryMove::Bound;
    return waitsInside && !look.allPlaced ? EntryMove::StepOut : EntryMove::None;
}

// At that bound: a party with a person goes on without the bots that are not in, while one bot is in with it
inline bool GoesOnWithout(bool withPerson, std::size_t botsIn, std::size_t botsLate)
{
    return withPerson && botsIn && botsLate;
}

// Every bot the party waits for is inside and alive. standsIn(guid): the member is inside, alive or not
template <typename StandsIn>
bool BotsIn(Party const& party, StandsIn const& standsIn)
{
    return std::all_of(party.begin(), party.end(),
                       [&standsIn](Member const& member)
                       {
                           return member.who == Who::Person || !member.goes || member.waits ||
                                  (member.alive && standsIn(member.guid));
                       });
}

// A member, the person included, stands alive inside. One that waits does not keep a party from having wiped
template <typename StandsIn>
bool LivesInside(Party const& party, StandsIn const& standsIn)
{
    return std::any_of(party.begin(), party.end(), [&standsIn](Member const& member)
                       { return !member.waits && member.alive && standsIn(member.guid); });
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

// The person's answer to a bot that would leave the dungeon (the wish leave_dungeon)
enum class Leave : uint8_t
{
    Unsaid,
    Go,
    Stay
};

struct Word
{
    Lead lead = Lead::Unsaid;
    Run run = Run::Unsaid;
    Leave leave = Leave::Unsaid;
};

// The word as the purpose's row keeps it (one number, 0: nothing said); a number no word has reads as nothing said
constexpr uint8_t WORD_COUNT = 27;

inline uint8_t Packed(Word const& word)
{
    return static_cast<uint8_t>(static_cast<uint8_t>(word.lead) + 3 * static_cast<uint8_t>(word.run) +
                                9 * static_cast<uint8_t>(word.leave));
}

inline Word Unpacked(uint8_t packed)
{
    if (packed >= WORD_COUNT)
        return {};

    return {static_cast<Lead>(packed % 3), static_cast<Run>(packed / 3 % 3), static_cast<Leave>(packed / 9)};
}

enum class Heard : uint8_t
{
    IllLead,
    YouLead,
    Go,
    Hold,
    ReadyCheck,  // the person's ready check, answered ready by everyone
    Wipe,        // all died: the retry needs a new word
    Stop,        // the server stopped: the run begins anew at a new word
    GoOut,       // the person agrees to leave
    StayIn,      // the person would not leave yet
    Back         // the person came back in: a later way out asks anew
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
        case Heard::Stop:
            word.run = Run::Unsaid;
            word.leave = Leave::Unsaid;
            break;
        case Heard::GoOut:
            word.leave = Leave::Go;
            break;
        case Heard::StayIn:
            word.leave = Leave::Stay;
            break;
        case Heard::Back:
            if (word.leave == Leave::Stay)
                word.leave = Leave::Unsaid;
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

// Whether the run is the person's: it goes first by its word, its own role or for want of a tank bot. Not while a tank
// bot is only dead, whose run goes on
inline bool UserLeadsRun(Party party, Lead lead)
{
    for (Member& member : party)
        member.alive = member.online = true;
    uint32_t const user = UserOf(party);
    return user && WayLeader(party, lead, 0) == user;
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
    Outside,    // the person comes in; one that went out and says nothing is left by AtEnd
    Members,    // bots on their way in: up to the entry bound, then the party goes on without them
    StartWord,  // the person's word, ready check or own step (MayStart)
    Held,       // the person said to hold, or told the bot that goes first to wait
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
    uint32_t besideSeconds = 0;             // how long the person stands beside the tank, 0: it does not
    uint32_t waited = 0;                    // since this wait began
    bool said = false;                      // this wait was said
    uint32_t leaveSeconds = 0;              // Playerbots.Assembly.DungeonLeaveSeconds
    uint32_t entrySeconds = 0;              // Playerbots.Assembly.DungeonEntrySeconds
    uint32_t saySeconds = SAY_SECONDS;      // Playerbots.Assembly.DungeonSaySeconds
    uint32_t readySeconds = READY_SECONDS;  // Playerbots.Assembly.DungeonReadySeconds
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
        waiting.say = !scene.said && (what == Wait::StartWord || scene.waited >= scene.saySeconds);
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
    // Behind a person that goes first the party follows, and no start is asked for
    if (scene.userLeads)
        return waiting;
    if (!scene.started)
        return on(Wait::StartWord);
    if (!scene.userNear)
        return on(Wait::Away);
    if (scene.userLow)
    {
        if (scene.userEats || !scene.besideSeconds)
            return on(Wait::Rest);
        if (scene.besideSeconds < scene.readySeconds)
            return on(Wait::Rest, scene.readySeconds);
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
    bool saidWait = false;      // the person said to wait for it
    uint32_t wipesHere = 0;     // wipes at one place, while the last one waits for the person
    bool missing = false;       // bots did not come back from the wipe in time
    bool botInside = false;     // a bot member still stands in the dungeon
    uint32_t leavingSince = 0;  // when the way out began (a party of bots: its run's end), 0: not yet. It is not undone
    uint32_t now = 0;
    uint32_t leaveSeconds = 0;                     // Playerbots.Assembly.DungeonLeaveSeconds
    uint32_t askLeaveSeconds = ASK_LEAVE_SECONDS;  // Playerbots.Assembly.DungeonAskLeaveSeconds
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
    // Groups-4 GD1: a logout and a silent way out have one bound; only the latter can be lifted by a word
    bool const waitedOut = facts.awaySeconds >= facts.leaveSeconds;
    bool const leaves =
        facts.leavingSince ||
        (facts.userOnline ? facts.leaveWord || (out && (done || (waitedOut && !facts.saidWait))) : waitedOut);
    if (leaves)
    {
        EndReason const reason = done ? EndReason::Done : EndReason::Cancelled;
        return {walkedOut ? Finish::End : Finish::WalkOut, reason};
    }
    if (!facts.userOnline)
        return {};
    if (done)
        return {Finish::Follow, EndReason::None};
    if ((out && facts.awaySeconds >= facts.askLeaveSeconds) || facts.wipesHere >= ASK_LEAVE_WIPES || facts.missing)
        return {Finish::AskLeave, EndReason::None};

    return {};
}

// The words of a run (GC13, plan section 3.5 to 3.8). What the party asks is a wish of the group's choice
// (CompanyRules::WishKind StartRun, LeaveDungeon) that one bot holds and says; what the person answers is a Heard

// The bot that speaks for the party: the one that goes first, else (the person goes first) the purpose's asker
inline uint32_t SpeakerOf(Party const& party, uint32_t first, uint32_t asker)
{
    bool const bot = std::any_of(party.begin(), party.end(), [first](Member const& member)
                                 { return member.guid == first && member.who == Who::RandomBot; });
    return bot ? first : asker;
}

inline bool HasTankBot(Party const& party)
{
    return std::any_of(party.begin(), party.end(),
                       [](Member const& member) { return member.who == Who::RandomBot && member.tank && member.goes; });
}

struct Asking
{
    bool allIn = false;
    bool started = false;
    bool userInside = false;
    Word word;
    Finish end = Finish::None;                                   // AtEnd's answer
    uint32_t wipes = 0;                                          // of this run
    uint32_t exits = 0;                                          // how often the person left the dungeon
    CompanyRules::WishKind open = CompanyRules::WishKind::None;  // the speaker's open wish now
    bool userLeads = false;                                      // the person goes first: no run starts
};

// What the party asks its person now: to leave, before a first or a new start. The target counts the question's
// occasions, so each is said once (CompanyRules::AsksPerson). An answered question is not asked anew, but one that is
// still open stays itself until its act began: it then ends done
inline CompanyRules::WishNow RunWish(Asking const& asking)
{
    using CompanyRules::WishKind;
    using CompanyRules::WishNow;
    WishNow const leave{WishKind::LeaveDungeon, asking.wipes + asking.exits, 0};
    if (asking.word.leave == Leave::Go)
        return asking.open == WishKind::LeaveDungeon ? leave : WishNow{};
    if (asking.end != Finish::None && asking.end != Finish::AskLeave)
        return {};

    bool const starts = asking.allIn && !asking.started && !asking.userLeads;
    // A run that goes again with the person inside asks nothing, however often the party died there
    bool const leaves = asking.end == Finish::AskLeave && (!asking.started || !asking.userInside);
    if (leaves && (asking.word.leave == Leave::Unsaid || !starts))
        return leave;
    if (starts && (asking.word.run == Run::Unsaid || asking.open == WishKind::StartRun))
        return {WishKind::StartRun, asking.wipes, 0};

    return {};
}

// Where a word of the person meets the party
struct Moment
{
    bool dungeon = false;     // the group is a dungeon party with a person
    bool userInside = false;  // the person stands in the dungeon
    bool started = false;
    bool tankBot = false;                                        // HasTankBot
    CompanyRules::WishKind open = CompanyRules::WishKind::None;  // what the party asks (RunWish)
    bool userLeads = false;                                      // UserLeadsRun: the person goes first
};

enum class Refused : uint8_t
{
    None,
    NoDungeon,  // lead_way outside a dungeon party with a person
    NoTank,     // lead_way you: no bot of the party tanks
    NoWish      // nothing is asked, held or running that the word could answer
};

struct Hearing
{
    Word word;  // the word the purpose keeps from now on; as before when refused
    Refused why = Refused::None;
};

// The one answer to each word at each moment. "Go ahead" answers what is asked: the leave, else the start; it ends a
// pause too. "Wait" declines the leave, else holds the start or pauses the run without an end. A ready check answered
// ready is never a yes to leaving: it goes for another try. While the person goes first there is nothing to start: "go
// ahead" only answers a pause or the leave, and "I'll lead" takes back a start not begun
inline Hearing Hear(Word const& word, Heard heard, Moment const& moment)
{
    auto const refuse = [&word](Refused why) { return Hearing{word, why}; };
    auto const take = [&word](Heard taken) { return Hearing{After(word, taken), Refused::None}; };
    switch (heard)
    {
        case Heard::IllLead:
        {
            if (!moment.dungeon)
                return refuse(Refused::NoDungeon);
            Hearing hearing = take(heard);
            if (!moment.started && hearing.word.run == Run::Go)
                hearing.word.run = Run::Unsaid;
            return hearing;
        }
        case Heard::YouLead:
        {
            if (!moment.dungeon)
                return refuse(Refused::NoDungeon);
            if (!moment.tankBot)
                return refuse(Refused::NoTank);
            Hearing hearing = take(heard);
            // Asked whether to begin, "you go first" is the word to start too, but it takes no "wait" back
            if (moment.open == CompanyRules::WishKind::StartRun && moment.userInside && word.run != Run::Hold)
                hearing.word = After(hearing.word, Heard::Go);
            return hearing;
        }
        case Heard::Go:
        case Heard::Hold:
        case Heard::ReadyCheck:
            break;
        default:
            return take(heard);
    }

    if (!moment.dungeon || word.leave == Leave::Go)
        return refuse(Refused::NoWish);
    bool const leaveOpen = moment.open == CompanyRules::WishKind::LeaveDungeon;
    if (leaveOpen && heard != Heard::ReadyCheck)
        return take(heard == Heard::Go ? Heard::GoOut : Heard::StayIn);
    if (!moment.userInside)
        return refuse(Refused::NoWish);
    if (heard == Heard::Hold)
        return take(heard);
    if (word.run != Run::Hold && (moment.started || (moment.userLeads && !leaveOpen)))
        return refuse(Refused::NoWish);

    Hearing hearing = take(heard);
    if (leaveOpen)
        hearing.word = After(hearing.word, Heard::StayIn);
    return hearing;
}

// Lines of the speaker that ask nothing (the starter suggest's details, BridgeTexts::Starters::DETAIL_SENTENCES)
constexpr std::string_view WAIT_FOR_YOU = "wait_for_you";
constexpr std::string_view RUN_DONE = "run_done";
constexpr std::string_view NEEDS_YOU = "needs_you";  // the driver cannot go on by itself (GroupPurposeMgr::SayNeedsYou)

// The waits for what the person itself does: one stretch of them is said once, however it changes between them
inline bool WaitsForUser(Wait wait)
{
    return wait == Wait::Dead || wait == Wait::Outside || wait == Wait::Away || wait == Wait::Rest;
}

// The line due now, empty for none: the run's end once, else a wait for the person once (WaitsFor's `say`). The start
// is asked by its wish; "wait" was the person's own word; a person logged out hears nothing; bots on their way in are
// no wait for the person; a party on its way out waits for nobody
inline std::string_view LineOf(Waiting const& waiting, Finish end, bool doneSaid)
{
    if (end == Finish::Follow)
        return doneSaid ? std::string_view{} : RUN_DONE;
    if (!waiting.say || end == Finish::WalkOut || end == Finish::End)
        return {};

    return WaitsForUser(waiting.what) ? WAIT_FOR_YOU : std::string_view{};
}

// The word of a wait, the open state key waits_for (BridgeGroupTopic.h); empty for none
constexpr std::array<char const*, 9> WAIT_WORDS = {"",           "logged_out", "dead", "outside", "members",
                                                   "start_word", "held",       "away", "rest"};
static_assert(WAIT_WORDS.size() == static_cast<std::size_t>(Wait::Rest) + 1, "a word per wait");

inline char const* WaitWord(Wait wait)
{
    auto const index = static_cast<std::size_t>(wait);
    return index < WAIT_WORDS.size() ? WAIT_WORDS[index] : "";
}

// The driver's one read of a dungeon party, published with the purpose's view and set by a change
struct Facts
{
    uint32_t first = 0;  // who goes first, a bot or the person; 0: a party of bots, the driver's own election
    bool withPerson = false;
    bool mayStart = false;
    bool held = false;  // the person paused it, or told the one that goes first to wait: the driver stands
    bool ends = false;  // the bots take the way out
    bool done = false;  // the run is done, whoever led it: the party is with the person, or leaves
    Wait waits = Wait::None;
    bool helps = false;  // the person fights out of reach: the party walks to it until the fight ends
    uint32_t user = 0;   // the person the waits and the help are about
    uint32_t wipes = 0;  // how often the whole party lay dead (GC17): the driver compares two reads
    bool again = true;   // no wipe waits for the person: the driver's hold after one may go on
    std::array<uint32_t, CompanyRules::MAX_BOTS> waiters{};  // the bots told to "wait here", 0 for none (WaitsHere)

    bool operator==(Facts const&) const = default;
};

// Whether the member was told to wait, for a reader that may not ask the member itself: it stands on another map
inline bool WaitsHere(Facts const& facts, uint32_t member)
{
    return member && std::find(facts.waiters.begin(), facts.waiters.end(), member) != facts.waiters.end();
}

inline Facts FactsOf(uint32_t first, StartFacts const& start, Waiting const& waiting, Ending const& ending)
{
    Facts facts;
    facts.withPerson = start.withPerson;
    facts.first = start.withPerson ? first : 0;
    facts.ends = ending.what == Finish::WalkOut || ending.what == Finish::End;
    facts.done = ending.what == Finish::Follow || ending.reason == EndReason::Done;
    facts.held = start.withPerson && start.run == Run::Hold;
    facts.mayStart = !facts.ends && MayStart(start) != Start::No;
    facts.waits = facts.ends ? Wait::None : waiting.what;
    return facts;
}

// Whether the driver begins no pull, event or next point for the person. bars: the caller asks for health or mana
// too, not only for where the members stand
inline bool HoldsPull(Facts const& facts, bool bars)
{
    if (facts.helps)
        return true;

    switch (facts.waits)
    {
        case Wait::LoggedOut:
        case Wait::Dead:
        case Wait::Outside:
        case Wait::Away:
            return true;
        case Wait::Rest:
            return bars;
        default:
            return false;
    }
}

// The word of a heard word, for its row; empty for one the party's owner notes itself
inline char const* HeardWord(Heard heard)
{
    switch (heard)
    {
        case Heard::IllLead:
            return "me";
        case Heard::YouLead:
            return "you";
        case Heard::Go:
            return "go";
        case Heard::Hold:
            return "hold";
        case Heard::ReadyCheck:
            return "ready";
        default:
            return "";
    }
}

// The person's word on the question that is open: a ready check is a yes to the start, never to leaving (Hear). now:
// the word that Hear made of it
inline CompanyRules::Word AnswerTo(CompanyRules::WishKind open, Heard heard, Word const& now)
{
    if (!CompanyRules::AsksPerson(open))
        return CompanyRules::Word::None;

    switch (heard)
    {
        case Heard::Go:
            return CompanyRules::Word::Go;
        case Heard::YouLead:
            return open == CompanyRules::WishKind::StartRun && now.run == Run::Go ? CompanyRules::Word::Go
                                                                                  : CompanyRules::Word::None;
        case Heard::Hold:
            return CompanyRules::Word::Hold;
        case Heard::ReadyCheck:
            return open == CompanyRules::WishKind::StartRun ? CompanyRules::Word::Go : CompanyRules::Word::Hold;
        default:
            return CompanyRules::Word::None;
    }
}

// A person's ready check while its answers come in
struct ReadyCheck
{
    uint32_t by = 0;  // the person that opened it, 0: none is open
    std::vector<uint32_t> ready;
};

// One answer to the open check. True: every member that goes has said ready now, which ends the check; one that is not
// ready ends it without that
inline bool AllReady(ReadyCheck& check, Party const& party, uint32_t member, bool ready)
{
    auto const counts = [&check](Member const& one)
    { return one.guid != check.by && (one.who == Who::Person || one.goes); };
    if (!check.by || std::none_of(party.begin(), party.end(),
                                  [&counts, member](Member const& one) { return one.guid == member && counts(one); }))
        return false;
    if (!ready)
    {
        check = {};
        return false;
    }
    if (std::find(check.ready.begin(), check.ready.end(), member) == check.ready.end())
        check.ready.push_back(member);
    if (!std::all_of(party.begin(), party.end(),
                     [&check, &counts](Member const& one)
                     {
                         return !counts(one) ||
                                std::find(check.ready.begin(), check.ready.end(), one.guid) != check.ready.end();
                     }))
        return false;

    check = {};
    return true;
}

// What the owner of a dungeon party with a person reads of the game at one look: once a second, and at every word
struct Look
{
    uint32_t now = 0;
    bool ready = false;  // the purpose is Ready; before that its step is assembly's
    uint8_t step = 0;    // the purpose's: SET_OUT_STEP, ALL_IN_STEP, RUN_STEP
    uint32_t asker = 0;
    Word word;
    EndReason driverEnd = EndReason::None;
    bool lastBossDown = false;
    bool userInside = false;
    bool userFights = false;
    float userYards = 0.0f;   // from where the person came in
    bool userNear = true;     // within NEAR_YARDS of a bot that lives inside
    bool userBeside = false;  // stands within BESIDE_YARDS of the one that goes first
    bool userLow = false;
    bool userEats = false;  // sits
    bool botsIn = false;    // BotsIn
    bool botInside = false;
    bool livesInside = true;                                     // LivesInside
    uint32_t place = 0;                                          // where a wipe happens: the bosses down
    CompanyRules::WishKind open = CompanyRules::WishKind::None;  // the speaker's open wish
    uint32_t leaveSeconds = 0;
    uint32_t entrySeconds = 0;
    uint32_t askLeaveSeconds = ASK_LEAVE_SECONDS;
    uint32_t saySeconds = SAY_SECONDS;
    uint32_t readySeconds = READY_SECONDS;
    uint32_t recoverSeconds = RECOVER_SECONDS;  // Playerbots.Assembly.DungeonRecoverSeconds
};

// What the owner keeps between two looks. Not stored: after a restart the clocks begin anew, and of the word who goes
// first stays (Heard::Stop)
struct Watch
{
    uint32_t first = 0;    // who goes first
    uint32_t speaker = 0;  // the bot that holds the party's questions
    bool wasIn = false;    // the person has been inside
    bool in = false;       // it is, as of the last look
    bool online = true;
    uint32_t exits = 0;         // how often it left the dungeon
    uint32_t awaySince = 0;     // since it logged out or left, 0: it did not
    uint32_t missingSince = 0;  // since a bot that goes is not in or dead, 0: all are in
    Wait waits = Wait::None;
    uint32_t waitSince = 0;
    bool waitSaid = false;
    bool doneSaid = false;
    uint32_t besideSince = 0;  // since the person stands beside the tank, 0: it does not
    bool helping = false;      // the party walks to the person's fight
    bool lived = false;        // somebody stood alive inside at the last look
    uint32_t wipes = 0;        // how often nobody did after that, with a member dead
    uint32_t went = 0;         // of these, those after which the person let the party go on
    uint32_t wipePlace = 0;    // the last one's place, and how many happened there
    uint32_t wipesHere = 0;
    uint32_t leavingSince = 0;  // when the way out began, 0: not yet
    bool atEntry = false;  // since the last one the person stood alive near the way in: from there it can walk ahead
    bool wasAway = false;  // it logged out or left, and is not back in since
};

// Whether the run goes: started, and no wipe since then waits for the person's word or own step. The purpose's step
// stays RUN_STEP after a wipe, since the driver keeps its run and only holds it
inline bool Goes(Watch const& watch, bool ready, uint8_t step)
{
    return ready && step >= GroupPurposeRules::RUN_STEP && watch.went == watch.wipes;
}

// One look for a wipe. Of a party that has nobody alive inside one member must be dead: one that walked out whole did
// not wipe. A last member that leaves its dead behind counts as well. True: the party wiped at this look
inline bool Wiped(Watch& watch, Party const& party, bool allIn, bool livesInside, uint32_t place)
{
    bool const dead =
        std::any_of(party.begin(), party.end(), [](Member const& member) { return member.online && !member.alive; });
    bool const wiped = allIn && watch.lived && !livesInside && dead;
    watch.lived = livesInside;
    if (!wiped)
        return false;

    watch.wipesHere = watch.wipesHere && watch.wipePlace == place ? watch.wipesHere + 1 : 1;
    watch.wipePlace = place;
    ++watch.wipes;
    watch.atEntry = false;
    return true;
}

// The person's party has no deadline once the person was inside: AtEnd bounds the wait for one that logged out or went
// out and says nothing; for one inside, or that said wait, the party waits without a limit
inline bool DeadlineWaits(Watch const& watch) { return watch.wasIn; }

struct Seen
{
    Facts facts;
    Word word;                   // the word to keep from now on
    CompanyRules::WishNow asks;  // the speaker's question
    std::string_view line;       // the speaker's line (LineOf)
    Ending ending;               // AtEnd's answer: the owner ends the purpose at End, and notes a Done
    uint32_t forget = 0;         // the speaker before, whose question is no longer the party's; 0: the same speaks on
};

// One look at the party: who goes first and speaks, what it asks, says and waits for, and the driver's facts
inline Seen See(Watch& watch, Party const& party, Look const& look)
{
    auto const find = [&party](uint32_t guid)
    {
        auto const found =
            std::find_if(party.begin(), party.end(), [guid](Member const& member) { return member.guid == guid; });
        return guid && found != party.end() ? &*found : nullptr;
    };
    Seen seen;
    seen.word = look.word;
    uint32_t const user = UserOf(party);
    Member const* const person = find(user);
    bool const online = person && person->online;
    bool const alive = person && person->alive;
    bool const in = online && look.userInside;
    // A ghost on its way back is not away
    bool const away = watch.wasIn && (!online || (alive && !in));
    // Not by awaySince, which a death outside ends. A ghost that only came back from a wipe was not away: its answer to
    // the party's question holds
    if (in && watch.wasAway)
        seen.word = After(seen.word, Heard::Back);
    watch.wasAway = away || (watch.wasAway && !in);
    if (!away)
        watch.awaySince = 0;
    else if (!watch.awaySince || online != watch.online)
    {
        watch.awaySince = look.now;
        watch.exits += online ? 1 : 0;
    }
    watch.in = in;
    watch.wasIn = watch.wasIn || in;
    watch.online = online;

    bool const setOut = look.ready && look.step >= GroupPurposeRules::SET_OUT_STEP;
    bool const allIn = look.ready && look.step >= GroupPurposeRules::ALL_IN_STEP;
    // Everyone died: whatever was said before, the next start needs the person again
    if (Wiped(watch, party, allIn, look.livesInside, look.place))
        seen.word = After(seen.word, Heard::Wipe);

    CompanyRules::WishKind open = look.open;
    // After the run the party follows the person, whoever went first; the one that did says first that it is done
    watch.first =
        look.driverEnd == EndReason::Done && watch.doneSaid ? user : WayLeader(party, seen.word.lead, watch.first);
    Member const* const speaker = find(watch.speaker);
    bool const asking = CompanyRules::AsksPerson(open) && speaker && speaker->who == Who::RandomBot && speaker->online;
    // A question stays with the bot that asked it
    if (uint32_t const next = asking ? watch.speaker : SpeakerOf(party, watch.first, look.asker); next != watch.speaker)
    {
        seen.forget = watch.speaker;
        watch.speaker = next;
        open = CompanyRules::WishKind::None;
    }

    // One that goes first and was told to wait holds the party, as the person's "wait" does; no word is changed by it
    Word word = seen.word;
    if (Member const* const goesFirst = find(watch.first); goesFirst && goesFirst->waits)
        word.run = Run::Hold;

    uint32_t const awaySeconds = watch.awaySince ? look.now - watch.awaySince : 0;
    if (look.botsIn || !watch.wasIn)
        watch.missingSince = 0;
    else if (!watch.missingSince)
        watch.missingSince = look.now;

    // A new start after a wipe: the bots are back, or missing for so long that the person may go on without them
    bool const pending = watch.went != watch.wipes;
    bool const missing = pending && watch.missingSince && look.now - watch.missingSince >= look.recoverSeconds;
    bool const back = look.botsIn || missing;
    bool const stands = in && alive;
    watch.atEntry = watch.atEntry || (stands && look.userYards <= AHEAD_YARDS);
    // A body lies where it fell, and a person raised there has not walked ahead
    bool const ahead = !pending || watch.atEntry;
    StartFacts const start{true,   allIn && (!pending || back),   word.run,
                           stands, ahead ? look.userYards : 0.0f, look.userFights};
    if (pending && seen.word.leave != Leave::Go && MayStart(start) != Start::No)
        watch.went = watch.wipes;
    bool const waits = watch.went != watch.wipes;
    bool const started = Goes(watch, look.ready, look.step);

    EndFacts end;
    end.withPerson = true;
    end.driverEnd = look.driverEnd;
    end.lastBossDown = look.lastBossDown;
    end.userLeads = UserLeadsRun(party, seen.word.lead);
    end.userOnline = online;
    end.userAlive = alive;
    // A person that was never in has left nothing
    end.userInside = in || !watch.wasIn;
    end.awaySeconds = awaySeconds;
    end.leaveWord = seen.word.leave == Leave::Go;
    end.saidWait = seen.word.leave == Leave::Stay;
    end.wipesHere = waits && back ? watch.wipesHere : 0;
    end.missing = waits && missing;
    end.botInside = look.botInside;
    end.leavingSince = watch.leavingSince;
    end.now = look.now;
    end.leaveSeconds = look.leaveSeconds;
    end.askLeaveSeconds = look.askLeaveSeconds;
    Ending const ending = AtEnd(end);
    seen.ending = ending;
    if (!watch.leavingSince && (ending.what == Finish::WalkOut || ending.what == Finish::End))
        watch.leavingSince = look.now;

    Scene scene;
    scene.withPerson = setOut;
    scene.started = started;
    scene.userLeads = watch.first == user;
    scene.run = word.run;
    // Past its bound the party goes on without the missing
    scene.botsIn = look.botsIn || (watch.missingSince && look.now - watch.missingSince >= look.entrySeconds);
    scene.userOnline = online;
    scene.userAlive = alive;
    scene.userInside = in;
    scene.userFights = look.userFights;
    scene.userNear = look.userNear;
    scene.userLow = look.userLow;
    scene.userEats = look.userEats;
    if (!in || !look.userBeside)
        watch.besideSince = 0;
    else if (!watch.besideSince)
        watch.besideSince = look.now;
    scene.besideSeconds = watch.besideSince ? look.now - watch.besideSince : 0;
    scene.saySeconds = look.saySeconds;
    scene.readySeconds = look.readySeconds;
    scene.leaveSeconds = look.leaveSeconds;
    scene.entrySeconds = look.entrySeconds;
    scene.waited = online ? 0 : awaySeconds;
    if (Wait const waits = WaitsFor(scene).what; waits != watch.waits)
    {
        if (!WaitsForUser(waits) || !WaitsForUser(watch.waits))
        {
            watch.waitSince = look.now;
            watch.waitSaid = false;
        }
        watch.waits = waits;
    }
    scene.waited = online ? look.now - watch.waitSince : awaySeconds;
    scene.said = watch.waitSaid;
    Waiting const waiting = WaitsFor(scene);
    if (watch.wasIn)
        seen.line = LineOf(waiting, ending.what, watch.doneSaid);
    watch.waitSaid = watch.waitSaid || seen.line == WAIT_FOR_YOU;
    watch.doneSaid = watch.doneSaid || seen.line == RUN_DONE;

    seen.asks =
        RunWish({start.allIn, started, in, word, ending.what, watch.wipes, watch.exits, open, watch.first == user});
    seen.facts = FactsOf(watch.first, start, waiting, ending);
    seen.facts.wipes = watch.wipes;
    seen.facts.again = !waits;
    // The help lasts until the fight ends, also once the first bot is in reach again
    if (!in || !alive || !look.userFights)
        watch.helping = false;
    else if (waiting.help)
        watch.helping = true;
    seen.facts.helps = watch.helping && started && !scene.userLeads && !seen.facts.held && !seen.facts.ends;
    seen.facts.user = user;
    std::size_t waiters = 0;
    for (Member const& member : party)
        if (member.waits && waiters < seen.facts.waiters.size())
            seen.facts.waiters[waiters++] = member.guid;
    return seen;
}
}  // namespace DungeonCompanyRules

#endif
